#include "EditorGraphics.h"
#include "ExportDialogPanel.h"
#include "ToolSetupDialog.h"         // the missing cmake/compiler notice and its "Set Up…" button
#include <algorithm>
#include <cstdint>
#include "BuildProgressDialog.h"         // the window a running export is watched in
#include "EditorApplication.h"           // AppContext, ProjectManager
#include "EditorHelp.h"                  // "Export/<label>" scope for the dialog's controls
#include "EditorWidgets.h"               // pinDialogToEditorWindow
#include "HcEditorUtil.h"                // asset enumeration for the codegen source set
#include "HcFallbackReport.h"            // which classes ship interpreted, and why
#include "ExportSdkBuild.h"              // the game compiled from an engine SDK (topic 211)
#include "ExportSdkGateUi.h"             // what the export's game compile will do, or what stops it
#include "GameLogicBuildPanel.h"         // available: does this project have C++ to compile
#include "AppMetadataRows.h"             // icon, version, splash — the same rows Project Settings draws
#include "NotificationStore.h"           // a project write that fails has to say so
#include "HorizonVersion.h"
#include <Hpak/ProjectExporter.h>
#include <HorizonScene/HcCodegen.h>      // HorizonCode → C++ codegen (compile-on-export)
#include <HorizonCode/HcClassResolve.h>
#include <HorizonCode/HcCompiledLoader.h>  // compiledLibraryName
#include <HorizonScene/HorizonScene.h>
#include <HorizonScene/MaterialOverrides.h> // meshes an entity overrides: the texture bake skips them
#include <HorizonScene/LandscapeExport.h>    // a tile landscape's pack ships beside the pak, with its cell proxies
#include "LandscapeFarBake.h"                // the far image the editor baked from the landscape material
#include <MaterialGraph/RvtSplit.h>          // matRvtEnabled
#include <HorizonScene/EntityHost.h>         // a class's component body, for the same scan
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ParticleGraph/ParticleGraph.h>
#include <material/MaterialShaderLibrary.h>
#include <material/MaterialShaderBake.h>
#include <MaterialGraph/MaterialGraph.h>
#include <HorizonCode/HorizonCode.h>
#include <Types/Enums.h>
#include <Application/AppIcon.h>           // heEmbedExeIcon: the exe's own icon on Windows
#include <Application/GameBackendRules.h>  // shared with the game runtime that reads config.json
#include <Project/ProjectSettings.h>       // the project's Render Defaults, title, settings file path
#include <HorizonRendering/ParticleShaderTemplates.h>

#ifdef _WIN32
#include <windows.h>  // must come before any header that pulls in rpcdce.h
#endif

#include <Diagnostics/Logger.h>
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h> // InputText overloads for std::string
#endif

namespace ExportDialogPanel
{

using json = nlohmann::json;

// Build > Export Project modal state. Editable fields mirror the selected
// ExportProfile (persisted in the .heproj); the export itself runs on a worker
// thread so packing/compression never freezes the UI.
static bool   s_showExportModal   = false;
// Whether the modal actually drew last frame. Recomputed inside render() rather
// than derived from ImGui::IsPopupOpen, which hashes the id against whatever
// window happens to be current at the call site. Read through isOpen().
static bool   s_modalVisible      = false;
static int    s_exportProfileIdx  = 0;             // index into exportProfiles
static std::string s_exportOutputDir;
static bool   s_exportCompress    = true;
static bool   s_exportEncrypt     = false;
static bool   s_exportModSupport  = false;
static bool   s_exportDevTools    = false;
static std::string s_exportExcludes;               // one glob pattern per line
static std::string s_exportIncludes;               // always-include globs, one per line
static bool        s_exportOnlyReferenced = true;  // pack only what the game reaches
static bool        s_exportBakeMeshTextures = true; // bake textures onto meshes (needs the filter above)
static bool        s_exportBakeFarLandscape = true; // bake the tile landscape's far image
static bool        s_exportBakeCellHlod     = true; // bake the streaming cells' static meshes into distant proxies in the shipped landscape pack
static int         s_exportFarLandscapeMB   = 512;  // what the baked textures may cost, cooked
static bool   s_exportIncremental = true;
static bool   s_exportAppBundle   = false;         // macOS .app bundle
static bool   s_exportCompileHC   = false;         // compile HorizonCode → C++ (Host targets, needs cmake + compiler)
static bool   s_exportHcStop      = false;         // a graph that will not compile fails the export
static std::string s_exportTextureFormat = "Auto"; // Auto (per target GPU) | None (RGBA8)
static int    s_exportTextureQuality = 0;          // 0 Fast, 1 Balanced, 2 High
static bool   s_exportTextureArrays  = true;       // block-compress texture arrays too
static std::string s_exportPlatform = "Host";      // exportPlatformName() value
static uint32_t s_exportShaderBackends = (1u << 4) | (1u << 0); // Metal|OpenGL bitmask of 1u<<RendererBackend
static bool     s_exportShaderAuto     = true;     // bake the variants of the backend the game runs, ignore the set above
// The window + backend the exported game starts in. They are NOT part of the
// ExportProfile: the profile lives in the .heproj, and these are shipped
// through config.json instead — so they persist in the editor's own settings
// under the very keys the game reads them by. Defaults are what a game shipped
// with before the config could carry them, so an untouched dialog changes
// nothing about the output.
// The window and the backend are not asked at export time any more: they are
// the project's (Project ▸ Game Window page) or, when it defers to the editor,
// a 1280x720 fullscreen window on the platform's default backend. Nothing is
// remembered in the editor's settings, so an old "GameBackend" key in
// config.json cannot ride into a build.
constexpr int         kDefaultWindowWidth  = 1280;
constexpr int         kDefaultWindowHeight = 720;
constexpr const char* kDefaultWindowMode   = "Fullscreen";   // Windowed | Fullscreen | Borderless

// Which backend THIS export ships. The rule itself is in GameBackendRules.h.
// The project's Render Defaults page (Config/ProjectSettings.json) when it has
// switched "Use the editor's settings" OFF — then the window and backend are
// the PROJECT's answer, on every machine. nullptr while the project defers to
// the editor (the default, and every project made before the page existed).
// Read here, never copied into a dialog static (dialog-static-leaks).
static const HE::ProjectRenderDefaults* projectRenderDefaults(const AppContext& ctx)
{
    if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty()) return nullptr;
    const HE::ProjectRenderDefaults& r = ctx.projectManager->currentProject().settings.renderDefaults;
    return r.useEditorSettings ? nullptr : &r;
}

static std::string effectiveExportBackend(const AppContext& ctx);

// The precompiled-shader set this export bakes: the hand-picked one, or (Auto, the default)
// the single backend the shipped game runs. An application without Advanced Shader Effects
// ships the software renderer, which has no variants to bake.
static uint32_t effectiveShaderBackends(const AppContext& ctx)
{
    if (!s_exportShaderAuto) return s_exportShaderBackends;
    return HE::BackendRules::shaderBackendMaskFor(s_exportPlatform, effectiveExportBackend(ctx));
}

static std::string effectiveExportBackend(const AppContext& ctx)
{
    const bool appProject = ctx.projectManager
                         && ctx.projectManager->currentProject().appProject;
    const bool advanced   = ctx.projectManager
                         && ctx.projectManager->currentProject().advancedShaderEffects;
    // An application still takes the platform default or the software renderer,
    // whatever the page says; a game with no project answer takes the default.
    const HE::ProjectRenderDefaults* project = projectRenderDefaults(ctx);
    return HE::BackendRules::forExport(appProject, advanced,
                                       project ? project->backend : std::string());
}

// The settings the shipped game boots with, written in config.json's own shape
// (the "CustomConfig" array GlobalState reads — a flat object would parse and
// then be ignored). The graphics half is the editor's LIVE configuration:
// whatever the project was authored and previewed with is what the player gets,
// instead of the engine defaults every export shipped with until now. The window
// half comes from this dialog, because the editor's own window is not the game's.
//
// Only keys GameApplication actually reads are shipped. config.json ends up in
// the player's hands, and a setting in it that does nothing is a support
// question waiting to happen.
static std::string buildGameConfigJson(const AppContext& ctx)
{
    // The graphics half: the project's own word when it sets one, else the editor's
    // live values. A copy, so the project's numbers never land in the editor's
    // config (EditorGraphics.h).
    EditorConfig cfg = ctx.editorConfig;
    if (ctx.projectManager && !ctx.projectManager->currentProject().path.empty() &&
        ctx.projectManager->currentProject().settings.graphics.enabled)
        EditorGraphics::apply(ctx.projectManager->currentProject().settings.graphics, cfg);
    json entries = json::array();
    const auto put = [&entries](const char* key, const json& value)
    {
        entries.push_back({ { "Key", key }, { "Value", value } });
    };

    put("GpuParticles",              cfg.GpuParticles);
    put("ParticleDensity",           cfg.ParticleDensity);
    put("BloomEnabled",              cfg.BloomEnabled);
    put("BloomThreshold",            cfg.BloomThreshold);
    put("BloomIntensity",            cfg.BloomIntensity);
    put("SSAOEnabled",               cfg.SSAOEnabled);
    put("SSAORadius",                cfg.SSAORadius);
    put("SSAOIntensity",             cfg.SSAOIntensity);
    put("SSAOMethod",                cfg.SSAOMethod);
    put("DoFEnabled",                cfg.DoFEnabled);
    put("DoFFocusDistance",          cfg.DoFFocusDistance);
    put("DoFFocusRange",             cfg.DoFFocusRange);
    put("DoFAperture",               cfg.DoFAperture);
    put("MotionBlurEnabled",         cfg.MotionBlurEnabled);
    put("MotionBlurIntensity",       cfg.MotionBlurIntensity);
    put("MotionBlurMax",             cfg.MotionBlurMax);
    put("AntiAliasing",              cfg.AntiAliasing);
    put("AASharpness",               cfg.AASharpness);
    put("RenderScale",               cfg.RenderScale);
    put("FrameGeneration",           cfg.FrameGeneration);
    put("FrameGenerationDynamic",    cfg.FrameGenerationDynamic);
    put("SpecularAA",                cfg.SpecularAA);
    put("SpecularAAStrength",        cfg.SpecularAAStrength);
    put("RenderPath",                cfg.RenderPath);
    put("GlobalIlluminationEnabled", cfg.GlobalIlluminationEnabled);
    put("GIIndirectIntensity",       cfg.GIIndirectIntensity);
    put("GILightRadius",             cfg.GILightRadius);
    put("GIShadowQuality",           cfg.GIShadowQuality);
    put("OcclusionCulling",          cfg.OcclusionCulling);
    put("RuntimeVirtualTextures",    cfg.RuntimeVirtualTextures);
    put("SSREnabled",                cfg.SSREnabled);
    put("SSRIntensity",              cfg.SSRIntensity);
    put("SSRMaxRoughness",           cfg.SSRMaxRoughness);
    put("SSRQuality",                cfg.SSRQuality);
    put("GIReflectionsEnabled",      cfg.GIReflectionsEnabled);
    put("GIReflIntensity",           cfg.GIReflIntensity);
    put("GIReflMaxRoughness",        cfg.GIReflMaxRoughness);
    put("GIReflQuality",             cfg.GIReflQuality);
    put("GIReflBounces",             cfg.GIReflBounces);
    put("GIReflBlur",                cfg.GIReflBlur);
    put("TextureQuality",            cfg.TextureQuality);
    put("MaterialQuality",           cfg.MaterialQuality);

    // The window half: the project's Render Defaults when it claims them, else
    // this dialog's rows. The graphics half above is the project's own when its
    // Rendering pages set one (graphics.enabled), the editor's live values otherwise.
    if (const HE::ProjectRenderDefaults* project = projectRenderDefaults(ctx))
    {
        put("GameWindowWidth",  project->windowWidth);
        put("GameWindowHeight", project->windowHeight);
        put("GameWindowMode",   project->windowMode);
        put("GameVSync",        project->vsync);
    }
    else
    {
        // An application opens as an ordinary window; a game fills the screen.
        const bool app = ctx.projectManager && ctx.projectManager->currentProject().appProject;
        put("GameWindowWidth",  kDefaultWindowWidth);
        put("GameWindowHeight", kDefaultWindowHeight);
        put("GameWindowMode",   app ? "Windowed" : kDefaultWindowMode);
        put("GameVSync",        true);
    }
    // Left out entirely when no backend was picked: an absent key is what tells
    // the game to keep its own platform default, and that is a different answer
    // from naming a backend the target might not have.
    if (const std::string backend = effectiveExportBackend(ctx); !backend.empty())
        put("GameBackend", backend);

    json j;
    j["CustomConfig"] = std::move(entries);
    // Same "replace" error handler the engine's own config writer uses: a stray
    // invalid UTF-8 byte anywhere in here would otherwise throw out of the
    // export worker, which has no handler above it.
    return j.dump(4, ' ', false, json::error_handler_t::replace);
}

// True when the selected target produces macOS binaries the editor can bundle +
// sign — i.e. this editor runs on macOS and targets Host or macOS. Building a
// signed .app requires codesign, so it is a macOS-host-only feature.
static bool exportAppBundleApplicable(const std::string& platform)
{
#ifdef __APPLE__
    return platform == "Host" || platform == "macOS";
#else
    (void)platform; return false;
#endif
}
static std::string              s_exportStartupScene;  // project-relative; "" = current scene
static std::vector<std::string> s_exportSceneChoices;  // .hescene files found on modal open
static std::string s_exportNewProfileName;
// Runtime-bundle lookup cache for the modal's live display: findRuntimeBundle
// stats a couple dozen paths — fine once, wasteful every frame. Keyed by the
// selected platform; cleared when the modal opens so a freshly built runtime
// shows up on reopen.
static std::string           s_exportBundleKey;
static std::filesystem::path s_exportBundleCache;
// Which flavour that cached path actually IS — not necessarily the one asked
// for, since findRuntimeBundle falls back to the game runtime when the app one
// was never built (docs/he-apps-plan.md A3b).
static RuntimeFlavor         s_exportBundleFlavor = RuntimeFlavor::Game;
// Worker-thread state. What the user watches while it runs — the steps, each
// step's own progress, each step's log and the result — is BuildProgressDialog's
// model, written by the worker itself; this panel owns the settings and the
// thread, and nothing has to travel back here.
static std::atomic<bool> s_exportRunning{false};
static std::thread       s_exportThread;
// The run is started from outside the settings popup: a popup opened while
// another popup is the current window becomes its child and closes with it, so
// the Export button only asks and render() does it one level up.
static bool              s_startRequest = false;
// An export waiting for the toolchain (topic 222 step 3). Every export compiles
// its game, so Export pressed without cmake or a compiler does not start a run
// that must fail: it parks here, Tool Setup opens on the missing row, and the
// run starts by itself once the probe finds both. Closing Tool Setup with them
// still missing drops it.
static bool              s_waitingForTools  = false;
static bool              s_toolSetupOpened  = false;   // requestShowFor was called for this wait
static bool              s_toolSetupSeen    = false;   // and the dialog has been on screen since

namespace Build = BuildProgressDialog::Build;

// Defined below render(), which is where a run is started from.
void startExport(AppContext& ctx);

// What the game compile of an export with the dialog's current settings will
// find: the SDK of its profile (HE_GAME_SDK_DIR, else beside the editor), the
// target, the toolchain. Read by the dialog every frame and by every door that
// starts a run.
static HE::ExportSdk::ExportGate currentExportGate(AppContext& ctx)
{
	const std::filesystem::path base =
		SDL_GetBasePath() ? std::filesystem::path(SDL_GetBasePath()) : std::filesystem::path{};
	const std::string profile = HE::ExportSdk::sdkProfileFor(s_exportDevTools);
	const char* env = std::getenv("HE_GAME_SDK_DIR");
	const ExportPlatform platform = exportPlatformFromName(s_exportPlatform);
	// iOS (Hive #364): the whole app is compiled on this Mac from the iOS SDK an iOS
	// engine tree installed beside the editor (EngineSDK-iphoneos).
#if defined(__APPLE__)
	const bool ios = platform == ExportPlatform::iOS;
#else
	const bool ios = false;
#endif
	auto gate = HE::ExportSdk::checkExportGate(
		HE::ExportSdk::findGameSdk(base, profile, env ? std::filesystem::path(env) : std::filesystem::path{},
		                           ios ? HE::ExportSdk::kIosGameSdkDirName : HE::ExportSdk::kGameSdkDirName),
		profile, platform == ExportPlatform::Host || ios, ctx.toolchainProbe, exportPlatformName(platform));
	// This machine's own platform by name runs on the GameRuntimes/<name> bundle
	// of a cross export; the compiled game is the Host target's.
#if defined(__APPLE__)
	constexpr ExportPlatform kThisPlatform = ExportPlatform::MacOS;
#elif defined(_WIN32)
	constexpr ExportPlatform kThisPlatform = ExportPlatform::Windows;
#else
	constexpr ExportPlatform kThisPlatform = ExportPlatform::Linux;
#endif
	if (platform == kThisPlatform)
		gate.why = "the game is compiled for this machine as the Host target: pick Host";
	return gate;
}

// A run that cannot start, said where runs are watched: the Build window, one
// failed Setup step, nothing serialized and nothing written.
static void failBeforeStart(const std::string& why)
{
	const std::string m = "Error: export not started: " + why;
	Build::begin({ "Setup" });
	Build::stepBegin(0);
	Build::log(2, m, 0);
	Build::stepFailed(0);
	Build::finish(false, m);
	BuildProgressDialog::requestOpen();
}

// The doors a human uses (Export, Build Again): start the run when its game can
// be compiled, park it when only the toolchain is missing (Tool Setup opens on
// the row, the run continues by itself), refuse it otherwise.
static void requestStart(AppContext& ctx)
{
	const auto gate = currentExportGate(ctx);
	switch (gate.state)
	{
	case HE::ExportSdk::GateState::Ready:
		s_waitingForTools = false;
		startExport(ctx);
		return;
	case HE::ExportSdk::GateState::Blocked:
		s_waitingForTools = false;
		failBeforeStart(gate.why);
		return;
	case HE::ExportSdk::GateState::Waiting:
	case HE::ExportSdk::GateState::NeedTools:
		// No notification: right after launch the probe is merely still running
		// and the run starts a moment later; a real gap opens Tool Setup, whose
		// purpose line says what waits.
		s_waitingForTools = true;
		s_toolSetupOpened = s_toolSetupSeen = false;   // render() pumps it from this frame on
		return;
	}
}

// Every frame while an export is parked: start it once the toolchain is there,
// open Tool Setup when the probe says what is missing, drop it when the dialog
// is closed with the tools still missing (and nothing installing).
static void pumpWaitingExport(AppContext& ctx)
{
	if (!s_waitingForTools || s_exportRunning.load() || BuildProgressDialog::Build::running()) return;
	const auto gate = currentExportGate(ctx);
	switch (gate.state)
	{
	case HE::ExportSdk::GateState::Ready:
		s_waitingForTools = false;
		startExport(ctx);
		return;
	case HE::ExportSdk::GateState::Blocked:
		s_waitingForTools = false;
		failBeforeStart(gate.why);
		return;
	case HE::ExportSdk::GateState::Waiting:   // a (re)check is running: the answer decides
		return;
	case HE::ExportSdk::GateState::NeedTools:
		if (!s_toolSetupOpened)
		{
			ToolSetupDialog::requestShowFor(ExportSdkGateUi::toolFor(gate),
			                                ExportSdkGateUi::kToolSetupPurpose);
			s_toolSetupOpened = true;
		}
		else if (ToolSetupDialog::isShowing())
			s_toolSetupSeen = true;
		else if (s_toolSetupSeen && !ctx.toolchainInstalling)
		{
			s_waitingForTools = false;
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "Export cancelled: " + gate.why,
			               "Every export compiles its game from the engine SDK. Install cmake and a "
			               "C++ compiler (Edit > Preferences > Editor > Tool Status) and export again.");
		}
		return;
	}
}

// Moved to BuildProgressDialog: the game-logic build reports into the same
// window and reads its rings the same way.
using BuildProgressDialog::toolchainProgress;

bool isOpen()
{
	// The Build window counts only while it is showing an EXPORT: the interactive
	// tutorial watches this to notice that the user found Build ▸ Export Project,
	// and a game-logic compile in that same window is not that.
	return s_modalVisible
	    || (BuildProgressDialog::isOpen()
	        && BuildProgressDialog::runKind() == BuildProgressDialog::Kind::Export);
}

void joinPendingExport()
{
	// Called on editor shutdown: an export in flight must finish before the
	// process tears down statics (a joinable std::thread dying = std::terminate).
	if (s_exportThread.joinable()) s_exportThread.join();
}

// One exclude pattern per line; blank lines and surrounding whitespace dropped.
static std::vector<std::string> parseExcludeLines(const char* buf)
{
	std::vector<std::string> out;
	std::string line;
	for (const char* c = buf;; ++c)
	{
		if (*c == '\n' || *c == '\r' || *c == '\0')
		{
			const auto a = line.find_first_not_of(" \t");
			if (a != std::string::npos)
			{
				const auto b = line.find_last_not_of(" \t");
				out.push_back(line.substr(a, b - a + 1));
			}
			line.clear();
			if (*c == '\0') break;
		}
		else line += *c;
	}
	return out;
}

// ─── Precompiled material shaders (cook-time) ───────────────────────────────
// The exporter (in HE_Core) cannot link the shader cross-compiler, so it calls
// back into the editor with a material's canonical fragment GLSL + a bitmask of
// target backends (1u << HE::RendererBackend). Each requested backend gets one
// variant from HE::bakeMaterialShaderVariant — the plain pair, the UI vertex and
// the clustered-lighting twin (Thema 117) — and the PSHD blob the runtime decodes
// into MaterialAsset::precompiledShaders comes back. Empty result → the exporter
// simply omits the chunk and the shipped game cross-compiles at load.
static std::vector<uint8_t> CompileMaterialShaderVariants(const std::string& fragGlsl,
                                                          const std::string& vertBody,
                                                          const std::string& gbufGlsl,
                                                          uint32_t backends)
{
	if (fragGlsl.empty() || backends == 0) return {};

	HE::MaterialShaderLibrary lib;
	std::vector<MaterialShaderVariant> variants;
	for (uint8_t v = 0; v <= static_cast<uint8_t>(HE::RendererBackend::Metal); ++v)
	{
		if ((backends & (1u << v)) == 0) continue;
		MaterialShaderVariant var;
		std::string error;
		std::vector<std::string> warnings;
		const bool ok = HE::bakeMaterialShaderVariant(lib, static_cast<HE::RendererBackend>(v),
		                                              fragGlsl, vertBody, var, error, warnings, gbufGlsl);
		// A half that failed but is optional (UI vertex, clustered twin) still
		// ships the rest — the runtime cross-compiles / draws the plain fragment.
		for (const std::string& w : warnings)
			HE_LOG_WARN(Editor, "%s", ("Export: backend " + std::to_string(static_cast<int>(v))
			                           + " — " + w).c_str());
		if (!ok)
		{
			HE_LOG_WARN(Editor, "%s",
			            ("Export: material shader precompile failed for backend "
			             + std::to_string(static_cast<int>(v)) + " — " + error).c_str());
			continue; // skip this backend; runtime falls back to cross-compile
		}
		variants.push_back(std::move(var));
	}

	if (variants.empty()) return {};
	return HE::encodeMaterialShaderVariants(variants);
}

// Particle-system analogue of CompileMaterialShaderVariants above — but needs no
// shader cross-compiler at all: HE::generateParticleShaderSource hand-templates
// GLSL/MSL directly (see HorizonRendering::ParticleShaderTemplates), so this is
// pure text formatting. Only OpenGL/Metal are ever produced (GL+Metal-first, same
// as the rest of the particle system); other requested bits are silently skipped —
// the shipped game falls back to on-demand-compiling the same templates at
// runtime for those backends (HE_Rendering's getOrBuildParticleProgram).
static std::vector<uint8_t> CompileParticleShaderVariants(const std::string& nodeGraphJson, uint32_t backends)
{
	if (nodeGraphJson.empty() || backends == 0) return {};

	HE::ParticleGraph graph;
	if (!HE::particleGraphFromJson(nodeGraphJson, graph)) return {};
	// Deterministic seed so a RandomRange-driven Start/End Color bakes the SAME
	// value on every export — reproducible builds, matching how ParticleSystem-
	// Component seeds its own simulation rng ({42}) by default.
	std::mt19937 rng{ 42 };
	const HE::ParticleEmitterConfig config = HE::evaluateParticleGraph(graph, rng);

	std::vector<ParticleShaderVariant> variants;
	if (backends & (1u << static_cast<uint8_t>(HE::RendererBackend::OpenGL)))
	{
		const HE::ParticleShaderGen gen = HE::generateParticleShaderSource(config, /*metalSyntax*/false);
		ParticleShaderVariant var;
		var.backend  = static_cast<uint8_t>(HE::RendererBackend::OpenGL);
		var.vertex   = HE::buildParticleVertexGLSL(gen.colorFn, gen.alphaFn);
		var.fragment = HE::buildParticleFragmentGLSL();
		variants.push_back(std::move(var));
	}
	if (backends & (1u << static_cast<uint8_t>(HE::RendererBackend::Metal)))
	{
		const HE::ParticleShaderGen gen = HE::generateParticleShaderSource(config, /*metalSyntax*/true);
		ParticleShaderVariant var;
		var.backend  = static_cast<uint8_t>(HE::RendererBackend::Metal);
		var.vertex   = HE::buildParticleVertexMSL(gen.colorFn, gen.alphaFn);
		var.fragment = HE::buildParticleFragmentMSL();
		variants.push_back(std::move(var));
	}

	if (variants.empty()) return {};
	return HE::encodeParticleShaderVariants(variants);
}

// Fill the export dialog fields from a profile. The output directory is not a
// profile choice: it is always <projectRoot>/Export/<profile name> on THIS
// machine. A stored absolute path travels with the project to another OS (a
// "C:\\..." path is a relative name on macOS and ends up under the working
// directory), so any outputDir a profile still carries is ignored. All string fields are
// std::string — no fixed buffers, so nothing can silently truncate (a cut-off
// exclude pattern would broaden the glob and change the pak contents).
static void exportProfileToDialog(const ExportProfile& p, const std::filesystem::path& projectRoot)
{
	// Only the automation entry (project_build's outputDir, a one-run copy of the
	// profile that never reaches disk) can name a directory, and only one that is
	// absolute HERE; a stored path is never read back (ProjectManager).
	s_exportOutputDir = std::filesystem::path(p.outputDir).is_absolute()
		? p.outputDir
		: (projectRoot / "Export" / p.name).string();
	s_exportCompress     = p.compress;
	s_exportEncrypt      = p.encrypt;
	s_exportModSupport   = p.enableModSupport;
	s_exportDevTools     = p.devTools;
	s_exportStartupScene = p.startupScene;
	s_exportIncremental  = p.incremental;
	s_exportAppBundle    = p.appBundle;
	s_exportCompileHC    = p.compileHorizonCode;
	s_exportHcStop       = p.hcStopOnFailure;
	s_exportTextureFormat  = p.textureFormat;
	s_exportTextureQuality = p.textureQuality;
	s_exportTextureArrays  = p.compressTextureArrays;
	// Canonicalize via the enum round-trip. The platform is not read from disk
	// any more (always Host); only project_build's one-run copy can name another.
	s_exportPlatform     = exportPlatformName(exportPlatformFromName(p.targetPlatform));
	s_exportShaderBackends = p.shaderBackends;
	s_exportShaderAuto     = p.autoShaderBackends;
	s_exportExcludes.clear();
	for (const auto& pat : p.excludePatterns) { s_exportExcludes += pat; s_exportExcludes += '\n'; }
	s_exportOnlyReferenced = p.onlyReferenced;
	s_exportBakeMeshTextures = p.bakeMeshTextures;
	s_exportBakeFarLandscape = p.bakeFarLandscape;
	s_exportBakeCellHlod     = p.bakeCellHlod;
	s_exportFarLandscapeMB   = p.farLandscapeBudgetMB;
	s_exportIncludes.clear();
	for (const auto& pat : p.alwaysIncludePatterns) { s_exportIncludes += pat; s_exportIncludes += '\n'; }
}

// Read the dialog fields back into a profile (the name stays as-is).
static void exportDialogToProfile(ExportProfile& p)
{
	p.outputDir.clear();   // derived from project root + profile name, never stored
	p.compress         = s_exportCompress;
	p.encrypt          = s_exportEncrypt;
	p.enableModSupport = s_exportModSupport;
	p.devTools         = s_exportDevTools;
	p.startupScene     = s_exportStartupScene;
	p.excludePatterns  = parseExcludeLines(s_exportExcludes.c_str());
	p.onlyReferenced   = s_exportOnlyReferenced;
	p.bakeMeshTextures = s_exportBakeMeshTextures;
	p.bakeFarLandscape = s_exportBakeFarLandscape;
	p.bakeCellHlod     = s_exportBakeCellHlod;
	p.farLandscapeBudgetMB = s_exportFarLandscapeMB;
	p.alwaysIncludePatterns = parseExcludeLines(s_exportIncludes.c_str());
	p.incremental      = s_exportIncremental;
	p.targetPlatform   = s_exportPlatform;
	p.appBundle        = s_exportAppBundle;
	p.shaderBackends   = s_exportShaderBackends;
	p.autoShaderBackends = s_exportShaderAuto;
	p.compileHorizonCode = s_exportCompileHC;
	p.hcStopOnFailure    = s_exportHcStop;
	p.textureFormat      = s_exportTextureFormat;
	p.textureQuality     = s_exportTextureQuality;
	p.compressTextureArrays = s_exportTextureArrays;
}

void open(AppContext& ctx)
{
	if (!ctx.projectManager) return;
	auto& proj = ctx.projectManager->currentProject();
	const std::filesystem::path projectRoot =
		std::filesystem::path(proj.path).parent_path();

	// Select the last-used profile and mirror it into the dialog fields.
	s_exportProfileIdx = 0;
	for (int i = 0; i < static_cast<int>(proj.exportProfiles.size()); ++i)
		if (proj.exportProfiles[i].name == proj.activeExportProfile)
		{ s_exportProfileIdx = i; break; }
	if (!proj.exportProfiles.empty())
		exportProfileToDialog(proj.exportProfiles[s_exportProfileIdx], projectRoot);

	// Offer every .hescene in the project as a startup-scene choice.
	// Manual increment(ec): the range-for's operator++ throws on
	// unreadable subdirectories.
	s_exportSceneChoices.clear();
	std::error_code ec;
	std::filesystem::recursive_directory_iterator it(
		projectRoot, std::filesystem::directory_options::skip_permission_denied, ec);
	const std::filesystem::recursive_directory_iterator end;
	while (!ec && it != end)
	{
		const bool regular = it->is_regular_file(ec);
		if (!ec && regular && it->path().extension() == ".hescene")
			s_exportSceneChoices.push_back(
				it->path().lexically_relative(projectRoot).generic_string());
		ec.clear();
		it.increment(ec);
	}

	s_exportBundleKey.clear(); // re-stat the runtime bundle on open
	s_showExportModal = true;
}

bool startFromProfile(AppContext& ctx, const ExportProfile& profile, std::string* outError)
{
	const auto fail = [outError](const std::string& why) { if (outError) *outError = why; return false; };

	if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty())
		return fail("no project is open");
	if (!ctx.contentManager)
		return fail("this editor has no content manager");
	// One window, one run. The same refusal a human gets from
	// GameLogicBuildPanel::start, asked here so a caller hears it as an answer
	// rather than as two runs writing into one model.
	if (s_exportRunning.load() || BuildProgressDialog::Build::running())
		return fail("a build is already running");

	auto& proj = ctx.projectManager->currentProject();
	const std::filesystem::path projectRoot =
		std::filesystem::path(proj.path).parent_path();

	// The dialog mirror is the only thing startExport reads, so filling it IS
	// selecting the profile. The index is moved along with it: nothing here
	// persists, but the dialog's own Save button writes into
	// exportProfiles[s_exportProfileIdx], and leaving that pointing at a
	// different profile than the fields now show is how a Save would land in the
	// wrong one.
	exportProfileToDialog(profile, projectRoot);
	for (int i = 0; i < static_cast<int>(proj.exportProfiles.size()); ++i)
		if (proj.exportProfiles[i].name == profile.name) { s_exportProfileIdx = i; break; }

	s_exportBundleKey.clear();

	// Every export compiles its game from the SDK (topic 222 step 3). This door
	// does not park a run behind Tool Setup the way the button does: nobody is
	// at the dialog to press Install, so the caller hears why instead.
	const auto gate = currentExportGate(ctx);
	if (gate.state == HE::ExportSdk::GateState::Waiting)
		return fail("the editor is still checking for cmake and a C++ compiler; ask again in a moment");
	if (gate.state == HE::ExportSdk::GateState::NeedTools)
		return fail("every export compiles its game from the engine SDK, and " + gate.why +
		            "; install it through the editor's Tool Setup");
	if (gate.state == HE::ExportSdk::GateState::Blocked)
		return fail("every export compiles its game from the engine SDK: " + gate.why);

	startExport(ctx);
	return true;
}

// ─── Compile game from SDK (export worker: built first, installed last) ─────
// The build cache of one project + profile: beside EngineContentCache in the
// user data dir (TMPDIR only without one; macOS purges it). Its
// HEGameBuildConfig.h is also where the next incremental export finds the key.
static std::filesystem::path sdkGameWorkDir(const std::string& projName, const std::string& profile)
{
	std::error_code ec;
	std::filesystem::path cacheRoot = GlobalState::userDataDir();
	cacheRoot = cacheRoot.empty() ? std::filesystem::temp_directory_path(ec) / "HorizonSdkGame"
	                              : cacheRoot / "SdkGameBuilds";
	return HE::ExportSdk::buildWorkDir(cacheRoot, projName, profile);
}

// The game is the export's first build (topic 222 step 6), not its last step:
// ProjectExporter::planExport fixes what project.hcfg will say (layout, pak key,
// startup scene UUID) before anything is packed, the game is compiled from the
// SDK template with exactly that compiled in, and once the exporter has laid the
// runtime down, installSdkGame swaps the built game over the runtime's
// executable as part of Clean up. There is no prebuilt game to fall back on
// (topic 222 step 3): a compile that fails ends the export before anything is
// packed, and an install that fails takes the runtime's executable out of the
// folder, so a folder without its compiled game cannot ship or start as if it
// had. `text` is appended to the result line when it worked and is the error
// otherwise.
struct SdkGameResult
{
	bool ok = false;
	std::string text;
	std::filesystem::path artifact;   // the built game, for installSdkGame
	bool cacheHit = false;
};
// The cmake run of both SDK builds below: the kept build tree of `workDir` while
// its key (SDK, profile, toolchain, defines) holds, every toolchain line in the
// log, cancelable. `what` is what the activity line says is being compiled.
static HE::hccg::BuildOutcome buildAgainstSdk(HE::hccg::DylibBuildSpec spec, const HE::ExportSdk::GameSdk& sdk,
                                              const std::filesystem::path& workDir, const std::string& toolchain,
                                              const std::string& what, int step, bool& cacheHit)
{
	Build::setActivity("Checking the build cache\xe2\x80\xa6");
	const auto cache = HE::ExportSdk::prepareBuildCache(
		workDir, HE::ExportSdk::buildCacheKey(sdk, spec, toolchain));
	cacheHit = cache.hit;
	if (cache.hit)
		Build::log(0, "Build cache hit (" + sdk.profile + "): reusing " + workDir.string() +
		              ", only what changed is compiled", step);
	else
		Build::log(0, "Build cache miss (" + cache.changed + "): fresh build in " + workDir.string(), step);

	Build::setActivity(cache.hit ? "Compiling what changed against the engine SDK\xe2\x80\xa6"
	                             : "Compiling " + what + " against the engine SDK\xe2\x80\xa6");
	Build::stepProgress(0.1f);
	spec.cancel = Build::cancelFlag();
	Build::setCancelable(true);
	auto built = HE::hccg::buildDylib(spec,
		[step](const std::string& line)
		{
			const int sev = line.find("error") != std::string::npos ? 2
			              : line.find("warning") != std::string::npos ? 1 : 0;
			Build::log(sev, line, step);
			if (const auto p = toolchainProgress(line))
				Build::stepProgress(0.1f + 0.9f * *p);
		});
	Build::setCancelable(false);
	if (built.ok)
	{
		Build::stepProgress(1.0f);
		Build::log(0, "Built " + built.artifact.filename().string() + " (" + sdk.profile + ")", step);
	}
	else if (!(spec.cancel && spec.cancel->load()))
		HE::ExportSdk::forgetBuildCache(workDir);
	return built;
}

// A C++ project's own classes (Source/), for the game to load from HorizonEngine/.
// Unlike HorizonCode there is no interpreter to fall back on: a compile that fails
// ends the export, or it would report success for a game without its code.
static SdkGameResult compileGameLogicFromSdk(const std::string& projectFile, const HE::ExportSdk::GameSdk& sdk,
                                             const std::string& toolchain, const std::string& projName, int step)
{
	const std::filesystem::path workDir = sdkGameWorkDir(projName, sdk.profile) / "cpp";
	std::error_code ec;
	std::filesystem::create_directories(workDir, ec);
	SdkGameResult out;
	const auto built = buildAgainstSdk(HE::ExportSdk::makeGameLogicSpec(sdk, workDir, projectFile), sdk, workDir,
	                                   toolchain, "the project's C++", step, out.cacheHit);
	out.ok       = built.ok;
	out.artifact = built.artifact;
	if (!built.ok)
	{
		out.text = "the project's C++ (Source/) could not be compiled (" + built.message + "); nothing was packed";
		Build::log(2, out.text, step);
		Build::stepFailed(step);
	}
	return out;
}

static SdkGameResult compileGameFromSdk(const ProjectConfig& planned, const std::filesystem::path& settingsFile,
                                        const HE::ExportSdk::GameSdk& sdk, const std::string& toolchain,
                                        const std::string& projName, int step,
                                        const HE::ExportSdk::IosGameSources* ios = nullptr)
{
	namespace fs = std::filesystem;
	const std::string profile = sdk.profile;
	const auto fail = [&](const std::string& why)
	{
		Build::log(2, "Compile game from the engine SDK: " + why, step);
		Build::stepFailed(step);
		return SdkGameResult{ false, "the game could not be compiled from the engine SDK (" + why +
		                             "); nothing was packed" };
	};
	if (!sdk.valid()) return fail(HE::ExportSdk::unavailableReason(sdk, profile, true, true));
	Build::log(0, "Engine SDK (" + profile + "): " + sdk.root.string(), step);

	// The header holds the pak key: it goes to a private work dir, never into the
	// export folder. The work dir is the build cache, kept per project and profile.
	std::error_code ec;
	// An iOS app has its own build tree: another toolchain, same project.
	const fs::path workDir = sdkGameWorkDir(ios ? projName + "-ios" : projName, profile);
	fs::create_directories(workDir, ec);
	const fs::path header = workDir / "HEGameBuildConfig.h";

	Build::setActivity("Writing the compiled-in configuration\xe2\x80\xa6");
	if (const std::string why = HE::ExportSdk::writeBuildConfigFromPlan(planned, settingsFile, profile, header);
	    !why.empty())
		return fail(why);

	bool cacheHit = false;
	const auto built = buildAgainstSdk(HE::ExportSdk::makeBuildSpec(sdk, workDir, header, ios), sdk, workDir,
	                                   toolchain, "the game", step, cacheHit);
	if (!built.ok) return fail(built.message);
	return SdkGameResult{ true, {}, built.artifact, cacheHit };
}

// Clean up's share of the game: the built executable and engine libraries over
// the runtime's, links to the bundled copies, a fresh signature. `step` is the
// ring the lines are filed under.
static SdkGameResult installSdkGame(const ExportResult& res, const HE::ExportSdk::GameSdk& sdk,
                                    const SdkGameResult& built, int step, RuntimeFlavor runtime)
{
	namespace fs = std::filesystem;
	const std::string profile = sdk.profile;
	const auto fail = [&](const std::string& why)
	{
		Build::log(2, "Install the game compiled from the engine SDK: " + why, step);
		std::error_code ec;
		if (!res.executablePath.empty() && fs::remove(res.executablePath, ec))
			Build::log(2, "Removed " + res.executablePath.filename().string() + " from the export: "
			              "it ships only a game compiled from the SDK", step);
		Build::setLaunchTarget({}, false);
		Build::stepFailed(step);
		return SdkGameResult{ false, "the game compiled from the engine SDK could not be installed (" +
		                             why + "); the export has no game executable" };
	};
	if (res.executablePath.empty()) return fail("the export has no game executable to replace");
	const fs::path exe = res.executablePath;

	Build::setActivity("Installing the game compiled from the engine SDK\xe2\x80\xa6");
	// An app runtime (AppBasic, AppAdvanced) is chosen FOR its engine: the
	// software renderer alone, no shader compiler. The SDK's libraries are the
	// full game engine, so they would turn every app back into a game. The
	// prebuilt runtimes are dev builds (cmake/HorizonBuildProfile.cmake), and
	// the game refuses an engine of another profile at start, so the runtime's
	// engine is kept for the dev lib set. A release (Shipping) export has no
	// release build of the app engine to keep — the SDK's release set is the
	// full engine — and says so.
	const bool appRuntime = runtime != RuntimeFlavor::Game;
	const bool keepRuntimeEngine = appRuntime && profile == "dev";
	if (appRuntime && !keepRuntimeEngine)
		Build::log(1, std::string("The engine SDK has no ") + profile + " build of the " +
		              runtimeFlavorName(runtime) + " engine: this export carries the full engine "
		              "(it still runs on the backend config.json names).", step);
	std::vector<std::string> copied;
	if (const std::string why = HE::ExportSdk::installBuiltGame(sdk, built.artifact, exe, &copied,
	                                                            keepRuntimeEngine);
	    !why.empty())
		// A half-done copy is neither game: say it loudly.
		return fail(why + "; the export folder may be mixed, export again");
#if defined(_WIN32)
	// The icon goes into the executable's resources instead of staying a loose
	// AppIcon.ico beside it (nothing reads that file at run time). The exe was
	// just replaced by the SDK build, so this is the first point it can be done;
	// a failure keeps the .ico where it is.
	{
		const fs::path ico = exe.parent_path() / "AppIcon.ico";
		std::error_code icoEc;
		if (fs::exists(ico, icoEc))
		{
			if (HE::heEmbedExeIcon(exe, ico)) fs::remove(ico, icoEc);
			else Build::log(1, "Could not embed AppIcon.ico into " + exe.filename().string() +
			                   "; it stays beside the executable", step);
		}
	}
#endif
	if (const int n = HE::ExportSdk::relinkToBundledDeps(HE::ExportSdk::exportEngineDir(exe), copied); n > 0)
		Build::log(0, std::to_string(n) + " library link(s) moved to the bundled copies", step);
#if defined(__APPLE__)
	// Replacing Contents/MacOS/* broke the bundle's signature; sign it again the
	// way the exporter does for a local run (ad hoc).
	if (const fs::path app = exe.parent_path().parent_path().parent_path(); app.extension() == ".app")
	{
		Build::setActivity("Signing " + app.filename().string() + "\xe2\x80\xa6");
		const std::string cmd = "codesign --force --deep --sign - \"" + app.string() + "\" 2>&1";
		if (std::system(cmd.c_str()) != 0)
			Build::log(1, "codesign of " + app.filename().string() + " failed", step);
	}
#endif
	Build::log(0, "Game compiled from the SDK (" + profile + "), " + std::to_string(copied.size()) +
	              " file(s) replaced; configuration and pak key compiled in" +
	              (keepRuntimeEngine ? std::string("; the ") + runtimeFlavorName(runtime) + " runtime's engine kept"
	                                 : std::string()), step);
	return SdkGameResult{ true, std::string(" — game compiled from the ") + profile + " SDK" +
	                            (built.cacheHit ? " (build cache hit)" : "") };
}

// ─── The modal itself (drawn every frame; also reaps a finished worker) ──────
void render(AppContext& ctx)
{
#ifdef HE_IMGUI_ENABLED
    s_modalVisible = false;   // set again below if BeginPopupModal draws this frame
    // ── Export Project modal ────────────────────────────────────────────────
    if (s_showExportModal)
    {
        ImGui::OpenPopup("Export Project##build");
        s_showExportModal = false;
    }
    {
        // Reap a finished export worker. This runs outside the modal so a
        // completed export is joined even if the popup was closed; its result is
        // already in the Build window's model, put there by the worker itself.
        if (!s_exportRunning.load() && s_exportThread.joinable())
            s_exportThread.join();

        // Holding the project still while the worker packs is the Build window's
        // job now — it is the modal that stays up for the whole run.

        // Width follows the editor window instead of a fixed pixel count: 560 px
        // is a sliver on a 4K display and most of the screen on a laptop, and
        // resizing it by hand on every open is exactly what this avoids. The
        // clamp keeps the profile row (combo + two buttons + name field) from
        // being squeezed and the lines from becoming unreadably long;
        // pinDialogToEditorWindow still caps it to the window on tiny screens.
        // The floor follows the font as well: the profile row (combo, two buttons,
        // a name field) is ~40 characters wide whatever the display scale is.
        const float dlgW = std::clamp(ImGui::GetMainViewport()->WorkSize.x * 0.45f,
                                      ImGui::GetFontSize() * 42.0f, 1100.0f);
        const float dlgK = dlgW / 560.0f;   // scale for the fixed-width fields below
        ImGui::SetNextWindowSize(ImVec2(dlgW, 0), ImGuiCond_Always);
        EditorWidgets::pinDialogToEditorWindow();
        if (ImGui::BeginPopupModal("Export Project##build", nullptr,
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
        {
            s_modalVisible = true;
            // Everything in this dialog is looked up as "Export/<label>". Pushed
            // inside the popup body so it pops before EndPopup, and not at the
            // top of render(): the Build window that follows is its own scope.
            HE::Ed::Help::Scope helpScope("Export");

            ProjectManager* pm = ctx.projectManager;
            const std::filesystem::path projectRoot = pm
                ? std::filesystem::path(pm->currentProject().path).parent_path()
                : std::filesystem::path{};
            const bool running = s_exportRunning.load();

            if (running) ImGui::BeginDisabled();

            // ── Profile row: dropdown + Save Profile + Save As <name> ─────────
            if (pm && !pm->currentProject().exportProfiles.empty())
            {
                auto& proj = pm->currentProject();
                if (s_exportProfileIdx >= static_cast<int>(proj.exportProfiles.size()))
                    s_exportProfileIdx = 0;

                ImGui::Text("Profile:");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(180.0f * dlgK);
                if (ImGui::BeginCombo("##exportProfile",
                        proj.exportProfiles[s_exportProfileIdx].name.c_str()))
                {
                    for (int i = 0; i < static_cast<int>(proj.exportProfiles.size()); ++i)
                    {
                        const bool sel = (i == s_exportProfileIdx);
                        if (ImGui::Selectable(proj.exportProfiles[i].name.c_str(), sel) && !sel)
                        {
                            s_exportProfileIdx = i;
                            exportProfileToDialog(proj.exportProfiles[i], projectRoot);
                            proj.activeExportProfile = proj.exportProfiles[i].name;
                            pm->saveProject(proj.path);
                        }
                        if (sel) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                if (EditorWidgets::button("Save Profile"))
                {
                    exportDialogToProfile(proj.exportProfiles[s_exportProfileIdx]);
                    proj.activeExportProfile = proj.exportProfiles[s_exportProfileIdx].name;
                    pm->saveProject(proj.path);
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(120.0f * dlgK);
                ImGui::InputTextWithHint("##newProfileName", "new profile",
                                         &s_exportNewProfileName);
                ImGui::SameLine();
                const bool canAdd = !s_exportNewProfileName.empty();
                if (!canAdd) ImGui::BeginDisabled();
                if (EditorWidgets::button("Save As"))
                {
                    // Same name = overwrite that profile, otherwise append a new one.
                    int idx = -1;
                    for (int i = 0; i < static_cast<int>(proj.exportProfiles.size()); ++i)
                        if (proj.exportProfiles[i].name == s_exportNewProfileName) { idx = i; break; }
                    if (idx < 0)
                    {
                        ExportProfile np;
                        np.name = s_exportNewProfileName;
                        proj.exportProfiles.push_back(std::move(np));
                        idx = static_cast<int>(proj.exportProfiles.size()) - 1;
                    }
                    exportDialogToProfile(proj.exportProfiles[idx]);
                    s_exportProfileIdx       = idx;
                    proj.activeExportProfile = proj.exportProfiles[idx].name;
                    pm->saveProject(proj.path);
                    s_exportNewProfileName.clear();
                }
                if (!canAdd) ImGui::EndDisabled();
                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
            }

            // ── Editable fields (mirror of the selected profile) ──────────────
            // An application has no scene to start in — its GameInstance builds
            // the UI and that is the whole picture (docs/he-apps-plan.md E5). The
            // field is hidden rather than shown empty, and the value cleared, so a
            // scene picked before the project was switched cannot ride along.
            const bool exportingApp = ctx.projectManager &&
                                      ctx.projectManager->currentProject().appProject;
            if (exportingApp)
            {
                s_exportStartupScene.clear();
                ImGui::TextDisabled("Application: no startup scene — the UI comes up from the "
                                    "Game Instance.");
            }
            else
            {
                ImGui::Text("Startup Scene:");
                ImGui::SetNextItemWidth(-1.0f);
                const char* scenePreview = s_exportStartupScene.empty()
                    ? "(currently open scene)" : s_exportStartupScene.c_str();
                if (ImGui::BeginCombo("##exportScene", scenePreview))
                {
                    if (EditorWidgets::selectable("(currently open scene)", s_exportStartupScene.empty()))
                        s_exportStartupScene.clear();
                    for (const auto& sc : s_exportSceneChoices)
                        if (ImGui::Selectable(sc.c_str(), sc == s_exportStartupScene))
                            s_exportStartupScene = sc;
                    ImGui::EndCombo();
                }
            }

            // No target picker: exports build for this machine (the runtime bundle,
            // the SDK the game is compiled against and the HorizonCode toolchain are
            // the host's). The platform is not read from the project file.
            {
                // Live feedback: show the runtime bundle this export would ship,
                // or a warning when none is found (data-only exports can't run).
                //
                // Both lines below end in an absolute path, which is longer than
                // this dialog is wide — unwrapped, the user reads "Game runtime:
                // /Users/…/Horizon" and the part that says WHICH build is about to
                // ship is clipped off the right edge. Wrapped at an absolute column
                // rather than at the window edge: the popup is AlwaysAutoResize and
                // only the SetNextWindowSize above keeps its width from following
                // its own content, so a wrap at "the current width" is one dropped
                // line away from shrinking the dialog frame over frame. dlgW - 10
                // = the width the dialog is pinned to, minus the window padding.
                EditorWidgets::WrapText wrap(dlgW - 10.0f);
                const std::filesystem::path base =
                    SDL_GetBasePath() ? std::filesystem::path(SDL_GetBasePath())
                                      : std::filesystem::path{};
                const ExportPlatform plat = exportPlatformFromName(s_exportPlatform);
                // The flavour is part of the cache key: switching Advanced Shader
                // Effects on the project changes which runtime this line has to
                // name, and a key of the platform alone would keep showing the old
                // one until the platform changed too.
                const RuntimeFlavor wantFlavor = runtimeFlavorFor(
                    exportingApp,
                    !ctx.projectManager ||
                        ctx.projectManager->currentProject().advancedShaderEffects);
                const std::string bundleKey =
                    s_exportPlatform + "/" + runtimeFlavorName(wantFlavor);
                if (s_exportBundleKey != bundleKey)
                {
                    s_exportBundleKey   = bundleKey;
                    s_exportBundleCache = findRuntimeBundle(base, plat, wantFlavor,
                                                            &s_exportBundleFlavor);
                }
                const auto& bundle = s_exportBundleCache;
                if (!bundle.empty())
                {
                    ImGui::TextDisabled("%s runtime: %s",
                                        runtimeFlavorName(s_exportBundleFlavor),
                                        bundle.lexically_normal().string().c_str());
                    if (s_exportBundleFlavor != wantFlavor)
                        ImGui::TextColored(ImVec4(1.f, 0.55f, 0.2f, 1.f),
                            "No %s runtime built — the full game runtime ships instead "
                            "(runs, but larger). scripts/build_runtimes.py builds it.",
                            runtimeFlavorName(wantFlavor));
                }
                else
                    ImGui::TextColored(ImVec4(1.f, 0.55f, 0.2f, 1.f),
                        plat == ExportPlatform::Host
                            ? "No game runtime found — build the HorizonGame target first."
                            : "No %s runtime bundle — place one at %s.",
                        s_exportPlatform.c_str(),
                        resolveRuntimeDir(base, plat, wantFlavor)
                            .lexically_normal().string().c_str());
                if (plat != ExportPlatform::Host)
                    ImGui::TextDisabled("Output goes to a %s/ sub-folder.", s_exportPlatform.c_str());
            }

            // Window size, display mode and backend are the project's (Project >
            // Game Window); they are not asked again at export time.
            if (exportingApp)
            {
                // Told, not stored: effectiveExportBackend() answers the same
                // question at export time.
                if (!ctx.projectManager->currentProject().advancedShaderEffects)
                    ImGui::TextDisabled("Advanced Shader Effects are off: this application "
                                        "ships the software renderer and needs no GPU.");
            }

            // ── Textures ────────────────────────────────────────────────────
            // Which block format the pak's textures are cooked to was always
            // decided from the target's GPU family and never asked about; the
            // quality of that encode was a constant. Both are profile fields
            // now. "Auto" and "Fast" are the defaults, so an untouched profile
            // exports exactly what it did.
            ImGui::Spacing();
            {
                ImGui::Text("Texture compression:");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(170.0f * dlgK);
                const char* fmtPreview = s_exportTextureFormat == "None"
                                             ? "None (RGBA8)" : "Auto (per target)";
                if (ImGui::BeginCombo("##textureFormat", fmtPreview))
                {
                    if (EditorWidgets::selectable("Auto (per target)", s_exportTextureFormat != "None"))
                        s_exportTextureFormat = "Auto";
                    if (EditorWidgets::selectable("None (RGBA8)", s_exportTextureFormat == "None"))
                        s_exportTextureFormat = "None";
                    ImGui::EndCombo();
                }
                EditorWidgets::helpForKey("Export/Texture compression");
                ImGui::SameLine();
                ImGui::TextUnformatted("Quality:");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f * dlgK);
                static const char* const kQualityNames[] = { "Fast", "Balanced", "High" };
                const int q = std::clamp(s_exportTextureQuality, 0, 2);
                ImGui::BeginDisabled(s_exportTextureFormat == "None");
                if (ImGui::BeginCombo("##textureQuality", kQualityNames[q]))
                {
                    for (int i = 0; i < 3; ++i)
                        if (ImGui::Selectable(kQualityNames[i], q == i))
                            s_exportTextureQuality = i;
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                EditorWidgets::helpForKey("Export/Texture quality");
                // Wrapped: these notes are longer than the dialog, and a clipped
                // sentence reads as a complete one.
                EditorWidgets::WrapText wrap(dlgW - 10.0f);
                if (s_exportTextureFormat == "None")
                    ImGui::TextDisabled("Uncompressed RGBA8 with baked mips: the exact pixels, "
                                        "and the largest pak.");
                else
                    ImGui::TextDisabled("Auto: ASTC on Metal, BC3 on macOS OpenGL, BC7 on desktop. "
                                        "High encodes several times slower than Fast.");
                ImGui::BeginDisabled(s_exportTextureFormat == "None");
                EditorWidgets::checkbox("Compress texture arrays", &s_exportTextureArrays);
                ImGui::EndDisabled();
                EditorWidgets::helpForKey("Export/Compress texture arrays");
            }

            ImGui::Spacing();
            EditorWidgets::checkbox("Compress assets",       &s_exportCompress);
            EditorWidgets::checkbox("Encrypt assets",        &s_exportEncrypt);
            if (s_exportEncrypt)
            {
                EditorWidgets::WrapText wrap(dlgW - 10.0f);
                ImGui::TextDisabled("Note: encryption key management is the project's responsibility.");
            }
            // Mods are a game's idea: a .hpak dropped next to the executable that
            // replaces content. An application is not modded from outside, and a
            // switch nobody should touch is worse than no switch.
            if (!exportingApp)
            {
                EditorWidgets::checkbox("Enable mod support",    &s_exportModSupport);
                if (s_exportModSupport)
                {
                    EditorWidgets::WrapText wrap(dlgW - 10.0f);
                    ImGui::TextDisabled("The game mounts every .hpak in a Mods/ folder next to the executable.");
                }
            }
            else
                s_exportModSupport = false;
            // The development hotkeys are a game's too (V, F10); an application has
            // no frame to put a stats card on and is not tuned from the keyboard.
            if (!exportingApp)
            {
                EditorWidgets::checkbox("Development hotkeys",   &s_exportDevTools);
                if (s_exportDevTools)
                {
                    EditorWidgets::WrapText wrap(dlgW - 10.0f);
                    ImGui::TextDisabled("F10 shows the stats card with per-pass GPU times, V toggles VSync. Leave off for the build players get.");
                }
            }
            else
                s_exportDevTools = false;
            // The "(?)" marker and its tooltip are gone from the next three: the
            // sentence is the help entry now, the whole checkbox is the hover
            // target instead of a two-character mark beside it, and F1 opens it.
            EditorWidgets::checkbox("Incremental packing",   &s_exportIncremental);

            // The game itself is compiled from the engine SDK of the export's
            // profile, every time (topic 222 step 3: no option, no prebuilt game):
            // Dev Tools = the dev lib set, otherwise release, configuration and
            // pak key compiled in. The line says what the export will compile
            // against, or what stops it before anything runs.
            const HE::ExportSdk::ExportGate sdkGate = currentExportGate(ctx);
            {
                EditorWidgets::WrapText wrap(dlgW - 10.0f);
                ExportSdkGateUi::drawGameCompileStatus(ctx, sdkGate);
            }

            // Compiled HorizonCode is built with the same toolchain and against the
            // same SDK as the game, so whatever stops that stops the export as a
            // whole and is said once, above. Graphs ship and can run interpreted
            // regardless.
            EditorWidgets::checkbox("Compile HorizonCode",   &s_exportCompileHC);
            // Kept in application projects, but said out loud that it is not the
            // default answer there: an app's graphs run on events — a click, a
            // typed character — where a few dozen interpreted nodes cost nothing
            // anyone can measure. It earns its keep on per-frame work (a Tick that
            // does real arithmetic, a list of thousands of rows), and it costs a
            // toolchain at export plus a shipped library.
            if (exportingApp && !s_exportCompileHC)
                ImGui::TextDisabled("Not needed for most apps: interface logic runs on events, "
                                    "where the interpreter is fast enough.");
            // What an untranslatable graph means. The default keeps compiling an
            // optimization; the other makes "everything is native" a build
            // guarantee — which is also what lets calls between compiled classes
            // skip the Runtime's name-based seam.
            if (s_exportCompileHC)
            {
                ImGui::Indent();
                int mode = s_exportHcStop ? 1 : 0;
                if (ImGui::RadioButton("Interpret on failure", &mode, 0)) s_exportHcStop = false;
                EditorWidgets::helpForLabel("Interpret on failure");
                ImGui::SameLine();
                if (ImGui::RadioButton("Stop on failure", &mode, 1)) s_exportHcStop = true;
                EditorWidgets::helpForLabel("Stop on failure");

                // What the LAST export actually shipped. The build window says
                // it while it is open, but the person who comes back here to fix
                // a graph has closed that window — and "Interpret on failure" is
                // otherwise a setting whose consequences are invisible from the
                // only screen that offers it. Text, not a control: nothing here
                // to click, so nothing that needs a help entry.
                const auto lastRun = BuildProgressDialog::interpretedClasses();
                if (!lastRun.headline.empty())
                {
                    EditorWidgets::WrapText wrap(dlgW - 10.0f);
                    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f),
                                       "Last export: %s", lastRun.headline.c_str());
                    // Four is what the build window shows before it scrolls;
                    // beyond that this is a summary and hc_report.txt is the list.
                    const size_t shown = std::min<size_t>(lastRun.classes.size(), 4);
                    for (size_t i = 0; i < shown; ++i)
                        ImGui::TextDisabled("    %s",
                            HcFallbackReport::describe(lastRun.classes[i]).c_str());
                    if (lastRun.classes.size() > shown)
                        ImGui::TextDisabled("    +%zu more — see _hcgen/hc_report.txt",
                                            lastRun.classes.size() - shown);
                }
                ImGui::Unindent();
            }
            if (exportAppBundleApplicable(s_exportPlatform))
            {
                EditorWidgets::checkbox("macOS .app bundle", &s_exportAppBundle);
            }

            ImGui::Spacing();
            ImGui::Text("Exclude Patterns:");
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("One glob per line, matched against Content-relative paths.\n"
                                  "Engine defaults are matched with their Engine/ prefix.\n"
                                  "*  matches any characters (including /)\n"
                                  "?  matches exactly one character\n"
                                  "Examples: Debug/*   *_test.hasset   Scenes/Playground*");
            ImGui::InputTextMultiline("##exportExcludes", &s_exportExcludes,
                                      ImVec2(-1.0f, ImGui::GetTextLineHeight() * 3.5f));

            // Only what the game reaches. On by default: an export used to pack every asset
            // in Content and in the engine library, used or not. What is left out is listed
            // in the export log; the patterns below keep what a script loads by a path it builds.
            ImGui::Spacing();
            EditorWidgets::checkbox("Pack only referenced assets", &s_exportOnlyReferenced);
            EditorWidgets::helpForKey("Export/Pack only referenced assets");
            // The texture bake runs on what the filter keeps, so it needs the filter.
            ImGui::BeginDisabled(!s_exportOnlyReferenced);
            EditorWidgets::checkbox("Bake textures onto meshes", &s_exportBakeMeshTextures);
            ImGui::EndDisabled();
            EditorWidgets::helpForKey("Export/Bake textures onto meshes");
            EditorWidgets::checkbox("Bake far landscape", &s_exportBakeFarLandscape);
            EditorWidgets::helpForKey("Export/Bake far landscape");
            if (s_exportBakeFarLandscape)
            {
                ImGui::SetNextItemWidth(120.0f);
                ImGui::DragInt("Far landscape budget (MB)", &s_exportFarLandscapeMB, 8.0f, 16, 16384);
                s_exportFarLandscapeMB = std::clamp(s_exportFarLandscapeMB, 16, 16384);
                EditorWidgets::helpForKey("Export/Far landscape budget (MB)");
            }
            EditorWidgets::checkbox("Bake streaming cell proxies", &s_exportBakeCellHlod);
            EditorWidgets::helpForKey("Export/Bake streaming cell proxies");
            if (s_exportOnlyReferenced)
            {
                ImGui::Text("Always include:");
                ImGui::SameLine();
                ImGui::TextDisabled("(?)");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("One glob per line, same shape as the exclude patterns.\n"
                                      "Assets matching one are kept even when nothing names them,\n"
                                      "e.g. a script loads \"Props/Crate\" + n at run time: Props/Crate*");
                ImGui::InputTextMultiline("##exportIncludes", &s_exportIncludes,
                                          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 2.5f));
            }

            // ── Precompiled material shaders ──────────────────────────────────
            // Nothing to precompile without materials, and a project with Advanced
            // Shader Effects off has none by construction — the editor never let it
            // make one (docs/he-apps-plan.md E1b). An app WITH them keeps the
            // choice: it has graphs, and shipping them precompiled is the same win
            // there as anywhere.
            const bool offerShaderPrecompile =
                !exportingApp ||
                (ctx.projectManager && ctx.projectManager->currentProject().advancedShaderEffects);
            if (offerShaderPrecompile)
            {
            ImGui::Spacing();
            ImGui::Text("Precompiled Material Shaders:");
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Cross-compile every node-graph material into the pak for the\n"
                                  "selected backends, so the shipped game never cross-compiles at\n"
                                  "load. Ship only the backend(s) the target actually runs.\n"
                                  "None selected \xe2\x86\x92 the game compiles shaders on first use.");
            EditorWidgets::checkbox("Match the game's backend", &s_exportShaderAuto);
            EditorWidgets::helpForKey("Export/Match the game's backend");
            {
                struct Bk { const char* label; HE::RendererBackend rb; };
                static const Bk kBackends[] = {
                    { "Metal",  HE::RendererBackend::Metal  },
                    { "OpenGL", HE::RendererBackend::OpenGL },
                    { "Vulkan", HE::RendererBackend::Vulkan },
                    { "D3D11",  HE::RendererBackend::D3D11  },
                    { "D3D12",  HE::RendererBackend::D3D12  },
                };
                // Auto shows what it will bake, greyed out; the hand-picked set is kept
                // underneath so switching Auto off again finds it as it was.
                const uint32_t shown = s_exportShaderAuto ? effectiveShaderBackends(ctx)
                                                          : s_exportShaderBackends;
                ImGui::BeginDisabled(s_exportShaderAuto);
                int col = 0;
                for (const Bk& b : kBackends)
                {
                    const uint32_t bit = 1u << static_cast<uint32_t>(b.rb);
                    bool on = (shown & bit) != 0;
                    if (EditorWidgets::checkbox(b.label, &on) && !s_exportShaderAuto)
                    {
                        if (on) s_exportShaderBackends |=  bit;
                        else    s_exportShaderBackends &= ~bit;
                    }
                    if (++col < 3) ImGui::SameLine();
                    else           col = 0;
                }
                ImGui::EndDisabled();
            }
            }
            else
                s_exportShaderBackends = 0;   // nothing to cook

            if (running) ImGui::EndDisabled();

            ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();

            // Progress, the step list and the build log used to live here, below
            // the settings. They grew downwards while a build ran — the buttons
            // ended up off the bottom of a dialog nobody could close — and the
            // compiler's output shared one box with the packer's. They are the
            // Build window now (BuildProgressDialog), which this one hands over
            // to on Export and gets handed back from on "Build Settings".

            // Build::running() as well as our own flag: the game-logic compile
            // is a second worker reporting into the same window, and starting an
            // export on top of it would overwrite the run it is watching.
            // A Blocked game compile (another target platform, no SDK of the
            // profile) is nothing Export could fix; the line above says why.
            const bool canExport = !s_exportOutputDir.empty()
                                && ctx.contentManager && !running
                                && !BuildProgressDialog::Build::running()
                                && sdkGate.state != HE::ExportSdk::GateState::Blocked;
            if (!canExport) ImGui::BeginDisabled();
            if (EditorWidgets::primaryButton("Export", ImVec2(110, 0)))
            {
                // Asked for here, done in render() one level up — see s_startRequest.
                s_startRequest = true;
                ImGui::CloseCurrentPopup();
            }
            if (!canExport) ImGui::EndDisabled();
            ImGui::SameLine();
            if (running) ImGui::BeginDisabled();
            if (ImGui::Button("Close", ImVec2(80, 0)))
                ImGui::CloseCurrentPopup();
            if (running) ImGui::EndDisabled();
            ImGui::EndPopup();
        }
    }

    BuildProgressDialog::render(ctx);

    // What the progress dialog's buttons asked for. Both run outside every
    // popup, for the same reason the Export button does.
    //
    // Only for OUR runs: the Build window is shared with the native game-logic
    // build, and taking the action of a run this panel did not start would turn
    // its "Build Again" into a full project export.
    if (BuildProgressDialog::runKind() == BuildProgressDialog::Kind::Export)
    {
        switch (BuildProgressDialog::takeAction())
        {
        case BuildProgressDialog::Action::Rebuild:     s_startRequest    = true; break;
        case BuildProgressDialog::Action::BackToSetup: s_showExportModal = true; break;
        case BuildProgressDialog::Action::None:                                  break;
        }
    }

    if (s_startRequest && !s_exportRunning.load())
    {
        // The setup in startExport (every scene loaded and serialized, every
        // HorizonCode asset read) runs on this thread and blocks the editor for
        // as long as the project is big. Start it one frame later and put the
        // Build window up first, so the click is answered with "Preparing…"
        // instead of a window that simply stops. Only when the run is going to
        // start: a parked or refused one must not leave this run behind.
        static bool s_announced = false;
        if (!s_announced && currentExportGate(ctx).state == HE::ExportSdk::GateState::Ready)
        {
            s_announced = true;
            Build::begin({ "Setup" });
            Build::stepBegin(0);
            Build::setActivity("Preparing export: reading scenes and assets\xe2\x80\xa6");
            BuildProgressDialog::requestOpen();
        }
        else
        {
            s_announced    = false;
            s_startRequest = false;
            requestStart(ctx);
        }
    }
    pumpWaitingExport(ctx);
#else
	(void)ctx;
#endif // HE_IMGUI_ENABLED
}

// ─── Starting a run ──────────────────────────────────────────────────────────
// Everything from "the user pressed Export" to a worker thread doing the work.
// A function of its own, not the button's body, because two buttons in two
// different windows start a run — Export here and "Build Again" in the progress
// dialog — and because the preparation below reads the project from disk, so a
// rebuild picks up whatever was saved since the last one.
//
// Note the shape: the first half runs on the UI thread (it needs the
// ContentManager and the editor's world) and does block the editor while it
// serializes every scene; only what follows is threaded. That freeze predates
// this dialog and is why the rings only appear once preparation is over.
void startExport(AppContext& ctx)
{
#ifdef HE_IMGUI_ENABLED
            ProjectManager* pm = ctx.projectManager;
            if (!pm || !ctx.contentManager) return;
            // Every export compiles its game from the SDK: one that cannot is
            // refused before a single scene is serialized. The doors decide what
            // to do about a missing toolchain (requestStart parks, the MCP door
            // answers); this is the backstop.
            const HE::ExportSdk::ExportGate gate = currentExportGate(ctx);
            if (!gate.ready())
            {
                failBeforeStart(gate.why);
                return;
            }
            const std::filesystem::path projectRoot =
                std::filesystem::path(pm->currentProject().path).parent_path();
            {
                // HorizonCode → C++ codegen runs for Host exports only (v1: the
                // generated dylib is built with the host toolchain, plan §8.4).
                // Cross-platform targets ship interpreted with an explicit note.
                // iOS compiles the generated C++ into the app itself.
                const bool hcCompile = s_exportCompileHC
                    && (exportPlatformFromName(s_exportPlatform) == ExportPlatform::Host
                        || exportPlatformFromName(s_exportPlatform) == ExportPlatform::iOS);
                if (s_exportCompileHC && !hcCompile)
                    HE_LOG_WARN(Editor, "%s",
                        "Export: HorizonCode compile skipped — target platform != host; "
                        "shipping interpreted.");

                // Resolve the startup scene: the profile's project-relative choice,
                // or the scene currently open in the editor.
                // An application exports with NO scene at all. Without this the
                // scene that happens to be open in the editor would be packed
                // into it and the runtime would refuse to load it in app mode.
                std::string scenePath =
                    pm->currentProject().appProject ? std::string() : ctx.currentScenePath;
                if (!s_exportStartupScene.empty() && !projectRoot.empty())
                    scenePath = (projectRoot / s_exportStartupScene).string();
                std::string sceneName;
                if (!scenePath.empty())
                    sceneName = std::filesystem::path(scenePath).filename().string();

                // Serialize the SAVED startup scene to binary (CBOR) on the main
                // thread — loaded fresh from disk rather than the live editor
                // world, which may hold unsaved or play-mode mutations. A scene
                // that no longer loads (deleted/renamed since the profile was
                // saved) must FAIL the export: shipping a project.hcfg that names
                // a scene that is neither packed nor copied gives a game that
                // cannot boot, reported as success.
                //
                // Placed prefabs are brought up to date with their assets first,
                // the pass the editor runs when it opens a scene: a scene saved
                // before its prefab was last pushed would otherwise ship the old
                // copy — the push only synced the scene that was open.
                auto syncPrefabsForExport = [&](HorizonWorld& w, const std::string& label)
                {
                    SceneSerializer ser;
                    SceneSerializer::PrefabSyncReport rep;
                    ser.syncPrefabInstances(w, *ctx.contentManager, &rep);
                    if (rep.componentsApplied || rep.componentsRemoved ||
                        rep.entitiesCreated || rep.entitiesRemoved)
                        Build::log(0, "Prefab placements in " + label + " brought up to date ("
                                      + std::to_string(rep.componentsApplied + rep.componentsRemoved)
                                      + " component change(s), "
                                      + std::to_string(rep.entitiesCreated + rep.entitiesRemoved)
                                      + " entity change(s)); the scene file itself is unchanged");
                    if (rep.unresolvedAssets)
                        Build::log(1, label + ": " + std::to_string(rep.unresolvedAssets)
                                      + " placed prefab(s) point at an asset that is gone; "
                                      "shipped as they were last saved");
                };
                // Project Settings ▸ General ▸ Cook static entities: each scene carries its cookable set,
                // so the game skips the analysis at load (SceneSerializer::saveToMemory).
                const bool packCookVerdict =
                    ctx.projectManager->currentProject().settings.game.cookStaticEntities;
                // Collected here and logged after Build::begin() below (not at the point each
                // scene is packed): that begin() call clears the log Build::log would otherwise
                // write into, same as every other line from this setup phase (see its :1642 summary).
                std::vector<std::string> cookLogLines;
                if (!packCookVerdict)
                    cookLogLines.push_back(
                        "Cooking: Project Settings » General » Performance » "
                        "\"Cook static entities\" is off — nothing packed as cooked");
                // A scene's cooking in the log: its summary, then one line per entity.
                const auto appendCookLines = [&cookLogLines](const std::string& scene, const HE::CookSummary& s)
                {
                    cookLogLines.push_back(scene + ": " + HE::formatCookSummary(s));
                    for (const std::string& l : s.entityLines)
                        cookLogLines.push_back("  " + l);
                    if (s.entityLinesOmitted)
                        cookLogLines.push_back("  ... and " + std::to_string(s.entityLinesOmitted) + " more entities");
                };
                // Meshes some entity draws with a material of its own: the texture bake
                // leaves them alone (an override material would read its texture through
                // the atlas UVs). Collected from every scene the export serializes.
                std::vector<HE::UUID> overriddenMeshes;
                // A tile landscape's pack is a loose file in the data folder, not an asset of the pak: every scene that names one is
                // pointed at the shipped copy before it is serialized, and the cell proxies are baked here, on the main thread (they
                // load mesh assets). The project's own pack is never touched; the copy is made, and the proxies written into it, by the
                // exporter (ExportSettings::dataFiles). A pack two scenes share is shipped and baked once.
                HE::LandscapeExportPlan landscapePlan;
                const auto shipLandscapePack = [&](HorizonWorld& w, const std::string& label)
                {
                    // The single landscape has no runtime any more: the editor converts a scene to a tile landscape when it is
                    // opened. A scene that was never opened since still holds the old one, and its game would have no ground.
                    if (!w.registry().view<TerrainComponent>().empty())
                        cookLogLines.push_back("Warning: " + label + ": holds a landscape of the old single kind, which the game "
                                               "does not draw. Open the scene in the editor (it is converted to a tile "
                                               "landscape) and save it, then export again.");
                    if (!ctx.contentManager) return;
                    HE::LandscapeExportOptions lo;
                    lo.bakeHlod = s_exportBakeCellHlod;
                    // The far image of the tile landscape. Only
                    // the regions that changed since the last export are painted; the last table lives under Saved/, which is not shipped.
                    lo.bakeFar = s_exportBakeFarLandscape;
                    lo.farBudgetBytes = static_cast<uint64_t>(std::max(16, s_exportFarLandscapeMB)) << 20;
                    lo.farCacheDir = projectRoot / "Saved" / "LandscapeFar";
                    lo.farKeepPainterHash = LandscapeFarBake::groundPainterHash();   // what the editor baked from the material ships as it is
                    // cookLogLines, not Build::log: Build::begin() below would clear it.
                    HE::prepareLandscapePacksForExport(w, projectRoot, *ctx.contentManager, lo, landscapePlan,
                        [&](int level, const std::string& text) { cookLogLines.push_back((level ? "Warning: " : "") + label + ": " + text); });
                };
                std::vector<uint8_t> sceneBinary;
                bool sceneOk = true;
                if (!scenePath.empty())
                {
                    HorizonWorld sceneWorld;
                    SceneSerializer ser;
                    if (ser.load(sceneWorld, scenePath, SerializeFormat::JSON))
                    {
                        syncPrefabsForExport(sceneWorld, sceneName);
                        HE::collectMeshesWithMaterialOverrides(sceneWorld, overriddenMeshes);
                        shipLandscapePack(sceneWorld, sceneName);
                        HE::CookSummary cookSummary;
                        ser.saveToMemory(sceneWorld, sceneBinary, packCookVerdict,
                                         packCookVerdict ? &cookSummary : nullptr);
                        if (packCookVerdict)
                            appendCookLines(sceneName + " (startup)", cookSummary);
                    }
                    else
                        sceneOk = false;
                }

                // Serialize EVERY project scene (incl. the startup one, so the
                // game can transition back to it): packed under path-derived
                // UUIDs + listed in the packed scene index, they make
                // scene.load("<path>") and scene.available() work in the shipped
                // game. A scene that fails to load is skipped with a note rather
                // than failing the whole export — only the STARTUP scene is
                // boot-critical.
                std::vector<std::pair<std::string, std::vector<uint8_t>>> extraScenes;
                std::string startupRel;   // the startup scene's path as extraScenes spells it
                std::vector<HE::hccg::ClassSource> hcSources;   // codegen inputs (hcCompile)
                {
                    std::error_code ec2;
                    std::filesystem::recursive_directory_iterator sit(
                        projectRoot, std::filesystem::directory_options::skip_permission_denied, ec2);
                    const std::filesystem::recursive_directory_iterator send;
                    while (!ec2 && sit != send)
                    {
                        const bool regular = sit->is_regular_file(ec2);
                        if (!ec2 && regular && sit->path().extension() == ".hescene")
                        {
                            HorizonWorld w2;
                            SceneSerializer ser2;
                            std::vector<uint8_t> bytes;
                            const std::string rel =
                                sit->path().lexically_relative(projectRoot).generic_string();
                            const bool loaded = ser2.load(w2, sit->path(), SerializeFormat::JSON);
                            if (loaded) syncPrefabsForExport(w2, rel);
                            if (loaded) HE::collectMeshesWithMaterialOverrides(w2, overriddenMeshes);
                            if (loaded) shipLandscapePack(w2, rel);
                            HE::CookSummary cookSummary;
                            if (loaded && ser2.saveToMemory(w2, bytes, packCookVerdict,
                                                             packCookVerdict ? &cookSummary : nullptr))
                            {
                                // The startup scene is one of these files too and already logged above.
                                std::error_code eqEc;
                                const bool isStartup = !scenePath.empty()
                                    && std::filesystem::equivalent(sit->path(), scenePath, eqEc);
                                if (isStartup) startupRel = rel;
                                if (packCookVerdict && !isStartup)
                                    appendCookLines(rel, cookSummary);
                                // Level script → codegen source, keyed by the scene's
                                // pak UUID (the same key the runtime derives, §9.1).
                                if (hcCompile)
                                    if (const std::string ls = w2.levelScriptJson(); !ls.empty())
                                    {
                                        HE::hccg::ClassSource src;
                                        src.key   = levelScriptKeyForUuid(sceneUuidForPath(rel));
                                        src.label = rel + " (level script)";
                                        if (HorizonCode::fromJson(ls, src.graph))
                                            hcSources.push_back(std::move(src));
                                    }
                                extraScenes.emplace_back(rel, std::move(bytes));
                            }
                            else
                                HE_LOG_WARN(Editor, "%s",
                                    ("Export: skipping unreadable scene " + sit->path().string()).c_str());
                        }
                        ec2.clear();
                        sit.increment(ec2);
                    }
                }

                // Entities that only exist at run time come from HorizonCode classes
                // (entity.spawnClass): their component body is the template, and a mesh
                // override in it is as good as one in a scene. Placed prefabs need no
                // such pass, they are plain entities in the scenes scanned above.
                for (const auto& c : HcEditorUtil::listAssets(ctx.contentManager,
                                                              HE::AssetType::HorizonCodeClass))
                {
                    const HE::UUID classId = ctx.contentManager->loadAsset(c.path);
                    const HorizonCodeClassAsset* cls = ctx.contentManager->getHorizonCodeClass(classId);
                    if (!cls) continue;
                    const std::vector<uint8_t> body = EntityHost::inheritedComponents(*ctx.contentManager, *cls);
                    if (body.empty()) continue;
                    HorizonWorld classWorld;
                    SceneSerializer classSer;
                    if (classSer.instantiatePrefab(classWorld, body) != entt::null)
                        HE::collectMeshesWithMaterialOverrides(classWorld, overriddenMeshes);
                }

                // App-wide GameInstance graph (project GameInstance.hcode). Packed
                // into the hpak so the shipped game runs OnInit + the app lifecycle
                // (and whatever UI it creates). Read from the project root — the
                // same file the editor edits via the Game Instance tab.
                std::string gameInstanceJson;
                {
                    const std::filesystem::path giPath =
                        std::filesystem::path(ctx.projectManager->currentProject().path).parent_path()
                        / "GameInstance.hcode";
                    std::ifstream gif(giPath, std::ios::binary);
                    if (gif)
                        gameInstanceJson.assign(std::istreambuf_iterator<char>(gif),
                                                std::istreambuf_iterator<char>());
                }

                // Remaining codegen sources: every HC class + widget asset (keyed
                // by the content-relative path Create Object/Widget nodes store)
                // and the GameInstance graph. Collected on the main thread (they
                // need the ContentManager); generation + the C++ build run on
                // the export worker below.
                if (hcCompile)
                {
                    // listAssets reads ContentManager's file index, which is as
                    // fresh as the last content refresh. A class written since
                    // would ship uncompiled, so the export walks the trees anew.
                    if (ctx.contentManager) ctx.contentManager->noteContentChanged();
                    auto collectAssets = [&](HE::AssetType type)
                    {
                        for (const auto& c : HcEditorUtil::listAssets(ctx.contentManager, type))
                        {
                            const HE::UUID id = ctx.contentManager->loadAsset(c.path);
                            std::string json;
                            std::string baseClass;
                            if (type == HE::AssetType::HorizonCodeClass)
                            {
                                if (const auto* a = ctx.contentManager->getHorizonCodeClass(id))
                                {
                                    json      = a->graphJson;
                                    baseClass = a->baseClass;
                                }
                            }
                            else if (const auto* w = ctx.contentManager->getWidget(id))
                                json = w->graphJson;
                            // No logic → nothing to compile. A CLASS is the
                            // exception: an empty one may still be somebody's
                            // base class, and dropping it here would take every
                            // class below it down with it (a C++ base has to
                            // exist even when it does nothing).
                            if (json.empty() && type != HE::AssetType::HorizonCodeClass) continue;
                            HE::hccg::ClassSource src;
                            src.key       = c.path;
                            src.label     = c.path;
                            if (type == HE::AssetType::HorizonCodeClass)
                            {
                                // This class's OWN level, not the flattened
                                // chain: the generator emits the inheritance as
                                // C++ inheritance (C_Goblin : public C_Enemy),
                                // so what it inherits is compiled once, in the
                                // base's class — handing in the flattened graph
                                // would emit every inherited member twice.
                                HorizonCode::ResolvedClass rc =
                                    HorizonCode::resolveClassAsset(*ctx.contentManager, c.path);
                                if (!rc.ok || rc.levels.empty()) continue;
                                src.graph     = std::move(rc.levels.back());
                                src.baseClass = rc.engineBase;
                                src.chain     = std::move(rc.chain);
                                hcSources.push_back(std::move(src));
                                continue;
                            }
                            src.baseClass = baseClass;
                            if (HorizonCode::fromJson(json, src.graph))
                                hcSources.push_back(std::move(src));
                        }
                    };
                    collectAssets(HE::AssetType::HorizonCodeClass);
                    collectAssets(HE::AssetType::Widget);

                    // Animator sync graphs. Keyed by the asset's own path, which
                    // is exactly what AnimatorHost::bind looks up in
                    // compiledClasses() — miss this loop and every sync graph
                    // ships interpreted while the editor happily compiled it,
                    // which is the shape the GameInstance bug had.
                    for (const auto& c : HcEditorUtil::listAssets(ctx.contentManager,
                                                                  HE::AssetType::AnimatorStateMachine))
                    {
                        const HE::UUID id = ctx.contentManager->loadAsset(c.path);
                        const auto* a = ctx.contentManager->getAnimatorStateMachine(id);
                        if (!a || a->syncGraphJson.empty()) continue;   // no logic, nothing to compile
                        HE::hccg::ClassSource src;
                        src.key   = c.path;
                        src.label = c.path;
                        if (HorizonCode::fromJson(a->syncGraphJson, src.graph))
                            hcSources.push_back(std::move(src));
                    }
                    if (!gameInstanceJson.empty())
                    {
                        HE::hccg::ClassSource src;
                        src.key   = kGameInstanceEntry;
                        src.label = "GameInstance.hcode";
                        if (HorizonCode::fromJson(gameInstanceJson, src.graph))
                            hcSources.push_back(std::move(src));
                    }
                }

                // Resolve the target platform: a COMPLETE runtime bundle (found
                // via findRuntimeBundle, which also handles running the editor
                // from a build tree) + per-platform output sub-folder. An export
                // without a game executable is just data — fail up front.
                const ExportPlatform platform = exportPlatformFromName(s_exportPlatform);
                std::filesystem::path effOutDir = s_exportOutputDir;
                if (platform != ExportPlatform::Host)
                    effOutDir /= exportPlatformName(platform);
                const std::filesystem::path base =
                    SDL_GetBasePath() ? std::filesystem::path(SDL_GetBasePath())
                                      : std::filesystem::path{};
                // Which of the three runtimes this project ships with (A3b). The
                // wish comes from what the project IS; what is on disk decides
                // what it gets, and a fallback to Game is reported below rather
                // than silently swallowed — the difference is ~20 MB and whether
                // the export needs a GPU, so nobody may find out by accident.
                const bool projAppMode = ctx.projectManager &&
                                         ctx.projectManager->currentProject().appProject;
                const bool projAdvanced = !ctx.projectManager ||
                                          ctx.projectManager->currentProject().advancedShaderEffects;
                const RuntimeFlavor wantFlavor = runtimeFlavorFor(projAppMode, projAdvanced);
                RuntimeFlavor gotFlavor = wantFlavor;
                // iOS needs no prebuilt runtime: the app is compiled from the iOS SDK.
                const std::filesystem::path runtimeDir = platform == ExportPlatform::iOS
                    ? gate.sdk.root
                    : findRuntimeBundle(base, platform, wantFlavor, &gotFlavor);

                // ── The run's shape is known now: build the step list and show it.
                //
                // Setup is already over by the time anyone sees it — the work above
                // runs on the UI thread — but it is where a scene that will not
                // load or a missing runtime is reported, so it is a step and not a
                // footnote. The rings are listed in the order the worker runs them,
                // because Build::stepBegin closes the ones before it and a ring
                // further up that filled last would read as a step out of turn.
                // Build game comes first and every run has it: the game is
                // compiled from the SDK with a configuration planned before the
                // pack (topic 222 step 6), so the longest build of the export
                // fails before anything is packed. Build C++ and Build HorizonCode
                // only exist when something is actually compiled: an export with no
                // HorizonCode to translate would otherwise show a ring that turns
                // green without ever having done anything. Clean up stays last
                // and also installs the built game over the runtime's executable.
                const bool hasBuild = hcCompile && !hcSources.empty();
                // A C++ project's own classes; iOS compiles them into the app (below).
                const bool hasCpp = platform != ExportPlatform::iOS && GameLogicBuildPanel::available(ctx);
                std::vector<std::string> stepNames{ "Setup", "Build game" };
                if (hasCpp) stepNames.emplace_back("Build C++");
                if (hasBuild) stepNames.emplace_back("Build HorizonCode");
                // Cook is its own step in front of Package: what the export decided to cook
                // (static entities per scene, the texture format) is reported there, not as
                // a line among Setup's. The per-asset cooking itself runs inside the pack
                // and is listed in the Package log.
                stepNames.emplace_back("Cook");
                stepNames.emplace_back("Package");
                stepNames.emplace_back("Clean up");
                const int stepSetup   = 0;
                const int stepSdkGame = 1;
                const int stepCpp     = hasCpp ? 2 : -1;
                const int stepBuild   = hasBuild ? 2 + hasCpp : -1;
                const int stepCook    = 2 + hasCpp + hasBuild;
                const int stepPackage = stepCook + 1;
                const int stepCleanup = stepPackage + 1;
                const HE::ExportSdk::GameSdk gameSdk = gate.sdk;
                const std::string sdkProfile = gate.profile;
                // Part of the build cache key: another cmake or compiler gets a fresh tree.
                const std::string sdkToolchain = ctx.toolchainProbe
                    ? "cmake " + ctx.toolchainProbe->cmakeVersion + ", " + ctx.toolchainProbe->compilerId
                    : std::string();
                // Compiled HorizonCode links the engine the game ships with: the
                // SDK's lib set the game is compiled from, never another library.
                const HE::hccg::SdkInfo hcSdk = HE::ExportSdk::codegenSdkFor(gameSdk);

                Build::begin(stepNames);
                Build::stepBegin(stepSetup);
                Build::log(0, std::to_string(extraScenes.size()) + " scene(s) serialized"
                              + (hasBuild ? ", " + std::to_string(hcSources.size())
                                            + " HorizonCode graph(s) collected"
                                          : std::string()));
                if (!hasCpp && pm && pm->currentProject().scriptLanguage == ProjectScriptLanguage::Cpp &&
                    platform != ExportPlatform::iOS)
                    Build::log(1, "This C++ project has no Source/CMakeLists.txt: the game ships without C++ classes");
                BuildProgressDialog::requestOpen();

                if (!sceneOk)
                {
                    const std::string m = "Error: startup scene could not be loaded: " + scenePath;
                    Build::log(2, m);
                    Build::finish(false, m);
                }
                else if (runtimeDir.empty())
                {
                    const std::string m = platform == ExportPlatform::Host
                        ? std::string("Error: no game runtime found — build the HorizonGame "
                                      "target, then export again.")
                        : "Error: no " + s_exportPlatform + " runtime bundle at "
                          + resolveRuntimeDir(base, platform, wantFlavor)
                                .lexically_normal().string()
                          + " — build the game runtime on " + s_exportPlatform
                          + " and place it there.";
                    Build::log(2, m);
                    Build::finish(false, m);
                }
                else
                {
                Build::log(0, std::string("Runtime: ") + runtimeFlavorName(gotFlavor)
                              + " (" + runtimeDir.lexically_normal().string() + ")");
                if (gotFlavor != wantFlavor)
                    Build::log(1, std::string("No ") + runtimeFlavorName(wantFlavor)
                                  + " runtime here — shipping the full game runtime instead. "
                                    "It runs, it is just larger; run "
                                    "scripts/build_runtimes.py to build the app runtimes.");
                ExportSettings es;
                es.compress         = s_exportCompress;
                es.encrypt          = s_exportEncrypt;
                es.enableModSupport = s_exportModSupport;
                es.excludePatterns  = parseExcludeLines(s_exportExcludes.c_str());
                es.onlyReferenced   = s_exportOnlyReferenced;
                es.bakeMeshTextures = s_exportBakeMeshTextures;
                es.bakeSkipMeshes   = overriddenMeshes;
                for (const HE::LandscapeExportPack& lp : landscapePlan.packs)
                {
                    ExportSettings::DataFile df;
                    df.source = lp.source;
                    df.dest = lp.dest;
                    df.afterCopy = [lp](const std::filesystem::path& copied, std::string& error)
                    {
                        return HE::finishExportedPack(lp, copied, &error);
                    };
                    es.dataFiles.push_back(std::move(df));
                }
                es.alwaysIncludePatterns = parseExcludeLines(s_exportIncludes.c_str());
                es.onNotice = [](const std::string& msg) { Build::log(0, msg); };
                es.incremental      = s_exportIncremental;
                // The project's default SaveGameTemplate rides into project.hcfg
                // so save.create() in the shipped game finds the same schema.
                if (ctx.projectManager)
                {
                    es.defaultSaveTemplate = ctx.projectManager->currentProject().defaultSaveTemplate;
                    // What the application looks like travels with it — without
                    // these two a shipped app boots on the built-in default and
                    // the theme the author picked is simply not there.
                    es.theme     = ctx.projectManager->currentProject().theme;
                    es.themeMode = ctx.projectManager->currentProject().themeMode;
                    // What KIND of thing is being exported. The runtime reads
                    // both out of project.hcfg: appProject decides whether it
                    // builds a world and draws on events, advancedShaderEffects
                    // whether material graphs can appear at all.
                    es.appProject            = ctx.projectManager->currentProject().appProject;
                    // The hotkeys are a game's: an application never ships them.
                    es.devTools              = s_exportDevTools && !es.appProject;
                    es.advancedShaderEffects = ctx.projectManager->currentProject().advancedShaderEffects;
                    es.allowFiles     = ctx.projectManager->currentProject().allowFiles;
                    es.allowProcesses = ctx.projectManager->currentProject().allowProcesses;
                    es.allowNetwork   = ctx.projectManager->currentProject().allowNetwork;
                    es.fontScripts    = ctx.projectManager->currentProject().fontScripts;
                    es.fontWeightBold = ctx.projectManager->currentProject().fontWeightBold;
                    // The collision matrix, so the shipped build's physics
                    // separates the same channels the preview did.
                    es.collisionLayers = ctx.projectManager->currentProject().collisionLayers;
                    // And the mixer buses, so a source's Bus field finds its
                    // bus in the shipped game as it does in the editor.
                    es.audioBuses      = ctx.projectManager->currentProject().audioBuses;
                    // What the application is to the system it lands on: the
                    // icon is generated at export time from these three.
                    es.appIconName  = ctx.projectManager->currentProject().appIconName;
                    es.appIconColor = ctx.projectManager->currentProject().appIconColor;
                    // The project's own picture, resolved to an absolute path
                    // here — the exporter knows no project root. Same for the
                    // splash: the picture travels, the switch and subtitle ride
                    // in the settings file copied below.
                    es.appIconFile  = AppMetadataRows::resolveProjectFile(
                        ctx, ctx.projectManager->currentProject().appIconFile);
                    if (ctx.projectManager->currentProject().settings.game.splashEnabled)
                        es.splashImageFile = AppMetadataRows::resolveProjectFile(
                            ctx, ctx.projectManager->currentProject().settings.game.splashImage);
                    es.bundleId     = ctx.projectManager->currentProject().bundleId;
                    es.appVersion   = ctx.projectManager->currentProject().appVersion;
                    es.documentTypes = ctx.projectManager->currentProject().documentTypes;
                    // What the game calls itself to a player (Project Settings ▸
                    // Game ▸ Title): the bundle's display name. Empty = the
                    // project name, as every export before it.
                    es.displayName  = ctx.projectManager->currentProject().settings.game.title;
                    // And the settings file itself, verbatim, next to
                    // project.hcfg — the shadows, physics rate and title the
                    // packaged game reads. The exporter copies what is on disk,
                    // which is what the panel wrote: it saves on every edit.
                    es.projectSettingsFile =
                        HE::projectSettingsPath(ctx.projectManager->projectRoot());
                }
                es.appBundle        = s_exportAppBundle && exportAppBundleApplicable(s_exportPlatform);
                // Which icon container the output gets. Host resolves to what
                // this editor is running on, so the exporter never has to guess.
                es.iconPlatform     = exportPlatformFromName(s_exportPlatform);
                // Texture-compression cook target, chosen automatically from the
                // export target's GPU family (all encoding happens at pack time —
                // the shipped game only uploads the resulting blocks). Values are
                // HE::TextureFormat: 1 ASTC_4x4, 2 BC7, 3 BC3.
                //   • Apple target (Host/macOS on a Mac) → ASTC for Metal, BUT BC3
                //     when this editor runs the OpenGL backend, since macOS GL 4.1
                //     samples S3TC and neither ASTC nor BC7. A single pak can't
                //     serve both Metal (ASTC) and GL (BC3) on Apple Silicon; the
                //     active backend decides which one ships.
                //   • Windows/Linux desktop → BC7 (D3D11/D3D12/Vulkan and GL 4.6
                //     all sample it; best RGBA quality).
                // A format the target can't encode/sample degrades to RGBA8 in the
                // cook, and the runtime skips a format its GPU can't sample.
                // "None" is the one override the profile offers: RGBA8 with
                // baked mips, whatever the target. Everything else is Auto.
                uint8_t texComp;
                if (s_exportTextureFormat == "None")
                    texComp = static_cast<uint8_t>(0);       // RGBA8 — no block compression
                else if (s_exportPlatform == "iOS")
                    texComp = static_cast<uint8_t>(1);       // ASTC_4x4 — every iOS GPU
                else if (exportAppBundleApplicable(s_exportPlatform))
                    texComp = (ctx.backend == HE::RendererBackend::OpenGL)
                                  ? static_cast<uint8_t>(3)  // BC3 — macOS GL
                                  : static_cast<uint8_t>(1); // ASTC_4x4 — Metal
                else
                    texComp = static_cast<uint8_t>(2);       // BC7 — desktop D3D/Vulkan/GL
                es.textureCompression = texComp;
                es.textureQuality     = static_cast<uint8_t>(std::clamp(s_exportTextureQuality, 0, 2));
                es.cookTextureArrays  = s_exportTextureArrays;
                // The settings the game boots with, shipped as a config.json next
                // to its data. Built HERE, on the UI thread — it reads the editor's
                // live configuration, which the export worker must not touch — and
                // (the window and backend are the project's, not remembered here).
                es.gameConfigJson   = buildGameConfigJson(ctx);
                es.gameRuntimeDir   = runtimeDir;
                es.startupScenePath = startupRel;
                // iOS: the app compiled below (compileGameFromSdk) goes into
                // es.iosRuntimeApp there; the exporter fills and signs it.
                const bool iosTarget = platform == ExportPlatform::iOS;
                if (iosTarget) es.gameRuntimeDir.clear();
                // A C++ project's Source/: iOS loads no GameLogic library, so its
                // .cpp files are compiled into the app.
                HE::ExportSdk::IosGameSources iosGame;
                if (iosTarget)
                {
                    const std::filesystem::path src = projectRoot / "Source";
                    std::error_code srcEc;
                    for (auto it = std::filesystem::recursive_directory_iterator(src, srcEc);
                         !srcEc && it != std::filesystem::recursive_directory_iterator(); it.increment(srcEc))
                        if (it->path().extension() == ".cpp") iosGame.sources.push_back(it->path());
                    if (!iosGame.sources.empty()) iosGame.includeDirs.push_back(src);
                }
                // Engine-wide default content (primitive meshes, default materials)
                // ships INSIDE the pak under "Engine/…": it lives next to the editor,
                // not in the project, so without this the shipped game resolves no
                // built-in asset at all and every default primitive renders as the
                // renderers' fallback cube.
                es.engineContentDir = ctx.contentManager->engineContentRoot();
                // …and what the editor fetched from the EngineContent server, which
                // the resolver reads after the shipped defaults (the landscape
                // texture arrays live nowhere else since Thema 177). Only what this
                // machine has downloaded can ship: an "Engine/" ref to a file that
                // was never fetched still packs as a null, now with a warning below.
                es.engineContentCacheDir = GlobalState::engineContentCacheDir();
                // Ship the whole Python payload — interpreter, stdlib and the
                // HorizonPython backend plugin — only for Python-language
                // projects. A non-Python game never starts an interpreter, and
                // since the backend stopped being linked into HorizonScene there
                // is nothing left forcing libpython into the build: leaving it
                // all out saves 15-30 MB depending on the platform.
                es.bundlePython =
                    ctx.projectManager &&
                    ctx.projectManager->currentProject().scriptLanguage == ProjectScriptLanguage::Python;
                // Precompile node-graph material shaders into the pak for the
                // selected backends (0 → runtime cross-compiles as before).
                es.shaderBackends        = effectiveShaderBackends(ctx);
                es.compileShaderVariants = &CompileMaterialShaderVariants;
                // Same bitmask + toggle UI as materials — particles only ever bake
                // OpenGL/Metal variants (see CompileParticleShaderVariants), so
                // selecting D3D/Vulkan here has no effect on particles.
                es.compileParticleShaderVariants = &CompileParticleShaderVariants;
                // Worker → UI: the packer's per-file counter fills the Package
                // ring, and the file itself is the activity line under the log.
                es.progress = [](int done, int total, const std::string& current)
                {
                    Build::stepProgress(done, total);
                    if (!current.empty()) Build::setActivity(current);
                };
                // …and the exporter's phases decide which ring that is. Packing
                // and shipping the runtime are Package; writing the config and
                // finishing (or codesigning) the bundle are Clean up. Both are
                // real work — an ad-hoc codesign of an .app takes seconds — which
                // is why they are two rings and not one that sits at 100 %.
                // The Package ring's log: every asset that went into the pak, in pack
                // order, with "reused" for the ones carried over from the previous
                // pak. The counter alone says how many; this says which — and is the
                // answer to "why is my asset not in the build".
                es.onAsset = [](const std::string& relPath, bool reused)
                {
                    Build::log(0, (reused ? "reused  " : "packed  ") + relPath);
                };
                // The Cook ring's log: one line per asset, in the order the cook pass took them.
                es.onCook = [](const std::string& line) { Build::log(0, line); };
                // What the pack had to leave out (a reference to a file no root
                // has, a UUID two assets share): the game would otherwise just
                // draw a fallback with no explanation anywhere.
                es.onWarning = [](const std::string& msg)
                {
                    Build::log(1, msg);
                };
                static const char* const kTextureFormatNames[] = { "RGBA8 (no block compression)", "ASTC 4x4", "BC7", "BC3" };
                const std::string textureLine = std::string("Textures: ")
                    + kTextureFormatNames[std::min<size_t>(es.textureCompression, 3)];
                es.onStage = [stepCook, stepPackage, stepCleanup, cookLogLines, textureLine](const char* what)
                {
                    const std::string s = what;
                    if (s == "cook")
                    {
                        Build::stepBegin(stepCook);
                        for (const std::string& line : cookLogLines)
                            Build::log(0, line);
                        Build::log(0, textureLine);
                        Build::setActivity("Cooking assets\xe2\x80\xa6");
                    }
                    else if (s == "pack")
                    {
                        Build::stepBegin(stepPackage);
                        Build::setActivity("Packing assets\xe2\x80\xa6");
                    }
                    else if (s == "binaries")
                    {
                        Build::setActivity("Copying the game runtime\xe2\x80\xa6");
                    }
                    else if (s == "config")
                    {
                        Build::stepBegin(stepCleanup);
                        Build::stepProgress(-1.0f);   // no measure — spin, don't guess
                        Build::setActivity("Writing project.hcfg\xe2\x80\xa6");
                    }
                    else if (s == "bundle")
                    {
                        Build::setActivity("Finishing the app bundle\xe2\x80\xa6");
                    }
                };

                const std::string projName = pm ? pm->currentProject().name : "Game";
                const std::string projectFile = pm ? pm->currentProject().path : std::string();
                const std::string contentDir = ctx.contentManager->contentRoot();
                const std::string outDir     = effOutDir.string();
                const bool hostTarget        = platform == ExportPlatform::Host;
                // The previous SDK-built game has its key compiled in, so an
                // incremental pack can only reuse it from the header it was built
                // from; without this every encrypted entry is packed again.
                if (es.encrypt && es.incremental)
                    es.previousBuildConfigHeader = sdkGameWorkDir(projName, sdkProfile) / "HEGameBuildConfig.h";

                s_exportRunning.store(true);
                if (s_exportThread.joinable()) s_exportThread.join(); // defensive; reaped above
                s_exportThread = std::thread([es, contentDir, projName, sceneName,
                                              outDir, sceneBinary, extraScenes,
                                              gameInstanceJson, hcCompile, hcSources,
                                              stepBuild, stepPackage, stepCleanup, hostTarget,
                                              stepSdkGame, stepCpp, projectFile, gameSdk, sdkToolchain,
                                              hcSdk, gotFlavor, iosTarget, iosGame]() mutable
                {
                    // An exception escaping a std::thread is std::terminate — and
                    // exportProject touches the filesystem (unreadable dirs,
                    // disk-full) and allocates compression buffers (bad_alloc).
                    std::string msg;
                    try
                    {
                        ExportSettings esEff = es;

                        // ── The game, compiled from the engine SDK, first. What
                        // it carries compiled in (pak key, startup scene UUID,
                        // layout) is planned here and pinned into esEff, so the
                        // pack below writes exactly that. HorizonCode counts as
                        // compiled when it is meant to be: should its build fall
                        // back, the game says so at start instead of trusting it.
                        Build::stepBegin(stepSdkGame);
                        const ExportPlan plan = ProjectExporter::planExport(
                            projName, sceneName, std::filesystem::path(outDir), esEff,
                            !sceneBinary.empty(), hcCompile && !hcSources.empty());
                        if (!plan.success)
                        {
                            Build::stepFailed(stepSdkGame);
                            throw std::runtime_error(plan.errorMessage);
                        }
                        // iOS compiles its game after HorizonCode below: the
                        // generated C++ goes into the app.
                        SdkGameResult game;
                        if (!iosTarget)
                        {
                            game = compileGameFromSdk(
                                plan.config, es.projectSettingsFile, gameSdk, sdkToolchain, projName, stepSdkGame);
                            if (!game.ok) throw std::runtime_error(game.text);
                        }
                        if (stepCpp >= 0)
                        {
                            Build::stepBegin(stepCpp);
                            const SdkGameResult cpp =
                                compileGameLogicFromSdk(projectFile, gameSdk, sdkToolchain, projName, stepCpp);
                            if (!cpp.ok) throw std::runtime_error(cpp.text);
                            esEff.gameLogicLib = cpp.artifact;
                        }

                        // ── HorizonCode → C++ (plan §8.1): generate + build the
                        // classes dylib BEFORE packing, so the exporter can ship
                        // it and the result line can report the outcome. Any
                        // failure here falls back to the interpreter loudly —
                        // the export itself never fails because of codegen
                        // (graphs are packed regardless).
                        std::string hcMsg;
                        std::string hcFatal;   // Stop mode: why the export must not proceed
                        if (hcCompile && !hcSources.empty())
                        {
                            Build::stepBegin(stepBuild);
                            HE::hccg::Options opt;
                            opt.engineVersion = HE_VERSION_STRING;
                            opt.onFailure = s_exportHcStop ? HE::hccg::OnFailure::Stop
                                                           : HE::hccg::OnFailure::Interpret;
                            // Translating and compiling share the Build ring, so
                            // they share its 0..1: translation fills the first
                            // 40 %, the toolchain the rest. Two halves of one bar
                            // rather than a ring that reaches full and restarts.
                            opt.onClass = [](const std::string& label, size_t idx, size_t count)
                            {
                                if (count)
                                    Build::stepProgress(0.4f * static_cast<float>(idx + 1)
                                                             / static_cast<float>(count));
                                Build::setActivity("Translating " + label);
                                Build::log(0, "[" + std::to_string(idx + 1) + "/" +
                                              std::to_string(count) + "] Translating " + label);
                            };
                            const auto gen = HE::hccg::generate(hcSources, opt);
                            for (const auto& w : gen.warnings)
                            {
                                Build::log(1, "warning: " + w);
                                HE_LOG_WARN(Editor, "%s",
                                    ("HorizonCode codegen: " + w).c_str());
                            }
                            for (const auto& fb : gen.fallbacks)
                            {
                                const std::string where =
                                    fb.node ? " (node " + std::to_string(fb.node) + ")" : std::string();
                                Build::log(1, (s_exportHcStop ? "ERROR " : "INTERPRETED ") +
                                                fb.key + " — " + fb.reason + where);
                                if (s_exportHcStop)
                                    HE_LOG_ERROR(Editor, "%s",
                                        ("HorizonCode codegen: '" + fb.key +
                                         "' cannot be compiled — " + fb.reason).c_str());
                                else
                                    HE_LOG_WARN(Editor, "%s",
                                        ("HorizonCode codegen: '" + fb.key +
                                         "' ships interpreted — " + fb.reason).c_str());
                            }
                            // Stop mode: the graphs are the build's problem. Say
                            // which ones and stop before the toolchain runs —
                            // there is nothing to salvage, the point of the mode
                            // is that nothing falls back.
                            if (s_exportHcStop && !gen.fallbacks.empty())
                            {
                                hcFatal = std::to_string(gen.fallbacks.size()) +
                                    " HorizonCode graph(s) could not be compiled — "
                                    "fix them, or switch to \"Interpret on failure\".";
                                for (const auto& fb : gen.fallbacks)
                                    hcFatal += "\n  " + fb.key + ": " + fb.reason;
                            }
                            Build::log(0, std::to_string(hcSources.size() - gen.fallbacks.size()) +
                                            " class(es) translated, " +
                                            std::to_string(gen.fallbacks.size()) +
                                            " interpreted, " + std::to_string(gen.files.size()) +
                                            " file(s) generated");

                            const std::filesystem::path genDir =
                                std::filesystem::path(outDir) / "_hcgen";
                            std::error_code hcEc;
                            std::filesystem::create_directories(genDir, hcEc);
                            auto writeIfChanged = [](const std::filesystem::path& p,
                                                     const std::string& contents)
                            {
                                if (std::ifstream in(p, std::ios::binary); in)
                                {
                                    std::stringstream ss;
                                    ss << in.rdbuf();
                                    if (ss.str() == contents) return true;
                                }
                                std::ofstream f(p, std::ios::binary | std::ios::trunc);
                                if (!f) return false;
                                f << contents;
                                return (bool)f;
                            };
                            bool wroteAll = !hcEc;
                            std::vector<std::string> cppFiles;
                            for (const auto& file : gen.files)
                            {
                                if (file.name.size() > 4 &&
                                    file.name.compare(file.name.size() - 4, 4, ".cpp") == 0)
                                    cppFiles.push_back(file.name);
                                wroteAll &= writeIfChanged(genDir / file.name, file.contents);
                            }
                            wroteAll &= writeIfChanged(genDir / "CMakeLists.txt",
                                HE::hccg::generateCMakeLists(opt, cppFiles));

                            const int total    = (int)hcSources.size();
                            const int fellBack = (int)gen.fallbacks.size();
                            std::string buildLine;
                            // Whether a library came out of this at all. Without
                            // one NOTHING ships compiled, however many classes
                            // translated — which is what the warning band has to
                            // say instead of "1 of 16".
                            bool hcLibBuilt = false;
                            if (!hcFatal.empty())
                            {
                                Build::log(2, hcFatal);
                                Build::stepFailed(stepBuild);
                            }
                            else if (!gen.ok || !wroteAll)
                            {
                                Build::log(2, "generation failed — shipping interpreted");
                                Build::stepFailed(stepBuild);
                                hcMsg = " — HorizonCode: generation failed, shipped interpreted";
                            }
                            else if (!hcSdk.valid())
                            {
                                // Not reached: a run starts only with an SDK (the gate).
                                const std::string why = "no engine SDK to compile against";
                                Build::log(1, "HorizonCode: " + why + " — shipping interpreted");
                                Build::stepFailed(stepBuild);
                                hcMsg = " — HorizonCode: shipped interpreted (" + why + ")";
                                buildLine = "build: SKIPPED — " + why;
                            }
                            else if (iosTarget)
                            {
                                for (const std::string& f : cppFiles) iosGame.sources.push_back(genDir / f);
                                iosGame.includeDirs.push_back(genDir);
                                hcLibBuilt = true;
                                hcMsg = " \xe2\x80\x94 HorizonCode: " + std::to_string(total - fellBack) +
                                        " compiled into the app";
                                buildLine = "build: compiled into the iOS app";
                            }
                            else
                            {
                                Build::setActivity("Compiling the generated C++\xe2\x80\xa6");
                                Build::stepProgress(0.4f);
                                const auto& sdk = hcSdk;
                                Build::log(0, "Compiling HorizonCode against the engine SDK (" + sdk.profile
                                              + "): " + sdk.packageDir.string());
                                const auto built = HE::hccg::buildDylib(genDir, sdk,
                                    [](const std::string& line)
                                    {
                                        // Severity from the toolchain line itself so
                                        // compiler diagnostics pop in the output view.
                                        const int sev =
                                            line.find("error") != std::string::npos ? 2
                                          : line.find("warning") != std::string::npos ? 1 : 0;
                                        Build::log(sev, line);
                                        // The toolchain's own count, mapped into the
                                        // Build ring's second 60 %.
                                        if (const auto p = toolchainProgress(line))
                                            Build::stepProgress(0.4f + 0.6f * *p);
                                    });
                                if (built.ok)
                                {
                                    hcLibBuilt = true;
                                    esEff.horizonCodeGenLib = built.artifact;
                                    hcMsg = " — HorizonCode: "
                                        + std::to_string(total - fellBack) + " compiled"
                                        + (fellBack ? ", " + std::to_string(fellBack)
                                                      + " interpreted (validation)"
                                                    : std::string());
                                    buildLine = "build: OK (" + built.artifact.filename().string() + ")";
                                    Build::log(0, "Built " + built.artifact.filename().string());
                                }
                                else
                                {
                                    HE_LOG_WARN(Editor, "%s",
                                        ("HorizonCode codegen: " + built.message).c_str());
                                    hcMsg = " — HorizonCode: compile failed, shipped "
                                            "interpreted (" + built.message + ")";
                                    buildLine = "build: FAILED — " + built.message;
                                    Build::log(2, built.message + " — shipping interpreted");
                                    Build::stepFailed(stepBuild);
                                }
                            }

                            // The same verdict, on screen. Stop mode is left
                            // alone: there the export FAILS and hcFatal names
                            // every offending class in the result line, so the
                            // band would only repeat it. This is the Interpret
                            // default, where the export succeeds and the only
                            // trace of a class that did not compile used to be a
                            // log line and hc_report.txt.
                            if (!s_exportHcStop)
                            {
                                const auto interpreted = HcFallbackReport::collect(hcSources, gen);
                                if (!interpreted.empty() || !hcLibBuilt)
                                    Build::setInterpretedClasses(
                                        HcFallbackReport::headline((size_t)total,
                                                                   interpreted.size(),
                                                                   !hcLibBuilt),
                                        interpreted);
                            }

                            // Persist the per-class report beside the generated
                            // sources — the durable answer to "what compiled,
                            // what fell back, and why" (the result line only
                            // carries the counts).
                            {
                                std::string rep = "HorizonCode compile report\n";
                                rep += "==========================\n";
                                rep += "classes: " + std::to_string(total)
                                     + ", compiled: " + std::to_string(total - fellBack)
                                     + ", interpreted: " + std::to_string(fellBack) + "\n";
                                if (!buildLine.empty()) rep += buildLine + "\n";
                                rep += "\n";
                                for (const auto& s : hcSources)
                                {
                                    const auto fb = std::find_if(gen.fallbacks.begin(), gen.fallbacks.end(),
                                        [&](const auto& f) { return f.key == s.key; });
                                    if (fb == gen.fallbacks.end())
                                        rep += "  COMPILED     " + s.key + "\n";
                                    else
                                        rep += "  INTERPRETED  " + s.key + " — " + fb->reason
                                             + (fb->node ? " (node " + std::to_string(fb->node) + ")" : std::string())
                                             + "\n";
                                }
                                if (!gen.warnings.empty())
                                {
                                    rep += "\nwarnings:\n";
                                    for (const auto& w : gen.warnings) rep += "  " + w + "\n";
                                }
                                writeIfChanged(genDir / "hc_report.txt", rep);
                            }
                        }

                        // Stop mode said no: nothing gets packed. The worker's own
                        // failure path reports it and finishes the step list.
                        if (!hcFatal.empty()) throw std::runtime_error(hcFatal);

                        if (iosTarget)
                        {
                            Build::stepBegin(stepSdkGame);
                            game = compileGameFromSdk(plan.config, es.projectSettingsFile, gameSdk,
                                                      sdkToolchain, projName, stepSdkGame, &iosGame);
                            if (!game.ok) throw std::runtime_error(game.text);
                            esEff.iosRuntimeApp = game.artifact.parent_path();
                        }

                        // Package and Clean up are entered by the exporter itself,
                        // through es.onStage — it is the only thing that knows when
                        // packing ends and finishing begins.
                        const auto res = ProjectExporter::exportProject(
                            contentDir, projName, sceneName,
                            std::filesystem::path(outDir), esEff, sceneBinary, extraScenes,
                            gameInstanceJson);
                        if (res.success)
                            // Filed under Package, not under whichever step the exporter
                            // has reached by now (Clean up) — the summary belongs at the
                            // foot of the asset list it totals.
                            Build::log(0, "Packed " + std::to_string(res.assetsPacked) +
                                          " asset(s) (" + std::to_string(res.assetsReused) +
                                          " reused), " + std::to_string(res.binaryFilesCopied) +
                                          " runtime file(s) copied", stepPackage);
                        else
                            Build::log(2, res.errorMessage);
                        // Only a host-target export produces a binary this machine
                        // can run; a Windows build made on a Mac is a file, not a
                        // program, and the dialog's Start Game says so.
                        Build::setLaunchTarget(res.executablePath, hostTarget);
                        msg = res.success
                            ? "OK: " + std::to_string(res.assetsPacked)
                              + " asset(s) packed ("
                              + std::to_string(res.assetsReused) + " reused), "
                              + std::to_string(res.binaryFilesCopied)
                              + " binary file(s) in " + outDir
                            : "Error: " + res.errorMessage;
                        if (res.success && es.appBundle)
                            msg += " — " + projName + ".app bundle";
                        if (res.success && es.encrypt)
                            msg += res.keyEmbedded
                                ? " — key embedded in the game binary"
                                : " — key in project.hcfg (runtime has no key block)";
                        if (res.success && !esEff.gameLogicLib.empty())
                            msg += " \xe2\x80\x94 C++ classes compiled";
                        if (res.success) msg += hcMsg;
                        // Clean up is the exporter's last ring and still running:
                        // the built game goes over the runtime's executable there.
                        if (res.success && !iosTarget)
                        {
                            const SdkGameResult installed = installSdkGame(res, gameSdk, game, stepCleanup, gotFlavor);
                            msg = installed.ok ? msg + installed.text : "Error: " + installed.text;
                        }
                    }
                    catch (const std::exception& e)
                    {
                        msg = std::string("Error: ") + e.what();
                    }
                    catch (...)
                    {
                        msg = "Error: export failed with an unknown error";
                    }
                    const bool ok = msg.rfind("OK:", 0) == 0;
                    Build::log(ok ? 0 : 2, msg);
                    // Reward moment (EditorRewards.h): BuildSucceeded — worker
                    // thread, so never fired here; the UI-thread edge detector
                    // on BuildProgressDialog::outcome() picks it up.
                    Build::finish(ok, msg);
                    s_exportRunning.store(false); // last: UI may join right after
                });
                }
            }
#else
	(void)ctx;
#endif // HE_IMGUI_ENABLED
}

} // namespace ExportDialogPanel
