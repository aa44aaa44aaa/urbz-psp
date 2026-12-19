@echo off
setlocal
cd /d "%~dp0"
echo Compiling Los Urbz: PSP Edition (Windows Preview + Audio)...
g++ -O2 -std=c++17 -Wall -Wextra src\urbz_game.cpp src\platform_win32.cpp -o urbz_pc.exe -lgdi32 -luser32 -lwinmm -static-libgcc -static-libstdc++
if errorlevel 1 (
    echo Build failed!
    exit /b 1
)
echo Build OK -> urbz_pc.exe
