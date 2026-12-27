cmake_minimum_required(VERSION 3.20)
project(HorizonRendering VERSION 1.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ─── GLAD
add_library(glad STATIC
    glad/src/glad.c)
target_include_directories(glad PUBLIC
    glad/include
)

set(HE_CORE_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/../HE_Core/include)

# ─── Shared cross-backend material shader layer ────────────────────────────────
# Backend-agnostic: MaterialAsset custom GLSL → per-backend source via he::shaderc.
# Every backend links this and builds its own pipeline object from the shared source.
# ALWAYS built: he_shadercompiler is either the real cross-compiler or the stub that
# answers every compile with a failure (root CMakeLists). The difference is
# HE_HAVE_SHADERC, and it means one thing only — "may cross-compile at runtime".
# The material path itself, precompiled variants included, is in every build.
add_library(he_materialshader STATIC
    src/material/MaterialShaderLibrary.cpp
    include/material/MaterialShaderLibrary.h
    src/material/MaterialShaderBake.cpp
    include/material/MaterialShaderBake.h)
target_include_directories(he_materialshader PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${HE_CORE_INCLUDE})
target_link_libraries(he_materialshader PUBLIC HorizonCore PRIVATE he_shadercompiler)
target_compile_features(he_materialshader PUBLIC cxx_std_20)
if(HE_HAVE_SHADERC)
    target_compile_definitions(he_materialshader PUBLIC HE_HAVE_SHADERC=1)
endif()

# ─── AMD FSR 1 (EASU + RCAS), shared by every spatially upscaling backend ─────
# vendor/fidelityfx-fsr1 holds AMD's headers (MIT, pinned, README.he.md). he_fsr1 computes the constant blocks on the
# CPU with AMD's own setup functions and carries the header text for the backends that compile shader strings at
# runtime (HE::Fsr1::headerText). The text is embedded here, at configure time, as byte arrays; file(CONFIGURE) only
# rewrites the generated file when its content changed.
set(HE_FSR1_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/fidelityfx-fsr1 CACHE INTERNAL "AMD FSR 1 headers")
set(_fsr1_gen ${CMAKE_CURRENT_BINARY_DIR}/generated/Fsr1Text.cpp)
set(_fsr1_text "// Generated from vendor/fidelityfx-fsr1 by src/HE_Rendering/CMakeLists.txt. Do not edit.\nnamespace HE::Fsr1::detail {\n")
foreach(_fsr1_pair "kFfxA|ffx_a.h" "kFfxFsr1|ffx_fsr1.h")
    string(REPLACE "|" ";" _fsr1_pair "${_fsr1_pair}")
    list(GET _fsr1_pair 0 _fsr1_sym)
    list(GET _fsr1_pair 1 _fsr1_file)
    file(READ ${HE_FSR1_DIR}/${_fsr1_file} _fsr1_hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _fsr1_hex "${_fsr1_hex}")
    string(APPEND _fsr1_text "extern const char ${_fsr1_sym}[] = {${_fsr1_hex}0x00};\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${HE_FSR1_DIR}/${_fsr1_file})
endforeach()
string(APPEND _fsr1_text "}\n")
file(CONFIGURE OUTPUT ${_fsr1_gen} CONTENT "${_fsr1_text}" @ONLY)
add_library(he_fsr1 STATIC
    src/Fsr1.cpp
    include/HorizonRendering/Fsr1.h
    ${_fsr1_gen})
target_include_directories(he_fsr1 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include PRIVATE ${HE_FSR1_DIR})
target_compile_features(he_fsr1 PUBLIC cxx_std_20)
set_target_properties(he_fsr1 PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Their MIT notices (FSR 1 here, Anti-Lag 2's vendor/amd-antilag2 for the D3D backends) travel with every engine copy:
# one file beside the editor and in the game's engine folder (HorizonRendering and HorizonGame POST_BUILD).
file(READ ${HE_FSR1_DIR}/license.txt _amd_fsr1_lic)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/vendor/amd-antilag2/LICENSE.txt _amd_al2_lic)
set(HE_AMD_MIT_NOTICE ${CMAKE_BINARY_DIR}/AMD_FSR1_ANTILAG2_LICENSE.txt CACHE INTERNAL "AMD FSR 1 + Anti-Lag 2 notices")
file(CONFIGURE OUTPUT ${HE_AMD_MIT_NOTICE} CONTENT
    "AMD FidelityFX Super Resolution 1 (ffx_a.h, ffx_fsr1.h)\n\n${_amd_fsr1_lic}\n\nAMD Anti-Lag 2 SDK (ffx_antilag2_dx11.h, ffx_antilag2_dx12.h)\n\n${_amd_al2_lic}\n" @ONLY)

# ─── OpenGL Backend ────────────────────────────────────────────────────────────
find_package(OpenGL REQUIRED)

# The cluster selection's source, one file with Vulkan's (glslang builds that one below): text for the GL driver's compiler.
set(_clusel_src ${CMAKE_CURRENT_SOURCE_DIR}/shaders/cluster_select.comp)
set(_clusel_gen ${CMAKE_CURRENT_BINARY_DIR}/generated/ClusterSelectGlsl.cpp)
file(READ ${_clusel_src} _clusel_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _clusel_hex "${_clusel_hex}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_clusel_src})
file(CONFIGURE OUTPUT ${_clusel_gen} CONTENT
    "// Generated from shaders/cluster_select.comp by src/HE_Rendering/CMakeLists.txt. Do not edit.\nextern const char kClusterSelectComp[] = {${_clusel_hex}0x00};\n" @ONLY)

add_library(RendererOpenGL STATIC
    ${_clusel_gen}
    src/Backends/OpenGL/OpenGLRenderer.cpp
    src/Backends/OpenGL/OpenGLShaderManager.cpp
    src/Backends/OpenGL/OpenGLLandscape.cpp
    include/Backends/OpenGL/OpenGLLandscape.h
    include/Backends/OpenGL/OpenGLShaderManager.h)
target_include_directories(RendererOpenGL PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/glad/include
    ${HE_CORE_INCLUDE}
)
target_link_libraries(RendererOpenGL PRIVATE glad OpenGL::GL glm::glm HorizonCore)
# FSR 1 (render scale < 1): the constant blocks, and AMD's header text prepended to the EASU / RCAS strings.
target_link_libraries(RendererOpenGL PRIVATE he_fsr1)
# Shared cross-backend material shader layer (per-material GL programs). Propagates
# HE_HAVE_SHADERC=1 so the material path compiles in when the cross-compiler was fetched.
if(TARGET he_materialshader)
    target_link_libraries(RendererOpenGL PRIVATE he_materialshader he_shadercompiler)
endif()
target_compile_definitions(RendererOpenGL PRIVATE HE_RENDERING_BUILD_DLL)

# ─── Software Backend (UI only, no GPU) ────────────────────────────────────────
# docs/he-apps-plan.md Block G: the renderer an application with "Advanced Shader
# Effects" switched off ships with. No glad, no OpenGL::GL, no shader compiler —
# that absence IS the feature, and it is why this is its own library rather than
# a mode of another one.
#
# Split in two: SoftwareRaster is quads-in-pixels-out with no SDL and no
# IRenderer, so it is unit-testable; SoftwareRenderer is the shell that gets the
# quads and puts them in a window.
add_library(RendererSoftware STATIC
    src/Backends/Software/SoftwareRaster.cpp
    src/Backends/Software/SoftwareRenderer.cpp
    include/Backends/Software/SoftwareRaster.h
    include/Backends/Software/SoftwareRenderer.h)
target_include_directories(RendererSoftware PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${HE_CORE_INCLUDE}
)
target_link_libraries(RendererSoftware PUBLIC HorizonCore PRIVATE glm::glm SDL3::SDL3)
target_compile_features(RendererSoftware PUBLIC cxx_std_20)
target_compile_definitions(RendererSoftware PRIVATE HE_RENDERING_BUILD_DLL)

# ─── Vulkan Backend ────────────────────────────────────────────────────────────
# CACHE INTERNAL so the resolved value is visible to sibling subdirectories
# (notably src/HE_Editor, which links RendererVulkan and compiles the ImGui
# Vulkan backend). A plain set() here would stay local to this directory scope,
# leaving HE_Editor with an empty HE_VULKAN_ENABLED → unresolved VulkanRenderer
# symbols at link time.
set(HE_VULKAN_ENABLED FALSE CACHE INTERNAL "Vulkan backend available")
if(APPLE)
    # macOS: only through MoltenVK, and when MoltenVK was found. cmake/HEMoltenVK.cmake has
    # already preset the two cache variables FindVulkan reads.
    if(HE_MOLTENVK_LIBRARY)
        find_package(Vulkan QUIET)
        if(Vulkan_FOUND)
            set(HE_VULKAN_ENABLED TRUE CACHE INTERNAL "Vulkan backend available")
        endif()
    endif()
elseif(DEFINED ENV{VULKAN_SDK})
    set(Vulkan_INCLUDE_DIR "$ENV{VULKAN_SDK}/Include")
    if(WIN32)
        set(Vulkan_LIBRARY "$ENV{VULKAN_SDK}/Lib/vulkan-1.lib")
    else()
        set(Vulkan_LIBRARY "$ENV{VULKAN_SDK}/lib/libvulkan.so")
    endif()
    find_package(Vulkan QUIET)
    if(Vulkan_FOUND)
        set(HE_VULKAN_ENABLED TRUE CACHE INTERNAL "Vulkan backend available")
    endif()
else()
    find_package(Vulkan QUIET)
    if(Vulkan_FOUND)
        set(HE_VULKAN_ENABLED TRUE CACHE INTERNAL "Vulkan backend available")
    endif()
endif()

if(HE_VULKAN_ENABLED)
    add_library(RendererVulkan STATIC
        src/Backends/Vulkan/VulkanRenderer.cpp
        src/Backends/Vulkan/VulkanShaderManager.cpp
        src/Backends/Vulkan/VulkanLandscape.cpp
        src/Backends/Vulkan/VulkanFsr.cpp
        include/Backends/Vulkan/VulkanFsr.h
        include/Backends/Vulkan/VulkanLandscape.h
        include/Backends/Vulkan/VulkanLandscapeLayout.h
        include/Backends/Vulkan/VulkanShaderManager.h)
    target_include_directories(RendererVulkan PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${HE_CORE_INCLUDE}
        ${Vulkan_INCLUDE_DIRS}
    )
    target_link_libraries(RendererVulkan PUBLIC Vulkan::Vulkan PRIVATE glm::glm HorizonCore)
    # NVIDIA DLSS (Streamline), Intel XeSS: defined below; stubs that answer "unavailable" outside Windows, since the
    # renderer's header asks them inline (dlssFrame / xessFrame).
    target_link_libraries(RendererVulkan PRIVATE he_streamline he_xess)
    # FSR 1 (render scale < 1 without a temporal upscaler): the constant blocks; the shaders are fsr1_*.frag below.
    target_link_libraries(RendererVulkan PRIVATE he_fsr1 he_antilag2)   # + AMD Anti-Lag 2 (VK_AMD_anti_lag)
    # A4: shared material-graph shader layer (GLSL→SPIR-V via glslang/SPIRV-Cross) so the
    # Vulkan backend can build per-material pipelines from node-graph materials.
    if(TARGET he_materialshader)
        target_link_libraries(RendererVulkan PRIVATE he_materialshader he_shadercompiler)
    endif()
    target_compile_definitions(RendererVulkan PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE HE_RENDERING_BUILD_DLL)
    message(STATUS "HorizonRendering: Vulkan backend enabled")

    # ── Compile the scene GLSL to SPIR-V (glslc) ─────────────────────────────
    # The Vulkan backend loads <exe dir>/Shaders/*.spv at runtime. We compile
    # them here when a shader compiler is available (it ships with the Vulkan
    # SDK, the same SDK that gates this whole backend). Apps must deploy the
    # resulting Shaders/ folder next to their executable (alongside the engine
    # DLLs); the editor/game deploy steps copy it from ${CMAKE_BINARY_DIR}/Shaders.
    find_program(GLSLC_EXECUTABLE NAMES glslc glslangValidator
                 HINTS "$ENV{VULKAN_SDK}/bin" "$ENV{VULKAN_SDK}/Bin")
    if(GLSLC_EXECUTABLE)
        set(HE_SHADER_OUT_DIR "${CMAKE_BINARY_DIR}/Shaders")
        file(MAKE_DIRECTORY "${HE_SHADER_OUT_DIR}")
        set(HE_VULKAN_SPV "")
        foreach(stage scene.vert scene_instanced.vert scene.frag gbuffer.frag scene_shadow.vert
                      scene_shadow_instanced.vert
                      postfx.vert postfx_tonemap.frag postfx_fxaa.frag
                      postfx_smaa.frag postfx_aa_blit.frag
                      postfx_bloom_bright.frag postfx_bloom_blur.frag
                      postfx_underwaterfog.frag postfx_underwatercaustics.frag
                      motionblur_velocity.frag motionblur_blur.frag
                      taa_velocity.vert taa_velocity_skinned.vert taa_velocity.frag taa_resolve.frag taa_sharpen.frag
                      taa_static_velocity.frag
                      sky.vert sky.frag
                      debug_line.vert debug_line.frag
                      ssao_pos.vert ssao_pos_instanced.vert ssao_pos.frag ssao.frag ssao_blur.frag
                      gi_gbuf.vert gi_gbuf_instanced.vert gi_gbuf.frag gi_temporal.frag gi_atrous.frag
                      gi_shadow.comp gi_probe.comp fsr_reactive.comp inst_cull.comp cluster_select.comp foliage_cull.comp foliage_cluster.comp skin.comp gi_skin_shadow.comp particle_sprite.vert particle_sprite.frag hiz_reduce.comp
                      gi_shadow_hw.comp gi_probe_hw.comp
                      gi_refl.comp gi_refl_hw.comp gi_refl_blur.frag gi_refl_mix.frag
                      skinned.vert
                      ui.vert ui.frag
                      world_preview.vert world_preview_skinned.vert world_preview.frag
                      fsr1_easu.frag fsr1_rcas.frag
                      vis_id.frag vis_resolve.frag vis_classify.comp vis_tile.vert
                      cluster_debug.vert cluster_debug.frag)
            set(src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${stage}")
            set(dst "${HE_SHADER_OUT_DIR}/${stage}.spv")
            # FSR 1's two passes #include AMD's headers from vendor/fidelityfx-fsr1 (the same files he_fsr1 embeds).
            if(stage MATCHES "^fsr1_")
                set(_fsr1_v "")
                if(GLSLC_EXECUTABLE MATCHES "glslangValidator")
                    set(_fsr1_v "-V")
                endif()
                add_custom_command(OUTPUT "${dst}"
                    COMMAND ${GLSLC_EXECUTABLE} ${_fsr1_v} -I${HE_FSR1_DIR} "${src}" -o "${dst}"
                    DEPENDS "${src}" "${HE_FSR1_DIR}/ffx_a.h" "${HE_FSR1_DIR}/ffx_fsr1.h" VERBATIM)
                list(APPEND HE_VULKAN_SPV "${dst}")
                continue()
            endif()
            # The *_hw.comp kernels use GL_EXT_ray_query (SPIR-V 1.4+) and need an
            # explicit Vulkan-1.2 target; the default target (SPIR-V 1.0) rejects them. The visibility
            # resolve's quad swaps (subgroup operations) need SPIR-V 1.3 the same way.
            if(stage MATCHES "_hw\\.comp$" OR stage STREQUAL "vis_resolve.frag")
                if(GLSLC_EXECUTABLE MATCHES "glslangValidator")
                    add_custom_command(OUTPUT "${dst}"
                        COMMAND ${GLSLC_EXECUTABLE} -V --target-env vulkan1.2 "${src}" -o "${dst}"
                        DEPENDS "${src}" VERBATIM)
                else()
                    add_custom_command(OUTPUT "${dst}"
                        COMMAND ${GLSLC_EXECUTABLE} --target-env=vulkan1.2 "${src}" -o "${dst}"
                        DEPENDS "${src}" VERBATIM)
                endif()
            elseif(GLSLC_EXECUTABLE MATCHES "glslangValidator")
                add_custom_command(OUTPUT "${dst}"
                    COMMAND ${GLSLC_EXECUTABLE} -V "${src}" -o "${dst}"
                    DEPENDS "${src}" VERBATIM)
            else()
                add_custom_command(OUTPUT "${dst}"
                    COMMAND ${GLSLC_EXECUTABLE} "${src}" -o "${dst}"
                    DEPENDS "${src}" VERBATIM)
            endif()
            list(APPEND HE_VULKAN_SPV "${dst}")
        endforeach()
        # GPU foliage twins (gpu-driven step 8): the plain shader again with -DHE_FOLIAGE, the plant's pose per instance.
        set(_fol_v "")
        if(GLSLC_EXECUTABLE MATCHES "glslangValidator")
            set(_fol_v "-V")
        endif()
        foreach(stage scene_shadow ssao_pos gi_gbuf taa_velocity)
            set(src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${stage}.vert")
            set(dst "${HE_SHADER_OUT_DIR}/${stage}_foliage.vert.spv")
            add_custom_command(OUTPUT "${dst}"
                COMMAND ${GLSLC_EXECUTABLE} ${_fol_v} -DHE_FOLIAGE "${src}" -o "${dst}"
                DEPENDS "${src}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/foliage_pose.glsl" VERBATIM)
            list(APPEND HE_VULKAN_SPV "${dst}")
        endforeach()
        # The visibility ID pass's vertex stage (gpu-driven step 13): the instanced scene shader with -DHE_VIS.
        set(_vis_dst "${HE_SHADER_OUT_DIR}/scene_instanced_vis.vert.spv")
        add_custom_command(OUTPUT "${_vis_dst}"
            COMMAND ${GLSLC_EXECUTABLE} ${_fol_v} -DHE_VIS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_instanced.vert" -o "${_vis_dst}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_instanced.vert" VERBATIM)
        list(APPEND HE_VULKAN_SPV "${_vis_dst}")
        add_custom_target(VulkanShaders DEPENDS ${HE_VULKAN_SPV})
        add_dependencies(RendererVulkan VulkanShaders)
    else()
        message(WARNING "HorizonRendering: glslc not found — Vulkan scene shaders not compiled")
    endif()
else()
    message(STATUS "HorizonRendering: Vulkan backend disabled (SDK not found)")
endif()

# ─── AMD Anti-Lag 2 (D3D11 / D3D12 SDK headers in vendor/amd-antilag2, Vulkan's VK_AMD_anti_lag) ─────────────
# One small library the three Windows-capable backends link; elsewhere it compiles to "unavailable".
add_library(he_antilag2 STATIC
    src/Backends/AntiLag/AntiLag2.cpp
    include/Backends/AntiLag/AntiLag2.h)
target_include_directories(he_antilag2 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${HE_CORE_INCLUDE}
                                       PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/vendor/amd-antilag2)
target_link_libraries(he_antilag2 PRIVATE HorizonCore)
target_compile_features(he_antilag2 PUBLIC cxx_std_20)
target_compile_definitions(he_antilag2 PRIVATE HE_RENDERING_BUILD_DLL)
if(HE_VULKAN_ENABLED)
    target_link_libraries(he_antilag2 PRIVATE Vulkan::Vulkan)
    target_compile_definitions(he_antilag2 PRIVATE HE_ANTILAG2_VK)
endif()

# ─── Metal Backend (macOS) ─────────────────────────────────────────────────────
if(APPLE)
    add_library(RendererMetal STATIC
        src/Backends/Metal/MetalRenderer.mm
        src/Backends/Metal/MetalShaderManager.mm
        src/Backends/Metal/MetalLandscape.mm
        include/Backends/Metal/MetalRenderer.h
        include/Backends/Metal/MetalLandscape.h
        include/Backends/Metal/MetalShaderManager.h)
    target_include_directories(RendererMetal PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${HE_CORE_INCLUDE}
    )
    set_source_files_properties(
        src/Backends/Metal/MetalRenderer.mm
        src/Backends/Metal/MetalShaderManager.mm
        src/Backends/Metal/MetalLandscape.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # MetalFX (docs/anti-aliasing-plan.md A5): the OS temporal scaler. Weak-linked
    # so a build still runs on a system whose SDK predates it — the backend asks
    # MTLFXTemporalScalerDescriptor at runtime and falls back to its own TAA.
    target_link_libraries(RendererMetal
        PUBLIC  "-framework Metal" "-framework QuartzCore" "-framework Foundation"
                "-weak_framework MetalFX"
        PRIVATE glm::glm HorizonCore SDL3::SDL3 he_fsr1)   # FSR 1 for render scale < 1 without MetalFX
    target_compile_definitions(RendererMetal PRIVATE HE_RENDERING_BUILD_DLL)
    # Cross-backend shader codegen (material system M1). The shared material shader
    # layer (he_materialshader) turns MaterialAsset GLSL into MSL; RendererMetal builds
    # the pipeline objects. Both pull HE_HAVE_SHADERC=1 so the material path compiles in.
    if(TARGET he_materialshader)
        target_link_libraries(RendererMetal PRIVATE he_materialshader he_shadercompiler)
    endif()
    message(STATUS "HorizonRendering: Metal backend enabled")
endif()

# ─── D3D11 Backend ─────────────────────────────────────────────────────────────
if(WIN32)
    add_library(RendererD3D11 STATIC
        src/Backends/D3D11/D3D11Renderer.cpp
        src/Backends/D3D11/D3D11ShaderManager.cpp
        src/Backends/D3D11/D3D11Landscape.cpp
        include/Backends/D3D11/D3D11Landscape.h
        include/Backends/D3D11/D3D11ShaderManager.h
        include/Backends/D3D11/D3D11MaterialBindings.h)
    target_include_directories(RendererD3D11 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${HE_CORE_INCLUDE}
        # src/ so both D3D backends can reach src/Backends/D3D_Shared/HlslSources.h,
        # the HLSL they share verbatim. PRIVATE: nothing outside the backend needs it.
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(RendererD3D11 PRIVATE d3d11 dxgi d3dcompiler glm::glm HorizonCore he_streamline he_fsr1 he_antilag2)   # DLSS: defined below
    # A4: shared material-graph shader layer (GLSL→HLSL via glslang/SPIRV-Cross) so the
    # D3D11 backend can build per-material VS/PS from node-graph materials. Propagates
    # HE_HAVE_SHADERC=1 (mirrors RendererVulkan/D3D12).
    if(TARGET he_materialshader)
        target_link_libraries(RendererD3D11 PRIVATE he_materialshader he_shadercompiler)
    endif()
    target_compile_definitions(RendererD3D11 PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE HE_RENDERING_BUILD_DLL)
endif()

# ─── NVIDIA DLSS through Streamline (D3D12, Vulkan and D3D11 share it: Streamline is process-wide) ─────
# Built everywhere: without HE_HAVE_STREAMLINE (every platform but Windows x64) it is a stub that answers "unavailable".
add_library(he_streamline STATIC
    src/Backends/Streamline/StreamlineDlss.cpp
    include/Backends/Streamline/StreamlineDlss.h)
target_include_directories(he_streamline PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${HE_CORE_INCLUDE})
target_link_libraries(he_streamline PRIVATE glm::glm HorizonCore)
target_compile_definitions(he_streamline PRIVATE HE_RENDERING_BUILD_DLL)
if(HE_HAVE_STREAMLINE)
    target_include_directories(he_streamline PRIVATE ${HE_SL_INCLUDE_DIRS})
    target_compile_definitions(he_streamline PRIVATE HE_HAVE_STREAMLINE)
    if(TARGET Vulkan::Vulkan)
        target_link_libraries(he_streamline PRIVATE Vulkan::Vulkan)   # its headers (VkDevice etc. in sl_helpers_vk.h)
    endif()
    target_link_libraries(he_streamline PRIVATE wintrust crypt32)   # sl_security.h's signature check
endif()

# ─── Intel XeSS (D3D12 and Vulkan share it: one context per process) ───────────────────────
# Built everywhere, like he_streamline: a stub without HE_HAVE_XESS.
add_library(he_xess STATIC
    src/Backends/Xess/XessSr.cpp
    src/Backends/Xess/XessFg.cpp
    include/Backends/Xess/XessSr.h
    include/Backends/Xess/XessFg.h)
target_include_directories(he_xess PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${HE_CORE_INCLUDE})
target_link_libraries(he_xess PRIVATE glm::glm HorizonCore)
target_compile_definitions(he_xess PRIVATE HE_RENDERING_BUILD_DLL)
if(HE_HAVE_XESS AND TARGET Vulkan::Vulkan)   # xess_vk.h needs the Vulkan headers
    target_include_directories(he_xess PRIVATE ${HE_XESS_INCLUDE_DIRS})
    target_compile_definitions(he_xess PRIVATE HE_HAVE_XESS)
    target_link_libraries(he_xess PRIVATE Vulkan::Vulkan dxgi)   # dxgi: XeSS-FG's swapchain from a native factory
endif()

# ─── D3D12 Backend ─────────────────────────────────────────────────────────────
if(WIN32)
    add_library(RendererD3D12 STATIC
        src/Backends/D3D12/D3D12Renderer.cpp
        src/Backends/D3D12/D3D12ShaderManager.cpp
        src/Backends/D3D12/D3D12Landscape.cpp
        src/Backends/D3D12/D3D12Fsr.cpp
        include/Backends/D3D12/D3D12Fsr.h
        include/Backends/D3D12/D3D12Landscape.h
        include/Backends/D3D12/D3D12ShaderManager.h)
    target_include_directories(RendererD3D12 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${HE_CORE_INCLUDE}
        # src/ so both D3D backends can reach src/Backends/D3D_Shared/HlslSources.h,
        # the HLSL they share verbatim. PRIVATE: nothing outside the backend needs it.
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(RendererD3D12 PRIVATE d3d12 dxgi d3dcompiler glm::glm HorizonCore he_streamline he_xess he_fsr1 he_antilag2)
    # A4: shared material-graph shader layer (GLSL→HLSL via glslang/SPIRV-Cross) so the
    # D3D12 backend can build per-material PSOs from node-graph materials. Propagates
    # HE_HAVE_SHADERC=1 (mirrors what RendererVulkan added).
    if(TARGET he_materialshader)
        target_link_libraries(RendererD3D12 PRIVATE he_materialshader he_shadercompiler)
    endif()
    target_compile_definitions(RendererD3D12 PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE HE_RENDERING_BUILD_DLL)

    # ── GI hardware ray-tracing kernels (DXR 1.1 inline RayQuery, SM 6.5) ────
    # FXC (D3DCompile) cannot target SM 6, so the two RayQuery compute kernels
    # are compiled OFFLINE by dxc into <build>/Shaders/*.cso — the same folder
    # the Vulkan .spv land in; the editor deploy step copies it next to the exe
    # and the D3D12 backend loads <exe dir>/Shaders/gi_*_hw.cso at runtime.
    # dxc ships with recent Windows 10/11 SDKs (and the Vulkan SDK). If it is
    # missing, only warn: the runtime checks file existence and silently keeps
    # the embedded SM 5.0 software-ray-tracing kernels (no functional break).
    set(HE_D3D12_GI_SHADERS FALSE CACHE INTERNAL "D3D12 DXR GI kernels compiled")
    find_program(DXC_EXECUTABLE NAMES dxc dxc.exe
                 HINTS "$ENV{WindowsSdkVerBinPath}x64" "$ENV{WindowsSdkVerBinPath}/x64"
                       "$ENV{WindowsSdkVerBinPath}"
                       "$ENV{WindowsSdkDir}bin/x64"    "$ENV{WindowsSdkDir}/bin/x64"
                       "$ENV{VULKAN_SDK}/Bin"          "$ENV{VULKAN_SDK}/bin")
    if(DXC_EXECUTABLE)
        set(HE_D3D12_SHADER_OUT_DIR "${CMAKE_BINARY_DIR}/Shaders")
        file(MAKE_DIRECTORY "${HE_D3D12_SHADER_OUT_DIR}")
        set(HE_D3D12_GI_CSO "")
        foreach(kernel gi_shadow_hw gi_probe_hw gi_refl_hw)
            set(src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${kernel}.hlsl")
            set(dst "${HE_D3D12_SHADER_OUT_DIR}/${kernel}.cso")
            add_custom_command(OUTPUT "${dst}"
                COMMAND ${DXC_EXECUTABLE} -T cs_6_5 -E main -Fo "${dst}" "${src}"
                DEPENDS "${src}" VERBATIM)
            list(APPEND HE_D3D12_GI_CSO "${dst}")
        endforeach()
        add_custom_target(D3D12GiShaders DEPENDS ${HE_D3D12_GI_CSO})
        add_dependencies(RendererD3D12 D3D12GiShaders)
        set(HE_D3D12_GI_SHADERS TRUE CACHE INTERNAL "D3D12 DXR GI kernels compiled")
        message(STATUS "HorizonRendering: D3D12 DXR GI kernels enabled (dxc: ${DXC_EXECUTABLE})")
    else()
        message(WARNING "HorizonRendering: dxc not found — D3D12 GI hardware ray-tracing "
                        "kernels not compiled (runtime falls back to software GI)")
    endif()
endif()

# ─── HorizonRendering DLL ──────────────────────────────────────────────────────
add_library(HorizonRendering SHARED
    src/RenderExtractor.cpp
    src/WorldWidgetPlates.cpp
    src/FoliageExtract.cpp
    src/RenderWorld.cpp
    src/GpuScene.cpp
    src/GpuCullBuckets.cpp
    src/FoliageGpuCull.cpp
    src/ClusterArena.cpp
    src/FrustumCuller.cpp
    src/FrameCull.cpp
    src/ShadowCache.cpp
    src/OcclusionCuller.cpp
    src/RenderSorter.cpp
    src/ScenePick.cpp
    # Cross-backend shared renderer helpers (audit 1a). The backend static libs
    # only reuse this target's PUBLIC include path — they do not link it — but
    # they are linked INTO HorizonRendering (and, for the editor, alongside it),
    # so these definitions resolve at the final link exactly like RenderGraph /
    # CommandBuffer already do.
    src/SsaoKernel.cpp
    src/SkyNoise3D.cpp
    src/SkyFrameParams.cpp
    src/LightPacking.cpp
    src/RenderResourceManager.cpp
    src/GPUMemoryAllocator.cpp
    src/RenderGraph.cpp
    src/RenderPass.cpp
    src/CommandBuffer.cpp
    src/GiBvh.cpp
    src/GiBlasStore.cpp
    src/GiInstanceSurface.cpp
    src/GiAutoLandscape.cpp
    src/MaterialScalars.cpp
    src/RendererFactory.cpp)

target_include_directories(HorizonRendering
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/glad/include
)

# ─── Which backends this runtime carries (docs/he-apps-plan.md A3b) ───────────
# All backend libraries are still BUILT above — the editor links several of them
# by name, and a target that exists costs nothing until something links it. What
# the runtime flavour decides is which ones end up INSIDE HorizonRendering:
#
#   game          every backend the platform has            (as before)
#   app-advanced  the platform's forward renderer, alone    (Metal on macOS, GL elsewhere)
#   app-basic     RendererSoftware, alone                   (no GPU stack at all)
#
# Each linked backend also gets a HE_BACKEND_* define on HorizonRendering, and
# RendererFactory switches on those rather than on the platform macros: asking
# "am I on Windows" answered the wrong question the moment a Windows runtime
# could deliberately carry only OpenGL.
if(HE_RUNTIME_FLAVOR STREQUAL "app-basic")
    set(HR_BACKENDS RendererSoftware)
    set(HR_BACKEND_DEFS HE_BACKEND_SOFTWARE)
elseif(HE_RUNTIME_FLAVOR STREQUAL "app-advanced")
    if(APPLE)
        set(HR_BACKENDS RendererMetal)
        set(HR_BACKEND_DEFS HE_BACKEND_METAL)
    else()
        set(HR_BACKENDS RendererOpenGL)
        set(HR_BACKEND_DEFS HE_BACKEND_OPENGL)
    endif()
else()
    set(HR_BACKENDS RendererOpenGL RendererSoftware)
    set(HR_BACKEND_DEFS HE_BACKEND_OPENGL HE_BACKEND_SOFTWARE)
    if(HE_VULKAN_ENABLED)
        list(APPEND HR_BACKENDS RendererVulkan)
        list(APPEND HR_BACKEND_DEFS HE_BACKEND_VULKAN)
    endif()
    if(WIN32)
        list(APPEND HR_BACKENDS RendererD3D11 RendererD3D12)
        list(APPEND HR_BACKEND_DEFS HE_BACKEND_D3D11 HE_BACKEND_D3D12)
    endif()
    if(APPLE)
        list(APPEND HR_BACKENDS RendererMetal)
        list(APPEND HR_BACKEND_DEFS HE_BACKEND_METAL)
    endif()
endif()
message(STATUS "HorizonRendering: backends linked (${HE_RUNTIME_FLAVOR}): ${HR_BACKENDS}")

# HorizonScene is PRIVATE: only RenderExtractor.cpp and WorldWidgetPlates.cpp touch the ECS —
# the dependency must never leak to consumers of HorizonRendering.
target_link_libraries(HorizonRendering
    PUBLIC  HorizonCore
    PRIVATE ${HR_BACKENDS} SDL3::SDL3 HorizonScene
)
target_compile_definitions(HorizonRendering
    PRIVATE HE_RENDERING_BUILD_DLL ${HR_BACKEND_DEFS}
            HE_RUNTIME_FLAVOR_NAME="${HE_RUNTIME_FLAVOR}"
    PUBLIC  HE_RENDERING_DLL
)
if(HE_VULKAN_ENABLED)
    target_compile_definitions(HorizonRendering PRIVATE HE_VULKAN_ENABLED)
endif()

he_deploy_dll(HorizonRendering)

# AMD FSR (cmake/HeFidelityFX.cmake): headers for the D3D12 / Vulkan backends; the signed DLLs and the SDK's license
# beside HorizonRendering and in the editor deploy, where FsrUpscaler loads them at run time (no link dependency).
if(HE_HAVE_FSR)
    foreach(_t RendererD3D12 RendererVulkan)
        if(TARGET ${_t})
            target_include_directories(${_t} PRIVATE ${HE_FSR_INCLUDE_DIRS})
            target_compile_definitions(${_t} PRIVATE HE_HAVE_FSR)
        endif()
    endforeach()
    if(HE_HAVE_FSR_FG AND TARGET RendererD3D12)
        target_compile_definitions(RendererD3D12 PRIVATE HE_HAVE_FSR_FG)   # frame generation, D3D12
    endif()
    if(HE_HAVE_FSR_FG_VK AND TARGET RendererVulkan)
        target_compile_definitions(RendererVulkan PRIVATE HE_HAVE_FSR_FG_VK)   # ... and Vulkan
    endif()
    add_custom_command(TARGET HorizonRendering POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HE_FSR_RUNTIME_FILES} "$<TARGET_FILE_DIR:HorizonRendering>"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_EDITOR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HE_FSR_RUNTIME_FILES} "${DEPLOY_EDITOR}"
        VERBATIM)
endif()
# AMD's MIT notices for FSR 1 and Anti-Lag 2 (compiled in on every platform: he_fsr1 above).
add_custom_command(TARGET HorizonRendering POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HE_AMD_MIT_NOTICE}" "$<TARGET_FILE_DIR:HorizonRendering>"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_EDITOR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${HE_AMD_MIT_NOTICE}" "${DEPLOY_EDITOR}"
    VERBATIM)
# NVIDIA DLSS through Streamline (cmake/HeStreamline.cmake; he_streamline above holds the headers): the signed DLLs and
# NVIDIA's licences beside HorizonRendering and in the editor deploy (StreamlineDlss.cpp loads them at run time).
if(HE_HAVE_STREAMLINE)
    add_custom_command(TARGET HorizonRendering POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HE_SL_RUNTIME_FILES} "$<TARGET_FILE_DIR:HorizonRendering>"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_EDITOR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HE_SL_RUNTIME_FILES} "${DEPLOY_EDITOR}"
        VERBATIM)
endif()
# Intel XeSS (cmake/HeXess.cmake): the Intel-signed DLLs and Intel's licence beside HorizonRendering and in the editor
# deploy (XessSr.cpp loads them at run time).
if(HE_HAVE_XESS)
    add_custom_command(TARGET HorizonRendering POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HE_XESS_RUNTIME_FILES} "$<TARGET_FILE_DIR:HorizonRendering>"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_EDITOR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${HE_XESS_RUNTIME_FILES} "${DEPLOY_EDITOR}"
        VERBATIM)
endif()

# ─── Embedded-shader validation ────────────────────────────────────────────────
# The D3D and GL backends hold most of their shaders as string literals compiled at
# RUNTIME (D3DCompile / glCompileShader), so the C++ build never type-checks them.
# Worse, both backends answer a compile failure by logging once and disabling the
# feature for the session — a broken shader reads as "the toggle does nothing".
# That is how a non-compiling GI kernel silently killed the whole GI stack on both
# D3D backends, DXR included (docs/backend-parity-plan.md Â§1.1).
#
# This target extracts those strings, reassembles them exactly as the call sites do
# and runs fxc / glslangValidator over them (~3 s for 75 shaders). The script skips
# whichever half has no compiler installed, so a checkout without the Windows or
# Vulkan SDK still configures and builds. The Metal strings are checked by the
# script's MSL part, which CI's macOS job runs as its own required step; --no-msl
# keeps it out of the build because Xcode 26 makes the metal compiler an optional
# download a dev Mac may not have.
option(HE_VALIDATE_SHADERS "Compile-check the runtime-compiled shader strings" ON)
if(HE_VALIDATE_SHADERS AND Python3_Interpreter_FOUND)
    add_custom_target(HeValidateShaders ALL
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_SOURCE_DIR}/scripts/validate_embedded_shaders.py" --no-msl
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Validating runtime-compiled shader strings (fxc / glslangValidator)"
        VERBATIM)
    message(STATUS "HorizonRendering: embedded-shader validation enabled")
elseif(HE_VALIDATE_SHADERS)
    message(STATUS "HorizonRendering: no Python3 interpreter — embedded-shader validation skipped")
endif()
