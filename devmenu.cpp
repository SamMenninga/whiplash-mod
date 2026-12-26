// Whiplash dev menu. Loads as version.dll next to Jazz-Win64-Shipping.exe (game version 1.0.0).
// It uses the start switches the game already has (at=, clock=, -near, -seat, song= ...) and opens
// the matching scene. No game file is changed: delete version.dll to remove it.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <algorithm>
using std::min; using std::max;
#include <gdiplus.h>
#include <atomic>
#include <cmath>
#include <functional>
#include <string>
#include <vector>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")

// ---------------------------------------------------------------- game build 1.0.0 addresses
static const DWORD kCodeSize = 139961344;       // size of .text; anything else is a different build
namespace rva {
const uintptr_t CmdLine = 0xacaab00, OpenLevel = 0x2b266b0, FNameCtor = 0x1493ce0, FindFunction = 0x1662530,
    GetWorld = 0x268da20, SetActorLocation = 0x2697010, Objects = 0xadb2ec0, NumObjects = 0xadb2ec8,
    CameraVtable = 0x8cdbdd0, DayFlag = 0xaf91d4c, Role = 0xaf92260, PersonClass = 0x4fc0090, SpawnParams = 0x31bf9e0,
    Spawn = 0x2ca38d0, LoadPerson = 0x502b290, PlayMove = 0x50243d0, HideHead = 0x502aba0, PutCar = 0x4fd41a0;
}
const int kUpdateCameraSlot = 0x7a0, kProcessEvent = 0x250;

typedef unsigned char u8;
struct Vec { double x, y, z; };
struct FName { int a, b; };
struct FStr { wchar_t* p; int n, m; };
static u8* G;                                    // game module base
template <class T> static T& At(void* o, size_t off) { return *(T*)((u8*)o + off); }

typedef FName* (*FNameCtorT)(FName*, const wchar_t*);
typedef void (*OpenLevelT)(void*, FName, bool, FStr*);
typedef void* (*FindFunctionT)(void*, FName);
typedef void* (*GetWorldT)(void*);
typedef bool (*SetLocT)(void*, const Vec*, bool, void*, u8);
typedef void (*UpdateCameraT)(void*, float);
typedef void (*ProcessEventT)(void*, void*, void*);
static OpenLevelT origOpenLevel;
static UpdateCameraT origUpdateCamera;

static FName Name(const wchar_t* s) { FName n{0, 0}; ((FNameCtorT)(G + rva::FNameCtor))(&n, s); return n; }
static bool Same(FName x, FName y) { return x.a == y.a && x.b == y.b; }
static void Call(void* obj, const wchar_t* fn, void* params) {
    void* f = ((FindFunctionT)(G + rva::FindFunction))(obj, Name(fn));
    if (f) (*(ProcessEventT*)(*(u8**)obj + kProcessEvent))(obj, f, params);
}

// ---------------------------------------------------------------- state
static HWND gameWnd, overlay;
static WNDPROC origWndProc;
static CRITICAL_SECTION lock;
static std::atomic<bool> menuOpen{false}, dirty{true};
static ULONGLONG lastTick, toastUntil;
static std::wstring toast;

static wchar_t baseLine[16384];
static std::wstring oneShot;                     // switches for the scene being opened
static bool ourJump;

static bool thirdPerson, freeCam, hideHud, autoplay, freezeClock, noclipHeld[256];
static double tpDist = 260, tpHeight = 25, tpSide = 35, carDist = 720, carHeight = 170, fov = 0, camSpeed = 600;
static double gameSpeed = 1, walkSpeed = 1;
static double frozenClock;
static Vec freePos; static bool freeInit;
static int songPick, rolePick;
static const wchar_t* kSongs[] = {L"Lady Bird", L"I Let a Song Go", L"Echoes of Harlem", L"K.K. Bossa", L"Wii Party", L"Children of the Night"};
static const wchar_t* kRoles[] = {L"Saved choice", L"Bass", L"Alto", L"Trumpet", L"Piano", L"Drums"};
static const wchar_t* kRoleArg[] = {L"", L"bass", L"alto", L"trumpet", L"piano", L"drums"};

static void* camMgr; static void* world; static void *hero, *story, *hall, *concert, *song, *hud;
static ULONGLONG lastScan;
static std::vector<void*> headless, shownHeads;  // seated bodies whose head the game hides from their own eyes
static void* walker; static bool walkerBusy;     // the body we give the hero on foot
static std::vector<void*> unhidden;              // body parts we made visible for third person
static double baseWalk;
static std::vector<std::function<void()>> todo;  // run on the game thread

static void Toast(const std::wstring& s) { EnterCriticalSection(&lock); toast = s; toastUntil = GetTickCount64() + 2600; LeaveCriticalSection(&lock); dirty = true; }

// ---------------------------------------------------------------- finding the game's objects
static FName nPerson, nHero, nStory, nHall, nConcert, nSong, nHud, nCarActor;
static void Scan() {
    static bool named = false;
    if (!named) { nHero = Name(L"JazzHero"); nStory = Name(L"JazzStory"); nHall = Name(L"JazzHall"); nConcert = Name(L"JazzConcert"); nSong = Name(L"JazzSong"); nHud = Name(L"JazzHud"); nPerson = Name(L"JazzPerson"); named = true; }
    headless.clear(); std::vector<void*> alive; bool walkerAlive = false;
    hero = story = hall = concert = song = hud = nullptr;
    u8** chunks = *(u8***)(G + rva::Objects); int n = *(int*)(G + rva::NumObjects);
    GetWorldT gw = (GetWorldT)(G + rva::GetWorld);
    for (int i = 0; i < n; i++) {
        u8* chunk = chunks[i >> 16]; if (!chunk) continue;
        u8* o = *(u8**)(chunk + 24 * (i & 0xffff) + 8); if (!o) continue;
        if (At<int>(o, 8) & 0x10) continue;      // class defaults
        void* c = At<void*>(o, 0x10); if (!c) continue;
        FName k = At<FName>(c, 0x18); void** to = nullptr;
        if (Same(k, nHero)) to = &hero; else if (Same(k, nStory)) to = &story; else if (Same(k, nHall)) to = &hall;
        else if (Same(k, nConcert)) to = &concert; else if (Same(k, nSong)) to = &song; else if (Same(k, nHud)) to = &hud;
        if (to && gw(o) == world) *to = o;
        else if (Same(k, nPerson)) { alive.push_back(o); if (o == walker) walkerAlive = true; else if (At<u8>(o, 0x498) && gw(o) == world) headless.push_back(o); }
    }
    if (!walkerAlive) walker = nullptr;
    std::erase_if(shownHeads, [&](void* p) { return std::find(alive.begin(), alive.end(), p) == alive.end(); });
    lastScan = GetTickCount64();
}
static void* Scene() { return story ? story : hall ? hall : concert; }

// ---------------------------------------------------------------- jumping
static void WriteLine() {
    std::wstring s = baseLine;
    if (rolePick) s += std::wstring(L" role=") + kRoleArg[rolePick];
    if (autoplay) s += L" -robot";
    s += L" " + oneShot;
    wcsncpy_s((wchar_t*)(G + rva::CmdLine), 16384, s.c_str(), _TRUNCATE);
}
static void HookedOpenLevel(void* ctx, FName map, bool abs, FStr* opt) {
    if (!ourJump) { oneShot.clear(); WriteLine(); }   // the story moving on by itself: start the next scene clean
    ourJump = false;
    origOpenLevel(ctx, map, abs, opt);
}
static int endWith; static void* endWorld;        // skip to an ending: 1 won, 2 lost, once the tune is under way
static bool EndTune(bool win) {
    if (!song) return false;
    if (win) { int n = max(At<int>(song, 0x6e8), 20); At<int>(song, 0x6e8) = At<int>(song, 0x6d0) = At<int>(song, 0x6d4) = n; At<int>(song, 0x6c8) = At<int>(song, 0x6dc) = 0; At<float>(song, 0x6bc) = 0.01f; }   // every note hit, and stop here
    else At<float>(song, 0x6b8) = 0.01f;
    Toast(win ? L"Tune finished, full marks" : L"Stop the band"); return true;
}
static int toRails;                               // the crash: wait for the gates, then put the car in the train's way
static void Jump(const wchar_t* map, const std::wstring& args, int day, const std::wstring& label) {
    if (!camMgr) return;
    toRails = endWith = 0; oneShot = args; WriteLine();
    *(int*)(G + rva::DayFlag) = day;
    std::wstring m = std::wstring(L"/Game/Made/Maps/") + map;
    FStr none{nullptr, 0, 0};
    ourJump = true;
    HookedOpenLevel(camMgr, Name(m.c_str()), true, &none);
    menuOpen = false; Toast(label);
}

// ---------------------------------------------------------------- camera
static void Axes(double pitch, double yaw, Vec& f, Vec& r) {
    double p = pitch * 0.017453292519943295, y = yaw * 0.017453292519943295;
    f = {cos(p) * cos(y), cos(p) * sin(y), sin(p)}; r = {-sin(y), cos(y), 0};
}
static void* Me() { return hero ? At<void*>(hero, 0x7e0) : nullptr; }
static void ShowBody(bool show) {
    if (!show) {
        for (void* c : unhidden) { u8 p[8] = {1}; Call(c, L"SetOwnerNoSee", p); }
        unhidden.clear(); return;
    }
    void* me = Me(); if (!me) return;
    std::vector<void*> parts = {At<void*>(me, 0x2a8), At<void*>(me, 0x2b0), At<void*>(me, 0x2b8), At<void*>(me, 0x2c0), At<void*>(me, 0x488)};
    void** hair = At<void**>(me, 0x2c8); int n = At<int>(me, 0x2d0);
    for (int i = 0; hair && i < n && i < 16; i++) parts.push_back(hair[i]);
    for (void* c : parts) if (c && (At<u8>(c, 0x29c) & 0x10)) { u8 p[8] = {0}; Call(c, L"SetOwnerNoSee", p); unhidden.push_back(c); }
}
static void ShowHeads(bool show) {               // the game's own switch: (person, hide the head)
    auto f = (void (*)(void*, bool))(G + rva::HideHead);
    if (show) { for (void* p : headless) { f(p, false); if (std::find(shownHeads.begin(), shownHeads.end(), p) == shownHeads.end()) shownHeads.push_back(p); } headless.clear(); }
    else { for (void* p : shownHeads) f(p, true); shownHeads.clear(); }
}
// how far along from a to b the way is clear, 0..1
static double Clear(Vec a, Vec b) {
    static void* lib = nullptr;
    if (!lib) {
        FName k = Name(L"KismetSystemLibrary"); u8** chunks = *(u8***)(G + rva::Objects); int n = *(int*)(G + rva::NumObjects);
        for (int i = 0; i < n && !lib; i++) { u8* ch = chunks[i >> 16]; if (!ch) continue; u8* o = *(u8**)(ch + 24 * (i & 0xffff) + 8);
            if (o && (At<int>(o, 8) & 0x10) && At<void*>(o, 0x10) && Same(At<FName>(At<void*>(o, 0x10), 0x18), k)) lib = o; }
        if (!lib) return 1;
    }
    alignas(16) u8 p[0x190] = {};
    void* ignore[8]; int n = 0; if (walker) ignore[n++] = walker; for (void* h : shownHeads) if (n < 5) ignore[n++] = h; if (hero) { ignore[n++] = hero; if (Me()) ignore[n++] = Me(); if (At<void*>(hero, 0x688)) ignore[n++] = At<void*>(hero, 0x688); }
    At<void*>(p, 0) = hero ? hero : camMgr; At<Vec>(p, 8) = a; At<Vec>(p, 0x20) = b;
    At<void*>(p, 0x40) = ignore; At<int>(p, 0x48) = n; At<int>(p, 0x4c) = n; At<bool>(p, 0x158) = true;
    Call(lib, L"LineTraceSingle", p);
    return At<bool>(p, 0x180) ? std::clamp((double)At<float>(p, 0x58 + 4), 0.0, 1.0) : 1.0;
}
// how the hero is held: 0 lying down, 1 on foot, 2 and 3 in the car, 5 fainted, 6 in a band chair
static int Posture() { return hero ? At<u8>(hero, 0x690) : 0; }
static bool Driving() { return story && At<void*>(hero, 0x688) && (Posture() == 2 || Posture() == 3); }
// the game is showing a shot of its own: its camera has left the hero's eyes
static double pulled = 999;                      // how far the third person camera really got before a wall
static bool Cutscene() {
    void* cam = hero ? At<void*>(hero, 0x680) : nullptr; if (!cam) return true;
    void* from = Driving() ? At<void*>(At<void*>(hero, 0x688), 0x1b8) : At<void*>(hero, 0x1b8); if (!from) return true;
    Vec a = At<Vec>(cam, 0x210), b = At<Vec>(from, 0x210); double x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return sqrt(x * x + y * y + z * z) > 230;
}
static void MoveCamera(float dt) {
    u8* pov = (u8*)camMgr + 0x15e0;              // the view this frame is drawn from
    Vec& loc = At<Vec>(pov, 0); Vec& rot = At<Vec>(pov, 0x18); Vec f, r;
    if (fov > 0) At<float>(pov, 0x30) = (float)fov;
    if (freeCam) {
        if (!freeInit) { freePos = loc; freeInit = true; }
        rot.z = 0; Axes(rot.x, rot.y, f, r);
        if (GetForegroundWindow() == gameWnd) {
            auto K = [](int k) { return (GetAsyncKeyState(k) & 0x8000) ? 1.0 : 0.0; };
            double s = camSpeed * dt * (K(VK_SHIFT) ? 4 : 1), fw = (K('W') - K('S')) * s, rt = (K('D') - K('A')) * s, up = (K(VK_SPACE) - K(VK_CONTROL)) * s;
            freePos = {freePos.x + f.x * fw + r.x * rt, freePos.y + f.y * fw + r.y * rt, freePos.z + f.z * fw + up};
        }
        loc = freePos; return;
    }
    if (!thirdPerson || !hero || Cutscene()) return;
    bool car = Driving(); double dist = car ? carDist : tpDist, h = car ? carHeight : tpHeight, side = car ? 0 : tpSide;
    Vec pivot = loc;
    if (car) { void* root = At<void*>(At<void*>(hero, 0x688), 0x1b8); if (root) { pivot = At<Vec>(root, 0x210); pivot.z += 90; } rot.z = 0; rot.x = std::clamp(rot.x > 180 ? rot.x - 360 : rot.x, -35.0, 20.0) - 6; }
    Axes(rot.x, rot.y, f, r);
    Vec to = {pivot.x - f.x * dist + r.x * side, pivot.y - f.y * dist + r.y * side, pivot.z - f.z * dist + h};
    double t = Clear(pivot, to); if (t < 1) t = max(0.08, t - 14 / max(dist, 1.0));
    pulled = t * dist;
    loc = {pivot.x + (to.x - pivot.x) * t, pivot.y + (to.y - pivot.y) * t, pivot.z + (to.z - pivot.z) * t};
}


// ---------------------------------------------------------------- a body for the hero on foot
struct alignas(16) Xform { double q[4], t[4], s[4]; };
static void Play(void* person, const wchar_t* move, float speed) {
    FStr n{(wchar_t*)move, (int)wcslen(move) + 1, (int)wcslen(move) + 1};
    ((void (*)(void*, FStr*, bool, float, float))(G + rva::PlayMove))(person, &n, true, 0.25f, speed);
}
static void Walker(bool want, float dt) {
    static Vec last; static double yaw, pace; static int move; static bool visible; static ULONGLONG tried;
    if (want && !walker && GetTickCount64() - tried > 3000) {
        tried = GetTickCount64();
        std::wstring role; FStr& r = *(FStr*)(G + rva::Role); if (r.p && r.n > 1) role = r.p;
        const wchar_t* who = role == L"alto" ? L"ike" : role == L"trumpet" ? L"landyn" : role == L"piano" ? L"nic" : role == L"drums" ? L"john" : L"caleb";
        void* cls = ((void* (*)(bool))(G + rva::PersonClass))(false);
        alignas(16) static u8 params[0x400]; memset(params, 0, sizeof params); ((void* (*)(void*))(G + rva::SpawnParams))(params); params[0x30] = 1;
        Vec at = At<Vec>(At<void*>(hero, 0x1b8), 0x210); Xform x{{0, 0, 0, 1}, {at.x, at.y, at.z - 88, 0}, {1, 1, 1, 0}};
        walker = ((void* (*)(void*, void*, Xform*, void*))(G + rva::Spawn))(world, cls, &x, params);
        if (!walker) return;
        At<u8>(walker, 0x2d8) = 0; At<u8>(walker, 0x6c4) = 1;
        std::wstring path = std::wstring(L"/Game/People/") + who; FStr p{path.data(), (int)path.size() + 1, (int)path.size() + 1};
        ((bool (*)(void*, FStr*))(G + rva::LoadPerson))(walker, &p);
        u8 off[8] = {0}; Call(walker, L"SetActorEnableCollision", off);
        last = at; yaw = At<float>(hero, 0x694); pace = 0; move = -1; visible = true;
    }
    if (!walker) return;
    if (want != visible) { u8 h[8] = {(u8)!want}; Call(walker, L"SetActorHiddenInGame", h); visible = want; move = -1; }
    if (!want) return;
    Vec at = At<Vec>(At<void*>(hero, 0x1b8), 0x210); double dx = at.x - last.x, dy = at.y - last.y, d = sqrt(dx * dx + dy * dy); last = at;
    double now = dt > 0.0001 && d < 200 ? d / dt : 0; pace += (now - pace) * min(1.0, dt * 10.0);
    if (now > 15) { double to = atan2(dy, dx) * 57.29577951308232, turn = remainder(to - yaw, 360.0); yaw += turn * min(1.0, dt * 9.0); }
    int m = pace > 20 ? (int)std::clamp(pace / 35.0, 1.0, 20.0) : 0;   // walk faster as the hero does
    if (m != move && (move < 0 || !m != !move || abs(m - move) > 1)) { Play(walker, m ? L"m_walk_neutral" : L"m_idle_neutral_01", m ? (float)std::clamp(m * 35 / 135.0, 0.5, 2.6) : 1.0f); move = m; }
    alignas(16) u8 p[0x140] = {}; double half = 88; At<Vec>(p, 0) = {at.x, at.y, at.z - half}; At<Vec>(p, 0x18) = {0, yaw - 90, 0}; At<bool>(p, 0x138) = true;
    Call(walker, L"K2_SetActorLocationAndRotation", p);
}

// ---------------------------------------------------------------- once per frame, on the game thread
static size_t offDilation, offShowHud, offMaxWalk; static u8 maskShowHud;
static bool FindProp(void* obj, const wchar_t* name, size_t& off, u8* mask = nullptr) {
    FName k = Name(name);
    for (void* c = At<void*>(obj, 0x10); c; c = At<void*>(c, 0x40))
        for (void* p = At<void*>(c, 0x50); p; p = At<void*>(p, 0x18))
            if (Same(At<FName>(p, 0x20), k)) { off = At<int>(p, 0x44); if (mask) *mask = At<u8>(p, 0x72); return true; }
    return false;
}
static void* WorldSettings() {                   // World.PersistentLevel.WorldSettings
    static size_t off = 0; void* level = At<void*>(world, 0x30); if (!level) return nullptr;
    if (!off && !FindProp(level, L"WorldSettings", off)) return nullptr;
    return At<void*>(level, off);
}
static void RunTodo() { std::vector<std::function<void()>> t; EnterCriticalSection(&lock); t.swap(todo); LeaveCriticalSection(&lock); for (auto& f : t) f(); }
static void Tick(float dt) {
    ULONGLONG now = GetTickCount64(); lastTick = now;
    void* w = ((GetWorldT)(G + rva::GetWorld))(camMgr);
    if (w != world) { world = w; unhidden.clear(); headless.clear(); shownHeads.clear(); walker = nullptr; freeInit = false; freeCam = false; baseWalk = 0; hero = story = hall = concert = song = hud = nullptr; Scan(); dirty = true; }
    else if (now - lastScan > (hero && Scene() ? 1500 : 250)) Scan();
    RunTodo();
    if (!world) return;
    if (void* ws = WorldSettings()) { if (offDilation || FindProp(ws, L"TimeDilation", offDilation)) { static bool set = false; if (gameSpeed != 1 || set) { At<float>(ws, offDilation) = (float)gameSpeed; set = gameSpeed != 1; } } }
    if (hud && (offShowHud || FindProp(hud, L"bShowHUD", offShowHud, &maskShowHud))) { static bool set = false; if (hideHud) { At<u8>(hud, offShowHud) &= ~maskShowHud; set = true; } else if (set) { At<u8>(hud, offShowHud) |= maskShowHud; set = false; } }
    if (hero) {
        void* mv = At<void*>(hero, 0x330);
        if (mv && (offMaxWalk || FindProp(mv, L"MaxWalkSpeed", offMaxWalk)) && walkSpeed != 1) {
            static float wrote = 0; float cur = At<float>(mv, offMaxWalk);
            if (!baseWalk || cur != wrote) baseWalk = cur;      // the game set a new speed (walk / run)
            wrote = (float)(baseWalk * walkSpeed); At<float>(mv, offMaxWalk) = wrote;
        }
    }
    if (void* s = Scene()) if (freezeClock) At<double>(s, 0x340) = frozenClock;
    if (toRails && story && hero) {                   // the train only sets off for a car that comes up to the stop line
        void* street = At<void*>(story, 0x300); void* car = At<void*>(hero, 0x688); double t = street ? At<double>(street, 0x320) : 0;
        if (toRails == 1 && t > 0 && t < 5) toRails = 2;                   // the new scene has begun
        if (toRails == 2 && car && t > 7) { Vec v = {213718, 105235, At<Vec>(At<void*>(car, 0x1b8), 0x210).z}; ((void (*)(void*, Vec*, float))(G + rva::PutCar))(car, &v, 180.0f); toRails = 0; Toast(L"Stay put. Here it comes."); }
    }
    if (endWith && concert && world != endWorld && At<u8>(concert, 0x668) == 7) {
        static double playing; static void* of; if (of != world) { of = world; playing = 0; }
        double was = playing; playing += dt; if ((int)(was * 2) != (int)(playing * 2)) Scan();
        if (playing > 6 && EndTune(endWith == 1)) endWith = 0;
    }
    if (song && autoplay) At<u8>(song, 0x3b1) = 1;
    bool body = (thirdPerson || freeCam) && hero;
    if (body && unhidden.empty()) ShowBody(true); else if (!body && !unhidden.empty()) ShowBody(false);
    if (body) for (void* p : shownHeads) if (At<u8>(p, 0x498)) ((void (*)(void*, bool))(G + rva::HideHead))(p, false);   // the game hid it again
    if (body ? !headless.empty() : !shownHeads.empty()) ShowHeads(body);
    if (hero) { static bool near_ = false; near_ = thirdPerson && pulled < (near_ ? 85 : 65); Walker(body && Posture() == 1 && !near_, dt); }   // too close: step out of the shot
    MoveCamera(dt);
}
static void HookedUpdateCamera(void* mgr, float dt) {
    origUpdateCamera(mgr, dt);
    camMgr = mgr;
    __try { Tick(dt); } __except (EXCEPTION_EXECUTE_HANDLER) { hero = story = hall = concert = song = hud = nullptr; unhidden.clear(); }
}

// ---------------------------------------------------------------- the menu
struct Item { std::wstring text; std::function<std::wstring()> value; std::function<void()> go; std::function<void(int)> step; bool head = false; };
struct Page { const wchar_t* name; std::vector<Item> items; int at = 0; double scroll = 0; };
static std::vector<Page> pages; static int page;

static std::wstring Fmt(const wchar_t* f, double v) { wchar_t b[64]; swprintf_s(b, f, v); return b; }
static std::wstring OnOff(bool b) { return b ? L"On" : L"Off"; }
static void Later(std::function<void()> f) { EnterCriticalSection(&lock); todo.push_back(f); LeaveCriticalSection(&lock); }
static Item Head(const wchar_t* t) { Item i; i.text = t; i.head = true; return i; }
static Item Go(const wchar_t* t, std::function<void()> f) { Item i; i.text = t; i.go = [f] { Later(f); }; return i; }
static Item Scene_(const wchar_t* t, const wchar_t* map, std::wstring args, int day = 0) { std::wstring l = t, m = map; return Go(t, [=] { Jump(m.c_str(), args, day, l); }); }
static Item Flag(const wchar_t* t, bool* b, std::function<void()> then = nullptr) { Item i; i.text = t; i.value = [b] { return OnOff(*b); }; i.go = [=] { *b = !*b; if (then) Later(then); }; i.step = [=](int) { i.go(); }; return i; }
static Item Num(const wchar_t* t, double* v, double step, double lo, double hi, const wchar_t* f) { Item i; i.text = t; i.value = [=] { return Fmt(f, *v); }; i.step = [=](int d) { *v = std::clamp(*v + d * step, lo, hi); }; return i; }
static Item Pick(const wchar_t* t, int* v, const wchar_t** names, int n) { Item i; i.text = t; i.value = [=] { return std::wstring(names[*v]); }; i.step = [=](int d) { *v = (*v + d + n) % n; }; return i; }

static void ToggleThird() { thirdPerson = !thirdPerson; if (thirdPerson) freeCam = false; Toast(thirdPerson ? L"Third person" : L"First person"); }
static void ToggleFree() {
    freeCam = !freeCam; freeInit = false; Toast(freeCam ? L"Free camera: WASD, Space, Ctrl, Shift" : L"Free camera off");
    if (freeCam && origWndProc) for (int k : {(int)'W', (int)'A', (int)'S', (int)'D', VK_SPACE, VK_CONTROL, VK_SHIFT}) CallWindowProcW(origWndProc, gameWnd, WM_KEYUP, k, 0xC0000001 | (MapVirtualKeyW(k, 0) << 16));
}
static void Build() {
    Page s{L"Story"}, c{L"Camera"}, p{L"Player"}, w{L"World"};
    s.items = {
        Head(L"MORNING"),
        Scene_(L"Wake up late, 7:24", L"town", L""),
        Scene_(L"The morning after the office", L"town", L"", 1),
        Scene_(L"The morning after the concert", L"town", L"", 2),
        Scene_(L"Beside the car, driveway", L"town", L"from=car"),
        Head(L"DRIVE"),
        Scene_(L"Start of the drive", L"town", L"from=road at=20"),
        Scene_(L"Downtown", L"town", L"from=road at=600"),
        Scene_(L"Railroad crossing", L"town", L"from=road at=400"),
        Scene_(L"Almost at school", L"town", L"from=road at=3700"),
        Go(L"The train crash", [] { Jump(L"town", L"from=road at=478", 0, L"The train crash"); toRails = 1; }),
        Head(L"SCHOOL"),
        Scene_(L"Front doors, on time", L"hall", L"clock=45 entrance=main"),
        Scene_(L"Senior doors, the long way", L"hall", L"clock=45 entrance=senior"),
        Scene_(L"Outside room 4-123, on time", L"hall", L"-near clock=50"),
        Scene_(L"Outside room 4-123, late (the office)", L"hall", L"-near clock=65"),
        Head(L"REHEARSAL AND CONCERT"),
        Pick(L"Tune", &songPick, kSongs, 6),
        Pick(L"Instrument", &rolePick, kRoles, 6),
        Go(L"Rehearsal, by your seat", [] { Jump(L"hall", L"-seat clock=50 song=" + std::to_wstring(songPick), 0, L"Rehearsal"); }),
        Scene_(L"The concert, from the walk-on", L"concert", L""),
        Go(L"The concert, straight to this tune", [] { Jump(L"concert", L"-quick tunes=1 song=" + std::to_wstring(songPick), 0, L"The concert"); }),
        Go(L"Concert ending, you win", [] { endWorld = world; Jump(L"concert", L"-quick tunes=1", 0, L"The good ending"); endWith = 1; }),
        Go(L"Concert ending, you lose", [] { endWorld = world; Jump(L"concert", L"-quick tunes=1", 0, L"The bad ending"); endWith = 2; }),
        Head(L"DURING A TUNE"),
        Go(L"Win the tune now", [] { Scan(); if (EndTune(true)) menuOpen = false; else Toast(L"No tune is playing"); }),
        Go(L"Get stopped by Mr. B", [] { Scan(); if (EndTune(false)) menuOpen = false; else Toast(L"No tune is playing"); }),
        Flag(L"Autoplay your part", &autoplay, [] { WriteLine(); if (song) At<u8>(song, 0x3b1) = autoplay; }),
    };
    Item tp; tp.text = L"Third person"; tp.value = [] { return OnOff(thirdPerson); }; tp.go = ToggleThird; tp.step = [](int) { ToggleThird(); };
    Item fc; fc.text = L"Free camera"; fc.value = [] { return OnOff(freeCam); }; fc.go = ToggleFree; fc.step = [](int) { ToggleFree(); };
    Item fv; fv.text = L"Field of view"; fv.value = [] { return fov > 0 ? Fmt(L"%.0f\x00b0", fov) : std::wstring(L"Game"); }; fv.step = [](int d) { double v = (fov > 0 ? fov : 85) + 5 * d; fov = std::clamp(v, 30.0, 140.0); }; fv.go = [] { fov = 0; };
    c.items = {Head(L"VIEW"), tp, fc, fv, Flag(L"Hide the HUD", &hideHud),
        Head(L"THIRD PERSON, ON FOOT"), Num(L"Distance", &tpDist, 20, 60, 900, L"%.0f cm"), Num(L"Height", &tpHeight, 5, -80, 300, L"%.0f cm"), Num(L"Shoulder", &tpSide, 5, -120, 120, L"%.0f cm"),
        Head(L"THIRD PERSON, IN THE CAR"), Num(L"Distance", &carDist, 40, 300, 2500, L"%.0f cm"), Num(L"Height", &carHeight, 20, 0, 1200, L"%.0f cm"),
        Head(L"FREE CAMERA"), Num(L"Speed", &camSpeed, 100, 100, 10000, L"%.0f cm/s")};
    p.items = {Head(L"PLAYER"), Num(L"Walking speed", &walkSpeed, 0.25, 0.25, 8, L"%.2fx"),
        Go(L"Move me to the free camera", [] {
            if (!freeCam || !hero) { Toast(L"Turn on the free camera first"); return; }
            Vec v = freePos; if (Driving()) { v.z = At<Vec>(At<void*>(hero, 0x1b8), 0x210).z - 90; ((void (*)(void*, Vec*, float))(G + rva::PutCar))(At<void*>(hero, 0x688), &v, (float)At<Vec>((u8*)camMgr + 0x15e0, 0x18).y); } else ((SetLocT)(G + rva::SetActorLocation))(hero, &v, false, nullptr, 1); freeCam = false; menuOpen = false; Toast(L"Moved"); })};
    Item ck; ck.text = L"Clock"; ck.value = [] { void* s = Scene(); double t = s ? At<double>(s, 0x340) : 0; if (t < 1 || t > 1440) return std::wstring(L"--"); wchar_t b[16]; swprintf_s(b, L"%d:%02d", (int)t / 60, (int)t % 60); return std::wstring(b); };
    ck.step = [](int d) { Later([d] { if (void* s = Scene()) { At<double>(s, 0x340) += d; frozenClock = At<double>(s, 0x340); } }); };
    w.items = {Head(L"TIME"), Num(L"Game speed", &gameSpeed, 0.25, 0.25, 8, L"%.2fx"), ck, Flag(L"Stop the clock", &freezeClock, [] { if (void* s = Scene()) frozenClock = At<double>(s, 0x340); }),
        Head(L"SCENE"), Go(L"Restart this scene", [] { const wchar_t* m = story ? L"town" : hall ? L"hall" : concert ? L"concert" : nullptr; if (m) Jump(m, oneShot, *(int*)(G + rva::DayFlag), L"Restarted"); })};
    pages = {s, c, p, w};
    for (Page& g : pages) while (g.at < (int)g.items.size() && g.items[g.at].head) g.at++;
}
static void Move(int d) { Page& g = pages[page]; int n = (int)g.items.size(); do g.at = (g.at + d + n) % n; while (g.items[g.at].head); }
static bool MenuKey(WPARAM k) {
    Page& g = pages[page]; Item& i = g.items[g.at];
    switch (k) {
    case VK_UP: Move(-1); break;
    case VK_DOWN: Move(1); break;
    case VK_LEFT: if (i.step) i.step(-1); break;
    case VK_RIGHT: if (i.step) i.step(1); break;
    case VK_RETURN: if (i.go) i.go(); else if (i.step) i.step(1); break;
    case VK_TAB: page = (page + (GetKeyState(VK_SHIFT) < 0 ? 3 : 1)) % 4; break;
    case VK_ESCAPE: case VK_BACK: menuOpen = false; break;
    case '1': case '2': case '3': case '4': page = (int)(k - '1'); break;
    default: return false;
    }
    dirty = true; return true;
}
static void SafeRun() { __try { RunTodo(); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static bool eaten[256];
    if (m == WM_KEYDOWN || m == WM_SYSKEYDOWN) {
        bool eat = false; bool again = (l >> 30) & 1;
        if (w == VK_F1) { if (!again) menuOpen = !menuOpen; eat = true; }
        else if (w == VK_F2) { if (!again) ToggleThird(); eat = true; }
        else if (w == VK_F3) { if (!again) ToggleFree(); eat = true; }
        else if (w == VK_F4 && m == WM_KEYDOWN) { if (!again) { hideHud = !hideHud; Toast(hideHud ? L"HUD hidden" : L"HUD shown"); } eat = true; }
        else if (menuOpen) eat = MenuKey(w);
        if (!eat && freeCam && (w == 'W' || w == 'A' || w == 'S' || w == 'D' || w == VK_SPACE || w == VK_CONTROL || w == VK_SHIFT)) eat = true;
        if (eat) { eaten[w & 255] = true; dirty = true; if (GetTickCount64() - lastTick > 500) SafeRun(); return 0; }
    }
    if (m == WM_KEYUP && eaten[w & 255]) { eaten[w & 255] = false; return 0; }
    if (m == WM_CHAR && menuOpen) return 0;
    if (m == WM_MOUSEWHEEL && (thirdPerson || freeCam)) { int d = GET_WHEEL_DELTA_WPARAM(w) > 0 ? 1 : -1; if (freeCam) camSpeed = std::clamp(camSpeed * (d > 0 ? 1.25 : 0.8), 100.0, 10000.0); else { double& v = Driving() ? carDist : tpDist; v = std::clamp(v - d * v * 0.1, 60.0, 2500.0); } dirty = true; return 0; }
    return CallWindowProcW(origWndProc, h, m, w, l);
}

// ---------------------------------------------------------------- drawing
using namespace Gdiplus;
static void RoundRect(GraphicsPath& p, RectF r, float d) { p.AddArc(r.X, r.Y, d, d, 180, 90); p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90); p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90); p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90); p.CloseFigure(); }
static void Draw() {
    RECT rc; POINT o{0, 0}; GetClientRect(gameWnd, &rc); ClientToScreen(gameWnd, &o);
    int H = rc.bottom; if (H < 100) return;
    float k = std::clamp(H / 1080.0f, 0.62f, 2.2f); int W = (int)(470 * k), hh = (int)(min(H * 0.86f, 860 * k));
    HDC sdc = GetDC(nullptr), dc = CreateCompatibleDC(sdc); BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), W, -hh, 1, 32, BI_RGB}; void* bits;
    HBITMAP bm = CreateDIBSection(sdc, &bi, 0, &bits, nullptr, 0); HGDIOBJ old = SelectObject(dc, bm);
    {
        Bitmap img(W, hh, W * 4, PixelFormat32bppPARGB, (BYTE*)bits); Graphics g(&img); g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintAntiAlias); g.Clear(Color(0, 0, 0, 0));
        FontFamily ff(L"Segoe UI"), fs(L"Segoe UI Semibold"); Font body(&ff, 19 * k, FontStyleRegular, UnitPixel), bold(&fs, 19 * k, FontStyleRegular, UnitPixel), tiny(&fs, 13.5f * k, FontStyleRegular, UnitPixel), title(&fs, 23 * k, FontStyleRegular, UnitPixel);
        SolidBrush white(Color(255, 240, 236, 228)), dim(Color(255, 158, 152, 142)), gold(Color(255, 232, 178, 74)), ink(Color(255, 24, 20, 14)), panel(Color(236, 20, 19, 18)), line(Color(255, 58, 54, 48));
        StringFormat L, R, C; L.SetLineAlignment(StringAlignmentCenter); L.SetFormatFlags(StringFormatFlagsNoWrap); R.SetLineAlignment(StringAlignmentCenter); R.SetAlignment(StringAlignmentFar); R.SetFormatFlags(StringFormatFlagsNoWrap); C.SetAlignment(StringAlignmentCenter); C.SetLineAlignment(StringAlignmentCenter);
        EnterCriticalSection(&lock); std::wstring t = GetTickCount64() < toastUntil ? toast : L""; LeaveCriticalSection(&lock);
        if (menuOpen) {
            GraphicsPath p; RoundRect(p, RectF(0, 0, (float)W - 1, (float)hh - 1), 18 * k); g.FillPath(&panel, &p);
            float x = 22 * k, y = 16 * k, iw = W - 2 * x;
            g.DrawString(L"Whiplash dev menu", -1, &title, RectF(x - 3 * k, y, iw, 34 * k), &L, &white); y += 44 * k;
            float tw = iw / 4;
            for (int i = 0; i < 4; i++) { RectF r(x + tw * i, y, tw, 32 * k); g.DrawString(pages[i].name, -1, &bold, r, &C, i == page ? &gold : &dim); if (i == page) g.FillRectangle(&gold, r.X + 8 * k, r.GetBottom(), tw - 16 * k, 2.5f * k); }
            y += 34 * k; g.FillRectangle(&line, x, y, iw, 1.0f); y += 8 * k;
            float foot = 40 * k, area = hh - y - foot, row = 33 * k; Page& pg = pages[page]; int n = (int)pg.items.size();
            float sel = pg.at * row; double mx = max(0.0f, n * row - area); if (pg.at <= 1) pg.scroll = 0; if (sel - pg.scroll < row) pg.scroll = max(0.0f, sel - row); if (sel + row * 2 - pg.scroll > area) pg.scroll = sel + row * 2 - area; pg.scroll = std::clamp(pg.scroll, 0.0, mx);
            g.SetClip(RectF(0, y, (float)W, area));
            for (int i = 0; i < n; i++) {
                float yy = y + i * row - (float)pg.scroll; if (yy < y - row || yy > y + area) continue; Item& it = pg.items[i];
                if (it.head) { g.DrawString(it.text.c_str(), -1, &tiny, RectF(x, yy + 5 * k, iw, row - 5 * k), &L, &dim); continue; }
                bool on = i == pg.at; if (on) { GraphicsPath q; RoundRect(q, RectF(x - 8 * k, yy + 1, iw + 16 * k, row - 2), 10 * k); g.FillPath(&gold, &q); }
                std::wstring v = it.value ? it.value() : L""; if (on && it.step && !v.empty()) v = L"\x2039  " + v + L"  \x203a";
                g.DrawString(it.text.c_str(), -1, on ? &bold : &body, RectF(x, yy, iw, row), &L, on ? &ink : &white);
                if (!v.empty()) g.DrawString(v.c_str(), -1, on ? &bold : &body, RectF(x, yy, iw, row), &R, on ? &ink : v == L"On" ? &gold : &dim);
            }
            g.ResetClip(); g.FillRectangle(&line, x, hh - foot, iw, 1.0f);
            g.DrawString(t.empty() ? L"Tab  page     \x2191\x2193 \x2190\x2192  Enter     F1  close" : t.c_str(), -1, &tiny, RectF(x, hh - foot, iw, foot), &L, t.empty() ? &dim : &gold);
        } else if (!t.empty()) {
            RectF b; g.MeasureString(t.c_str(), -1, &bold, PointF(0, 0), &b); GraphicsPath p; RectF r(0, 0, min(b.Width + 36 * k, W - 1.0f), 44 * k); RoundRect(p, r, 14 * k); g.FillPath(&panel, &p); g.DrawString(t.c_str(), -1, &bold, r, &C, &gold);
        }
    }
    POINT at{o.x + (int)(28 * k), o.y + (menuOpen ? (H - hh) / 2 : (int)(H * 0.12f))}, zero{0, 0}; SIZE sz{W, hh}; BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(overlay, sdc, &at, &sz, dc, &zero, 0, &bf, ULW_ALPHA);
    SelectObject(dc, old); DeleteObject(bm); DeleteDC(dc); ReleaseDC(nullptr, sdc);
}

// ---------------------------------------------------------------- start-up
static BOOL CALLBACK FindWnd(HWND h, LPARAM out) {
    DWORD pid; GetWindowThreadProcessId(h, &pid); wchar_t c[64]; GetClassNameW(h, c, 64);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) && !wcscmp(c, L"UnrealWindow")) { *(HWND*)out = h; return FALSE; } return TRUE;
}
static bool RightBuild() {
    auto* nt = (IMAGE_NT_HEADERS*)(G + ((IMAGE_DOS_HEADER*)G)->e_lfanew); auto* s = IMAGE_FIRST_SECTION(nt);
    static const u8 open[5] = {0x48, 0x89, 0x5c, 0x24, 0x20};
    return s->SizeOfRawData == kCodeSize && !memcmp(G + rva::OpenLevel, open, 5) && *(u8**)(G + rva::CameraVtable + kUpdateCameraSlot) == G + 0x2e92130;
}
static void Write(void* at, const void* d, size_t n) { DWORD o; VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &o); memcpy(at, d, n); VirtualProtect(at, n, o, &o); FlushInstructionCache(GetCurrentProcess(), at, n); }
static void Hook() {
    u8* near_ = nullptr; u8* f = G + rva::OpenLevel;
    for (uintptr_t a = ((uintptr_t)G - 0x1000000) & ~0xffffull; !near_ && a > (uintptr_t)G - 0x60000000; a -= 0x10000) near_ = (u8*)VirtualAlloc((void*)a, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (near_) {
        auto Jmp = [](u8* p, void* to) { p[0] = 0xff; p[1] = 0x25; *(int*)(p + 2) = 0; *(void**)(p + 6) = to; };
        Jmp(near_, (void*)HookedOpenLevel); memcpy(near_ + 32, f, 5); Jmp(near_ + 37, f + 5); origOpenLevel = (OpenLevelT)(near_ + 32);
        u8 j[5] = {0xe9}; *(int*)(j + 1) = (int)(near_ - (f + 5)); Write(f, j, 5);
    } else origOpenLevel = (OpenLevelT)f;
    void** slot = (void**)(G + rva::CameraVtable + kUpdateCameraSlot); origUpdateCamera = (UpdateCameraT)*slot; void* h = (void*)HookedUpdateCamera; Write(slot, &h, 8);
}
static DWORD WINAPI Main(void*) {
    G = (u8*)GetModuleHandleW(nullptr); wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!wcsstr(exe, L"Jazz-Win64-Shipping")) return 0;
    if (!RightBuild()) { MessageBoxW(nullptr, L"The game was updated, so the dev menu is switched off. The game itself still works.\n\nTo stop this message, delete version.dll from Game\\Jazz\\Binaries\\Win64.", L"Whiplash dev menu", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND); return 0; }
    while (!gameWnd) { EnumWindows(FindWnd, (LPARAM)&gameWnd); Sleep(100); }
    wcsncpy_s(baseLine, (wchar_t*)(G + rva::CmdLine), _TRUNCATE);
    ULONG_PTR tok; GdiplusStartupInput in; GdiplusStartup(&tok, &in, nullptr); Build(); Hook();
    origWndProc = (WNDPROC)SetWindowLongPtrW(gameWnd, GWLP_WNDPROC, (LONG_PTR)WndProc);
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"WhiplashDevMenu"; RegisterClassW(&wc);
    overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
    Toast(L"F1  dev menu     F2  third person");
    bool shown = false; ULONGLONG last = 0;
    while (IsWindow(gameWnd)) {
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        ULONGLONG now = GetTickCount64(); bool want = (menuOpen || now < toastUntil) && GetForegroundWindow() == gameWnd && !IsIconic(gameWnd);
        if (want && (dirty.exchange(false) || !shown || now - last > 200)) { Draw(); last = now; }
        if (want != shown) { ShowWindow(overlay, want ? SW_SHOWNOACTIVATE : SW_HIDE); shown = want; if (want) SetWindowPos(overlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
        Sleep(12);
    }
    return 0;
}

// ---------------------------------------------------------------- the real version.dll, passed through
static void* Real(const char* n) {
    static HMODULE m = nullptr; if (!m) { wchar_t p[MAX_PATH]; GetSystemDirectoryW(p, MAX_PATH); wcscat_s(p, L"\\version.dll"); m = LoadLibraryW(p); } return m ? (void*)GetProcAddress(m, n) : nullptr;
}
typedef uintptr_t U;
#define PASS(n) extern "C" U Fwd_##n(U a, U b, U c, U d, U e, U f, U g, U h) { static auto r = (U(*)(U, U, U, U, U, U, U, U))Real(#n); return r ? r(a, b, c, d, e, f, g, h) : 0; } \
    __pragma(comment(linker, "/export:" #n "=Fwd_" #n))
PASS(GetFileVersionInfoA) PASS(GetFileVersionInfoByHandle) PASS(GetFileVersionInfoExA) PASS(GetFileVersionInfoExW) PASS(GetFileVersionInfoSizeA) PASS(GetFileVersionInfoSizeExA)
PASS(GetFileVersionInfoSizeExW) PASS(GetFileVersionInfoSizeW) PASS(GetFileVersionInfoW) PASS(VerFindFileA) PASS(VerFindFileW) PASS(VerInstallFileA) PASS(VerInstallFileW)
PASS(VerLanguageNameA) PASS(VerLanguageNameW) PASS(VerQueryValueA) PASS(VerQueryValueW)

BOOL APIENTRY DllMain(HMODULE m, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(m); InitializeCriticalSection(&lock); CloseHandle(CreateThread(nullptr, 0, Main, nullptr, 0, nullptr)); }
    return TRUE;
}
