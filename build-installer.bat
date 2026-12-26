@echo off
rem Builds the one-file installer. Run build.bat first if devmenu.cpp changed.
cd /d "%~dp0installer"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
rc /nologo installer.rc || exit /b 1
cl /nologo /std:c++20 /O2 /EHsc /MT /W3 /DUNICODE installer.cpp installer.res "/Fe:..\Whiplash Dev Menu Installer.exe" /link /NOLOGO /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
del installer.obj installer.res 2>nul
