# The engine's own release package (docs/Release.md): `cmake --install <build> --component Engine --prefix <folder>` and
# `cmake --build <build> --target package` (CPack, a .tar.gz). The layout is flat, like an exported game's: the
# programs and libZamin.so side by side (RUNPATH $ORIGIN only - the folder can be anywhere), Resources/, a few
# compiler-free sample projects in Projects/ (the editor's launcher lists them), LICENSE, THIRD_PARTY_LICENSES and
# release-manifest.json (every file's size and SHA-256, written last by zamin-release). Signing is a separate step with a
# key that never enters the build (zamin-release sign; CPack signs when ZAMIN_RELEASE_SIGNING_KEY names the key file).
# Distribution formats (docs/Release.md#distribution-formats): `cpack -G DEB` (the package_deb target) makes
# zamin_<version>_amd64.deb - the same folder under /opt/zamin plus the Desktop component (absolute paths under /usr: the
# /usr/bin links, the desktop entry, icons, the .zproject MIME type); Tools/release/make_appimage.py (package_appimage)
# makes an AppImage or, without appimagetool, the AppDir.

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

# ---- the Desktop component: only for the .deb (CPack installs it with DESTDIR set; never part of the .tar.gz). The
# links in /usr/bin point at the engine's folder; the desktop entry opens .zproject files (MIME type
# application/x-zamin-project) in the editor.
set(ZAMIN_PACKAGE_MAINTAINER "Zamin Engine <abbosjon-dev@users.noreply.github.com>" CACHE STRING "The .deb package's Maintainer field")
set(_zm_linux ${PROJECT_SOURCE_DIR}/Tools/release/linux)
install(FILES ${_zm_linux}/zamin-editor.desktop DESTINATION /usr/share/applications COMPONENT Desktop EXCLUDE_FROM_ALL)
install(FILES ${_zm_linux}/zamin-project.xml DESTINATION /usr/share/mime/packages COMPONENT Desktop EXCLUDE_FROM_ALL)
install(FILES ${_zm_linux}/zamin-editor.metainfo.xml DESTINATION /usr/share/metainfo COMPONENT Desktop EXCLUDE_FROM_ALL)
install(FILES ${_zm_linux}/lintian-overrides DESTINATION /usr/share/lintian/overrides RENAME zamin COMPONENT Desktop EXCLUDE_FROM_ALL)
foreach(_zm_size 16 32 48 64 128 256)
    install(FILES ${_zm_linux}/icons/zamin-editor-${_zm_size}.png DESTINATION /usr/share/icons/hicolor/${_zm_size}x${_zm_size}/apps
        RENAME zamin-editor.png COMPONENT Desktop EXCLUDE_FROM_ALL)
    install(FILES ${_zm_linux}/icons/application-x-zamin-project-${_zm_size}.png DESTINATION /usr/share/icons/hicolor/${_zm_size}x${_zm_size}/mimetypes
        RENAME application-x-zamin-project.png COMPONENT Desktop EXCLUDE_FROM_ALL)
endforeach()
install(FILES ${_zm_linux}/icons/zamin-editor.svg DESTINATION /usr/share/icons/hicolor/scalable/apps COMPONENT Desktop EXCLUDE_FROM_ALL)
install(FILES ${_zm_linux}/icons/application-x-zamin-project.svg DESTINATION /usr/share/icons/hicolor/scalable/mimetypes COMPONENT Desktop EXCLUDE_FROM_ALL)
install(CODE "
foreach(_zm_link zamin-editor:ZaminEditor zamin-player:ZaminPlayer zamin-release:zamin-release)
    string(REPLACE \":\" \";\" _zm_pair \"\${_zm_link}\")
    list(GET _zm_pair 0 _zm_name)
    list(GET _zm_pair 1 _zm_program)
    file(MAKE_DIRECTORY \"\$ENV{DESTDIR}/usr/bin\")
    file(CREATE_LINK \"\${CMAKE_INSTALL_PREFIX}/\${_zm_program}\" \"\$ENV{DESTDIR}/usr/bin/\${_zm_name}\" SYMBOLIC)
endforeach()
" COMPONENT Desktop EXCLUDE_FROM_ALL)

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
# Then, for the .deb only, its control fields and Debian files (cmake/CPackDebian.cmake).
set(CPACK_PRE_BUILD_SCRIPTS ${PROJECT_SOURCE_DIR}/cmake/CPackSign.cmake ${PROJECT_SOURCE_DIR}/cmake/CPackDebian.cmake)
set(CPACK_ZAMIN_RELEASE_TOOL ${CMAKE_BINARY_DIR}/bin/zamin-release)

# ---- the .deb (cpack -G DEB): zamin_<version>_amd64.deb, the engine under /opt/zamin. Depends / Recommends / Suggests are
# measured from the staged binaries (Tools/release/system_requirements.py --debian) by cmake/CPackDebian.cmake.
find_package(Python3 COMPONENTS Interpreter)
set(CPACK_ZAMIN_PYTHON "${Python3_EXECUTABLE}")
set(CPACK_ZAMIN_SOURCE_DIR "${PROJECT_SOURCE_DIR}")
set(CPACK_DEBIAN_PACKAGE_NAME "zamin")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${ZAMIN_PACKAGE_MAINTAINER}")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/abbosjon-dev/Zamin-Game-Engine")
set(CPACK_DEBIAN_PACKAGE_DESCRIPTION "Zamin Engine is a C++20 game engine for Linux. The package has the editor
(zamin-editor: scenes, Visual Script graphs, C++ scripts, export), the player
(zamin-player), the release tool (zamin-release: signed updates, rollback,
crash reports) and compiler-free sample games. Opening a .zproject file starts
the editor.")
# Per generator (cpack -G DEB): the Engine component under /opt/zamin and the Desktop component with DESTDIR.
set(CPACK_PROJECT_CONFIG_FILE ${CMAKE_BINARY_DIR}/CPackZaminProject.cmake)
file(WRITE ${CMAKE_BINARY_DIR}/CPackZaminProject.cmake "# Written by cmake/Install.cmake
if(CPACK_GENERATOR STREQUAL \"DEB\")
    set(CPACK_SET_DESTDIR ON)
    set(CPACK_PACKAGING_INSTALL_PREFIX /opt/zamin)
    set(CPACK_INSTALL_PREFIX /opt/zamin)
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY \"game engine and editor for 2D and 3D games (C++20)\")
    set(CPACK_INSTALL_CMAKE_PROJECTS \"${CMAKE_BINARY_DIR};Zamin;Engine;/;${CMAKE_BINARY_DIR};Zamin;Desktop;/\")
endif()
")
include(CPack)
# The other formats on request (the default `package` target stays the .tar.gz).
add_custom_target(package_deb COMMAND ${CMAKE_CPACK_COMMAND} -G DEB --config ${CMAKE_BINARY_DIR}/CPackConfig.cmake -B ${CMAKE_BINARY_DIR}
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL COMMENT "zamin_${PROJECT_VERSION}_amd64.deb (docs/Release.md#distribution-formats)")
add_custom_target(package_appimage COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/Tools/release/make_appimage.py --build ${CMAKE_BINARY_DIR}
    --out ${CMAKE_BINARY_DIR} --appimagetool "${ZAMIN_APPIMAGETOOL}" --runtime "${ZAMIN_APPIMAGE_RUNTIME}"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR} USES_TERMINAL COMMENT "Zamin-${PROJECT_VERSION}-x86_64.AppImage (docs/Release.md#distribution-formats)")
foreach(_zm_target package_deb package_appimage)
    foreach(_zm_dependency Zamin ZaminPlayer ZaminEditor zamin-release)
        if(TARGET ${_zm_dependency})
            add_dependencies(${_zm_target} ${_zm_dependency})
        endif()
    endforeach()
endforeach()
