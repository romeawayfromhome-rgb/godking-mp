@echo off
REM Build GodkingMPServer.exe (dedicated server, no game dependency) on Randy Marsh.
REM Run from C:\Users\legen\muse-gpu-work\godking-mods\multiplayer\
REM Output: GodkingMPServer.exe in this folder.
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x64
if errorlevel 1 ( echo VCVARS FAILED & exit /b 1 )
cd /d %~dp0
cl /EHsc /O2 /std:c++17 /W3 /D_WIN32_WINNT=0x0601 /DWIN32_LEAN_AND_MEAN GodkingMPServer.cpp ws2_32.lib /Fe:GodkingMPServer.exe
if errorlevel 1 ( echo BUILD FAILED & exit /b 1 )
echo BUILD OK
dir GodkingMPServer.exe
