# Zamin engine core (shared library: game script modules link against it).
file(GLOB_RECURSE ZAMIN_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/AI/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Core/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Gameplay/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Events/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Renderer/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Scene/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/UI/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Scripting/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Physics/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Audio/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Debug/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Editor/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Localization/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Project/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Asset/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/ImGui/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Math/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Network/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Plugin/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Utils/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Platform/GLFW/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Platform/OpenGL/*.cpp
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB ZAMIN_PLATFORM_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Platform/Linux/*.cpp)
    list(APPEND ZAMIN_SOURCES ${ZAMIN_PLATFORM_SOURCES})
endif()

# Editor services form a separate library. Player-only builds do not compile them.
file(GLOB ZAMIN_EDITOR_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Editor/*.cpp)
list(APPEND ZAMIN_EDITOR_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Renderer/EditorCamera.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Renderer/EditorViewSettings.cpp)
list(REMOVE_ITEM ZAMIN_SOURCES ${ZAMIN_EDITOR_SOURCES})
if(NOT ZAMIN_WITH_IMGUI)
    list(FILTER ZAMIN_SOURCES EXCLUDE REGEX "/ImGui/[^/]+\\.cpp$")
endif()

# Names declared in namespace Zamin: a script class named like one of them would clash with
# `using namespace Zamin;` (the new-script dialog rejects such names).
file(GLOB_RECURSE ZAMIN_HEADERS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/*.h)
set(ZAMIN_GENERATED_DIR ${CMAKE_BINARY_DIR}/generated)
set(ZAMIN_ENGINE_NAMES ${ZAMIN_GENERATED_DIR}/ZaminEngineNames.inc)
add_custom_command(OUTPUT ${ZAMIN_ENGINE_NAMES}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin -DOUTPUT=${ZAMIN_ENGINE_NAMES}
            -P ${PROJECT_SOURCE_DIR}/cmake/GenerateEngineNames.cmake
    DEPENDS ${ZAMIN_HEADERS} ${PROJECT_SOURCE_DIR}/cmake/GenerateEngineNames.cmake
    COMMENT "The list of Zamin names (for checking script class names)"
    VERBATIM)

# Large scenes are saved and loaded through the JSON library: the scene serializer is optimised in
# Debug builds too (several times faster there). It is linked first, so the library's shared
# template code (the JSON parser and writer every file format uses) is its optimised copy - the
# linker keeps the first copy of such code it sees. Off: step through the serializer in a debugger.
option(ZAMIN_OPTIMIZE_SERIALIZER_IN_DEBUG "Compile the scene serializer with -O2 in Debug builds" ON)
if(ZAMIN_OPTIMIZE_SERIALIZER_IN_DEBUG AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(ZAMIN_SERIALIZER_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Scene/SceneSerializer.cpp)
    list(REMOVE_ITEM ZAMIN_SOURCES ${ZAMIN_SERIALIZER_SOURCE})
    list(PREPEND ZAMIN_SOURCES ${ZAMIN_SERIALIZER_SOURCE})
    set_source_files_properties(${ZAMIN_SERIALIZER_SOURCE} PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
endif()

# Compile common engine code once. The editor-enabled and UI-free libraries share these
# objects; only Application and the optional overlay depend on ImGui.
set(ZAMIN_APPLICATION_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Core/Application.cpp)
set(ZAMIN_COMMON_SOURCES ${ZAMIN_SOURCES})
list(REMOVE_ITEM ZAMIN_COMMON_SOURCES ${ZAMIN_APPLICATION_SOURCE})
list(FILTER ZAMIN_COMMON_SOURCES EXCLUDE REGEX "/ImGui/[^/]+\\.cpp$")
set(ZAMIN_FRONTEND_SOURCES ${ZAMIN_SOURCES})
list(REMOVE_ITEM ZAMIN_FRONTEND_SOURCES ${ZAMIN_COMMON_SOURCES})
add_library(Zamin SHARED ${ZAMIN_FRONTEND_SOURCES} ${ZAMIN_ENGINE_NAMES})
add_library(Zamin::Zamin ALIAS Zamin)
target_include_directories(Zamin PRIVATE ${ZAMIN_GENERATED_DIR})

# The build's information (BuildInfo: the git commit, its date, the build's date and type - ZaminPlayer
# --version, the logs, crash reports): checked on every build, rewritten only when it changed.
set(ZAMIN_BUILD_INFO ${ZAMIN_GENERATED_DIR}/ZaminBuildInfo.inc)
add_custom_target(ZaminBuildInfo
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOUTPUT=${ZAMIN_BUILD_INFO} -DBUILD_TYPE=$<CONFIG>
            -P ${PROJECT_SOURCE_DIR}/cmake/GenerateBuildInfo.cmake
    BYPRODUCTS ${ZAMIN_BUILD_INFO}
    VERBATIM)
add_dependencies(Zamin ZaminBuildInfo)

set_target_properties(Zamin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    BUILD_RPATH "$ORIGIN"
    INSTALL_RPATH "$ORIGIN")

target_include_directories(Zamin PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>)
# Vendor headers are system headers for our code: their own warnings are not ours (zamin_target_settings).
target_compile_definitions(Zamin PUBLIC GLM_FORCE_RADIANS GLM_ENABLE_EXPERIMENTAL)
if(ZAMIN_WITH_IMGUI)
    target_include_directories(Zamin SYSTEM PUBLIC
        $<BUILD_INTERFACE:${imgui_SOURCE_DIR}>
        $<BUILD_INTERFACE:${imgui_SOURCE_DIR}/misc/cpp>
        $<BUILD_INTERFACE:${imguizmo_SOURCE_DIR}>)
    target_compile_definitions(Zamin PUBLIC IMGUI_DEFINE_MATH_OPERATORS ${ZAMIN_IMGUI_CONFIG})
    target_compile_definitions(Zamin PRIVATE ZAMIN_WITH_IMGUI=1)
    target_link_libraries(Zamin PRIVATE imgui imguizmo)
else()
    target_compile_definitions(Zamin PRIVATE ZAMIN_WITH_IMGUI=0)
endif()

# Debug drawing (Zamin/Debug/DebugDraw.h): on in the editor and Development builds, compiled out
# (empty inline calls) in Shipping builds. The game modules get the same setting.
set(ZAMIN_BUILD_DEFINITIONS "")
if(ZAMIN_SHIPPING)
    list(APPEND ZAMIN_BUILD_DEFINITIONS ZAMIN_SHIPPING ZM_DEBUG_DRAW=0)
elseif(ZAMIN_DEBUG_DRAW)
    list(APPEND ZAMIN_BUILD_DEFINITIONS ZM_DEBUG_DRAW=1)
else()
    list(APPEND ZAMIN_BUILD_DEFINITIONS ZM_DEBUG_DRAW=0)
endif()
string(TOUPPER "${ZAMIN_ASSERTS}" ZAMIN_ASSERTS_MODE)
if(ZAMIN_ASSERTS_MODE STREQUAL "ON")
    list(APPEND ZAMIN_BUILD_DEFINITIONS ZM_ENABLE_ASSERTS=1)
elseif(ZAMIN_ASSERTS_MODE STREQUAL "OFF")
    list(APPEND ZAMIN_BUILD_DEFINITIONS ZM_ENABLE_ASSERTS=0)
endif()
target_compile_definitions(Zamin PUBLIC ${ZAMIN_BUILD_DEFINITIONS})

# Conservative SDK identity: all public source/dependency headers, compiler and ABI definitions.
include(${PROJECT_SOURCE_DIR}/cmake/ModuleABI.cmake)
set(ZAMIN_SDK_ABI_ROOTS "${CMAKE_CURRENT_SOURCE_DIR}/src;${glm_SOURCE_DIR}/glm;${entt_SOURCE_DIR}/src;${json_SOURCE_DIR}/include")
set(ZAMIN_SDK_ABI_TOOLCHAIN "${CMAKE_CXX_COMPILER_ID}|${CMAKE_CXX_COMPILER_VERSION}|${CMAKE_SYSTEM_PROCESSOR}|${CMAKE_SIZEOF_VOID_P}|cxx20")
set(ZAMIN_SDK_ABI_DEFINITIONS "GLM_FORCE_RADIANS;GLM_ENABLE_EXPERIMENTAL;${ZAMIN_BUILD_DEFINITIONS}")
zamin_compute_sdk_fingerprint(ZAMIN_SDK_ABI_FINGERPRINT)
file(CONFIGURE OUTPUT "${ZAMIN_GENERATED_DIR}/ZaminModuleABI.inc"
    CONTENT "#define ZAMIN_SDK_ABI_FINGERPRINT \"${ZAMIN_SDK_ABI_FINGERPRINT}\"\n" @ONLY)
# Game subdirectories and the exported SDK consume exactly this engine build identity.
foreach(variable ZAMIN_SDK_ABI_ROOTS ZAMIN_SDK_ABI_TOOLCHAIN ZAMIN_SDK_ABI_DEFINITIONS ZAMIN_SDK_ABI_FINGERPRINT)
    set(${variable} "${${variable}}" PARENT_SCOPE)
endforeach()

# libsodium: the network layer's cryptography (Network/NetCrypto.cpp - X25519, ChaCha20-Poly1305, BLAKE2b,
# HMAC-SHA-256), the system's (apt libsodium-dev, docs/BuildAndExport.md). Its static archive is linked into the
# engine library when there is one, its symbols hidden: an exported game needs no libsodium on the player's system.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium>=1.0.18)
find_library(ZAMIN_SODIUM_ARCHIVE NAMES libsodium.a HINTS ${SODIUM_LIBRARY_DIRS} NO_CACHE)
add_library(ZaminSodium INTERFACE)
target_include_directories(ZaminSodium SYSTEM INTERFACE ${SODIUM_INCLUDE_DIRS})
if(ZAMIN_SODIUM_ARCHIVE)
    target_link_libraries(ZaminSodium INTERFACE ${ZAMIN_SODIUM_ARCHIVE})
    target_link_options(ZaminSodium INTERFACE -Wl,--exclude-libs,libsodium.a)
else()
    target_link_libraries(ZaminSodium INTERFACE PkgConfig::SODIUM)
endif()

set(ZAMIN_SODIUM_VERSION "${SODIUM_VERSION}" PARENT_SCOPE)

# The release kit (docs/Release.md): manifest, SHA-256 and Ed25519 signatures, the versioned installer with rollback, the
# crash folder and the opt-in upload hook. A static library without libZamin.so (zamin-release keeps working whatever
# engine version is installed); the editor (Help > Crash reports) and the tests link it too.
file(GLOB ZAMIN_RELEASE_KIT_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Release/*.cpp)
add_library(ZaminReleaseKit STATIC ${ZAMIN_RELEASE_KIT_SOURCES})
target_include_directories(ZaminReleaseKit PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src> PRIVATE ${ZAMIN_GENERATED_DIR})
target_link_libraries(ZaminReleaseKit PUBLIC nlohmann_json::nlohmann_json PRIVATE ZaminSodium)
target_compile_definitions(ZaminReleaseKit PRIVATE ZAMIN_RELEASE_ENGINE_VERSION="${PROJECT_VERSION}")
set_target_properties(ZaminReleaseKit PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_dependencies(ZaminReleaseKit ZaminBuildInfo)
zamin_target_settings(ZaminReleaseKit)

# Header-only libraries exposed through the public API.
target_link_libraries(Zamin PUBLIC glm::glm EnTT::EnTT)
# VisualGraph.h exposes JSON values; consumers need the header-only dependency.
# Keep implementation dependency order stable for the shared core object target.
target_link_libraries(Zamin INTERFACE nlohmann_json::nlohmann_json)
# Implementation details (compiled into libZamin.so).
target_link_libraries(Zamin PRIVATE glad glfw box2d Jolt nlohmann_json::nlohmann_json stb tinyobj cgltf miniaudio
    ZaminSodium ${CMAKE_DL_LIBS} pthread)

zamin_target_settings(Zamin)
add_library(ZaminCoreObjects OBJECT ${ZAMIN_COMMON_SOURCES})
set_target_properties(ZaminCoreObjects PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ZaminCoreObjects PRIVATE "$<TARGET_PROPERTY:Zamin,INCLUDE_DIRECTORIES>")
target_compile_definitions(ZaminCoreObjects PRIVATE "$<TARGET_PROPERTY:Zamin,COMPILE_DEFINITIONS>")
target_compile_options(ZaminCoreObjects PRIVATE "$<TARGET_PROPERTY:Zamin,COMPILE_OPTIONS>")
set(ZAMIN_CORE_DEPENDENCIES glad glfw glm::glm EnTT::EnTT box2d Jolt nlohmann_json::nlohmann_json stb tinyobj cgltf miniaudio ZaminSodium ${CMAKE_DL_LIBS} pthread)
target_link_libraries(ZaminCoreObjects PRIVATE ${ZAMIN_CORE_DEPENDENCIES})
add_custom_target(ZaminEngineNames DEPENDS ${ZAMIN_ENGINE_NAMES})
add_dependencies(ZaminCoreObjects ZaminBuildInfo ZaminEngineNames)
target_sources(Zamin PRIVATE $<TARGET_OBJECTS:ZaminCoreObjects>)
# A real UI-free shared library for the runtime regression check, with no editor/ImGui symbols.
# The standard ZAMIN_WITH_IMGUI=OFF build uses the same frontend and common sources.
if(ZAMIN_BUILD_TESTS AND ZAMIN_WITH_IMGUI)
    add_library(ZaminStandalone SHARED EXCLUDE_FROM_ALL ${ZAMIN_APPLICATION_SOURCE} $<TARGET_OBJECTS:ZaminCoreObjects>)
    target_include_directories(ZaminStandalone PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(ZaminStandalone PRIVATE GLM_FORCE_RADIANS GLM_ENABLE_EXPERIMENTAL ${ZAMIN_BUILD_DEFINITIONS} ZAMIN_WITH_IMGUI=0)
    target_link_libraries(ZaminStandalone PRIVATE ${ZAMIN_CORE_DEPENDENCIES})
    set_target_properties(ZaminStandalone PROPERTIES OUTPUT_NAME Zamin LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/runtime-check BUILD_RPATH "$ORIGIN")
    zamin_target_settings(ZaminStandalone)
endif()
if(ZAMIN_BUILD_EDITOR OR ZAMIN_BUILD_TESTS)
    add_library(ZaminEditorSupport STATIC ${ZAMIN_EDITOR_SOURCES})
    target_link_libraries(ZaminEditorSupport PUBLIC Zamin PRIVATE nlohmann_json::nlohmann_json)
    zamin_target_settings(ZaminEditorSupport)
endif()

# miniaudio's implementation is third-party code in a translation unit of its own: in a sanitizer build its
# UndefinedBehaviorSanitizer reports stay recoverable like the vendor libraries' (Tests/sanitizers/ubsan.supp lists
# them with the reason); the rest of the engine keeps -fno-sanitize-recover=all.
if(ZAMIN_SANITIZER_STRICT_FLAGS)
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Audio/MiniaudioImpl.cpp
        PROPERTIES COMPILE_OPTIONS -fsanitize-recover=all)
endif()
# A build that writes the sample games' modules elsewhere (a sanitizer or coverage build: cmake/Sanitizers.cmake,
# cmake/Coverage.cmake; any build tree but build/: the root CMakeLists.txt) loads the script modules it built itself:
# from that folder when the module is there (Project::GetScriptModulePath) - in the build's own programs
# (<build>/bin) only: a game exported from such a build loads the module it ships. Outside a sanitizer or coverage
# build the project's own module wins when it is newer (the editor's script compile writes that one: hot reload).
if(ZAMIN_GAME_MODULE_OUTPUT_DIR)
    target_compile_definitions(Zamin PRIVATE ZAMIN_SANITIZER_MODULE_DIR="${ZAMIN_GAME_MODULE_OUTPUT_DIR}"
        ZAMIN_SANITIZER_BIN_DIR="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    if(NOT ZAMIN_SANITIZE AND NOT ZAMIN_COVERAGE)
        target_compile_definitions(Zamin PRIVATE ZAMIN_BUILD_MODULE_PREFER_NEWER=1)
    endif()
endif()
# Calls inside the library go to its own functions (not to copies of the same inline / template code
# in the program that loads it - an unoptimised Debug editor's string or container code, say).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(Zamin PRIVATE -Wl,-Bsymbolic-functions)
    zamin_check_shared_library_symbols(Zamin)
    if(TARGET ZaminStandalone)
        zamin_check_shared_library_symbols(ZaminStandalone)
    endif()
endif()

# The particle simulation and the loops that hand particles to the renderer run for every particle
# every frame: optimised in Debug builds too (about 30x faster there), so effects with tens of
# thousands of particles stay interactive in a Debug editor. The numbers are the same (no
# fast-math). Off: step through those files in a debugger.
option(ZAMIN_OPTIMIZE_PARTICLES_IN_DEBUG "Compile the particle simulation with -O2 in Debug builds" ON)
if(ZAMIN_OPTIMIZE_PARTICLES_IN_DEBUG AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Scene/ParticleSystem.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Zamin/Scene/SceneParticles.cpp
        PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
endif()


# Copy engine resources (fonts ...) next to the binaries.
add_custom_command(TARGET Zamin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_SOURCE_DIR}/Resources ${CMAKE_BINARY_DIR}/bin/Resources)

# ---- CMake package so external game projects can build script modules ----
# (zamin_add_game_module: cmake/ZaminGame.cmake, included by the root CMakeLists.txt.)
# A sanitizer or coverage build's modules - the editor's script builds and hot reload too - are built as the root
# build's are (its sanitizer flags / gcov's counters for zamin_target_settings) and go to its GameModules folder,
# where it loads them from (not the projects' Binaries, where the regular build's modules are).
set(ZAMIN_CONFIG_SANITIZER_TARGET "")
set(ZAMIN_CONFIG_SANITIZER "")
set(_zm_config_module_dir "if(NOT ZAMIN_GAME_MODULE_OUTPUT_DIR)
    set(ZAMIN_GAME_MODULE_OUTPUT_DIR \"${ZAMIN_GAME_MODULE_OUTPUT_DIR}\")
endif()
")
if(ZAMIN_SANITIZE)
    set(ZAMIN_CONFIG_SANITIZER_TARGET "set_target_properties(Zamin::Zamin PROPERTIES
        INTERFACE_COMPILE_OPTIONS \"${ZAMIN_SANITIZER_FLAGS}\"
        INTERFACE_LINK_OPTIONS \"${ZAMIN_SANITIZER_LINK_FLAGS}\")")
    set(ZAMIN_CONFIG_SANITIZER "set(ZAMIN_SANITIZE \"${ZAMIN_SANITIZE}\")
set(ZAMIN_SANITIZER_STRICT_FLAGS \"${ZAMIN_SANITIZER_STRICT_FLAGS}\")
${_zm_config_module_dir}")
elseif(ZAMIN_COVERAGE)
    set(ZAMIN_CONFIG_SANITIZER "set(ZAMIN_COVERAGE ON)
set(ZAMIN_COVERAGE_FLAGS \"${ZAMIN_COVERAGE_FLAGS}\")
set(ZAMIN_COVERAGE_LINK_FLAGS \"${ZAMIN_COVERAGE_LINK_FLAGS}\")
${_zm_config_module_dir}")
endif()

get_target_property(_glm_inc glm::glm INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(_entt_inc EnTT::EnTT INTERFACE_INCLUDE_DIRECTORIES)
set(ZAMIN_EXPORT_INCLUDES
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${json_SOURCE_DIR}/include"
    "${glm_SOURCE_DIR}"
    "${entt_SOURCE_DIR}/src")
set(ZAMIN_EXPORT_DEFINITIONS "GLM_FORCE_RADIANS;GLM_ENABLE_EXPERIMENTAL;${ZAMIN_BUILD_DEFINITIONS}")
if(ZAMIN_WITH_IMGUI)
    list(APPEND ZAMIN_EXPORT_INCLUDES "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/misc/cpp" "${imguizmo_SOURCE_DIR}")
    list(APPEND ZAMIN_EXPORT_DEFINITIONS IMGUI_DEFINE_MATH_OPERATORS "${ZAMIN_IMGUI_CONFIG}")
endif()

# The flags a game module compiles with, for the code editor's clangd when a project has no compile database of its
# own yet (CodeIntelligence::WriteCompilationDatabase): the compiler, the SDK's include folders and definitions.
set(_zm_sdk_flags "// Generated by Zamin/CMakeLists.txt: a game module's compile flags (the code editor's clangd).\n")
string(APPEND _zm_sdk_flags "#define ZAMIN_SDK_CXX_COMPILER \"${CMAKE_CXX_COMPILER}\"\n#define ZAMIN_SDK_INCLUDES ")
foreach(_zm_item IN LISTS ZAMIN_EXPORT_INCLUDES)
    string(REPLACE "\\" "\\\\" _zm_item "${_zm_item}")
    string(REPLACE "\"" "\\\"" _zm_item "${_zm_item}")
    string(APPEND _zm_sdk_flags "\"${_zm_item}\", ")
endforeach()
string(APPEND _zm_sdk_flags "\n#define ZAMIN_SDK_DEFINITIONS ")
foreach(_zm_item IN LISTS ZAMIN_EXPORT_DEFINITIONS)
    string(REPLACE "\\" "\\\\" _zm_item "${_zm_item}")
    string(REPLACE "\"" "\\\"" _zm_item "${_zm_item}")
    string(APPEND _zm_sdk_flags "\"${_zm_item}\", ")
endforeach()
string(APPEND _zm_sdk_flags "\n")
file(CONFIGURE OUTPUT "${ZAMIN_GENERATED_DIR}/ZaminSDKCompileFlags.inc" CONTENT "${_zm_sdk_flags}" @ONLY)
if(TARGET ZaminEditorSupport)
    target_include_directories(ZaminEditorSupport PRIVATE ${ZAMIN_GENERATED_DIR})
endif()

# Initial cache for fresh module projects, before their project() selects a compiler.
# Keep explicit caller/cache choices; the SDK ABI gate still validates those choices.
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/ZaminModuleCompiler.cmake" CONTENT [[
# Generated by the engine. Use cmake -C <engine>/ZaminModuleCompiler.cmake ...
if(NOT DEFINED CMAKE_C_COMPILER)
    set(CMAKE_C_COMPILER "@CMAKE_C_COMPILER@" CACHE FILEPATH "Zamin SDK C compiler")
endif()
if(NOT DEFINED CMAKE_CXX_COMPILER)
    set(CMAKE_CXX_COMPILER "@CMAKE_CXX_COMPILER@" CACHE FILEPATH "Zamin SDK C++ compiler")
endif()
]] @ONLY)

file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/ZaminConfig.cmake CONTENT
"# Generated by Zamin Engine build. Use: find_package(Zamin CONFIG)
if(NOT TARGET Zamin::Zamin)
    add_library(Zamin::Zamin SHARED IMPORTED)
    set_target_properties(Zamin::Zamin PROPERTIES
        IMPORTED_LOCATION \"$<TARGET_FILE:Zamin>\"
        IMPORTED_SONAME \"$<TARGET_FILE_NAME:Zamin>\"
        INTERFACE_INCLUDE_DIRECTORIES \"${ZAMIN_EXPORT_INCLUDES}\"
        INTERFACE_COMPILE_DEFINITIONS \"${ZAMIN_EXPORT_DEFINITIONS}\")
    ${ZAMIN_CONFIG_SANITIZER_TARGET}
endif()
${ZAMIN_CONFIG_SANITIZER}set(ZAMIN_BIN_DIR \"${CMAKE_BINARY_DIR}/bin\")
set(ZAMIN_SDK_ABI_ROOTS \"${ZAMIN_SDK_ABI_ROOTS}\")
set(ZAMIN_SDK_ABI_TOOLCHAIN \"${ZAMIN_SDK_ABI_TOOLCHAIN}\")
set(ZAMIN_SDK_ABI_DEFINITIONS \"${ZAMIN_SDK_ABI_DEFINITIONS}\")
set(ZAMIN_SDK_ABI_FINGERPRINT \"${ZAMIN_SDK_ABI_FINGERPRINT}\")
include(\"${PROJECT_SOURCE_DIR}/cmake/ModuleABI.cmake\")
include(\"${PROJECT_SOURCE_DIR}/cmake/ZaminGame.cmake\")
")
