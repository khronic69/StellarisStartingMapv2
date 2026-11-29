@echo off
setlocal
set "STARTMAP_DIR=%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-ChildItem -LiteralPath $env:STARTMAP_DIR -Recurse -File | Unblock-File; exit 0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" -Uninstall %*
set "ERR=%ERRORLEVEL%"
if "%ERR%"=="2" exit /b 0
echo.
pause
exit /b %ERR%
