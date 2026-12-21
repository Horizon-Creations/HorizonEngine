# ─── Steamworks SDK (optional: Steam lifecycle, achievements, lobbies, overlay) ───────────────
# docs/steamworks-sdk-2026-12-21.md. The SDK is NOT in this repository and is not downloaded: it sits behind Valve's partner
# login, and its licence allows redistributing redistributable_bin/ with a game, not headers or libraries in a public source
# tree. HE_STEAMWORKS_SDK_ROOT points at a locally unpacked sdk/ folder (the one holding public/ and redistributable_bin/).
# Without it the tree builds as if Steam did not exist; configure never fails on it. steam_api is meant to be loaded at RUN
# time like libphonon, so nothing is linked here. Desktop x64 Windows/Linux and macOS only; CMAKE_SYSTEM_NAME rather than
# APPLE/UNIX, which would also match iOS, Android and Emscripten.
option(HE_ENABLE_STEAMWORKS "Compile the optional Steamworks integration (needs HE_STEAMWORKS_SDK_ROOT)" ON)
set(HE_STEAMWORKS_SDK_ROOT "" CACHE PATH "Unpacked Steamworks SDK (the sdk/ folder with public/ and redistributable_bin/)")
set(HE_HAVE_STEAMWORKS FALSE)
set(HE_STEAMWORKS_INCLUDE_DIR "")
set(HE_STEAMWORKS_LIB "")   # the redistributable runtime library

set(_sw_lib "")
if(CMAKE_SYSTEM_NAME STREQUAL "Windows" AND CMAKE_SYSTEM_PROCESSOR MATCHES "(AMD64|x86_64|x64)")
    set(_sw_lib "redistributable_bin/win64/steam_api64.dll")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(_sw_lib "redistributable_bin/osx/libsteam_api.dylib")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "(x86_64|AMD64)")
    set(_sw_lib "redistributable_bin/linux64/libsteam_api.so")
endif()

if(NOT HE_ENABLE_STEAMWORKS)
    message(STATUS "HorizonEngine: Steamworks disabled (HE_ENABLE_STEAMWORKS=OFF)")
elseif(NOT HE_RUNTIME_FLAVOR STREQUAL "game")
    message(STATUS "HorizonEngine: runtime flavour '${HE_RUNTIME_FLAVOR}' — Steamworks left out")
elseif(NOT _sw_lib)
    message(STATUS "HorizonEngine: Steamworks has no SDK build for ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR} — left out")
elseif(NOT HE_STEAMWORKS_SDK_ROOT)
    message(STATUS "HorizonEngine: Steamworks left out (no SDK; set HE_STEAMWORKS_SDK_ROOT to an unpacked sdk/ folder)")
elseif(EXISTS "${HE_STEAMWORKS_SDK_ROOT}/public/steam/steam_api.h" AND EXISTS "${HE_STEAMWORKS_SDK_ROOT}/${_sw_lib}")
    set(HE_HAVE_STEAMWORKS TRUE)
    set(HE_STEAMWORKS_INCLUDE_DIR "${HE_STEAMWORKS_SDK_ROOT}/public")
    set(HE_STEAMWORKS_LIB "${HE_STEAMWORKS_SDK_ROOT}/${_sw_lib}")
    message(STATUS "HorizonEngine: Steamworks enabled (${HE_STEAMWORKS_LIB})")
else()
    message(WARNING "HorizonEngine: Steamworks SDK not found under '${HE_STEAMWORKS_SDK_ROOT}' "
                    "(expected public/steam/steam_api.h and ${_sw_lib}) — left out")
endif()
