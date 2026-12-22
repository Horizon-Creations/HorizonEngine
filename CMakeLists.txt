cmake_minimum_required(VERSION 3.20)
project(HorizonEngine VERSION 0.8.0 LANGUAGES CXX)

# CMP0135 (CMake >= 3.24): archives fetched via FetchContent URL get the
# extraction time as file timestamp instead of the archive's own, so a changed
# URL actually triggers a rebuild. Only the SQLite amalgamation is fetched as an
# archive; without this every configure prints a dev warning about it.
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# ─── iOS (Hive #364) ──────────────────────────────────────────────────────────
# Configure with -G Xcode or Ninja and -DCMAKE_SYSTEM_NAME=iOS (plus
# -DCMAKE_OSX_SYSROOT=iphonesimulator for the simulator); docs/ios-port-2026-12-11.md.
# iOS loads no unsigned code and no loose dylibs, so the engine libraries are static
# and the game links them whole. Everything that is a tool, an editor, a host-only
# dependency or a Desktop backend is switched off here, before its option() runs.
# APPLE stays true on iOS; HE_IOS separates the Mac-only branches.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(HE_IOS TRUE)
    if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "17.0" CACHE STRING "" FORCE)
    endif()
else()
    set(HE_IOS FALSE)
endif()

# ─── Web (Hive #358) ──────────────────────────────────────────────────────────
# Configure a tree of its own with emcmake cmake (tested with emsdk 7.0.5); the
# option follows the toolchain. wasm32, single-threaded, everything static;
# docs/research/web-export-wasm-webgpu-2026-12-10.md. The app-basic flavour links
# the Software renderer alone, the only backend that runs in a browser today.
option(HE_PLATFORM_WEB "Build the game runtime for the browser (set by the Emscripten toolchain)" OFF)
if(EMSCRIPTEN)
    set_property(CACHE HE_PLATFORM_WEB PROPERTY VALUE ON)
    set(HE_RUNTIME_FLAVOR "app-basic" CACHE STRING "" FORCE)
    # Emscripten compiles catch blocks out by default: the first throw would abort
    # the page. Every object has to agree, C too (Lua's longjmp), hence before the deps.
    add_compile_options(-fwasm-exceptions)
    add_link_options(-fwasm-exceptions)
elseif(HE_PLATFORM_WEB)
    message(FATAL_ERROR "HE_PLATFORM_WEB needs the Emscripten toolchain: configure with emcmake cmake")
endif()

# iOS and web build the game runtime and nothing else: no editor, tools, tests,
# embedded Python or host libraries.
if(HE_IOS OR HE_PLATFORM_WEB)
    set(HE_RUNTIME_ONLY TRUE)
    foreach(_he_off HE_ENABLE_MOLTENVK HE_ENABLE_ASSIMP HE_ENABLE_STEAM_AUDIO
                    HE_ENABLE_ASTC HE_ENABLE_FSR HE_ENABLE_XESS HE_ENABLE_DLSS
                    HE_BUILD_TESTS HE_VALIDATE_SHADERS)
        set(${_he_off} OFF CACHE BOOL "" FORCE)
    endforeach()
    set(HE_PREFER_MBEDTLS ON CACHE BOOL "" FORCE)
    set(HE_ENGINE_LIB_TYPE STATIC)
else()
    set(HE_RUNTIME_ONLY FALSE)
    set(HE_ENGINE_LIB_TYPE SHARED)
endif()

# ─── Architecture guard ──────────────────────────────────────────────────────
# This engine is built and shipped as x64. If CMake is configured from an x86
# toolchain environment (e.g. the "x86 Native Tools" prompt / vcvars32), the
# linker pulls in 32-bit CRT and Windows Kit libs and fails with a wall of
# cryptic LNK2019/LNK1120 "unresolved external symbol" errors (operator new,
# memcpy, _DllMainCRTStartup, …) plus LNK4272 machine-type conflicts. Catch
# that here with an actionable message instead. Use configure_x64.bat or an
# "x64 Native Tools" prompt.
if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND NOT HE_PLATFORM_WEB)  # the web build is wasm32
    message(FATAL_ERROR
        "HorizonEngine requires a 64-bit (x64) toolchain, but a 32-bit one was "
        "detected (CMAKE_SIZEOF_VOID_P=4). You likely configured from an x86 "
        "environment. Run configure_x64.bat or open an 'x64 Native Tools' "
        "command prompt and reconfigure with --fresh.")
endif()

# Objective-C++ is needed for the Metal backend and the ImGui Metal bridge.
# Must be enabled at the top level — enable_language() in subdirectories does
# not reliably propagate with all generators.
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

# ─── Windows headers ─────────────────────────────────────────────────────────
# <windows.h> (pulled in by the D3D11/D3D12 backends, SDL and the editor)
# defines min()/max() as function-like macros. They collide with
# std::min/std::max, std::numeric_limits<T>::max() and glm's min/max, producing
# cryptic C2589/C2059/C4003 "syntax error" cascades (e.g. in Math/AABB.h and
# EditorUI.cpp). NOMINMAX suppresses those macros engine-wide; WIN32_LEAN_AND_MEAN
# trims rarely-used Windows headers.
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# ─── Position-independent code ───────────────────────────────────────────────
# The engine modules (HorizonCore/Scene/Rendering) are shared libraries. On Linux,
# any static library linked into a shared object must be built with -fPIC, or ld
# aborts with "relocation R_X86_64_PC32 against symbol '…' can not be used when
# making a shared object; recompile with -fPIC" (hit first via lua_static, then
# astcenc). Enable PIC globally so every FetchContent static dependency (lua_static,
# astcenc, Jolt, Recast, glm, …) is position-independent. This is a no-op on macOS
# (PIC is the default there) and ignored by MSVC on Windows, so it is safe on all
# platforms and subsumes the per-target settings on lz4_static/zstd_static below.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ─── Floating-point contraction (GCC) ────────────────────────────────────────
# Jolt adds -mavx2 -mfma as PUBLIC options on x86, so everything linking it gets
# FMA, and GCC's default for GNU C++ is -ffp-contract=fast: it fuses a multiply
# and an add even across statements, after inlining, differently at every call
# site. The same glm product then rounds differently in two functions, and the
# engine relies on "same maths, same bits" (LODSystem's sibling memo against
# worldMatrixOf, propagateTransforms against worldPositionOf): on Linux 37 of 800
# LOD decisions on an exact boundary flipped (tests/test_lod.cpp). Jolt builds
# itself with -ffp-contract=off for the same reason; MSVC does not contract, and
# Clang's default (on) fuses only within one expression.
add_compile_options($<$<COMPILE_LANG_AND_ID:CXX,GNU>:-ffp-contract=off>)

# ─── MoltenVK (macOS, on by default when installed) ────────────────────────────
# Runs the Vulkan backend on a Mac through MoltenVK (Vulkan -> Metal): the same backend
# code as Windows/Linux, selectable next to Metal, and buildable/testable on a Mac.
# Metal stays the default backend. The dylib is linked directly and ships with the
# package (scripts/bundle_native_deps.sh relocates it like every other bundled dylib).
# A Mac without MoltenVK (brew install molten-vk) configures as before, Vulkan off.
if(APPLE)
    set(_he_mvk_default ON)
else()
    set(_he_mvk_default OFF)
endif()
option(HE_ENABLE_MOLTENVK "macOS: build the Vulkan backend on top of MoltenVK (brew install molten-vk)" ${_he_mvk_default})
include("${CMAKE_SOURCE_DIR}/cmake/HEMoltenVK.cmake")

# ─── SDL3 ──────────────────────────────────────────────────────────────────────
include(FetchContent)
# iOS takes a newer SDL: apps linked against the iOS 27 SDK must adopt the UIScene
# life cycle (UIKit traps at launch otherwise), which SDL has since 3.4. The desktop
# platforms stay on the version they are tested with.
if(HE_IOS)
    set(HE_SDL3_TAG release-3.4.22)
else()
    set(HE_SDL3_TAG release-3.2.14)
endif()
FetchContent_Declare(
    SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        ${HE_SDL3_TAG}
    GIT_SHALLOW    TRUE
)
if(HE_RUNTIME_ONLY)
    set(SDL_SHARED  OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC  ON  CACHE BOOL "" FORCE)
else()
    set(SDL_SHARED  ON  CACHE BOOL "" FORCE)
    set(SDL_STATIC  OFF CACHE BOOL "" FORCE)
endif()
set(SDL_TEST    OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(SDL3)

# ─── GLM ───────────────────────────────────────────────────────────────────────
FetchContent_Declare(
    glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG        1.0.1
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(glm)

# ─── EnTT ─────────────────────────────────────────────────────────────────────
# Vendored as header-only in src/HE_Scene/vendor/entt — no FetchContent needed.

# ─── nlohmann/json ────────────────────────────────────────────────────────────
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)
set(JSON_BuildTests      OFF CACHE BOOL "" FORCE)
set(JSON_Install         OFF CACHE BOOL "" FORCE)
set(JSON_MultipleHeaders OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(nlohmann_json)

# ─── Lua 5.4 ──────────────────────────────────────────────────────────────────
FetchContent_Declare(
    lua
    GIT_REPOSITORY https://github.com/walterschell/Lua.git
    GIT_TAG        v5.4.7
    GIT_SHALLOW    TRUE
)
set(LUA_BUILD_SHARED    OFF CACHE BOOL "" FORCE)
set(LUA_ENABLE_TESTING  OFF CACHE BOOL "" FORCE)
if(HE_RUNTIME_ONLY)  # lua/luac are command-line tools; an iOS executable must be an app bundle
    set(LUA_BUILD_BINARY   OFF CACHE BOOL "" FORCE)
    set(LUA_BUILD_COMPILER OFF CACHE BOOL "" FORCE)
endif()
FetchContent_MakeAvailable(lua)
if(HE_IOS)  # Lua's own switch: os.execute answers "no shell" instead of calling system()
    target_compile_definitions(lua_static PRIVATE LUA_USE_IOS)
endif()

# ─── Jolt Physics ─────────────────────────────────────────────────────────────
FetchContent_Declare(
    JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.5.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  Build
)
set(TARGET_HELLO_WORLD      OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES          OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER           OFF CACHE BOOL "" FORCE)
set(TARGET_UNIT_TESTS       OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL          OFF CACHE BOOL "" FORCE)
# Match the engine's /MD runtime — Jolt defaults to /MT which causes LNK2038
# "RuntimeLibrary conflict MTd_StaticDebug vs MDd_DynamicDebug" at link time.
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
# Jolt builds itself with /fp:fast on MSVC, and MSVC 14.52 under /fp:fast folds -0.0f
# to 0.0f: FlipSign and Quat::Conjugated become no-ops, every inverse rotation in the
# solver is wrong (joint limits flip, rays hit a mirrored slope). The deterministic
# build is Jolt's own switch to /fp:precise; a /fp:precise added on top would warn
# (D9025) inside Jolt's /WX build. MSVC only: clang keeps FMA and its own flags.
# Fixed upstream in Jolt v5.7.0 (jrouwe/JoltPhysics#2222); drop this once the tag
# above is >= v5.7.0.
if(MSVC)
    set(CROSS_PLATFORM_DETERMINISTIC ON CACHE BOOL "" FORCE)
endif()
FetchContent_MakeAvailable(JoltPhysics)

# ─── Recast Navigation ────────────────────────────────────────────────────────
FetchContent_Declare(
    recastnavigation
    GIT_REPOSITORY https://github.com/recastnavigation/recastnavigation.git
    GIT_TAG        main
    GIT_SHALLOW    TRUE
)
set(RECASTNAVIGATION_DEMO     OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_TESTS    OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(recastnavigation)

# ─── meshoptimizer (mesh LOD simplification, tool-only) ───────────────────────
# Static lib, MIT. Only ever linked into HorizonImporters (editor/asset_compiler
# build-time tool); never into HorizonGame. Approved as a new dependency by the
# human (Thema 331, step 2).
FetchContent_Declare(
    meshoptimizer
    GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
    GIT_TAG        v1.3
    GIT_SHALLOW    TRUE
)
set(MESHOPT_BUILD_DEMO     OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
set(MESHOPT_INSTALL        OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(meshoptimizer)
set_target_properties(meshoptimizer PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ─── Kein -g in den Release-Builds der Physik/Navigation ──────────────────────
# Jolt (option GENERATE_DEBUG_SYMBOLS, default ON) und Recast (add_compile_options(-g),
# ohne jede Bedingung) hängen -g an CMAKE_CXX_FLAGS, also an JEDE Konfiguration —
# auch an Release. Sichtbar wird das nur auf Linux: MSVC legt Debuginfo in separate
# .pdb, Apple-Clang lässt sie in den .o-Dateien (erst dsymutil baut ein .dSYM), GCC
# linkt DWARF dagegen IN die .so. libHorizonScene.so trug so 42 MB Debuginfo von 49 MB,
# im Tarball zweimal (Editor + gebündeltes Game): rund 30 der 68 MB Download, ohne dass
# eine einzige Compile-Unit davon Engine-Code gewesen wäre.
#
# Ein nachgestelltes -g0 gewinnt gegen das -g aus CMAKE_CXX_FLAGS, weil target-Optionen
# in der Kommandozeile dahinter stehen und beim letzten Vorkommen bleibt. Nur für Release
# — durch Jolt und Recast steppen zu können, ist genau der Zweck der anderen Konfigurationen.
if(NOT MSVC)
    foreach(_he_dep_tgt Jolt Recast Detour DetourCrowd DetourTileCache DebugUtils)
        if(TARGET ${_he_dep_tgt})
            target_compile_options(${_he_dep_tgt} PRIVATE $<$<CONFIG:Release>:-g0>)
        endif()
    endforeach()
endif()

# ─── LZ4 (hpak compression) ───────────────────────────────────────────────────
# Use system lz4 if available (Homebrew on macOS, package manager on Linux/Windows).
# Falls back gracefully: if not found, hpak entries can still be stored uncompressed.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LZ4 QUIET liblz4)
endif()
if(NOT LZ4_FOUND)
    find_path(LZ4_INCLUDE_DIRS lz4.h
        PATHS /opt/homebrew/include /usr/local/include /usr/include)
    find_library(LZ4_LIBRARIES NAMES lz4
        PATHS /opt/homebrew/lib /usr/local/lib /usr/lib)
    if(LZ4_INCLUDE_DIRS AND LZ4_LIBRARIES)
        set(LZ4_FOUND TRUE)
    endif()
endif()
if(LZ4_FOUND)
    message(STATUS "HorizonEngine: LZ4 found (system) — hpak compression enabled")
    add_library(lz4_import INTERFACE)
    target_include_directories(lz4_import INTERFACE ${LZ4_INCLUDE_DIRS})
    # pkg-config's LZ4_LIBRARIES is the BARE name ("lz4") — without the -L dir the
    # linker only finds it when Homebrew's lib dir happens to be on the default path
    # (true locally, NOT on CI runners → "ld: library 'lz4' not found"). Prefer the
    # absolute paths pkg-config also provides; fall back to name + link dirs.
    if(LZ4_LINK_LIBRARIES)
        target_link_libraries(lz4_import INTERFACE ${LZ4_LINK_LIBRARIES})
    else()
        if(LZ4_LIBRARY_DIRS)
            target_link_directories(lz4_import INTERFACE ${LZ4_LIBRARY_DIRS})
        endif()
        target_link_libraries(lz4_import INTERFACE ${LZ4_LIBRARIES})
    endif()
    add_library(lz4::lz4 ALIAS lz4_import)
    set(HE_HAVE_LZ4 TRUE)
else()
    # System LZ4 not found — build it from source so compression is always available
    # and gets distributed with the engine (statically linked into HorizonCore, no
    # extra DLL to ship). We intentionally skip lz4's own CMakeLists.txt (which
    # requires cmake_minimum_required < 3.5, removed in CMake 3.27) and create our
    # own minimal target directly from lz4's lib/ sources.
    message(STATUS "HorizonEngine: LZ4 not found on system — fetching v1.9.4 from source")
    FetchContent_Declare(
        lz4
        GIT_REPOSITORY https://github.com/lz4/lz4.git
        GIT_TAG        v1.9.4
        GIT_SHALLOW    TRUE
    )
    FetchContent_GetProperties(lz4)
    if(NOT lz4_POPULATED)
        # FetchContent_Populate downloads without calling add_subdirectory, which
        # lets us bypass lz4's old cmake_minimum_required.
        # CMP0169 (CMake >= 3.28) deprecates this form; suppress the warning.
        if(POLICY CMP0169)
            cmake_policy(SET CMP0169 OLD)
        endif()
        FetchContent_Populate(lz4)
        if(POLICY CMP0169)
            cmake_policy(SET CMP0169 NEW)
        endif()
    endif()
    # LZ4 is written in C; enable the C compiler for this target only.
    enable_language(C)
    add_library(lz4_static STATIC
        "${lz4_SOURCE_DIR}/lib/lz4.c"
        "${lz4_SOURCE_DIR}/lib/lz4hc.c"
    )
    target_include_directories(lz4_static PUBLIC "${lz4_SOURCE_DIR}/lib")
    set_target_properties(lz4_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(NOT TARGET lz4::lz4)
        add_library(lz4::lz4 ALIAS lz4_static)
    endif()
    set(HE_HAVE_LZ4 TRUE)
endif()

# ─── zstd (hpak ship codec + dictionary training) ─────────────────────────────
# Use system zstd if available (Homebrew on macOS, package manager elsewhere);
# otherwise build a minimal static lib from source. Falls back gracefully: without
# zstd, hpak still supports Store + LZ4 codecs.
if(PkgConfig_FOUND)
    pkg_check_modules(ZSTD QUIET libzstd)
endif()
if(NOT ZSTD_FOUND)
    find_path(ZSTD_INCLUDE_DIRS zstd.h
        PATHS /opt/homebrew/include /usr/local/include /usr/include)
    find_library(ZSTD_LIBRARIES NAMES zstd
        PATHS /opt/homebrew/lib /usr/local/lib /usr/lib)
    if(ZSTD_INCLUDE_DIRS AND ZSTD_LIBRARIES)
        set(ZSTD_FOUND TRUE)
    endif()
endif()
if(ZSTD_FOUND)
    message(STATUS "HorizonEngine: zstd found (system) — hpak zstd codec enabled")
    add_library(zstd_import INTERFACE)
    target_include_directories(zstd_import INTERFACE ${ZSTD_INCLUDE_DIRS})
    # Same bare-name pitfall as LZ4 above — prefer absolute paths from pkg-config.
    if(ZSTD_LINK_LIBRARIES)
        target_link_libraries(zstd_import INTERFACE ${ZSTD_LINK_LIBRARIES})
    else()
        if(ZSTD_LIBRARY_DIRS)
            target_link_directories(zstd_import INTERFACE ${ZSTD_LIBRARY_DIRS})
        endif()
        target_link_libraries(zstd_import INTERFACE ${ZSTD_LIBRARIES})
    endif()
    add_library(zstd::zstd ALIAS zstd_import)
    set(HE_HAVE_ZSTD TRUE)
else()
    message(STATUS "HorizonEngine: zstd not found on system — fetching v1.5.6 from source")
    FetchContent_Declare(
        zstd
        GIT_REPOSITORY https://github.com/facebook/zstd.git
        GIT_TAG        v1.5.6
        GIT_SHALLOW    TRUE
    )
    FetchContent_GetProperties(zstd)
    if(NOT zstd_POPULATED)
        if(POLICY CMP0169)
            cmake_policy(SET CMP0169 OLD)
        endif()
        FetchContent_Populate(zstd)
    endif()
    enable_language(C)
    file(GLOB ZSTD_SRC
        "${zstd_SOURCE_DIR}/lib/common/*.c"
        "${zstd_SOURCE_DIR}/lib/compress/*.c"
        "${zstd_SOURCE_DIR}/lib/decompress/*.c"
        "${zstd_SOURCE_DIR}/lib/dictBuilder/*.c")
    add_library(zstd_static STATIC ${ZSTD_SRC})
    target_include_directories(zstd_static PUBLIC "${zstd_SOURCE_DIR}/lib")
    target_compile_definitions(zstd_static PRIVATE ZSTD_DISABLE_ASM=1)
    set_target_properties(zstd_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(NOT TARGET zstd::zstd)
        add_library(zstd::zstd ALIAS zstd_static)
    endif()
    set(HE_HAVE_ZSTD TRUE)
endif()

# ─── SQLite (the `db` script group, docs/he-apps-plan.md Block C) ─────────────
# The AMALGAMATION, not the git repository: sqlite's own tree is built by a tcl
# script and ships no usable CMakeLists, while the amalgamation is two files and
# a header that every platform compiles the same way. The URL is versioned and
# hashed, so a build either gets exactly this SQLite or fails loudly.
#
# NOT the system libsqlite3, even though macOS ships one in its SDK: it is there
# on macOS, usually there on Linux and never there on Windows, so linking it
# would make `db` a feature that exists on two of the three platforms. A vendored
# 1.5 MB is the cheaper answer than a script row that is missing on Windows.
message(STATUS "HorizonEngine: fetching SQLite 3.47.2 (amalgamation) for the db script group")
FetchContent_Declare(
    sqlite3
    URL      https://sqlite.org/2024/sqlite-amalgamation-3470200.zip
    URL_HASH SHA256=aa73d8748095808471deaa8e6f34aa700e37f2f787f4425744f53fdd15a89c40
)
FetchContent_GetProperties(sqlite3)
if(NOT sqlite3_POPULATED)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_Populate(sqlite3)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 NEW)
    endif()
endif()
enable_language(C)
add_library(sqlite3_static STATIC "${sqlite3_SOURCE_DIR}/sqlite3.c")
target_include_directories(sqlite3_static PUBLIC "${sqlite3_SOURCE_DIR}")
# Everything an embedded database in a desktop application does not need. Each
# line is size or attack surface that would otherwise ship in every runtime:
#   OMIT_LOAD_EXTENSION — loading a .so through SQL is exactly the hole the
#     authorizer in EngineApi.cpp closes; switched off at compile time as well,
#     because two locks on that door cost nothing.
#   THREADSAFE=0 — every call happens on the frame thread, like the rest of the
#     script API, and the mutexes would be paid for on every statement.
#   OMIT_DEPRECATED / OMIT_COMPLETE — nothing here calls them.
target_compile_definitions(sqlite3_static PRIVATE
    SQLITE_OMIT_LOAD_EXTENSION=1
    SQLITE_THREADSAFE=0
    SQLITE_OMIT_DEPRECATED=1
    SQLITE_OMIT_COMPLETE=1
    SQLITE_DQS=0
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DEFAULT_FOREIGN_KEYS=1
)
set_target_properties(sqlite3_static PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ─── Crypto backend (hpak AES-256-GCM encryption) ─────────────────────────────
# Encryption of shipped assets is obfuscation against casual ripping, NOT a
# security boundary (the key ships with the game). The primary backend is system
# OpenSSL; if it isn't installed we fetch mbedTLS from source so AES-256-GCM is
# ALWAYS available and encryption is never silently disabled. Both feed the same
# backend-agnostic wrapper (src/HE_Core/src/Hpak/Aes256Gcm.cpp), selected at
# compile time via HE_HAVE_OPENSSL / HE_HAVE_MBEDTLS.
# Prefer the fetched, statically-linked mbedTLS over system OpenSSL for a fully
# self-contained build (no external libcrypto DLL on Windows). Set for the shipping /
# CI package build (-DHE_PREFER_MBEDTLS=ON); default keeps the faster system OpenSSL.
option(HE_PREFER_MBEDTLS "Use static mbedTLS for hpak crypto instead of system OpenSSL (self-contained)" OFF)
if(NOT OPENSSL_ROOT_DIR AND EXISTS "/opt/homebrew/opt/openssl@3")
    set(OPENSSL_ROOT_DIR "/opt/homebrew/opt/openssl@3")
endif()
if(NOT HE_PREFER_MBEDTLS)
    find_package(OpenSSL QUIET COMPONENTS Crypto)
endif()
if(OPENSSL_FOUND)
    message(STATUS "HorizonEngine: OpenSSL found (system) — hpak AES-256-GCM enabled")
    set(HE_HAVE_OPENSSL TRUE)
else()
    # No system OpenSSL — build mbedTLS instead (CMake-native, unlike OpenSSL's
    # Perl/nasm build). We fetch the RELEASE TARBALL, not the git tag: the tarball
    # ships the pre-generated sources so GEN_FILES can be OFF and no Python/Jinja2
    # codegen toolchain is needed. Only libmbedcrypto is used (GCM + CTR-DRBG).
    if(HE_PREFER_MBEDTLS)
        message(STATUS "HorizonEngine: HE_PREFER_MBEDTLS — fetching static mbedTLS for AES-256-GCM (self-contained)")
    else()
        message(STATUS "HorizonEngine: OpenSSL not found — fetching mbedTLS for AES-256-GCM")
    endif()
    # The release asset is served through a signed redirect that CI runners see
    # fail now and then (HTTP 618, the whole configure stops). ExternalProject
    # tries a URL list in turn, so the same asset listed three times is three
    # attempts; the hash still pins the one tarball.
    # The three come back within the same second, though, so CI also fetches the
    # tarball beforehand with spaced retries and names it in HE_MBEDTLS_TARBALL.
    set(_he_mbedtls_url https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.7/mbedtls-3.6.7.tar.bz2)
    set(_he_mbedtls_urls ${_he_mbedtls_url} ${_he_mbedtls_url} ${_he_mbedtls_url})
    if(DEFINED ENV{HE_MBEDTLS_TARBALL} AND EXISTS "$ENV{HE_MBEDTLS_TARBALL}")
        # Alone: ExternalProject refuses a local file inside a URL list (it strips
        # file:// itself), and the hash below still checks what CI fetched.
        file(TO_CMAKE_PATH "$ENV{HE_MBEDTLS_TARBALL}" _he_mbedtls_urls)
    endif()
    FetchContent_Declare(
        mbedtls
        URL      ${_he_mbedtls_urls}
        URL_HASH SHA256=a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6
    )
    set(ENABLE_PROGRAMS        OFF CACHE BOOL "" FORCE) # no sample apps
    set(ENABLE_TESTING         OFF CACHE BOOL "" FORCE) # no test suites (needs framework submodule)
    set(GEN_FILES              OFF CACHE BOOL "" FORCE) # tarball ships generated sources
    set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE) # don't -Werror mbedTLS on new MSVC
    FetchContent_MakeAvailable(mbedtls)
    if(TARGET mbedcrypto)
        set(HE_HAVE_MBEDTLS TRUE)
        message(STATUS "HorizonEngine: mbedTLS fetched — hpak AES-256-GCM enabled (mbedcrypto)")
    else()
        message(STATUS "HorizonEngine: mbedTLS target not found — hpak encryption disabled")
    endif()
endif()

# Backend-agnostic crypto usage requirements. Consumers (HorizonCore, hpak_packer)
# link `he_crypto` and get the right library plus HE_HAVE_CRYPTO and the concrete
# backend macro. Linking it is a no-op when neither backend resolved, in which case
# encryption is compiled out (Hpak::cryptoAvailable() returns false).
add_library(he_crypto INTERFACE)
if(HE_HAVE_OPENSSL)
    target_link_libraries(he_crypto INTERFACE OpenSSL::Crypto)
    target_compile_definitions(he_crypto INTERFACE HE_HAVE_CRYPTO HE_HAVE_OPENSSL)
elseif(HE_HAVE_MBEDTLS)
    target_link_libraries(he_crypto INTERFACE mbedcrypto)
    target_compile_definitions(he_crypto INTERFACE HE_HAVE_CRYPTO HE_HAVE_MBEDTLS)
endif()

# ─── libssh2 (Editor EngineContent SFTP sync, HE_ContentSync) ─────────────────
# The Editor's EngineContent library can be fetched on demand from a webhosting
# server over SFTP instead of shipping in full with every Editor download (see
# src/HE_ContentSync). Password auth is required (the configured account is not
# key-based), which the plain OpenSSH `sftp` CLI cannot do non-interactively in
# batch mode — so this links libssh2 directly rather than shelling out, mirroring
# how HorizonSourceControl shells out to `git` only because THAT protocol has no
# non-interactive password constraint to work around.
#
# Deliberately does NOT reuse he_crypto's OpenSSL/mbedTLS choice above: when that
# resolved to mbedTLS, it is a source build fetched by THIS SAME configure step —
# a real CMake target (`mbedcrypto`), but not yet a built file on disk. libssh2's
# own FindMbedTLS.cmake does a classic find_library() search for an already-built
# library, which cannot see an in-tree target that has not been compiled yet, and
# hard-fails the whole configure ("Could NOT find MbedTLS") the moment it tries —
# this broke CI (both the mbedTLS-preferring Windows and Linux legs) even though
# it worked locally (a dev machine's system OpenSSL was found instead). So libssh2
# gets its OWN, independent crypto backend resolution instead: WinCNG on Windows
# (a Windows OS component — zero external dependency, zero find_package risk),
# system OpenSSL everywhere else (present on effectively every Linux/macOS CI
# image and dev machine; HE_ContentSync is Editor-only tooling, not the shipped
# game, so a system OpenSSL runtime dependency here is a much smaller concern
# than it would be for the packaged build's own hpak crypto).
# libssh2's own build writes a Libssh2 package config into OUR binary dir. Once
# find_package() has cached that as Libssh2_DIR, every later configure "finds" it,
# skips the fetch above, and links a libssh2.lib that is no longer produced by any
# target ("missing and no known rule to make it"). So never accept a package config
# from inside the build tree, and never consult the user package registry.
if(Libssh2_DIR AND "${Libssh2_DIR}" MATCHES "^${CMAKE_BINARY_DIR}")
    unset(Libssh2_DIR CACHE)
endif()
if(NOT HE_RUNTIME_ONLY)
find_package(Libssh2 QUIET NO_CMAKE_PACKAGE_REGISTRY NO_CMAKE_SYSTEM_PACKAGE_REGISTRY)
if(NOT TARGET Libssh2::libssh2 AND NOT LIBSSH2_FOUND)
    if(WIN32)
        set(CRYPTO_BACKEND "WinCNG" CACHE STRING "" FORCE)
        # WinCNG ships with ECDSA/ECDH OFF, which leaves only the classic
        # diffie-hellman-group* key exchanges. Current OpenSSH-style servers
        # (the EngineContent host offers only curve25519-sha256 and
        # ecdh-sha2-nistp256) share none of those, so the handshake died with
        # "Unable to exchange encryption keys" before authentication was even
        # tried. ECDSA needs Windows 10 or later, which the Editor requires anyway.
        set(ENABLE_ECDSA_WINCNG ON CACHE BOOL "" FORCE)
    else()
        find_package(OpenSSL QUIET COMPONENTS Crypto)
        if(OPENSSL_FOUND)
            set(CRYPTO_BACKEND "OpenSSL" CACHE STRING "" FORCE)
        else()
            set(CRYPTO_BACKEND "" CACHE STRING "" FORCE)
        endif()
    endif()
    if(CRYPTO_BACKEND)
        message(STATUS "HorizonEngine: fetching libssh2 (crypto backend: ${CRYPTO_BACKEND})")
        set(BUILD_SHARED_LIBS_SAVE ${BUILD_SHARED_LIBS})
        set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE) # static libssh2, linked into HorizonContentSync only
        set(BUILD_TESTING     OFF CACHE BOOL "" FORCE)
        set(BUILD_EXAMPLES    OFF CACHE BOOL "" FORCE)
        set(ENABLE_ZLIB_COMPRESSION OFF CACHE BOOL "" FORCE) # not needed for our use (whole-file get/put)
        FetchContent_Declare(
            libssh2
            GIT_REPOSITORY https://github.com/libssh2/libssh2.git
            GIT_TAG        libssh2-1.11.1
            GIT_SHALLOW    TRUE
        )
        FetchContent_MakeAvailable(libssh2)
        set(BUILD_SHARED_LIBS ${BUILD_SHARED_LIBS_SAVE} CACHE BOOL "" FORCE)
        if(TARGET libssh2)
            set(HE_HAVE_LIBSSH2 TRUE)
            message(STATUS "HorizonEngine: libssh2 fetched — Editor EngineContent SFTP sync enabled")
        else()
            message(WARNING "HorizonEngine: libssh2 fetch did not produce a usable target — "
                             "Editor EngineContent SFTP sync (HE_ContentSync) will be unavailable.")
        endif()
    else()
        message(WARNING "HorizonEngine: no crypto backend resolved — libssh2 (and Editor "
                         "EngineContent SFTP sync) will be unavailable.")
    endif()
else()
    message(STATUS "HorizonEngine: libssh2 found (system) — Editor EngineContent SFTP sync enabled")
    set(HE_HAVE_LIBSSH2 TRUE)
endif()
endif() # NOT HE_RUNTIME_ONLY: libssh2 serves the editor only

# ─── Python (optional: CPython embedding for Python gameplay scripting) ───────
# Gameplay scripts can be written in Python (in addition to Lua). Dev builds link
# libpython; without it, the Python script backend is compiled out and only Lua
# is available. Shipping needs a bundled interpreter (see docs/scripting design).
# Interpreter is requested alongside Development.Embed so the shipping bundle step
# (src/HE_Game) can locate the stdlib (Python3_STDLIB) and run the interpreter to zip it.
if(NOT HE_RUNTIME_ONLY)  # host interpreter only: no embedded Python on the phone or in the browser
    find_package(Python3 QUIET COMPONENTS Interpreter Development.Embed)
else()
    find_package(Python3 QUIET COMPONENTS Interpreter)
endif()
if(Python3_Development.Embed_FOUND AND NOT HE_RUNTIME_ONLY)
    message(STATUS "HorizonEngine: Python3 found (${Python3_VERSION}) — Python scripting enabled")
    set(HE_HAVE_PYTHON TRUE)
else()
    message(STATUS "HorizonEngine: Python3 embed libs not found — Python scripting disabled (Lua only)")
endif()

# ─── Redistributable-build portability ────────────────────────────────────────
# Dependencies that pick CPU instructions at COMPILE time (today: astcenc) must be
# built for a fixed baseline ISA whenever the binary leaves this machine — a package
# built on a CI runner with AVX-512/AVX2 dies with SIGILL on an older user CPU the
# moment that code path runs. Local dev builds keep -march=native (faster cook, and
# the binary never leaves the machine); CI / release / DMG builds pass ON.
option(HE_PORTABLE_BUILD "Build CPU-specialised dependencies for a fixed baseline ISA instead of this machine's CPU (required for redistributed binaries)" OFF)
set(HE_ASTC_X86_ISA "sse4.1" CACHE STRING "x86-64 ASTC encoder baseline in a portable build: sse2 | sse4.1 | avx2")
set_property(CACHE HE_ASTC_X86_ISA PROPERTY STRINGS sse2 sse4.1 avx2)

# ─── astcenc (optional: ASTC texture compression cook) ─────────────────────────
# The pack-time texture cook can transcode RGBA8 → ASTC for GPUs that sample it
# (Apple-Silicon Metal). Without it, textures stay RGBA8 (+ baked mipmaps).
# Disable with -DHE_ENABLE_ASTC=OFF if the encoder fails to configure.
option(HE_ENABLE_ASTC "Fetch astc-encoder for ASTC texture cooking" ON)
if(HE_ENABLE_ASTC)
    FetchContent_Declare(
        astcenc
        GIT_REPOSITORY https://github.com/ARM-software/astc-encoder.git
        GIT_TAG        5.3.0
        GIT_SHALLOW    TRUE
    )
    set(ASTCENC_CLI             OFF CACHE BOOL "" FORCE)
    set(ASTCENC_UNITTEST        OFF CACHE BOOL "" FORCE)
    set(ASTCENC_INVARIANCE      OFF CACHE BOOL "" FORCE)

    # astcenc has NO runtime ISA dispatch: each ISA is a separate static lib compiled
    # with fixed -m flags, and all of them export the same astcenc_* symbols, so only
    # one can ever be linked into a binary. ASTCENC_UNIVERSAL_BUILD is not a dispatch
    # mode either — it is the macOS fat-binary path (x86_64 + x86_64h + arm64), it only
    # lipos the CLI and the shared lib (there is no universal *static* lib), and it
    # rejects ISA_NATIVE with a FATAL_ERROR. The ISA is therefore a configure-time
    # choice, and HE_PORTABLE_BUILD is what decides it.
    set(ASTCENC_UNIVERSAL_BUILD OFF CACHE BOOL "" FORCE)
    foreach(_he_isa ASTCENC_ISA_NATIVE ASTCENC_ISA_NONE ASTCENC_ISA_NEON
                    ASTCENC_ISA_AVX2 ASTCENC_ISA_SSE41 ASTCENC_ISA_SSE2)
        set(${_he_isa} OFF CACHE BOOL "" FORCE) # deterministic: never inherit a stale ISA
    endforeach()

    if(NOT HE_PORTABLE_BUILD)
        set(_he_astc_isa_opt ASTCENC_ISA_NATIVE)
        set(HE_ASTCENC_TARGET astcenc-native-static)
    else()
        # Target architecture, not host: on Apple, CMAKE_OSX_ARCHITECTURES wins.
        set(_he_astc_arch "${CMAKE_SYSTEM_PROCESSOR}")
        if(APPLE AND CMAKE_OSX_ARCHITECTURES)
            set(_he_astc_arch "${CMAKE_OSX_ARCHITECTURES}")
            list(LENGTH _he_astc_arch _he_astc_arch_count)
            if(_he_astc_arch_count GREATER 1)
                message(FATAL_ERROR
                    "HorizonEngine: astcenc builds one ISA (= one architecture) per configure and has no "
                    "universal static lib, so it cannot serve a fat CMAKE_OSX_ARCHITECTURES=${CMAKE_OSX_ARCHITECTURES} "
                    "build. Configure once per architecture and lipo the results, or pass -DHE_ENABLE_ASTC=OFF.")
            endif()
        endif()

        if(_he_astc_arch MATCHES "^(arm64|aarch64|ARM64)")
            # NEON is mandatory in the armv8-A baseline — always safe, no dispatch needed.
            set(_he_astc_isa_opt ASTCENC_ISA_NEON)
            set(HE_ASTCENC_TARGET astcenc-neon-static)
        elseif(_he_astc_arch MATCHES "^(x86_64|x86_64h|AMD64|amd64|i[3-6]86|x86)$")
            # Default baseline SSE4.1+POPCNT = Intel Nehalem (2008) / AMD Bulldozer (2011);
            # avx2 needs Haswell (2013)/Excavator (2015) and excludes noticeably more users.
            if(HE_ASTC_X86_ISA STREQUAL "sse4.1")
                set(_he_astc_isa_opt ASTCENC_ISA_SSE41)
            elseif(HE_ASTC_X86_ISA STREQUAL "avx2")
                set(_he_astc_isa_opt ASTCENC_ISA_AVX2)
            elseif(HE_ASTC_X86_ISA STREQUAL "sse2")
                set(_he_astc_isa_opt ASTCENC_ISA_SSE2)
            else()
                message(FATAL_ERROR "HorizonEngine: HE_ASTC_X86_ISA='${HE_ASTC_X86_ISA}' is not one of sse2|sse4.1|avx2")
            endif()
            set(HE_ASTCENC_TARGET astcenc-${HE_ASTC_X86_ISA}-static)
        else()
            # Unknown architecture (RISC-V, ppc64le, …): scalar fallback still builds.
            set(_he_astc_isa_opt ASTCENC_ISA_NONE)
            set(HE_ASTCENC_TARGET astcenc-none-static)
        endif()
    endif()
    set(${_he_astc_isa_opt} ON CACHE BOOL "" FORCE)

    FetchContent_MakeAvailable(astcenc)
    if(TARGET ${HE_ASTCENC_TARGET})
        set(HE_HAVE_ASTCENC TRUE)
        message(STATUS "HorizonEngine: astcenc found (${HE_ASTCENC_TARGET}) — ASTC texture cooking enabled")
    else()
        message(STATUS "HorizonEngine: astcenc target ${HE_ASTCENC_TARGET} not found — ASTC cooking disabled")
    endif()
endif()

# ─── Assimp (optional: FBX / OBJ / COLLADA / Blender mesh import) ─────────────
# The mesh importers read glTF natively (cgltf, vendored). Every other DCC
# interchange format comes in through Assimp, restricted to the importers we
# actually route (FBX, OBJ, COLLADA, Blender) so the static library stays small and
# nothing with a licence question (3DS, MD5, ...) is compiled in at all.
# Linked ONLY into HorizonImporters (editor + asset_compiler + tests) — never
# into the shipped game. Disable with -DHE_ENABLE_ASSIMP=OFF; the importer set
# then falls back to glTF only (HE_HAVE_ASSIMP is not defined).
#
# The Blender importer reads .blend files up to Blender 3.4 (gzip-compressed ones
# too, zstd ones not): Blender 3.5 moved the mesh data into generic attributes
# and Assimp's reader has no idea where the vertices went. For newer files the
# importer says so and points at File > Export > glTF 2.0 (AssimpMeshImport.cpp).
option(HE_ENABLE_ASSIMP "Fetch Assimp for FBX/OBJ/COLLADA/Blender mesh import" ON)
if(HE_ENABLE_ASSIMP)
    message(STATUS "HorizonEngine: fetching Assimp (FBX/OBJ/COLLADA/Blender importers only)")
    set(BUILD_SHARED_LIBS_SAVE ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE) # static assimp, linked into HorizonImporters only
    set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_FBX_IMPORTER             ON  CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_OBJ_IMPORTER             ON  CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_COLLADA_IMPORTER         ON  CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_BLEND_IMPORTER           ON  CACHE BOOL "" FORCE)
    set(ASSIMP_NO_EXPORT                      ON  CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_TESTS                    OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ASSIMP_TOOLS             OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_SAMPLES                  OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_DOCS                     OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ASSIMP_VIEW              OFF CACHE BOOL "" FORCE)
    set(ASSIMP_INSTALL                        OFF CACHE BOOL "" FORCE)
    set(ASSIMP_INSTALL_PDB                    OFF CACHE BOOL "" FORCE)
    set(ASSIMP_WARNINGS_AS_ERRORS             OFF CACHE BOOL "" FORCE)
    set(ASSIMP_INJECT_DEBUG_POSTFIX           OFF CACHE BOOL "" FORCE) # no "assimpd" — one name in every config
    set(ASSIMP_BUILD_USE_CCACHE               OFF CACHE BOOL "" FORCE)
    # Binary FBX files are zlib-deflated; Assimp's bundled zlib keeps this
    # self-contained on every platform (no find_package(ZLIB) roulette on CI).
    # Apple is the exception: that vendored zlib's classic-Mac-OS fdopen()
    # shim (zutil.h, guarded by TARGET_OS_MAC) collides with newer Xcode SDKs'
    # stricter fdopen() declaration, so use the system zlib there instead —
    # Apple ships and maintains it, no roulette involved.
    if(APPLE)
        set(ASSIMP_BUILD_ZLIB                 OFF CACHE BOOL "" FORCE)
    else()
        set(ASSIMP_BUILD_ZLIB                 ON  CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(
        assimp
        GIT_REPOSITORY https://github.com/assimp/assimp.git
        GIT_TAG        v6.0.5
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(assimp)
    set(BUILD_SHARED_LIBS ${BUILD_SHARED_LIBS_SAVE} CACHE BOOL "" FORCE)
    if(TARGET assimp::assimp)
        set(HE_HAVE_ASSIMP TRUE)
        # Assimp's own sample files (BSD-licensed, shipped in the source tree): the
        # tests read .blend fixtures from here instead of carrying binaries of ours.
        set(HE_ASSIMP_TEST_MODELS "${assimp_SOURCE_DIR}/test/models")
        message(STATUS "HorizonEngine: Assimp fetched — FBX/OBJ/COLLADA/Blender mesh import enabled")
    else()
        message(WARNING "HorizonEngine: Assimp fetch did not produce a usable target — "
                         "FBX/OBJ/COLLADA/Blender mesh import will be unavailable (glTF only).")
    endif()
else()
    message(STATUS "HorizonEngine: Assimp disabled (pass -DHE_ENABLE_ASSIMP=ON to enable FBX/OBJ/COLLADA/Blender import)")
endif()

# ─── Runtime flavour (docs/he-apps-plan.md A3b) ────────────────────────────────
# The exporter copies a runtime directory verbatim into a packaged build. There
# are THREE of them per platform, and they differ in exactly two things: which
# renderers are linked, and whether a shader cross-compiler is present.
#
#   game          all backends of the platform, shaderc ON      — as before
#   app-advanced  one forward renderer (Metal/GL), shaderc OFF  — tool with material graphs
#   app-basic     RendererSoftware alone,         shaderc OFF   — tool without effects
#
# This is a whole-tree switch and not a per-target one, because both differences
# are: HE_ENABLE_SHADERC decides whether glslang is even fetched, and the backend
# set is baked into one shared HorizonRendering. So an app runtime is its OWN
# build directory (scripts/build_runtimes.py drives them), never a second output
# of the game build — which is also what keeps the game build byte-identical to
# what it was before this switch existed.
set(HE_RUNTIME_FLAVOR "game" CACHE STRING
    "Which runtime this tree builds: game | app-advanced | app-basic")
set_property(CACHE HE_RUNTIME_FLAVOR PROPERTY STRINGS game app-advanced app-basic)
if(NOT HE_RUNTIME_FLAVOR MATCHES "^(game|app-advanced|app-basic)$")
    message(FATAL_ERROR "HE_RUNTIME_FLAVOR must be game, app-advanced or app-basic "
                        "(got '${HE_RUNTIME_FLAVOR}')")
endif()
if(NOT HE_RUNTIME_FLAVOR STREQUAL "game")
    # Forcing it silently would produce an app runtime that still carries the 5 MB
    # of glslang + SPIRV-Cross and measures like the game — the one thing the size
    # threshold exists to notice. So say it, once, and force it.
    if(HE_ENABLE_SHADERC)
        message(STATUS "HorizonEngine: runtime flavour '${HE_RUNTIME_FLAVOR}' — shader "
                       "cross-compiler forced OFF (it ships precompiled variants)")
    endif()
    set(HE_ENABLE_SHADERC OFF CACHE BOOL "" FORCE)
endif()
message(STATUS "HorizonEngine: runtime flavour '${HE_RUNTIME_FLAVOR}'")

# ─── Steam Audio (optional: HRTF / binaural spatial audio) ───────────────────
# miniaudio stays the mixer and the device; Steam Audio is the spatialiser the
# project can switch on (AudioBusConfig::spatialBackend, the Audio Mixer's
# "Spatial audio" combo, AudioEngine::setSpatialBackend). The SDK is Valve's
# prebuilt binary release (Apache-2.0): only phonon.h is needed to compile, and
# libphonon is loaded at RUN time (SteamAudio.cpp: dlopen / LoadLibrary), so no
# link step, no rpath and a missing library just means "stay on miniaudio".
#
# This flag decides what a tree contains. ON: HorizonScene compiles the backend
# (HE_HAVE_STEAM_AUDIO) and the library is copied next to the binaries. OFF: no
# phonon code in HorizonScene, nothing downloaded, nothing shipped — the game
# configures its own tree with -DHE_ENABLE_STEAM_AUDIO=OFF when it does not need
# it. The app runtime flavours leave it out (they are about size).
#
# The SDK is downloaded at CONFIGURE time on every platform (file(DOWNLOAD) with
# a pinned SHA-256; only the headers and the one platform's library are
# extracted from the ~180 MB zip, into the build tree's _deps). A failed
# download or an unpacked layout that differs is a warning and the backend is
# left out — configure never fails on it. HE_STEAM_AUDIO_ROOT points at an
# already unpacked SDK (the folder holding include/ and lib/) and skips the
# download, for offline CI. The SDK ships Windows x64, Linux x86_64 and macOS.
option(HE_ENABLE_STEAM_AUDIO "Compile the optional Steam Audio (HRTF) spatial backend and ship libphonon" ON)
set(HE_STEAM_AUDIO_ROOT "" CACHE PATH "Unpacked Steam Audio SDK (folder with include/ and lib/); empty = download at configure")
set(HE_STEAM_AUDIO_VERSION "4.8.1")
set(HE_STEAM_AUDIO_SHA256 "4a0aa5ec1176f38f0b0993a37c2259d9e86f27e22d5e24f83ec4c3cb9a1d5449")
set(HE_HAVE_STEAM_AUDIO FALSE)
set(HE_STEAM_AUDIO_LIB "")
set(HE_STEAM_AUDIO_INCLUDE_DIR "")
if(HE_ENABLE_STEAM_AUDIO AND NOT HE_RUNTIME_FLAVOR STREQUAL "game")
    message(STATUS "HorizonEngine: runtime flavour '${HE_RUNTIME_FLAVOR}' — Steam Audio left out")
elseif(HE_ENABLE_STEAM_AUDIO)
    if(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "(AMD64|x86_64|x64)")
        set(_sa_libdir "windows-x64")
        set(_sa_libname "phonon.dll")
    elseif(APPLE)
        set(_sa_libdir "osx")
        set(_sa_libname "libphonon.dylib")
    elseif(UNIX AND CMAKE_SYSTEM_PROCESSOR MATCHES "(x86_64|AMD64)")
        set(_sa_libdir "linux-x64")
        set(_sa_libname "libphonon.so")
    else()
        set(_sa_libdir "")
        message(STATUS "HorizonEngine: Steam Audio has no SDK build for ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR} — backend left out")
    endif()
    if(_sa_libdir)
        set(_sa_root "${HE_STEAM_AUDIO_ROOT}")
        if(NOT _sa_root)
            set(_sa_dir "${CMAKE_BINARY_DIR}/_deps/steamaudio-${HE_STEAM_AUDIO_VERSION}")
            set(_sa_root "${_sa_dir}/steamaudio")
            if(NOT EXISTS "${_sa_root}/lib/${_sa_libdir}/${_sa_libname}")
                set(_sa_zip "${_sa_dir}/steamaudio_${HE_STEAM_AUDIO_VERSION}.zip")
                message(STATUS "HorizonEngine: downloading Steam Audio SDK ${HE_STEAM_AUDIO_VERSION} (~180 MB, once per build tree)")
                file(DOWNLOAD
                    "https://github.com/ValveSoftware/steam-audio/releases/download/v${HE_STEAM_AUDIO_VERSION}/steamaudio_${HE_STEAM_AUDIO_VERSION}.zip"
                    "${_sa_zip}"
                    EXPECTED_HASH SHA256=${HE_STEAM_AUDIO_SHA256}
                    STATUS _sa_status SHOW_PROGRESS)
                list(GET _sa_status 0 _sa_rc)
                if(_sa_rc EQUAL 0)
                    file(ARCHIVE_EXTRACT INPUT "${_sa_zip}" DESTINATION "${_sa_dir}"
                        PATTERNS "steamaudio/include/*" "steamaudio/lib/${_sa_libdir}/*"
                                 "steamaudio/THIRDPARTY.md")
                    file(REMOVE "${_sa_zip}")   # 180 MB we do not need twice
                else()
                    list(GET _sa_status 1 _sa_msg)
                    message(WARNING "HorizonEngine: Steam Audio download failed (${_sa_msg}) — backend left out. "
                                    "Configure with -DHE_STEAM_AUDIO_ROOT=<unpacked SDK> or -DHE_ENABLE_STEAM_AUDIO=OFF.")
                    file(REMOVE "${_sa_zip}")
                endif()
            endif()
        endif()
        if(EXISTS "${_sa_root}/include/phonon.h" AND EXISTS "${_sa_root}/lib/${_sa_libdir}/${_sa_libname}")
            set(HE_HAVE_STEAM_AUDIO TRUE)
            set(HE_STEAM_AUDIO_INCLUDE_DIR "${_sa_root}/include")
            set(HE_STEAM_AUDIO_LIB "${_sa_root}/lib/${_sa_libdir}/${_sa_libname}")
            message(STATUS "HorizonEngine: Steam Audio enabled (${HE_STEAM_AUDIO_LIB})")
        elseif(NOT _sa_rc OR _sa_rc EQUAL 0)
            message(WARNING "HorizonEngine: Steam Audio SDK not found under '${_sa_root}' "
                             "(expected include/phonon.h and lib/${_sa_libdir}/${_sa_libname}) — backend left out")
        endif()
    endif()
else()
    message(STATUS "HorizonEngine: Steam Audio disabled (pass -DHE_ENABLE_STEAM_AUDIO=ON to compile the HRTF backend)")
endif()

include("${CMAKE_SOURCE_DIR}/cmake/HeFidelityFX.cmake")   # AMD FSR upscaler: HE_HAVE_FSR, HE_FSR_INCLUDE_DIRS, HE_FSR_RUNTIME_FILES
include("${CMAKE_SOURCE_DIR}/cmake/HeStreamline.cmake")   # NVIDIA DLSS via Streamline: HE_HAVE_STREAMLINE, HE_SL_INCLUDE_DIRS, HE_SL_RUNTIME_FILES
include("${CMAKE_SOURCE_DIR}/cmake/HeXess.cmake")        # Intel XeSS: HE_HAVE_XESS, HE_XESS_INCLUDE_DIRS, HE_XESS_RUNTIME_FILES

# ─── Shader cross-compiler: glslang + SPIRV-Cross (Material-System M0) ──────────
# Canonical GLSL → glslang → SPIR-V → SPIRV-Cross → MSL / HLSL / GLSL(-ES).
# The backbone for the cross-backend material system (docs/material-system-design.md).
# Disable with -DHE_ENABLE_SHADERC=OFF (skips the fetch + the he_shader_spike tool).
option(HE_ENABLE_SHADERC "Fetch glslang + SPIRV-Cross for cross-backend shader codegen" ON)
if(HE_ENABLE_SHADERC)
    # glslang (GLSL → SPIR-V). ENABLE_OPT=OFF avoids the SPIRV-Tools optimizer submodule.
    FetchContent_Declare(
        glslang
        GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
        GIT_TAG        15.4.0
        GIT_SHALLOW    TRUE
    )
    set(ENABLE_OPT               OFF CACHE BOOL "" FORCE) # no SPIRV-Tools optimizer dep
    set(GLSLANG_TESTS            OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL   OFF CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_BINARIES  OFF CACHE BOOL "" FORCE) # skip the standalone exes
    set(ENABLE_SPVREMAPPER       OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL              OFF CACHE BOOL "" FORCE) # we author canonical GLSL, not HLSL
    set(BUILD_TESTING            OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(glslang)

    # SPIRV-Cross (SPIR-V → MSL/HLSL/GLSL). Static libs, no CLI, no tests.
    FetchContent_Declare(
        spirv_cross
        GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
        GIT_TAG        vulkan-sdk-1.4.313.0
        GIT_SHALLOW    TRUE
    )
    set(SPIRV_CROSS_CLI          OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_GLSL  ON  CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_MSL   ON  CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_HLSL  ON  CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_CPP   OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SHARED       OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_STATIC       ON  CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(spirv_cross)

    if(TARGET glslang AND TARGET SPIRV AND TARGET spirv-cross-msl)
        set(HE_HAVE_SHADERC TRUE)
        message(STATUS "HorizonEngine: glslang + SPIRV-Cross found — shader cross-compile enabled")

        # Reusable in-process cross-compiler lib. glslang + SPIRV-Cross are linked
        # PRIVATE so consumers only need src/HE_Tools/ShaderCompiler/ShaderCompiler.h.
        add_library(he_shadercompiler STATIC
            ${CMAKE_SOURCE_DIR}/src/HE_Tools/ShaderCompiler/ShaderCompiler.cpp)
        target_include_directories(he_shadercompiler PUBLIC
            ${CMAKE_SOURCE_DIR}/src/HE_Tools/ShaderCompiler)
        target_link_libraries(he_shadercompiler PRIVATE
            glslang SPIRV glslang-default-resource-limits
            spirv-cross-core spirv-cross-glsl spirv-cross-msl spirv-cross-hlsl
            HorizonCore)   # HE::Log — shader compile failures go to the engine log
        target_compile_features(he_shadercompiler PUBLIC cxx_std_20)
        target_compile_definitions(he_shadercompiler PUBLIC HE_HAVE_SHADERC=1)

        # M0 spike: prove GLSL → SPIR-V → MSL/HLSL/GLSL end-to-end.
        add_executable(he_shader_spike ${CMAKE_SOURCE_DIR}/src/HE_Tools/ShaderCompiler/spike_main.cpp)
        target_link_libraries(he_shader_spike PRIVATE he_shadercompiler)
    else()
        message(STATUS "HorizonEngine: glslang/SPIRV-Cross targets not found — shader cross-compile disabled")
    endif()
endif()

# No glslang (switched off, or the fetch found nothing)? The TARGET still exists — it is
# just built from the stub, which answers every compile with "this build has no shader
# compiler" (src/HE_Tools/ShaderCompiler/ShaderCompilerStub.cpp).
#
# docs/he-apps-plan.md A3b: this is what makes the "App, Advanced an" runtime flavour a
# build option instead of a second renderer. Everything downstream — he_materialshader
# and through it all five backends — links the same target and the same header either
# way, so the material path stays COMPILED IN and keeps working from the precompiled
# variants in the .hpak. Only HE_HAVE_SHADERC is absent, and that now means exactly one
# thing: "no cross-compile at runtime", not "no materials".
if(NOT TARGET he_shadercompiler)
    add_library(he_shadercompiler STATIC
        ${CMAKE_SOURCE_DIR}/src/HE_Tools/ShaderCompiler/ShaderCompilerStub.cpp)
    target_include_directories(he_shadercompiler PUBLIC
        ${CMAKE_SOURCE_DIR}/src/HE_Tools/ShaderCompiler)
    target_compile_features(he_shadercompiler PUBLIC cxx_std_20)
    target_compile_definitions(he_shadercompiler PUBLIC HE_SHADERC_STUB=1)
    message(STATUS "HorizonEngine: he_shadercompiler is the STUB — shaders must come precompiled")
endif()

# ─── Tracy (optional profiling) ────────────────────────────────────────────────
# Enable with:  cmake -DHE_ENABLE_TRACY=ON ...
# Default OFF so production/CI builds have zero overhead.
option(HE_ENABLE_TRACY "Enable Tracy frame profiler instrumentation" OFF)
if(HE_ENABLE_TRACY)
    FetchContent_Declare(
        Tracy
        GIT_REPOSITORY https://github.com/wolfpld/tracy.git
        GIT_TAG        v0.11.1
        GIT_SHALLOW    TRUE
    )
    set(TRACY_ENABLE   ON  CACHE BOOL "" FORCE)
    set(TRACY_NO_EXIT  ON  CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(Tracy)
    message(STATUS "HorizonEngine: Tracy profiling ENABLED")
else()
    message(STATUS "HorizonEngine: Tracy profiling disabled (pass -DHE_ENABLE_TRACY=ON to enable)")
endif()

# ── In-engine profiler (EngineProfiler scopes / editor profiling window) ──────
# ON for development/editor builds; the HE_PROFILE_SCOPE_N macros expand to the
# EngineProfiler RAII timers. Turn OFF for a shipping GAME build
# (cmake -DHE_PROFILING=OFF ...) → the scope macros become no-ops, so the shipped
# game carries ZERO profiler overhead (not even the per-scope recording check).
# Defined globally (before add_subdirectory) so the shared engine libs that hold
# the system scopes (Terrain, render passes, …) are instrumented for the editor.
option(HE_PROFILING "In-engine EngineProfiler scopes (editor/dev)" ON)
if(HE_PROFILING)
    add_compile_definitions(HE_PROFILING_ENABLED)
    message(STATUS "HorizonEngine: in-engine profiler ENABLED (pass -DHE_PROFILING=OFF for a zero-overhead shipping game)")
else()
    message(STATUS "HorizonEngine: in-engine profiler compiled OUT (zero overhead)")
endif()

# ── Build profile: dev | release (HE_BUILD_PROFILE, he_target_build_profile) ──
# Only defines the option and the function; no engine target calls it yet, so
# every target compiles as before (the header's fallback is dev).
include("${CMAKE_SOURCE_DIR}/cmake/HorizonBuildProfile.cmake")

# ─── Deploy directories ────────────────────────────────────────────────────────
# Overridable with -DDEPLOY_DIR=... (CI packaging points it at the workspace; the
# default is the local dev deploy layout).
if(WIN32)
    set(_default_deploy_dir "C:/Users/conno/source/repos/HorizonEngineBuild")
else()
    set(_default_deploy_dir "${CMAKE_SOURCE_DIR}/out/deploy")
endif()
set(DEPLOY_DIR "${_default_deploy_dir}" CACHE PATH "Where the editor/game POST_BUILD deploys")
# One deploy root, one directory per runtime flavour (A3b): the exporter looks
# for them by these names next to the editor.
if(HE_RUNTIME_FLAVOR STREQUAL "app-advanced")
    set(HE_RUNTIME_DIR_NAME "AppAdvanced")
elseif(HE_RUNTIME_FLAVOR STREQUAL "app-basic")
    set(HE_RUNTIME_DIR_NAME "AppBasic")
else()
    set(HE_RUNTIME_DIR_NAME "Game")
endif()
set(DEPLOY_GAME   "${DEPLOY_DIR}/${HE_RUNTIME_DIR_NAME}")
set(DEPLOY_EDITOR "${DEPLOY_DIR}/Editor")
# An app-flavour tree must never write into the editor deploy. It builds a
# Software-only (or one-backend, shaderc-free) libHorizonRendering, and
# he_deploy_dll copies every engine library into DEPLOY_EDITOR unconditionally —
# a flavour build would quietly replace the editor's renderer with one that
# cannot compile a shader. Building only --target HorizonGame does not save you:
# the libraries are its dependencies, so their POST_BUILD steps run too.
if(NOT HE_RUNTIME_FLAVOR STREQUAL "game")
    set(DEPLOY_EDITOR "${CMAKE_BINARY_DIR}/deploy-editor-unused")
endif()

# ─── Linux: find bundled .so next to the executable ($ORIGIN) ───────────────────
# The editor/game POST_BUILD copies the engine .so (HorizonCore/Scene/Rendering/
# Tools) flat next to the binary. For a downloaded package to run, each binary must
# look beside itself for its libraries. DT_RUNPATH is NOT transitive, so $ORIGIN has
# to be on the executable AND every shared lib. Appending to CMAKE_BUILD_RPATH adds
# $ORIGIN to every target configured below (it is added to — not replacing — the
# auto build-tree rpath, so the build-tree binaries and ctest still resolve libs).
# macOS uses @executable_path rpaths set per-target + install_name_tool in
# package_macos.sh; Windows has no rpath concept.
if(UNIX AND NOT APPLE)
    set(CMAKE_BUILD_RPATH "$ORIGIN")
endif()

# Reusable CPython-runtime bundling (he_bundle_python) for the shipped game + editor.
include("${CMAKE_SOURCE_DIR}/cmake/BundlePython.cmake")

# ─── MSVC C++ runtime bundling ─────────────────────────────────────────────────
# The engine ships multiple DLLs (HorizonCore/Scene/Rendering/Tools, SDL3) that must
# share one CRT heap, so it links the dynamic CRT (/MD) — meaning a clean Windows PC
# would otherwise need the VC++ redistributable. Static-linking (/MT) is NOT an option
# here: each DLL would get its own CRT heap and a malloc-in-one/free-in-another across
# a DLL boundary crashes. So we bundle the redist DLLs (vcruntime140.dll, msvcp140.dll,
# …) next to the executable instead — self-contained, no redist install.
if(WIN32)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP ON) # we copy manually — no install() rule
    include(InstallRequiredSystemLibraries)
endif()
# he_bundle_crt(<target> <dest>): POST_BUILD-copy the MSVC runtime DLLs into <dest>.
function(he_bundle_crt target dest)
    if(WIN32 AND CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${dest}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} "${dest}"
            COMMENT "Bundling the MSVC C++ runtime into ${dest}"
            VERBATIM)
    endif()
endfunction()

# ─── MSVC main-thread stack: 8 MB, like macOS/Linux ───────────────────────────
# Windows reserves 1 MB per thread by default; macOS and Linux give the main
# thread 8 MB. Recursive engine code is sized against the latter. Measured case
# (Thema 152): the material-graph codegen recurses once per graph level through
# emitNode (MaterialGraph.cpp), whose frame is 0x9E08 bytes (~40 KB) in Debug
# and 0x55B8 (~22 KB) at /O2 — so 1 MB held only ~24 levels in Debug and ~45 in
# Release, and the engine's water material (23 levels deep under MSVC's
# evaluation order) overflowed a Debug he_tests run outright; a user graph past
# ~45 levels would do the same to a Release editor. EXE flags only: /STACK is
# meaningless on a DLL, and threads created with stack size 0 (std::thread)
# inherit the executable's reserve. Reserve is address space, not memory.
if(MSVC)
    string(APPEND CMAKE_EXE_LINKER_FLAGS " /STACK:8388608")
endif()

# ─── Deploy helper ─────────────────────────────────────────────────────────────
# Usage: he_deploy_dll(<target>)
# Adds POST_BUILD steps that copy the DLL to DEPLOY_EDITOR and optionally
# DEPLOY_GAME every time the target is rebuilt.
# he_deploy_dll copies the DLL only to the Editor deploy directory.
# Game DLLs are compiled separately (without HE_EDITOR) and deployed
# by the HorizonGame post-build step.
function(he_deploy_dll target)
    if(HE_RUNTIME_ONLY)  # no editor deploy: the libraries are static and live in the game
        return()
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_EDITOR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${target}> "${DEPLOY_EDITOR}"
        VERBATIM
    )
endfunction()

# ─── Version header (codename + version → generated HorizonVersion.h) ────────────
# Sky-themed release codename (see docs/version-codenames.md). Change this one line
# per release; it surfaces in the editor title/Project Hub and drives the DMG theme.
# FORCE so editing this line always wins over a value already stored in the CMake
# cache — without it, a reconfigure keeps the old cached codename (the version from
# project() updates, but the codename would silently stay stale).
set(HE_VERSION_CODENAME "Equinox" CACHE STRING "Sky-themed codename for this release" FORCE)
# The commit this build comes from, for the log's Build line: a bug report with only a build
# time cannot say which side of a fix the package is on. Read at configure time, so a local
# build shows the commit it was last configured at; CI configures fresh. "unknown" without git.
set(HE_GIT_COMMIT "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=10 HEAD
                    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
                    OUTPUT_VARIABLE HE_GIT_COMMIT_OUT OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE HE_GIT_COMMIT_RC ERROR_QUIET)
    if(HE_GIT_COMMIT_RC EQUAL 0 AND HE_GIT_COMMIT_OUT)
        set(HE_GIT_COMMIT "${HE_GIT_COMMIT_OUT}")
    endif()
endif()
configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/HorizonVersion.h.in"
    "${CMAKE_BINARY_DIR}/generated/HorizonVersion.h"
    @ONLY)
# Global so every engine lib + the editor can #include "HorizonVersion.h".
include_directories("${CMAKE_BINARY_DIR}/generated")

add_subdirectory(src/HE_Core)
add_subdirectory(src/HE_Net)
# Editor-only; deliberately absent from HE_Game's and hc_codegen's deploy lists.
if(NOT HE_RUNTIME_ONLY)
    add_subdirectory(src/HE_SourceControl)
endif()
# Editor-only, same reasoning as HE_SourceControl. Skipped entirely when libssh2
# could not be resolved (see the libssh2 block above) — the Editor still builds
# and runs, it just falls back to whatever EngineContent is present on disk.
if(HE_HAVE_LIBSSH2)
    add_subdirectory(src/HE_ContentSync)
    # The Editor updating itself over SFTP, on a SECOND account of its own. It
    # reuses HorizonContentSync's SftpClient (which takes the endpoint as an
    # argument) and so needs that target; it shares neither its account nor any
    # of its code paths.
    add_subdirectory(src/HE_SelfUpdate)
endif()
add_subdirectory(src/HE_Scene)
# After HE_Scene: the Python plugin links it (and is loaded by it at runtime).
add_subdirectory(src/HE_Python)
add_subdirectory(src/HE_Rendering)
# The four engine libraries as one HorizonEngine library, for the game and the
# SDK only. After the four and the Python plugin, before HE_Game, which links it.
include("${CMAKE_SOURCE_DIR}/cmake/HorizonEngineBundle.cmake")
if(NOT HE_RUNTIME_ONLY)
    add_subdirectory(src/HE_Tools)
endif()
add_subdirectory(src/HE_Game)
# An app-flavour tree builds a runtime, not an editor. Skipping the subdirectory
# is not a saving of build time alone: HE_Editor links every backend by name
# (ImGui has a backend file per renderer), so keeping it would drag exactly the
# libraries this flavour exists to leave out back into the tree.
if(HE_RUNTIME_FLAVOR STREQUAL "game" AND NOT HE_RUNTIME_ONLY)
    add_subdirectory(src/HE_Editor)
endif()

# Building the editor always (re)builds + deploys the game runtime: the editor's
# Build > Export ships those binaries, and a stale/missing out/deploy/Game
# silently produced data-only, unrunnable exports.
if(TARGET HorizonEditor AND TARGET HorizonGame)
    add_dependencies(HorizonEditor HorizonGame)
endif()

# ─── Engine SDK (install component HorizonSDK, target HorizonSDK) ─────────────
# After every library: it reads their final interface definitions.
include("${CMAKE_SOURCE_DIR}/cmake/HorizonSDK.cmake")

# ─── Tests ─────────────────────────────────────────────────────────────────────
option(HE_BUILD_TESTS "Build the doctest unit tests" ON)
if(HE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
