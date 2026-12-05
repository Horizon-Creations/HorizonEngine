# ─── Intel XeSS: headers + Intel-signed runtime DLLs ──────────────────────────────────────────
# docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md (steps 18/19). The XeSS SDK 3.0.2 (intel/xess) is consumed as Intel ships
# it: C headers to compile against and Intel-signed DLLs loaded at RUN time (LoadLibrary beside the engine module, then
# GetProcAddress), so nothing is linked. Windows x64; XeSS Super Resolution on D3D12 and Vulkan (libxess.dll: Intel's XMX
# path on Arc, the cross-vendor DP4a path elsewhere), XeSS Frame Generation (libxess_fg.dll) and XeLL (libxell.dll) on
# D3D12. D3D11 (libxess_dx11.dll) runs on Intel Arc only and is not taken.
#
# Downloaded at CONFIGURE time (owner's OK, 28.11.): the release ZIP (77 MB, pinned SHA-256), once per build tree, into
# _deps; only the files below are extracted and each DLL is checked against its own hash, then the ZIP is deleted. A failed
# download is a warning and XeSS is left out; configure never fails on it. HE_XESS_SDK_ROOT points at a folder laid out like
# the ZIP (inc/, bin/, LICENSE.txt) and skips the download.
#
# Licence: Intel Simplified Software License — redistribution of the unmodified binaries is allowed if the copyright notice
# and the terms travel with them (LICENSE.txt, as INTEL_XESS_LICENSE.txt, beside the DLLs in the editor and the game).
option(HE_ENABLE_XESS "Download Intel XeSS and compile the XeSS upscaler / frame generation (D3D12 / Vulkan)" ON)
set(HE_XESS_SDK_ROOT "" CACHE PATH "Folder laid out like the XeSS SDK ZIP; empty = download at configure")
set(HE_XESS_SDK_VERSION "3.0.2")
set(HE_HAVE_XESS FALSE)
set(HE_XESS_INCLUDE_DIRS "")
set(HE_XESS_RUNTIME_FILES "")   # the DLLs and the licence, copied beside the engine

if(HE_ENABLE_XESS AND NOT HE_RUNTIME_FLAVOR STREQUAL "game")
    message(STATUS "HorizonEngine: runtime flavour '${HE_RUNTIME_FLAVOR}' — XeSS left out")
elseif(HE_ENABLE_XESS AND WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "(AMD64|x86_64|x64)")
    # path inside the ZIP, SHA-256 (the DLLs are Intel-signed)
    set(_xs_files
        "inc/xess/xess.h"                 ""
        "inc/xess/xess_d3d12.h"           ""
        "inc/xess/xess_vk.h"              ""
        "inc/xess_fg/xefg_swapchain.h"    ""
        "inc/xess_fg/xefg_swapchain_d3d12.h" ""
        "inc/xell/xell.h"                 ""
        "inc/xell/xell_d3d12.h"           ""
        "bin/libxess.dll"                 251659dd84a3e84de67c886a4186e01f3eca49b00641906fe38bb6b807e5d5b7
        "bin/libxess_fg.dll"              ec5e0c65e075570c6ede72618bb666d0be0c2e10b2ea9762c0fe8cb8e375ab27
        "bin/libxell.dll"                 d2030dcd694fda8f2ec7e044b13e6db8f0b56d4ba9113a5efad334e3f3ded8c7
        "LICENSE.txt"                     784be42c39a4a4d03cf85d88e15e59d75828fca773ce45b8dbfffbd7eaf208df
        "third-party-programs.txt"        e8d8899dbfc4de0e8ca25560be9358e03c1405d7c956d20a1838c3c709b9b51c)
    set(_xs_root "${HE_XESS_SDK_ROOT}")
    list(LENGTH _xs_files _xs_n)
    math(EXPR _xs_last "${_xs_n} - 1")
    # Every pinned file present with its hash?
    function(_he_xess_complete root out)
        set(_ok TRUE)
        foreach(_i RANGE 0 ${_xs_last} 2)
            math(EXPR _j "${_i} + 1")
            list(GET _xs_files ${_i} _f)
            list(GET _xs_files ${_j} _h)
            if(NOT EXISTS "${root}/${_f}")
                set(_ok FALSE)
            elseif(_h)
                file(SHA256 "${root}/${_f}" _got)
                if(NOT _got STREQUAL _h)
                    set(_ok FALSE)
                endif()
            endif()
        endforeach()
        set(${out} ${_ok} PARENT_SCOPE)
    endfunction()
    if(NOT _xs_root)
        set(_xs_root "${CMAKE_BINARY_DIR}/_deps/xess-${HE_XESS_SDK_VERSION}")
        _he_xess_complete("${_xs_root}" _xs_have)
        if(NOT _xs_have)
            set(_zip "${_xs_root}/XeSS_SDK_${HE_XESS_SDK_VERSION}.zip")
            message(STATUS "HorizonEngine: downloading Intel XeSS SDK ${HE_XESS_SDK_VERSION} (77 MB, once per build tree)")
            file(DOWNLOAD "https://github.com/intel/xess/releases/download/v${HE_XESS_SDK_VERSION}/XeSS_SDK_${HE_XESS_SDK_VERSION}.zip"
                 "${_zip}" EXPECTED_HASH SHA256=88b8a373f30e33f3558a77a93e634f11b8132fc3047ea1a8edeead32b8471990 STATUS _st)
            list(GET _st 0 _rc)
            if(_rc EQUAL 0)
                set(_members "")
                foreach(_i RANGE 0 ${_xs_last} 2)
                    list(GET _xs_files ${_i} _f)
                    list(APPEND _members "${_f}")
                endforeach()
                execute_process(COMMAND ${CMAKE_COMMAND} -E tar xf "${_zip}" -- ${_members}
                                WORKING_DIRECTORY "${_xs_root}" RESULT_VARIABLE _xrc)
                if(NOT _xrc EQUAL 0)
                    message(WARNING "HorizonEngine: XeSS ZIP extraction failed (${_xrc}) — XeSS left out")
                endif()
            else()
                list(GET _st 1 _msg)
                message(WARNING "HorizonEngine: XeSS download failed (${_msg}) — XeSS left out. "
                                "Configure with -DHE_XESS_SDK_ROOT=<unpacked SDK> or -DHE_ENABLE_XESS=OFF.")
            endif()
            file(REMOVE "${_zip}")
        endif()
    endif()
    _he_xess_complete("${_xs_root}" _xs_complete)
    if(_xs_complete)
        set(HE_HAVE_XESS TRUE)
        set(HE_XESS_INCLUDE_DIRS "${_xs_root}/inc")
        configure_file("${_xs_root}/LICENSE.txt" "${_xs_root}/INTEL_XESS_LICENSE.txt" COPYONLY)
        configure_file("${_xs_root}/third-party-programs.txt" "${_xs_root}/INTEL_XESS_THIRD_PARTY_PROGRAMS.txt" COPYONLY)
        set(HE_XESS_RUNTIME_FILES
            "${_xs_root}/bin/libxess.dll" "${_xs_root}/bin/libxess_fg.dll" "${_xs_root}/bin/libxell.dll"
            "${_xs_root}/INTEL_XESS_LICENSE.txt" "${_xs_root}/INTEL_XESS_THIRD_PARTY_PROGRAMS.txt")
        message(STATUS "HorizonEngine: Intel XeSS ${HE_XESS_SDK_VERSION} enabled (${_xs_root})")
    else()
        message(WARNING "HorizonEngine: XeSS SDK incomplete under '${_xs_root}' — XeSS left out")
    endif()
elseif(HE_ENABLE_XESS)
    message(STATUS "HorizonEngine: XeSS needs Windows x64 (D3D12 / Vulkan) — left out")
endif()
