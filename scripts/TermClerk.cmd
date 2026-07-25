@echo off
setlocal EnableExtensions
rem Launch TermClerk in a console (Windows Terminal if available).
set "APPDIR=%~dp0"
set "EXE=%APPDIR%termclerk.exe"
if not exist "%EXE%" (
  echo termclerk.exe not found next to this launcher:
  echo   %EXE%
  pause
  exit /b 1
)

rem Default workspace = user profile; change later with /cd inside the app.
cd /d "%USERPROFILE%"

where wt >nul 2>&1
if %ERRORLEVEL%==0 (
  start "" wt -d "%CD%" -- "%EXE%" %*
  exit /b 0
)

"%EXE%" %*
if errorlevel 1 pause
exit /b %ERRORLEVEL%
