@echo off
setlocal
set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo Visual Studio 2022 x64 tools were not found.
    exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0"

if not exist out mkdir out
cl /nologo /MT /O2 /W3 /LD /D_CRT_SECURE_NO_WARNINGS galaxy.c map.c bind.c decode.c /Foout\ /Fe:out\startmap.dll /link gdi32.lib user32.lib kernel32.lib
if errorlevel 1 exit /b 1
cl /nologo /MT /O2 /W3 /LD /D_CRT_SECURE_NO_WARNINGS proxy.c /Foout\ /Fe:out\version.dll /link kernel32.lib
if errorlevel 1 exit /b 1

set "PKG=out\StellarisStartingMap"
if exist "%PKG%" rmdir /s /q "%PKG%"
mkdir "%PKG%\startingmap"
copy /y out\version.dll "%PKG%\version.dll" >nul
copy /y out\startmap.dll "%PKG%\startingmap\startmap.dll" >nul
copy /y install.ps1 "%PKG%\install.ps1" >nul
copy /y install.bat "%PKG%\install.bat" >nul
copy /y uninstall.bat "%PKG%\uninstall.bat" >nul
copy /y ..\README.md "%PKG%\README.md" >nul

set "SMOKE=%TEMP%\stellaris-startmap-smoke"
if exist "%SMOKE%" rmdir /s /q "%SMOKE%"
mkdir "%SMOKE%\startingmap"
copy /y out\version.dll "%SMOKE%\version.dll" >nul
copy /y out\startmap.dll "%SMOKE%\startingmap\startmap.dll" >nul
cl /nologo /MT /O2 /W3 /D_CRT_SECURE_NO_WARNINGS smoke.c /Foout\ /Fe:"%SMOKE%\smoke.exe" /link version.lib user32.lib
if errorlevel 1 exit /b 1
"%SMOKE%\smoke.exe"
if errorlevel 1 exit /b 1
powershell -NoProfile -Command "if (Test-Path 'out\StellarisStartingMap.zip') { Remove-Item 'out\StellarisStartingMap.zip' -Force }; Compress-Archive -Path 'out\StellarisStartingMap\*' -DestinationPath 'out\StellarisStartingMap.zip'"
if errorlevel 1 exit /b 1
echo packaged %CD%\out\StellarisStartingMap
exit /b 0
