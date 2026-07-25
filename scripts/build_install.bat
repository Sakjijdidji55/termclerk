@echo off
setlocal
set PATH=C:\msys64\ucrt64\bin;%PATH%
cd /d "%~dp0.."
if not exist build mkdir build
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe
if errorlevel 1 exit /b 1
cmake --build build -j %NUMBER_OF_PROCESSORS%
if errorlevel 1 exit /b 1
if not exist bin mkdir bin
copy /Y build\termclerk.exe bin\termclerk.exe >nul
echo.
echo Built: %cd%\bin\termclerk.exe
if not exist "%USERPROFILE%\.local\bin" mkdir "%USERPROFILE%\.local\bin"
copy /Y bin\termclerk.exe "%USERPROFILE%\.local\bin\termclerk.exe" >nul
echo Installed: %USERPROFILE%\.local\bin\termclerk.exe
endlocal
