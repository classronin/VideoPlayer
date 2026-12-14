# 构建自包含 libmpv-2.dll（六个 DLL -> 一个）
# 产物: mpv\build-msvc\mpv-2.dll （部署时改名 libmpv-2.dll）
#
# 前置:
#   scoop: llvm / ninja / meson / pkgconf / cmake
#   vcpkg x64-windows-static: ffmpeg libass dav1d shaderc spirv-cross lcms2 harfbuzz
#                             freetype fontconfig fribidi libunibreak
#   源码: mpv\  与  libplacebo\ ；并建联接 mpv\subprojects\libplacebo -> ..\..\libplacebo
#   注意: meson 自带 python 需要 jinja2（见下方 Prepare-Python 段，一次性）
$ErrorActionPreference = 'Stop'

$root  = 'E:\GitHub\C\VideoPlayer'
$mpv   = Join-Path $root 'mpv'
$vcpkg = 'E:\Programs\vcpkg\installed\x64-windows-static'
$vs    = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
$llvm  = 'E:\Scoop\apps\llvm\current\bin'
$pcs   = "$vcpkg\lib\pkgconfig"

# ---- 1. 准备: spirv-cross-c-shared.pc 别名（vcpkg 只提供 spilv-cross-c.pc）----
$alias = Join-Path $mpv '.pc-alias'
New-Item -ItemType Directory -Force -Path $alias | Out-Null
@"
Name: spirv-cross-c-shared
Description: C API for SPIRV-Cross
Version: 0.68.0
Libs: -L$($vcpkg -replace '\\','/')/lib -lspirv-cross-c -lspirv-cross-cpp -lspirv-cross-glsl -lspirv-cross-reflect -lspirv-cross-util -lspirv-cross-msl -lspirv-cross-hlsl -lspirv-cross-core
Cflags: -I$($vcpkg -replace '\\','/')/include/spirv_cross
"@ | Set-Content "$alias\spirv-cross-c-shared.pc" -Encoding ascii

# ---- 2. 准备: libplacebo 作为 subproject ----
New-Item -ItemType Directory -Force -Path "$mpv\subprojects" | Out-Null
if (-not (Test-Path "$mpv\subprojects\libplacebo")) {
    cmd /c "mklink /J `"$mpv\subprojects\libplacebo`" `"$root\libplacebo`"" | Out-Null
}

# ---- 3. 准备: native file（clang + lld-link + 静态 CRT）----
@'
[binaries]
c = 'clang'
cpp = 'clang++'
ar = 'llvm-lib'
windres = 'llvm-rc'
strip = 'llvm-strip'
c_ld = 'lld-link'
cpp_ld = 'lld-link'

[built-in options]
b_vscrt = 'mt'
c_args = ['--target=x86_64-pc-windows-msvc', '-D_CRT_SECURE_NO_WARNINGS']
cpp_args = ['--target=x86_64-pc-windows-msvc', '-D_CRT_SECURE_NO_WARNINGS']
'@ | Set-Content "$mpv\native-msvc.ini" -Encoding ascii

# ---- 4. 配置 + 编译 ----
$cmd = @"
call "$vs" >nul
set "PATH=$llvm;%PATH%"
set "PKG_CONFIG_PATH=$alias;$pcs"
cd /d $mpv
if not exist build-msvc\build.ninja (
  meson setup build-msvc --native-file native-msvc.ini --wrap-mode=nodownload ^
    -Ddefault_library=shared -Dlibmpv=true -Dcplayer=false -Dgpl=false -Dtests=false ^
    -Djavascript=disabled -Dlua=disabled -Dvapoursynth=disabled -Dsubrandr=disabled ^
    -Dlibarchive=disabled -Drubberband=disabled -Dwayland=disabled -Dx11=disabled -Ddrm=disabled ^
    -Dd3d11=enabled -Dshaderc=enabled -Dspirv-cross=enabled -Dvulkan=disabled -Dlibavdevice=disabled ^
    -Dlibplacebo:opengl=disabled -Dlibplacebo:demos=false -Dlibplacebo:tests=false ^
    -Dlibplacebo:bench=false -Dlibplacebo:libdovi=disabled -Dlibplacebo:unwind=disabled ^
    -Dlibplacebo:vulkan=disabled
)
meson setup build-msvc --reconfigure --clearcache >nul
ninja -C build-msvc mpv-2.dll
"@
cmd /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed" }

$out = "$mpv\build-msvc\mpv-2.dll"
Get-Item $out | ForEach-Object { "OK: $($_.FullName)  $([math]::Round($_.Length/1MB,2)) MB" }