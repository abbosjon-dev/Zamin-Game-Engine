# The crash / recovery test's project (Tests/crash_recovery_test.py copies it into a temporary folder): one C++ script
# that fails on purpose during Play, built by the editor (libCrashProbe.so) the first time the project opens.
cmake_minimum_required(VERSION 3.20)
project(CrashProbe LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(NOT TARGET Zamin)
    find_package(Zamin REQUIRED CONFIG)
endif()

file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Source/*.cpp)
zamin_add_game_module(CrashProbe ${GAME_SOURCES})
zamin_target_settings(CrashProbe)
