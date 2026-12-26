// Whiplash dev menu installer. One exe with version.dll inside: finds the game anywhere on the PC and puts the menu in it.
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "comctl32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "user32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "advapi32")
typedef std::wstring Str;
static const wchar_t* kTitle = L"Whiplash dev menu";
static const wchar_t* kExe = L"Jazz-Win64-Shipping.exe";

// ---------------------------------------------------------------- files
static Str Dir(const Str& p) { size_t i = p.find_last_of(L'\\'); return i == Str::npos ? L"" : p.substr(0, i); }
static bool Exists(const Str& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static bool ReadAt(HANDLE f, unsigned long long at, void* to, DWORD n) { LARGE_INTEGER p; p.QuadPart = at; DWORD got; return SetFilePointerEx(f, p, nullptr, FILE_BEGIN) && ReadFile(f, to, n, &got, nullptr) && got == n; }
// the menu knows one build of the game by heart; these are the same checks it makes itself
static bool RightBuild(const Str& exe) {
    HANDLE f = CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    IMAGE_DOS_HEADER d; IMAGE_NT_HEADERS64 n; IMAGE_SECTION_HEADER s[32] = {}; bool ok = false;
    if (ReadAt(f, 0, &d, sizeof d) && d.e_magic == IMAGE_DOS_SIGNATURE && ReadAt(f, d.e_lfanew, &n, sizeof n) && n.Signature == IMAGE_NT_SIGNATURE && n.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64) {
        int c = std::min<int>(n.FileHeader.NumberOfSections, 32);
        if (c && ReadAt(f, d.e_lfanew + 24 + n.FileHeader.SizeOfOptionalHeader, s, c * sizeof s[0])) {
            auto At = [&](DWORD rva, void* to, DWORD size) { for (int i = 0; i < c; i++) if (rva >= s[i].VirtualAddress && rva + size <= s[i].VirtualAddress + s[i].SizeOfRawData) return ReadAt(f, (unsigned long long)s[i].PointerToRawData + rva - s[i].VirtualAddress, to, size); return false; };
            BYTE code[5]; unsigned long long slot = 0; static const BYTE want[5] = {0x48, 0x89, 0x5c, 0x24, 0x20};
            ok = s[0].SizeOfRawData == 139961344 && At(0x2b266b0, code, 5) && !memcmp(code, want, 5) && At(0x8cdbdd0 + 0x7a0, &slot, 8) && slot == n.OptionalHeader.ImageBase + 0x2e92130;
        }
    }
    CloseHandle(f); return ok;
}
static bool everywhere = false;                   // /everywhere: skip the usual places and search every drive
static std::string Payload() {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(1), RT_RCDATA); HGLOBAL g = LoadResource(nullptr, r);
    return std::string((const char*)LockResource(g), SizeofResource(nullptr, r));
}
enum Have { None, Same, Older, Someone };         // what version.dll is there now
static Have Installed(const Str& exe) {
    Str p = Dir(exe) + L"\\version.dll"; if (!Exists(p)) return None;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return Someone;
    LARGE_INTEGER n; std::string b; if (GetFileSizeEx(f, &n) && n.QuadPart < 32 * 1024 * 1024) { b.resize((size_t)n.QuadPart); if (!b.empty() && !ReadAt(f, 0, b.data(), (DWORD)b.size())) b.clear(); }
    CloseHandle(f);
    if (b == Payload()) return Same;
    return b.find(std::string((const char*)kTitle, wcslen(kTitle) * 2)) != std::string::npos ? Older : Someone;
}
static DWORD Install(const Str& exe) {            // 0 or a Windows error
    if (Installed(exe) == Someone) return ERROR_ALREADY_EXISTS;
    Str to = Dir(exe) + L"\\version.dll", tmp = to + L".new"; std::string b = Payload();
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD wrote = 0, e = WriteFile(f, b.data(), (DWORD)b.size(), &wrote, nullptr) && wrote == b.size() ? 0 : GetLastError(); CloseHandle(f);
    if (!e && !MoveFileExW(tmp.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) e = GetLastError();
    if (e) DeleteFileW(tmp.c_str());
    else if (Installed(exe) != Same) e = ERROR_VIRUS_INFECTED;   // written, then taken away again
    return e;
}
static DWORD Remove(const Str& exe) {
    Have h = Installed(exe); if (h == None) return 0; if (h == Someone) return ERROR_ALREADY_EXISTS;
    return DeleteFileW((Dir(exe) + L"\\version.dll").c_str()) ? 0 : GetLastError();
}
// do it, and ask Windows for permission only if the folder needs it
static DWORD Do(bool install, const Str& exe) {
    DWORD e = install ? Install(exe) : Remove(exe);
    if (e != ERROR_ACCESS_DENIED) return e;
    wchar_t me[32768]; GetModuleFileNameW(nullptr, me, 32768); Str args = (install ? L"/install \"" : L"/remove \"") + exe + L"\"";
    SHELLEXECUTEINFOW s = {sizeof s}; s.fMask = SEE_MASK_NOCLOSEPROCESS; s.lpVerb = L"runas"; s.lpFile = me; s.lpParameters = args.c_str(); s.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&s)) return GetLastError();
    WaitForSingleObject(s.hProcess, INFINITE); GetExitCodeProcess(s.hProcess, &e); CloseHandle(s.hProcess); return e;
}

// ---------------------------------------------------------------- finding the game
static Str RunningGame() {
    Str out; HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); PROCESSENTRY32W p = {sizeof p};
    for (BOOL k = Process32FirstW(h, &p); k; k = Process32NextW(h, &p)) if (!_wcsicmp(p.szExeFile, kExe)) {
        HANDLE q = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.th32ProcessID); wchar_t b[32768]; DWORD n = 32768;
        if (q && QueryFullProcessImageNameW(q, 0, b, &n)) out = b; if (q) CloseHandle(q);
    }
    CloseHandle(h); return out;
}
struct Search {
    std::mutex m; std::condition_variable cv; std::deque<Str> todo; int busy = 0; std::vector<Str> found;
    std::atomic<bool> stop{false}, done{false}; std::atomic<int> folders{0}; std::thread boss;
    static Str Long(const Str& p) { return p.rfind(L"\\\\", 0) == 0 ? p : L"\\\\?\\" + p; }
    void Add(const Str& p) { std::lock_guard<std::mutex> l(m); for (Str& f : found) if (!_wcsicmp(f.c_str(), p.c_str())) return; found.push_back(p); }
    void Look(const Str& dir) {
        folders++; WIN32_FIND_DATAW d; std::vector<Str> sub; Str base = dir.back() == L'\\' ? dir : dir + L'\\';
        HANDLE h = FindFirstFileExW((Long(base) + L"*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH); if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
                if ((d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (d.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT || d.dwReserved0 == IO_REPARSE_TAG_SYMLINK)) continue;   // links lead back to places already seen
                if (base.size() == 3 && (!_wcsicmp(d.cFileName, L"Windows") || !_wcsicmp(d.cFileName, L"$Recycle.Bin") || !_wcsicmp(d.cFileName, L"System Volume Information"))) continue;
                sub.push_back(base + d.cFileName);
            } else if (!_wcsicmp(d.cFileName, kExe)) Add(base + d.cFileName);
        } while (!stop && FindNextFileW(h, &d));
        FindClose(h);
        if (!sub.empty()) { std::lock_guard<std::mutex> l(m); for (Str& s : sub) todo.push_front(std::move(s)); cv.notify_all(); }
    }
    void Work() {
        std::unique_lock<std::mutex> l(m);
        for (;;) {
            cv.wait(l, [&] { return stop || !todo.empty() || !busy; });
            if (stop || todo.empty()) { cv.notify_all(); return; }
            Str d = std::move(todo.front()); todo.pop_front(); busy++; l.unlock(); Look(d); l.lock(); busy--; if (!busy) cv.notify_all();
        }
    }
    void Pass(std::vector<Str> roots) { todo.assign(roots.begin(), roots.end()); std::vector<std::thread> t; for (int i = 0; i < 8; i++) t.emplace_back([&] { Work(); }); for (auto& x : t) x.join(); }
    bool Good() { for (Str& f : found) if (RightBuild(f)) return true; return false; }
    void Start() {
        boss = std::thread([this] {
            Str run = RunningGame(); if (!run.empty()) Add(run);
            if (!everywhere && !Good()) {                         // the usual places first
                std::vector<Str> r; wchar_t me[32768]; GetModuleFileNameW(nullptr, me, 32768); Str here = Dir(me); if (here.size() > 3) r.push_back(here);
                for (const KNOWNFOLDERID* id : {&FOLDERID_Downloads, &FOLDERID_Desktop, &FOLDERID_Documents}) { wchar_t* p = nullptr; if (SHGetKnownFolderPath(*id, 0, nullptr, &p) == S_OK && _wcsicmp(p, here.c_str())) r.push_back(p); CoTaskMemFree(p); }
                Pass(r);
            }
            if (!stop && (everywhere || !Good())) {                               // then every drive
                std::vector<Str> r; wchar_t b[512]; GetLogicalDriveStringsW(512, b);
                for (wchar_t* p = b; *p; p += wcslen(p) + 1) { UINT t = GetDriveTypeW(p); if (t == DRIVE_FIXED || t == DRIVE_REMOVABLE) r.push_back(p); }
                Pass(r);
            }
            done = true;
        });
    }
    ~Search() { stop = true; { std::lock_guard<std::mutex> l(m); } cv.notify_all(); if (boss.joinable()) boss.join(); }
};

// ---------------------------------------------------------------- the windows
struct Btn { int id; const wchar_t* text; };
static int Ask(const wchar_t* head, const Str& body, std::vector<Btn> links, PCWSTR icon, std::vector<Str>* pick = nullptr, int* picked = nullptr) {
    std::vector<TASKDIALOG_BUTTON> b, r; for (Btn& x : links) b.push_back({x.id, x.text});
    TASKDIALOGCONFIG c = {sizeof c}; c.hInstance = GetModuleHandleW(nullptr); c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT | (links.empty() ? 0 : TDF_USE_COMMAND_LINKS);
    c.pszWindowTitle = kTitle; c.pszMainInstruction = head; c.pszContent = body.c_str(); c.pszMainIcon = icon; c.pButtons = b.data(); c.cButtons = (UINT)b.size(); c.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    if (pick) { for (size_t i = 0; i < pick->size(); i++) r.push_back({(int)(1000 + i), (*pick)[i].c_str()}); c.pRadioButtons = r.data(); c.cRadioButtons = (UINT)r.size(); c.nDefaultRadioButton = 1000; }
    int id = 0, radio = 1000; TaskDialogIndirect(&c, &id, &radio, nullptr); if (picked) *picked = radio - 1000; return id;
}
static HRESULT CALLBACK Searching(HWND w, UINT m, WPARAM wp, LPARAM, LONG_PTR data) {
    Search* s = (Search*)data;
    if (m == TDN_CREATED) SendMessageW(w, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 0);
    if (m == TDN_TIMER) {
        wchar_t n[32], t[128]; wsprintfW(n, L"%d", (int)s->folders); wsprintfW(t, L"Looked in %s folders so far. This can take a minute or two.", n);
        SendMessageW(w, TDM_SET_ELEMENT_TEXT, TDE_CONTENT, (LPARAM)t);
        if (s->done) EndDialog(w, IDOK);
    }
    return S_OK;
}
static bool RunSearch(std::vector<Str>& out) {    // false if cancelled
    Search s; s.Start(); TASKDIALOGCONFIG c = {sizeof c}; c.hInstance = GetModuleHandleW(nullptr); c.pszWindowTitle = kTitle; c.pszMainInstruction = L"Looking for Whiplash on this PC";
    c.pszContent = L"Looked in 0 folders so far. This can take a minute or two."; c.dwFlags = TDF_SHOW_MARQUEE_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION; c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    c.pfCallback = Searching; c.lpCallbackData = (LONG_PTR)&s; int id = 0; TaskDialogIndirect(&c, &id, nullptr, nullptr);
    if (!s.done) return false; s.boss.join(); out = s.found; return true;
}
static bool Browse(std::vector<Str>& out) {
    IFileOpenDialog* d = nullptr; if (CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&d)) != S_OK) return false;
    d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM); d->SetTitle(L"Choose the Whiplash folder"); bool ok = false; IShellItem* i = nullptr; wchar_t* p = nullptr;
    if (d->Show(nullptr) == S_OK && d->GetResult(&i) == S_OK && i->GetDisplayName(SIGDN_FILESYSPATH, &p) == S_OK) { Search s; s.Pass({p}); out = s.found; ok = true; }
    CoTaskMemFree(p); if (i) i->Release(); d->Release(); return ok;
}
// ...\Whiplash\Game\Jazz\Binaries\Win64\x.exe -> ...\Whiplash
static Str Home(const Str& exe) { Str g = Dir(Dir(Dir(Dir(exe)))); return Exists(Dir(g) + L"\\Play Whiplash.bat") ? Dir(g) : g; }
static void Play(const Str& exe) {
    Str h = Home(exe), run = h + L"\\Play Whiplash.bat"; if (!Exists(run)) run = h + L"\\Jazz.exe"; if (!Exists(run)) run = exe;
    ShellExecuteW(nullptr, L"open", run.c_str(), nullptr, Dir(run).c_str(), SW_SHOWNORMAL);
}
static Str Why(DWORD e) {
    if (e == ERROR_CANCELLED) return L"Windows asked for permission and the answer was no, so nothing was changed.";
    if (e == ERROR_ALREADY_EXISTS) return L"There is already a different version.dll in the game folder that did not come from this installer. It was left alone.";
    if (e == ERROR_SHARING_VIOLATION || e == ERROR_USER_MAPPED_FILE) return L"The file is in use. Close Whiplash and try again.";
    if (e == ERROR_VIRUS_INFECTED || e == ERROR_VIRUS_DELETED) return L"The file was removed or blocked right after it was written, most likely by your antivirus. The dev menu is not installed.";
    wchar_t* m = nullptr; FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, (wchar_t*)&m, 0, nullptr);
    Str s = m ? m : L"Something went wrong."; LocalFree(m); return s;
}
enum { bInstall = 101, bRemove, bPlay, bBrowse, bAgain };

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc == 3 && !wcscmp(argv[1], L"/install")) return RightBuild(argv[2]) ? Install(argv[2]) : ERROR_INVALID_PARAMETER;
    if (argc == 3 && !wcscmp(argv[1], L"/remove")) return Remove(argv[2]);
    everywhere = argc == 2 && !wcscmp(argv[1], L"/everywhere");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); std::vector<Str> all; bool look = true;
    for (;;) {
        if (look && !RunSearch(all)) return 0; look = true;
        std::vector<Str> ok; for (Str& f : all) if (RightBuild(f)) ok.push_back(f);
        if (ok.empty()) {
            int a = all.empty() ? Ask(L"Whiplash was not found", L"If you have only just downloaded it, open \"Play Whiplash\" once so it can fetch the game, then search again.", {{bAgain, L"Search again"}, {bBrowse, L"Choose the folder myself"}}, TD_WARNING_ICON)
                                : Ask(L"This is a different version of Whiplash", L"The dev menu is made for version 1.0.0 and would not work with this copy:\n\n" + Home(all[0]) + L"\n\nNothing was changed.", Installed(all[0]) == Same || Installed(all[0]) == Older ? std::vector<Btn>{{bRemove, L"Remove the dev menu"}, {bBrowse, L"Choose another folder"}} : std::vector<Btn>{{bBrowse, L"Choose another folder"}}, TD_WARNING_ICON);
            if (a == bBrowse) { std::vector<Str> n; if (Browse(n)) all = n; look = false; continue; }
            if (a == bRemove) { DWORD e = Do(false, all[0]); Ask(e ? L"The dev menu was not removed" : L"The dev menu is removed", e ? Why(e) : Str(L"The game is back to normal."), {}, e ? TD_ERROR_ICON : TD_INFORMATION_ICON); return e; }
            if (a == bAgain) continue; return 0;
        }
        std::vector<Str> names; bool any = false; for (Str& f : ok) { Have h = Installed(f); any |= h == Same || h == Older; names.push_back(Home(f) + (h == Same ? L"  (dev menu installed)" : h == Older ? L"  (other version of the dev menu installed)" : L"")); }
        std::vector<Btn> b = {{bInstall, any && ok.size() == 1 ? L"Install again\nPuts a fresh copy of the menu in place." : L"Install the dev menu\nAdds one file. None of the game's own files are changed."}}; if (any) b.push_back({bRemove, L"Remove the dev menu"}); b.push_back({bBrowse, L"Choose another folder"});
        int which = 0, a = ok.size() == 1 ? Ask(L"Found Whiplash", names[0], b, TD_INFORMATION_ICON) : Ask(L"Found more than one Whiplash", L"Which one?", b, TD_INFORMATION_ICON, &names, &which);
        if (a == bBrowse) { std::vector<Str> n; if (Browse(n)) all = n; look = false; continue; }
        if (a != bInstall && a != bRemove) return 0;
        Str exe = ok[std::clamp(which, 0, (int)ok.size() - 1)]; look = false;
        while (!RunningGame().empty()) if (MessageBoxW(nullptr, L"Whiplash is running. Close it, then press Retry.", kTitle, MB_RETRYCANCEL | MB_ICONINFORMATION) != IDRETRY) return 0;
        DWORD e = Do(a == bInstall, exe);
        if (e) { Ask(a == bInstall ? L"The dev menu was not installed" : L"The dev menu was not removed", Why(e), {}, TD_ERROR_ICON); continue; }
        if (a == bRemove) { Ask(L"The dev menu is removed", L"The game is back to normal.", {}, TD_INFORMATION_ICON); return 0; }
        if (Ask(L"The dev menu is installed", L"In the game, press:\n\nF1   open or close the menu\nF2   third person\nF3   free camera\nF4   hide the on-screen display\n\nIn the menu, use the arrow keys and Enter to pick, and Tab to change page.\nTo remove it later, run this program again.", {{bPlay, L"Start Whiplash"}}, TD_INFORMATION_ICON) == bPlay) Play(exe);
        return 0;
    }
}
