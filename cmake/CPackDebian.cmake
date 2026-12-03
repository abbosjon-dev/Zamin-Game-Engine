# CPACK_PRE_BUILD_SCRIPTS, after cmake/CPackSign.cmake (cmake/Install.cmake): for `cpack -G DEB` only. The staged tree is
# <staging>/opt/zamin (the signed package folder) and <staging>/usr (the Desktop component). Adds what only the .deb has:
#   - Depends / Recommends / Suggests measured from the staged binaries (Tools/release/system_requirements.py --debian);
#   - usr/share/doc/zamin/copyright, changelog.gz and the manual pages (Tools/release/linux/deb_extras.py);
#   - the public key of the signing key (ZAMIN_RELEASE_SIGNING_KEY=<base>.key -> <base>.pub) in
#     usr/share/zamin/trusted-keys/<id>.pub, so `zamin-release verify --keys-dir /usr/share/zamin/trusted-keys /opt/zamin`
#     works on an installed system.
if(NOT CPACK_GENERATOR STREQUAL "DEB")
    return()
endif()
file(GLOB_RECURSE _zm_manifest LIST_DIRECTORIES false "${CPACK_TEMPORARY_INSTALL_DIRECTORY}/release-manifest.json")
list(FILTER _zm_manifest INCLUDE REGEX "/opt/zamin/release-manifest.json$")
if(NOT _zm_manifest)
    message(FATAL_ERROR "zamin .deb: no opt/zamin/release-manifest.json in ${CPACK_TEMPORARY_INSTALL_DIRECTORY}")
endif()
list(GET _zm_manifest 0 _zm_manifest)
get_filename_component(_zm_engine "${_zm_manifest}" DIRECTORY)
get_filename_component(_zm_stage "${_zm_engine}/../.." ABSOLUTE)
if(NOT CPACK_ZAMIN_PYTHON)
    message(FATAL_ERROR "zamin .deb: Python 3 is needed to measure the package's dependencies")
endif()
set(_zm_control "${CPACK_TOPLEVEL_DIRECTORY}/zamin-debian-control.cmake")
execute_process(COMMAND "${CPACK_ZAMIN_PYTHON}" "${CPACK_ZAMIN_SOURCE_DIR}/Tools/release/system_requirements.py" "${_zm_engine}"
    --debian "${_zm_control}" RESULT_VARIABLE _zm_result OUTPUT_VARIABLE _zm_output ERROR_VARIABLE _zm_output)
if(NOT _zm_result EQUAL 0)
    message(FATAL_ERROR "zamin .deb: measuring the dependencies failed:\n${_zm_output}")
endif()
include("${_zm_control}")
message(STATUS "zamin .deb: Depends: ${CPACK_DEBIAN_PACKAGE_DEPENDS}")
execute_process(COMMAND "${CPACK_ZAMIN_PYTHON}" "${CPACK_ZAMIN_SOURCE_DIR}/Tools/release/linux/deb_extras.py" --stage "${_zm_stage}"
    --version "${CPACK_PACKAGE_VERSION}" --license "${CPACK_ZAMIN_SOURCE_DIR}/LICENSE" --maintainer "${CPACK_DEBIAN_PACKAGE_MAINTAINER}"
    --man "${CPACK_ZAMIN_SOURCE_DIR}/Tools/release/linux/man"
    RESULT_VARIABLE _zm_result OUTPUT_VARIABLE _zm_output ERROR_VARIABLE _zm_output)
if(NOT _zm_result EQUAL 0)
    message(FATAL_ERROR "zamin .deb: writing the Debian files failed:\n${_zm_output}")
endif()
set(_zm_key "$ENV{ZAMIN_RELEASE_SIGNING_KEY}")
if(NOT _zm_key STREQUAL "")
    string(REGEX REPLACE "\\.key$" ".pub" _zm_pub "${_zm_key}")
    if(EXISTS "${_zm_pub}")
        file(STRINGS "${_zm_pub}" _zm_id REGEX "^id ")
        string(REPLACE "id " "" _zm_id "${_zm_id}")
        file(MAKE_DIRECTORY "${_zm_stage}/usr/share/zamin/trusted-keys")
        configure_file("${_zm_pub}" "${_zm_stage}/usr/share/zamin/trusted-keys/${_zm_id}.pub" COPYONLY)
    else()
        message(WARNING "zamin .deb: no ${_zm_pub} next to the signing key: the package carries no public key")
    endif()
endif()
