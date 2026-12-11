# ─── Engine SDK (Thema 211 steps 5 and 9) ─────────────────────────────────────
# What a game project needs to be compiled and linked OUTSIDE this tree, and
# nothing more: the engine libraries of THIS build, the headers a compiler
# reaches from the engine's public headers and the HorizonGame sources, those
# sources, and a CMake package (find_package(HorizonEngine)) whose imported
# targets carry the compile definitions the in-tree consumers get, the build
# profile above all. No repository, no engine sources, no runtime data.
# Installed as the component "HorizonSDK":
#
#   cmake --build <tree> --target HorizonSDK            -> ${HE_ENGINE_SDK_DIR}
#   cmake --install <tree> --component HorizonSDK --prefix <dir>
#
# ONE package for both profiles. The libraries are compiled with the profile
# (HE_BUILD_PROFILE: the HE_FEATURE_* sites inside Core/Scene are #if'd), so a
# dev tree and a release tree each install their own lib set into the same
# prefix; the consumer picks one (find_package COMPONENTS, or HE_BUILD_PROFILE):
#
#   include/                       shared by both profiles: engine include dirs,
#                                  entt, glm, nlohmann, SDL3, HorizonVersion.h
#   lib/<profile>/                 the HorizonEngine library (the four engine
#                                  libraries as one, cmake/HorizonEngineBundle.cmake),
#                                  SDL3, the Python plugin built against it
#                                  (Windows: import libs)
#   bin/<profile>/                 Windows: the DLLs
#   lib/cmake/HorizonEngine/       HorizonEngineConfig(+Version).cmake (profile-neutral),
#                                  HorizonEngineTargets-<profile>.cmake (one per lib set),
#                                  HorizonEngineGame.cmake, the header stamps (below)
#   share/HorizonEngine/game/      the HorizonGame sources horizon_add_game() compiles
#   share/HorizonEngine/template/  the game project the editor's export configures
#
# Both lib sets must come from the same engine sources, since they share one
# include/. Every install stamps the headers it leaves behind
# (HorizonEngineHeaders.txt) and the ones its lib set was installed with
# (HorizonEngineHeaders-<profile>.txt); the package refuses a lib set whose stamp
# differs, so a release set from an older build next to newer headers is "not
# found" instead of a game that crashes at its first call.
#
# Imported targets rather than install(EXPORT): HorizonCore's PUBLIC dependencies
# (glm, SDL3, nlohmann_json, lua_static) belong to no export set, and their
# include dirs are absolute paths into the fetch cache.
#
# Included at the END of the root CMakeLists.txt: it reads the targets' final
# interface definitions.

include_guard(GLOBAL)
include(CMakePackageConfigHelpers)

# Not HE_SDK_DIR any more (that one held SDK-<profile>, one folder per profile):
# a renamed variable keeps an older cache from installing into the old folder.
#
# Inside the editor's own deploy folder (<editor>/EngineSDK, where findGameSdk looks
# first) rather than beside it: the editor package is one folder, not Editor/ plus a
# sibling that has to be moved in. Never <editor>/SDK: the editor's POST_BUILD wipes
# that (the HorizonCode codegen SDK). The editor's POST_BUILD touches only Game/ and
# SDK/, so EngineSDK/ survives an editor rebuild. An existing build tree keeps the
# old sibling path in its cache: reconfigure with -UHE_ENGINE_SDK_DIR to move.
# An iOS tree installs beside the Mac SDK, one folder per platform (the device and
# the simulator are different binaries): EngineSDK-iphoneos, EngineSDK-iphonesimulator.
if(HE_IOS)
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(_he_sdk_default "${DEPLOY_DIR}/Editor/EngineSDK-iphonesimulator")
    else()
        set(_he_sdk_default "${DEPLOY_DIR}/Editor/EngineSDK-iphoneos")
    endif()
else()
    set(_he_sdk_default "${DEPLOY_EDITOR}/EngineSDK")
endif()
set(HE_ENGINE_SDK_DIR "${_he_sdk_default}" CACHE PATH
    "Where the HorizonSDK target installs this tree's lib set of the engine SDK (inside the editor deploy folder; never <editor>/SDK: the editor's POST_BUILD wipes that)")
# A tree configured before the move still caches the sibling path, and a CACHE set()
# never overwrites it: the SDK kept going to <deploy>/EngineSDK while the editor (and
# package_macos.sh) look in <deploy>/Editor/EngineSDK. Move that exact old default
# along; a path somebody chose on purpose is left alone.
if(HE_ENGINE_SDK_DIR STREQUAL "${DEPLOY_DIR}/EngineSDK")
    set(HE_ENGINE_SDK_DIR "${DEPLOY_EDITOR}/EngineSDK" CACHE PATH
        "Where the HorizonSDK target installs this tree's lib set of the engine SDK (inside the editor deploy folder; never <editor>/SDK: the editor's POST_BUILD wipes that)" FORCE)
endif()

# The engine as ONE library (step 10): what the exported game loads from its
# HorizonEngine/ folder. The editor keeps the four libraries it is made of; the
# SDK and the game only know this one.
set(_he_sdk_libs HorizonEngine)
if(NOT TARGET HorizonEngine)
    message(FATAL_ERROR "HorizonSDK: the HorizonEngine bundle does not exist in this tree "
                        "(cmake/HorizonEngineBundle.cmake is included before this file)")
endif()
# Runtime only, no imported target: the game's script context loads it from
# beside the engine library. Built against HorizonEngine, so it matches this set.
set(_he_sdk_runtime_only "")
if(TARGET HorizonPythonEngine)
    set(_he_sdk_runtime_only HorizonPythonEngine)
endif()
get_target_property(_he_sdl SDL3::SDL3 ALIASED_TARGET)
if(NOT _he_sdl)
    set(_he_sdl SDL3::SDL3)
endif()
FetchContent_GetProperties(SDL3)
if(HE_ENABLE_TRACY)
    message(WARNING "HorizonSDK: HE_ENABLE_TRACY is on, but the SDK ships no Tracy "
                    "headers; a game built against it will not compile")
endif()

set(_he_sdk_component HorizonSDK)
set(_he_sdk_cmake_dir "lib/cmake/HorizonEngine")
set(_he_sdk_profile "${HE_BUILD_PROFILE}")

# ── Libraries ────────────────────────────────────────────────────────────────
# Linux: DT_RUNPATH is not transitive, so each installed .so must find its
# siblings itself (the build tree gets $ORIGIN from CMAKE_BUILD_RPATH; the
# install step would strip it). macOS resolves @rpath through the loading
# executable, Windows looks beside the exe.
if(UNIX AND NOT APPLE)
    set_property(TARGET ${_he_sdk_libs} PROPERTY INSTALL_RPATH "$ORIGIN")
endif()
# A lib set is replaced as a whole: a file of an older set (the four separate
# libraries of step 9, a plugin this tree no longer builds) would otherwise be
# swapped into every export built against it.
install(CODE "file(REMOVE_RECURSE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/lib/${_he_sdk_profile}\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin/${_he_sdk_profile}\")"
    COMPONENT ${_he_sdk_component})
install(TARGETS ${_he_sdk_libs} ${_he_sdk_runtime_only} ${_he_sdl}
    COMPONENT ${_he_sdk_component}
    RUNTIME DESTINATION bin/${_he_sdk_profile}
    LIBRARY DESTINATION lib/${_he_sdk_profile} NAMELINK_SKIP
    ARCHIVE DESTINATION lib/${_he_sdk_profile})

# iOS: everything is static. HorizonEngine is an archive of the engine's objects
# (force-loaded by the game, see HorizonEngineTargets.cmake.in); what it links
# (Jolt, glslang, lz4, ...) is merged into ONE more archive, libHorizonEngineDeps.a,
# so the package needs no target per third-party library. The frameworks they
# ask for become plain link flags of the imported target.
set(HE_SDK_STATIC FALSE)
set(HE_SDK_IOS_FLAGS "")
if(HE_IOS)
    set(HE_SDK_STATIC TRUE)
    set(_he_ios_queue ${_he_link} ${_he_sdl})   # HorizonEngineBundle.cmake: what the bundle links
    set(_he_ios_seen "")
    set(_he_ios_archives "")
    set(_he_ios_deps "")
    while(_he_ios_queue)
        list(POP_FRONT _he_ios_queue _l)
        if(_l MATCHES "^\\$<LINK_ONLY:(.*)>$")
            set(_l "${CMAKE_MATCH_1}")
        endif()
        if(_l IN_LIST _he_ios_seen OR _l MATCHES "^\\$<")
            continue()
        endif()
        list(APPEND _he_ios_seen "${_l}")
        if(TARGET ${_l})
            get_target_property(_alias ${_l} ALIASED_TARGET)
            if(_alias)
                list(APPEND _he_ios_queue ${_alias})
                continue()
            endif()
            get_target_property(_type ${_l} TYPE)
            if(_type STREQUAL "STATIC_LIBRARY" AND NOT _l STREQUAL _he_sdl
               AND NOT _l IN_LIST _he_bundle_absorbed AND NOT _l IN_LIST HE_ENGINE_BUNDLE_PARTS)
                list(APPEND _he_ios_archives "$<TARGET_FILE:${_l}>")
                list(APPEND _he_ios_deps ${_l})
            endif()
            get_target_property(_next ${_l} INTERFACE_LINK_LIBRARIES)
            if(_next)
                list(APPEND _he_ios_queue ${_next})
            endif()
        elseif(_l MATCHES "^-framework |^-weak_framework |^-l|^-Wl,")
            list(APPEND HE_SDK_IOS_FLAGS "${_l}")
        endif()
    endwhile()
    # SDL3's static target hides its frameworks from this walk; the list is the one
    # its in-tree link line carries (build.ninja of HorizonGame).
    # shortcut: written by hand, check it when SDL is upgraded.
    list(APPEND HE_SDK_IOS_FLAGS "-framework UIKit" "-framework Metal" "-framework QuartzCore"
        "-framework CoreMedia" "-framework CoreVideo" "-framework CoreBluetooth" "-framework CoreGraphics"
        "-framework CoreMotion" "-framework GameController" "-framework OpenGLES" "-Wl,-weak_framework,CoreHaptics")
    list(REMOVE_DUPLICATES HE_SDK_IOS_FLAGS)
    message(STATUS "HorizonSDK (iOS): merged dependencies: ${_he_ios_deps}")
    message(STATUS "HorizonSDK (iOS): link flags: ${HE_SDK_IOS_FLAGS}")
    set(_he_ios_deps_lib "${CMAKE_BINARY_DIR}/HorizonSDK/libHorizonEngineDeps.a")
    add_custom_command(OUTPUT "${_he_ios_deps_lib}"
        COMMAND libtool -static -no_warning_for_no_symbols -o "${_he_ios_deps_lib}" ${_he_ios_archives}
        DEPENDS ${_he_ios_deps}
        COMMENT "Merging the engine's static dependencies into libHorizonEngineDeps.a"
        VERBATIM)
    add_custom_target(HorizonEngineDeps DEPENDS "${_he_ios_deps_lib}")
    install(FILES "${_he_ios_deps_lib}" DESTINATION lib/${_he_sdk_profile} COMPONENT ${_he_sdk_component})
    install(FILES "${CMAKE_SOURCE_DIR}/src/HE_Game/ios/Info.plist.in"
        DESTINATION share/HorizonEngine/game/ios COMPONENT ${_he_sdk_component})
endif()

# ── Headers ──────────────────────────────────────────────────────────────────
# The include dirs the libraries publish, flattened (no two of them share a
# top-level name), and of the third-party dirs only what a public header or
# the game sources include. Not shipped, because nothing the compiler reaches
# from there includes them: HE_Core/vendor (stb, fonts, bc7enc — the libraries'
# own implementation detail), miniaudio.h, the loose entt.hpp/fwd.hpp copies,
# and SDL's test, OpenGL and EGL headers (SDL.h does not include them; the GL
# backend is inside HorizonRendering). tests/sdk_example checks that no shipped
# header names one of them.
foreach(_dir src/HE_Core/include src/HE_Net/include src/HE_Scene/include src/HE_Rendering/include)
    install(DIRECTORY "${CMAKE_SOURCE_DIR}/${_dir}/"
        DESTINATION include COMPONENT ${_he_sdk_component}
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.inl")
endforeach()
install(DIRECTORY "${CMAKE_SOURCE_DIR}/src/HE_Scene/vendor/entt"
    DESTINATION include COMPONENT ${_he_sdk_component}
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")
install(FILES "${CMAKE_BINARY_DIR}/generated/HorizonVersion.h"
    DESTINATION include COMPONENT ${_he_sdk_component})
install(DIRECTORY "${glm_SOURCE_DIR}/glm"
    DESTINATION include COMPONENT ${_he_sdk_component}
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.inl")
install(DIRECTORY "${nlohmann_json_SOURCE_DIR}/single_include/nlohmann"
    DESTINATION include COMPONENT ${_he_sdk_component})
install(DIRECTORY "${sdl3_SOURCE_DIR}/include/SDL3"
    DESTINATION include COMPONENT ${_he_sdk_component}
    PATTERN "SDL_test*.h" EXCLUDE
    PATTERN "SDL_opengl*.h" EXCLUDE
    PATTERN "SDL_egl.h" EXCLUDE)
# SDL's build generates SDL_revision.h and puts its dir first on the include
# path; installed after the source headers so it replaces theirs.
install(DIRECTORY "${sdl3_BINARY_DIR}/include-revision/SDL3"
    DESTINATION include COMPONENT ${_he_sdk_component})

# ── HorizonGame sources ──────────────────────────────────────────────────────
# Shipped as source, not as a library: the game's own dev features
# (HE_FEATURE_*) and the compiled-in configuration (CompiledBuildConfig.cpp +
# HEGameBuildConfig.h) are decided when the game is compiled. Runtime data
# (Shaders/, the Python plugin) is not here: the export folder of the prebuilt
# runtime already has it, and the SDK-built game is swapped into that folder.
file(GLOB _he_sdk_game_sources CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/HE_Game/src/*.cpp"
    "${CMAKE_SOURCE_DIR}/src/HE_Game/src/*.h"
    "${CMAKE_SOURCE_DIR}/src/HE_Game/src/*.mm")
install(FILES ${_he_sdk_game_sources}
    DESTINATION share/HorizonEngine/game COMPONENT ${_he_sdk_component})
install(FILES "${CMAKE_SOURCE_DIR}/cmake/sdk/template/CMakeLists.txt"
    DESTINATION share/HorizonEngine/template COMPONENT ${_he_sdk_component})

# ── CMake package ────────────────────────────────────────────────────────────
# Per imported target: the file names (generator expressions, so Windows DLL +
# import lib and SDL3's versioned name come out right) and the target's own
# interface definitions (HE_*_DLL, the profile), read here, after every
# target_compile_definitions has run. The directory-level definitions
# (add_compile_definitions in the root) are in no target's interface, so they
# are added by name. All of it is per lib set: HorizonEngineTargets-<profile>.cmake.
set(HE_SDK_GLOBAL_DEFINITIONS "")
if(WIN32)
    list(APPEND HE_SDK_GLOBAL_DEFINITIONS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(HE_PROFILING)
    list(APPEND HE_SDK_GLOBAL_DEFINITIONS HE_PROFILING_ENABLED)
endif()
foreach(_t IN LISTS _he_sdk_libs)
    get_target_property(_defs ${_t} INTERFACE_COMPILE_DEFINITIONS)
    if(NOT _defs)
        set(_defs "")
    endif()
    if(_defs MATCHES "\\$<")
        message(FATAL_ERROR "HorizonSDK: ${_t} has a generator expression in its "
                            "interface definitions (${_defs}); the SDK config cannot carry it")
    endif()
    set(HE_SDK_DEFS_${_t} "${_defs}")
endforeach()
# The HE_FEATURE_* defaults per profile live in Platform/BuildProfile.h (shipped
# in include/); an explicit FEATURES override on a library is in its list above.
set(HE_SDK_VULKAN_ENABLED OFF)
if(HE_VULKAN_ENABLED)
    set(HE_SDK_VULKAN_ENABLED ON)
endif()
set(HE_SDK_SDL_TARGET ${_he_sdl})
# Where the loadable files go: DLLs to bin/<profile> beside their import libs in lib/<profile>.
if(WIN32)
    set(HE_SDK_RUNTIME_SUBDIR bin)
    set(HE_SDK_IMPLIB TRUE)
else()
    set(HE_SDK_RUNTIME_SUBDIR lib)
    set(HE_SDK_IMPLIB FALSE)
endif()

set(_he_sdk_gen "${CMAKE_BINARY_DIR}/HorizonSDK")
set(_he_sdk_targets "HorizonEngineTargets-${_he_sdk_profile}.cmake")
configure_file("${CMAKE_SOURCE_DIR}/cmake/sdk/HorizonEngineTargets.cmake.in"
               "${_he_sdk_gen}/${_he_sdk_targets}.genex" @ONLY)
file(GENERATE
    OUTPUT "${_he_sdk_gen}/$<CONFIG>/${_he_sdk_targets}"
    INPUT  "${_he_sdk_gen}/${_he_sdk_targets}.genex")
# The neutral config has no generator expression, so configure_file is enough.
configure_file("${CMAKE_SOURCE_DIR}/cmake/sdk/HorizonEngineConfig.cmake.in"
               "${_he_sdk_gen}/HorizonEngineConfig.cmake" @ONLY)
# ExactVersion: the libraries have no stable ABI between engine versions.
write_basic_package_version_file("${_he_sdk_gen}/HorizonEngineConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY ExactVersion)
install(FILES
        "${_he_sdk_gen}/HorizonEngineConfig.cmake"
        "${_he_sdk_gen}/HorizonEngineConfigVersion.cmake"
        "${_he_sdk_gen}/$<CONFIG>/${_he_sdk_targets}"
        "${CMAKE_SOURCE_DIR}/cmake/sdk/HorizonEngineGame.cmake"
    DESTINATION ${_he_sdk_cmake_dir} COMPONENT ${_he_sdk_component})

# ── Header stamp ─────────────────────────────────────────────────────────────
# After every file above is in place (install scripts run in declaration
# order): one hash over include/ as it is now (but SDL_revision.h), written as the SDK's current
# stamp and as the stamp of this lib set. HorizonEngineConfig.cmake compares them.
install(CODE "set(_he_sdk_profile \"${_he_sdk_profile}\")" COMPONENT ${_he_sdk_component})
install(CODE [[
    set(_he_root "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")
    file(GLOB_RECURSE _he_files LIST_DIRECTORIES false RELATIVE "${_he_root}/include" "${_he_root}/include/*")
    list(SORT _he_files)
    # SDL's generated revision string depends on the git state of each tree's
    # SDL fetch ("HEAD-HASH-NOTFOUND" in one, "release-3.2.14" in the other); no ABI.
    list(REMOVE_ITEM _he_files "SDL3/SDL_revision.h")
    # HorizonVersion.h carries HE_GIT_COMMIT, fixed when each tree was configured.
    # The release tree is configured only when its command line changes, so after
    # any new commit the two trees disagree on it and the dev and release sets
    # reported a MISMATCH. The commit is a string macro; no ABI.
    list(REMOVE_ITEM _he_files "HorizonVersion.h")
    set(_he_all "")
    foreach(_he_f IN LISTS _he_files)
        file(SHA256 "${_he_root}/include/${_he_f}" _he_h)
        string(APPEND _he_all "${_he_f} ${_he_h}\n")
    endforeach()
    string(SHA256 _he_stamp "${_he_all}")
    set(_he_pkg "${_he_root}/lib/cmake/HorizonEngine")
    file(WRITE "${_he_pkg}/HorizonEngineHeaders.txt" "${_he_stamp}\n")
    file(WRITE "${_he_pkg}/HorizonEngineHeaders-${_he_sdk_profile}.txt" "${_he_stamp}\n")
    message(STATUS "HorizonSDK: '${_he_sdk_profile}' lib set installed, header stamp ${_he_stamp}")
]] COMPONENT ${_he_sdk_component})

# ── The target ───────────────────────────────────────────────────────────────
# Not ALL: a tree without an editor (a release-profile tree, an app flavour)
# builds it only when asked. The install script copies the files the
# dependencies below have just built.
add_custom_target(HorizonSDK
    COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}" --config $<CONFIG>
            --component ${_he_sdk_component} --prefix "${HE_ENGINE_SDK_DIR}"
    COMMENT "Installing the engine SDK's ${HE_BUILD_PROFILE} lib set into ${HE_ENGINE_SDK_DIR}"
    VERBATIM)
# The libraries without the install: what a second tree compiles beside the
# editor tree's own build (below) before it may install.
add_custom_target(HorizonSDKLibs)
add_dependencies(HorizonSDKLibs ${_he_sdk_libs} ${_he_sdk_runtime_only} ${_he_sdl})
if(TARGET HorizonEngineDeps)
    add_dependencies(HorizonSDKLibs HorizonEngineDeps)
endif()
add_dependencies(HorizonSDK HorizonSDKLibs)
# The editor pays for it on every build (topic 222), for the reason it already
# depends on HorizonGame: every export compiles its game against this tree's lib
# set at <editor>/EngineSDK, and nobody remembered `--target HorizonSDK`. It
# replaces lib/<this profile> only, so the release set beside it stays. The dmg
# target depends on the editor, so package_macos.sh finds the SDK fresh. Here and
# not beside the HorizonGame dependency in the root CMakeLists.txt: the target
# does not exist there yet.
if(TARGET HorizonEditor)
    add_dependencies(HorizonEditor HorizonSDK)
endif()
message(STATUS "HorizonEngine: SDK target HorizonSDK (${HE_BUILD_PROFILE} lib set) -> ${HE_ENGINE_SDK_DIR}")

# ── The release lib set, from a second tree (topic 222 step 5) ───────────────
# A Shipping export compiles against lib/release, which only a release-profile
# tree can build. A dev editor tree builds one in <tree>/sdk-release on every
# editor build, through scripts/build_engine_sdk.py (the profile is the only
# difference; options, compilers and FetchContent sources come from this
# cache). Measured on the M5 Air with the shared ccache: +0.8 s on a no-op
# editor build, none for one touched engine .cpp (both trees relink in parallel),
# the first build of the second tree 531 s (67 s configure, the rest compiling
# at -j5); a header edit costs at most that compile part
# (docs/engine-sdk-release-auto-2026-10-19.md).
#
# Two targets so the second tree compiles in parallel with this one and still
# installs after it: both installs write the shared include/ and its stamp.
# The libraries' step uses the console pool, so its progress shows live.
#
# Off by default in CI ($CI is set on every runner): ci.yml builds the set with
# the same script on a push only, the PR runs skip the second engine build.
if(DEFINED ENV{CI})
    set(_he_sdk_release_default OFF)
else()
    set(_he_sdk_release_default ON)
endif()
option(HE_SDK_RELEASE_SET
    "A dev editor tree also builds the engine SDK's release lib set (second tree in <tree>/sdk-release)"
    ${_he_sdk_release_default})
if(HE_SDK_RELEASE_SET AND HE_BUILD_PROFILE STREQUAL "dev" AND TARGET HorizonEditor)
    if(NOT Python3_Interpreter_FOUND)
        message(WARNING "HorizonSDK: no Python 3 interpreter, so the editor build cannot build "
                        "the release lib set; Shipping exports stay refused until "
                        "scripts/build_engine_sdk.py runs (or set HE_SDK_RELEASE_SET=OFF)")
    else()
        # Half the cores: the second tree compiles beside this tree's own jobs.
        cmake_host_system_information(RESULT _he_cores QUERY NUMBER_OF_LOGICAL_CORES)
        math(EXPR _he_jobs "${_he_cores} / 2")
        if(_he_jobs LESS 2)
            set(_he_jobs 2)
        endif()
        set(HE_SDK_RELEASE_JOBS ${_he_jobs} CACHE STRING
            "Parallel jobs of the second tree that builds the release lib set")
        set(HE_SDK_RELEASE_DIR "${CMAKE_BINARY_DIR}/sdk-release" CACHE PATH
            "Build tree of the engine SDK's release lib set")
        set(_he_sdk_release_cmd "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/build_engine_sdk.py"
            --editor-tree "${CMAKE_BINARY_DIR}" --build-dir "${HE_SDK_RELEASE_DIR}"
            --jobs ${HE_SDK_RELEASE_JOBS} --config $<CONFIG> --cmake "${CMAKE_COMMAND}")
        add_custom_target(HorizonSDKReleaseLibs
            COMMAND ${_he_sdk_release_cmd} --stage build
            COMMENT "Building the engine SDK's release lib set in ${HE_SDK_RELEASE_DIR}"
            USES_TERMINAL VERBATIM)
        add_custom_target(HorizonSDKRelease
            COMMAND ${_he_sdk_release_cmd} --stage install
            COMMENT "Installing the engine SDK's release lib set into ${HE_ENGINE_SDK_DIR}"
            VERBATIM)
        add_dependencies(HorizonSDKRelease HorizonSDK HorizonSDKReleaseLibs)
        add_dependencies(HorizonEditor HorizonSDKRelease)
        message(STATUS "HorizonEngine: release lib set built with the editor (${HE_SDK_RELEASE_DIR}, "
                       "-j${HE_SDK_RELEASE_JOBS}); HE_SDK_RELEASE_SET=OFF skips it")
    endif()
endif()

# ── The iOS SDK, from two more trees (Hive #364) ────────────────────────────
# An iOS export compiles the whole app on this Mac against EngineSDK-iphoneos
# beside the editor's EngineSDK: static libraries for the device, one lib set per
# profile (dev, and release for Shipping). A Mac editor tree builds both on every
# editor build through scripts/build_engine_sdk.py --ios (in <tree>/sdk-ios-dev
# and <tree>/sdk-ios-release, one after the other: they share include/). The
# script skips itself without Xcode's iOS SDK. Off in CI like the release set.
if(APPLE AND NOT HE_IOS AND TARGET HorizonEditor)
    option(HE_SDK_IOS_SET
        "A Mac editor tree also builds the iOS engine SDK (EngineSDK-iphoneos) for iOS exports"
        ${_he_sdk_release_default})
    if(HE_SDK_IOS_SET AND Python3_Interpreter_FOUND)
        cmake_host_system_information(RESULT _he_cores QUERY NUMBER_OF_LOGICAL_CORES)
        math(EXPR _he_ios_jobs "${_he_cores} / 2")
        set(_he_sdk_ios_cmd "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/build_engine_sdk.py"
            --editor-tree "${CMAKE_BINARY_DIR}" --ios --jobs ${_he_ios_jobs} --cmake "${CMAKE_COMMAND}")
        add_custom_target(HorizonSDKiOS
            COMMAND ${_he_sdk_ios_cmd} --profile dev --build-dir "${CMAKE_BINARY_DIR}/sdk-ios-dev"
            COMMAND ${_he_sdk_ios_cmd} --profile release --build-dir "${CMAKE_BINARY_DIR}/sdk-ios-release"
            COMMENT "Building the iOS engine SDK (dev + release lib sets)"
            USES_TERMINAL VERBATIM)
        add_dependencies(HorizonEditor HorizonSDKiOS)
        message(STATUS "HorizonEngine: iOS engine SDK built with the editor; HE_SDK_IOS_SET=OFF skips it")
    endif()
endif()
