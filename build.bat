@echo off
rem ================================================================
rem VideoPlayer build: Release x64, static CRT (/MT), static FFmpeg/libass/vips.
rem Use the VS generator: the default Ninja picks mingw64 GNU 15.2 and the
rem static libs fail to link.
rem (ASCII only on purpose: cmd parses .bat with the ANSI codepage, so a
rem  UTF-8 file with Chinese comments gets mangled and its lines get executed.)
rem ================================================================
setlocal
cd /d "%~dp0"

set VCPKG_TOOLCHAIN=E:/Programs/vcpkg/scripts/buildsystems/vcpkg.cmake

if exist build goto build

echo [1/2] configure
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_TOOLCHAIN_FILE="%VCPKG_TOOLCHAIN%" -DVCPKG_TARGET_TRIPLET=x64-windows-static
if errorlevel 1 goto fail

:build
echo [2/2] build
rem an exe still running holds the output file and the link fails with LNK1104
taskkill /f /im VideoPlayer.exe >nul 2>&1
cmake --build build --config Release
if errorlevel 1 goto fail

echo.
echo [OK] build\Release\VideoPlayer.exe
endlocal
exit /b 0

:fail
echo.
echo [FAIL] build failed
endlocal
exit /b 1