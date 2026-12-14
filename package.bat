@echo off
rem ================================================================
rem VideoPlayer source package: build-required files only, zero compression.
rem Output: VideoPlayer-src-yyyyMMddHHmm.zip in the project root.
rem Third-party sources (FFmpeg/libass/libvips) live in E:\source + vcpkg
rem and are never packed. build\, *.ini and temp scripts are excluded.
rem
rem -mx0  = store, no compression
rem -mcu=on = store file names as UTF-8 (default uses the local codepage and
rem            Chinese names turn into mojibake on another machine)
rem ASCII-only on purpose: a UTF-8 .bat with Chinese text gets mangled by cmd,
rem so the Chinese doc names are matched with *.md instead of being spelled out.
rem ================================================================
setlocal
cd /d "%~dp0"

for /f %%i in ('powershell -NoProfile -Command "Get-Date -Format yyyyMMddHHmm"') do set TS=%%i
set OUT=VideoPlayer-src-%TS%.zip

if exist "%OUT%" del /q "%OUT%"

7z a -tzip -mx0 -mcu=on "%OUT%" CMakeLists.txt VideoPlayer.ico *.md *.bat build-libmpv.ps1 src\*
if errorlevel 1 goto fail

rem Static libs, path kept identical to what CMakeLists.txt expects:
rem   mpv\build-static\libmpv.a  and  mpv\build-static\subprojects\libplacebo\src\libplacebo.a
rem Unzip then build.bat works without rebuilding mpv.
7z a -tzip -mx0 -mcu=on "%OUT%" "mpv\build-static\libmpv.a" "mpv\build-static\subprojects\libplacebo\src\libplacebo.a"
if errorlevel 1 goto fail

echo.
echo [OK] %OUT%
endlocal
exit /b 0

:fail
echo.
echo [FAIL] 7z packaging failed
endlocal
exit /b 1