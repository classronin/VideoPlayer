cmake_minimum_required(VERSION 3.21)
project(VideoPlayer CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------- FFmpeg (vcpkg, static) ----------------
find_package(FFMPEG REQUIRED)

# ---------------- libvips (vcpkg, static, via pkgconf) -----
# 直接用 vcpkg 自带的 pkgconf 取静态链接行，避免 FindPkgConfig 的探测问题
set(PKGCONF_EXE "E:/Programs/vcpkg/installed/x64-windows/tools/pkgconf/pkgconf.exe")
set(VIPS_PC_PATH "${VCPKG_INSTALLED_DIR}/x64-windows-static/lib/pkgconfig")

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "PKG_CONFIG_PATH=${VIPS_PC_PATH}"
          "${PKGCONF_EXE}" --static --libs vips
  OUTPUT_VARIABLE VIPS_LIBS_RAW OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_VARIABLE VIPS_LIBS_ERR RESULT_VARIABLE VIPS_RC)
if(NOT VIPS_RC EQUAL 0)
  message(FATAL_ERROR "pkgconf 取 libvips 链接参数失败: ${VIPS_LIBS_ERR}")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "PKG_CONFIG_PATH=${VIPS_PC_PATH}"
          "${PKGCONF_EXE}" --cflags vips
  OUTPUT_VARIABLE VIPS_CFLAGS_RAW OUTPUT_STRIP_TRAILING_WHITESPACE)

set(VIPS_LIBS "")
set(VIPS_INCLUDE_DIRS "")
set(VIPS_DEFINES "")
string(REPLACE " " ";" _vips_tokens "${VIPS_LIBS_RAW} ${VIPS_CFLAGS_RAW}")
foreach(t IN LISTS _vips_tokens)
  if(t MATCHES "^-L(.+)$")
    link_directories("${CMAKE_MATCH_1}")
  elseif(t MATCHES "^-l(.+)$")
    list(APPEND VIPS_LIBS "${CMAKE_MATCH_1}")
  elseif(t MATCHES "^-I(.+)$")
    list(APPEND VIPS_INCLUDE_DIRS "${CMAKE_MATCH_1}")
  elseif(t MATCHES "^-D(.+)$")
    list(APPEND VIPS_DEFINES "${CMAKE_MATCH_1}")
  endif()
endforeach()
message(STATUS "libvips libs: ${VIPS_LIBS}")

# ---------------- libmpv（自编静态库，全静态进 exe） ----------------
# mpv 用 clang + lld-link + MSVC ABI 编成 MSVC 归档（扩展名 .a，内容是 .lib），
# 这里直接链，不再需要 libmpv-2.dll 与另外 5 个运行时 DLL。
set(MPV_BUILD "${CMAKE_CURRENT_SOURCE_DIR}/mpv/build-static")
foreach(_f "${MPV_BUILD}/libmpv.a" "${MPV_BUILD}/subprojects/libplacebo/src/libplacebo.a")
  if(NOT EXISTS "${_f}")
    message(FATAL_ERROR "缺静态库：${_f}\n先跑 mpv 静态构建（参数见 README.md「构建」节）")
  endif()
endforeach()

# ---------------- sources ----------------
add_executable(VideoPlayer
  src/main.cpp
  src/Util.cpp
  src/Db.cpp
  src/Mpv.cpp
  src/Gfx.cpp
  src/Player.cpp
  src/Hud.cpp
  src/Ruler.cpp
  src/Render2D.cpp
  src/Settings.cpp
  src/Shot.cpp
  src/Sub.cpp
  src/App.cpp
  src/AppSettings.cpp
  src/AppView.cpp
  src/AppPlayback.cpp
  src/AppOverlay.cpp
  src/AppRender.cpp
  src/ClassRonin_QRData.cpp
  src/VideoPlayer.rc
)

target_compile_definitions(VideoPlayer PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
  WINVER=0x0A00 _WIN32_WINNT=0x0A00)

target_compile_options(VideoPlayer PRIVATE
  /utf-8 /W3 /permissive- /EHsc /MP /Gy /Gw /O2)

target_link_options(VideoPlayer PRIVATE /OPT:REF /OPT:ICF /INCREMENTAL:NO)
if(VP_SIZE_MAP)
  target_link_options(VideoPlayer PRIVATE "/MAP:${CMAKE_BINARY_DIR}/size.map")
endif()

target_include_directories(VideoPlayer PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/src/mpv
  ${FFMPEG_INCLUDE_DIRS}
  ${VIPS_INCLUDE_DIRS}
  # sqlite3.h（vcpkg x64-windows-static）：VideoPlayer.db 用
  ${VCPKG_INSTALLED_DIR}/x64-windows-static/include)

target_compile_definitions(VideoPlayer PRIVATE ${VIPS_DEFINES})

target_link_libraries(VideoPlayer PRIVATE
  # mpv 静态库 -> libplacebo -> 第三方，顺序按依赖链排（link.exe 会反复解析，顺序不致命，
  # 但按依赖先后排能少扫几轮）
  "${MPV_BUILD}/libmpv.a"
  "${MPV_BUILD}/subprojects/libplacebo/src/libplacebo.a"
  ${FFMPEG_LIBRARIES}
  ${VIPS_LIBS}
  # 字幕：libass(vcpkg static) + 它在 Windows 上实打实的依赖（端口开了 fontconfig/unibreak，
  # freetype 又带 brontli/bzip2/png），gdi32 是 Win32 字体提供者硬依赖
  ass harfbuzz fribidi fontconfig freetype unibreak libexpatMT
  brotlidec brotlicommon bz2 zlib libpng16 gdi32
  # mpv 的 shader 管线：shaderc 编 GLSL->SPIR-V，spirv-cross 转回 HLSL 给 D3D11
  shaderc shaderc_util glslang SPIRV-Tools SPIRV-Tools-opt
  spirv-cross-c spirv-cross-core spirv-cross-cpp spirv-cross-glsl
  spirv-cross-hlsl spirv-cross-msl spirv-cross-reflect spirv-cross-util
  # libplacebo 的其它可选依赖（lcms2 色彩管理、curl、图片编解码）
  lcms2 libcurl dav1d vpx vpl libwebp libwebpmux libsharpyuv jpeg iconv
  # Windows SDK
  d3d11 dxgi d3dcompiler windowscodecs dwmapi shcore ole32 oleaut32 uuid avrt winmm shlwapi comdlg32 imm32
  # VideoPlayer.db：vcpkg 静态 sqlite3（不产生 DLL，发布物仍是 exe + ini + db）
  sqlite3
  ws2_32 bcrypt ncrypt crypt32 iphlpapi secur32 shell32 version uxtheme
  # 静态进 exe 才需要补的三件：mpv 用 PathCch* 规范化路径、opengl32 的 wgl 符号、
  # 以及 osdep/win32_smtc.cpp 的 C++/WinRT 激活工厂（windowsapp.lib）
  pathcch opengl32 windowsapp)

set_target_properties(VideoPlayer PROPERTIES OUTPUT_NAME "VideoPlayer" WIN32_EXECUTABLE TRUE)

# 全静态：不再需要拷贝任何 DLL。发布物就是 VideoPlayer.exe + VideoPlayer.ini。