@echo off
setlocal
REM Graphical installer launcher. Prefer running from a packed dist folder
REM where termclerk.exe sits next to this script.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0TermClerkSetup.ps1" -PayloadDir "%~dp0"
set ERR=%ERRORLEVEL%
if %ERR% neq 0 (
  echo.
  echo Installer exited with code %ERR%.
  pause
)
endlocal
exit /b %ERR%
