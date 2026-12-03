# The engine's own release package (docs/Release.md): `cmake --install <build> --component Engine --prefix <folder>` and
# `cmake --build <build> --target package` (CPack, a .tar.gz). The layout is flat, like an exported game's: the
# programs and libZamin.so side by side (RUNPATH $ORIGIN only - the folder can be anywhere), Resources/, a few
# compiler-free sample projects in Projects/ (the editor's launcher lists them), LICENSE, THIRD_PARTY_LICENSES and
# release-manifest.json (every file's size and SHA-256, written last by zamin-release). Signing is a separate step with a
# key that never enters the build (zamin-release sign; CPack signs when ZAMIN_RELEASE_SIGNING_KEY names the key file).

include(${PROJECT_SOURCE_DIR}/cmake/ThirdPartyLicenses.cmake)
zamin_check_third_party_licenses()
set(ZAMIN_THIRD_PARTY_LICENSES ${CMAKE_BINARY_DIR}/THIRD_PARTY_LICENSES)
zamin_write_third_party_licenses(${ZAMIN_THIRD_PARTY_LICENSES})

# Sample projects in the package: only ones that need no C++ compiler (Visual Script and data); the installed package
# carries no C++ SDK yet (docs/Release.md#limits).
set(ZAMIN_PACKAGE_SAMPLES "Brookside2D;Brookside3D;LanternKeeper;BeaconPass" CACHE STRING "Sample projects installed with the engine")

install(TARGETS Zamin LIBRARY DESTINATION . COMPONENT Engine)
if(TARGET ZaminPlayer)
    install(TARGETS ZaminPlayer RUNTIME DESTINATION . COMPONENT Engine)
endif()
if(TARGET ZaminEditor)
    install(TARGETS ZaminEditor RUNTIME DESTINATION . COMPONENT Engine)
endif()
install(TARGETS zamin-release RUNTIME DESTINATION . COMPONENT Engine)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/Resources/ DESTINATION Resources COMPONENT Engine)
install(FILES ${PROJECT_SOURCE_DIR}/LICENSE ${ZAMIN_THIRD_PARTY_LICENSES} DESTINATION . COMPONENT Engine)
foreach(sample IN LISTS ZAMIN_PACKAGE_SAMPLES)
    if(EXISTS ${PROJECT_SOURCE_DIR}/Projects/${sample})
        install(DIRECTORY ${PROJECT_SOURCE_DIR}/Projects/${sample} DESTINATION Projects COMPONENT Engine
            PATTERN ".zamin" EXCLUDE PATTERN "Build" EXCLUDE PATTERN "Binaries" EXCLUDE PATTERN "*.zsceneb" EXCLUDE)
    endif()
endforeach()
# Last (CMP0082: the install rules run in the order they are declared): the manifest of everything above, after any
# strip (cmake --install --strip, CPACK_STRIP_FILES) - so the hashes are those of the files that ship.
install(CODE "
set(_zm_root \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}\")
execute_process(COMMAND \"$<TARGET_FILE:zamin-release>\" manifest \"\${_zm_root}\" RESULT_VARIABLE _zm_result)
if(NOT _zm_result EQUAL 0)
    message(FATAL_ERROR \"zamin-release manifest failed in \${_zm_root}\")
endif()
" COMPONENT Engine)

# ---- CPack: Zamin-<version>-linux-x86_64.tar.gz
set(CPACK_PACKAGE_NAME "Zamin")
set(CPACK_PACKAGE_VENDOR "Zamin Engine")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Zamin Engine: the editor, the player and the release tool")
set(CPACK_SYSTEM_NAME "linux-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_GENERATOR "TGZ")
set(CPACK_SOURCE_GENERATOR "")
set(CPACK_STRIP_FILES TRUE)
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
set(CPACK_RESOURCE_FILE_LICENSE ${PROJECT_SOURCE_DIR}/LICENSE)
set(CPACK_PACKAGE_CHECKSUM SHA256)
# Only the Engine component: the vendor libraries' own install rules (their headers, static libraries) stay out.
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};Zamin;Engine;/")
# Signs the staged package before it is archived (cmake/CPackSign.cmake): the key file from ZAMIN_RELEASE_SIGNING_KEY.
set(CPACK_PRE_BUILD_SCRIPTS ${PROJECT_SOURCE_DIR}/cmake/CPackSign.cmake)
set(CPACK_ZAMIN_RELEASE_TOOL ${CMAKE_BINARY_DIR}/bin/zamin-release)
include(CPack)
