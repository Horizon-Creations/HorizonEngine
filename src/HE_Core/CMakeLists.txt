add_library(HorizonCore ${HE_ENGINE_LIB_TYPE}
	src/Application/Application.cpp
	src/Application/AppIcon.cpp
	src/Application/DocumentTypes.cpp
	src/Application/Autostart.cpp
	src/Application/SplashScreen.cpp
	src/Application/GameLogicLoader.cpp
	src/Application/Input.cpp
	src/Application/InputMapping.cpp
	src/Application/InputAssets.cpp
	src/Application/InputRebind.cpp
	src/Diagnostics/GlobalState.cpp
	src/Diagnostics/Log.cpp
	src/Diagnostics/HardwareInfo.cpp
	src/Diagnostics/StartupTimes.cpp
	src/Diagnostics/Logger.cpp
	src/Diagnostics/EngineProfiler.cpp
	src/Diagnostics/DevStatsTile.cpp
	src/Diagnostics/ProfilerCaptureFile.cpp
	src/Diagnostics/CrashHandler.cpp
	src/JobSystem/JobSystem.cpp
	src/Platform/DynLib.cpp
	src/Platform/EngineProfile.cpp
	src/Platform/Process.cpp
	src/Platform/ProjectWriteGate.cpp
	src/Window/Window.cpp
	src/Renderer/IRenderer.cpp
	src/Scripting/ScriptEngine.cpp
	src/Hpak/HpakWriter.cpp
	src/Hpak/SimpleTextureMaterial.cpp
	src/Hpak/MeshTextureBake.cpp
	src/Hpak/MeshBakePass.cpp
	src/Hpak/HpakReader.cpp
	src/Hpak/Aes256Gcm.cpp
	src/Hpak/KeyDerivation.cpp
	src/Crypto/X25519.cpp
	src/Crypto/Sha256.cpp
	src/Integrity/IntegrityProbe.cpp
	src/Hpak/ProjectConfig.cpp
	src/Hpak/GameBuildConfig.cpp
	src/Hpak/ProjectExporter.cpp
	src/Hpak/PackManifest.cpp
	src/Hpak/ReachFilter.cpp
	src/Events/EventBus.cpp
	src/MaterialGraph/MaterialGraph.cpp
	src/MaterialGraph/MatCpuEval.cpp
	src/MaterialGraph/RvtSplit.cpp
	src/MaterialGraph/AutoLandscapeMaterial.cpp
	src/MaterialGraph/WeatherMaterialFunctions.cpp
	src/MaterialGraph/SeasonMaterialFunctions.cpp
	src/MaterialGraph/ProceduralSurfaceFunctions.cpp
	src/MaterialGraph/UIEffectMaterials.cpp
	src/Trails/TrailField.cpp
	src/Trails/TrailClipmap.cpp
	src/ParticleGraph/ParticleGraph.cpp
	src/AnimatorStateMachine/AnimatorStateMachineGraph.cpp
	src/BoneMask/BoneMask.cpp
	src/BlendSpace/BlendSpace.cpp
	src/Sequence/SequenceJson.cpp
	src/LandscapeFoliage/LandscapeFoliageLayerJson.cpp
	src/UIWidget/UIWidgetTree.cpp
	src/UIWidget/UIElement.cpp
	src/UIWidget/UITheme.cpp
	src/UIWidget/UIWidgetAnim.cpp
	src/UIWidget/UIWidgetBinding.cpp
	src/UIWidget/UIWindowFrame.cpp
	src/UIWidget/UIShortcut.cpp
	src/UIWidget/WidgetManager.cpp
	src/HorizonCode/HorizonCode.cpp
	src/HorizonCode/HorizonCodeRuntime.cpp
	src/HorizonCode/HcClassResolve.cpp
	src/HorizonCode/HorizonCodeCompiled.cpp
	src/HorizonCode/HorizonCodeGenSupport.cpp
	src/HorizonCode/HcCompiledLoader.cpp
	src/Renderer/UIFont.cpp
	src/Renderer/UITextShaping.cpp
	src/Localization/Localization.cpp
	src/Physics/CollisionLayers.cpp
	src/Audio/AudioBusConfig.cpp
	src/Audio/AudioEdit.cpp
	src/Project/ProjectSettings.cpp
	src/Project/QualityGovernor.cpp
	src/Types/TypeRegistry.cpp
	src/ContentManager/AssetRefRetarget.cpp
	src/ContentManager/AssetRefScan.cpp
	src/ContentManager/EngineDependencies.cpp
	src/ContentManager/TextureArrayBuild.cpp
	src/ContentManager/TextureBlockDecode.cpp
	src/ContentManager/GpuArrayCook.cpp
	src/ContentManager/BlockEncode.cpp
 "include/ContentManager/ContentManager.h" "src/ContentManager/ContentManager.cpp" "include/ContentManager/Assets.h")

target_include_directories(HorizonCore
	PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
	        ${CMAKE_CURRENT_SOURCE_DIR}/vendor
	PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(HorizonCore PUBLIC cxx_std_20)

target_compile_definitions(HorizonCore
	PRIVATE HE_CORE_BUILD_DLL
	PUBLIC  HE_CORE_DLL
)

# Build profile (cmake/HorizonBuildProfile.cmake, Platform/BuildProfile.h): the
# F9 capture, the headless hooks and the HE_* overrides in here exist only in a
# dev tree. PUBLIC, so everything that links Core compiles its headers with the
# same profile.
he_target_build_profile(HorizonCore PUBLIC)

target_link_libraries(HorizonCore
	PUBLIC  glm::glm
	PUBLIC  SDL3::SDL3
	PUBLIC  nlohmann_json::nlohmann_json
	PUBLIC  lua_static
)
if(HE_HAVE_LZ4)
    target_link_libraries(HorizonCore PRIVATE lz4::lz4)
    target_compile_definitions(HorizonCore PRIVATE HE_HAVE_LZ4)
endif()
if(HE_HAVE_ZSTD)
    target_link_libraries(HorizonCore PRIVATE zstd::zstd)
    target_compile_definitions(HorizonCore PRIVATE HE_HAVE_ZSTD)
endif()
# Crypto backend (OpenSSL, or fetched mbedTLS fallback) — see root CMakeLists.
target_link_libraries(HorizonCore PRIVATE he_crypto)
# Windows crash handler: StackWalk64 / SymFromAddr / MiniDumpWriteDump live in
# DbgHelp (system DLL, always present). CrashHandler.cpp also carries a
# #pragma comment(lib) for MSVC; this line is what makes any other toolchain link.
if(WIN32)
    target_link_libraries(HorizonCore PRIVATE dbghelp)
endif()
if(HE_HAVE_ASTCENC)
    # ISA-specific target name (native / sse4.1 / neon / …) — see HE_PORTABLE_BUILD.
    target_link_libraries(HorizonCore PRIVATE ${HE_ASTCENC_TARGET})
    target_include_directories(HorizonCore PRIVATE ${astcenc_SOURCE_DIR}/Source)
    target_compile_definitions(HorizonCore PRIVATE HE_HAVE_ASTCENC)
endif()

# ── Block-compression texture encoders (pack-time cook) ────────────────────────
# Both are vendored under vendor/bc7enc/, dependency-free and dual MIT/public-domain:
#   bc7enc  → BC7 (RGBA, best desktop quality) — compiled from vendor/bc7enc/bc7enc.cpp
#   stb_dxt → BC1/BC3 (DXT1/DXT5, universal incl. macOS GL 4.1) — header-only, its
#             implementation is emitted inside HpakWriter.cpp (STB_DXT_IMPLEMENTATION).
# All texture compression happens at EXPORT time (see HpakWriter cookTexture); the
# shipped game only ever uploads the resulting pre-compressed blocks + pre-baked mips.
option(HE_ENABLE_BC7     "Compile the vendored bc7enc BC7 encoder for texture cooking"   ON)
option(HE_ENABLE_STB_DXT "Enable the vendored stb_dxt BC1/BC3 encoder for texture cooking" ON)
if(HE_ENABLE_BC7)
    target_sources(HorizonCore PRIVATE vendor/bc7enc/bc7enc.cpp)
    target_compile_definitions(HorizonCore PRIVATE HE_HAVE_BC7ENC)
endif()
if(HE_ENABLE_STB_DXT)
    target_compile_definitions(HorizonCore PRIVATE HE_HAVE_STB_DXT)
endif()

# Tracy::TracyClient propagates TRACY_ENABLE define + include dir to all
# downstream consumers (HorizonRendering, HorizonEditor, etc.) via PUBLIC linkage.
if(HE_ENABLE_TRACY)
    target_link_libraries(HorizonCore PUBLIC Tracy::TracyClient)
endif()

he_deploy_dll(HorizonCore)
