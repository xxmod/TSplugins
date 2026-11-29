cmake_minimum_required(VERSION 3.16)
project(ts3_steam_game_status LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/utf-8 /W4 /WX)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(steam_game_status_core STATIC
    src/nickname_formatter.cpp
    src/config.cpp
    src/idle_detector.cpp
    src/process_detector.cpp
    src/rules_updater.cpp
    src/steam_appinfo.cpp
    src/steam_detector.cpp
    src/state_controller.cpp
)
target_include_directories(steam_game_status_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(steam_game_status_core PUBLIC UNICODE _UNICODE)

add_library(steam_game_status_win64 SHARED
    src/plugin.cpp
)
set_target_properties(steam_game_status_win64 PROPERTIES PREFIX "")
target_include_directories(steam_game_status_win64 PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ts3client-pluginsdk/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ts3client-pluginsdk/src
)
target_link_libraries(steam_game_status_win64 PRIVATE
    steam_game_status_core
    advapi32
    user32
    shell32
    winhttp
    winmm
)

add_executable(steam_game_status_tests
    tests/unit_tests.cpp
)
target_link_libraries(steam_game_status_tests PRIVATE
    steam_game_status_core
    advapi32
    user32
    winhttp
    winmm
)
