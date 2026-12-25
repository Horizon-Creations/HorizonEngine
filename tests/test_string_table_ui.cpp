#include "doctest.h"
#include "ImGuiSoftwareRaster.h"
#include "TestFsUtil.h"

#include "StringTablePanel.h"
#include "StringTableImporter.h"
#include "EditorApplication.h"   // AppContext
#include "EditorSelection.h"
#include "EditorTheme.h"
#include "EditorWidgets.h"

#include <ContentManager/ContentManager.h>
#include <Localization/Localization.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// ── The String Table tab, driven headless ────────────────────────────────────
// A person's way through it: open an imported table, type into the first cell that
// is missing, save, and find it in the asset, in the running texts and in the .csv,
// whose notes are still there. HE_UI_DUMP_DIR writes the frame.

using namespace HE::Ed;

namespace
{
	constexpr int W = 900, H = 320;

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

	// Everything AppContext insists on being given; the tab reads contentManager.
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

		AppContext make(ContentManager& cm)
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
			ctx.contentManager = &cm;
			return ctx;
		}
	};

	void frame(AppContext& ctx, const std::string& path, bool down = false, he_ui::Image* shot = nullptr)
	{
		ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
		StringTablePanel::addWantedFonts();
		ImGui::NewFrame();
		StringTablePanel::render(ctx, path, ImVec2(0.0f, 0.0f), ImVec2(float(W), float(H)));
		EditorWidgets::drawQueuedHelp();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), W, H);
	}

	std::string read(const std::filesystem::path& p)
	{
		std::ifstream in(p, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}
}

TEST_CASE("String Table tab: a text typed into a missing cell reaches the asset, the game and the .csv")
{
	const auto dir = std::filesystem::temp_directory_path() / "he_test_string_table_ui";
	he_test::removeAllQuiet(dir);
	std::filesystem::create_directories(dir / "Content");
	std::ofstream(dir / "Texts.csv", std::ios::binary)
		<< "key,en,de,ja,comment\nmenu.start,Start game,Spiel starten,\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0\xE9\x96\x8B\xE5\xA7\x8B,a button\nmenu.quit,Quit,,,\"asks first, then quits\"\n";
	REQUIRE(StringTableImporter::import(dir / "Texts.csv", dir / "Content") != nullptr);
	ContentManager cm((dir / "Content").string());
	const std::string asset = (dir / "Content" / "Texts.hasset").string();
	HE::loc::refreshFromContent(cm);
	HE::loc::chooseLanguage({ "de" });
	CHECK(HE::loc::text("menu.quit") == "Quit");

	CHECK(StringTablePanel::isStringTableAsset(asset));
	{
		Harness harness;
		ContextBits bits;
		AppContext ctx = bits.make(cm);
		for (int i = 0; i < 3; ++i) frame(ctx, asset);
		CHECK_FALSE(StringTablePanel::isDirty(asset));

		// The German cell of the second row, found the way a person finds it: by where it is.
		ImGuiTable* table = nullptr;
		for (int i = 0; i < ImGui::GetCurrentContext()->Tables.GetMapSize() && !table; ++i)
			if (ImGuiTable* t = ImGui::GetCurrentContext()->Tables.TryGetMapData(i)) table = t;
		REQUIRE(table != nullptr);
		const float x = table->Columns[2].WorkMinX + 20.0f, row = ImGui::GetFrameHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
		const float y = table->InnerClipRect.Min.y + ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f + row * 1.5f;
		ImGui::GetIO().AddMousePosEvent(x, y);
		frame(ctx, asset); frame(ctx, asset); frame(ctx, asset, true); frame(ctx, asset); frame(ctx, asset);
		ImGui::GetIO().AddInputCharactersUTF8("Beenden");
		frame(ctx, asset); frame(ctx, asset);
		CHECK(StringTablePanel::isDirty(asset));

		if (const char* d = std::getenv("HE_UI_DUMP_DIR"); d && *d)
		{
			he_ui::Image img;
			frame(ctx, asset, false, &img);
			he_ui::writeBmp(img, std::string(d) + "/string-table.bmp");
		}
		CHECK(StringTablePanel::save(ctx, asset));
		CHECK_FALSE(StringTablePanel::isDirty(asset));
		StringTablePanel::forget(asset);
	}
	CHECK(HE::loc::text("menu.quit") == "Beenden");
	const std::string csv = read(dir / "Texts.csv");
	CHECK(csv.find("menu.quit,Quit,Beenden,,\"asks first, then quits\"") != std::string::npos);
	CHECK(csv.find("a button") != std::string::npos);
	CHECK_FALSE(std::filesystem::exists(dir / "Texts.csv.part"));

	HE::loc::setTables({});
	HE::loc::chooseLanguage({});
	he_test::removeAllQuiet(dir);
}
