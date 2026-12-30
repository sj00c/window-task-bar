@echo off
rem Builds build\TaskDeck.exe and packs it with install.cmd into build\TaskDeck-<version>.zip.
rem Needs the C++ x64 tools and a Windows 11 SDK, from Visual Studio 2022 or its Build Tools.
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo Visual Studio C++ x64 tools not found & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
for /f "tokens=3" %%v in ('findstr VERSION_TEXT src\version.h') do set "VERSION=%%~v"

if exist build rmdir /s /q build
mkdir build\TaskDeck || exit /b 1
rc /nologo /fo build\app.res src\app.rc || exit /b 1
cl /nologo /std:c++20 /permissive- /utf-8 /EHsc /O2 /GL /MT /W4 /WX /sdl /guard:cf /external:anglebrackets /external:W0 ^
  /DUNICODE /D_UNICODE /DNOMINMAX src\main.cpp build\app.res /Fobuild\ /Fe:build\TaskDeck.exe ^
  /link /SUBSYSTEM:WINDOWS /LTCG /WX /Brepro /guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0x800 /MANIFEST:EMBED /MANIFESTINPUT:src\app.manifest ^
  user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib shlwapi.lib shcore.lib comctl32.lib comdlg32.lib imm32.lib pdh.lib ^
  d2d1.lib dwrite.lib dxgi.lib dxguid.lib dwmapi.lib windowscodecs.lib winhttp.lib CoreMessaging.lib windowsapp.lib || exit /b 1

copy /y build\TaskDeck.exe build\TaskDeck >nul && copy /y install.cmd build\TaskDeck >nul && copy /y LICENSE build\TaskDeck\LICENSE.txt >nul || exit /b 1
tar -a -c -f "build\TaskDeck-%VERSION%.zip" -C build TaskDeck || exit /b 1
echo Built build\TaskDeck-%VERSION%.zip
