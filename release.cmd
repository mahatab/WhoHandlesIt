@echo off
rem Builds a signed release in dist\:
rem   WhoHandlesIt-<version>-Setup.exe   the installer, with the signed app inside
rem   WhoHandlesIt-<version>-Portable.exe the app on its own
rem   SHA256SUMS.txt
rem   LICENSE.txt                          upload it with the release
rem Both exes also carry LICENSE.txt inside, and setup installs it.
rem
rem Signing uses Azure Artifact Signing (see signing\metadata.json), through
rem signtool from the Windows SDK and Microsoft's signing client:
rem   1. az login, as an account with the "Artifact Signing Certificate Profile
rem      Signer" role on the signing account.
rem   2. set ARTIFACT_SIGNING_DLIB=<folder>\bin\x64\Azure.CodeSigning.Dlib.dll,
rem      from the Microsoft.ArtifactSigning.Client package on nuget.org.
rem   release.cmd unsigned   builds the same files without signing them.
setlocal
cd /d "%~dp0"

for /f "tokens=3" %%v in ('findstr /c:"#define VER_TEXT " src\version.h') do set "VER=%%~v"
if not defined VER (echo The version was not found in src\version.h. & exit /b 1)

set "SIGN=1"
if /i "%~1"=="unsigned" set "SIGN="

if defined SIGN (
    if not exist "%ARTIFACT_SIGNING_DLIB%" (
        echo Set ARTIFACT_SIGNING_DLIB first, or run: release.cmd unsigned
        exit /b 1
    )
    set "SIGNTOOL="
    for /f "delims=" %%s in ('dir /b /s /o:n "%ProgramFiles(x86)%\Windows Kits\10\bin\signtool.exe" 2^>nul ^| findstr /i "\\x64\\"') do set "SIGNTOOL=%%s"
)
if defined SIGN if not defined SIGNTOOL (echo signtool.exe was not found. Install the Windows SDK. & exit /b 1)

call "%~dp0build.cmd" test || exit /b 1

if defined SIGN (
    call :sign bin\WhoHandlesIt.exe || exit /b 1
    rem Setup again, around the signed app
    call "%~dp0build.cmd" setup || exit /b 1
    call :sign bin\WhoHandlesIt-Setup.exe || exit /b 1
)

if not exist dist mkdir dist
copy /y bin\WhoHandlesIt-Setup.exe "dist\WhoHandlesIt-%VER%-Setup.exe" >nul || exit /b 1
copy /y bin\WhoHandlesIt.exe "dist\WhoHandlesIt-%VER%-Portable.exe" >nul || exit /b 1
copy /y LICENSE.txt dist\LICENSE.txt >nul || exit /b 1
powershell -NoProfile -Command "Get-ChildItem dist\WhoHandlesIt-%VER%-*.exe | ForEach-Object { '{0}  {1}' -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.Name } | Set-Content dist\SHA256SUMS.txt -Encoding ascii" || exit /b 1
type dist\SHA256SUMS.txt
echo Release %VER% is in dist\
exit /b 0

:sign
"%SIGNTOOL%" sign /fd SHA256 /tr http://timestamp.acs.microsoft.com /td SHA256 /d "WhoHandlesIt" /du "https://github.com/mahatab/WhoHandlesIt" /dlib "%ARTIFACT_SIGNING_DLIB%" /dmdf signing\metadata.json "%~1" || exit /b 1
"%SIGNTOOL%" verify /pa /tw "%~1" >nul || (echo The signature on %~1 did not verify. & exit /b 1)
echo Signed %~1
exit /b 0
