@echo off
REM Build GodkingMP.asi (client plugin) on Randy Marsh.
REM Run from C:\Users\legen\muse-gpu-work\godking-mods\multiplayer\
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" x64
if errorlevel 1 ( echo VCVARS FAILED & exit /b 1 )
cd /d %~dp0
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
if errorlevel 1 ( echo CMAKE CONFIGURE FAILED & exit /b 1 )
cmake --build build --config Release
if errorlevel 1 ( echo BUILD FAILED & exit /b 1 )
echo BUILD OK
dir build\Release\GodkingMP.asi
