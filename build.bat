@echo off
rem ============================================================================
rem  OpenREC - the one build script
rem
rem    build.bat                  compile 64-bit  -> build\OpenREC.exe       (to run / test)
rem    build.bat x86              compile 32-bit  -> build-x86\OpenREC.exe
rem    build.bat clean debug      options can be combined (clean = rebuild from scratch)
rem    build.bat release          clean x64 + x86 builds, then the portable zips to share:
rem                               dist\OpenREC-<version>-win-x64.zip / -win-x86.zip
rem    build.bat release x64      only one architecture
rem
rem  Compiling: finds Visual Studio (MSVC) and CMake (installs CMake with winget if missing),
rem  downloads the pinned third-party sources into third_party\ (Dear ImGui, Aften), then
rem  configures and builds with CMake + MSVC. x86 needs Windows 10+ and has no PawnIO sensors.
rem ============================================================================
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"
rem Windows' own tar (bsdtar): it reads and writes .zip. Run from Git Bash, a bare tar.exe is GNU
rem tar, which cannot open the downloaded .zip files and writes a plain tar under a .zip name.
set "TAR=%SystemRoot%\System32\tar.exe"

rem ---- release: compile both architectures from scratch and zip them ----------
set "RELEASE="
set "REL_ARCHES="
for %%A in (%*) do (
    if /i "%%A"=="release" set "RELEASE=1"
    if /i "%%A"=="x64" set "REL_ARCHES=!REL_ARCHES! x64"
    if /i "%%A"=="x86" set "REL_ARCHES=!REL_ARCHES! x86"
)
if defined RELEASE goto :release

set "IMGUI_VER=v1.91.9"
set "IMGUI_URL=https://github.com/ocornut/imgui/archive/refs/tags/%IMGUI_VER%.zip"
set "VKH_VER=v1.4.304"
set "VKH_URL=https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/%VKH_VER%.zip"
set "DETOURS_VER=v4.0.1"
set "DETOURS_URL=https://github.com/microsoft/Detours/archive/refs/tags/%DETOURS_VER%.zip"
set "AFTEN_VER=0.0.8"
set "AFTEN_URL=https://downloads.sourceforge.net/project/aften/aften/%AFTEN_VER%/aften-%AFTEN_VER%.tar.bz2"
set "AFTEN_SHA256=87CC847233BB92FBD5BED49E2CDD6932BB58504AEAEFBFD20ECFBEB9532F0C0A"
set "BUILD_TYPE=Release"
set "BUILD_DIR=build"
set "ARCH=x64"
set "CLEAN="

for %%A in (%*) do (
    if /i "%%A"=="clean" set "CLEAN=1"
    if /i "%%A"=="debug" set "BUILD_TYPE=Debug"
    if /i "%%A"=="x86" (
        set "ARCH=x86"
        set "BUILD_DIR=build-x86"
    )
)
if defined CLEAN (
    echo [build] Cleaning %BUILD_DIR%
    if exist "%BUILD_DIR%" rmdir /s /q "%BUILD_DIR%"
)

rem ---- 1. Toolchain ---------------------------------------------------------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [build] ERROR: vswhere.exe not found. Install "Visual Studio 2022" or "Build Tools for Visual Studio 2022"
    echo         with the "Desktop development with C++" workload, then run this script again.
    exit /b 1
)
set "VSINSTALL="
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%I"
if not defined VSINSTALL (
    echo [build] ERROR: no MSVC C++ toolchain found. Add the "Desktop development with C++" workload.
    exit /b 1
)
if "%ARCH%"=="x86" (
    call "%VSINSTALL%\VC\Auxiliary\Build\vcvarsall.bat" x64_x86 >nul
) else (
    call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul
)
if errorlevel 1 (
    echo [build] ERROR: could not initialise the MSVC environment.
    exit /b 1
)

where cmake >nul 2>nul
if errorlevel 1 (
    if exist "%VSINSTALL%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" (
        set "PATH=%VSINSTALL%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;!PATH!"
    ) else (
        echo [build] CMake not found, installing with winget...
        winget install --id Kitware.CMake -e --accept-source-agreements --accept-package-agreements
        set "PATH=%ProgramFiles%\CMake\bin;!PATH!"
        where cmake >nul 2>nul || (echo [build] ERROR: CMake install failed. & exit /b 1)
    )
)

rem ---- 2. Third-party dependencies -----------------------------------------
if not exist "third_party\imgui\imgui.cpp" (
    echo [build] Downloading Dear ImGui %IMGUI_VER%...
    if not exist third_party mkdir third_party
    curl.exe -L --fail -o third_party\imgui.zip "%IMGUI_URL%" || (echo [build] ERROR: download failed. & exit /b 1)
    "%TAR%" -xf third_party\imgui.zip -C third_party || (echo [build] ERROR: extraction failed. & exit /b 1)
    if exist third_party\imgui rmdir /s /q third_party\imgui
    ren "third_party\imgui-%IMGUI_VER:~1%" imgui || (echo [build] ERROR: could not rename ImGui folder. & exit /b 1)
    del /q third_party\imgui.zip
)

rem Vulkan-Headers (Apache-2.0, header only): the game-capture hook is also a Vulkan layer.
if not exist "third_party\vulkan-headers\include\vulkan\vk_layer.h" (
    echo [build] Downloading Vulkan-Headers %VKH_VER%...
    if not exist third_party mkdir third_party
    curl.exe -L --fail -o third_party\vulkan-headers.zip "%VKH_URL%" || (echo [build] ERROR: Vulkan-Headers download failed. & exit /b 1)
    "%TAR%" -xf third_party\vulkan-headers.zip -C third_party || (echo [build] ERROR: Vulkan-Headers extraction failed. & exit /b 1)
    if exist third_party\vulkan-headers rmdir /s /q third_party\vulkan-headers
    ren "third_party\Vulkan-Headers-%VKH_VER:~1%" vulkan-headers || (echo [build] ERROR: could not rename the Vulkan-Headers folder. & exit /b 1)
    del /q third_party\vulkan-headers.zip
)

rem Microsoft Detours (MIT): the game-capture hook detours Direct3D 9's Present (its vtables are per device).
if not exist "third_party\detours\src\detours.cpp" (
    echo [build] Downloading Detours %DETOURS_VER%...
    if not exist third_party mkdir third_party
    curl.exe -L --fail -o third_party\detours.zip "%DETOURS_URL%" || (echo [build] ERROR: Detours download failed. & exit /b 1)
    "%TAR%" -xf third_party\detours.zip -C third_party || (echo [build] ERROR: Detours extraction failed. & exit /b 1)
    if exist third_party\detours rmdir /s /q third_party\detours
    ren "third_party\Detours-%DETOURS_VER:~1%" detours || (echo [build] ERROR: could not rename the Detours folder. & exit /b 1)
    del /q third_party\detours.zip
)

rem Aften (free AC-3 encoder, LGPL-2.1) - built as aften.dll, the fallback when Windows has no
rem Dolby Digital encoder. Pinned release, checked by SHA-256.
if not exist "third_party\aften\libaften\a52enc.c" (
    echo [build] Downloading Aften %AFTEN_VER%...
    if not exist third_party mkdir third_party
    curl.exe -L --fail -o third_party\aften.tar.bz2 "%AFTEN_URL%" || (echo [build] ERROR: Aften download failed. & exit /b 1)
    for /f "usebackq delims=" %%H in (`powershell -NoProfile -Command "(Get-FileHash 'third_party\aften.tar.bz2' -Algorithm SHA256).Hash"`) do set "AFTEN_GOT=%%H"
    if /i not "!AFTEN_GOT!"=="%AFTEN_SHA256%" (
        echo [build] ERROR: Aften checksum mismatch ^(!AFTEN_GOT!^).
        del /q third_party\aften.tar.bz2
        exit /b 1
    )
    "%TAR%" -xf third_party\aften.tar.bz2 -C third_party || (echo [build] ERROR: Aften extraction failed. & exit /b 1)
    if exist third_party\aften rmdir /s /q third_party\aften
    ren "third_party\aften-%AFTEN_VER%" aften || (echo [build] ERROR: could not rename the Aften folder. & exit /b 1)
    del /q third_party\aften.tar.bz2
)

rem ---- 3. Configure and build ----------------------------------------------
set "VS_ARCH=x64"
if "%ARCH%"=="x86" set "VS_ARCH=Win32"
echo [build] Configuring (%BUILD_TYPE%, %ARCH%)...
cmake -S . -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=%BUILD_TYPE% || (
    rem Ninja missing: fall back to the Visual Studio generator.
    cmake -S . -B "%BUILD_DIR%" -G "Visual Studio 17 2022" -A %VS_ARCH% || (echo [build] ERROR: configure failed. & exit /b 1)
)
echo [build] Compiling...
cmake --build "%BUILD_DIR%" --config %BUILD_TYPE% || (echo [build] ERROR: compile failed. & exit /b 1)
rem ffmpeg.exe runs as its own process (MKV/MOV/AVI/WebM and MP3 conversion): it sits next to OpenREC.exe.
if exist "third_party\ffmpeg\ffmpeg.exe" copy /y "third_party\ffmpeg\ffmpeg.exe" "%BUILD_DIR%\" >nul
if exist "third_party\ffmpeg\ffplay.exe" copy /y "third_party\ffmpeg\ffplay.exe" "%BUILD_DIR%\" >nul

echo.
set "EXE=%BUILD_DIR%\OpenREC.exe"
if not exist "%EXE%" set "EXE=%BUILD_DIR%\%BUILD_TYPE%\OpenREC.exe"
echo [build] OK: %CD%\%EXE%
if not defined IN_RELEASE echo [build] To make the zips to share, run: build.bat release
endlocal
exit /b 0

rem ---- release -----------------------------------------------------------------
:release
for /f "tokens=3" %%V in ('findstr /c:"#define OPENREC_VERSION_STR" src\version.h') do set "VER=%%~V"
if not defined VER (echo [release] ERROR: version not found in src\version.h & exit /b 1)
if "%REL_ARCHES%"=="" set "REL_ARCHES=x64 x86"
if not exist dist mkdir dist
set "IN_RELEASE=1"

rem Build every architecture first: each zip also gets the other one's game-capture hook (a 64-bit
rem OpenREC records 32-bit games through openrec-hook32.dll + openrec-inject32.exe, and the reverse).
for %%A in (%REL_ARCHES%) do (
    if /i "%%A"=="x64" (set "BARG=") else (set "BARG=x86")
    echo [release] Building %%A from scratch...
    call "%~f0" clean !BARG! || (echo [release] ERROR: %%A build failed. & exit /b 1)
)

for %%A in (%REL_ARCHES%) do (
    if /i "%%A"=="x64" (set "BDIR=build") else (set "BDIR=build-x86")
    set "NAME=OpenREC-%VER%-win-%%A"
    set "STAGE=dist\!NAME!"
    rem Someone may have run the portable copy from here: keep its settings.ini (it is put back
    rem after zipping, so it never ends up in the zip).
    if exist "!STAGE!\settings.ini" copy /y "!STAGE!\settings.ini" "dist\!NAME!.settings.keep" >nul
    rem ... and its presets folder (moved aside, then back after zipping)
    if exist "dist\!NAME!.presets.keep" (echo [release] ERROR: dist\!NAME!.presets.keep exists from an earlier run; move it back first. & exit /b 1)
    if exist "!STAGE!\presets" move "!STAGE!\presets" "dist\!NAME!.presets.keep" >nul || (echo [release] ERROR: could not keep !STAGE!\presets. & exit /b 1)
    if exist "!STAGE!" rmdir /s /q "!STAGE!"
    if exist "!STAGE!" if exist "dist\!NAME!.presets.keep" move "dist\!NAME!.presets.keep" "!STAGE!\presets" >nul
    if exist "!STAGE!" (echo [release] ERROR: !STAGE! is in use ^(is OpenREC running from it?^). & exit /b 1)
    mkdir "!STAGE!\licenses"
    copy /y "!BDIR!\OpenREC.exe" "!STAGE!\" >nul
    for %%F in ("!BDIR!\aften.dll") do if exist "%%~F" copy /y "%%~F" "!STAGE!\" >nul
    rem game capture hook + injector, both architectures (whichever builds exist)
    for %%F in (build\openrec-hook64.dll build\openrec-inject64.exe build-x86\openrec-hook32.dll build-x86\openrec-inject32.exe) do (
        if exist "%%~F" copy /y "%%~F" "!STAGE!\" >nul
    )
    if exist "third_party\aften\COPYING" copy /y "third_party\aften\COPYING" "!STAGE!\licenses\Aften-LGPL-2.1.txt" >nul
    rem ffmpeg.exe (container conversion, MP3) and its notice
    if exist "third_party\ffmpeg\ffmpeg.exe" copy /y "third_party\ffmpeg\ffmpeg.exe" "!STAGE!\" >nul
    if exist "third_party\ffmpeg\ffplay.exe" copy /y "third_party\ffmpeg\ffplay.exe" "!STAGE!\" >nul
    if exist "third_party\ffmpeg\NOTICE.txt" copy /y "third_party\ffmpeg\NOTICE.txt" "!STAGE!\licenses\ffmpeg-NOTICE.txt" >nul
    copy /y "packaging\OpenREC.portable" "!STAGE!\" >nul
    copy /y "packaging\README.txt" "!STAGE!\" >nul
    copy /y "third_party\imgui\LICENSE.txt" "!STAGE!\licenses\Dear-ImGui-MIT.txt" >nul
    copy /y "third_party\pawnio\COPYING" "!STAGE!\licenses\PawnIO-modules-LGPL-2.1.txt" >nul
    if exist "third_party\vulkan-headers\LICENSES\MIT.txt" copy /y "third_party\vulkan-headers\LICENSES\MIT.txt" "!STAGE!\licenses\Vulkan-Headers-MIT.txt" >nul
    if exist "third_party\detours\LICENSE.md" copy /y "third_party\detours\LICENSE.md" "!STAGE!\licenses\Detours-MIT.txt" >nul
    for %%F in (packaging\licenses\*.txt) do copy /y "%%~F" "!STAGE!\licenses\" >nul

    if exist "dist\!NAME!.zip" del /q "dist\!NAME!.zip"
    "%TAR%" --format=zip -c -f "dist\!NAME!.zip" -C dist "!NAME!" || (echo [release] ERROR: zip failed. & exit /b 1)
    if exist "dist\!NAME!.settings.keep" move /y "dist\!NAME!.settings.keep" "!STAGE!\settings.ini" >nul
    if exist "dist\!NAME!.presets.keep" move "dist\!NAME!.presets.keep" "!STAGE!\presets" >nul
)
echo.
echo [release] OK:
for %%A in (%REL_ARCHES%) do echo     %CD%\dist\OpenREC-%VER%-win-%%A.zip
endlocal
exit /b 0
