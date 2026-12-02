cmake_minimum_required(VERSION 3.25)
project(picv LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# 静态链接 CRT：不依赖 VC++ 运行库，也少加载几个 DLL
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(picv WIN32
    src/main.cpp
    src/main_window.cpp
    src/renderer.cpp
    src/decode_wic.cpp
    src/folder.cpp
    src/formats.cpp
    src/gdi_painter.cpp
    src/image_cache.cpp
    src/shell_ops.cpp
    src/timeline.cpp
    src/picv.manifest
)

target_compile_definitions(picv PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(picv PRIVATE /utf-8 /W4 /permissive-)
target_link_libraries(picv PRIVATE d3d11 dxgi d2d1 windowscodecs dwmapi msimg32 shlwapi)
