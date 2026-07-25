@echo off
setlocal EnableExtensions
set "PATH=C:\msys64\ucrt64\bin;%PATH%"
cd /d "%~dp0.."
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0pack_installer.ps1"
exit /b %ERRORLEVEL%
