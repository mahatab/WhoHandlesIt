@echo off
rem Builds bin\WinHandlesPopup.exe, bin\WinHandlesPopup-Setup.exe and
rem bin\engine_tests.exe (64-bit).
rem   build.cmd         build
rem   build.cmd test    build, then run the tests
rem   build.cmd setup   only build setup again, around bin\WinHandlesPopup.exe as
rem                     it is now (release.cmd uses this after signing the app)
setlocal
cd /d "%~dp0"

where cl >nul 2>nul && if /i "%VSCMD_ARG_TGT_ARCH%"=="x64" goto build

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto novs
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto novs
rem vcvars64.bat itself expects to find vswhere.exe on the PATH.
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

:build
if not exist bin mkdir bin
if not exist obj mkdir obj

set CFLAGS=/nologo /std:c11 /W4 /WX /O2 /MT /Zi /GS /guard:cf /utf-8 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A000006 /Isrc /Foobj\ /Fdobj\
set LFLAGS=/link /INCREMENTAL:NO /OPT:REF /DYNAMICBASE /NXCOMPAT /guard:cf
set ENGINELIBS=ntdll.lib psapi.lib advapi32.lib user32.lib

set APPSOURCES=src\main.c src\popup.c src\apps.c src\describe.c src\files.c src\explorer.c src\settings.c src\log.c src\engine.c src\shell.c src\ui.c
set SETUPLIBS=advapi32.lib user32.lib gdi32.lib gdiplus.lib dwmapi.lib uxtheme.lib comctl32.lib shell32.lib ole32.lib uuid.lib
set APPLIBS=user32.lib gdi32.lib gdiplus.lib dwmapi.lib uxtheme.lib comctl32.lib shell32.lib ole32.lib oleaut32.lib version.lib rstrtmgr.lib wintrust.lib crypt32.lib

if /i "%~1"=="setup" goto setup

rc /nologo /fo obj\app.res src\app.rc || exit /b 1
cl %CFLAGS% %APPSOURCES% obj\app.res /Febin\WinHandlesPopup.exe %LFLAGS% /SUBSYSTEM:WINDOWS /MANIFEST:NO %ENGINELIBS% %APPLIBS% || exit /b 1
cl %CFLAGS% tests\engine_tests.c src\engine.c src\shell.c src\describe.c src\files.c /Febin\engine_tests.exe %LFLAGS% /SUBSYSTEM:CONSOLE %ENGINELIBS% ws2_32.lib user32.lib shell32.lib ole32.lib || exit /b 1
call :setup || exit /b 1
echo Built bin\WinHandlesPopup.exe and bin\WinHandlesPopup-Setup.exe

if /i "%~1"=="test" (
    bin\engine_tests.exe || exit /b 1
)
exit /b 0

rem Setup carries the app inside it, as a resource.
:setup
if not exist obj\payload mkdir obj\payload
copy /y bin\WinHandlesPopup.exe obj\payload\WinHandlesPopup.exe >nul || exit /b 1
rc /nologo /fo obj\setup.res src\setup.rc || exit /b 1
cl %CFLAGS% src\setup.c src\shell.c src\ui.c obj\setup.res /Febin\WinHandlesPopup-Setup.exe %LFLAGS% /SUBSYSTEM:WINDOWS /MANIFEST:NO %SETUPLIBS% || exit /b 1
exit /b 0

:novs
echo Visual Studio with the "Desktop development with C++" workload is required.
exit /b 1
