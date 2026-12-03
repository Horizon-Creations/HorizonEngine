#include "EditorSettingsPanel.h"
#include "HardwarePage.h"        // Preferences » Preview » Hardware (Thema 337)
#include "EditorGraphics.h"   // which rows the project's values lock
#include "EditorApplication.h"           // AppContext, EditorConfig, EditorCamera
#include "ToolSetupDialog.h"             // Tool Status "Fix" opens the setup dialog on that tool's row
#include "GitController.h"               // Source Control page
#include "EditorTheme.h"                 // brand palette (emphasis text, search marker)
#include "GitMissingDialog.h"            // install remedies shared with the startup dialog
#include "GitCloneDialog.h"              // "Clone from GitHub..." beside "Create & push"
#include "GitHubSignIn.h"                // the GitHub account row
#include "EditorWidgets.h"             // Row:: label-above widgets + wrapped hint()
#include "EditorHelp.h"                // "Preferences/<label>" scope for the tooltips
#include "EditorInput.h"               // pointer-device grammar (Auto/Mouse/Trackpad)
#include "ShortcutsPage.h"             // the Shortcuts page (its own module: headless-testable)
#include "ProjectSettingsPanel.h"       // Source Control: "where the repository went"
#include "QuickSettingsFavorites.h"    // isFavorite, without a string per row
#include "McpClientSetup.h"            // Remote Control > "Add to Claude" (claude mcp add)
#include "McpBridge.h"                 // Remote Control: the listener's state, Restart
#include "NotificationStore.h"         // a settings write that fails has to say so
#include "EditorRewards.h"             // Feedback > each tone's "Preview"
#include "HeprojRegistration.h"        // Tool Status > File types: the .heproj registration switch
#include <HorizonScene/HcCodegen.h>      // HE::hccg::ToolchainProbe (toolchain readout)
#include <SourceControl/GitHubTokenStore.h>  // kHost: which remote the sign-in covers
#include <SourceControl/GitProbe.h>
#include <SourceControl/RepoStatus.h>
#include "TeamView.h"                    // Team: the team server and the sign-in
#include <Net/RouterProbe.h>
#include <Diagnostics/GlobalState.h>
#include <Types/Enums.h>
#include <SDL3/SDL_filesystem.h>       // SDL_GetBasePath — where he_mcp.py sits at run time
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// Forward declaration — defined in EditorApplication.cpp
std::string getRHIName(HE::RendererBackend backend);

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>   // InputTextWithHint over std::string (layer names)
#endif

namespace EditorSettingsPanel
{

// ─── Preferences tab (Edit > Preferences) ───────────────────────────────────
// Central place for editor settings. Values live in EditorConfig (a reference in
// AppContext) and are persisted to config.json on exit. Changes that need an
// immediate side effect (camera speed, vsync) are applied here on edit; the font
// scale is applied every frame from EditorConfig in render().

// VSync routing: OpenGL toggles the SDL swap interval on the Window, while
// Metal / Vulkan / D3D switch their present mode in the renderer. Call both so
// the toggle takes effect on every backend.
static void ApplyVSync(AppContext& ctx)
{
	// Route through Application::setVSync so the app's vsync state (which the profiler
	// capture saves/restores around F9) stays in sync with this editor toggle — else
	// a capture turns vsync back ON after stopping even though the user had it OFF.
	if (ctx.setVSync) { ctx.setVSync(ctx.vsync); return; }
	if (ctx.window)   ctx.window->SetVSync(ctx.vsync);
	if (ctx.renderer) ctx.renderer->SetVSync(ctx.vsync);
}

// ─── Engine-settings catalog + Quick-Settings favourites ────────────────────
// One catalog of pinnable engine settings. The Preferences pages render it one
// category at a time (with a "pin" toggle per row); Quick Settings renders only
// the pinned rows across all categories. Favourites are a comma-separated list
// of stable keys in EditorConfig::QuickSettingsFavorites (persisted to
// config.json). (Scene environment settings are NOT here — those live on the
// World entity.)

static bool isFavorite(const EditorConfig& cfg, const char* key)
{
	return HE::Ed::favoritesContain(cfg.QuickSettingsFavorites, key ? key : "");
}
static void toggleFavorite(EditorConfig& cfg, const char* key)
{
	std::vector<std::string> keys;
	std::stringstream ss(cfg.QuickSettingsFavorites);
	std::string tok;
	bool had = false;
	while (std::getline(ss, tok, ','))
	{
		if (tok.empty()) continue;
		if (tok == key) { had = true; continue; } // drop it (toggle off)
		keys.push_back(tok);
	}
	if (!had) keys.push_back(key);              // add it (toggle on)
	cfg.QuickSettingsFavorites.clear();
	for (size_t i = 0; i < keys.size(); ++i)
	{
		if (i) cfg.QuickSettingsFavorites += ',';
		cfg.QuickSettingsFavorites += keys[i];
	}
}

// ─── Editor ▸ Panels ─────────────────────────────────────────────────────────
// The config key, in the one file that owns it. Outside the ImGui guard because
// this is a plain value read: whoever draws the variable list asks for the
// setting, not for the page that sets it.
static const char* kHcVariableDisplayKey = "HcVariableDisplay";
static const char* kWidgetRunPreConstructKey = "WidgetRunPreConstruct";

bool widgetRunPreConstruct()
{
	return GlobalState::getInstance().getCustomConfigBool(kWidgetRunPreConstructKey, true);
}

HcVariableStyle hcVariableStyle()
{
	// Compared against 1 rather than cast: an int from config.json is whatever
	// was in the file, and a stray 7 (or a hand-edited string, which
	// getCustomConfigInt already answers with the default) must land on the
	// default look, not on a style that does not exist.
	const int v = GlobalState::getInstance().getCustomConfigInt(kHcVariableDisplayKey, 0);
	return v == 1 ? HcVariableStyle::Compact : HcVariableStyle::Detailed;
}

#ifdef HE_IMGUI_ENABLED

// Label-above-control rows live in EditorWidgets (the Details panel needs the
// same thing); these are the local spellings the catalog below reads with.
namespace {

using EditorWidgets::hint;
namespace Row = EditorWidgets::Row;

// ─── Remote Control ▸ "Add to Claude" ───────────────────────────────────────
// One registration at a time, and its result kept until the next press so the
// page can be closed and reopened without losing what the CLI said.
//
// A detached worker writes `outcome` and then flips `done`; the panel reads
// `outcome` only after seeing `done` true. The release/acquire pair is what
// makes that safe — and the shared_ptr is what makes it safe when the user
// closes Preferences (or quits) while `claude` is still starting up: the state
// outlives whichever of the two lets go of it last.
struct ClaudeJob
{
	std::atomic<bool>               done{false};
	HE::Ed::McpClientSetup::Outcome outcome;
};
std::shared_ptr<ClaudeJob>        s_claudeJob;      // null until the first press
HE::Ed::McpClientSetup::Tools     s_claudeTools;    // the cached probe
bool                              s_claudeProbed = false;

// Sub-controls of an enabled/disabled group read better indented under their
// checkbox, and the indent is what keeps "AO Radius" visibly subordinate to
// "AO" now that both start at the left margin.
struct SubGroup
{
	SubGroup(bool enabled) { ImGui::BeginDisabled(!enabled); ImGui::Indent(12.0f); }
	~SubGroup()            { ImGui::Unindent(12.0f); ImGui::EndDisabled(); }
};

// "Preferences/<category>", with a lifetime the help stack can hold on to.
// Help::setScope keeps the POINTER it is handed — every other caller passes a
// string literal, and this one would be passing a temporary — so the composed
// strings are interned here and never move again.
const char* prefScopeFor(const char* cat)
{
	static std::map<std::string, std::string> cache;
	auto it = cache.find(cat);
	if (it == cache.end())
		it = cache.emplace(std::string(cat), "Preferences/" + std::string(cat)).first;
	return it->second.c_str();
}

} // namespace

// Renders the engine-settings catalog. Each `row(key, category, widget)` is a
// logical setting group; `widget` draws its control(s).
void DrawEngineSettings(AppContext& ctx, SettingsMode mode, const char* categoryFilter)
{
	DrawOptions options;
	options.category = categoryFilter;
	DrawEngineSettings(ctx, mode, options);
}

void DrawEngineSettings(AppContext& ctx, SettingsMode mode, const DrawOptions& options)
{
	const char* const categoryFilter = options.category;
	// Wrapped for the whole catalog, and pushed here rather than in render(): the
	// wrap position lives on the window, this runs inside two different ones (the
	// Preferences body and the docked Quick Settings panel), and a docked panel is
	// as narrow as the user drags it. Everything below is prose — the hints are
	// paragraphs, the "not available on this backend" lines are sentences — and an
	// unwrapped line is not shortened, it is cut off at the panel's edge with no
	// mark to say so, which is the same defect as a sideways scrollbar minus the
	// scrollbar. A page function is the right scope because it opens no window of
	// its own: the pop lands on the window the push came from even when a page
	// returns early. 0.0f rather than an absolute column so the pin table below
	// keeps working — ImGui resolves it per table cell, so a setting wraps at its
	// own column's edge and not at the window's, which would run it under the pin.
	EditorWidgets::WrapText wrap;

	// Every row below is looked up as "Preferences/<its category>/<its label>" in
	// the help table, which is what gives the whole catalogue its tooltips without
	// a single changed call site. Scoped, so the docked Quick Settings panel —
	// which draws through here too — does not leave it set for the next panel.
	//
	// The CATEGORY is in the key because the reference page is grouped by it, and
	// the category a setting belongs to is decided here, in the row() call, and
	// nowhere else. Putting it in a second table in EditorHelp.cpp would be a
	// second answer to the same question, and the two would drift the first time
	// somebody moved a setting from Display to Effects.
	HE::Ed::Help::Scope helpScope("Preferences");

	EditorConfig& cfg = options.config ? *options.config : ctx.editorConfig;
	const char* lastCat = nullptr;
	int shown = 0;
	auto row = [&](const char* key, const char* cat, auto&& widget)
	{
		// A page names its rows, or a category. The rows of a page need not share
		// a category (Viewport Quality draws rows of three), which is why the
		// category stays what the help table is keyed by and nothing more.
		if (options.rows)
		{
			bool wanted = false;
			for (int i = 0; i < options.rowCount; ++i)
				if (std::strcmp(options.rows[i], key) == 0) { wanted = true; break; }
			if (!wanted) return;
		}
		else if (categoryFilter && std::strcmp(cat, categoryFilter) != 0) return;
		const bool fav = isFavorite(cfg, key);
		if (mode == SettingsMode::QuickSettings && !fav) return;
		// Retarget the open scope at this row's category. setScope rather than a
		// second Scope object: this lambda returns from several places, and the
		// one push above already owns the stack slot.
		HE::Ed::Help::setScope(prefScopeFor(cat));
		// With a category filter the page heading already names the category, so
		// the per-category separator is only drawn for the unfiltered catalog.
		if (!categoryFilter && !options.rows && (!lastCat || std::strcmp(lastCat, cat) != 0))
		{ ImGui::SeparatorText(cat); lastCat = cat; }

		// While the open project's graphics are what the config holds, an edit to
		// them would be overwritten on the next frame: the rows say so and wait
		// (Preferences ▸ Viewport Quality has the switch to use one's own values).
		const bool locked = !options.config && cfg.GraphicsFromProject &&
		                    EditorGraphics::isGraphicsRow(key);
		const auto draw = [&]
		{
			if (locked) ImGui::BeginDisabled();
			widget();
			if (locked) ImGui::EndDisabled();
		};

		if (mode == SettingsMode::QuickSettings)
		{
			if (locked) ImGui::TextDisabled("Follows the project");
			draw();
		}
		else if (mode == SettingsMode::Project)
		{
			draw();
		}
		else
		{
			// A two-column row: a narrow gutter on the left with the pin, the setting
			// beside it. The pin is a bare star, not a labelled button: a "☆ Pin"
			// button at the far right edge sat on its own above every setting, away
			// from the thing it belonged to, and repeated its caption down the whole
			// page. A star in the gutter reads as a marker on the row — dim while
			// unpinned, amber once pinned — and the tooltip says what it does. A
			// table keeps it at the row's first line when a setting runs several.
			ImGui::PushID(key);
			if (ImGui::BeginTable("##row", 2, ImGuiTableFlags_SizingFixedFit))
			{
				ImGui::TableSetupColumn("##pin",     ImGuiTableColumnFlags_WidthFixed, 26.0f);
				ImGui::TableSetupColumn("##setting", ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableNextRow();

				ImGui::TableSetColumnIndex(0);
				using namespace HE::Ed;
				ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0, 0, 0, 0));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Theme::alpha(Theme::AccentHi, 0.18f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive,  Theme::alpha(Theme::AccentHi, 0.30f));
				ImGui::PushStyleColor(ImGuiCol_Text, fav ? Theme::AccentHi
				                                         : Theme::alpha(Theme::TextDim, 0.7f));
				if (ImGui::SmallButton(fav ? "\xe2\x98\x85##pin" : "\xe2\x98\x86##pin"))
					toggleFavorite(cfg, key);
				ImGui::PopStyleColor(4);
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip(fav ? "Unpin from the Quick Settings panel"
					                      : "Pin to the Quick Settings panel");

				ImGui::TableSetColumnIndex(1);
				draw();
				ImGui::EndTable();
			}
			ImGui::PopID();
		}
		// Rows are multi-line now (label above control, indented sub-controls), so
		// without a gap two neighbouring settings read as one block.
		ImGui::Spacing();
		++shown;
	};

	row("backend", "Display", [&]{
		ImGui::TextUnformatted("Backend");
		ImGui::SetNextItemWidth(-FLT_MIN);
		const bool backendOpen = ImGui::BeginCombo("##backend", ctx.backendName.c_str());
		// The label is a line of text above the combo, not the combo's own label,
		// so the lookup has to be asked for by name — and only while the list is
		// shut, since an open combo makes its entries the last item.
		if (!backendOpen) EditorWidgets::helpForLabel("Backend");
		if (backendOpen)
		{
			auto pick = [&](const char* label, HE::RendererBackend api){
				if (ImGui::Selectable(label)) { ctx.globalState->setSelectedRHI(api); ctx.backendName = getRHIName(api); }
			};
			pick("OpenGL", HE::RendererBackend::OpenGL);
#ifdef HE_VULKAN_ENABLED
			pick("Vulkan", HE::RendererBackend::Vulkan);
#endif
#ifdef _WIN32
			pick("DirectX11", HE::RendererBackend::D3D11);
			pick("DirectX12", HE::RendererBackend::D3D12);
#endif
#ifdef __APPLE__
			pick("Metal", HE::RendererBackend::Metal);
#endif
			ImGui::EndCombo();
		}
		// What the renderer the editor RUNS on can do, on this platform: the answers of IRenderer::GetCapabilities, which the
		// backend gives for the machine it found (a device limit, a pipeline that did not build) and for the platform's
		// switches. A backend picked above takes effect at the next start; until then this is still the running one.
		static const std::string running = ctx.backendName;   // the first draw: nothing was picked yet
#if defined(_WIN32)
		const char* platform = "Windows";
#elif defined(__APPLE__)
		const char* platform = "macOS";
#else
		const char* platform = "Linux";
#endif
		if (ctx.renderer && ImGui::TreeNode("Renderer Capabilities"))
		{
			const IRenderer::Capabilities c = ctx.renderer->GetCapabilities();
			ImGui::TextDisabled("%s on %s", running.c_str(), platform);
			if (ctx.backendName != running)
				ImGui::TextDisabled("%s is picked for the next start; this list is the running renderer's.", ctx.backendName.c_str());
			const uint32_t mask = c.landscapePasses ? kLandscapePassAll : c.landscapePassMask;
			const struct { const char* group; const char* name; bool on; } rows[] = {
				{ "Rendering", "Shadows", c.supportsShadows },
				{ nullptr, "Post processing", c.supportsPostProcessing },
				{ nullptr, "HDR", c.supportsHDR },
				{ nullptr, "Deferred render path", c.supportsDeferredRendering },
				{ nullptr, "Temporal anti-aliasing", c.supportsTemporalAA },
				{ nullptr, "MetalFX upscaling", c.supportsMetalFX },
				{ nullptr, "AMD FSR", c.supportsFSR },
				{ nullptr, "NVIDIA DLSS", c.supportsDLSS },
				{ nullptr, "Intel XeSS", c.supportsXeSS },
				{ nullptr, "Render scale", c.supportsRenderScale },
				{ nullptr, "Frame generation", c.maxFrameGeneration > 1 || c.maxFrameGenerationDLSS > 1 },
				{ nullptr, "Screen-space reflections", c.supportsScreenSpaceReflections },
				{ nullptr, "Volumetric fog", c.supportsVolumetricFog },
				{ nullptr, "GPU particles", c.supportsGpuParticles },
				{ "Global illumination", "Ray-traced GI", c.supportsGlobalIllumination },
				{ nullptr, "GI reflections", c.supportsGIReflections },
				{ "Landscape", "Runtime Virtual Texture", c.supportsRvt },
				{ nullptr, "Tile landscape: drawn with its material", c.landscapeMaterial },
				{ nullptr, "Tile landscape: casts shadows", (mask & kLandscapePassShadow) != 0 },
				{ nullptr, "Tile landscape: in ambient occlusion", (mask & kLandscapePassSsao) != 0 },
				{ nullptr, "Tile landscape: in ray-traced GI", (mask & kLandscapePassGi) != 0 },
				{ nullptr, "Tile landscape: in the G-buffer (deferred)", (mask & kLandscapePassGBuffer) != 0 },
				{ nullptr, "Tile landscape: motion vectors", (mask & kLandscapePassVelocity) != 0 },
				{ nullptr, "Tile landscape: Runtime Virtual Texture", c.landscapeRvt },
				{ nullptr, "Tile landscape: far data swapped in place", c.landscapeCoarseRevision },
				{ "Editor", "Raw capture (bakes)", c.supportsRawCapture },
				{ nullptr, "Secondary windows", c.supportsSecondaryWindows },
			};
			if (ImGui::BeginTable("##rendercaps", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
			{
				for (const auto& r : rows)
				{
					if (r.group)
					{
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::TextDisabled("%s", r.group);
					}
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(r.name);
					ImGui::TableNextColumn();
					if (r.on) ImGui::TextUnformatted("yes");
					else      ImGui::TextDisabled("no");
				}
				ImGui::EndTable();
			}
			ImGui::TreePop();
		}
	});
	row("renderpath", "Display", [&]{
		const bool supported = ctx.renderer && ctx.renderer->GetCapabilities().supportsDeferredRendering;
		ImGui::BeginDisabled(!supported);
		const char* kPaths[] = { "Forward", "Deferred" };
		Row::combo("Render Path", &cfg.RenderPath, kPaths, IM_ARRAYSIZE(kPaths));
		ImGui::EndDisabled();
		if (!supported && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Deferred needs this backend's G-buffer pipeline to finish setting up.");
		else if (supported)
			hint("Deferred: G-buffer + one lighting resolve per visible pixel.");
	});
	row("occlusion", "Display", [&]{
		EditorWidgets::checkbox("Occlusion Culling", &cfg.OcclusionCulling);
		hint("Skip drawing objects hidden behind nearer opaque geometry (OpenGL, Metal).");
	});
	row("rvt", "Display", [&]{
		const bool supported = ctx.renderer && ctx.renderer->GetCapabilities().supportsRvt;
		ImGui::BeginDisabled(!supported);
		EditorWidgets::checkbox("Runtime Virtual Texture", &cfg.RuntimeVirtualTextures);
		ImGui::EndDisabled();
		if (!supported && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("This backend cannot hold a virtual texture (needs Capabilities::supportsRvt): "
			                  "RVT Write nodes are skipped and RVT Read nodes compute directly.");
		else if (supported)
			hint("On: RVT Write paints pages, RVT Read reads them. Off: the graph computes directly.");
	});
	row("vsync", "Display", [&]{ if (EditorWidgets::checkbox("VSync", &ctx.vsync)) ApplyVSync(ctx); });
	row("maxfps", "Display", [&]{
		// VSync-off frame cap. 0 = unlimited (default — full FPS). A cap paces the loop so
		// the high-FPS mouse-look stays smooth and idle GPU load drops; ignored with VSync on.
		ImGui::BeginDisabled(ctx.vsync);
		int capped = static_cast<int>(cfg.MaxFps);
		if (Row::sliderInt("Max FPS (VSync off)", &capped, 0, 1000,
		                 capped <= 0 ? "Unlimited" : "%d FPS"))
		{
			cfg.MaxFps = static_cast<float>(capped < 0 ? 0 : capped);
			if (ctx.setMaxFps) ctx.setMaxFps(cfg.MaxFps);
		}
		ImGui::EndDisabled();
	});

	row("aa", "Post-Processing", [&]{
		// Modes are AAMethod ints (frozen — see IRenderer.h). The temporal entries
		// are listed even when unsupported so the combo reads the same everywhere;
		// picking one on a backend without it falls back at push time (SMAA), and
		// the hint says so rather than silently doing something else.
		const bool taaOK    = ctx.renderer && ctx.renderer->GetCapabilities().supportsTemporalAA;
		const bool mfxOK    = ctx.renderer && ctx.renderer->GetCapabilities().supportsMetalFX;
		const bool fsrOK    = ctx.renderer && ctx.renderer->GetCapabilities().supportsFSR;
		const bool dlssOK   = ctx.renderer && ctx.renderer->GetCapabilities().supportsDLSS;
		const bool xessOK   = ctx.renderer && ctx.renderer->GetCapabilities().supportsXeSS;
		const char* kAA[]   = { "Off", "FXAA", "SMAA", "TAA", "MetalFX", "FSR", "DLSS", "XeSS" };
		// The upscalers are always listed; one this machine or backend cannot run is greyed out with the reason, so
		// "FSR does nothing here" is visible before it is picked. A config that names one anyway falls back at push time.
		const bool fsrBackend = ctx.backend == HE::RendererBackend::D3D12 || ctx.backend == HE::RendererBackend::Vulkan;
		const char* kWhyNot[IM_ARRAYSIZE(kAA)] = {
			nullptr, nullptr, nullptr,
			taaOK  ? nullptr : "This backend writes no velocity buffer yet — TAA falls back to SMAA.",
			mfxOK  ? nullptr : "MetalFX needs Metal on Apple Silicon — falls back to TAA.",
			fsrOK  ? nullptr : fsrBackend ? "AMD's FSR runtime (amd_fidelityfx_*.dll) was not found beside the editor — falls back to TAA."
			                              : "AMD FSR runs on DirectX 12 and Vulkan — falls back to TAA.",
			dlssOK ? nullptr : (fsrBackend || ctx.backend == HE::RendererBackend::D3D11)
			                       ? "NVIDIA DLSS needs an NVIDIA RTX GPU and NVIDIA's Streamline runtime (sl.*.dll, nvngx_dlss.dll) beside the editor — falls back to FSR, else TAA."
			                       : "NVIDIA DLSS runs on DirectX 12, DirectX 11 (native resolution) and Vulkan with an NVIDIA RTX GPU — falls back to FSR, else TAA.",
			xessOK ? nullptr : (ctx.backend == HE::RendererBackend::D3D12 || ctx.backend == HE::RendererBackend::Vulkan)
			                       ? "Intel XeSS needs a GPU with Shader Model 6.4 (DP4a) and Intel's runtime (libxess.dll) beside the editor — falls back to FSR, else TAA."
			                       : "Intel XeSS runs on DirectX 12 and Vulkan — falls back to FSR, else TAA.",
		};
		int aaMode = std::clamp(cfg.AntiAliasing, 0, IM_ARRAYSIZE(kAA) - 1);
		if (Row::comboAvailable("Anti-Aliasing", &aaMode, kAA, IM_ARRAYSIZE(kAA), kWhyNot))
			cfg.AntiAliasing = aaMode;
		{
			SubGroup sub(aaMode >= 3);
			Row::sliderFloat("AA Sharpness", &cfg.AASharpness, 0.0f, 1.0f, "%.2f");
		}
		// Render scale is independent of the AA mode: < 1 renders smaller and upscales — through the temporal
		// upscaler when the AA is one (FSR, DLSS, XeSS, MetalFX), else through FSR 1 (EASU + RCAS) after the AA pass
		// (topic 356). Above 1 counts as 1 on the Windows backends. Only a backend that sizes its render targets by it
		// reports supportsRenderScale; on the others the slider would move and nothing would happen.
		const bool scaleCap = ctx.renderer && ctx.renderer->GetCapabilities().supportsRenderScale;
		const bool scaleOK  = scaleCap;
		ImGui::BeginDisabled(!scaleOK);
		Row::sliderFloat("Render Scale", &cfg.RenderScale, 0.33f, 2.0f, "%.2f");
		ImGui::EndDisabled();
		if (!scaleOK && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("This backend always renders at the window's own resolution (no render scale).");
		// The upscalers' named modes, as presets of the render scale (the ratios of AMD's ffx_upscale.h, which DLSS
		// maps to its own modes); "Custom" when the slider sits between them.
		{
			static const char* kQuality[] = { "Custom", "Native AA", "Quality", "Balanced", "Performance", "Ultra Performance" };
			static const float kScale[]   = { 0.0f, 1.0f, 1.0f / 1.5f, 1.0f / 1.7f, 0.5f, 1.0f / 3.0f };
			int q = 0;
			for (int i = 1; i < IM_ARRAYSIZE(kQuality); ++i)
				if (std::fabs(cfg.RenderScale - kScale[i]) < 0.01f) q = i;
			ImGui::BeginDisabled(!scaleOK);
			if (Row::combo("Upscaler Quality", &q, kQuality, IM_ARRAYSIZE(kQuality)) && q > 0)
				cfg.RenderScale = kScale[q];
			ImGui::EndDisabled();
		}
		// Frame generation belongs to the upscaler (AMD's with FSR, NVIDIA DLSS-G with DLSS) and runs in the packaged
		// game only; this is the game's default until the player chooses in a settings menu.
		{
			const IRenderer::Capabilities caps = ctx.renderer ? ctx.renderer->GetCapabilities() : IRenderer::Capabilities{};
			// MetalFX's interpolator reports through maxFrameGeneration too (FSR's field; a backend has one of the two).
			const int fgMax = aaMode == 5 || aaMode == 4 ? caps.maxFrameGeneration : aaMode == 6 ? caps.maxFrameGenerationDLSS
			                : aaMode == 7 ? caps.maxFrameGenerationXeSS : 1;
			// Up to 6x: DLSS multi frame generation on GPUs that report it (Streamline's numFramesToGenerateMax 5).
			static const char* kFg[] = { "Off", "2x", "3x", "4x", "5x", "6x" };
			const char* fgWhy = fgMax > 1 ? "This GPU generates fewer frames per rendered one."
			                              : "Frame generation needs FSR, DLSS, XeSS or MetalFX as the anti-aliasing, on a machine that runs it.";
			const char* kFgWhyNot[IM_ARRAYSIZE(kFg)] = {};
			for (int i = 1; i < IM_ARRAYSIZE(kFg); ++i) kFgWhyNot[i] = i + 1 <= fgMax ? nullptr : fgWhy;
			int fg = std::clamp(cfg.FrameGeneration, 1, IM_ARRAYSIZE(kFg)) - 1;
			if (Row::comboAvailable("Frame Generation", &fg, kFg, IM_ARRAYSIZE(kFg), kFgWhyNot))
				cfg.FrameGeneration = fg + 1;
			// NVIDIA dynamic MFG: DLSS as the AA on a GPU that offers it (RTX 50), and frame generation on.
			SubGroup dyn(aaMode == 6 && caps.dynamicFrameGenerationDLSS && cfg.FrameGeneration > 1);
			EditorWidgets::checkbox("Dynamic Frame Generation", &cfg.FrameGenerationDynamic);
		}
		// Same story one step further: the normal-variance term is in the Metal and
		// OpenGL shading paths, Vulkan and both DirectX backends ignore it.
		const bool specOK = (ctx.backend == HE::RendererBackend::Metal ||
		                     ctx.backend == HE::RendererBackend::OpenGL);
		ImGui::BeginDisabled(!specOK);
		EditorWidgets::checkbox("Specular AA", &cfg.SpecularAA);
		const bool specHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		{
			SubGroup sub(cfg.SpecularAA);
			Row::sliderFloat("Specular AA Strength", &cfg.SpecularAAStrength, 0.0f, 2.0f, "%.2f");
		}
		ImGui::EndDisabled();
		if (!specOK && specHovered)
			ImGui::SetTooltip("Metal and OpenGL only — Vulkan and DirectX ignore it.");
		if (kWhyNot[aaMode])
			hint(kWhyNot[aaMode]);   // a config that names an unavailable mode: what runs instead
		else if (aaMode == 5)
			hint("AMD FSR: temporal anti-aliasing (and upscaling with Render Scale below 1).");
		else if (aaMode >= 3 && !taaOK)
			hint("TAA needs a velocity buffer, which this backend does not write yet; falls back to SMAA.");
		else if (aaMode == 0)
			hint("No edge smoothing at all; the post chain still runs.");
		else if (aaMode == 2)
			hint("Edge search + analytic coverage: sharper than FXAA, no diagonals.");
		else if (specOK)
			hint("Specular AA fixes crawling highlights — no edge filter can.");
	});
	row("bloom", "Post-Processing", [&]{
		EditorWidgets::checkbox("Bloom", &cfg.BloomEnabled);
		SubGroup sub(cfg.BloomEnabled);
		Row::sliderFloat("Bloom Threshold", &cfg.BloomThreshold, 0.0f, 4.0f, "%.2f");
		Row::sliderFloat("Bloom Intensity", &cfg.BloomIntensity, 0.0f, 2.0f, "%.2f");
	});
	row("ssao", "Post-Processing", [&]{
		EditorWidgets::checkbox("AO", &cfg.SSAOEnabled);
		SubGroup sub(cfg.SSAOEnabled);
		// AO method: SSAO (kernel), HBAO (horizon bitmask), or GTAO (analytic arc).
		const char* kAOMethods[] = { "SSAO", "HBAO", "GTAO" };
		Row::combo("AO Method", &cfg.SSAOMethod, kAOMethods, IM_ARRAYSIZE(kAOMethods));
		Row::sliderFloat("AO Radius", &cfg.SSAORadius, 0.05f, 2.0f, "%.2f");
		Row::sliderFloat("AO Intensity", &cfg.SSAOIntensity, 0.0f, 2.0f, "%.2f");
	});
	row("dof", "Post-Processing", [&]{
		// OpenGL + Metal run the pass; the other backends ignore the push. No
		// capability gate for one checkbox (same call as occlusion culling).
		const bool dofOK = (ctx.backend == HE::RendererBackend::Metal ||
		                    ctx.backend == HE::RendererBackend::OpenGL);
		ImGui::BeginDisabled(!dofOK);
		EditorWidgets::checkbox("Depth of Field", &cfg.DoFEnabled);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		{
			SubGroup sub(cfg.DoFEnabled);
			Row::sliderFloat("Focus Distance", &cfg.DoFFocusDistance, 0.1f, 200.0f, "%.1f m",
			                 ImGuiSliderFlags_Logarithmic);
			Row::sliderFloat("Focus Range", &cfg.DoFFocusRange, 0.0f, 100.0f, "%.1f m",
			                 ImGuiSliderFlags_Logarithmic);
			Row::sliderFloat("Aperture", &cfg.DoFAperture, 1.0f, 22.0f, "f/%.1f");
		}
		ImGui::EndDisabled();
		if (!dofOK && hovered)
			ImGui::SetTooltip("Metal and OpenGL only — Vulkan and DirectX ignore it.");
		else if (dofOK)
			hint("Lens blur outside the focus band; a smaller f-number blurs more.");
	});
	row("motionblur", "Post-Processing", [&]{
		// Every GPU backend; only the software renderer (UI only) ignores the push.
		const bool mbOK = ctx.backend != HE::RendererBackend::Software;
		ImGui::BeginDisabled(!mbOK);
		EditorWidgets::checkbox("Motion Blur", &cfg.MotionBlurEnabled);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		{
			SubGroup sub(cfg.MotionBlurEnabled);
			Row::sliderFloat("Shutter", &cfg.MotionBlurIntensity, 0.0f, 2.0f, "%.2f");
			Row::sliderFloat("Max Blur", &cfg.MotionBlurMax, 0.0f, 128.0f, "%.0f px");
		}
		ImGui::EndDisabled();
		if (!mbOK && hovered)
			ImGui::SetTooltip("The software renderer draws no 3D scene to blur.");
		else if (mbOK)
			hint("Streaks along the camera's motion; objects moving past a still camera stay sharp.");
	});
	row("ssr", "Post-Processing", [&]{
		const bool supported = ctx.renderer && ctx.renderer->GetCapabilities().supportsScreenSpaceReflections;
		ImGui::BeginDisabled(!supported);
		EditorWidgets::checkbox("Screen-Space Reflections", &cfg.SSREnabled);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		{
			SubGroup sub(cfg.SSREnabled);
			Row::sliderFloat("SSR Intensity", &cfg.SSRIntensity, 0.0f, 1.0f, "%.2f");
			Row::sliderFloat("SSR Max Roughness", &cfg.SSRMaxRoughness, 0.05f, 1.0f, "%.2f");
			// Low = 16 steps, raw trace; Med = 32 + blur; High = 64 + glossy
			// roughness lerp (wide second blur) — matches ssr-plan §7's tiers.
			const char* kSSRQuality[] = { "Low", "Medium", "High" };
			int ssrQ = std::clamp(cfg.SSRQuality, 0, 2);
			if (Row::combo("SSR Quality", &ssrQ, kSSRQuality, 3))
				cfg.SSRQuality = ssrQ;
		}
		ImGui::EndDisabled();
		if (!supported && hovered)
			ImGui::SetTooltip("Needs this backend's post-processing pipeline to finish setting up.");
		else if (supported)
			hint("Metallic surfaces reflect the actual scene (deferred path).");
	});

	row("gi", "Global Illumination", [&]{
		const bool supported = ctx.renderer && ctx.renderer->GetCapabilities().supportsGlobalIllumination;
		ImGui::BeginDisabled(!supported);
		EditorWidgets::checkbox("Global Illumination (ray-traced, Metal)", &cfg.GlobalIlluminationEnabled);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		{
			SubGroup sub(cfg.GlobalIlluminationEnabled);
			Row::sliderFloat("GI Indirect Intensity", &cfg.GIIndirectIntensity, 0.0f, 3.0f, "%.2f");
			Row::sliderFloat("GI Light Radius (deg)", &cfg.GILightRadius, 0.05f, 3.0f, "%.2f");
			// Sun rays per pixel for the shadow mask (Thema 134): 2 halves the
			// shimmer of 1 for ~0.1 ms on hardware RT; on the software path
			// (no RT cores) every ray costs as much as the first.
			const char* kGIShadowQuality[] = { "Low (1 ray)", "Medium (2 rays)", "High (4 rays)" };
			int gsQ = std::clamp(cfg.GIShadowQuality, 0, 2);
			if (Row::combo("GI Shadow Quality", &gsQ, kGIShadowQuality, 3))
				cfg.GIShadowQuality = gsQ;
		}
		ImGui::EndDisabled();
		if (!supported && hovered)
			ImGui::SetTooltip("Metal-only; needs a ray-tracing-capable GPU + macOS 12+.");
		else if (supported)
			hint("Replaces CSM shadows + AO/ambient with ray-traced DDGI.");
	});
	row("girefl", "Global Illumination", [&]{
		const bool supported = ctx.renderer && ctx.renderer->GetCapabilities().supportsGIReflections;
		ImGui::BeginDisabled(!supported);
		EditorWidgets::checkbox("GI Reflections (ray-traced)", &cfg.GIReflectionsEnabled);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		{
			SubGroup sub(cfg.GIReflectionsEnabled);
			Row::sliderFloat("GI Refl Intensity", &cfg.GIReflIntensity, 0.0f, 1.0f, "%.2f");
			Row::sliderFloat("GI Refl Max Roughness", &cfg.GIReflMaxRoughness, 0.05f, 1.0f, "%.2f");
			// The tier means RAYS per pixel and the RESOLUTION they are traced
			// at — Low 1 ray at quarter res, Medium 2 at half, High 4 at full.
			// Blur is not a tier feature, it is what stands in for the pixels a
			// lower resolution did not trace, so it SHRINKS as the tier rises
			// (4 / 2 / 1 texels). Mirror-like surfaces trace one ray at every
			// tier — their lobe is narrower than a pixel — so the ray cost only
			// grows where the reflection is actually glossy; the resolution
			// cost applies everywhere, which is what makes High expensive.
			const char* kGIReflQuality[] = { "Low (1 ray, 1/4 res)",
			                                 "Medium (2 rays, 1/2 res)",
			                                 "High (4 rays, full res)" };
			int grQ = std::clamp(cfg.GIReflQuality, 0, 2);
			if (Row::combo("GI Refl Quality", &grQ, kGIReflQuality, 3))
				cfg.GIReflQuality = grQ;
			// Mirror-like surfaces seen IN a reflection reflect onward instead of
			// flattening to their base colour; each bounce costs one more trace
			// on the affected pixels only. Labelled: the OpenGL kernel traces a
			// single segment and ignores this, so on Windows/Linux the slider
			// would otherwise drag with no effect on the image.
			Row::sliderInt("GI Refl Bounces (Metal)", &cfg.GIReflBounces, 1, 4);
			// The blur stands in for what the trace did NOT sample (skipped
			// pixels at a lower resolution, the unsampled part of the glossy
			// lobe), so it narrows as the tier rises. Off shows the raw trace at
			// the tier's resolution and ray count — the direct way to tell
			// whether a soft reflection is the blur or something else.
			EditorWidgets::checkbox("GI Refl Blur", &cfg.GIReflBlur);
		}
		ImGui::EndDisabled();
		if (!supported && hovered)
			ImGui::SetTooltip("Needs Metal (Render Path = Deferred) or an OpenGL 4.3 context.");
		else if (supported)
			hint("Real scene rays instead of the sky cubemap (hits lit by the GI probes).");
		// The backend says "available" before it has tried to build the pipelines; when that
		// fails the checkbox used to do nothing and nothing said why.
		if (supported && cfg.GIReflectionsEnabled && ctx.renderer)
		{
			const std::string why = ctx.renderer->GIReflectionsInactiveReason();
			if (!why.empty())
			{
				ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::Warn);
				hint("GI reflections are not active: %s", why.c_str());
				ImGui::PopStyleColor();
			}
		}
	});

	row("gpuparticles", "Effects", [&]{
		const bool supported = ctx.renderer && ctx.renderer->GetCapabilities().supportsGpuParticles;
		ImGui::BeginDisabled(!supported);
		EditorWidgets::checkbox("GPU Weather Particles", &cfg.GpuParticles);
		ImGui::EndDisabled();
		if (!supported && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Not available on this backend (needs OpenGL / transform feedback).");
		else if (supported)
			hint("Simulate rain/snow on the GPU (transform feedback).");
	});

	row("particledensity", "Effects", [&]{
		Row::sliderFloat("Particle Density", &cfg.ParticleDensity, 0.1f, 1.0f, "%.2f");
		hint("Share of every emitter's and the weather's particles that is drawn (the VFX quality).");
	});

	row("weathersound", "Effects", [&]{
		EditorWidgets::checkbox("Weather Sounds in Edit Mode", &cfg.WeatherSoundInEditor);
		hint("Hear the scene's weather (rain, wind, snow, storm, thunder) in the "
		     "edit-mode viewport, not only in Play.");
	});

	row("landiscovery", "Team", [&]{
		EditorWidgets::checkbox("Find Sessions on the Local Network", &cfg.CollabLanDiscovery);
		hint("Hosts announce a session on the local network and guests see it in "
		     "a list, so nobody has to exchange an address or a session ID. This "
		     "is also the only route that works when the router will not forward "
		     "a port. The join code is never announced — a guest still needs it "
		     "from the host. Turn this off on a network you would rather not be "
		     "visible on.");
	});

	row("collabsynclarge", "Team", [&]{
		// Locked while a session is live, and this is the reason: everyone in the
		// session joined under THIS value — a guest is asked about it before the
		// join and is refused if it disagrees. Flipping it afterwards would leave
		// one peer sending (or expecting) files the others never agreed to carry,
		// and the whole point of the setting is that nobody ends up pulling
		// hundreds of megabytes they said no to. Peers quietly holding different
		// copies of the same project is the failure this prevents.
		// active(), not inSession(): a guest that is still CONNECTING has already
		// put its answer in the join request, so the window in which this may
		// change closes at connect, not when the snapshot lands.
		const bool locked = ctx.collab && ctx.collab->largeAssetSyncLocked();
		ImGui::BeginDisabled(locked);
		EditorWidgets::checkbox("Sync Large Assets (Meshes, Textures, Audio)", &cfg.CollabSyncLargeAssets);
		// Read the hover state off the checkbox itself, before anything else can
		// become the "last item" — a tooltip that only appears on the enabled
		// control would never be seen, since it exists to explain the disabled one.
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		ImGui::EndDisabled();
		if (locked && hovered)
			ImGui::SetTooltip("Cannot be changed while a session is running.");
		hint("Carries the big imported media over the session as well — meshes, "
		     "textures, audio, fonts, the files source control normally carries. "
		     "Those are measured in hundreds of megabytes, so a session with this "
		     "on can use considerably more data than the scenes and scripts it "
		     "otherwise syncs; leave it off on a metered or slow connection. It is "
		     "the HOST's setting for the session: a guest is asked to match it "
		     "before joining and cannot join without agreeing, so nobody is put on "
		     "the big downloads without being asked first.");
		if (locked)
			hint("Locked while a session is running — the others joined under the "
			     "current setting, and changing it now would leave the peers "
			     "holding different files. Leave the session to change it.");
	});

	row("collabmaxasset", "Team", [&]{
		// NOT locked during a session, unlike the checkbox above it. That one is
		// a promise made to the other peers at the join; this is a bound on what
		// this machine will read, hold and hand out, and a bound you cannot
		// tighten while the thing you are worried about is happening would be a
		// strange kind of guard.
		Row::inputInt("Largest Asset to Transfer (MB)", &cfg.CollabMaxAssetMB);
		// Clamped after the edit, the way the refresh interval next door is —
		// and clamped to the CONTROLLER's constants, not to a second pair of
		// numbers here. A panel that lets you type 1024 while every refusal
		// quotes 512 is worse than one that refuses the keystroke.
		cfg.CollabMaxAssetMB = std::clamp(cfg.CollabMaxAssetMB,
		                                  CollabController::kMinAssetMB,
		                                  CollabController::kMaxAssetMB);
		hint("The largest single file a session will carry. Raising it is not "
		     "free: a file that travels is held WHOLE in memory on both machines "
		     "— read into one buffer here, queued a second time in the outgoing "
		     "connection buffer, and assembled into one more buffer at the far "
		     "end before it hits disk. It also goes out ahead of everything the "
		     "session still has to say, so a big file on a slow connection makes "
		     "editing together feel frozen until it is through. And this number "
		     "is the only thing standing between another peer and an allocation "
		     "of that size on this machine: an announced transfer larger than "
		     "this is refused before a byte of it is kept.");
		// The last sentence used to end "the person there is told and you are not
		// — your save looked as though it went through". That was true, and it is
		// the failure protocol v13 was added to end: a refusal now travels back to
		// whoever sent the file. Leaving the old wording here would have this page
		// telling the user to expect a silence the engine no longer produces —
		// which is worse than saying nothing, because they would stop trusting the
		// notice that does arrive.
		hint("Lowering it does not shrink anything — assets over the limit are "
		     "refused whole, never truncated, so they simply never arrive and "
		     "everyone else keeps the older file. When this editor is the one "
		     "refusing to send, a notification says which file and how big, so it "
		     "can go through source control instead. Each peer applies its own "
		     "number, though: when the far end refuses because THAT editor is set "
		     "lower, the refusal travels back and you are told whose limit stopped "
		     "it — otherwise the obvious response, saving again, would produce the "
		     "same silence.");
	});

	// (The "Relay Server" row that ended this group is the Team Server field at
	// the top of the Team page now — TeamView::drawSettings. Same config value:
	// the team server is the relay.)

	// ── Remote Control (the MCP bridge) ──────────────────────────────────────
	// The human switch the security model was missing. Everything else about the
	// gate was already in place — off by default, loopback only, a token in a
	// 0600 endpoint file, a closed tool list — but the only way to turn it on was
	// to edit config.json by hand or set HE_MCP=1. Which means in practice nobody
	// could turn it on, and, worse, nobody could see that it WAS on. A gate whose
	// state is invisible is not a gate, it is a hope.
	row("mcpserver", "Remote Control", [&]{
		EditorWidgets::checkbox("Allow External Tools to Control This Editor", &cfg.McpServerEnabled);
		hint("Opens a listener on this machine — 127.0.0.1 only, so nothing on the "
		     "network can reach it — that an external program can drive the editor "
		     "through: list what is open, place and move objects, set properties, "
		     "author HorizonCode graphs. Off by default, and that default is the "
		     "point. While it is on, any program running as YOU that can read the "
		     "endpoint file may change this scene, and it changes it through the "
		     "same gateway you do: the edits land in Undo and travel to a "
		     "collaboration session exactly like your own. Turn it on for the "
		     "session you want it in, not once and for good.");

		// What the checkbox alone cannot say, and why it is printed. setEnabled
		// returns early when the value has not changed, so a start() that failed
		// — port taken, endpoint file unwritable — is NEVER retried by the frame
		// loop: the config says on, the bridge says on, and nothing is listening.
		// A checkbox sitting there ticked would be lying about the single thing
		// it exists to report.
		if (ctx.mcp)
		{
			const bool wanted  = cfg.McpServerEnabled;
			const bool running = ctx.mcp->isRunning();
			if (running)
			{
				const std::size_t clients = ctx.mcp->clientCount();
				ImGui::TextColored(HE::Ed::Theme::Ok,
				                   "Listening on 127.0.0.1:%u \xE2\x80\x94 %zu client%s connected",
				                   static_cast<unsigned>(ctx.mcp->port()),
				                   clients, clients == 1 ? "" : "s");
				if (!wanted)
					hint("Running because HE_MCP=1 was set for this run, not because of "
					     "the setting above. The environment can only turn it on, never "
					     "off, and it is not written back — the next editor started by "
					     "hand has it off again.");
			}
			else if (wanted)
			{
				// The honest reading of a ticked box with a dead socket.
				ImGui::TextColored(HE::Ed::Theme::Warn,
				                   "Enabled, but the listener is not up.");
				hint("The port could not be opened, or the endpoint file could not be "
				     "written; the editor log says which. Nothing is listening, so no "
				     "external tool can connect. Free the port and try again, or set "
				     "it back to 0 below and let the system pick one.");
				if (EditorWidgets::button("Try Again"))
				{
					// Off and on again, spelled out rather than hidden behind a
					// config write: this is the only retry path there is, because
					// setEnabled ignores a value that has not changed — and the
					// config already says on, so writing it would do nothing.
					ctx.mcp->setEnabled(false);
					ctx.mcp->setEnabled(true);
				}
			}
			else
			{
				ImGui::TextDisabled("Not listening.");
			}
		}
	});

	row("mcpport", "Remote Control", [&]{
		// Disabled while the listener is up, and not out of politeness: start()
		// reads the requested port once, when it opens the socket. A number typed
		// into a live listener would sit there looking applied and change nothing
		// until the next editor start — the kind of control that teaches people
		// not to believe the panel.
		const bool running = ctx.mcp && ctx.mcp->isRunning();
		ImGui::BeginDisabled(running);
		Row::inputInt("Listening Port", &cfg.McpPort);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
		ImGui::EndDisabled();
		// 0 stays 0 (let the system choose); anything else is held inside the
		// range a port can actually have.
		cfg.McpPort = std::clamp(cfg.McpPort, 0, 65535);
		if (running && hovered)
			ImGui::SetTooltip("Cannot be changed while the listener is up \xE2\x80\x94 "
			                  "turn it off first.");
		hint("0 lets the system pick a free port, which is the right answer nearly "
		     "always: the port is published in the endpoint file next to the access "
		     "token, so a client reads it there rather than being told. Pin a "
		     "number only for a client that cannot read that file.");
	});

	// ── Add to Claude ────────────────────────────────────────────────────────
	// The listener above is only half a connection: an MCP client cannot speak to
	// a framed TCP socket, it starts a program and talks to it over stdin/stdout.
	// scripts/he_mcp.py is that program, and this button is what tells Claude it
	// exists — one `claude mcp add`, with the three absolute paths filled in from
	// this machine rather than typed by the user out of a manual.
	//
	// Everything that can be decided without a window is in McpClientSetup; what
	// is left here is the part that is genuinely UI: greyed out with a reason
	// when a piece is missing, a worker thread so two Node startups do not stall
	// the frame loop, and the CLI's own words printed rather than paraphrased.
	row("mcpclaude", "Remote Control", [&]{
		namespace Setup = HE::Ed::McpClientSetup;

		// Probed once, not per frame: which() walks PATH and stats a directory
		// per entry, and the answer only changes when somebody installs
		// something — which is what "Look for Claude Again" is for.
		if (!s_claudeProbed)
		{
			const char* base = SDL_GetBasePath();
			s_claudeTools  = Setup::findTools(base ? std::filesystem::path(base)
			                                       : std::filesystem::path());
			s_claudeProbed = true;
		}

		const bool busy = s_claudeJob && !s_claudeJob->done.load(std::memory_order_acquire);
		ImGui::BeginDisabled(busy || !s_claudeTools.ready());
		const bool pressed = EditorWidgets::button("Add to Claude");
		ImGui::EndDisabled();
		// Deliberately NOT gated on the listener being up. Registration writes a
		// line into Claude's config and touches nothing here; the order the two
		// are done in does not matter, and refusing the button while the switch
		// is off would only teach people that it needs a ritual.
		hint("Registers this editor with the Claude command line tool, so a Claude "
		     "session on this machine can drive it. Claude starts a small script "
		     "that connects to the listener above \xE2\x80\x94 which has to be ON at "
		     "the moment Claude asks, or there is nothing on the other end. Press "
		     "it again after moving the editor: the entry holds the path this "
		     "installation had when it was written.");

		if (pressed)
		{
			// The endpoint path comes from the bridge, which is the one place it
			// is decided; recomputing it here would be a second spelling of the
			// same path, and the two would drift.
			const std::filesystem::path endpoint = ctx.mcp ? ctx.mcp->endpointFile()
			                                               : std::filesystem::path();
			auto job = std::make_shared<ClaudeJob>();
			s_claudeJob = job;
			const char* base = SDL_GetBasePath();
			const std::filesystem::path basePath = base ? std::filesystem::path(base)
			                                            : std::filesystem::path();
			// Detached, and it captures nothing but shared_ptrs and copies: the
			// panel is a free function with no object to outlive, and both CLI
			// runs carry a timeout, so the thread's life is bounded even when
			// `claude` hangs.
			std::thread([job, basePath, endpoint] {
				// Re-resolved in here rather than reusing the cached probe: the
				// press is the moment the answer matters, and the CLI may have
				// been installed since the page was opened.
				const Setup::Tools tools = Setup::findTools(basePath);
				job->outcome = Setup::registerWithClaude(tools, endpoint);
				job->done.store(true, std::memory_order_release);
			}).detach();
		}

		// Asked AGAIN, after the press: on the frame the button is clicked the
		// answer from the top of the row is about the PREVIOUS run, and reading
		// `outcome` under it would mean reading a string the worker that was
		// just started is writing.
		const bool inFlight = s_claudeJob && !s_claudeJob->done.load(std::memory_order_acquire);

		if (!s_claudeTools.ready())
		{
			ImGui::TextColored(HE::Ed::Theme::Warn, "%s",
			                   s_claudeTools.blocker.c_str());
			// Without this the blocked state is a dead end: the button that would
			// re-probe is the one that is greyed out, so installing the CLI would
			// need an editor restart to be noticed.
			if (EditorWidgets::button("Look for Claude Again"))
				s_claudeProbed = false;
		}
		else if (inFlight)
		{
			ImGui::TextDisabled("Registering\xE2\x80\xA6");
		}
		else if (s_claudeJob)
		{
			const Setup::Outcome& r = s_claudeJob->outcome;
			// The result of pressing Register is a notification, said once per run; the
			// transcript below stays for the failure one line cannot explain.
			static const void* s_claudeReported = nullptr;
			if (s_claudeReported != static_cast<const void*>(s_claudeJob.get()))
			{
				s_claudeReported = static_cast<const void*>(s_claudeJob.get());
				HE::Ed::notify(r.ok ? HE::Ed::NoteLevel::Info : HE::Ed::NoteLevel::Important,
				               r.ok ? "Registered with Claude" : "Could not register with Claude",
				               r.message);
			}
			// The transcript, collapsed. It is here for the failure that the one
			// line above cannot explain — a CLI version that words its refusal
			// differently, an npm shim that dies before it prints anything — and
			// folded away because on the successful run nobody wants to read it.
			if (!r.console.empty() && ImGui::TreeNode("What was run"))
			{
				ImGui::TextUnformatted(r.console.c_str());
				ImGui::TreePop();
			}
		}
	});

	row("camspeed", "Viewport", [&]{
		if (Row::sliderFloat("Camera Speed", &cfg.EditorCameraSpeed, 1.0f, 50.0f, "%.1f u/s")
		    && ctx.editorCamera)
			ctx.editorCamera->setFlySpeed(cfg.EditorCameraSpeed);
	});

	row("pointerinput", "Viewport", [&]{
		// The Auto item SAYS what it resolved to, so "why does scroll orbit?"
		// answers itself right here instead of needing a trip to a manual.
		const char* items[] = {
			EditorInput::detectTrackpad() ? "Auto (trackpad detected)" : "Auto (mouse detected)",
			"Mouse", "Trackpad" };
		cfg.PointerInput = std::clamp(cfg.PointerInput, 0, 2);
		Row::combo("Pointer Device", &cfg.PointerInput, items, IM_ARRAYSIZE(items));
		if (EditorInput::resolveTrackpad(cfg.PointerInput, EditorInput::detectTrackpad()))
			hint("Trackpad grammar: two-finger swipe pans graphs and 2D views "
			     "(Cmd/Ctrl+scroll zooms them); scroll zooms 3D previews; a "
			     "two-finger tap over the viewport toggles fly mode (WASDQE, "
			     "tap again or Esc to exit).");
		else
			hint("Mouse grammar: wheel zooms, right/middle-drag pans, "
			     "RMB-hold flies the viewport.");
	});

	row("gamepad", "Input", [&]{
		Input* in = ctx.appInput;
		if (!in) return;
		// Connection readout answers "is my pad even seen?" before any tuning.
		if (in->gamepad().connected)
			ImGui::TextColored(HE::Ed::Theme::Ok, "Gamepad connected");
		else
			ImGui::TextDisabled("No gamepad connected");

		bool changed = false;
		changed |= Row::sliderFloat("Stick Deadzone",   &cfg.GamepadStickDeadzone,   0.0f, 0.5f, "%.2f");
		changed |= Row::sliderFloat("Trigger Deadzone", &cfg.GamepadTriggerDeadzone, 0.0f, 0.5f, "%.2f");
		if (changed)
		{
			// Input owns the live values; the config row is just their home
			// across restarts — write through immediately so the readout below
			// answers the drag in the same frame.
			in->stickDeadzone   = cfg.GamepadStickDeadzone;
			in->triggerDeadzone = cfg.GamepadTriggerDeadzone;
		}
		hint("Radial deadzone: stick drift below this deflection reads as exactly "
		     "zero, and intensity re-scales from the edge so full tilt still "
		     "reaches 1. Raise it if a worn stick drifts; lower it for finer "
		     "low-speed control.");

		if (in->gamepad().connected)
		{
			// Live values, filtered — a resting stick showing 0.00 IS the
			// deadzone working, which makes this readout the calibration UI.
			const float lx = in->gamepadAxisFiltered(SDL_GAMEPAD_AXIS_LEFTX);
			const float ly = in->gamepadAxisFiltered(SDL_GAMEPAD_AXIS_LEFTY);
			const float rx = in->gamepadAxisFiltered(SDL_GAMEPAD_AXIS_RIGHTX);
			const float ry = in->gamepadAxisFiltered(SDL_GAMEPAD_AXIS_RIGHTY);
			const float lt = in->gamepadAxisFiltered(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
			const float rt = in->gamepadAxisFiltered(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
			ImGui::TextDisabled("L %.2f/%.2f   R %.2f/%.2f   LT %.2f  RT %.2f",
			                    lx, ly, rx, ry, lt, rt);
		}
	});

	row("fontscale", "Appearance", [&]{
		Row::sliderFloat("UI Font Scale", &cfg.UiFontScale, 0.5f, 3.0f, "%.2fx");
	});

	row("cpucache", "Content Browser", [&]{
		// Persisted and restored, and that is the whole of it: nothing outside this
		// panel and the config writer ever reads KeepCPUAssets. ContentManager keeps
		// the CPU-side copy of every asset either way — which is what lets the
		// NavMesh bake and the CPU BVH read mesh vertices at all.
		ImGui::BeginDisabled();
		EditorWidgets::checkbox("Keep CPU Asset Cache", &cfg.KeepCPUAssets);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Not implemented — CPU asset data is always kept.");
	});
	row("autolodimport", "Content Browser", [&]{
		EditorWidgets::checkbox("Generate LODs on Import", &cfg.AutoLodOnImport);
	});
	row("farbake", "Content Browser", [&]{
		static const char* kFarBake[] = { "Off", "Manual", "Automatic" };
		Row::combo("Far Landscape Bake", &cfg.LandscapeFarBake, kFarBake, IM_ARRAYSIZE(kFarBake));
	});
	row("cbrefresh", "Content Browser", [&]{
		Row::inputInt("Refresh Interval (s)", &cfg.ContentBrowserRefreshRate);
		if (cfg.ContentBrowserRefreshRate < 0) cfg.ContentBrowserRefreshRate = 0;
	});

	row("autosave", "Autosave", [&]{
		// The recovery snapshot, not the scene file — see SceneAutosave.h. Both
		// controls are read by the frame loop every frame, so a change here is
		// live without a restart; the floor mirrors the one the autosave itself
		// enforces, so what the field shows is what will happen.
		EditorWidgets::checkbox("Autosave", &cfg.AutosaveEnabled);
		{
			SubGroup sub(cfg.AutosaveEnabled);
			Row::inputInt("Autosave Interval (s)", &cfg.AutosaveIntervalSec);
			cfg.AutosaveIntervalSec = std::clamp(cfg.AutosaveIntervalSec, 10, 3600);
		}
		hint("Writes a copy of the edited scene and of every asset tab with unsaved "
		     "edits to the project's Saved/Autosave folder. A clean exit or a real "
		     "save removes it; after a crash the copy is what the next start can "
		     "restore from.");
	});

	row("rewards", "Feedback", [&]{
		// Read by EditorRewards on every moment and every footer frame, so a
		// change is live without a restart. See EditorRewards.h for which moments
		// there are and why they are words in the footer and not a popup.
		// The master gates the rest; Visual Cues and Success Sound are siblings
		// that never gate each other (topic 95). Mute Editor Sounds is the UI
		// engine's own switch and sits outside the master.
		EditorWidgets::checkbox("Success Feedback", &cfg.RewardsEnabled);
		{
			SubGroup sub(cfg.RewardsEnabled);
			ImGui::SeparatorText("Visual cues");
			EditorWidgets::checkbox("Visual Cues", &cfg.RewardsVisual);
			{
				// V1 and V2b belong to the line; V4 and V5 live elsewhere and
				// are siblings (EditorRewards.h, "The visual cues").
				SubGroup vis(cfg.RewardsVisual);
				EditorWidgets::checkbox("Check Mark", &cfg.RewardsCheckMark);
				EditorWidgets::checkbox("Light Edge", &cfg.RewardsLightEdge);
			}
			// Moments 4–6 (topic 140): each switches off only its moment, the
			// counting goes on — so they are not under Visual Cues, which
			// does not silence a moment's sound either.
			ImGui::SeparatorText("Moments");
			EditorWidgets::checkbox("Compile Moment", &cfg.RewardsMomentCompile);
			EditorWidgets::checkbox("Commit Moment", &cfg.RewardsMomentCommit);
			EditorWidgets::checkbox("Tutorial Moment", &cfg.RewardsMomentTutorial);
			EditorWidgets::checkbox("Tab Check on Save", &cfg.RewardsTabCheck);
			EditorWidgets::checkbox("Highlight Imports", &cfg.RewardsImportHighlight);
			// V8 + V9's failed-node pulse: "look here", for a problem — not
			// part of a moment's line, so a sibling of Visual Cues too.
			EditorWidgets::checkbox("Problem Pulse", &cfg.RewardsProblemPulse);
			static const char* motionItems[] = { "Follow System", "Off" };
			cfg.RewardsReducedMotion = std::clamp(cfg.RewardsReducedMotion, 0, 1);
			Row::combo("Reduced Motion", &cfg.RewardsReducedMotion, motionItems,
			           IM_ARRAYSIZE(motionItems));
			ImGui::SeparatorText("Sounds");
			EditorWidgets::checkbox("Success Sound", &cfg.RewardsSound);
			{
				SubGroup snd(cfg.RewardsSound && !cfg.EditorSoundsMuted);
				Row::sliderFloat("Sound Volume", &cfg.RewardsVolume, 0.0f, 1.0f, "%.2f");
				cfg.RewardsVolume = std::clamp(cfg.RewardsVolume, 0.0f, 1.0f);
				// Each tone: its switch, and a Preview that plays it whatever
				// the switch says — hearing it is how you decide. Spelled out
				// rather than looped, so editor_help_audit sees every label.
				using HE::Ed::Rewards::Tone;
				EditorWidgets::checkbox("Save Sound", &cfg.RewardsSoundSave);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##save"))
					HE::Ed::Rewards::preview(ctx, Tone::SaveTick);
				EditorWidgets::checkbox("Build Sound", &cfg.RewardsSoundBuild);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##build"))
					HE::Ed::Rewards::preview(ctx, Tone::BuildChime);
				EditorWidgets::checkbox("Build Failed Sound", &cfg.RewardsSoundBuildFailed);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##failed"))
					HE::Ed::Rewards::preview(ctx, Tone::BuildFailed);
				EditorWidgets::checkbox("Import Sound", &cfg.RewardsSoundImport);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##import"))
					HE::Ed::Rewards::preview(ctx, Tone::ImportPop);
				// Topic 140's tones (EditorRewards.h, "The tones").
				EditorWidgets::checkbox("Compile Sound", &cfg.RewardsSoundCompile);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##compile"))
					HE::Ed::Rewards::preview(ctx, Tone::CompileClean);
				EditorWidgets::checkbox("Compile Failed Sound", &cfg.RewardsSoundCompileFailed);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##compilefailed"))
					HE::Ed::Rewards::preview(ctx, Tone::CompileFailed);
				EditorWidgets::checkbox("Commit Sound", &cfg.RewardsSoundCommit);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##commit"))
					HE::Ed::Rewards::preview(ctx, Tone::Commit);
				EditorWidgets::checkbox("Tutorial Sound", &cfg.RewardsSoundTutorial);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##tutorial"))
					HE::Ed::Rewards::preview(ctx, Tone::TourDone);
				EditorWidgets::checkbox("Problem Sound", &cfg.RewardsSoundProblem);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##problem"))
					HE::Ed::Rewards::preview(ctx, Tone::Problem);
				EditorWidgets::checkbox("Drag and Drop Sound", &cfg.RewardsSoundDragDrop);
				ImGui::SameLine();
				if (EditorWidgets::button("Preview##dragdrop"))
					HE::Ed::Rewards::previewDragCues(ctx);
			}
			ImGui::SeparatorText("Footer");
			EditorWidgets::checkbox("Show Progress", &cfg.RewardsShowProgress);
			{
				SubGroup prog(cfg.RewardsShowProgress);
				EditorWidgets::checkbox("Counter Tick", &cfg.RewardsCounterTick);
				EditorWidgets::checkbox("Recent Days Tooltip", &cfg.RewardsStreakTooltip);
			}
		}
		EditorWidgets::checkbox("Mute Editor Sounds", &cfg.EditorSoundsMuted);
		hint("A saved scene or asset, a finished build, an import, a clean compile, "
		     "a commit or push and the end of the tutorial say so for a "
		     "moment in the middle of the footer. Nothing opens, nothing takes focus, "
		     "and nothing waits for it. The sound is off unless you turn it on, and "
		     "works with or without the visual cue; the build, commit and problem "
		     "sounds only play while the editor is in the background. A new problem "
		     "rings the footer bell once (Problem Pulse). Show Progress adds today's builds and "
		     "your days in a row beside \"Ready\"; they are only kept on this "
		     "computer.");
	});

	row("notifications", "Feedback", [&]{
		// Read by the store every frame (EditorApplication pushes it), so a change
		// is live. The bell and its list are always there; this only decides
		// whether a notification may also interrupt.
		EditorWidgets::checkbox("Show Notification Popups", &cfg.NotificationPopups);
		hint("Important notifications appear as a small card in the bottom-right "
		     "corner for a few seconds, and critical ones as a dialog that waits to "
		     "be acknowledged. Turn this off and everything goes to the notification "
		     "centre (the bell in the footer) only: it still rings and counts, but "
		     "nothing opens over your work. Buttons such as Join or Retry are then "
		     "on the rows in the centre.");
	});

	if (mode == SettingsMode::QuickSettings && shown == 0)
		hint("Nothing pinned yet. Open Edit \xe2\x96\xb8 Preferences and press the star (\xe2\x98\x86) "
		     "next to the settings you want here.");
}

// ─── Preferences tab state ───────────────────────────────────────────────────

static Page s_page          = Page::EditorRenderer;
static bool s_openRequested = false;
// Frame stamp of the last drawn Source Control page (see sourceControlPageActive).
static int  s_scPageFrame   = -1;

void requestOpen()          { s_openRequested = true; }
void requestOpen(Page page) { s_openRequested = true; s_page = page; }
bool takeOpenRequest()
{
	const bool r = s_openRequested;
	s_openRequested = false;
	return r;
}
void requestOpenProjectPage(ProjectSettingsPanel::Page page)
{
	using P = ProjectSettingsPanel::Page;
	Page target = Page::ProjectGeneral;
	switch (page)
	{
	case P::General:         target = Page::ProjectGeneral;      break;
	case P::Application:     target = Page::ProjectApplication;  break;
	case P::RenderDefaults:  target = Page::ProjectWindow;       break;
	case P::Fonts:           target = Page::ProjectFonts;        break;
	case P::Permissions:     target = Page::ProjectPermissions;  break;
	case P::Quality:         target = Page::WorldQuality;        break;
	case P::Shadows:         target = Page::WorldShadows;        break;
	case P::VirtualTexture:  target = Page::WorldVirtualTexture; break;
	case P::Simulation:      target = Page::WorldSimulation;     break;
	case P::CollisionLayers: target = Page::WorldCollisionLayers; break;
	case P::AudioBuses:      target = Page::WorldAudioBuses;     break;
	case P::AntiCheat:       target = Page::OnlineAntiCheat;     break;
	case P::Multiplayer:     target = Page::OnlineMultiplayer;   break;
	}
	requestOpen(target);
}
bool sourceControlPageActive() { return s_scPageFrame == ImGui::GetFrameCount(); }

// ─── Source Control pages ────────────────────────────────────────────────────

namespace {

// GitHub setup inputs. No token among them: "Create & push" uses the GitHub
// sign-in.
char s_remoteUrl[512]  = "";
char s_ghRepoName[128] = "";
bool s_ghPrivate       = true;

// Standalone "store a token for this remote" form, for the hosts the GitHub
// sign-in does not cover (GitLab, Azure DevOps, GitHub Enterprise, self-hosted).
// The token buffer is wiped the moment it is handed off — it must not sit in
// static memory for the rest of the session.
char s_credHost[128]  = "";
char s_credUser[128]  = "";
char s_credToken[256] = "";
// The remote URL the host/user fields were seeded from, so a changed remote
// re-seeds them but the user's own edits survive a redraw.
std::string s_credSeededFrom;

// Host of a git remote URL: https://host/…, ssh://git@host/…, git@host:path.
std::string hostFromRemote(const std::string& url)
{
	std::string s = url;
	if (const auto scheme = s.find("://"); scheme != std::string::npos)
		s = s.substr(scheme + 3);
	if (const auto at = s.find('@'); at != std::string::npos)
		s = s.substr(at + 1);
	if (const auto cut = s.find_first_of("/:"); cut != std::string::npos)
		s = s.substr(0, cut);
	return s;
}

// An SSH remote authenticates with a key, not a token — storing one would do
// nothing at all, so the form says so instead of pretending to work.
bool isSshRemote(const std::string& url)
{
	if (url.rfind("ssh://", 0) == 0) return true;
	// scp-style (git@host:path) — an '@' before any '/' and no scheme.
	const auto at    = url.find('@');
	const auto slash = url.find('/');
	return url.find("://") == std::string::npos && at != std::string::npos &&
	       (slash == std::string::npos || at < slash);
}

// The username the host expects next to a personal access token. GitHub wants
// x-access-token, GitLab oauth2; everything else (Azure DevOps, Gitea, self-
// hosted) accepts any non-empty name, so the account name is the safe default.
const char* tokenUserFor(const std::string& host)
{
	if (host.find("github") != std::string::npos) return "x-access-token";
	if (host.find("gitlab") != std::string::npos) return "oauth2";
	return "";
}

// git identity form, pre-filled from whatever git already has so a user with
// only one of the two set does not have to retype the other.
char s_idName[128]   = {};
char s_idEmail[128]  = {};
bool s_idSeeded      = false;

void drawGitMessages(GitController* git)
{
	// Errors and the outcome of the last operation are both posted to the
	// notifications by GitController; only the busy state is drawn here.
	if (git->busyWithWork()) { ImGui::Spacing(); ImGui::TextDisabled("Working…"); }
}

// Repository half of the page: init, remote / GitHub setup, auto-push.
// Commit, push, pull and the change list stay in the Source Control window
// (View menu) — this page is the one-time setup, that window is the daily
// driver.
void drawRepositorySection(AppContext& ctx)
{
	// "Source Control/<label>" for everything below, the same trick the settings
	// catalogue uses. It has to be pushed HERE and not once for the whole panel:
	// the catalogue's own scope is "Preferences", and this page's "Private" is a
	// repository's visibility on GitHub, not a preference. The three entries this
	// page already had were written as "Preferences/…" and never resolved,
	// because at run time no scope is open on this path at all.
	HE::Ed::Help::Scope helpScope("Source Control");

	GitController* git = ctx.git;
	if (!git)
	{
		ImGui::TextDisabled("Source control is unavailable in this build.");
		return;
	}
	if (!ctx.projectLoaded)
	{
		ImGui::TextWrapped("Open a project to configure its repository, or clone one "
		                   "from your GitHub account as a new project.");
		ImGui::Spacing();
		if (EditorWidgets::button("Clone from GitHub...", ImVec2(240.0f, 0.0f)))
			GitCloneDialog::requestOpen();
		return;
	}
	// The setup below would be refused anyway (GitController::mayModify), so say
	// why instead of offering buttons that do nothing. Before the missing-git
	// line: with the server keeping the history, git is nothing to install.
	if (git->blockedByTeamServer())
	{
		ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextHeading);
		ImGui::TextWrapped("The team server keeps this project's history "
		                   "(Config/ProjectSettings.json, sourceControl), so the editor "
		                   "sets up no repository of its own here.");
		ImGui::PopStyleColor();
		return;
	}
	if (ctx.gitProbe && !ctx.gitProbe->gitFound)
	{
		// The install instructions are the section directly above this one, so
		// this only has to say why the repository controls are missing.
		ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::Warn);
		ImGui::TextWrapped("git was not found on this machine — install it above to "
		                   "put this project under source control.");
		ImGui::PopStyleColor();
		return;
	}
	if (git->blockedByCollabSession())
	{
		ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextHeading);
		ImGui::TextWrapped("You are a guest in a collaboration session. The host "
		                   "manages source control for this project — your changes "
		                   "reach the others through the session.");
		ImGui::PopStyleColor();
		return;
	}

	const HE::Sc::RepoStatus& st = git->status();

	if (!git->isRepo())
	{
		const bool lfs = ctx.gitProbe && ctx.gitProbe->lfsFound;
		ImGui::TextWrapped("This project is not in a git repository yet.");
		ImGui::Spacing();
		ImGui::TextWrapped("Initializing creates the repository with a generated "
		                   ".gitignore (engine output stays out) and .gitattributes "
		                   "(large binaries go through Git LFS).");
		if (!lfs)
		{
			ImGui::Spacing();
			ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::Warn);
			ImGui::TextWrapped("git-lfs was not found — the repository will work, "
			                   "but large assets will not be tracked through LFS "
			                   "until it is installed.");
			ImGui::PopStyleColor();
		}
		ImGui::Spacing();
		if (git->busyWithWork()) ImGui::BeginDisabled();
		if (EditorWidgets::button("Initialize Git repository", ImVec2(240.0f, 0.0f)))
			git->requestInit(lfs);
		if (git->busyWithWork()) ImGui::EndDisabled();
		drawGitMessages(git);
		return;
	}

	// ── Branch line ─────────────────────────────────────────────────────────
	if (st.detached)
		ImGui::TextColored(HE::Ed::Theme::Warn, "Detached HEAD");
	else
		ImGui::Text("Branch: %s", st.branch.empty() ? "(unknown)" : st.branch.c_str());
	if (!st.initialCommit && !st.upstream.empty())
	{
		ImGui::SameLine();
		ImGui::TextDisabled("(upstream: %s)", st.upstream.c_str());
	}

	// ── Remote ───────────────────────────────────────────────────────────────
	ImGui::Spacing();
	ImGui::SeparatorText("Remote");
	if (git->remoteUrl().empty())
	{
		// Two ways in: let the editor create the repository on GitHub, or
		// paste the URL of one that already exists (any provider).
		ImGui::TextWrapped("Create the repository on GitHub directly:");

		if (s_ghRepoName[0] == '\0' && !git->projectRoot().empty())
		{
			// Default to the project folder's name — right nearly always,
			// editable when not.
			const std::string def = git->projectRoot().filename().string();
			std::snprintf(s_ghRepoName, sizeof(s_ghRepoName), "%s", def.c_str());
		}
		ImGui::SetNextItemWidth(180.0f);
		ImGui::InputText("Name##gh", s_ghRepoName, sizeof(s_ghRepoName));
		EditorWidgets::helpForLabel("Name##gh");
		ImGui::SameLine();
		EditorWidgets::checkbox("Private", &s_ghPrivate);

		// The GitHub account (above) is the only way in: an empty token makes the
		// service read the sign-in from the credential helper itself.
		const bool signedIn = GitHubSignIn::account() == GitHubSignIn::Account::SignedIn;
		ImGui::BeginDisabled(git->busyWithWork() || !signedIn ||
		                     s_ghRepoName[0] == '\0' || st.initialCommit);
		if (EditorWidgets::primaryButton("Create & push", ImVec2(130.0f, 0.0f)))
			git->requestSetupGitHub(s_ghRepoName, s_ghPrivate, {});
		ImGui::EndDisabled();
		ImGui::SameLine();
		ImGui::TextDisabled(signedIn ? "Uses your GitHub sign-in."
		                             : "Sign in with GitHub above first.");
		if (st.initialCommit)
			ImGui::TextDisabled("Make the first commit before setting up the remote.");

		// The other direction: a repository that already exists on the account,
		// cloned into a new folder and opened as a project of its own. It does
		// not touch this one — which is why it is a button, not a third remote.
		ImGui::Spacing();
		ImGui::TextWrapped("Or clone one of your GitHub repositories as a new project:");
		if (EditorWidgets::button("Clone from GitHub...", ImVec2(240.0f, 0.0f)))
			GitCloneDialog::requestOpen();

		ImGui::Spacing();
		ImGui::TextWrapped("Or paste an existing repository URL (GitHub, GitLab, "
		                   "Azure DevOps):");
		ImGui::SetNextItemWidth(-90.0f);
		ImGui::InputTextWithHint("##remoteurl", "https://github.com/you/project.git",
		                         s_remoteUrl, sizeof(s_remoteUrl));
		ImGui::SameLine();
		ImGui::BeginDisabled(git->busyWithWork() || s_remoteUrl[0] == '\0');
		if (EditorWidgets::button("Set##remote"))
		{
			git->requestSetRemote(s_remoteUrl);
			s_remoteUrl[0] = '\0';
		}
		ImGui::EndDisabled();
	}
	else
	{
		ImGui::TextDisabled("origin: %s", git->remoteUrl().c_str());

		// Auto-push: commit lands on the remote in the same action. The
		// preference survives restarts — per user, not per project file, so
		// nothing project-visible changes for collaborators.
		//
		// Loading it (and the fetch schedule) is SourceControlPanel's job now:
		// this page is one of three places that need the values in the
		// controller, and three copies of the same lazy load is two too many.
		// The footer status runs every frame with a project open, so by the time
		// anyone gets here it has already happened.
		if (EditorWidgets::checkbox("Push automatically after each commit",
		                    &git->autoPushAfterCommit))
		{
			GlobalState::getInstance().setCustomConfigEntry(
				"GitAutoPushAfterCommit", git->autoPushAfterCommit);
		}

		// ── Background fetch ─────────────────────────────────────────────────
		// Deliberately separate from auto-push, and worded as what it does rather
		// than as "fetch": the reason to want it is that "3 behind" stops being
		// whatever was true when the project was opened. Nothing on disk moves,
		// which is exactly why this one is safe to automate and pulling is not.
		if (EditorWidgets::checkbox("Check the remote for new commits periodically",
		                    &git->autoFetch))
		{
			GlobalState::getInstance().setCustomConfigEntry("GitAutoFetch", git->autoFetch);
		}
		ImGui::TextDisabled("Runs git fetch in the background. Your files, your branch and "
		                    "your commits are untouched — only the \"ahead / behind\" "
		                    "counters become current.");

		ImGui::BeginDisabled(!git->autoFetch);
		ImGui::Indent();
		// Presets rather than a free number: the useful range is narrow, and the
		// one value nobody should be able to type is a small one.
		struct Interval { const char* label; int minutes; };
		static const Interval kIntervals[] = {
			{ "Every 5 minutes",  5  },
			{ "Every 15 minutes", 15 },
			{ "Every 30 minutes", 30 },
			{ "Every hour",       60 },
		};
		int current = std::max(GitController::kMinFetchMinutes, git->autoFetchMinutes);
		const char* preview = "Every 15 minutes";
		for (const Interval& i : kIntervals)
			if (i.minutes == current) preview = i.label;

		ImGui::SetNextItemWidth(200.0f);
		if (ImGui::BeginCombo("##autofetchinterval", preview))
		{
			for (const Interval& i : kIntervals)
			{
				if (ImGui::Selectable(i.label, i.minutes == current))
				{
					git->autoFetchMinutes = i.minutes;
					GlobalState::getInstance().setCustomConfigEntry("GitAutoFetchMinutes",
					                                                i.minutes);
				}
			}
			ImGui::EndCombo();
		}
		ImGui::Unindent();
		ImGui::EndDisabled();

		ImGui::Spacing();
		ImGui::TextDisabled("Commit, push and pull live in View \xe2\x96\xb8 Source Control.");
	}

	// ── Access token ─────────────────────────────────────────────────────────
	// For a pasted URL on a host the GitHub sign-in does not reach: GitLab,
	// Azure DevOps, GitHub Enterprise, anything self-hosted. A github.com remote
	// pushes and pulls with the sign-in (the account row above writes the very
	// entry this form would), so it gets no token field of its own.
	ImGui::Spacing();
	ImGui::SeparatorText("Access token");

	const std::string& remote = git->remoteUrl();
	if (remote.empty())
	{
		ImGui::TextDisabled("Configure a remote first — a token is stored per host.");
	}
	else if (isSshRemote(remote))
	{
		ImGui::TextWrapped("origin uses SSH, which authenticates with your SSH key. "
		                   "Access tokens apply to https:// remotes only.");
	}
	else if (hostFromRemote(remote) == HE::Sc::GitHubTokenStore::kHost)
	{
		ImGui::TextWrapped("origin is on github.com, which uses your GitHub sign-in "
		                   "(GitHub account, above) for pushing and pulling. No token "
		                   "to create by hand.");
	}
	else
	{
		if (s_credSeededFrom != remote)
		{
			s_credSeededFrom = remote;
			const std::string host = hostFromRemote(remote);
			std::snprintf(s_credHost, sizeof(s_credHost), "%s", host.c_str());
			std::snprintf(s_credUser, sizeof(s_credUser), "%s", tokenUserFor(host));
		}

		ImGui::TextWrapped("Store an access token for pushing and pulling. It goes "
		                   "straight to git's credential helper (the system keychain) "
		                   "and is never written to a project or engine file.");
		ImGui::Spacing();

		ImGui::TextUnformatted("Host");
		ImGui::SetNextItemWidth(-FLT_MIN);
		ImGui::InputText("##credhost", s_credHost, sizeof(s_credHost));

		ImGui::TextUnformatted("Username");
		ImGui::SetNextItemWidth(-FLT_MIN);
		ImGui::InputTextWithHint("##creduser", "your account name",
		                         s_credUser, sizeof(s_credUser));

		ImGui::TextUnformatted("Token");
		ImGui::SetNextItemWidth(-FLT_MIN);
		ImGui::InputTextWithHint("##credtoken", "Personal access token",
		                         s_credToken, sizeof(s_credToken),
		                         ImGuiInputTextFlags_Password);

		ImGui::Spacing();
		ImGui::BeginDisabled(git->busyWithWork() || s_credHost[0] == '\0' ||
		                     s_credUser[0] == '\0' || s_credToken[0] == '\0');
		if (EditorWidgets::primaryButton("Save token", ImVec2(140.0f, 0.0f)))
		{
			git->requestStoreCredential(s_credHost, s_credUser, std::string(s_credToken));
			// Wipe, not clear: the bytes must go, not just the length.
			std::fill(std::begin(s_credToken), std::end(s_credToken), '\0');
		}
		ImGui::EndDisabled();
		ImGui::TextDisabled("GitLab: a personal access token with write_repository. "
		                    "Azure DevOps: a PAT with Code (Read & write).");
	}

	drawGitMessages(git);
}

// Setup half of the page: install status (git, git-lfs), identity, credential
// helper — the same facts the startup "Source Control Not Ready" dialog
// reports, permanently visible and with a Recheck.
//
// Drawn above the repository section and outside its guards on purpose: these
// are machine-wide facts, and they are needed most in exactly the cases that
// make the repository section bail out (no project open, git missing).
void drawGitSetupSection(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Source Control");

	if (!ctx.gitProbe)
	{
		ImGui::TextDisabled("Checking git installation…");
		return;
	}
	const HE::Sc::GitProbe& p = *ctx.gitProbe;

	// ── git ──────────────────────────────────────────────────────────────────
	if (!p.gitFound)
	{
		ImGui::BulletText("git was not found.");
		ImGui::Indent();
		GitMissingDialog::drawGitInstallRemedy(ctx);
		ImGui::Unindent();
		ImGui::Spacing();
	}
	else
	{
		// Bullet() + TextWrapped rather than BulletText: ImGui draws a bullet's
		// text in one unwrapped run whatever wrap position is pushed, and this
		// line ends in an absolute path — "/usr/local/Cellar/git/2.39.5/bin/git"
		// is longer than the page is wide, and the part that gets cut off is the
		// part that answers "which git is it using?". The two render at the same
		// offsets, so only the wrapping changes. The bullets around this one carry
		// fixed sentences that fit, and stay as they are.
		ImGui::Bullet();
		ImGui::TextWrapped("git %s found%s.",
		                   p.gitVersion.empty() ? "(unknown version)" : p.gitVersion.c_str(),
		                   p.gitPath.empty() ? "" : (" at " + p.gitPath.string()).c_str());
	}

	// ── git-lfs ──────────────────────────────────────────────────────────────
	if (p.gitFound && !p.lfsFound)
	{
		ImGui::BulletText("Git LFS was not found.");
		ImGui::Indent();
		ImGui::TextWrapped(
			"Git LFS stores large binary files — meshes, textures, audio. Without "
			"it those would be committed straight into the repository, which most "
			"hosts reject above 100 MB per file and which makes every clone "
			"download the entire history of every asset.");
		GitMissingDialog::drawLfsInstallRemedy(ctx);
		ImGui::Unindent();
		ImGui::Spacing();
	}
	else if (p.lfsFound)
	{
		ImGui::BulletText("Git LFS %s found.", p.lfsVersion.c_str());
	}

	// ── identity ─────────────────────────────────────────────────────────────
	if (p.gitFound)
	{
		if (!s_idSeeded)
		{
			s_idSeeded = true;
			std::snprintf(s_idName,  sizeof(s_idName),  "%s", p.userName.c_str());
			std::snprintf(s_idEmail, sizeof(s_idEmail), "%s", p.userEmail.c_str());
		}
		if (p.identityConfigured)
		{
			// Same reason as the git bullet above: a name and an address, neither
			// of which this panel gets to choose the length of.
			ImGui::Bullet();
			ImGui::TextWrapped("Identity: %s <%s>", p.userName.c_str(), p.userEmail.c_str());
		}
		else
		{
			ImGui::BulletText("Your name and email are not set in git.");
			ImGui::Indent();
			ImGui::TextWrapped("git records who made each change and refuses to commit "
			                   "without them. This is set once, for all your projects.");
			ImGui::Spacing();

			const bool applying = ctx.gitIdentityApplying;
			if (applying) ImGui::BeginDisabled();
			ImGui::SetNextItemWidth(260.0f);
			ImGui::InputTextWithHint("##scname",  "Your Name",       s_idName,  sizeof(s_idName));
			ImGui::SetNextItemWidth(260.0f);
			ImGui::InputTextWithHint("##scemail", "you@example.com", s_idEmail, sizeof(s_idEmail));

			const bool usable = s_idName[0] != '\0' && s_idEmail[0] != '\0';
			if (!usable) ImGui::BeginDisabled();
			if (EditorWidgets::primaryButton("Save Identity") && ctx.setGitIdentity)
				ctx.setGitIdentity(s_idName, s_idEmail);
			if (!usable) ImGui::EndDisabled();
			if (applying) ImGui::EndDisabled();
			if (applying) { ImGui::SameLine(); ImGui::TextDisabled("Saving…"); }
			ImGui::Unindent();
			ImGui::Spacing();
		}
	}

	// ── credential helper ────────────────────────────────────────────────────
	if (p.gitFound && p.credentialHelper.empty())
	{
		ImGui::BulletText("No credential helper is configured.");
		ImGui::Indent();
		ImGui::TextDisabled("Only needed to push. Source control will offer to set "
		                    "this up when you sign in.");
		ImGui::Unindent();
	}

	ImGui::Spacing();
	if (EditorWidgets::button("Recheck##git") && ctx.recheckGit) ctx.recheckGit();
}

// The Source Control page: what git looks like on this machine, then what this
// project's repository looks like. One page because the second half is unusable
// until the first half is in order, and the first half is a two-line summary
// once it is.
void drawSourceControlPage(AppContext& ctx)
{
	// Both halves print things whose length nobody here chooses: an absolute
	// path to git, an identity, a remote URL ("origin: https://…").
	EditorWidgets::WrapText wrap;

	s_scPageFrame = ImGui::GetFrameCount();

	ImGui::SeparatorText("Git on this machine");
	drawGitSetupSection(ctx);

	// Between the two halves: it needs git (the first) and works without a
	// project (unlike the second). The only way in for github.com; the token
	// form further down is for GitLab, Azure DevOps and other hosts.
	ImGui::Spacing();
	ImGui::SeparatorText("GitHub account");
	GitHubSignIn::drawAccountRow(ctx, /*inlineFlow=*/false);

	// The open project's repository: init, remote, auto-push, large files.
	ImGui::Spacing();
	ImGui::SeparatorText("Repository");
	if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty())
		ImGui::TextDisabled("No project is open.");
	else
		drawRepositorySection(ctx);
}

// ─── Status page (Tools) ─────────────────────────────────────────────────────
// Every external thing the editor depends on, in one table, from the three
// background probes that already run at startup. Read-only by construction:
// nothing here installs, configures or changes anything, so it is safe to open
// at any time — the per-item remedies live on the pages that own them.

enum class StatusLevel { Ok, Warn, Missing, Checking };

ImVec4 statusColor(StatusLevel s)
{
	switch (s)
	{
	case StatusLevel::Ok:       return HE::Ed::Theme::Ok;
	case StatusLevel::Warn:     return HE::Ed::Theme::Warn;
	case StatusLevel::Missing:  return HE::Ed::Theme::Bad;
	case StatusLevel::Checking: break;
	}
	return HE::Ed::Theme::TextDim;
}

const char* statusMark(StatusLevel s)
{
	switch (s)
	{
	case StatusLevel::Ok:       return "OK";
	case StatusLevel::Warn:     return "!";
	case StatusLevel::Missing:  return "X";
	case StatusLevel::Checking: break;
	}
	return "...";
}

// One table row: name, coloured verdict, and the detail that makes the verdict
// actionable ("git 2.39.5 at /usr/bin/git" beats a green tick with no facts).
// `onFix` is the remedy this row leads to — a page to open, a dialog to show;
// leave it empty for rows that have nowhere useful to go.
void statusRow(const char* name, StatusLevel level, const std::string& detail,
               const std::function<void()>& onFix = {})
{
	// The same scope its only caller pushes. Redundant at run time, not on paper:
	// the coverage scan reads a file top to bottom, and this helper is defined
	// above the page that pushes it — so without this, "Fix" would be audited
	// under whatever scope happened to appear earlier in the file.
	HE::Ed::Help::Scope helpScope("Tool Status");

	ImGui::TableNextRow();
	ImGui::TableSetColumnIndex(0);
	ImGui::TextUnformatted(name);

	ImGui::TableSetColumnIndex(1);
	ImGui::TextColored(statusColor(level), "%s", statusMark(level));

	ImGui::TableSetColumnIndex(2);
	if (detail.empty()) ImGui::TextDisabled("—");
	else                ImGui::TextWrapped("%s", detail.c_str());

	ImGui::TableSetColumnIndex(3);
	// A jump only where there is somewhere useful to go — otherwise the column
	// fills with buttons that all lead to the same page saying the same thing.
	if (onFix && level != StatusLevel::Ok && level != StatusLevel::Checking)
	{
		ImGui::PushID(name);
		if (EditorWidgets::smallButton("Fix")) onFix();
		ImGui::PopID();
	}
}

// (The pages that edit the PROJECT — Application, Permissions, Fonts, Collision
// Layers — moved to ProjectSettingsPanel.cpp, the Project Settings tab.)

void drawStatusPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Tool Status");

	// Safe over the table below because ImGui resolves a 0.0f wrap position
	// against the current cell's column, not the window — so a Detail cell wraps
	// inside its own column and the fixed Tool/State/Fix columns are unaffected.
	// The router probe log at the foot needs it most: that is raw multi-line
	// output from a device on the network, and its longest line is nobody's
	// business but the router's.
	EditorWidgets::WrapText wrap;

#if defined(__APPLE__)
	ImGui::TextWrapped("Everything the editor needs from outside itself. Checked in "
	                   "the background at startup; nothing here changes any setting.");
#else
	// (The file type switch at the foot of the page is not built on macOS.)
	ImGui::TextWrapped("Everything the editor needs from outside itself. Checked in "
	                   "the background at startup; the rows change no setting. The one "
	                   "setting on this page, at the end, is the .heproj file type.");
#endif
	ImGui::Spacing();

	// The Claude rows are the one check that is not run at startup, so opening
	// this page is what starts them — which is also the only honest place for it,
	// since the check is a real connection attempt and costs seconds. Fires once:
	// the moment it finishes, claudeProbe stops being null and this is a no-op
	// until "Recheck all" is pressed.
	if (!ctx.claudeProbe && !ctx.claudeProbing && ctx.recheckClaude)
		ctx.recheckClaude();

	constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
	                                   ImGuiTableFlags_SizingStretchProp;
	if (ImGui::BeginTable("##statustable", 4, kFlags))
	{
		ImGui::TableSetupColumn("Tool",   ImGuiTableColumnFlags_WidthFixed, 150.0f);
		ImGui::TableSetupColumn("State",  ImGuiTableColumnFlags_WidthFixed, 34.0f);
		ImGui::TableSetupColumn("Detail", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("##fix",  ImGuiTableColumnFlags_WidthFixed, 44.0f);

		// Every row that can be fixed by installing something leads to the same
		// place: the setup dialog, opened on that tool's row. It asks for a fresh
		// probe first (the question being asked is "is it still missing?"). The
		// credential helper has no install behind it and stays on the Source
		// Control page, where it is configured.
		const auto openSourceControl = []{ s_page = Page::SourceControl; };
		const auto showSetup = [&ctx](ToolSetupDialog::Tool tool)
		{
			return [&ctx, tool]
			{
				if (ctx.recheckToolchain) ctx.recheckToolchain();
				if (ctx.recheckGit)       ctx.recheckGit();
				ToolSetupDialog::requestShow(tool);
			};
		};

		// ── Source control ───────────────────────────────────────────────────
		if (!ctx.gitProbe)
		{
			statusRow("git",              StatusLevel::Checking, "");
			statusRow("Git LFS",          StatusLevel::Checking, "");
			statusRow("git identity",     StatusLevel::Checking, "");
			statusRow("Credential helper",StatusLevel::Checking, "");
		}
		else
		{
			const HE::Sc::GitProbe& g = *ctx.gitProbe;
			statusRow("git", g.gitFound ? StatusLevel::Ok : StatusLevel::Missing,
			          g.gitFound
			              ? (g.gitVersion.empty() ? std::string("found") : g.gitVersion) +
			                (g.gitPath.empty() ? "" : " at " + g.gitPath.string())
			              : std::string("not found — source control is unavailable"),
			          showSetup(ToolSetupDialog::Tool::Git));

			// A warning, not an error: the repository works without LFS, it just
			// commits big binaries the wrong way.
			statusRow("Git LFS", g.lfsFound ? StatusLevel::Ok : StatusLevel::Warn,
			          g.lfsFound ? g.lfsVersion
			                     : std::string("not found — large assets would be committed "
			                                   "directly into the repository"),
			          showSetup(ToolSetupDialog::Tool::GitLfs));

			statusRow("git identity",
			          g.identityConfigured ? StatusLevel::Ok : StatusLevel::Warn,
			          g.identityConfigured ? g.userName + " <" + g.userEmail + ">"
			                               : std::string("user.name / user.email are not set — "
			                                             "commits will fail"),
			          showSetup(ToolSetupDialog::Tool::GitIdentity));

			statusRow("Credential helper",
			          g.credentialHelper.empty() ? StatusLevel::Warn : StatusLevel::Ok,
			          g.credentialHelper.empty()
			              ? std::string("none configured — needed to push without retyping a token")
			              : g.credentialHelper,
			          openSourceControl);
		}

		// ── C++ toolchain ────────────────────────────────────────────────────
		if (!ctx.toolchainProbe)
		{
			statusRow("cmake",        StatusLevel::Checking, "");
			statusRow("C++ compiler", StatusLevel::Checking, "");
		}
		else
		{
			const HE::hccg::ToolchainProbe& t = *ctx.toolchainProbe;
			statusRow("cmake", t.cmakeFound ? StatusLevel::Ok : StatusLevel::Missing,
			          t.cmakeFound ? t.cmakeVersion
			                       : std::string("not found — needed for C++ export codegen "
			                                     "and C++ projects"),
			          showSetup(ToolSetupDialog::Tool::Cmake));
			statusRow("C++ compiler", t.compilerFound ? StatusLevel::Ok : StatusLevel::Missing,
			          t.compilerFound ? t.compilerId : std::string("not found"),
			          showSetup(ToolSetupDialog::Tool::Compiler));
		}

		// ── Collaboration ────────────────────────────────────────────────────
		if (!ctx.routerProbe)
		{
			statusRow("Local network",     StatusLevel::Checking, "");
			statusRow("Router / UPnP",     StatusLevel::Checking, "");
			statusRow("IPv6",              StatusLevel::Checking, "");
			statusRow("Session directory", StatusLevel::Checking, "");
		}
		else
		{
			const HE::Net::RouterProbe& r = *ctx.routerProbe;

			statusRow("Local network",
			          r.localNetworkBlocked ? StatusLevel::Missing : StatusLevel::Ok,
			          r.localNetworkBlocked
			              ? std::string("this application may not talk to the local network — "
			                            "on macOS, allow it under Privacy & Security > Local Network")
			              : (r.gatewayV4.empty() ? std::string("no default gateway")
			                                     : "gateway " + r.gatewayV4));

			// Amber rather than red: without forwarding you can still JOIN a
			// session, and a global IPv6 address makes hosting work anyway.
			const bool forward = r.portForwardingAvailable();
			std::string routerDetail;
			if (forward)
			{
				routerDetail = r.upnpFound ? ("UPnP: " + r.upnpService) : std::string("NAT-PMP");
				if (r.upnpFound && r.natPmpFound) routerDetail += " + NAT-PMP";
				if (!r.externalIp.empty())        routerDetail += ", WAN " + r.externalIp;
			}
			else
			{
				routerDetail = "the router did not answer UPnP or NAT-PMP — hosting needs a "
				               "port forwarded by hand, or the feature enabled on the router";
			}
			statusRow("Router / UPnP", forward ? StatusLevel::Ok : StatusLevel::Warn,
			          routerDetail);

			if (r.carrierNat)
			{
				statusRow("Carrier NAT", StatusLevel::Warn,
				          "the router's own WAN address is private (CGNAT) — a port forward "
				          "on it cannot be reached from the internet");
			}

			statusRow("IPv6", r.globalIPv6.empty() ? StatusLevel::Warn : StatusLevel::Ok,
			          r.globalIPv6.empty()
			              ? std::string("no global address — hosting depends on IPv4 forwarding")
			              : r.globalIPv6 + (r.upnpV6Firewall ? " (router offers pinholes)" : ""));

			statusRow("Session directory",
			          r.httpsAvailable ? StatusLevel::Ok : StatusLevel::Missing,
			          r.httpsAvailable
			              ? std::string("HTTPS available — joining by session ID works")
			              : std::string("this build has no HTTPS backend — sessions can only be "
			                            "joined by address"));
		}

		// ── Remote control by Claude ─────────────────────────────────────────
		// Four rows rather than one, because they fail in four different ways and
		// only one of them is fixed by the button (plan §6.7). "Add to Claude"
		// can only ever report that a config line was written; whether a Claude
		// session actually reaches this editor is a different claim, and this is
		// the place that makes it — by running `claude mcp get`, which starts the
		// shim and performs the handshake for real.
		const auto openRemoteControl = []{ s_page = Page::RemoteControl; };

		if (!ctx.claudeProbe)
		{
			statusRow("Claude Code",       StatusLevel::Checking, "");
			statusRow("MCP shim",          StatusLevel::Checking, "");
			statusRow("Registered",        StatusLevel::Checking, "");
			statusRow("Claude connection", StatusLevel::Checking, "");
		}
		else
		{
			namespace Claude = HE::Ed::McpClaudeProbe;
			const Claude::Probe& c = *ctx.claudeProbe;

			statusRow("Claude Code", c.tools.claude.empty() ? StatusLevel::Missing
			                                                : StatusLevel::Ok,
			          c.tools.claude.empty()
			              ? std::string("not installed, or not where an installer puts it — "
			                            "without it this editor cannot be registered")
			              : c.tools.claude.string(),
			          openRemoteControl);

			// One row for both halves of "can the shim be started": an interpreter
			// without the script and a script without an interpreter are the same
			// dead end, and splitting them would put two rows on the page that are
			// never separately actionable.
			const bool shimOk = !c.tools.python.empty() && !c.tools.script.empty();
			statusRow("MCP shim", shimOk ? StatusLevel::Ok : StatusLevel::Missing,
			          shimOk ? c.tools.python.string() + " " + c.tools.script.string()
			                 : (c.tools.python.empty()
			                        ? std::string("no Python interpreter found — the bridge "
			                                      "needs none, the script that connects Claude "
			                                      "to it is Python")
			                        : std::string("he_mcp.py is not next to the editor — a "
			                                      "broken installation rather than a setting")),
			          openRemoteControl);

			StatusLevel regLevel = StatusLevel::Warn;
			switch (c.registration)
			{
			case Claude::Registration::Ok:      regLevel = StatusLevel::Ok;      break;
			case Claude::Registration::Missing: regLevel = StatusLevel::Missing; break;
			// Amber, not red: there IS an entry and Claude will start something.
			// It is the wrong something, which is worse to be told nothing about
			// and not the same as having nothing at all.
			case Claude::Registration::Stale:   regLevel = StatusLevel::Warn;    break;
			case Claude::Registration::Unknown: regLevel = StatusLevel::Warn;    break;
			}
			statusRow("Registered", regLevel, c.registrationDetail, openRemoteControl);

			// The row this whole section exists for. Green needs BOTH halves:
			// `claude` saying it connected, and this editor's own handshake
			// counter having moved while it said so. Without the second half a
			// second editor holding the same endpoint file would paint this row
			// green in the wrong window.
			StatusLevel linkLevel = StatusLevel::Warn;
			std::string linkDetail = c.linkDetail;
			if (c.link == Claude::Link::Connected)
			{
				if (c.authSeen)
				{
					linkLevel  = StatusLevel::Ok;
					linkDetail = "connected — " + (c.authClient.empty()
					                                   ? std::string("a client")
					                                   : c.authClient) +
					             " completed the handshake with THIS editor while the check ran";
				}
				else
				{
					linkLevel  = StatusLevel::Warn;
					linkDetail = "claude reports a connection, but no handshake reached this "
					             "editor — another editor on this machine may be holding the "
					             "endpoint file";
				}
			}
			else if (c.link == Claude::Link::Failed)
			{
				linkLevel = StatusLevel::Missing;
			}
			statusRow("Claude connection", linkLevel, linkDetail, openRemoteControl);
		}

		ImGui::EndTable();
	}

	// ── Footer: recheck + the collaboration caveat ───────────────────────────
	ImGui::Spacing();
	ImGui::Separator();
	const bool checking = !ctx.gitProbe || !ctx.toolchainProbe || !ctx.routerProbe ||
	                      ctx.claudeProbing;
	ImGui::BeginDisabled(checking);
	if (EditorWidgets::button("Recheck all"))
	{
		if (ctx.recheckGit)       ctx.recheckGit();
		if (ctx.recheckToolchain) ctx.recheckToolchain();
		if (ctx.recheckRouter)    ctx.recheckRouter();
		// Deliberately in here rather than on a button of its own: this is the
		// press somebody makes after switching Remote Control on or moving the
		// editor, and those are exactly the two things that change its answer.
		if (ctx.recheckClaude)    ctx.recheckClaude();
	}
	ImGui::EndDisabled();
	if (checking) { ImGui::SameLine(); ImGui::TextDisabled("Checking…"); }

	// Said plainly so a green row is not over-read: the only proof that an
	// inbound connection arrives is one arriving, which needs a live session.
	ImGui::Spacing();
	ImGui::TextWrapped("The router check is read-only — it asks what the router supports "
	                   "and never creates a port mapping. Whether an incoming connection "
	                   "really arrives is confirmed only once a session is open "
	                   "(View \xe2\x96\xb8 Collaboration).");

	// The counterpart for the Claude rows, and it says the opposite thing: that
	// check is NOT read-only. It starts the shim and opens a connection, which is
	// the only reason its verdict is worth anything — and worth saying out loud,
	// because somebody watching the footer will see a client appear.
	ImGui::Spacing();
	ImGui::TextWrapped("The Claude check is not read-only: it runs `claude mcp get`, which "
	                   "starts the shim and completes the handshake, so the footer briefly "
	                   "shows a connected client. That is what makes the row a measurement "
	                   "rather than a claim.");

	if (ctx.routerProbe && !ctx.routerProbe->detail.empty())
	{
		ImGui::Spacing();
		if (ImGui::TreeNode("Router probe log"))
		{
			ImGui::TextUnformatted(ctx.routerProbe->detail.c_str());
			ImGui::TreePop();
		}
	}

	// Folded away, and here for the one failure the rows above cannot word: a CLI
	// version that phrases its answer differently. Then the only useful thing on
	// the page is what it actually said.
	if (ctx.claudeProbe && !ctx.claudeProbe->console.empty())
	{
		ImGui::Spacing();
		if (ImGui::TreeNode("Claude check log"))
		{
			ImGui::TextUnformatted(ctx.claudeProbe->console.c_str());
			ImGui::TreePop();
		}
	}

	// ── File types ───────────────────────────────────────────────────────────
	// The editor registering .heproj for itself at start (HeprojRegistration.h). A
	// plain GlobalState entry like the Panels page's, read once at startup: turning
	// it on here also runs it now, so the effect is not "after the next restart".
	// macOS has no use for it (the Info.plist is the registration).
#if !defined(__APPLE__)
	ImGui::Spacing();
	ImGui::SeparatorText("File types");
	{
		GlobalState& gs = GlobalState::getInstance();
		bool on = gs.getCustomConfigBool(HeprojRegistration::kSettingKey, true);
		if (EditorWidgets::checkbox("Register .heproj with this editor", &on))
		{
			gs.setCustomConfigEntry(HeprojRegistration::kSettingKey, on);
			if (!gs.writeConfig())
				HE::Ed::notify(HE::Ed::NoteLevel::Important,
				               "Could not save the file type setting",
				               "The choice applies now, but this session's config file could "
				               "not be written \xe2\x80\x94 the next launch will use the old one.");
			if (on)
			{
				const HeprojRegistration::StartupReport report = HeprojRegistration::startAtStartup(true);
				if (report.result.outcome == HeprojRegistration::Outcome::LeftAlone)
					HE::Ed::notify(HE::Ed::NoteLevel::Info,
					               ".heproj project files open with " + report.result.detail +
					                   ", so the editor left the file type alone",
					               "To open them with the Horizon Editor instead, use \"Open with\" in "
					               "your file manager, or run the script in the editor's FileTypes folder.");
			}
		}
		EditorWidgets::hint("At every start the editor checks that double-clicking a .heproj opens it here, "
		                    "and sets that up for your user account if it does not (no administrator rights). "
		                    "It never replaces another application's choice, and it writes nothing when the "
		                    "registration is already right. The FileTypes folder next to the editor still has "
		                    "the scripts that do it by hand.");
	}
#endif
}

// The C++ toolchain had a page of its own here once. It said what the Status
// table's cmake and compiler rows already say, so the rows kept the facts and
// their Fix button opens the install dialog that carries the remedy.

// ─── Panels page (Editor) ────────────────────────────────────────────────────
// Settings of the editor's asset panels themselves, one heading per panel
// family: HorizonCode (the graph editor) and Widgets (the UI designer). A
// bespoke page rather than a catalog category: nothing here is engine state
// worth pinning to Quick Settings, and it persists through GlobalState rather
// than EditorConfig.

// Its own scope: this page is not the settings CATALOGUE (which keys by
// category) and not the tool status above it.
void drawPanelsPage()
{
	// Every explanation below is a full sentence and the tab is as wide as the
	// user left it.
	EditorWidgets::WrapText wrap;

	ImGui::SeparatorText("HorizonCode");
	ImGui::TextWrapped("How the graph editor's variable list spells a variable.");
	ImGui::Spacing();

	// Read back through the accessor every frame instead of keeping a page-local
	// copy: the radios then cannot disagree with what the graph editor is
	// actually drawing, whatever else wrote the value.
	HE::Ed::Help::Scope helpScope("Graph Appearance");
	const HcVariableStyle style = hcVariableStyle();

	const auto select = [](HcVariableStyle want)
	{
		GlobalState& gs = GlobalState::getInstance();
		gs.setCustomConfigEntry(kHcVariableDisplayKey, static_cast<int>(want));
		// Written now rather than left to the exit save: this is a look the user
		// picks once, and a session that ends in a crash should not hand it back
		// the look it just rejected. Which only holds if the write lands, so a
		// failure is said out loud instead of being discovered next launch.
		if (!gs.writeConfig())
			HE::Ed::notify(HE::Ed::NoteLevel::Important,
			               "Could not save the variable display setting",
			               "The choice applies now, but this session's config file could "
			               "not be written — the next launch will show the old look.");
	};

	// Two radios, not a combo: these are two APPEARANCES, and a closed combo
	// shows a name that tells the user nothing about what the list will become.
	// Hence a sentence under each — the choice is made before the click, not by
	// trying both.
	if (ImGui::RadioButton("Detailed", style == HcVariableStyle::Detailed) &&
	    style != HcVariableStyle::Detailed)
		select(HcVariableStyle::Detailed);
	EditorWidgets::helpForLabel("Detailed");
	ImGui::Indent();
	EditorWidgets::hint("The default. Name and type on two lines, with the type written "
	                    "out and coloured \xe2\x80\x94 \"Map<String, Bool>\", each part in "
	                    "its own pin colour.");
	ImGui::Unindent();

	ImGui::Spacing();

	if (ImGui::RadioButton("Compact", style == HcVariableStyle::Compact) &&
	    style != HcVariableStyle::Compact)
		select(HcVariableStyle::Compact);
	EditorWidgets::helpForLabel("Compact");
	ImGui::Indent();
	EditorWidgets::hint("Name and type on one line. Half the height per variable, so a "
	                    "long list stays readable without scrolling.");
	ImGui::Unindent();

	ImGui::Spacing();
	ImGui::SeparatorText("Widgets");
	HE::Ed::Help::Scope widgetScope("Widgets");
	bool runPreConstruct = widgetRunPreConstruct();
	if (EditorWidgets::checkbox("Run Pre Construct", &runPreConstruct))
	{
		GlobalState& gs = GlobalState::getInstance();
		gs.setCustomConfigEntry(kWidgetRunPreConstructKey, runPreConstruct);
		// Same reasoning as the variable display above: a look picked once is
		// written now, and a failed write is said out loud.
		if (!gs.writeConfig())
			HE::Ed::notify(HE::Ed::NoteLevel::Important,
			               "Could not save the Pre Construct setting",
			               "The choice applies now, but this session's config file could "
			               "not be written \xe2\x80\x94 the next launch will use the old one.");
	}
	ImGui::Indent();
	EditorWidgets::hint("Show what a widget's Pre Construct sets on the designer's canvas. "
	                    "Sandboxed and never saved \xe2\x80\x94 Details still shows the "
	                    "authored values.");
	ImGui::Unindent();
}

// ─── Navigation + page plumbing ──────────────────────────────────────────────

struct NavItem  { Page page; const char* label; };
struct NavGroup { const char* label; const NavItem* items; int count; };

constexpr NavItem kEditorItems[] = {
	{ Page::Appearance,  "Appearance" },
	{ Page::Viewport,    "Viewport" },
	{ Page::Input,       "Input" },
	{ Page::ProjectData, "Project Data" },
	{ Page::Feedback,    "Feedback" },
};
// What the viewport is drawn with on THIS machine: the editor's own renderer,
// and the graphics values — the user's own, or the open project's when it sets
// its own (one page, not one per owner).
constexpr NavItem kPreviewItems[] = {
	{ Page::EditorRenderer,  "Editor Renderer" },
	{ Page::ViewportQuality, "Graphics" },
	{ Page::Hardware,        "Hardware" },
};
constexpr NavItem kConnectionItems[] = {
	{ Page::SourceControl, "Source Control" },
	{ Page::Team,          "Team" },
	{ Page::RemoteControl, "Remote Control" },
};
constexpr NavItem kToolItems[] = {
	{ Page::Status, "Tool Status" },
};
// The open project's pages. Their labels come from ProjectSettingsPanel so the
// rail and the page heading cannot drift apart.
constexpr NavItem kProjectItems[] = {
	{ Page::ProjectGeneral,     "General" },
	{ Page::ProjectApplication, "Application" },
	{ Page::ProjectWindow,      "Game Window" },
	{ Page::ProjectFonts,       "Fonts" },
	{ Page::ProjectPermissions, "Permissions" },
};
constexpr NavItem kWorldItems[] = {
	{ Page::WorldQuality,        "Quality" },
	{ Page::WorldShadows,        "Shadows" },
	{ Page::WorldVirtualTexture, "Virtual Texture" },
	{ Page::WorldSimulation,     "Simulation" },
	{ Page::WorldCollisionLayers, "Collision Layers" },
	{ Page::WorldAudioBuses,     "Audio Buses" },
};
constexpr NavItem kOnlineItems[] = {
	{ Page::OnlineAntiCheat,   "Anti-Cheat" },
	{ Page::OnlineMultiplayer, "Multiplayer" },
};
constexpr NavGroup kNavGroups[] = {
	{ "Editor",                  kEditorItems,     IM_ARRAYSIZE(kEditorItems) },
	{ "Project",                 kProjectItems,    IM_ARRAYSIZE(kProjectItems) },
	{ "World",                   kWorldItems,      IM_ARRAYSIZE(kWorldItems) },
	{ "Online",                  kOnlineItems,     IM_ARRAYSIZE(kOnlineItems) },
	{ "Preview",                 kPreviewItems,    IM_ARRAYSIZE(kPreviewItems) },
	{ "Accounts & Connections",  kConnectionItems, IM_ARRAYSIZE(kConnectionItems) },
	{ "Tools",                   kToolItems,       IM_ARRAYSIZE(kToolItems) },
};

// The page of ProjectSettingsPanel a Preferences page draws, if it is one.
bool projectPageOf(Page p, ProjectSettingsPanel::Page& out)
{
	using P = ProjectSettingsPanel::Page;
	switch (p)
	{
	case Page::ProjectGeneral:      out = P::General;         return true;
	case Page::ProjectApplication:  out = P::Application;     return true;
	case Page::ProjectWindow:       out = P::RenderDefaults;  return true;
	case Page::ProjectFonts:        out = P::Fonts;           return true;
	case Page::ProjectPermissions:  out = P::Permissions;     return true;
	case Page::WorldQuality:        out = P::Quality;         return true;
	case Page::WorldShadows:        out = P::Shadows;         return true;
	case Page::WorldVirtualTexture: out = P::VirtualTexture;  return true;
	case Page::WorldSimulation:     out = P::Simulation;      return true;
	case Page::WorldCollisionLayers: out = P::CollisionLayers; return true;
	case Page::WorldAudioBuses:     out = P::AudioBuses;      return true;
	case Page::OnlineAntiCheat:     out = P::AntiCheat;       return true;
	case Page::OnlineMultiplayer:   out = P::Multiplayer;     return true;
	default:                        return false;
	}
}

// Engine-settings pages map onto one catalog category each; the rest have
// bespoke bodies. Null category = bespoke page.
const char* catalogCategory(Page p)
{
	switch (p)
	{
	case Page::Appearance:         return "Appearance";
	case Page::Feedback:           return "Feedback";
	case Page::Team:               return "Team";
	case Page::RemoteControl:      return "Remote Control";
	default:                       return nullptr;
	}
}

// The pages whose rows are picked by key and not by category. The Viewport page
// also carries the gamepad deadzones — their category ("Input") had no page at
// all, so they could only be reached through a Quick Settings pin — and the
// weather sound; the two Preview pages split the old Display / Post-Processing /
// Global Illumination / Effects pages by WHO the setting is for.
constexpr const char* kViewportRows[]       = { "camspeed", "weathersound" };
// Input: the pointer rows, then the gamepad (project-aware) and the keyboard below.
constexpr const char* kInputRows[]          = { "pointerinput" };
// Project Data: the content browser's cache and rescan, and the autosave.
constexpr const char* kProjectDataRows[]    = { "cpucache", "cbrefresh", "autosave" };
constexpr const char* kEditorRendererRows[] = { "backend", "vsync", "maxfps" };
constexpr const char* kViewportQualityRows[] = {
	"renderpath", "occlusion", "rvt", "aa", "gpuparticles",
	"bloom", "ssao", "dof", "motionblur",
	"ssr", "gi", "girefl",
};

bool pageRows(Page p, DrawOptions& out)
{
	switch (p)
	{
	case Page::Viewport:        out.rows = kViewportRows;        out.rowCount = IM_ARRAYSIZE(kViewportRows);        return true;
	case Page::Input:           out.rows = kInputRows;           out.rowCount = IM_ARRAYSIZE(kInputRows);           return true;
	case Page::ProjectData:     out.rows = kProjectDataRows;     out.rowCount = IM_ARRAYSIZE(kProjectDataRows);     return true;
	case Page::EditorRenderer:  out.rows = kEditorRendererRows;  out.rowCount = IM_ARRAYSIZE(kEditorRendererRows);  return true;
	case Page::ViewportQuality: out.rows = kViewportQualityRows; out.rowCount = IM_ARRAYSIZE(kViewportQualityRows); return true;
	default:                    return false;
	}
}

const char* pageTitle(Page p)
{
	for (const NavGroup& g : kNavGroups)
		for (int i = 0; i < g.count; ++i)
			if (g.items[i].page == p) return g.items[i].label;
	return "";
}

} // namespace

// ─── The Preferences tab ─────────────────────────────────────────────────────

void render(AppContext& ctx, const ImVec2& pos, const ImVec2& size)
{
	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(size);
	ImGui::Begin("##PreferencesTab", nullptr,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);

	// ── Left: category navigation ────────────────────────────────────────────
	// Its own shade, taller rows, and the active page marked with an accent bar
	// at the rail's edge — the way every settings sidebar this decade says
	// "you are here". The Selectable's own blue fill comes from the theme.
	ImGui::PushStyleColor(ImGuiCol_ChildBg, HE::Ed::Theme::warm(0.075f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 12.0f));
	ImGui::BeginChild("##prefnav", ImVec2(210.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding,
	                  ImGuiWindowFlags_NoScrollbar);
	ImGui::PopStyleVar();
	for (const NavGroup& group : kNavGroups)
	{
		if (&group != &kNavGroups[0]) { ImGui::Spacing(); ImGui::Spacing(); }
		if (ctx.fontSubheading) ImGui::PushFont(ctx.fontSubheading);
		ImGui::TextDisabled("%s", group.label);
		if (ctx.fontSubheading) ImGui::PopFont();
		ImGui::Spacing();
		for (int i = 0; i < group.count; ++i)
		{
			const NavItem& item = group.items[i];
			const bool active = s_page == item.page;
			ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
			ImGui::Indent(6.0f);
			if (ImGui::Selectable(item.label, active, 0,
			                      ImVec2(0.0f, ImGui::GetFrameHeight())))
				s_page = item.page;
			if (active)
			{
				const ImVec2 mn = ImGui::GetItemRectMin();
				const ImVec2 mx = ImGui::GetItemRectMax();
				ImGui::GetWindowDrawList()->AddRectFilled(
					ImVec2(mn.x - 6.0f, mn.y + 3.0f), ImVec2(mn.x - 3.0f, mx.y - 3.0f),
					HE::Ed::Theme::u32(HE::Ed::Theme::AccentHi), 2.0f);
			}
			ImGui::Unindent(6.0f);
			ImGui::PopStyleVar();
		}
	}
	ImGui::EndChild();
	ImGui::PopStyleColor();

	ImGui::SameLine();

	// ── Right: the selected page ─────────────────────────────────────────────
	ImGui::BeginChild("##prefcontent", ImVec2(0.0f, 0.0f));

	if (ctx.fontHeading) ImGui::PushFont(ctx.fontHeading);
	ImGui::TextUnformatted(pageTitle(s_page));
	if (ctx.fontHeading) ImGui::PopFont();
	ImGui::Separator();
	ImGui::Spacing();

	ProjectSettingsPanel::Page projectPage{};
	const bool isProjectPage = projectPageOf(s_page, projectPage);

	DrawOptions pageOptions;
	const bool  pickedByRows = !isProjectPage && pageRows(s_page, pageOptions);
	if (!pickedByRows) pageOptions.category = catalogCategory(s_page);
	const bool  settingsPage = !isProjectPage && (pickedByRows || pageOptions.category != nullptr);

	// Body scrolls on its own so the footer row below stays put.
	const float footerH = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
	ImGui::BeginChild("##prefbody", ImVec2(0.0f, -footerH));
	if (isProjectPage)
		ProjectSettingsPanel::drawPage(ctx, projectPage);
	else if (settingsPage)
	{
		// The Team page leads with the team server and the sign-in, which are
		// not catalog settings (nothing to pin, a password in a field); the
		// session settings below them are.
		if (s_page == Page::Team && ctx.team)
		{
			EditorWidgets::WrapText wrap;
			TeamView::drawSettings(*ctx.team,
			                       { &ctx.editorConfig.CollabRelayAddress,
			                         &ctx.editorConfig.TeamName,
			                         &ctx.editorConfig.TeamMember },
			                       TeamView::editorForm());
			ImGui::Spacing();
			ImGui::SeparatorText("Sessions");
		}
		EditorWidgets::hint("Press the star (\xe2\x98\x86) next to a setting to keep it in the Quick Settings "
		                    "panel next to the viewport.");
		ImGui::Spacing();
		if (s_page == Page::ViewportQuality)
		{
			HE::Ed::Help::Scope helpScope("Viewport Quality");
			ProjectSettingsPanel::drawGraphics(ctx, pageOptions.rows, pageOptions.rowCount);
		}
		else
			DrawEngineSettings(ctx, SettingsMode::Preferences, pageOptions);
		// The bespoke halves of two merged pages, below their rows.
		if (s_page == Page::Appearance)
		{
			ImGui::Spacing();
			drawPanelsPage();
		}
		else if (s_page == Page::Input)
		{
			ImGui::Spacing();
			ImGui::SeparatorText("Gamepad");
			ProjectSettingsPanel::drawGamepad(ctx);
			ImGui::Spacing();
			ImGui::SeparatorText("Keyboard shortcuts");
			ShortcutsPage::draw();
		}
	}
	else if (s_page == Page::SourceControl) drawSourceControlPage(ctx);
	else if (s_page == Page::Status)      drawStatusPage(ctx);
	else if (s_page == Page::Hardware)    HardwarePage::draw();
	ImGui::EndChild();

	// ── Footer ───────────────────────────────────────────────────────────────
	ImGui::Separator();
	// Outside the pages, so no page's scope is open here any more.
	HE::Ed::Help::Scope footerScope("Preferences");
	if (settingsPage)
	{
		EditorConfig& cfg = ctx.editorConfig;
		if (EditorWidgets::button("Restore Defaults"))
		{
			cfg.UiFontScale       = 1.0f;
			cfg.EditorCameraSpeed = 6.0f;
			cfg.KeepCPUAssets     = false;
			cfg.ContentBrowserRefreshRate = 60;
			cfg.AutoLodOnImport   = false;
			cfg.LandscapeFarBake  = 1;
			cfg.AutosaveEnabled     = true;
			cfg.AutosaveIntervalSec = 60;
			cfg.RewardsEnabled       = true;
			cfg.RewardsVisual        = true;
			cfg.RewardsCheckMark     = true;
			cfg.RewardsLightEdge     = true;
			cfg.RewardsMomentCompile  = true;
			cfg.RewardsMomentCommit   = true;
			cfg.RewardsMomentTutorial = true;
			cfg.RewardsTabCheck      = true;
			cfg.RewardsImportHighlight = true;
			cfg.RewardsReducedMotion = 0;
			cfg.RewardsSound         = false;
			cfg.RewardsVolume        = 0.5f;
			cfg.RewardsSoundSave        = true;
			cfg.RewardsSoundBuild       = true;
			cfg.RewardsSoundBuildFailed = true;
			cfg.RewardsSoundImport      = true;
			cfg.RewardsSoundCompile       = true;
			cfg.RewardsSoundCompileFailed = true;
			cfg.RewardsSoundCommit        = true;
			cfg.RewardsSoundTutorial      = true;
			cfg.RewardsSoundProblem       = true;
			cfg.RewardsSoundDragDrop      = true;
			cfg.RewardsProblemPulse       = true;
			cfg.NotificationPopups        = true;
			cfg.RewardsShowProgress  = true;
			cfg.RewardsCounterTick   = true;
			cfg.RewardsStreakTooltip = true;
			cfg.EditorSoundsMuted    = false;
			cfg.BloomEnabled     = true;
			cfg.BloomThreshold    = 1.0f;
			cfg.BloomIntensity    = 0.6f;
			cfg.SSAOEnabled       = true;
			cfg.SSAORadius        = 0.5f;
			cfg.SSAOIntensity     = 1.0f;
			cfg.SSAOMethod        = 0;
			cfg.GpuParticles      = true;
			cfg.ParticleDensity   = 1.0f;
			cfg.WeatherSoundInEditor = true;
			cfg.CollabLanDiscovery = true;
			// Restore Defaults is the one path that can move CollabSyncLargeAssets
			// without touching its (disabled) checkbox, so it has to honour the same
			// lock: a running session would silently switch to a rule its peers did
			// not join under, which is exactly the split-project state the checkbox
			// is greyed out to avoid. Outside a session it resets like everything
			// else — off, because the big media is opt-in.
			if (!(ctx.collab && ctx.collab->largeAssetSyncLocked())) cfg.CollabSyncLargeAssets = false;
			// The ceiling has no such lock — it is a local bound, not a rule the
			// peers joined under — so it resets unconditionally, to the same 64 MB
			// the session config carries as its own default (Config::maxAssetBytes,
			// which is the asset ceiling now — the join snapshot keeps its own).
			cfg.CollabMaxAssetMB  = 64;
			// Peer-to-peer, no team server. A session already running stays on
			// the relay it started with, and a signed-in team connection on the
			// server it signed in with (the page shows that one, not this field);
			// the setting is read at the next host, join or sign-in. Team and
			// member names are not settings but who you are, and stay.
			cfg.CollabRelayAddress.clear();
			// Remote control goes back OFF, unconditionally and whatever it is
			// doing right now. Every other setting here resets to "what a fresh
			// editor does"; for this one that default is also the security model's
			// first line, so it is the last thing that should survive a reset —
			// "Restore Defaults" leaving a listener open would be the exact
			// surprise the default-off exists to prevent. The frame loop closes
			// the socket on the next pump; a client on it is disconnected, which
			// is the intended meaning of the button.
			cfg.McpServerEnabled  = false;
			cfg.McpPort           = 0;
			if (ctx.editorCamera) ctx.editorCamera->setFlySpeed(cfg.EditorCameraSpeed);
		}
		ImGui::SameLine();
	}
	ImGui::TextDisabled(isProjectPage
		? "Project settings are saved the moment an edit ends."
		: "Preferences are saved when the editor exits.");

	ImGui::EndChild();
	ImGui::End();
}
#endif // HE_IMGUI_ENABLED

} // namespace EditorSettingsPanel
