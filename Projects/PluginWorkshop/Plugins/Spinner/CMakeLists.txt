# The Spinner plugin (docs/Plugins.md): built with the engine (Projects/PluginWorkshop), or on its own against an
# engine build folder:
#   cmake -S Plugins/Spinner -B Plugins/Spinner/Build -DZamin_DIR=<engine build folder> && cmake --build Plugins/Spinner/Build
# The library goes to Plugins/Spinner/Binaries/libSpinner.so, the file Spinner.zplugin names.
cmake_minimum_required(VERSION 3.20)
project(Spinner LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
if(NOT TARGET Zamin)
    find_package(Zamin REQUIRED CONFIG)
endif()

zamin_add_plugin(Spinner Source/Spinner.cpp)
zamin_target_settings(Spinner)
