#include "doctest.h"
#include "ImGuiSoftwareRaster.h"
#include "TestFsUtil.h"

#include "ProjectSettingsPanel.h"
#include "EditorGraphics.h"
#include <functional>
#include "EditorApplication.h"   // AppContext
#include "EditorSelection.h"
#include "EditorTheme.h"
#include "EditorWidgets.h"
#include "ProjectManager.h"
#include <Project/ProjectSettings.h>

#include <imgui.h>
#include <imgui_internal.h>   // GetHoveredID: which item the pointer is on

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

// ── The project pages of Preferences, driven headless ────────────────────────────────
// The tab is a rail and a dozen pages over a real ProjectData. What can be
// checked without a person: that every page draws over a real project (and
// that none of them writes a settings file merely by being LOOKED at — a
// project that never touched its settings must not grow one), and that one
// real edit — the first checkbox of Project ▸ Game Window — reaches
// Config/ProjectSettings.json through the ProjectManager. With HE_UI_DUMP_DIR
// set every page is written out as well (scripts/he_uishot.py turns them into
// PNGs), which is how the layout was looked at.

using namespace HE::Ed;

namespace
{
	constexpr int W = 900, H = 620;

	struct Harness
	{
		Harness()
		{
			ImGui::CreateContext();
			ImGuiIO& io = ImGui::GetIO();
			io.DisplaySize = ImVec2(float(W), float(H));
			io.DeltaTime   = 1.0f / 60.0f;
			io.IniFilename = nullptr;
			io.LogFilename = nullptr;
			io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
			io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
#ifdef HE_EDITOR_DEPS_DIR
			const std::string font = std::string(HE_EDITOR_DEPS_DIR) + "/Fonts/Roboto_Condensed-Bold.ttf";
			if (std::FILE* f = std::fopen(font.c_str(), "rb"))
			{
				std::fclose(f);
				ImFontConfig cfg;
				cfg.OversampleH = 2;
				cfg.OversampleV = 2;
				io.FontDefault = io.Fonts->AddFontFromFileTTF(font.c_str(), 15.0f, &cfg);
			}
#endif
			applyHorizonDarkTheme();
		}
		~Harness() { ImGui::DestroyContext(); }
	};

	// Everything AppContext insists on being given. The tab reads
	// projectManager; the rest is here because the struct has no defaults for
	// its references.
	struct ContextBits
	{
		EditorConfig    config;
		bool            vsync = false;
		std::string     backendName = "Software";
		EditorSelection selection;
		std::string     scenePath;
		bool            exitRequested = false, projectLoaded = true;
		bool            refreshPending = false, refreshDone = false;
		int   fpsOffset = 0, fpsCount = 0;
		float fpsAccum = 0.0f, smoothFps = 0.0f;
		std::vector<AppContext::EditorTab> tabs;
		int   activeTab = 0;
		float cbTreeWidth = 200.0f;
		int   hubPreset = 0, hubLang = 0;
		bool  hubFx = false;
		std::string hubCreateError, hubOpenError;
		int   hubRemoveIndex = -1;
		bool  hubRemoveRequested = false;
		std::string dirResult, fileResult;
		bool  dirReady = false, fileReady = false;

		AppContext make(ProjectManager& pm)
		{
			AppContext ctx{
				.editorConfig          = config,
				.vsync                 = vsync,
				.backendName           = backendName,
				.selection             = selection,
				.currentScenePath      = scenePath,
				.exitRequested         = exitRequested,
				.projectLoaded         = projectLoaded,
				.contentRefreshPending = refreshPending,
				.contentRefreshDone    = refreshDone,
				.fpsHistoryOffset      = fpsOffset,
				.fpsAccum              = fpsAccum,
				.fpsAccumCount         = fpsCount,
				.smoothFps             = smoothFps,
				.tabs                  = tabs,
				.activeTab             = activeTab,
				.cbTreeWidth           = cbTreeWidth,
				.hubSelectedPreset     = hubPreset,
				.hubSelectedLang       = hubLang,
				.hubAdvancedShaderFx   = hubFx,
				.hubCreateError        = hubCreateError,
				.hubOpenError          = hubOpenError,
				.hubRemoveIndex        = hubRemoveIndex,
				.hubRemoveRequested    = hubRemoveRequested,
				.pendingDirResult      = dirResult,
				.pendingDirReady       = dirReady,
				.pendingFileResult     = fileResult,
				.pendingFileReady      = fileReady,
			};
			ctx.projectManager = &pm;
			return ctx;
		}
	};

	// What the window draws: a project page's body, or one of the two shared rows
	// blocks (Preferences ▸ Graphics / Input), each in a window of its own — the
	// Preferences rail and heading are EditorSettingsPanel's and not under test.
	std::function<void(AppContext&)> g_body;

	// One frame of the page filling the display, with the pointer where the
	// caller put it. Returns the id ImGui says the pointer is on.
	ImGuiID frame(AppContext& ctx, bool mouseDown, he_ui::Image* shot = nullptr)
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, mouseDown);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("##projectpage", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
			ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
		if (g_body) g_body(ctx);
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
		const ImGuiID hovered = ImGui::GetHoveredID();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), W, H);
		return hovered;
	}

	ImGuiID idAt(AppContext& ctx, float x, float y)
	{
		ImGui::GetIO().AddMousePosEvent(x, y);
		frame(ctx, false);
		return frame(ctx, false);
	}

	void clickAt(AppContext& ctx, float x, float y)
	{
		ImGui::GetIO().AddMousePosEvent(x, y);
		frame(ctx, false);
		frame(ctx, false);
		frame(ctx, true);
		frame(ctx, false);
		frame(ctx, false);
	}

	// Show a page the way EditorUI would: raise the request and consume it, then
	// draw the page's body.
	void showPage(ProjectSettingsPanel::Page page)
	{
		ProjectSettingsPanel::requestOpen(page);
		ProjectSettingsPanel::takeOpenRequest();
		g_body = [page](AppContext& c) { ProjectSettingsPanel::drawPage(c, page); };
	}
	void showGraphics()
	{
		g_body = [](AppContext& c)
		{
			const auto rows = EditorGraphics::postProcessingRows();
			ProjectSettingsPanel::drawGraphics(c, rows.keys, rows.count);
		};
	}
	void showGamepad()
	{
		g_body = [](AppContext& c) { ProjectSettingsPanel::drawGamepad(c); };
	}

	struct Item { ImGuiID id; float mid; };

	// Every distinct item the pointer crosses walking DOWN at x. The page is a
	// child window, and the space between two controls is the child itself —
	// ImGui reports its id as hovered there — so anything seen more than once
	// is background and dropped.
	std::vector<Item> itemsDown(AppContext& ctx, float x, float y0, float y1)
	{
		std::vector<Item> raw;
		ImGuiID last = 0; float start = y0;
		for (float y = y0; y < y1; y += 2.0f)
		{
			const ImGuiID id = idAt(ctx, x, y);
			if (id == last) continue;
			if (last != 0) raw.push_back({ last, (start + y - 2.0f) * 0.5f });
			last = id; start = y;
		}
		if (last != 0) raw.push_back({ last, (start + y1) * 0.5f });
		std::vector<Item> out;
		for (const Item& it : raw)
		{
			int n = 0;
			for (const Item& o : raw) n += o.id == it.id;
			if (n == 1) out.push_back(it);
		}
		return out;
	}

	constexpr std::uint8_t kBgR = 20, kBgG = 18, kBgB = 15;

	// The page fills the window: its controls start at the window padding.
	constexpr float kPageX = 16.0f;
	// The project pages lay their rows out in a label column (Row::InlineLabels):
	// on a page this wide the column is at its 190 px cap, and every control,
	// a checkbox included, starts right of it.
	constexpr float kControlX = kPageX + 190.0f;
}

TEST_CASE("project settings ui: every page draws over a real project, and looking writes nothing")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	const auto settingsFile = HE::projectSettingsPath(pm.projectRoot());

	ContextBits bits;
	AppContext ctx = bits.make(pm);

	using P = ProjectSettingsPanel::Page;
	// Fonts is left out on purpose: its page asks the shared UI font whether
	// the project's weight is live, which bakes the atlas in this process —
	// and test_ui_font_weight has to be the one run that bakes it.
	const struct { P page; const char* name; } pages[] = {
		{ P::General,         "general" },
		{ P::Application,     "application" },
		{ P::Permissions,     "permissions" },
		{ P::AntiCheat,       "anti-cheat" },
		{ P::Multiplayer,     "multiplayer" },
		{ P::RenderDefaults,  "render-defaults" },
		{ P::Quality,         "quality" },
		{ P::Shadows,         "shadows" },
		{ P::Simulation,      "physics" },
		{ P::CollisionLayers, "collision-layers" },
		{ P::AudioBuses,      "audio-buses" },
	};
	const char* dump = std::getenv("HE_UI_DUMP_DIR");
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (const auto& pg : pages)
	{
		showPage(pg.page);
		he_ui::Image img;
		for (int i = 0; i < 4; ++i) frame(ctx, false, i == 3 ? &img : nullptr);
		REQUIRE(img.valid());
		// A page with a hint and at least one control is thousands of inked pixels.
		CHECK_MESSAGE(img.inkedPixels(kBgR, kBgG, kBgB) > 1500, pg.name);
		if (dump && *dump)
			he_ui::writeBmp(img, std::string(dump) + "/project-settings-" + pg.name + ".bmp");
	}
	// The two shared rows blocks draw over a project too, without writing.
	for (const auto& shared : { std::pair<const char*, void (*)()>{ "graphics", showGraphics },
	                            std::pair<const char*, void (*)()>{ "gamepad",  showGamepad } })
	{
		shared.second();
		he_ui::Image img;
		for (int i = 0; i < 4; ++i) frame(ctx, false, i == 3 ? &img : nullptr);
		REQUIRE(img.valid());
		CHECK_MESSAGE(img.inkedPixels(kBgR, kBgG, kBgB) > 1000, shared.first);
	}
	CHECK_FALSE(std::filesystem::exists(settingsFile));
	CHECK(pm.currentProject().settings.isDefault());

	he_test::removeAllQuiet(dir);
}

TEST_CASE("project settings ui: the first edit on Game Window lands in Config/ProjectSettings.json")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_edit";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	const auto settingsFile = HE::projectSettingsPath(pm.projectRoot());

	ContextBits bits;
	AppContext ctx = bits.make(pm);
	showPage(ProjectSettingsPanel::Page::RenderDefaults);
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 3; ++i) frame(ctx, false);

	// Down the control column: the first control is "Use the editor's
	// settings", and the checkbox square is the first thing in its cell.
	const std::vector<Item> items = itemsDown(ctx, kControlX + 8.0f, 40.0f, float(H) - 40.0f);
	REQUIRE_MESSAGE(!items.empty(), "no control found down the Render Defaults page");
	REQUIRE(pm.currentProject().settings.renderDefaults.useEditorSettings);

	clickAt(ctx, kControlX + 8.0f, items[0].mid);
	CHECK_FALSE(pm.currentProject().settings.renderDefaults.useEditorSettings);
	REQUIRE(std::filesystem::exists(settingsFile));

	// …and the file, read back through a fresh manager, says so.
	ProjectManager again;
	REQUIRE(again.loadProject(pm.currentProject().path));
	CHECK_FALSE(again.currentProject().settings.renderDefaults.useEditorSettings);

	he_test::removeAllQuiet(dir);
}

TEST_CASE("project settings ui: ticking Enable anti-cheat on Game > Anti-Cheat lands in Config/ProjectSettings.json")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_anticheat";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	const auto settingsFile = HE::projectSettingsPath(pm.projectRoot());

	ContextBits bits;
	AppContext ctx = bits.make(pm);
	showPage(ProjectSettingsPanel::Page::AntiCheat);
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 3; ++i) frame(ctx, false);

	// Down the control column: the first control is "Enable anti-cheat", and
	// the checkbox square is the first thing in its cell.
	const std::vector<Item> items = itemsDown(ctx, kControlX + 8.0f, 40.0f, float(H) - 40.0f);
	REQUIRE_MESSAGE(!items.empty(), "no control found down the Anti-Cheat page");
	REQUIRE_FALSE(pm.currentProject().settings.antiCheat.enabled);

	clickAt(ctx, kControlX + 8.0f, items[0].mid);
	CHECK(pm.currentProject().settings.antiCheat.enabled);
	REQUIRE(std::filesystem::exists(settingsFile));

	// The file, read back through a fresh manager, says so — and the policy
	// defaults it carries are the plan's, log included.
	ProjectManager again;
	REQUIRE(again.loadProject(pm.currentProject().path));
	CHECK(again.currentProject().settings.antiCheat.enabled);
	CHECK((again.currentProject().settings.antiCheat.policyHard & HE::ProjectAntiCheatSettings::Kick) != 0);
	CHECK((again.currentProject().settings.antiCheat.policySuspect & HE::ProjectAntiCheatSettings::Log) != 0);

	he_test::removeAllQuiet(dir);
}

// The policy grid and the rules table sit below the fold at this height, and
// the rules table only exists once a rule does — so the default dump above
// never draws it. Here one rule is put in the model and the body scrolled to
// the bottom, which is also how the two tables were looked at.
TEST_CASE("project settings ui: the Anti-Cheat page draws its policy grid and a rules row")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_anticheat_tables";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	pm.currentProject().settings.antiCheat.rules = { { "Damage", 0.0f, 100.0f, 300.0f, "suspect" } };

	ContextBits bits;
	AppContext ctx = bits.make(pm);
	showPage(ProjectSettingsPanel::Page::AntiCheat);
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	he_ui::Image above;
	for (int i = 0; i < 3; ++i) frame(ctx, false, i == 2 ? &above : nullptr);
	REQUIRE(above.valid());

	// Scroll the page window to its end; it is found by name.
	for (ImGuiWindow* w : GImGui->Windows)
		if (w->Name && std::strstr(w->Name, "##projectpage"))
			ImGui::SetScrollY(w, w->ScrollMax.y);
	he_ui::Image below;
	for (int i = 0; i < 3; ++i) frame(ctx, false, i == 2 ? &below : nullptr);
	REQUIRE(below.valid());
	// A different picture: the scroll happened and the lower half has content
	// of its own (a grid of boxes, a table row, a button) rather than blank.
	CHECK(below.inkedPixels(kBgR, kBgG, kBgB) > 4000);
	CHECK(below.inkedPixels(kBgR, kBgG, kBgB) != above.inkedPixels(kBgR, kBgG, kBgB));
	if (const char* dump = std::getenv("HE_UI_DUMP_DIR"); dump && *dump)
		he_ui::writeBmp(below, std::string(dump) + "/project-settings-anti-cheat-tables.bmp");

	// Looking is not editing: no file, and the rule is still the one put in.
	CHECK_FALSE(std::filesystem::exists(HE::projectSettingsPath(pm.projectRoot())));
	REQUIRE(pm.currentProject().settings.antiCheat.rules.size() == 1);
	CHECK(pm.currentProject().settings.antiCheat.rules[0].name == "Damage");

	he_test::removeAllQuiet(dir);
}

// The graphics pages are the Preferences rows over a scratch config: switching
// the project's own graphics on captures what the editor shows into the block,
// and an edit of a row below it lands in the file.
TEST_CASE("project settings ui: Graphics - switching graphics on writes the block, and the config stays the user's")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_gfx";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	const auto settingsFile = HE::projectSettingsPath(pm.projectRoot());

	ContextBits bits;
	bits.config.BloomIntensity = 1.25f;        // the user's value, not the default
	AppContext ctx = bits.make(pm);
	showGraphics();
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 3; ++i) frame(ctx, false);

	const std::vector<Item> items = itemsDown(ctx, kPageX + 8.0f, 4.0f, float(H) - 40.0f);
	REQUIRE_MESSAGE(!items.empty(), "no control found down the Graphics rows");
	REQUIRE_FALSE(pm.currentProject().settings.graphics.enabled);

	clickAt(ctx, kPageX + 8.0f, items[0].mid);
	const HE::ProjectGraphics& g = pm.currentProject().settings.graphics;
	CHECK(g.enabled);
	CHECK(g.bloomIntensity == doctest::Approx(1.25f));   // started from what the editor showed
	REQUIRE(std::filesystem::exists(settingsFile));

	ProjectManager again;
	REQUIRE(again.loadProject(pm.currentProject().path));
	CHECK(again.currentProject().settings.graphics.enabled);
	CHECK(again.currentProject().settings.graphics.bloomIntensity == doctest::Approx(1.25f));

	// The page edits a scratch copy: the editor's own config is untouched.
	CHECK(bits.config.BloomIntensity == doctest::Approx(1.25f));

	he_test::removeAllQuiet(dir);
}

TEST_CASE("project settings ui: Input - switching the project's deadzones on starts from the editor's")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_input";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));

	ContextBits bits;
	bits.config.GamepadStickDeadzone = 0.3f;
	AppContext ctx = bits.make(pm);
	showGamepad();
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 3; ++i) frame(ctx, false);

	const std::vector<Item> items = itemsDown(ctx, kPageX + 8.0f, 4.0f, float(H) - 40.0f);
	REQUIRE_MESSAGE(!items.empty(), "no control found down the Gamepad rows");
	REQUIRE_FALSE(pm.currentProject().settings.input.enabled);

	clickAt(ctx, kPageX + 8.0f, items[0].mid);
	CHECK(pm.currentProject().settings.input.enabled);
	CHECK(pm.currentProject().settings.input.stickDeadzone == doctest::Approx(0.3f));
	CHECK(std::filesystem::exists(HE::projectSettingsPath(pm.projectRoot())));

	he_test::removeAllQuiet(dir);
}

// ── World ▸ Quality ──────────────────────────────────────────────────────────
// The preset and the regulators it is made of. What a person would check: the
// page shows the preset the values hold (Ultra here, with the extra rows the
// effects it switches on bring), one edit on a project that does not set its own
// graphics yet starts from the editor's values and turns the block on, and the
// file says so after a reload. Both halves of the page are written out with
// HE_UI_DUMP_DIR, since the display is shorter than the page.

namespace
{
	float g_qualityScroll = -1.0f;

	void showQualityPage()
	{
		ProjectSettingsPanel::requestOpen(ProjectSettingsPanel::Page::Quality);
		ProjectSettingsPanel::takeOpenRequest();
		g_body = [](AppContext& c)
		{
			if (g_qualityScroll >= 0.0f) ImGui::SetScrollY(g_qualityScroll);
			ProjectSettingsPanel::drawPage(c, ProjectSettingsPanel::Page::Quality);
		};
	}
}

TEST_CASE("project settings ui: Quality - an Ultra project shows Ultra, both halves of the page")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_quality_shot";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	HE::ProjectSettings& s = pm.currentProject().settings;
	HE::applyQualityPreset(HE::QualityPreset::Ultra, s.graphics, s.shadows);
	REQUIRE(HE::detectQualityPreset(s.graphics, s.shadows) == HE::QualityPreset::Ultra);

	ContextBits bits;
	AppContext ctx = bits.make(pm);
	showQualityPage();
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);

	const char* dump = std::getenv("HE_UI_DUMP_DIR");
	he_ui::Image top, bottom;
	g_qualityScroll = 0.0f;
	for (int i = 0; i < 4; ++i) frame(ctx, false, i == 3 ? &top : nullptr);
	g_qualityScroll = 100000.0f;   // clamped to the end of the page
	for (int i = 0; i < 4; ++i) frame(ctx, false, i == 3 ? &bottom : nullptr);
	g_qualityScroll = -1.0f;
	REQUIRE(top.valid());
	REQUIRE(bottom.valid());
	CHECK(top.inkedPixels(kBgR, kBgG, kBgB) > 1500);
	CHECK(bottom.inkedPixels(kBgR, kBgG, kBgB) > 1500);
	if (dump && *dump)
	{
		he_ui::writeBmp(top,    std::string(dump) + "/quality-ultra-top.bmp");
		he_ui::writeBmp(bottom, std::string(dump) + "/quality-ultra-bottom.bmp");
	}
	// Looking changed nothing: the page only reads the project.
	CHECK(HE::detectQualityPreset(s.graphics, s.shadows) == HE::QualityPreset::Ultra);
	CHECK_FALSE(std::filesystem::exists(HE::projectSettingsPath(pm.projectRoot())));

	he_test::removeAllQuiet(dir);
}

TEST_CASE("project settings ui: Quality - the first edit starts from the editor's values, turns the block on and reads Custom")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_quality_edit";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	const auto settingsFile = HE::projectSettingsPath(pm.projectRoot());

	ContextBits bits;
	bits.config.AntiAliasing = 2;          // the user's own SMAA …
	bits.config.RenderScale  = 0.8f;       // … and render scale
	AppContext ctx = bits.make(pm);
	showQualityPage();
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	g_qualityScroll = 100000.0f;
	for (int i = 0; i < 4; ++i) frame(ctx, false);

	REQUIRE_FALSE(pm.currentProject().settings.graphics.enabled);
	// With every effect off the bottom of the page is, top to bottom: ambient
	// occlusion, screen-space reflections, global illumination, GI reflections,
	// texture quality, material quality, GPU-driven rendering (on by default), geometry detail, automatic quality
	// (off: no rows below it).
	const std::vector<Item> items = itemsDown(ctx, kControlX + 8.0f, 4.0f, float(H) - 4.0f);
	REQUIRE_MESSAGE(items.size() >= 9, "controls found at the end of the Quality page: " << items.size());
	const Item& ssao = items[items.size() - 9];
	REQUIRE(bits.config.SSAOEnabled);       // on by default: the click turns it off

	clickAt(ctx, kControlX + 8.0f, ssao.mid);
	const HE::ProjectGraphics& g = pm.currentProject().settings.graphics;
	CHECK(g.enabled);
	CHECK_FALSE(g.ssaoEnabled);
	CHECK(g.antiAliasing == 2);                           // started from what the editor drew
	CHECK(g.renderScale == doctest::Approx(0.8f));
	CHECK(g.preset == HE::QualityPreset::Custom);
	REQUIRE(std::filesystem::exists(settingsFile));

	ProjectManager again;
	REQUIRE(again.loadProject(pm.currentProject().path));
	CHECK(again.currentProject().settings.graphics.enabled);
	CHECK_FALSE(again.currentProject().settings.graphics.ssaoEnabled);
	CHECK(again.currentProject().settings.graphics.antiAliasing == 2);
	// The editor's own config is untouched.
	CHECK(bits.config.SSAOEnabled);

	g_qualityScroll = -1.0f;
	he_test::removeAllQuiet(dir);
}

TEST_CASE("project settings ui: Quality - the automatic quality switch is the last control, and turns its rows on")
{
	Harness harness;

	const auto dir = std::filesystem::temp_directory_path() / "he_project_settings_ui_quality_auto";
	he_test::removeAllQuiet(dir);
	ProjectManager pm;
	REQUIRE(pm.createNewProject(dir.string(), "Settings", ProjectPreset::Game));
	REQUIRE_FALSE(pm.currentProject().settings.autoQuality.enabled);

	ContextBits bits;
	AppContext ctx = bits.make(pm);
	showQualityPage();
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	g_qualityScroll = 100000.0f;
	for (int i = 0; i < 4; ++i) frame(ctx, false);

	// Off: the checkbox is the last control on the page, nothing below it.
	std::vector<Item> items = itemsDown(ctx, kControlX + 8.0f, 4.0f, float(H) - 4.0f);
	REQUIRE(!items.empty());
	clickAt(ctx, kControlX + 8.0f, items.back().mid);
	const HE::ProjectAutoQuality& aq = pm.currentProject().settings.autoQuality;
	CHECK(aq.enabled);
	CHECK(aq.targetFps == doctest::Approx(60.0f));
	CHECK_FALSE(pm.currentProject().settings.graphics.enabled);   // the preset block is not touched
	REQUIRE(std::filesystem::exists(HE::projectSettingsPath(pm.projectRoot())));

	// On: the checkbox plus three rows (frame rate, lowest, highest) end the page.
	g_qualityScroll = 100000.0f;
	he_ui::Image img;
	for (int i = 0; i < 4; ++i) frame(ctx, false, i == 3 ? &img : nullptr);
	REQUIRE(img.valid());
	if (const char* dump = std::getenv("HE_UI_DUMP_DIR"); dump && *dump)
		he_ui::writeBmp(img, std::string(dump) + "/quality-auto-on-bottom.bmp");
	const std::vector<Item> on = itemsDown(ctx, kControlX + 8.0f, 4.0f, float(H) - 4.0f);
	CHECK(on.size() >= 4);

	ProjectManager again;
	REQUIRE(again.loadProject(pm.currentProject().path));
	CHECK(again.currentProject().settings.autoQuality.enabled);

	g_qualityScroll = -1.0f;
	he_test::removeAllQuiet(dir);
}

