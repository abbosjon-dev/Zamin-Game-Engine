# The SpinnerTools editor plugin (docs/Plugins.md): built with the engine (Projects/PluginWorkshop), or on its own:
#   cmake -S Plugins/SpinnerTools -B Plugins/SpinnerTools/Build -DZamin_DIR=<engine build folder>
#   cmake --build Plugins/SpinnerTools/Build
cmake_minimum_required(VERSION 3.20)
project(SpinnerTools LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
if(NOT TARGET Zamin)
    find_package(Zamin REQUIRED CONFIG)
endif()

zamin_add_plugin(SpinnerTools Source/SpinnerTools.cpp)
zamin_target_settings(SpinnerTools)
