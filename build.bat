@echo off
rem Builds version.dll (the dev menu) with Visual Studio 2026.
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cl /nologo /std:c++20 /O2 /EHa /MT /W3 /LD devmenu.cpp /Fe:version.dll /link /NOLOGO /INCREMENTAL:NO || exit /b 1
del devmenu.obj version.exp version.lib 2>nul
