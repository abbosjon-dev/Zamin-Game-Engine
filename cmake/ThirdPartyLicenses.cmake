# The third-party licence bundle (docs/Release.md#third-party-licences): every library, font and generated file the
# engine, the editor and the player are built from, with its licence text, in <build>/THIRD_PARTY_LICENSES - installed
# next to the binaries of a release package.
#
# One entry per dependency: "name|version|SPDX licence|source|where it ends up|licence file". `name` is the
# FetchContent_Declare name in cmake/Dependencies.cmake, a folder name in vendor/, or another component (libsodium,
# the fonts). Configuring fails when a FetchContent dependency or a vendor/ folder has no entry, or an entry's licence
# file is missing; Tests/third_party_licenses_test.py (ctest ThirdPartyLicenses) checks the same independently, and
# also that every font in Resources/fonts is covered.
set(ZAMIN_THIRD_PARTY
    "glfw|3.4|Zlib|https://github.com/glfw/glfw|libZamin.so (windows, input)|${glfw_SOURCE_DIR}/LICENSE.md"
    "glm|1.0.1|MIT|https://github.com/g-truc/glm|libZamin.so, the C++ SDK headers (math)|${glm_SOURCE_DIR}/copying.txt"
    "entt|3.13.2|MIT|https://github.com/skypjack/entt|libZamin.so, the C++ SDK headers (ECS)|${entt_SOURCE_DIR}/LICENSE"
    "json|3.11.3|MIT|https://github.com/nlohmann/json|libZamin.so, ZaminEditor, zamin-release (JSON)|${json_SOURCE_DIR}/LICENSE.MIT"
    "box2d|2.4.1|MIT|https://github.com/erincatto/box2d|libZamin.so (2D physics)|${box2d_SOURCE_DIR}/LICENSE"
    "JoltPhysics|5.2.0|MIT|https://github.com/jrouwe/JoltPhysics|libZamin.so (3D physics)|${joltphysics_SOURCE_DIR}/LICENSE"
    "imgui|1.91.5-docking|MIT|https://github.com/ocornut/imgui|libZamin.so, ZaminEditor (editor UI)|${imgui_SOURCE_DIR}/LICENSE.txt"
    "imguizmo|b10e917|MIT|https://github.com/CedricGuillemet/ImGuizmo|libZamin.so, ZaminEditor (gizmos)|${imguizmo_SOURCE_DIR}/LICENSE"
    "stb|d14d46f|MIT OR Unlicense|https://github.com/nothings/stb|libZamin.so (images, fonts)|${stb_SOURCE_DIR}/LICENSE"
    "miniaudio|0.11.21|MIT-0 OR Unlicense|https://github.com/mackron/miniaudio|libZamin.so (audio)|${miniaudio_SOURCE_DIR}/LICENSE"
    "cgltf|1.14|MIT|https://github.com/jkuhlmann/cgltf|libZamin.so (glTF models)|${cgltf_SOURCE_DIR}/LICENSE"
    "tinyobj|2.0.0rc13|MIT|https://github.com/tinyobjloader/tinyobjloader|libZamin.so (OBJ models)|${tinyobj_SOURCE_DIR}/LICENSE"
    "glad|0.1.36|MIT AND Apache-2.0 (generated)|https://github.com/Dav1dde/glad|libZamin.so (OpenGL loader)|${PROJECT_SOURCE_DIR}/cmake/licenses/glad.txt"
    "ImGuiColorTextEdit|264bee4|MIT|https://github.com/santaclose/ImGuiColorTextEdit|ZaminEditor (code editor)|${PROJECT_SOURCE_DIR}/vendor/ImGuiColorTextEdit/LICENSE"
    "libsodium|${ZAMIN_SODIUM_VERSION} (system, linked statically)|ISC|https://github.com/jedisct1/libsodium|libZamin.so (network encryption), zamin-release (signatures)|${PROJECT_SOURCE_DIR}/cmake/licenses/libsodium.txt"
    "Inter|3.x (Resources/fonts/Inter-*.ttf)|OFL-1.1|https://github.com/rsms/inter|Resources/fonts (editor and game UI)|${PROJECT_SOURCE_DIR}/Resources/fonts/Inter-LICENSE.txt"
    "DejaVuSansMono|2.37 (Resources/fonts/DejaVuSansMono.ttf)|Bitstream-Vera AND LicenseRef-Public-Domain|https://dejavu-fonts.github.io|Resources/fonts (code editor, console)|${PROJECT_SOURCE_DIR}/Resources/fonts/DejaVuSansMono-LICENSE.txt"
    "FontAwesome|6 Free (Resources/fonts/fa-solid-900.ttf)|OFL-1.1|https://fontawesome.com|Resources/fonts (editor icons)|${PROJECT_SOURCE_DIR}/Resources/fonts/FontAwesome-LICENSE.txt"
)

# Which components need an entry: the FetchContent dependencies, the vendor/ folders and the system libraries linked in.
function(zamin_check_third_party_licenses)
    file(STRINGS ${PROJECT_SOURCE_DIR}/cmake/Dependencies.cmake _zm_declares REGEX "^[ \t]*FetchContent_Declare\\(")
    set(_zm_required libsodium)
    foreach(_zm_line IN LISTS _zm_declares)
        string(REGEX REPLACE "^[ \t]*FetchContent_Declare\\(([A-Za-z0-9_]+).*" "\\1" _zm_name "${_zm_line}")
        list(APPEND _zm_required ${_zm_name})
    endforeach()
    file(GLOB _zm_vendor LIST_DIRECTORIES true RELATIVE ${PROJECT_SOURCE_DIR}/vendor ${PROJECT_SOURCE_DIR}/vendor/*)
    foreach(_zm_dir IN LISTS _zm_vendor)
        if(IS_DIRECTORY ${PROJECT_SOURCE_DIR}/vendor/${_zm_dir})
            list(APPEND _zm_required ${_zm_dir})
        endif()
    endforeach()
    set(_zm_names "")
    foreach(_zm_entry IN LISTS ZAMIN_THIRD_PARTY)
        string(REPLACE "|" ";" _zm_fields "${_zm_entry}")
        list(GET _zm_fields 0 _zm_name)
        list(GET _zm_fields 5 _zm_file)
        list(APPEND _zm_names ${_zm_name})
        # (A dependency left out of this configuration - ImGui without the editor - has no source folder.)
        get_filename_component(_zm_dir "${_zm_file}" DIRECTORY)
        if(_zm_dir STREQUAL "" OR _zm_dir STREQUAL "/")
            continue()
        endif()
        if(NOT EXISTS "${_zm_file}")
            message(FATAL_ERROR "Third-party licences: the licence file of ${_zm_name} is missing: ${_zm_file}")
        endif()
    endforeach()
    foreach(_zm_name IN LISTS _zm_required)
        if(NOT _zm_name IN_LIST _zm_names)
            message(FATAL_ERROR "Third-party licences: ${_zm_name} (cmake/Dependencies.cmake or vendor/) has no entry in "
                "cmake/ThirdPartyLicenses.cmake - add its name, version, licence and licence file")
        endif()
    endforeach()
endfunction()

# Writes <build>/THIRD_PARTY_LICENSES (rewritten only when it changes).
function(zamin_write_third_party_licenses output)
    set(_zm_text "Zamin Engine ${PROJECT_VERSION} - third-party software\n")
    string(APPEND _zm_text "=====================================================\n\n")
    string(APPEND _zm_text "Zamin Engine itself is licensed under the terms in LICENSE. It is built from, or ships, the components\n")
    string(APPEND _zm_text "below; each one's licence text follows the list. The system libraries a Zamin program loads at run time\n")
    string(APPEND _zm_text "(the C/C++ runtime, libGL, X11 / Wayland) are not part of the package and keep their own licences.\n\n")
    foreach(_zm_entry IN LISTS ZAMIN_THIRD_PARTY)
        string(REPLACE "|" ";" _zm_fields "${_zm_entry}")
        list(GET _zm_fields 0 _zm_name)
        list(GET _zm_fields 1 _zm_version)
        list(GET _zm_fields 2 _zm_license)
        list(GET _zm_fields 4 _zm_used)
        string(APPEND _zm_text "  ${_zm_name} ${_zm_version} - ${_zm_license} - ${_zm_used}\n")
    endforeach()
    foreach(_zm_entry IN LISTS ZAMIN_THIRD_PARTY)
        string(REPLACE "|" ";" _zm_fields "${_zm_entry}")
        list(GET _zm_fields 0 _zm_name)
        list(GET _zm_fields 1 _zm_version)
        list(GET _zm_fields 2 _zm_license)
        list(GET _zm_fields 3 _zm_url)
        list(GET _zm_fields 5 _zm_file)
        string(APPEND _zm_text "\n-------------------------------------------------------------------------------\n")
        string(APPEND _zm_text "${_zm_name} ${_zm_version}\nLicence: ${_zm_license}\nSource: ${_zm_url}\n")
        string(APPEND _zm_text "-------------------------------------------------------------------------------\n\n")
        if(EXISTS "${_zm_file}")
            file(READ "${_zm_file}" _zm_license_text)
            string(APPEND _zm_text "${_zm_license_text}\n")
        else()
            string(APPEND _zm_text "(not part of this configuration)\n")
        endif()
    endforeach()
    set(_zm_old "")
    if(EXISTS "${output}")
        file(READ "${output}" _zm_old)
    endif()
    if(NOT _zm_old STREQUAL _zm_text)
        file(WRITE "${output}" "${_zm_text}")
    endif()
endfunction()
