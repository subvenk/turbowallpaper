cmake_minimum_required(VERSION 3.24)
project(TurboWallpaper VERSION 0.1.1 LANGUAGES CXX RC)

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
target_link_libraries(turbo_playback PUBLIC d3d11 dxgi dcomp mfplat mfreadwrite mfuuid ole32 oleaut32 user32 gdi32)
target_include_directories(turbo_playback PUBLIC src)

add_executable(turbo-smoke src/smoke.cpp)
target_link_libraries(turbo-smoke PRIVATE turbo_playback)

add_library(turbo_control STATIC src/pipe.cpp src/settings.cpp src/catalog.cpp)
target_link_libraries(turbo_control PUBLIC turbo_playback advapi32 shell32 windowsapp winsqlite3)

add_executable(turbowallpaper src/cli.cpp)
target_link_libraries(turbowallpaper PRIVATE turbo_control)

add_executable(turbo-app WIN32 src/app.cpp src/gui.cpp src/app.manifest src/app.rc)
set_target_properties(turbo-app PROPERTIES OUTPUT_NAME "TurboWallpaper.App")
target_include_directories(turbo-app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/assets")
target_link_libraries(turbo-app PRIVATE turbo_control comctl32 dwmapi wtsapi32 uuid)

include(CTest)
if(BUILD_TESTING)
    add_executable(turbo-catalog-tests tests/catalog_tests.cpp)
    target_link_libraries(turbo-catalog-tests PRIVATE turbo_control)
    add_test(NAME catalog COMMAND turbo-catalog-tests)
    find_program(POWERSHELL_EXECUTABLE pwsh REQUIRED)
    add_test(NAME cli COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -File
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_tests.ps1" "$<TARGET_FILE:turbowallpaper>")
    add_executable(turbo-state-tests tests/state_tests.cpp)
    target_link_libraries(turbo-state-tests PRIVATE turbo_control)
    add_test(NAME state COMMAND turbo-state-tests)
    add_executable(turbo-pipe-tests tests/pipe_tests.cpp)
    target_link_libraries(turbo-pipe-tests PRIVATE turbo_control)
    add_test(NAME pipe COMMAND turbo-pipe-tests)
    set_tests_properties(pipe PROPERTIES TIMEOUT 30)
endif()
