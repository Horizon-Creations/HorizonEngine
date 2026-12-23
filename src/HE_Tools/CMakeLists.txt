cmake_minimum_required(VERSION 3.20)
project(HorizonTools VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(HorizonTools SHARED
            src/FileOps/ProjectManager.cpp
            src/FileOps/CppScaffoldTemplates.cpp
            src/FileOps/CppTypesHeaderGen.cpp
)

target_compile_definitions(HorizonTools PRIVATE HE_TOOLS_BUILD_DLL)

target_link_libraries(HorizonTools
    PRIVATE HorizonCore
    PRIVATE nlohmann_json::nlohmann_json
    # PRIVATE mbedtls  # FetchContent — add when implementing encryption in ProjectManager
)

target_include_directories(HorizonTools PUBLIC src/FileOps)

he_deploy_dll(HorizonTools)

# ─── HorizonImporters (static lib, shared by asset_compiler and the editor) ───
add_library(HorizonImporters STATIC
    src/AssetImporter/ImporterCommon.cpp
    src/AssetImporter/TextureImporter.cpp
    src/AssetImporter/MeshImporter.cpp
    src/AssetImporter/PbrMaterialImport.cpp
    src/AssetImporter/GltfMaterialImport.cpp
    src/AssetImporter/SkeletalMeshImporter.cpp
    src/AssetImporter/AnimationClipImporter.cpp
    src/AssetImporter/MaterialImporter.cpp
    src/AssetImporter/AudioImporter.cpp
    src/AssetImporter/FontImporter.cpp
    src/MeshSimplify/MeshSimplifier.cpp
    src/MeshSimplify/AutoLod.cpp
    src/MeshSimplify/Impostor.cpp
    src/MeshSimplify/MeshletCull.cpp
    src/VegetationGen/VegetationSpecies.cpp
    src/VegetationGen/VegetationMesh.cpp
    src/VegetationGen/VegetationMaterial.cpp
)
set_target_properties(HorizonImporters PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(HorizonImporters
    PUBLIC  HorizonCore
    PUBLIC  glm::glm
    PRIVATE nlohmann_json::nlohmann_json
    PRIVATE meshoptimizer
)
target_include_directories(HorizonImporters
    PUBLIC  src/AssetImporter
    PUBLIC  src/MeshSimplify
    PUBLIC  src/VegetationGen
    PRIVATE src/MatGen   # MaterialBuilder.h
    PRIVATE vendor  # stb_image.h, cgltf.h, dr_wav.h
    # stb_vorbis.c is vendored once, beside miniaudio, and AudioImporter.cpp
    # compiles its own copy to validate .ogg sources (see the note there).
    PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Scene/vendor
)
# FBX / OBJ / COLLADA come in through Assimp (root CMakeLists, HE_ENABLE_ASSIMP).
# The library is PRIVATE — Assimp headers are included from .cpp files only, so
# the editor and the tests never see them — but the feature flag is PUBLIC:
# routing (Importer::isImportableSource) and the tests gate on HE_HAVE_ASSIMP.
if(HE_HAVE_ASSIMP)
    target_sources(HorizonImporters PRIVATE
        src/AssetImporter/AssimpMeshImport.cpp
        src/AssetImporter/AssimpMaterialImport.cpp)
    target_link_libraries(HorizonImporters PRIVATE assimp::assimp)
    target_compile_definitions(HorizonImporters PUBLIC HE_HAVE_ASSIMP)
endif()

# ─── asset_compiler.exe ────────────────────────────────────────────────────────
add_executable(asset_compiler
    src/AssetCompiler/main.cpp
)
target_link_libraries(asset_compiler
    PRIVATE HorizonImporters
)
target_include_directories(asset_compiler PRIVATE src/AssetCompiler)

# ─── hpak_packer.exe ───────────────────────────────────────────────────────────
add_executable(hpak_packer
    src/Packer/main.cpp
)
target_link_libraries(hpak_packer
    PRIVATE HorizonCore
    PRIVATE HorizonScene
)
if(HE_HAVE_LZ4)
    target_link_libraries(hpak_packer PRIVATE lz4::lz4)
    target_compile_definitions(hpak_packer PRIVATE HE_HAVE_LZ4)
endif()
if(HE_HAVE_ZSTD)
    target_link_libraries(hpak_packer PRIVATE zstd::zstd)
    target_compile_definitions(hpak_packer PRIVATE HE_HAVE_ZSTD)
endif()
# Crypto backend (OpenSSL, or fetched mbedTLS fallback) — see root CMakeLists.
target_link_libraries(hpak_packer PRIVATE he_crypto)
target_include_directories(hpak_packer
    PRIVATE src/Packer
    PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include
)

# ─── hc_codegen.exe (HorizonCode → C++ generation CLI, plan §10.2) ────────────
add_executable(hc_codegen
    src/HcCodegenCli/main.cpp
)
target_link_libraries(hc_codegen
    PRIVATE HorizonCore
    PRIVATE HorizonScene
)
target_include_directories(hc_codegen
    PRIVATE ${CMAKE_SOURCE_DIR}/tests/fixtures/hcodegen   # the shared parity fixtures
)

# hc_codegen runs as a build-time custom command (tests/CMakeLists.txt: parity
# fixture generation) with no rpath equivalent and nothing guaranteeing
# HorizonCore.dll/HorizonScene.dll are on PATH — Windows can otherwise resolve a
# stale copy from an unrelated directory (e.g. a leftover tests/ build output)
# and crash with STATUS_ENTRYPOINT_NOT_FOUND after an ABI change. Copying next
# to the exe guarantees it's found first (mirrors tests/CMakeLists.txt's he_tests).
if(WIN32)
    add_custom_command(TARGET hc_codegen POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonCore>  $<TARGET_FILE_DIR:hc_codegen>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonScene> $<TARGET_FILE_DIR:hc_codegen>
        # HorizonScene links HorizonNet (GameReplication), so this exe loads it
        # transitively even though it never calls into it. Windows has no rpath:
        # a missing DLL makes the process fail to start with no message at all,
        # which surfaces as a build step that "failed" without a compiler error.
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonNet>   $<TARGET_FILE_DIR:hc_codegen>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL3-shared>  $<TARGET_FILE_DIR:hc_codegen>
        VERBATIM
    )
endif()

# (No shader_compiler CLI: shaders are compiled in-process by he_shadercompiler
# — HE_Tools/ShaderCompiler, glslang + SPIRV-Cross — which MaterialShaderLibrary
# and the Metal backend call directly. The old CLI shelled out to an external
# glslc and had no callers.)

# ─── mesh_gen.exe (generates the built-in default primitive meshes) ───────────
# One-shot generator: mesh_gen <out-dir> writes Cube/Sphere/Cylinder/… .hasset
# files (StaticMesh) via ContentManager, byte-identical to editor-authored ones.
# Run manually to (re)populate EditorDeps/EngineContent/Meshes; the outputs are
# committed, so this is not part of the normal build graph.
add_executable(mesh_gen
    src/MeshGen/main.cpp
)
target_link_libraries(mesh_gen PRIVATE HorizonCore)
target_include_directories(mesh_gen PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)

# ─── widget_gen.exe (generates the built-in component library) ────────────────
# Same bargain as mesh_gen: widget_gen <out-dir> writes FormRowText/Card/
# DialogFrame/… .hasset files (UI Widget) via ContentManager, byte-identical to
# editor-authored ones. Run manually to (re)populate
# EditorDeps/EngineContent/Widgets; the outputs are committed, so this is not
# part of the normal build graph.
#
# A .hasset is a binary container: twelve of them checked in by hand would be
# twelve blobs nobody can review or fix without opening the editor, and the
# library is precisely what has to stay reviewable — every project inherits it.
add_executable(widget_gen
    src/WidgetGen/main.cpp
    src/WidgetGen/GameArt.cpp
)
target_link_libraries(widget_gen PRIVATE HorizonCore)
target_include_directories(widget_gen PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)

# ─── matfn_gen.exe (generates the built-in UI effect library) ─────────────────
# Same bargain again: matfn_gen <out-dir> writes FrostedGlass/StateTint/FocusRing/…
# .hasset files (Material Function) via ContentManager, byte-identical to
# editor-authored ones. Run manually to (re)populate
# EditorDeps/EngineContent/MaterialFunctions; the outputs are committed, so this
# is not part of the normal build graph.
add_executable(matfn_gen
    src/MatFnGen/main.cpp
)
target_link_libraries(matfn_gen PRIVATE HorizonCore)
target_include_directories(matfn_gen PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)

# ─── mat_gen.exe (generates the built-in materials) ───────────────────────────
# The fourth of the kind: mat_gen <out-dir> writes Water/… .hasset files
# (Material, node graph + the shader baked from it) via ContentManager. Run
# manually to (re)populate EditorDeps/EngineContent/Materials; the outputs are
# committed, so this is not part of the normal build graph.
add_executable(mat_gen
    src/MatGen/main.cpp
)
target_link_libraries(mat_gen PRIVATE HorizonCore)
target_include_directories(mat_gen PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)

# ─── fx_gen.exe (generates the built-in particle graphs) ──────────────────────
# Same bargain: fx_gen <out-dir> writes WaterCurtain/WaterDrops/WaterMist .hasset
# files (ParticleGraphAsset) via ContentManager. Run manually to (re)populate
# EditorDeps/EngineContent/Particles; the outputs are committed.
add_executable(fx_gen
    src/FxGen/main.cpp
)
target_link_libraries(fx_gen PRIVATE HorizonCore)
target_include_directories(fx_gen PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)

# ─── landscape_tex_gen.exe (placeholder textures of the auto landscape material)
# Same bargain: landscape_tex_gen <out-dir> writes T_Landscape_<Layer>_<Map>
# .hasset files (Texture) via ContentManager, byte-identical to imported ones.
# Run manually to (re)populate EditorDeps/EngineContent/Textures/Landscape; the
# outputs are committed, and the real textures are imported over them later
# (docs/auto-landscape-material-textures.md).
add_executable(landscape_tex_gen
    src/LandscapeTexGen/main.cpp
)
# HorizonImporters: --pack decodes the real PNGs exactly the way the editor's import does.
target_link_libraries(landscape_tex_gen PRIVATE HorizonCore HorizonImporters)
target_include_directories(landscape_tex_gen PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)

# ─── landscape_store_bench.exe (measurement base of the world-scale landscape) ─
# Step 0 of docs/landscape-world-scale-plan-2026-10-28.md: a procedural 100 km world as a
# pure tile store (generate, encode with LZ4/zstd, write, read back cold and warm, decode),
# timed per stage. Not part of the engine and not in he_tests: a run writes hundreds of MB.
# Usage: see the header comment in main.cpp.
add_executable(landscape_store_bench
    src/LandscapeStoreBench/main.cpp
)
target_link_libraries(landscape_store_bench PRIVATE HorizonScene)
target_include_directories(landscape_store_bench PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)
if(HE_HAVE_LZ4)
    target_link_libraries(landscape_store_bench PRIVATE lz4::lz4)
    target_compile_definitions(landscape_store_bench PRIVATE HE_HAVE_LZ4)
endif()
if(HE_HAVE_ZSTD)
    target_link_libraries(landscape_store_bench PRIVATE zstd::zstd)
    target_compile_definitions(landscape_store_bench PRIVATE HE_HAVE_ZSTD)
endif()
if(WIN32)
    # Same reason as hc_codegen above: no rpath, the exe must find its DLLs next to itself.
    add_custom_command(TARGET landscape_store_bench POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:HorizonCore>  $<TARGET_FILE_DIR:landscape_store_bench>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:HorizonScene> $<TARGET_FILE_DIR:landscape_store_bench>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:HorizonNet>   $<TARGET_FILE_DIR:landscape_store_bench>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3-shared>  $<TARGET_FILE_DIR:landscape_store_bench>
        VERBATIM
    )
endif()

# ─── landscape_gpu_check (the world-scale landscape drawn by the real backend code) ───
# Part B of docs/landscape-world-scale-plan-2026-10-28.md, step 2: OpenGL (and, on a Mac, Metal) render a LandscapeRenderFrame offscreen
# and the checker compares colour and depth with geometry it knows. Needs a window system and a GPU; not part of he_tests and not run in CI.
# Usage: see the header comment in main.cpp.
add_executable(landscape_gpu_check
    src/LandscapeGpuCheck/main.cpp
    src/LandscapeGpuCheck/GlBackend.cpp
    src/LandscapeGpuCheck/EngineCheck.cpp
)
target_link_libraries(landscape_gpu_check PRIVATE HorizonScene HorizonRendering RendererOpenGL glad SDL3::SDL3)
target_include_directories(landscape_gpu_check PRIVATE
    ${CMAKE_SOURCE_DIR}/src/HE_Core/include
    ${CMAKE_SOURCE_DIR}/src/HE_Core/vendor
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/include)
if(APPLE)
    # Metal beside OpenGL (docs/landscape-world-scale-gpu-2026-11-01.md): the same checks on the Mac's own backend.
    target_sources(landscape_gpu_check PRIVATE src/LandscapeGpuCheck/MetalBackend.mm)
    set_source_files_properties(src/LandscapeGpuCheck/MetalBackend.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(landscape_gpu_check PRIVATE RendererMetal)
    target_compile_definitions(landscape_gpu_check PRIVATE HE_CHECK_METAL)
endif()
if(HE_VULKAN_ENABLED)
    # Vulkan beside OpenGL (docs/landscape-world-scale-gpu-2026-11-01.md section 9): VulkanLandscape drawn offscreen on a device of the tool's own, and
    # the real VulkanRenderer through the engine check; compared with OpenGL's pictures. Needs a Vulkan driver (lavapipe will do) to run.
    # RendererVulkan's public interface names Vulkan::Vulkan, an imported target that find_package makes visible per directory (HE_Editor does the same).
    if(NOT TARGET Vulkan::Vulkan)
        find_package(Vulkan QUIET)
    endif()
    target_sources(landscape_gpu_check PRIVATE src/LandscapeGpuCheck/VulkanBackend.cpp)
    target_link_libraries(landscape_gpu_check PRIVATE RendererVulkan)
    target_compile_definitions(landscape_gpu_check PRIVATE HE_CHECK_VULKAN)
    # VulkanRenderer loads <exe dir>/Shaders/*.spv at runtime (see HE_Rendering/CMakeLists.txt); the editor/game
    # deploy steps copy it from ${CMAKE_BINARY_DIR}/Shaders, this tool needs the same copy or "Vulkan engine,
    # forward/deferred" fails with "scene shaders missing" while the offscreen VulkanLandscape check (no IRenderer) is fine.
    add_custom_command(TARGET landscape_gpu_check POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/Shaders" "$<TARGET_FILE_DIR:landscape_gpu_check>/Shaders"
        VERBATIM
    )
endif()
if(WIN32)
    # D3D11 (and D3D12) beside OpenGL: the same offscreen and engine checks on the Windows backends, compared with OpenGL's pictures.
    target_sources(landscape_gpu_check PRIVATE src/LandscapeGpuCheck/D3D11Backend.cpp src/LandscapeGpuCheck/D3D12Backend.cpp)
    target_link_libraries(landscape_gpu_check PRIVATE RendererD3D11 RendererD3D12 d3d11 d3d12 dxgi)
    target_compile_definitions(landscape_gpu_check PRIVATE HE_CHECK_D3D11 HE_CHECK_D3D12)
    add_custom_command(TARGET landscape_gpu_check POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:HorizonCore>  $<TARGET_FILE_DIR:landscape_gpu_check>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:HorizonScene> $<TARGET_FILE_DIR:landscape_gpu_check>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:HorizonNet>   $<TARGET_FILE_DIR:landscape_gpu_check>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:HorizonRendering> $<TARGET_FILE_DIR:landscape_gpu_check>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3-shared>  $<TARGET_FILE_DIR:landscape_gpu_check>
        VERBATIM
    )
endif()

# ─── weather_sound_gen.exe (the engine's weather sounds) ──────────────────────
# Same bargain: weather_sound_gen <out-dir> writes Rain/Wind/Snow/Storm/Thunder
# .hasset files (Audio, PCM16) via ContentManager, synthesised from seeded noise
# so there is nothing third-party to license. Run manually to (re)populate
# EditorDeps/EngineContent/Audio/Weather; the outputs are committed, so this is
# not part of the normal build graph.
add_executable(weather_sound_gen
    src/WeatherSoundGen/main.cpp
)
target_link_libraries(weather_sound_gen PRIVATE HorizonCore)
target_include_directories(weather_sound_gen PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)

# HorizonTools is NEVER linked into HorizonGame or any runtime target.
# It is an editor/build-time only dependency.