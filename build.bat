@echo off
rem RyX — build script (Windows 10/11, MSVC or MinGW-w64 g++)
setlocal
cd /d "%~dp0"

where cl >nul 2>nul
if not errorlevel 1 (
    cl /nologo /std:c++17 /O2 /EHsc /MT /W4 ryx_cli.cpp /Fe:RyX.exe ws2_32.lib winmm.lib iphlpapi.lib shell32.lib
    if errorlevel 1 exit /b 1
    echo built RyX.exe with MSVC
    exit /b 0
)

where g++ >nul 2>nul
if not errorlevel 1 (
    g++ -std=c++17 -O2 -Wall -Wextra -static -s -o RyX.exe ryx_cli.cpp -lws2_32 -lwinmm -liphlpapi -lshell32
    if errorlevel 1 exit /b 1
    echo built RyX.exe with g++
    exit /b 0
)

echo No C++ compiler found. Install Visual Studio Build Tools or put w64devkit g++ on PATH.
exit /b 1
