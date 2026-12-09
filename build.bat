@echo off
rem Builds the Team Buddies native port.
rem   build.bat            recompile the game from the disc image and build everything
rem   build.bat misses     the same, and also turn the code logged in build\misses.txt into native code (development
rem                        only: such a build may differ from the other platforms' and then cannot play online with them)
rem   build.bat runtime    rebuild only the runtime (reuses the recompiled game code)
rem   build.bat sdl        test build: the SDL3 platform layer and SDL GPU (Vulkan) renderer that Linux runs,
rem                        as build\TeamBuddiesSDL.exe (not shipped; needs the recompiled game code)
rem The disc image is looked up next to this folder ("..\Team Buddies.cue") unless DISC is set. GEN (the recompiled
rem code's folder, default generated), RECOMP_FLAGS (e.g. --no-patches) and SEEDS (the hand-written seeds file,
rem default extra_seeds.txt) and GAME (the game's file name: TeamBuddiesEU for the European disc, which the launcher
rem starts for that disc) can be set too; the build output always goes to build\, so the two games can share it
rem (docs/BUILDING.md).
setlocal enabledelayedexpansion
set ROOT=%~dp0
if "%DISC%"=="" set "DISC=%ROOT%..\Team Buddies.cue"
if "%GEN%"=="" set "GEN=%ROOT%generated"
if "%SEEDS%"=="" set "SEEDS=%ROOT%extra_seeds.txt"
if "%GAME%"=="" set "GAME=TeamBuddies"
rem the objects of the runtime and of the recompiled code, per game
set "OBJ=%ROOT%build\obj"
set "GENOBJ=%ROOT%build\gen"
if /i not "%GAME%"=="TeamBuddies" set "OBJ=%ROOT%build\obj-%GAME%"
if /i not "%GAME%"=="TeamBuddies" set "GENOBJ=%ROOT%build\gen-%GAME%"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools"
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" (echo Visual Studio 2022 Build Tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
where cl >nul 2>nul || (echo cl.exe not found & exit /b 1)

if not exist "%ROOT%build" mkdir "%ROOT%build"
if not exist "%OBJ%" mkdir "%OBJ%"
if not exist "%GENOBJ%" mkdir "%GENOBJ%"
if not exist "%GEN%" mkdir "%GEN%"

set CFLAGS=/nologo /std:c++17 /EHsc /O2 /Z7 /bigobj /utf-8 /W3 /wd4100 /wd4244 /wd4267 /wd4996 /DNDEBUG /I"%ROOT%runtime" /I"%GEN%"

if /i "%1"=="runtime" goto runtime
if /i "%1"=="launcher" goto launcher
if /i "%1"=="sdl" goto sdl

echo === building recompiler
cl %CFLAGS% "%ROOT%recomp\recomp.cpp" /Fo"%OBJ%\\" /Fe"%ROOT%build\recomp.exe" || exit /b 1

echo === recompiling game code from "%DISC%"
del /q "%GEN%\*.cpp" 2>nul
set SEEDARGS=
if exist "%SEEDS%" set SEEDARGS=!SEEDARGS! "%SEEDS%"
if exist "%ROOT%build\misses.txt" if /i "%1"=="misses" set SEEDARGS=!SEEDARGS! "%ROOT%build\misses.txt"
if exist "%ROOT%build\misses.txt" if /i not "%1"=="misses" echo note: build\misses.txt left out, "build.bat misses" adds it
"%ROOT%build\recomp.exe" %RECOMP_FLAGS% "%DISC%" "%GEN%" !SEEDARGS! || exit /b 1

echo === compiling recompiled code (this takes a while)
del /q "%GENOBJ%\*.obj" 2>nul
cl %CFLAGS% /MP /c "%GEN%\*.cpp" /Fo"%GENOBJ%\\" || exit /b 1

:runtime
call :shaders || exit /b 1
echo === compiling runtime
cl %CFLAGS% /I"%ROOT%third_party\SDL3\include" /MP /c "%ROOT%runtime\*.cpp" /Fo"%OBJ%\\" || exit /b 1
del /q "%OBJ%\recomp.obj" 2>nul

rc /nologo /fo "%ROOT%build\game.res" "%ROOT%runtime\game.rc" || exit /b 1

echo === linking
rem /PDBALTPATH: the exe names only its .pdb file, not the folder it was built in
link /nologo /DEBUG /PDBALTPATH:%%_PDB%% /OUT:"%ROOT%build\%GAME%.exe" /STACK:33554432 /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /MANIFEST:EMBED /MANIFESTINPUT:"%ROOT%runtime\game.manifest" "%OBJ%\*.obj" "%GENOBJ%\*.obj" "%ROOT%build\game.res" "%ROOT%third_party\SDL3\lib\x64\SDL3.lib" || exit /b 1
rem only when newer: the launcher or the game may have the old one open, and copying over it fails
xcopy /d /y /q "%ROOT%third_party\SDL3\lib\x64\SDL3.dll" "%ROOT%build\" >nul || exit /b 1
echo === done: %ROOT%build\%GAME%.exe

:launcher
echo === building launcher
if not exist "%ROOT%build\launcher" mkdir "%ROOT%build\launcher"
rem objects of renamed or removed sources would be linked in too
del /q "%ROOT%build\launcher\*.obj" 2>nul
cl %CFLAGS% /I"%ROOT%third_party\SDL3\include" /MP /c "%ROOT%launcher\*.cpp" "%ROOT%runtime\settings.cpp" "%ROOT%runtime\tbmap.cpp" /Fo"%ROOT%build\launcher\\" || exit /b 1
rc /nologo /fo "%ROOT%build\launcher\launcher.res" "%ROOT%launcher\launcher.rc" || exit /b 1
link /nologo /DEBUG /PDBALTPATH:%%_PDB%% /OUT:"%ROOT%build\TeamBuddiesLauncher.exe" /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "%ROOT%build\launcher\*.obj" "%ROOT%build\launcher\launcher.res" "%ROOT%third_party\SDL3\lib\x64\SDL3.lib" user32.lib gdi32.lib || exit /b 1
xcopy /d /y /q "%ROOT%third_party\SDL3\lib\x64\SDL3.dll" "%ROOT%build\" >nul || exit /b 1
echo === done: %ROOT%build\TeamBuddiesLauncher.exe
exit /b 0

:sdl
echo === compiling runtime (SDL3 platform layer, SDL GPU renderer)
if not exist "%ROOT%build\sdl" mkdir "%ROOT%build\sdl"
del /q "%ROOT%build\sdl\*.obj" 2>nul
set SDLSRC=
for %%f in ("%ROOT%runtime\*.cpp") do (
    set "n=%%~nxf"
    if /i not "!n!"=="platform.cpp" if /i not "!n!"=="gpu_d3d11.cpp" if /i not "!n!"=="netplay_ui.cpp" if /i not "!n!"=="icon_atlas.cpp" set SDLSRC=!SDLSRC! "%%f"
)
for %%f in ("%ROOT%runtime\sdl\*.cpp") do set SDLSRC=!SDLSRC! "%%f"
cl %CFLAGS% /I"%ROOT%third_party\SDL3\include" /MP /c !SDLSRC! /Fo"%ROOT%build\sdl\\" || exit /b 1
rc /nologo /fo "%ROOT%build\game.res" "%ROOT%runtime\game.rc" || exit /b 1
link /nologo /DEBUG /PDBALTPATH:%%_PDB%% /OUT:"%ROOT%build\TeamBuddiesSDL.exe" /STACK:33554432 /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /MANIFEST:EMBED "%ROOT%build\sdl\*.obj" "%GENOBJ%\*.obj" "%ROOT%build\game.res" "%ROOT%third_party\SDL3\lib\x64\SDL3.lib" user32.lib || exit /b 1
xcopy /d /y /q "%ROOT%third_party\SDL3\lib\x64\SDL3.dll" "%ROOT%build\" >nul || exit /b 1
echo === done: %ROOT%build\TeamBuddiesSDL.exe
exit /b 0

rem the precompiled Direct3D shaders must be made from the HLSL the game embeds: the game would skip stale ones and
rem compile at start (seconds), so a build with them stops here
:shaders
for %%s in (gpu present) do (
    set "HS="
    set "DS=none"
    for /f "tokens=3" %%h in ('findstr /b /i /c:"#define %%s_HLSL_SHA256 " "%ROOT%runtime\shaders\%%s_hlsl.inc"') do set "HS=%%~h"
    if exist "%ROOT%runtime\shaders\%%s_dxbc.inc" (
        for /f "tokens=3" %%h in ('findstr /b /i /c:"#define %%s_DXBC_SHA256 " "%ROOT%runtime\shaders\%%s_dxbc.inc"') do set "DS=%%~h"
        if not "!DS!"=="!HS!" (
            echo error: runtime\shaders\%%s_dxbc.inc was not made from the HLSL in runtime\shaders\%%s_hlsl.inc
            echo        run tools\build_shaders.py ^(it needs fxc.exe from the Windows SDK^), then build again
            exit /b 1
        )
    ) else echo note: no runtime\shaders\%%s_dxbc.inc, the game compiles those shaders at start ^(tools\build_shaders.py makes it^)
)
exit /b 0
