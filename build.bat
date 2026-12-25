@echo off
rem Devasa build script for Windows (MSVC).
rem SPDX-License-Identifier: GPL-3.0-only
rem Usage: build.bat [release ^| debug ^| test ^| cover ^| clean]
rem Requires Visual Studio 2019+ or the free "Build Tools for Visual Studio"
rem with the "Desktop development with C++" workload. No other dependencies.

setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"

rem The program's name; must match src\version.h and the .rc file names.
set "APP_EXE=Devasa"
set "OUT=build\windows"

set "MODE=%~1"
if "%MODE%"=="" set "MODE=release"

if /i "%MODE%"=="clean" (
    if exist %OUT% rmdir /s /q %OUT%
    echo Cleaned.
    exit /b 0
)
for %%m in (release debug test cover) do if /i "%MODE%"=="%%m" goto mode_ok
echo usage: build.bat [release ^| debug ^| test ^| cover ^| clean]
exit /b 1
:mode_ok

rem --- Locate the compiler -------------------------------------------------
where cl >nul 2>nul
if not errorlevel 1 goto have_cl

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vs
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto no_vs
call "%VSDIR%\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul
if errorlevel 1 goto no_vs
where cl >nul 2>nul
if errorlevel 1 goto no_vs

:have_cl
if not exist %OUT%\obj mkdir %OUT%\obj
if not exist %OUT%\gen mkdir %OUT%\gen

set "CORE=src\core\rcbuf.c src\core\sha1.c src\core\http.c src\core\ws.c src\core\pcm.c src\core\png.c src\core\qr.c src\core\icon.c src\core\h264.c src\core\mp4.c src\core\proto.c"
set "ENGINE=src\engine\os.c src\engine\netif.c src\engine\server.c %OUT%\gen\client_page.c"
set "NETLIBS=ws2_32.lib iphlpapi.lib"
set "WARN=/W4 /wd4100 /wd4996"
set "COMMON=/nologo /std:c11 /utf-8 %WARN% /Isrc /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN"

if /i "%MODE%"=="cover" (
    rem Draws docs\images\cover.png, the README banner and social preview.
    if not exist docs\images mkdir docs\images
    cl %COMMON% /O2 tools\mkcover.c src\core\icon.c src\core\qr.c src\core\png.c src\core\rcbuf.c /Fo:%OUT%\obj\ /Fe:%OUT%\mkcover.exe /link user32.lib gdi32.lib >%OUT%\mkcover_build.log
    if errorlevel 1 ( type %OUT%\mkcover_build.log & echo Cover tool build failed. & exit /b 1 )
    %OUT%\mkcover.exe docs\images\cover.png
    if errorlevel 1 exit /b 1
    echo Done: docs\images\cover.png
    exit /b 0
)

if /i "%MODE%"=="debug" (
    set "OPT=/Od /Zi /MTd /D_DEBUG"
    set "LOPT=/DEBUG"
) else (
    set "OPT=/O2 /MT /GS /guard:cf /DNDEBUG"
    set "LOPT=/OPT:REF /OPT:ICF /GUARD:CF"
)

rem --- The web page, built into the program -------------------------------
echo [1/5] Embedding the web page...
cl /nologo /O2 /W4 /wd4996 tools\embed.c /Fo:%OUT%\obj\ /Fe:%OUT%\embed.exe >%OUT%\embed_build.log
if errorlevel 1 ( type %OUT%\embed_build.log & echo Embed tool build failed. & exit /b 1 )
%OUT%\embed.exe web\client.html rc_client_page %OUT%\gen\client_page.c
if errorlevel 1 ( echo Embedding failed. & exit /b 1 )

rem --- Tests (core, and the engine over a loopback socket) -----------------
echo [2/5] Building and running tests...
cl %COMMON% %OPT% tests\test_main.c tests\test_core.c tests\test_engine.c %CORE% %ENGINE% /Fo:%OUT%\obj\ /Fe:%OUT%\test_%APP_EXE%.exe /link %LOPT% %NETLIBS% >%OUT%\test_build.log
if errorlevel 1 ( type %OUT%\test_build.log & echo Test build failed. & exit /b 1 )
%OUT%\test_%APP_EXE%.exe
if errorlevel 1 ( echo Tests failed. & exit /b 1 )
if /i "%MODE%"=="test" exit /b 0

rem --- Icon -----------------------------------------------------------------
echo [3/5] Drawing the icon...
cl /nologo /O2 /W4 /wd4996 /Isrc tools\mkicon.c src\core\icon.c src\core\png.c src\core\rcbuf.c /Fo:%OUT%\obj\ /Fe:%OUT%\mkicon.exe >%OUT%\mkicon_build.log
if errorlevel 1 ( type %OUT%\mkicon_build.log & echo Icon tool build failed. & exit /b 1 )
%OUT%\mkicon.exe %OUT%\%APP_EXE%.ico
if errorlevel 1 ( echo Icon generation failed. & exit /b 1 )

rem --- Resources ------------------------------------------------------------
echo [4/5] Compiling resources...
rc /nologo /i %OUT% /i src /fo %OUT%\%APP_EXE%.res src\platform\win32\%APP_EXE%.rc
if errorlevel 1 ( echo Resource compilation failed. & exit /b 1 )

rem --- Application ----------------------------------------------------------
echo [5/5] Building %APP_EXE%.exe...
set "APP=src\platform\win32\main.c src\platform\win32\settings.c src\platform\win32\install.c src\platform\win32\util.c src\platform\win32\pipeline.c src\platform\win32\capture.c src\platform\win32\venc_mf.c src\platform\win32\gpu_scale.c src\platform\win32\audio_wasapi.c src\platform\win32\inject.c"
set "LIBS=%NETLIBS% user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib comctl32.lib advapi32.lib dwmapi.lib msimg32.lib d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib mfreadwrite.lib ksuser.lib avrt.lib uuid.lib dxguid.lib strmiids.lib winmm.lib"
cl %COMMON% %OPT% %APP% %CORE% %ENGINE% %OUT%\%APP_EXE%.res /Fo:%OUT%\obj\ /Fe:%OUT%\%APP_EXE%.exe /link %LOPT% /SUBSYSTEM:WINDOWS /MANIFEST:NO %LIBS%
if errorlevel 1 ( echo Build failed. & exit /b 1 )

echo.
echo Done: %OUT%\%APP_EXE%.exe
exit /b 0

:no_vs
echo error: MSVC was not found.
echo Install "Build Tools for Visual Studio" with the C++ workload, or run this
echo script from a "x64 Native Tools Command Prompt for VS".
exit /b 1
