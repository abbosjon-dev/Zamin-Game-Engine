# CPACK_PRE_BUILD_SCRIPTS (cmake/Install.cmake): runs after CPack installed the package into its staging folder and
# before it is archived. With ZAMIN_RELEASE_SIGNING_KEY=<file.key> in the environment the staged manifest is signed
# (release-manifest.sig goes into the archive); ZAMIN_RELEASE_REQUIRE_SIGNATURE=1 makes a missing key an error (a
# release build). The key itself is never copied anywhere.
file(GLOB_RECURSE _zm_manifests LIST_DIRECTORIES false "${CPACK_TEMPORARY_INSTALL_DIRECTORY}/release-manifest.json"
    "${CPACK_TEMPORARY_INSTALL_DIRECTORY}/*/release-manifest.json")
list(REMOVE_DUPLICATES _zm_manifests)
if(NOT _zm_manifests)
    message(FATAL_ERROR "Zamin package: no release-manifest.json in ${CPACK_TEMPORARY_INSTALL_DIRECTORY}")
endif()
set(_zm_key "$ENV{ZAMIN_RELEASE_SIGNING_KEY}")
if(_zm_key STREQUAL "")
    if("$ENV{ZAMIN_RELEASE_REQUIRE_SIGNATURE}" STREQUAL "1")
        message(FATAL_ERROR "Zamin package: ZAMIN_RELEASE_REQUIRE_SIGNATURE=1 but ZAMIN_RELEASE_SIGNING_KEY is not set")
    endif()
    message(STATUS "Zamin package: UNSIGNED (set ZAMIN_RELEASE_SIGNING_KEY=<file.key> to sign; installers refuse unsigned packages)")
    return()
endif()
foreach(_zm_manifest IN LISTS _zm_manifests)
    get_filename_component(_zm_folder "${_zm_manifest}" DIRECTORY)
    execute_process(COMMAND "${CPACK_ZAMIN_RELEASE_TOOL}" sign --key "${_zm_key}" "${_zm_folder}" RESULT_VARIABLE _zm_result)
    if(NOT _zm_result EQUAL 0)
        message(FATAL_ERROR "Zamin package: signing ${_zm_folder} failed")
    endif()
endforeach()
