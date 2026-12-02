cmake_minimum_required(VERSION 3.25)

# 第三方库由 vcpkg（manifest 模式，见 vcpkg.json）提供，静态链接。
# vcpkg 位置：环境变量 VCPKG_ROOT，否则为与本项目同级的 ../vcpkg
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{VCPKG_ROOT})
        set(_vcpkg_root "$ENV{VCPKG_ROOT}")
    else()
        set(_vcpkg_root "${CMAKE_CURRENT_SOURCE_DIR}/../vcpkg")
    endif()
    set(CMAKE_TOOLCHAIN_FILE "${_vcpkg_root}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "")
endif()
set(VCPKG_TARGET_TRIPLET x64-windows-static CACHE STRING "")
set(VCPKG_INSTALLED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg_installed" CACHE STRING "")

project(picv VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# 静态链接 CRT：不依赖 VC++ 运行库，也少加载几个 DLL
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(libjpeg-turbo CONFIG REQUIRED)
find_package(SPNG CONFIG REQUIRED)
find_package(PNG REQUIRED)
find_package(GIF REQUIRED)
find_package(WebP CONFIG REQUIRED)
find_package(libavif CONFIG REQUIRED)
find_package(libheif CONFIG REQUIRED)
find_package(lcms2 CONFIG REQUIRED)
find_package(libraw CONFIG REQUIRED)
find_package(lunasvg CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
# libjxl 只提供 pkg-config，直接找库文件
foreach(lib jxl jxl_threads jxl_cms hwy brotlidec brotlienc brotlicommon)
    find_library(PICV_LIB_${lib} NAMES ${lib} REQUIRED)
    list(APPEND PICV_JXL_LIBS ${PICV_LIB_${lib}})
endforeach()

add_executable(picv WIN32
    src/main.cpp
    src/main_window.cpp
    src/renderer.cpp
    src/animation_player.cpp
    src/clipboard.cpp
    src/export.cpp
    src/folder.cpp
    src/formats.cpp
    src/gdi_painter.cpp
    src/image_cache.cpp
    src/print.cpp
    src/save_dialog.cpp
    src/probe.cpp
    src/register.cpp
    src/shell_ops.cpp
    src/timeline.cpp
    src/wallpaper.cpp
    src/decode/decoder.cpp
    src/decode/color.cpp
    src/decode/exif.cpp
    src/decode/pixel_ops.cpp
    src/decode/decode_jpeg.cpp
    src/decode/decode_png.cpp
    src/decode/decode_apng.cpp
    src/decode/decode_gif.cpp
    src/decode/decode_webp.cpp
    src/decode/decode_avif.cpp
    src/decode/decode_heif.cpp
    src/decode/decode_jxl.cpp
    src/decode/decode_raw.cpp
    src/decode/decode_psd.cpp
    src/decode/decode_svg.cpp
    src/decode/decode_wic.cpp
    src/encode/encoder.cpp
    src/picv.manifest
    src/picv.rc
)

target_compile_definitions(picv PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    PICV_VERSION="${PROJECT_VERSION}")
target_compile_options(picv PRIVATE /utf-8 /W4 /permissive-)
# DirectWrite 只在显示信息面板/提示时才用到：延迟加载，不拖慢启动
target_link_options(picv PRIVATE /DELAYLOAD:dwrite.dll)
target_link_libraries(picv PRIVATE
    d3d11 dxgi d2d1 windowscodecs dwmapi msimg32 shlwapi winmm dwrite delayimp comctl32
    $<IF:$<TARGET_EXISTS:libjpeg-turbo::turbojpeg>,libjpeg-turbo::turbojpeg,libjpeg-turbo::turbojpeg-static>
    $<IF:$<TARGET_EXISTS:spng::spng>,spng::spng,spng::spng_static>
    PNG::PNG
    GIF::GIF
    WebP::webp WebP::webpdemux WebP::libwebpmux
    avif
    heif
    ${PICV_JXL_LIBS}
    lcms2::lcms2
    libraw::raw_r
    lunasvg::lunasvg
    ZLIB::ZLIB
)
