# zamin-release (docs/Release.md): a standalone program - it links the release kit and libsodium statically, not
# libZamin.so, so the updater runs whatever engine version is (or is not) installed.
add_executable(zamin-release zamin_release.cpp)
target_link_libraries(zamin-release PRIVATE ZaminReleaseKit)
target_include_directories(zamin-release PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(zamin-release PRIVATE ZAMIN_RELEASE_ENGINE_VERSION="${PROJECT_VERSION}")
add_dependencies(zamin-release ZaminBuildInfo)
zamin_target_settings(zamin-release)
