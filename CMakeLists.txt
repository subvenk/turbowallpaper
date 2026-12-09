cmake_minimum_required(VERSION 3.24)
project(TurboWallpaper VERSION 0.1.0 LANGUAGES CXX RC)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "TurboWallpaper requires MSVC and an x64 Windows SDK.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/W4> $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)

add_library(turbo_playback STATIC src/desktop.cpp src/video.cpp)
target_link_libraries(turbo_playback PUBLIC d3d11 dxgi dcomp mfplat mfuuid ole32 oleaut32 user32 gdi32)
target_include_directories(turbo_playback PUBLIC src)

add_executable(turbo-smoke src/smoke.cpp)
target_link_libraries(turbo-smoke PRIVATE turbo_playback)
