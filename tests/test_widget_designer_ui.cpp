#include "doctest.h"
#include "ImGuiSoftwareRaster.h"
#include <Backends/Software/SoftwareRaster.h>
#include <Backends/Software/SoftwareRenderer.h>

#include "UIEditorPanel.h"
#include "EditorApplication.h"   // AppContext
#include "EditorSelection.h"
#include "EditorTheme.h"
#include "EditorUndo.h"
#include "EditorWidgets.h"
#include "AssetThumbnailCache.h"
#include "TextureImporter.h"
#include "fixtures/catania_startup_107.h"

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <HorizonScene/HorizonWorld.h>
#include <Renderer/IRenderer.h>
#include <UIWidget/UIElements.h>
#include <UIWidget/UIWidgetAnim.h>
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/WidgetManager.h>

#include <imgui.h>
#include <imgui_internal.h>   // the window list, to find the hierarchy's rows
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// ── The widget designer, driven headless ─────────────────────────────────────
// The real UIEditorPanel::render with a real AppContext and a real widget asset,
// in a headless ImGui context, rasterised by the software renderer the other
// "ui shot" scenes use. Written for Thema 92 (the designer's Details panel is
// to become easier to read): so the panel as it IS can be looked at, and so
// every intermediate state of that work can be shown as a picture before it
// lands, not described.
//
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="ui shot: widget designer*"
//     scripts/he_uishot.py OUT --filter "ui shot: widget designer*"
//
// What it cannot show by default: the texture on the canvas. The designer draws
// it through AssetThumbnailCache::image, which needs a renderer to upload into;
// headless there is none, so the Image element draws its empty placeholder. The
// DETAILS side, which is what these shots are for, is complete. The Thema 107
// cases at the bottom hand the cache a stub renderer whose uploads land in the
// software rasterizer, so there the canvas shows exactly the picture it gets.

using namespace HE::Ed;

namespace
{
	// Wide enough for the designer's three columns (230 + canvas + 300), and
	// tall enough that the Details column of a selected Image fits without
	// scrolling — the length of that column is half of what is being judged.
	constexpr int W = 1280, H = 1600;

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

	// A renderer that draws nothing and uploads into the headless ImGui raster.
	class UploadOnlyRenderer final : public IRenderer
	{
	public:
		void Initialize(HE::Window*) override {}
		void Shutdown() override {}
		void Render() override {}
		Capabilities GetCapabilities() const override { return {}; }
		void* CreateImGuiTexture(const void* rgba, int w, int h) override
		{
			return reinterpret_cast<void*>(static_cast<uintptr_t>(he_ui::registerTexture(rgba, w, h)));
		}
		void DestroyImGuiTexture(void* t) override
		{
			he_ui::unregisterTexture(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(t)));
		}
	};

	// Everything AppContext insists on being given (same shape as
	// test_inspector_ui.cpp).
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

		AppContext make(HorizonWorld& world, EditorUndo& undo)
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
			ctx.world   = &world;
			ctx.undoSys = &undo;
			// The editor always has a renderer, and the canvas is drawn through
			// it — here one that can only upload, so the designer takes its CPU
			// path (softwareCanvas) and the canvas is the software rasterizer's
			// picture. A test that wants another one sets its own.
			static UploadOnlyRenderer s_upload;
			ctx.renderer = &s_upload;
			return ctx;
		}
	};

	// A small but typical page: a background panel, a picture, a title and a
	// button. The picture is the element the Thema is about.
	HE::UIWidgetTree samplePage()
	{
		HE::UIWidgetTree t;
		t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
		auto place = [&](HE::UIWidgetType type, const char* name,
		                 float x, float y, float w, float h) -> HE::UIElement&
		{
			HE::UIElement& e = *t.find(t.add(type));
			e.name = name;
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
			return e;
		};
		place(HE::UIWidgetType::Panel,  "Background", 0.0f,   0.0f,   1280.0f, 720.0f);
		HE::UIElement& logo = place(HE::UIWidgetType::Image, "Logo", 540.0f, 120.0f, 200.0f, 200.0f);
		logo.texture = "Textures/Logo.hasset";
		place(HE::UIWidgetType::Text,   "Title",      440.0f, 360.0f, 400.0f, 60.0f);
		place(HE::UIWidgetType::Button, "Start",      540.0f, 460.0f, 200.0f, 56.0f);
		return t;
	}

	struct Designer
	{
		AppContext& ctx;
		std::string assetPath;   // absolute, the key the panel's state is held by
		int         height = H;  // taller for the shot with every section open
		int         width  = W;  // wider where the timeline's whole bar has to fit
		// Called before every frame — what the editor's own loop does around the
		// panel (the thumbnail cache's per-frame budget, Thema 107).
		void (*beforeFrame)() = nullptr;

		// One frame of the designer filling the whole screen. Returns the id
		// ImGui says the pointer is on; rasterises into `shot` when given one.
		ImGuiID frame(bool left, he_ui::Image* shot = nullptr)
		{
			ImGuiIO& io = ImGui::GetIO();
			io.DisplaySize = ImVec2(float(width), float(height));
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
			if (beforeFrame) beforeFrame();
			ImGui::NewFrame();
			UIEditorPanel::render(ctx, assetPath, ImVec2(0.0f, 0.0f),
			                      ImVec2(float(width), float(height)));
			EditorWidgets::drawQueuedHelp();
			const ImGuiID hovered = ImGui::GetHoveredID();
			ImGui::Render();
			if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), width, height);
			return hovered;
		}

		// Open the Details panel's folding sections by name, the way a click on
		// each header would: ImGui keeps a header's open state in its window's
		// storage, under the label hashed into the window's id. `inside` names
		// the section a nested node sits in (the Image's 9-Slice sits in
		// "Image", which pushes its own id scope).
		bool openSection(const char* label, const char* inside = nullptr)
		{
			for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
				if (std::strstr(w->Name, "##uiw_details"))
				{
					const ImGuiID seed = inside ? ImHashStr(inside, 0, w->ID) : w->ID;
					w->StateStorage.SetInt(ImHashStr(label, 0, seed), 1);
					return true;
				}
			return false;
		}

		// The id a row of the hierarchy tree carries: its label hashed into the
		// tree child's own id seed. Roots are drawn straight into that child,
		// without a PushID between, so this is the whole derivation.
		ImGuiID hierarchyRowId(const std::string& label) const
		{
			for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
				if (std::strstr(w->Name, "##uiw_tree"))
					return ImHashStr(label.c_str(), 0, w->ID);
			return 0;
		}

		// Click the row whose id is `wanted`, found by walking the pointer down
		// the hierarchy column. False when the walk never met it.
		bool clickRow(ImGuiID wanted)
		{
			if (wanted == 0) return false;
			ImGuiIO& io = ImGui::GetIO();
			for (float y = 40.0f; y < float(H) - 20.0f; y += 3.0f)
			{
				io.AddMousePosEvent(60.0f, y);
				frame(false);
				if (frame(false) != wanted) continue;
				frame(true);
				frame(false);
				frame(false);
				io.AddMousePosEvent(-1000.0f, -1000.0f);   // out of the way of the shot
				frame(false);
				frame(false);
				return true;
			}
			return false;
		}

		he_ui::Image shoot(const char* name)
		{
			he_ui::Image img;
			for (int i = 0; i < 3; ++i) frame(false, i == 2 ? &img : nullptr);
			if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
				he_ui::writeBmp(img, std::string(dir) + "/" + name + ".bmp");
			return img;
		}
	};

	std::filesystem::path tempRoot()
	{
		return std::filesystem::temp_directory_path() / "he_widget_designer_ui";
	}

	// A renderer whose UI preview path is the software UI rasterizer, uploaded
	// into the headless ImGui raster: with it the designer takes its renderer
	// path (the canvas is the picture of the runtime's quads), and every quad it
	// handed over is kept for the assertions.
	class UIPreviewRenderer final : public IRenderer
	{
	public:
		ContentManager*             cm = nullptr;
		std::vector<UIRenderObject> lastQuads;
		uint32_t                    lastW = 0, lastH = 0;
		int                         calls = 0;
		ImTextureID                 tex = 0;

		void Initialize(HE::Window*) override {}
		void Shutdown() override {}
		void Render() override {}
		Capabilities GetCapabilities() const override { return {}; }
		void* RenderUIPreview(const std::vector<UIRenderObject>& quads, uint32_t w, uint32_t h,
		                      const glm::vec4& clear, uint32_t) override
		{
			++calls;
			lastQuads = quads; lastW = w; lastH = h;
			HE::sw::Image img;
			img.resize(int(w), int(h));
			img.clear(uint8_t(clear.r * 255.0f + 0.5f), uint8_t(clear.g * 255.0f + 0.5f),
			          uint8_t(clear.b * 255.0f + 0.5f), 255);
			HE::sw::draw(img, quads, glm::vec4(0.0f),
				[](const HE::UUID& id, void* u) -> HE::sw::TextureView {
					const TextureAsset* t = static_cast<ContentManager*>(u)->getTexture(id);
					if (!t || t->format != TextureFormat::RGBA8) return {};
					HE::sw::TextureView v;
					v.rgba = t->data.data(); v.width = int(t->width); v.height = int(t->height);
					return v;
				}, cm, false);
			if (tex) he_ui::unregisterTexture(tex);
			tex = he_ui::registerTexture(img.rgba.data(), int(w), int(h));
			return reinterpret_cast<void*>(static_cast<uintptr_t>(tex));
		}
		// Plain uploads (the software canvas of an app project goes this way),
		// counted, the last one kept.
		int                  uploads = 0;
		std::vector<uint8_t> lastUpload;
		int                  upW = 0, upH = 0;
		void* CreateImGuiTexture(const void* rgba, int w, int h) override
		{
			++uploads;
			const auto* p = static_cast<const uint8_t*>(rgba);
			lastUpload.assign(p, p + size_t(w) * h * 4);
			upW = w; upH = h;
			return reinterpret_cast<void*>(static_cast<uintptr_t>(he_ui::registerTexture(rgba, w, h)));
		}
		void DestroyImGuiTexture(void* t) override
		{
			he_ui::unregisterTexture(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(t)));
		}
		~UIPreviewRenderer() override { if (tex) he_ui::unregisterTexture(tex); }
	};

	// A grid hairline the designer puts under the widget (see drawCanvas).
	bool isGridQuad(const UIRenderObject& q)
	{
		return q.color == glm::vec4(1.0f, 1.0f, 1.0f, 10.0f / 255.0f) &&
		       (q.size.x <= 2.5f || q.size.y <= 2.5f);
	}
}

TEST_CASE("ui shot: widget designer — the Details panel as it is (Thema 92)")
{
	Harness harness;

	const std::filesystem::path root = tempRoot();
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	UIWidgetAsset asset;
	asset.name     = "MainMenu";
	asset.path     = "UI/MainMenu.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(samplePage());
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "MainMenu.hasset").string() };

	SUBCASE("nothing selected: the canvas settings")
	{
		const he_ui::Image img = d.shoot("widget-designer-canvas");
		REQUIRE(img.valid());
		CHECK(img.inkedPixels(20, 18, 15) > 10000);
	}

	SUBCASE("the Image selected: its Details column in full")
	{
		d.shoot("widget-designer-warmup");   // lay the hierarchy out once
		const ImGuiID logoRow = d.hierarchyRowId("Logo##hn2");
		REQUIRE(logoRow != 0);
		REQUIRE(d.clickRow(logoRow));
		const he_ui::Image img = d.shoot("widget-designer-image-details");
		REQUIRE(img.valid());
		CHECK(img.inkedPixels(20, 18, 15) > 10000);

		// …and with every section unfolded, so the regrouping can be judged
		// as a whole and not only by what is open on arrival. Taller, because
		// that is the point: this is the length the folding saves.
		for (const char* s : { "Surface", "Material", "Interaction", "Events" })
			REQUIRE(d.openSection(s));
		REQUIRE(d.openSection("###nineslice", "Image"));
		d.height = 2300;
		const he_ui::Image all = d.shoot("widget-designer-image-details-all-open");
		REQUIRE(all.valid());
		CHECK(all.inkedPixels(20, 18, 15) > 10000);
	}

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// ── Thema 107: the reported designer bugs ────────────────────────────────────
// Written as reproductions in the diagnosis (Schritt 1, see
// docs/widget-designer-bugs-107-diagnose.md); the canvas one is flipped into
// the fix's regression test (Schritt 2).
namespace
{
	// Every texture uploaded through the stub below, and at what size.
	std::vector<std::pair<int, int>> g_uploads107;

	// A renderer that renders nothing and uploads into the software rasterizer:
	// enough for the canvas (its CPU path) and the thumbnail cache headless.
	class ThumbUploadRenderer final : public IRenderer
	{
	public:
		void Initialize(HE::Window*) override {}
		void Shutdown() override {}
		void Render() override {}
		Capabilities GetCapabilities() const override { return {}; }
		void* CreateImGuiTexture(const void* rgba, int w, int h) override
		{
			g_uploads107.push_back({ w, h });
			return reinterpret_cast<void*>(static_cast<uintptr_t>(he_ui::registerTexture(rgba, w, h)));
		}
		void DestroyImGuiTexture(void* t) override
		{
			he_ui::unregisterTexture(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(t)));
		}
	};

	// 32-bit uncompressed TGA, rows top-down (descriptor 0x28).
	void writeTga(const std::filesystem::path& p, int w, int h, const std::vector<uint8_t>& rgba)
	{
		std::vector<uint8_t> f(18, 0);
		f[2]  = 2;
		f[12] = uint8_t(w & 255); f[13] = uint8_t(w >> 8);
		f[14] = uint8_t(h & 255); f[15] = uint8_t(h >> 8);
		f[16] = 32; f[17] = 0x28;
		for (size_t i = 0; i < rgba.size(); i += 4)
		{
			f.push_back(rgba[i + 2]); f.push_back(rgba[i + 1]);
			f.push_back(rgba[i + 0]); f.push_back(rgba[i + 3]);
		}
		std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(f.data()),
		                                         static_cast<std::streamsize>(f.size()));
	}

	// A logo-like 1024² picture: transparent background, an orange disc, and a
	// band of 1-px black/white columns that only survives at full resolution.
	std::vector<uint8_t> logoLikePicture(int S)
	{
		std::vector<uint8_t> px(size_t(S) * S * 4, 0);
		const float c = S * 0.5f, r = S * 0.39f;
		for (int y = 0; y < S; ++y)
			for (int x = 0; x < S; ++x)
			{
				const float dx = x + 0.5f - c, dy = y + 0.5f - c;
				if (dx * dx + dy * dy > r * r) continue;
				uint8_t* p = &px[(size_t(y) * S + x) * 4];
				const bool band = y > S * 0.45f && y < S * 0.55f;
				const uint8_t v = (x & 1) ? 255 : 0;
				p[0] = band ? v : 216; p[1] = band ? v : 128; p[2] = band ? v : 24; p[3] = 255;
			}
		return px;
	}

	int countGrey(const he_ui::Image& img, uint8_t v)
	{
		int n = 0;
		for (size_t i = 0; i + 3 < img.rgba.size(); i += 4)
			if (img.rgba[i] == v && img.rgba[i + 1] == v && img.rgba[i + 2] == v) ++n;
		return n;
	}

	int countColour(const he_ui::Image& img, uint8_t r, uint8_t g, uint8_t b)
	{
		int n = 0;
		for (size_t i = 0; i + 3 < img.rgba.size(); i += 4)
			if (img.rgba[i] == r && img.rgba[i + 1] == g && img.rgba[i + 2] == b) ++n;
		return n;
	}

	// The picture the Thema 107 canvas cases put on the page, staged under
	// `root`: HE_REPRO107_LOGO when it names a texture .hasset (the Catania
	// project's UI/Source/HE_Logo.hasset), else the generated 1024² logo-like
	// picture imported as sRGB. The content-relative path, or "" on failure.
	// `folder` is the content folder it lands in (Catania keeps it in UI/Source).
	std::string stageLogo107(const std::filesystem::path& root, const std::string& folder = "UI")
	{
		namespace fs = std::filesystem;
		fs::create_directories(root / folder);
		fs::create_directories(root / "Src");
		if (const char* logo = std::getenv("HE_REPRO107_LOGO"); logo && *logo && fs::exists(logo))
		{
			fs::copy_file(logo, root / folder / "HE_Logo.hasset", fs::copy_options::overwrite_existing);
			return folder + "/HE_Logo.hasset";
		}
		constexpr int S = 1024;
		writeTga(root / "Src" / "HE_Logo.tga", S, S, logoLikePicture(S));
		TextureImporter::ImportSettings s;
		s.srgb = true;   // what the import dialog guesses for a logo
		if (!TextureImporter::import(root / "Src" / "HE_Logo.tga", root, folder, s)) return {};
		std::string rel;
		for (const auto& e : fs::directory_iterator(root / folder))
			if (e.path().extension() == ".hasset") rel = folder + "/" + e.path().filename().string();
		return rel;
	}
}

// (1) + (4): the canvas used to draw an Image from the Content Browser's 128 px
// tile — checkerboard baked in, alpha forced opaque, 8x downscaled from 1024.
// It now draws the texture itself (AssetThumbnailCache::image): uploaded at its
// own size, straight alpha, and no tile is made for the canvas at all.
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="repro 107*"
// HE_REPRO107_LOGO=<path to a texture .hasset> uses that picture instead of the
// generated one (e.g. the Catania project's UI/Source/HE_Logo.hasset).
TEST_CASE("repro 107: designer canvas draws the texture itself, not the thumbnail tile")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "he_widget_designer_repro107";
	std::error_code ec;
	fs::remove_all(root, ec);
	const std::string texRel = stageLogo107(root);
	REQUIRE(!texRel.empty());

	ContentManager cm;
	cm.setContentRoot(root.string());

	// The Catania "Startup" page: 1920x1080, the logo 550x550 left of centre.
	HE::UIWidgetTree t;
	t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
	{
		HE::UIElement& e = *t.find(t.add(HE::UIWidgetType::Image));
		e.name = "Logo";
		HE::uiSetAnchorPreset(e, 0);
		e.pivotX = e.pivotY = 0.0f;
		e.posX = 235.0f; e.posY = 265.0f; e.sizeX = 550.0f; e.sizeY = 550.0f;
		e.texture = texRel;
	}
	UIWidgetAsset asset;
	asset.name     = "Startup";
	asset.path     = "UI/Startup.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(t);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "Startup.hasset").string() };
	d.beforeFrame = [] { static double now = 0.0; AssetThumbnailCache::beginFrame(now += 1.0 / 60.0); };

	// Control: the page with no thumbnail cache behind it — the checker greys the
	// Content Browser tile carries are absent, so any that appear below came from it.
	AssetThumbnailCache::setContext(nullptr, &cm, "");
	const he_ui::Image none = d.shoot("repro107-canvas-no-texture");
	REQUIRE(none.valid());
	const int ctl90 = countGrey(none, 90), ctl130 = countGrey(none, 130);

	// The canvas is the renderer's picture of the page (the CPU path here: the
	// stub can only upload), so what goes up is that picture — never the
	// Content Browser's 128 px tile, which is what the canvas once borrowed.
	ThumbUploadRenderer stub;
	g_uploads107.clear();
	AssetThumbnailCache::setContext(&stub, &cm, "");
	ctx.renderer = &stub;
	d.shoot("repro107-warmup");
	const he_ui::Image img = d.shoot("repro107-canvas-image");
	REQUIRE(img.valid());

	const int S = static_cast<int>(AssetThumbnailCache::thumbnailSize());
	REQUIRE(!g_uploads107.empty());
	bool tileSized = false;
	for (const auto& [w, h] : g_uploads107)
	{
		MESSAGE("upload " << w << "x" << h);
		if (w == S && h == S) tileSized = true;
	}
	CHECK_FALSE(tileSized);

	// (1) No checkerboard: the tile's 90/130 greys are not on the canvas — the
	// transparent background lets the page show through.
	const int n90 = countGrey(img, 90), n130 = countGrey(img, 130);
	MESSAGE("checker greys: control " << ctl90 << "/" << ctl130 << ", with image " << n90 << "/" << n130);
	CHECK(n90  < ctl90  + 200);
	CHECK(n130 < ctl130 + 200);

	// The generated picture's own facts, so the checks above cannot pass by the
	// canvas drawing nothing: the orange disc is on the canvas, in its own
	// colour, with the page showing through around it (no checker greys above).
	// Only for the generated picture: a real logo (HE_REPRO107_LOGO) has its own colours.
	if (const char* own = std::getenv("HE_REPRO107_LOGO"); !own || !*own)
	{
		const int orange = countColour(img, 216, 128, 24);
		MESSAGE("orange canvas pixels: " << orange << " (control " << countColour(none, 216, 128, 24) << ")");
		CHECK(orange > 5000);
	}

	AssetThumbnailCache::setContext(nullptr, nullptr, "");
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// (3), the fix: the end state is one click, and a key dropped near the end is
// AT the end. The real timeline, driven headless: open the clip, pick the
// track, press "Key at End"; then drag that key away and back to a few pixels
// short of the end — it snaps onto it, unless Alt is held.
TEST_CASE("repro 107: the timeline puts an end key exactly at the end")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "he_widget_designer_timeline107";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");

	ContentManager cm;
	cm.setContentRoot(root.string());
	HE::UIWidgetTree t;
	t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
	const int logo = t.add(HE::UIWidgetType::Image);
	t.find(logo)->name = "Logo";
	{
		// The user's clip before its second key: one second, one track, the
		// fade's start at 0.
		HE::UIAnimClip c;
		c.name = "Blend";
		c.duration = 1.0f;
		HE::UIAnimTrack tr;
		tr.element = logo;
		tr.prop    = "Render Opacity";
		tr.keys.push_back({ 0.0f, HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });
		c.tracks.push_back(tr);
		t.animations.push_back(c);
	}
	UIWidgetAsset asset;
	asset.name     = "Anim107";
	asset.path     = "UI/Anim107.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(t);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	Designer d{ ctx, (root / "UI" / "Anim107.hasset").string() };
	for (int i = 0; i < 3; ++i) d.frame(false);

	ImGuiIO& io = ImGui::GetIO();
	auto windowNamed = [](const char* part) -> ImGuiWindow*
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (w->Active && std::strstr(w->Name, part)) return w;
		return nullptr;
	};
	// Walk the pointer over a grid until ImGui says it is on `wanted`. The
	// position it was found at, or (-1,-1).
	auto find = [&](ImGuiID wanted, float x0, float x1, float y0, float y1,
	                float sx, float sy) -> ImVec2
	{
		for (float y = y0; y <= y1; y += sy)
			for (float x = x0; x <= x1; x += sx)
			{
				io.AddMousePosEvent(x, y);
				d.frame(false);
				if (d.frame(false) == wanted) return ImVec2(x, y);
			}
		return ImVec2(-1.0f, -1.0f);
	};
	auto click = [&](ImVec2 p)
	{
		io.AddMousePosEvent(p.x, p.y);
		d.frame(true); d.frame(false); d.frame(false);
	};
	auto keys = [&]() -> std::vector<HE::UIAnimKey>&
	{
		HE::UIWidgetTree* live = UIEditorPanel::liveTree("UI/Anim107.hasset");
		REQUIRE(live);
		REQUIRE(live->animations.size() == 1);
		REQUIRE(live->animations[0].tracks.size() == 1);
		return live->animations[0].tracks[0].keys;
	};

	ImGuiWindow* tw = windowNamed("##uiw_timeline");
	REQUIRE(tw);
	const float wx0 = tw->Pos.x, wx1 = tw->Pos.x + tw->Size.x;
	const float wy0 = tw->Pos.y, wy1 = tw->Pos.y + tw->Size.y;

	// Open "Blend" through the clip combo, as a person would.
	const ImVec2 combo = find(ImHashStr("##clip", 0, tw->ID), wx0, wx0 + 200.0f,
	                          wy0 + 4.0f, wy0 + 30.0f, 8.0f, 4.0f);
	REQUIRE(combo.x >= 0.0f);
	click(combo);
	ImGuiWindow* pop = windowNamed("##Combo_");
	REQUIRE(pop);
	const ImVec2 blend = find(ImHashStr("Blend##c", 0, pop->ID), pop->Pos.x + 10.0f,
	                          pop->Pos.x + 30.0f, pop->Pos.y, pop->Pos.y + pop->Size.y,
	                          10.0f, 2.0f);
	REQUIRE(blend.x >= 0.0f);
	click(blend);

	// The track row: its name, under PushID(0).
	int zero = 0;
	const ImGuiID trackSeed = ImHashData(&zero, sizeof(zero), tw->ID);
	const ImVec2 track = find(ImHashStr("Logo  \xC2\xB7  Render Opacity##t", 0, trackSeed),
	                          wx0 + 20.0f, wx0 + 20.0f, wy0 + 20.0f, wy1, 10.0f, 3.0f);
	REQUIRE(track.x >= 0.0f);
	click(track);

	// "Key at End": the row under the tracks, found by its neighbour first.
	const ImVec2 addTrack = find(ImHashStr("Add Track", 0, tw->ID), wx0 + 10.0f, wx0 + 40.0f,
	                             track.y, wy1, 10.0f, 3.0f);
	REQUIRE(addTrack.x >= 0.0f);
	const ImVec2 keyAtEnd = find(ImHashStr("Key at End", 0, tw->ID), addTrack.x, wx1,
	                             addTrack.y, addTrack.y, 4.0f, 1.0f);
	REQUIRE(keyAtEnd.x >= 0.0f);
	click(keyAtEnd);

	REQUIRE(keys().size() == 2);
	CHECK(keys()[1].time == 1.0f);                     // exactly the length
	CHECK(keys()[1].value.f == doctest::Approx(0.0f)); // holding what was there

	// The end key's diamond: PushID(track 0), PushID(key 1), "##key".
	int one = 1;
	const ImGuiID keyId = ImHashStr("##key", 0, ImHashData(&one, sizeof(one), trackSeed));
	// Press on `from`, carry the pointer `dx` px sideways and — with `back` —
	// all the way back again before letting go.
	auto drag = [&](ImVec2 from, float dx, bool alt, bool back = false)
	{
		io.AddKeyEvent(ImGuiMod_Alt, alt);
		io.AddMousePosEvent(from.x, from.y);
		d.frame(false);
		d.frame(true);
		for (int s = 1; s <= 10; ++s)
		{
			io.AddMousePosEvent(from.x + dx * float(s) / 10.0f, from.y);
			d.frame(true);
		}
		if (back)
			for (int s = 9; s >= 0; --s)
			{
				io.AddMousePosEvent(from.x + dx * float(s) / 10.0f, from.y);
				d.frame(true);
			}
		d.frame(false); d.frame(false);
		io.AddKeyEvent(ImGuiMod_Alt, false);
		d.frame(false);
	};
	// The diamonds sit mid-row; the track's name was found near its top.
	auto findKey = [&]
	{
		return find(keyId, wx0 + 190.0f, wx1, track.y + 8.0f, track.y + 8.0f, 2.0f, 1.0f);
	};

	// Grabbed 3 px right of the diamond's centre and carried 200 px left.
	ImVec2 k = findKey();
	REQUIRE(k.x >= 0.0f);
	k.x += 3.0f;
	drag(k, -200.0f, false);
	const float away = keys()[1].time;
	CHECK(away < 0.9f);
	CHECK(away > 0.1f);

	// Carried back to 3 px short of the end with Alt held: no pull, it stays
	// short. The control for the next step.
	k = findKey();
	REQUIRE(k.x >= 0.0f);
	drag(k, 197.0f, true);
	const float shortOfEnd = keys()[1].time;
	MESSAGE("key after drag away: " << away << " s, back with Alt: " << shortOfEnd << " s");
	CHECK(shortOfEnd < 1.0f);
	CHECK(shortOfEnd > 0.98f);

	// A click on it, no travel: selecting a key must not move it — the grab
	// offset is what keeps an off-centre click from pulling it under the pointer.
	k = findKey();
	REQUIRE(k.x >= 0.0f);
	drag(k, 0.0f, false);
	CHECK(keys()[1].time == shortOfEnd);

	// The same key picked up without Alt, wiggled past the drag threshold and
	// put down exactly where it lay, 3 px short: a few pixels from the end IS
	// the end.
	k = findKey();
	REQUIRE(k.x >= 0.0f);
	drag(k, -20.0f, false, /*back*/ true);
	CHECK(keys()[1].time == 1.0f);

	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// Thema 114: the key at 0 ms could not be grabbed. The track's "x" (remove
// track) stood beside a 168 px name, so it reached ~9 px past the lane's left
// edge — straight over the 12 px button of a key at time zero. It is submitted
// first, so ImGui gave it the pointer everywhere the two overlapped.
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="timeline: the key at 0 ms*"
TEST_CASE("timeline: the key at 0 ms is not covered by the track's remove button")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "he_widget_designer_key0_114";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");

	ContentManager cm;
	cm.setContentRoot(root.string());
	HE::UIWidgetTree t;
	t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
	const int logo = t.add(HE::UIWidgetType::Image);
	t.find(logo)->name = "Logo";
	{
		HE::UIAnimClip c;
		c.name = "Blend";
		c.duration = 1.0f;
		HE::UIAnimTrack tr;
		tr.element = logo;
		tr.prop    = "Render Opacity";
		tr.keys.push_back({ 0.0f, HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });
		tr.keys.push_back({ 1.0f, HE::UIPropValue::ofFloat(1.0f), HE::UIEase::Linear });
		c.tracks.push_back(tr);
		t.animations.push_back(c);
	}
	UIWidgetAsset asset;
	asset.name     = "Key0";
	asset.path     = "UI/Key0.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(t);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	Designer d{ ctx, (root / "UI" / "Key0.hasset").string() };
	for (int i = 0; i < 3; ++i) d.frame(false);

	ImGuiIO& io = ImGui::GetIO();
	auto windowNamed = [](const char* part) -> ImGuiWindow*
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (w->Active && std::strstr(w->Name, part)) return w;
		return nullptr;
	};
	auto find = [&](ImGuiID wanted, float x0, float x1, float y0, float y1,
	                float sx, float sy) -> ImVec2
	{
		for (float y = y0; y <= y1; y += sy)
			for (float x = x0; x <= x1; x += sx)
			{
				io.AddMousePosEvent(x, y);
				d.frame(false);
				if (d.frame(false) == wanted) return ImVec2(x, y);
			}
		return ImVec2(-1.0f, -1.0f);
	};
	auto click = [&](ImVec2 p)
	{
		io.AddMousePosEvent(p.x, p.y);
		d.frame(true); d.frame(false); d.frame(false);
	};
	auto clip = [&]() -> HE::UIAnimClip&
	{
		HE::UIWidgetTree* live = UIEditorPanel::liveTree("UI/Key0.hasset");
		REQUIRE(live);
		REQUIRE(live->animations.size() == 1);
		return live->animations[0];
	};

	ImGuiWindow* tw = windowNamed("##uiw_timeline");
	REQUIRE(tw);
	const float wx0 = tw->Pos.x, wy0 = tw->Pos.y, wy1 = tw->Pos.y + tw->Size.y;

	const ImVec2 combo = find(ImHashStr("##clip", 0, tw->ID), wx0, wx0 + 200.0f,
	                          wy0 + 4.0f, wy0 + 30.0f, 8.0f, 4.0f);
	REQUIRE(combo.x >= 0.0f);
	click(combo);
	ImGuiWindow* pop = windowNamed("##Combo_");
	REQUIRE(pop);
	const ImVec2 blend = find(ImHashStr("Blend##c", 0, pop->ID), pop->Pos.x + 10.0f,
	                          pop->Pos.x + 30.0f, pop->Pos.y, pop->Pos.y + pop->Size.y,
	                          10.0f, 2.0f);
	REQUIRE(blend.x >= 0.0f);
	click(blend);

	int zero = 0;
	const ImGuiID trackSeed = ImHashData(&zero, sizeof(zero), tw->ID);
	const ImGuiID nameId    = ImHashStr("Logo  \xC2\xB7  Render Opacity##t", 0, trackSeed);
	const ImGuiID removeId  = ImHashStr("x", 0, trackSeed);
	const ImGuiID key0Id    = ImHashStr("##key", 0, ImHashData(&zero, sizeof(zero), trackSeed));
	const ImVec2 track = find(nameId, wx0 + 20.0f, wx0 + 20.0f, wy0 + 20.0f, wy1, 10.0f, 3.0f);
	REQUIRE(track.x >= 0.0f);

	// Every pixel across the name column's end and the lane's start, along the
	// middle of the row (the diamonds sit mid-row, the name was found near its
	// top): who does ImGui say the pointer is on?
	const float rowMid = track.y + 8.0f;
	int keyPx = 0, removePx = 0;
	float keyL = 1e9f, keyR = -1e9f, removeR = -1e9f;
	for (float x = wx0 + 150.0f; x <= wx0 + 240.0f; x += 1.0f)
	{
		io.AddMousePosEvent(x, rowMid);
		d.frame(false);
		const ImGuiID h = d.frame(false);
		if (h == key0Id)    { ++keyPx; keyL = std::min(keyL, x); keyR = std::max(keyR, x); }
		if (h == removeId)  { ++removePx; removeR = std::max(removeR, x); }
	}
	MESSAGE("key at 0 ms hovered on " << keyPx << " px (" << keyL - wx0 << ".." << keyR - wx0
	        << "), remove button on " << removePx << " px (right edge " << removeR - wx0 << ")");

	// The picture: the pointer on the diamond's visible half, where a person
	// aims — the key lights up when it is the one under the pointer.
	if (keyPx > 0) io.AddMousePosEvent(keyR - 3.0f, rowMid);
	d.shoot("timeline-key0-114");

	// The whole 12 px button of the key belongs to the key, and the remove
	// button still exists beside it — clear of it.
	CHECK(keyPx >= 11);
	CHECK(removePx >= 10);
	CHECK(removeR < keyL);

	// Grabbed where it is visible and dragged right: the first key moves.
	REQUIRE(keyPx > 0);
	const ImVec2 k(keyR - 2.0f, rowMid);
	io.AddMousePosEvent(k.x, k.y);
	d.frame(false);
	d.frame(true);
	for (int s = 1; s <= 10; ++s) { io.AddMousePosEvent(k.x + 8.0f * float(s), k.y); d.frame(true); }
	d.frame(false); d.frame(false);
	REQUIRE(clip().tracks.size() == 1);
	REQUIRE(clip().tracks[0].keys.size() == 2);
	MESSAGE("first key after the drag: " << clip().tracks[0].keys[0].time << " s");
	CHECK(clip().tracks[0].keys[0].time > 0.05f);
	CHECK(clip().tracks[0].keys[1].time == 1.0f);

	// And the remove button still removes the track.
	const ImVec2 x = find(removeId, wx0 + 150.0f, wx0 + 200.0f, rowMid, rowMid, 1.0f, 1.0f);
	REQUIRE(x.x >= 0.0f);
	click(x);
	CHECK(clip().tracks.empty());

	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// Thema 108: Visible and Enabled in the real Add Track list. Enabled is listed
// but greyed on an Image (nothing there to switch off) and pickable on a
// Button; a switch made with the playhead past 0 also gets a key at 0.
TEST_CASE("Thema 108: Add Track offers Visible everywhere, Enabled where it acts")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "he_widget_designer_timeline108";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");

	ContentManager cm;
	cm.setContentRoot(root.string());
	HE::UIWidgetTree t = samplePage();
	{
		// One clip with one track, so the timeline has something open.
		HE::UIAnimClip c;
		c.name = "Intro";
		c.duration = 1.0f;
		HE::UIAnimTrack tr;
		tr.element = 2;   // Logo
		tr.prop    = "Render Opacity";
		tr.keys.push_back({ 0.0f, HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });
		c.tracks.push_back(tr);
		t.animations.push_back(c);
	}
	UIWidgetAsset asset;
	asset.name     = "Anim108";
	asset.path     = "UI/Anim108.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(t);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	Designer d{ ctx, (root / "UI" / "Anim108.hasset").string() };
	d.width = 1920;   // the whole transport bar, ">|" included
	for (int i = 0; i < 3; ++i) d.frame(false);

	ImGuiIO& io = ImGui::GetIO();
	auto windowNamed = [](const char* part) -> ImGuiWindow*
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (w->Active && std::strstr(w->Name, part)) return w;
		return nullptr;
	};
	auto find = [&](ImGuiID wanted, float x0, float x1, float y0, float y1,
	                float sx, float sy) -> ImVec2
	{
		for (float y = y0; y <= y1; y += sy)
			for (float x = x0; x <= x1; x += sx)
			{
				io.AddMousePosEvent(x, y);
				d.frame(false);
				if (d.frame(false) == wanted) return ImVec2(x, y);
			}
		return ImVec2(-1.0f, -1.0f);
	};
	auto click = [&](ImVec2 p)
	{
		io.AddMousePosEvent(p.x, p.y);
		d.frame(true); d.frame(false); d.frame(false);
	};
	auto tracks = [&]() -> std::vector<HE::UIAnimTrack>&
	{
		HE::UIWidgetTree* live = UIEditorPanel::liveTree("UI/Anim108.hasset");
		REQUIRE(live);
		REQUIRE(live->animations.size() == 1);
		return live->animations[0].tracks;
	};

	ImGuiWindow* tw = windowNamed("##uiw_timeline");
	REQUIRE(tw);
	const float wx0 = tw->Pos.x, wx1 = tw->Pos.x + tw->Size.x;
	const float wy0 = tw->Pos.y, wy1 = tw->Pos.y + tw->Size.y;

	// Open "Intro" through the clip combo.
	const ImVec2 combo = find(ImHashStr("##clip", 0, tw->ID), wx0, wx0 + 200.0f,
	                          wy0 + 4.0f, wy0 + 30.0f, 8.0f, 4.0f);
	REQUIRE(combo.x >= 0.0f);
	click(combo);
	ImGuiWindow* pop = windowNamed("##Combo_");
	REQUIRE(pop);
	const ImVec2 intro = find(ImHashStr("Intro##c", 0, pop->ID), pop->Pos.x + 10.0f,
	                          pop->Pos.x + 30.0f, pop->Pos.y, pop->Pos.y + pop->Size.y,
	                          10.0f, 2.0f);
	REQUIRE(intro.x >= 0.0f);
	click(intro);

	// Playhead to the end, so the new switch's own key is not at 0.
	const ImVec2 toEnd = find(ImHashStr(">|", 0, tw->ID), wx0, wx1,
	                          wy0 + 4.0f, wy0 + 30.0f, 6.0f, 4.0f);
	REQUIRE(toEnd.x >= 0.0f);
	click(toEnd);

	// Add Track → the popup → the entry named `prop`. Returns where it was
	// found, or (-1,-1) when the list does not have it at all.
	auto openAddTrack = [&]() -> ImGuiWindow*
	{
		const ImVec2 add = find(ImHashStr("Add Track", 0, tw->ID), wx0 + 10.0f, wx0 + 40.0f,
		                        wy0 + 30.0f, wy1, 10.0f, 3.0f);
		REQUIRE(add.x >= 0.0f);
		click(add);
		return windowNamed("##Popup_");
	};
	auto entry = [&](ImGuiWindow* p, const char* prop)
	{
		return find(ImHashStr(prop, 0, p->ID), p->Pos.x + 12.0f, p->Pos.x + 12.0f,
		            p->Pos.y, p->Pos.y + p->Size.y, 10.0f, 2.0f);
	};

	// ── The Image ─────────────────────────────────────────────────────────────
	d.shoot("anim108-warmup");
	REQUIRE(d.clickRow(d.hierarchyRowId("Logo##hn2")));
	ImGuiWindow* p = openAddTrack();
	REQUIRE(p);
	// Enabled is there — greyed, not missing — and a click on it adds nothing.
	const ImVec2 enabledOnImage = entry(p, "Enabled");
	REQUIRE(enabledOnImage.x >= 0.0f);
	click(enabledOnImage);
	CHECK(tracks().size() == 1);
	// No other Bool is listed: Hit Testable stays out in v1.
	CHECK(entry(p, "Hit Testable").x < 0.0f);
	// Visible is pickable.
	const ImVec2 visible = entry(p, "Visible");
	REQUIRE(visible.x >= 0.0f);
	click(visible);
	REQUIRE(tracks().size() == 2);
	{
		const HE::UIAnimTrack& tr = tracks()[1];
		CHECK(tr.element == 2);
		CHECK(tr.prop == "Visible");
		// Made at the end, so it also holds the current value at 0 — a switch
		// set to off at the end must not hide the Logo from the very start.
		REQUIRE(tr.keys.size() == 2);
		CHECK(tr.keys[0].time == 0.0f);
		CHECK(tr.keys[1].time == 1.0f);
		CHECK(tr.keys[0].value.type == HE::UIPropType::Bool);
		CHECK(tr.keys[0].value.b);
		CHECK(tr.keys[1].value.b);
	}

	// ── The Button ────────────────────────────────────────────────────────────
	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));
	p = openAddTrack();
	REQUIRE(p);
	const ImVec2 enabledOnButton = entry(p, "Enabled");
	REQUIRE(enabledOnButton.x >= 0.0f);
	click(enabledOnButton);
	REQUIRE(tracks().size() == 3);
	CHECK(tracks()[2].element == 4);
	CHECK(tracks()[2].prop == "Enabled");
	CHECK(tracks()[2].keys.size() == 2);

	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// Thema 108, looked at: both switches keyed through the timeline as a person
// would (Add Track, a scrub to the middle, Key, the Value checkbox), then the
// clip played on the canvas. The Logo (Visible) and the Start button (Enabled)
// must hold still between keys and flip at them; the Title's Render Opacity,
// which glides, is the control that the canvas does change between frames.
//
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="ui shot: Thema 108*"
TEST_CASE("ui shot: Thema 108 — Visible and Enabled step on the canvas while playing")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "he_widget_designer_shot108";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");

	ContentManager cm;
	cm.setContentRoot(root.string());
	HE::UIWidgetTree t = samplePage();
	{
		// The control: the Title fades in over the whole second.
		HE::UIAnimClip c;
		c.name = "Intro";
		c.duration = 1.0f;
		HE::UIAnimTrack tr;
		tr.element = 3;   // Title
		tr.prop    = "Render Opacity";
		tr.keys.push_back({ 0.0f, HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });
		tr.keys.push_back({ 1.0f, HE::UIPropValue::ofFloat(1.0f), HE::UIEase::Linear });
		c.tracks.push_back(tr);
		t.animations.push_back(c);
	}
	UIWidgetAsset asset;
	asset.name     = "Shot108";
	asset.path     = "UI/Shot108.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(t);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	Designer d{ ctx, (root / "UI" / "Shot108.hasset").string() };
	d.width  = 1920;   // the whole transport bar
	d.height = 1100;
	for (int i = 0; i < 3; ++i) d.frame(false);

	ImGuiIO& io = ImGui::GetIO();
	auto windowNamed = [](const char* part) -> ImGuiWindow*
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (w->Active && std::strstr(w->Name, part)) return w;
		return nullptr;
	};
	auto find = [&](ImGuiID wanted, float x0, float x1, float y0, float y1,
	                float sx, float sy) -> ImVec2
	{
		for (float y = y0; y <= y1; y += sy)
			for (float x = x0; x <= x1; x += sx)
			{
				io.AddMousePosEvent(x, y);
				d.frame(false);
				if (d.frame(false) == wanted) return ImVec2(x, y);
			}
		return ImVec2(-1.0f, -1.0f);
	};
	auto click = [&](ImVec2 p)
	{
		io.AddMousePosEvent(p.x, p.y);
		d.frame(true); d.frame(false); d.frame(false);
	};
	auto away = [&]
	{
		io.AddMousePosEvent(-1000.0f, -1000.0f);
		d.frame(false);
	};
	auto shootNamed = [&](const std::string& name)
	{
		he_ui::Image img;
		d.frame(false, &img);
		if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
			he_ui::writeBmp(img, std::string(dir) + "/" + name + ".bmp");
		return img;
	};
	auto track = [&](const char* prop) -> HE::UIAnimTrack*
	{
		HE::UIWidgetTree* live = UIEditorPanel::liveTree("UI/Shot108.hasset");
		REQUIRE(live);
		REQUIRE(live->animations.size() == 1);
		for (HE::UIAnimTrack& tr : live->animations[0].tracks)
			if (tr.prop == prop) return &tr;
		return nullptr;
	};

	ImGuiWindow* tw = windowNamed("##uiw_timeline");
	REQUIRE(tw);
	const float wx0 = tw->Pos.x, wx1 = tw->Pos.x + tw->Size.x;
	const float wy0 = tw->Pos.y, wy1 = tw->Pos.y + tw->Size.y;
	auto bar = [&](const char* label)
	{
		return find(ImHashStr(label, 0, tw->ID), wx0, wx1, wy0 + 4.0f, wy0 + 30.0f, 6.0f, 4.0f);
	};

	// Open "Intro".
	const ImVec2 combo = find(ImHashStr("##clip", 0, tw->ID), wx0, wx0 + 200.0f,
	                          wy0 + 4.0f, wy0 + 30.0f, 8.0f, 4.0f);
	REQUIRE(combo.x >= 0.0f);
	click(combo);
	ImGuiWindow* pop = windowNamed("##Combo_");
	REQUIRE(pop);
	const ImVec2 intro = find(ImHashStr("Intro##c", 0, pop->ID), pop->Pos.x + 10.0f,
	                          pop->Pos.x + 30.0f, pop->Pos.y, pop->Pos.y + pop->Size.y,
	                          10.0f, 2.0f);
	REQUIRE(intro.x >= 0.0f);
	click(intro);

	ImVec2 p = bar(">|");
	REQUIRE(p.x >= 0.0f);
	click(p);

	auto addTrackButton = [&]
	{
		return find(ImHashStr("Add Track", 0, tw->ID), wx0 + 10.0f, wx0 + 40.0f,
		            wy0 + 30.0f, wy1, 10.0f, 3.0f);
	};
	auto entry = [&](ImGuiWindow* pw, const char* prop)
	{
		return find(ImHashStr(prop, 0, pw->ID), pw->Pos.x + 12.0f, pw->Pos.x + 12.0f,
		            pw->Pos.y, pw->Pos.y + pw->Size.y, 10.0f, 2.0f);
	};
	// "Key" sits on the Add Track row; the key editor's Value checkbox on the
	// row under it, after Time.
	auto clickKey = [&]
	{
		const ImVec2 add = addTrackButton();
		REQUIRE(add.x >= 0.0f);
		const ImVec2 k = find(ImHashStr("Key", 0, tw->ID), add.x, wx0 + 500.0f,
		                      add.y, add.y, 4.0f, 1.0f);
		REQUIRE(k.x >= 0.0f);
		click(k);
	};
	auto toggleValue = [&]
	{
		const ImVec2 add = addTrackButton();
		REQUIRE(add.x >= 0.0f);
		const ImVec2 time = find(ImHashStr("Time", 0, tw->ID), wx0 + 40.0f, wx0 + 40.0f,
		                         add.y + 8.0f, add.y + 60.0f, 4.0f, 2.0f);
		REQUIRE(time.x >= 0.0f);
		const ImVec2 v = find(ImHashStr("Value", 0, tw->ID), time.x, wx0 + 500.0f,
		                      time.y, time.y, 4.0f, 1.0f);
		REQUIRE(v.x >= 0.0f);
		click(v);
	};

	// ── Logo: Visible, off from 0.5 s to the end ──────────────────────────────
	away();
	REQUIRE(d.clickRow(d.hierarchyRowId("Logo##hn2")));
	p = addTrackButton();
	REQUIRE(p.x >= 0.0f);
	click(p);
	ImGuiWindow* addPop = windowNamed("##Popup_");
	REQUIRE(addPop);
	// On an Image, Enabled is listed greyed; the pointer rests on it so its
	// tooltip says why.
	const ImVec2 enabledOnImage = entry(addPop, "Enabled");
	REQUIRE(enabledOnImage.x >= 0.0f);
	for (int i = 0; i < 60; ++i) d.frame(false);
	shootNamed("shot108-1-add-track-image");
	const ImVec2 visible = entry(addPop, "Visible");
	REQUIRE(visible.x >= 0.0f);
	click(visible);
	REQUIRE(track("Visible"));

	// Scrub to the middle of the lane: the ruler, half way along.
	const float laneL = wx0 + 8.0f + 208.0f;   // kNameW in drawTimeline (Thema 114)
	const float laneR = wx1 - 8.0f - 8.0f;
	const ImVec2 ruler = find(ImHashStr("##ruler", 0, tw->ID), (laneL + laneR) * 0.5f,
	                          (laneL + laneR) * 0.5f, wy0 + 20.0f, wy0 + 80.0f, 4.0f, 2.0f);
	REQUIRE(ruler.x >= 0.0f);
	click(ruler);
	clickKey();
	toggleValue();
	{
		const HE::UIAnimTrack* tr = track("Visible");
		REQUIRE(tr);
		REQUIRE(tr->keys.size() == 3);
		MESSAGE("Visible keys: " << tr->keys[0].time << "=" << tr->keys[0].value.b << "  "
		        << tr->keys[1].time << "=" << tr->keys[1].value.b << "  "
		        << tr->keys[2].time << "=" << tr->keys[2].value.b);
		CHECK(tr->keys[0].value.b);
		CHECK_FALSE(tr->keys[1].value.b);
		CHECK(tr->keys[2].value.b);
		CHECK(tr->keys[1].time > 0.3f);
		CHECK(tr->keys[1].time < 0.7f);
	}

	// ── Start: Enabled, off from the same moment, on again at the end ─────────
	away();
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));
	p = addTrackButton();
	REQUIRE(p.x >= 0.0f);
	click(p);
	addPop = windowNamed("##Popup_");
	REQUIRE(addPop);
	const ImVec2 enabledOnButton = entry(addPop, "Enabled");
	REQUIRE(enabledOnButton.x >= 0.0f);
	shootNamed("shot108-2-add-track-button");
	click(enabledOnButton);
	REQUIRE(track("Enabled"));
	toggleValue();                    // the key at the playhead (mid) → off
	p = bar(">|");
	REQUIRE(p.x >= 0.0f);
	click(p);
	clickKey();                       // a key at the end, holding "off"
	toggleValue();                    // → on
	float switchAt = 0.0f;
	{
		const HE::UIAnimTrack* tr = track("Enabled");
		REQUIRE(tr);
		REQUIRE(tr->keys.size() == 3);
		MESSAGE("Enabled keys: " << tr->keys[0].time << "=" << tr->keys[0].value.b << "  "
		        << tr->keys[1].time << "=" << tr->keys[1].value.b << "  "
		        << tr->keys[2].time << "=" << tr->keys[2].value.b);
		CHECK(tr->keys[0].value.b);
		CHECK_FALSE(tr->keys[1].value.b);
		CHECK(tr->keys[2].value.b);
		CHECK(tr->keys[1].time == track("Visible")->keys[1].time);
		switchAt = tr->keys[1].time;
	}

	// ── Play it, and look ─────────────────────────────────────────────────────
	// Where an element sits on the screen: the canvas is fitted into its child
	// window the way drawCanvas does it (92 % of the smaller ratio, centred).
	ImGuiWindow* cw = windowNamed("##uiw_canvas");
	REQUIRE(cw);
	const ImVec2 o = cw->DC.CursorStartPos;
	const ImVec2 avail(cw->ContentRegionRect.Max.x - o.x, cw->ContentRegionRect.Max.y - o.y);
	const float  s = std::min(avail.x / 1280.0f, avail.y / 720.0f) * 0.92f;
	const ImVec2 cTL(o.x + (avail.x - 1280.0f * s) * 0.5f, o.y + (avail.y - 720.0f * s) * 0.5f);
	struct Mean { float r = 0, g = 0, b = 0; };
	// The mean colour of the middle of an element's box (`in` of it off each
	// edge, so a pixel of misplacement cannot matter).
	auto mean = [&](const he_ui::Image& img, float x, float y, float w, float h, float in = 0.2f)
	{
		const int x0 = int(cTL.x + (x + w * in) * s), x1 = int(cTL.x + (x + w * (1.0f - in)) * s);
		const int y0 = int(cTL.y + (y + h * in) * s), y1 = int(cTL.y + (y + h * (1.0f - in)) * s);
		Mean m; int n = 0;
		for (int py = y0; py < y1; ++py)
			for (int px = x0; px < x1; ++px)
			{
				std::uint8_t r, g, b, a;
				img.pixel(px, py, r, g, b, a);
				m.r += r; m.g += g; m.b += b; ++n;
			}
		if (n) { m.r /= n; m.g /= n; m.b /= n; }
		return m;
	};
	auto same = [](Mean a, Mean b)
	{
		return std::fabs(a.r - b.r) < 0.01f && std::fabs(a.g - b.g) < 0.01f && std::fabs(a.b - b.b) < 0.01f;
	};
	auto luma = [](Mean m) { return 0.299f * m.r + 0.587f * m.g + 0.114f * m.b; };
	auto logo  = [&](const he_ui::Image& i) { return mean(i, 540.0f, 120.0f, 200.0f, 200.0f); };
	// The whole box: its word sits at the left edge, where an inset misses it.
	auto title = [&](const he_ui::Image& i) { return mean(i, 440.0f, 360.0f, 400.0f,  60.0f, 0.0f); };
	auto start = [&](const he_ui::Image& i) { return mean(i, 540.0f, 460.0f, 200.0f,  56.0f); };

	p = bar("|<");
	REQUIRE(p.x >= 0.0f);
	click(p);
	p = bar("Play");
	REQUIRE(p.x >= 0.0f);
	io.AddMousePosEvent(p.x, p.y);
	d.frame(true);
	d.frame(false);          // released: playing, and this frame already advanced
	int played = 1;
	io.AddMousePosEvent(-1000.0f, -1000.0f);
	// The canvas draws before the timeline advances, so a frame shows the
	// playhead the previous one left: `played - 1` frames of 1/60 s.
	auto playTo = [&](float at, const char* name)
	{
		const int frames = int(std::lround(at * 60.0f)) + 1;
		while (played < frames - 1) { d.frame(false); ++played; }
		he_ui::Image img = shootNamed(name);
		++played;
		return img;
	};
	const he_ui::Image a = playTo(0.25f,             "shot108-3-play-250ms");
	const he_ui::Image b = playTo(switchAt - 0.1f,   "shot108-4-play-before-switch");
	const he_ui::Image c = playTo(switchAt + 0.1f,   "shot108-5-play-after-switch");
	const he_ui::Image e = playTo(0.9f,              "shot108-6-play-900ms");
	for (int i = 0; i < 20; ++i) d.frame(false);    // past the end: stopped on 1.0 s
	const he_ui::Image f = shootNamed("shot108-7-end");

	MESSAGE("logo  luma: " << luma(logo(a))  << " " << luma(logo(b))  << " | " << luma(logo(c))
	        << " " << luma(logo(e))  << " | end " << luma(logo(f)));
	MESSAGE("start luma: " << luma(start(a)) << " " << luma(start(b)) << " | " << luma(start(c))
	        << " " << luma(start(e)) << " | end " << luma(start(f)));
	MESSAGE("title luma: " << luma(title(a)) << " " << luma(title(b)) << " | " << luma(title(c))
	        << " " << luma(title(e)) << " | end " << luma(title(f)));

	// The control first: the fade glides, so the Title brightens shot by shot
	// (one short word in a wide box: the steps are small but they are steps).
	// Without it, "the switches did not change" could mean "nothing played".
	CHECK(luma(title(b)) > luma(title(a)));
	CHECK(luma(title(c)) > luma(title(b)));
	CHECK(luma(title(e)) > luma(title(c)));
	// Before the switch key: both switches hold, not a hair of change.
	CHECK(same(logo(a),  logo(b)));
	CHECK(same(start(a), start(b)));
	// After it: flipped, and again holding.
	CHECK_FALSE(same(logo(b),  logo(c)));
	CHECK(same(logo(c),  logo(e)));
	CHECK_FALSE(same(start(b), start(c)));
	CHECK(same(start(c), start(e)));
	CHECK(luma(start(c)) < luma(start(b)));   // disabled = dimmed
	// At the end both are back on, exactly as before the switch.
	CHECK(same(logo(f),  logo(a)));
	CHECK(same(start(f), start(a)));

	away();
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// (3): the Catania "Blend" clip as the user authored it. The Render Opacity
// keys are 0 -> 1, but the second key sits at 0.0503 s in a 1 s clip, and a
// clip ends at its last key — so the fade is over in three frames: a pop. The
// same keys at 1 s fade over a second. Runtime and designer share the one
// evaluator (uiAnimEvaluate / uiAnimPlayEnd), so this is what both show.
TEST_CASE("repro 107: the user's Render Opacity clip is over in three frames")
{
	auto clipWithSecondKeyAt = [](int elem, float t1)
	{
		HE::UIAnimClip c;
		c.name = "Blend";
		c.duration = 1.0f;
		HE::UIAnimTrack tr;
		tr.element = elem;
		tr.prop    = "Render Opacity";
		tr.keys.push_back({ 0.0f, HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });
		tr.keys.push_back({ t1,   HE::UIPropValue::ofFloat(1.0f), HE::UIEase::Linear });
		c.tracks.push_back(tr);
		return c;
	};

	for (const float t1 : { 0.050314463675022125f, 1.0f })
	{
		CAPTURE(t1);
		ContentManager cm;
		HE::UIWidgetTree t;
		t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
		const int img = t.add(HE::UIWidgetType::Image);
		t.animations.push_back(clipWithSecondKeyAt(img, t1));
		CHECK(HE::uiAnimPlayEnd(t.animations.back()) == doctest::Approx(t1));

		UIWidgetAsset a;
		a.path     = "mem://startup107.hasset";
		a.treeJson = HE::uiWidgetTreeToJson(t);
		REQUIRE(cm.registerWidget(std::move(a)) != HE::UUID{});
		WidgetManager wm;
		const int id = wm.createWidget(cm, "mem://startup107.hasset");
		REQUIRE(id != 0);
		wm.showWidget(id);
		REQUIRE(wm.playAnimation(id, "Blend"));

		std::string curve;
		float at4 = -1.0f, at30 = -1.0f;
		for (int f = 1; f <= 60; ++f)
		{
			wm.tick(1.0f / 60.0f);
			const float o = wm.tree(id)->find(img)->renderOpacity;
			if (f == 4)  at4  = o;
			if (f == 30) at30 = o;
			if (f <= 6 || f % 10 == 0)
			{
				char buf[32];
				std::snprintf(buf, sizeof(buf), " f%d=%.2f", f, o);
				curve += buf;
			}
		}
		MESSAGE("second key at " << t1 << " s, opacity per 60 Hz frame:" << curve);
		if (t1 < 0.1f)
		{
			CHECK(at4  == doctest::Approx(1.0f));   // fully in after 4 frames — the pop
			CHECK(at30 == doctest::Approx(1.0f));
		}
		else
		{
			CHECK(at4  < 0.1f);                     // a real fade
			CHECK(at30 == doctest::Approx(0.5f).epsilon(0.05));
		}
	}
}

// Schritt 10 (reopened: "still pops in the GAME"). A fresh clip, not the
// user's: 3 s, Render Opacity keyed 0 → 1 (Out Quad) → 0.25 → 1 at 0/1/2/3 s,
// and Position, Size, Rotation and Tint on the same image over the same 3 s.
// Played the way the game plays it — WidgetManager::playAnimation is where
// widget.playAnimation lands (ScriptApi::playClipAsAuthored), tick() is what
// GameApplication calls every frame with the raw dt — and read twice: from the
// element, and from the quad extract() hands the renderer (what the Metal/GL UI
// pass multiplies into the pixel). Forward and Backward, like the Catania graph.
TEST_CASE("repro 107: a multi-key Render Opacity clip interpolates in the game path")
{
	auto key = [](float t, HE::UIPropValue v, HE::UIEase e = HE::UIEase::Linear)
	{ return HE::UIAnimKey{ t, v, e }; };

	ContentManager cm;
	// Textured, so the quad goes down the image path of the UI pass (mode 2)
	// rather than the solid one — the logo in Catania is a textured image. By
	// path, like an authored widget: WidgetManager resolves it with loadAsset.
	TextureAsset tex;
	tex.path = "mem://tex107.hasset";
	tex.width = tex.height = 2; tex.channels = 4;
	tex.data.assign(2 * 2 * 4, 255);
	const HE::UUID texId = cm.registerTexture(std::move(tex));
	REQUIRE(texId != HE::UUID{});

	HE::UIWidgetTree t;
	t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
	const int img = t.add(HE::UIWidgetType::Image);
	t.find(img)->setPropAny("Size", HE::UIPropValue::ofVec2({ 100.0f, 100.0f }));
	t.find(img)->texture = "mem://tex107.hasset";

	HE::UIAnimClip c;
	c.name = "Fade3s";
	c.duration = 3.0f;
	auto track = [&](const char* prop, std::vector<HE::UIAnimKey> keys)
	{
		HE::UIAnimTrack tr;
		tr.element = img; tr.prop = prop; tr.keys = std::move(keys);
		c.tracks.push_back(std::move(tr));
	};
	using V = HE::UIPropValue;
	track("Render Opacity", { key(0.0f, V::ofFloat(0.0f)),
	                          key(1.0f, V::ofFloat(1.0f), HE::UIEase::OutQuad),
	                          key(2.0f, V::ofFloat(0.25f)),
	                          key(3.0f, V::ofFloat(1.0f)) });
	track("Position", { key(0.0f, V::ofVec2({ 0.0f, 0.0f })),   key(3.0f, V::ofVec2({ 300.0f, 0.0f })) });
	track("Size",     { key(0.0f, V::ofVec2({ 100.0f, 100.0f })), key(3.0f, V::ofVec2({ 400.0f, 100.0f })) });
	track("Rotation", { key(0.0f, V::ofFloat(0.0f)),            key(3.0f, V::ofFloat(90.0f)) });
	track("Tint",     { key(0.0f, V::ofColor({ 1, 1, 1, 1 })),  key(3.0f, V::ofColor({ 1, 0, 0, 1 })) });
	t.animations.push_back(c);
	REQUIRE(HE::uiAnimPlayEnd(c) == doctest::Approx(3.0f));

	// What the evaluator alone says for a pass time: the reference both reads
	// are held against.
	auto expectedOpacity = [&](float clipT)
	{
		std::vector<HE::UIAnimSample> s;
		HE::uiAnimEvaluate(c, clipT, s);
		for (const auto& x : s) if (x.prop == "Render Opacity") return x.value.f;
		return -1.0f;
	};

	UIWidgetAsset a;
	a.path     = "mem://fade3s107.hasset";
	a.treeJson = HE::uiWidgetTreeToJson(t);
	REQUIRE(cm.registerWidget(std::move(a)) != HE::UUID{});

	for (const HE::UIAnimDirection dir : { HE::UIAnimDirection::Forward, HE::UIAnimDirection::Backward })
	{
		CAPTURE(HE::uiAnimDirectionName(dir));
		WidgetManager wm;
		const int id = wm.createWidget(cm, "mem://fade3s107.hasset");
		REQUIRE(id != 0);
		wm.showWidget(id);
		REQUIRE(wm.tree(id)->find(img)->textureAssetId == texId);
		REQUIRE(wm.playAnimation(id, "Fade3s", nullptr, dir));

		std::string curve;
		int   frames = 0, distinct = 0;
		float prevA = -1.0f, maxStep = 0.0f, maxPropVsQuad = 0.0f, maxVsEval = 0.0f;
		float x30 = -1, w30 = -1, r30 = -1, g30 = -1;
		std::vector<UIRenderObject> out;
		for (int f = 1; f <= 190; ++f)
		{
			wm.tick(1.0f / 60.0f);
			const HE::UIElement* e = wm.tree(id)->find(img);
			out.clear();
			wm.extract(1920.0f, 1080.0f, out);
			const UIRenderObject* q = nullptr;
			for (const auto& o : out) if (o.textureAssetId == texId) { q = &o; break; }
			REQUIRE(q);
			++frames;
			const float qa = q->color.a;
			// The quad's alpha IS the element's opacity (tint alpha is 1).
			maxPropVsQuad = std::max(maxPropVsQuad, std::fabs(qa - e->renderOpacity));
			const float passT = std::min(f / 60.0f, 3.0f);
			const float clipT = dir == HE::UIAnimDirection::Backward ? 3.0f - passT : passT;
			maxVsEval = std::max(maxVsEval, std::fabs(qa - expectedOpacity(clipT)));
			if (prevA >= 0.0f)
			{
				maxStep = std::max(maxStep, std::fabs(qa - prevA));
				if (std::fabs(qa - prevA) > 1e-4f) ++distinct;
			}
			prevA = qa;
			if (f == 90) { x30 = q->position.x; w30 = q->size.x; r30 = q->rotation; g30 = q->color.g; }
			if (f <= 3 || f % 15 == 0)
			{
				char buf[40];
				std::snprintf(buf, sizeof(buf), " f%d=%.3f", f, qa);
				curve += buf;
			}
		}
		MESSAGE("quad alpha per 60 Hz frame:" << curve);
		MESSAGE("distinct alpha steps " << distinct << " of " << frames - 1
		        << ", largest step " << maxStep
		        << ", |quad - element| max " << maxPropVsQuad
		        << ", |quad - evaluator| max " << maxVsEval);

		// No pop: ~180 frames of motion, every one of them a small step. The
		// steepest stretch is Out Quad leaving 0 (2/60 per frame ≈ 0.033).
		CHECK(distinct >= 170);
		CHECK(maxStep < 0.04f);
		CHECK(maxPropVsQuad < 1e-5f);
		CHECK(maxVsEval < 0.02f);
		// Half way (1.5 s, frame 90) the other tracks are half way too — the
		// same evaluator and the same write, whatever the property.
		// The quad's corner, so Position minus the pivot's share of the size.
		CHECK(x30 == doctest::Approx(150.0f - 0.5f * 250.0f).epsilon(0.02));
		CHECK(w30 == doctest::Approx(250.0f).epsilon(0.02));
		CHECK(r30 == doctest::Approx(45.0f * 3.14159265f / 180.0f).epsilon(0.02));
		CHECK(g30 == doctest::Approx(0.5f).epsilon(0.02));
		CHECK_FALSE(wm.isPlayingAnimation(id, "Fade3s"));
	}
}

namespace
{
	// The designer's timeline driven like a person would, for the Thema 107
	// canvas cases: find a control on the timeline's bar by walking the pointer
	// over it, click it, and shoot the canvas at three moments of a clip. Made
	// once the designer has drawn its first frames (the windows exist).
	struct Timeline107
	{
		Designer&    d;
		ImGuiIO&     io = ImGui::GetIO();
		ImGuiWindow* tw = windowNamed("##uiw_timeline");
		ImGuiWindow* cw = windowNamed("##uiw_canvas");
		ImVec2 toStart{ -1.0f, -1.0f }, play{ -1.0f, -1.0f }, toEnd{ -1.0f, -1.0f };

		static ImGuiWindow* windowNamed(const char* part)
		{
			for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
				if (w->Active && std::strstr(w->Name, part)) return w;
			return nullptr;
		}
		ImVec2 find(ImGuiID wanted, float x0, float x1, float y0, float y1, float sx, float sy)
		{
			for (float y = y0; y <= y1; y += sy)
				for (float x = x0; x <= x1; x += sx)
				{
					io.AddMousePosEvent(x, y);
					d.frame(false);
					if (d.frame(false) == wanted) return ImVec2(x, y);
				}
			return ImVec2(-1.0f, -1.0f);
		}
		void click(ImVec2 p)
		{
			io.AddMousePosEvent(p.x, p.y);
			d.frame(true); d.frame(false); d.frame(false);
		}
		// The pointer off the canvas before a shot, so no hover lands in it.
		he_ui::Image shoot(const char* name)
		{
			io.AddMousePosEvent(-1000.0f, -1000.0f);
			return d.shoot(name);
		}
		ImVec2 onBar(const char* label)
		{
			const float x0 = tw->Pos.x, x1 = tw->Pos.x + tw->Size.x, y0 = tw->Pos.y;
			return find(ImHashStr(label, 0, tw->ID), x0, x1, y0 + 4.0f, y0 + 30.0f, 4.0f, 4.0f);
		}

		// Open a clip through the clip combo, then find the transport — while
		// nothing plays: a walk over a playing clip would move the playhead with
		// every frame it takes.
		bool openClip(const char* name)
		{
			const ImVec2 combo = onBar("##clip");
			if (combo.x < 0.0f) return false;
			click(combo);
			ImGuiWindow* pop = windowNamed("##Combo_");
			if (!pop) return false;
			const std::string label = std::string(name) + "##c";
			const ImVec2 row = find(ImHashStr(label.c_str(), 0, pop->ID), pop->Pos.x + 10.0f,
			                        pop->Pos.x + 30.0f, pop->Pos.y, pop->Pos.y + pop->Size.y,
			                        10.0f, 2.0f);
			if (row.x < 0.0f) return false;
			click(row);
			toStart = onBar("|<");
			play    = onBar("Play");
			toEnd   = onBar(">|");
			return toStart.x >= 0.0f && play.x >= 0.0f && toEnd.x >= 0.0f;
		}

		// Three moments of the clip: its start, half a second of playing, its end.
		struct Moments { he_ui::Image start, mid, end; };
		Moments threeMoments(const char* prefix, const char* tag)
		{
			Moments m;
			char name[128];
			click(toStart);
			std::snprintf(name, sizeof(name), "%s-%s-0-start", prefix, tag);
			m.start = shoot(name);
			click(play);   // the press and release frames; it plays from the release
			for (int f = 0; f < 26; ++f) d.frame(false);
			// The same button says Stop while it plays. A clip that already ran
			// out (the authored one, after three frames) says Play again, and a
			// click there would start it over.
			io.AddMousePosEvent(play.x, play.y);
			d.frame(false);
			if (d.frame(false) == ImHashStr("Stop", 0, tw->ID)) click(play);
			std::snprintf(name, sizeof(name), "%s-%s-1-half-second", prefix, tag);
			m.mid = shoot(name);
			click(toEnd);
			std::snprintf(name, sizeof(name), "%s-%s-2-end", prefix, tag);
			m.end = shoot(name);
			return m;
		}

		// How far the canvas is through the fade half way, over the pixels the
		// fade changes (start and end differ by more than a rounding): `inside`
		// of them lie strictly between start and end, `outside` do not lie
		// between at all, and `mean` is how far along they are on average (0 =
		// start, 1 = end).
		struct Fade { int changed = 0, inside = 0, outside = 0; double mean = 0.0; };
		Fade fadeOf(const Moments& m) const
		{
			Fade r;
			const int x0 = std::max(0, int(cw->InnerRect.Min.x)), x1 = std::min(d.width, int(cw->InnerRect.Max.x));
			const int y0 = std::max(0, int(cw->InnerRect.Min.y)), y1 = std::min(d.height, int(cw->InnerRect.Max.y));
			for (int y = y0; y < y1; ++y)
				for (int x = x0; x < x1; ++x)
				{
					const size_t i = (size_t(y) * d.width + x) * 4;
					int c = 0, span = 0;
					for (int k = 0; k < 3; ++k)
					{
						const int s = std::abs(int(m.end.rgba[i + k]) - int(m.start.rgba[i + k]));
						if (s > span) { span = s; c = k; }
					}
					if (span < 24) continue;
					++r.changed;
					bool between = true;
					for (int k = 0; k < 3; ++k)
					{
						const int a = m.start.rgba[i + k], b = m.end.rgba[i + k], v = m.mid.rgba[i + k];
						if (v < std::min(a, b) - 2 || v > std::max(a, b) + 2) between = false;
					}
					if (!between) { ++r.outside; continue; }
					const int a = m.start.rgba[i + c], b = m.end.rgba[i + c], v = m.mid.rgba[i + c];
					const double f = double(v - a) / double(b - a);
					r.mean += f;
					if (std::abs(v - a) >= 8 && std::abs(v - b) >= 8) ++r.inside;
				}
			if (r.changed > r.outside) r.mean /= double(r.changed - r.outside);
			return r;
		}
	};
}

// All four together (Schritt 6): the fixes touch the same canvas, so they are
// looked at on one. The Catania page as the user has it — the logo drawn
// through the full-resolution image path (1+4), and the user's "Blend" clip
// with its second key at 0.0503 s (3). The designer is driven like a person
// would: open the clip, |<, Play for half a second, Stop, >| — once as authored
// and once after "Stretch to Length". On the canvas, every pixel the fade
// changes between the first and the last moment has to sit BETWEEN them half
// way through: as authored it is already at the end (the pop), stretched it is
// half way. The tint alpha of the fade rides the new image path, which is the
// one place the fixes could get in each other's way. (2) lives in the runtime's
// Metal/GL UI pass, which does not exist headless; see the diagnosis.
//     HE_UI_DUMP_DIR=/tmp/ui HE_REPRO107_LOGO=<tex.hasset> ./he_tests -tc="repro 107: all four*"
TEST_CASE("repro 107: all four fixes together on one canvas")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = fs::temp_directory_path() / "he_widget_designer_all107";
	std::error_code ec;
	fs::remove_all(root, ec);
	const std::string texRel = stageLogo107(root);
	REQUIRE(!texRel.empty());

	ContentManager cm;
	cm.setContentRoot(root.string());
	HE::UIWidgetTree t;
	t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
	const int logo = t.add(HE::UIWidgetType::Image);
	{
		HE::UIElement& e = *t.find(logo);
		e.name = "Logo";
		HE::uiSetAnchorPreset(e, 0);
		e.pivotX = e.pivotY = 0.0f;
		e.posX = 235.0f; e.posY = 265.0f; e.sizeX = 550.0f; e.sizeY = 550.0f;
		e.texture = texRel;
		HE::UIAnimClip c;
		c.name = "Blend";
		c.duration = 1.0f;
		HE::UIAnimTrack tr;
		tr.element = logo;
		tr.prop    = "Render Opacity";
		tr.keys.push_back({ 0.0f,                  HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });
		tr.keys.push_back({ 0.050314463675022125f, HE::UIPropValue::ofFloat(1.0f), HE::UIEase::Linear });
		c.tracks.push_back(tr);
		t.animations.push_back(c);
	}
	UIWidgetAsset asset;
	asset.name     = "Startup";
	asset.path     = "UI/Startup.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(t);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	Designer d{ ctx, (root / "UI" / "Startup.hasset").string() };
	d.beforeFrame = [] { static double now = 0.0; AssetThumbnailCache::beginFrame(now += 1.0 / 60.0); };
	// A 1920 px editor: at 1280 the canvas column is ~700 px and the
	// timeline's bar is cut off before "Stretch to Length".
	d.width = 1920;
	d.height = 1200;

	ThumbUploadRenderer stub;
	g_uploads107.clear();
	AssetThumbnailCache::setContext(&stub, &cm, "");
	for (int i = 0; i < 3; ++i) d.frame(false);

	ImGuiIO& io = ImGui::GetIO();
	Timeline107 tl{ d };
	REQUIRE(tl.tw);
	REQUIRE(tl.cw);
	// Open "Blend" through the clip combo.
	REQUIRE(tl.openClip("Blend"));

	// ── As authored: the fade is over in three frames, half a second in the
	// logo is long fully there. The runtime rule is unchanged, so this is the
	// same pop the user saw — the canvas shows it honestly.
	const Timeline107::Moments before = tl.threeMoments("repro107-all", "as-authored");
	const Timeline107::Fade fb = tl.fadeOf(before);
	MESSAGE("as authored: changed " << fb.changed << ", strictly between " << fb.inside
	        << ", outside " << fb.outside << ", mean " << fb.mean);
	CHECK(fb.changed > 2000);                   // the logo appears at all
	CHECK(fb.inside  < fb.changed / 100);        // …and is already all there
	CHECK(fb.mean    > 0.97);

	// ── "Stretch to Length": the last key lands on 1 s, and half a second in
	// the logo is half there. Found only now: it sits right of the time
	// readout, which is as wide as the moment it shows.
	const ImVec2 stretch = tl.onBar("Stretch to Length");
	REQUIRE(stretch.x >= 0.0f);
	tl.click(stretch);
	{
		HE::UIWidgetTree* live = UIEditorPanel::liveTree("UI/Startup.hasset");
		REQUIRE(live);
		REQUIRE(live->animations.size() == 1);
		REQUIRE(live->animations[0].tracks.size() == 1);
		REQUIRE(live->animations[0].tracks[0].keys.size() == 2);
		CHECK(live->animations[0].tracks[0].keys[1].time == 1.0f);
	}
	const Timeline107::Moments after = tl.threeMoments("repro107-all", "stretched");
	const Timeline107::Fade fa = tl.fadeOf(after);
	MESSAGE("stretched: changed " << fa.changed << ", strictly between " << fa.inside
	        << ", outside " << fa.outside << ", mean " << fa.mean);
	CHECK(fa.changed > 2000);
	CHECK(fa.outside < fa.changed / 100);
	CHECK(fa.inside  > fa.changed * 8 / 10);    // a fade across the picture…
	CHECK(fa.mean    > 0.35);                   // …about half way at half a second
	CHECK(fa.mean    < 0.65);

	// (1) on the same canvas, at every moment: none of the Content Browser
	// tile's checker greys where the page shows through the picture's
	// transparent corners.
	for (const he_ui::Image* img : { &after.start, &after.mid, &after.end })
	{
		CHECK(countGrey(*img, 90)  < 200);
		CHECK(countGrey(*img, 130) < 200);
	}

	AssetThumbnailCache::setContext(nullptr, nullptr, "");
	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// Schritt 11: the user's own file, repaired with the Schritt 5 tool rather than
// a clip rebuilt from its numbers. Catania's Content/UI/Startup.hasset as saved
// on 28.09. (fixtures/catania_startup_107.h) is opened in the designer, "Blend"
// is opened, "Stretch to Length" clicked and the widget saved the way the
// editor saves it (UIEditorPanel::save → saveState → ContentManager::saveAsset).
// A fresh ContentManager then reads the file back: same UUID, the same widget
// and graph, only the key moved to 1 s. And the repaired file is played the way
// the Catania graph plays it — Forward on Construct, Backward after the Delay —
// through the game's path (playAnimation, tick, extract), where the logo's quad
// alpha now fades over a second instead of popping in three frames.
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="repro 107: the Catania*"
// HE_REPAIR107_CONTENT=<project>/Content does all of it to that project's own
// file, in place. Schritt 11 ran it once on ~/HorizonEngineProjects/Catania;
// run again on a repaired file it only checks.
TEST_CASE("repro 107: the Catania Startup widget repaired in the designer")
{
	Harness harness;
	namespace fs = std::filesystem;
	const char* project = std::getenv("HE_REPAIR107_CONTENT");
	const bool inPlace = project && *project;
	const fs::path root = inPlace ? fs::path(project)
	                              : fs::temp_directory_path() / "he_widget_designer_catania107";
	const fs::path file = root / "UI" / "Startup.hasset";
	const std::string rel = "UI/Startup.hasset", logoRel = "UI/Source/HE_Logo.hasset";
	std::error_code ec;
	if (!inPlace)
	{
		fs::remove_all(root, ec);
		REQUIRE(stageLogo107(root, "UI/Source") == logoRel);
		std::ofstream(file, std::ios::binary).write(
			reinterpret_cast<const char*>(he_test::kCataniaStartup107), he_test::kCataniaStartup107Size);
	}
	REQUIRE(fs::exists(file));
	REQUIRE(fs::exists(root / logoRel));

	// The file as it is before anything is touched.
	auto blendOf = [](const HE::UIWidgetTree& t) -> const HE::UIAnimClip*
	{
		for (const HE::UIAnimClip& c : t.animations) if (c.name == "Blend") return &c;
		return nullptr;
	};
	HE::UUID idBefore;
	HE::UIWidgetTree treeBefore;
	std::string graphBefore;
	{
		ContentManager cm0;
		cm0.setContentRoot(root.string());
		idBefore = cm0.loadAsset(rel);
		REQUIRE(idBefore != HE::UUID{});
		const UIWidgetAsset* a = cm0.getWidget(idBefore);
		REQUIRE(a);
		HE::uiWidgetTreeFromJson(a->treeJson, treeBefore);
		graphBefore = a->graphJson;
	}
	const HE::UIAnimClip* blend = blendOf(treeBefore);
	REQUIRE(blend);
	REQUIRE(blend->tracks.size() == 1);
	REQUIRE(blend->tracks[0].prop == "Render Opacity");
	REQUIRE(blend->tracks[0].keys.size() == 2);
	const int logo = blend->tracks[0].element;
	const bool authored = HE::uiAnimPlayEnd(*blend) < blend->duration - 0.0005f;
	MESSAGE("Blend as found: " << blend->duration << " s clip, second key at "
	        << blend->tracks[0].keys[1].time << " s, "
	        << std::string(authored ? "repairing" : "already repaired"));
	if (!inPlace)
	{
		REQUIRE(authored);
		CHECK(blend->tracks[0].keys[1].time == doctest::Approx(0.050314463675022125f));
	}

	// ── In the designer: open, look, stretch, look again, save.
	{
		ContentManager cm;
		cm.setContentRoot(root.string());
		HorizonWorld world;
		EditorUndo   undo;
		ContextBits  bits;
		AppContext   ctx = bits.make(world, undo);
		ctx.contentManager = &cm;
		Designer d{ ctx, file.string() };
		d.beforeFrame = [] { static double now = 0.0; AssetThumbnailCache::beginFrame(now += 1.0 / 60.0); };
		d.width = 1920;   // the whole timeline bar, "Stretch to Length" included
		d.height = 1200;
		ThumbUploadRenderer stub;
		AssetThumbnailCache::setContext(&stub, &cm, "");
		for (int i = 0; i < 3; ++i) d.frame(false);

		Timeline107 tl{ d };
		REQUIRE(tl.tw);
		REQUIRE(tl.cw);
		REQUIRE(tl.openClip("Blend"));

		if (authored)
		{
			const Timeline107::Moments m = tl.threeMoments("repro107-catania", "as-saved");
			const Timeline107::Fade f = tl.fadeOf(m);
			MESSAGE("designer, as saved: changed " << f.changed << ", strictly between " << f.inside
			        << ", mean " << f.mean);
			CHECK(f.changed > 2000);
			CHECK(f.mean > 0.97);       // half a second in, long fully there: the pop

			const ImVec2 stretch = tl.onBar("Stretch to Length");
			REQUIRE(stretch.x >= 0.0f);
			tl.click(stretch);
			CHECK(UIEditorPanel::isDirtyByContentPath(rel));
			REQUIRE(UIEditorPanel::save(ctx, d.assetPath));
			CHECK_FALSE(UIEditorPanel::isDirtyByContentPath(rel));
		}

		const Timeline107::Moments m = tl.threeMoments("repro107-catania", "repaired");
		const Timeline107::Fade f = tl.fadeOf(m);
		MESSAGE("designer, repaired: changed " << f.changed << ", strictly between " << f.inside
		        << ", outside " << f.outside << ", mean " << f.mean);
		CHECK(f.changed > 2000);
		CHECK(f.outside < f.changed / 100);
		CHECK(f.inside  > f.changed * 8 / 10);   // a fade across the logo…
		CHECK(f.mean    > 0.35);                  // …about half way at half a second
		CHECK(f.mean    < 0.65);

		AssetThumbnailCache::setContext(nullptr, nullptr, "");
		tl.io.AddMousePosEvent(-1000.0f, -1000.0f);
		d.frame(false);
		UIEditorPanel::forget(d.assetPath);
	}

	// ── Read back from disk, as the game (or the editor's hot reload) will.
	ContentManager cm;
	cm.setContentRoot(root.string());
	const HE::UUID idAfter = cm.loadAsset(rel);
	CHECK(idAfter == idBefore);   // nothing that points at the widget breaks
	const UIWidgetAsset* a = cm.getWidget(idAfter);
	REQUIRE(a);
	HE::UIWidgetTree treeAfter;
	HE::uiWidgetTreeFromJson(a->treeJson, treeAfter);
	const HE::UIAnimClip* fixed = blendOf(treeAfter);
	REQUIRE(fixed);
	REQUIRE(fixed->tracks.size() == 1);
	REQUIRE(fixed->tracks[0].keys.size() == 2);
	CHECK(fixed->duration == 1.0f);
	CHECK(fixed->tracks[0].keys[0].time == 0.0f);
	CHECK(fixed->tracks[0].keys[0].value.f == 0.0f);
	CHECK(fixed->tracks[0].keys[1].time == 1.0f);
	CHECK(fixed->tracks[0].keys[1].value.f == 1.0f);
	// Everything else as it was: the tree the Stretch button makes of the old
	// one, and the same graph. The graph compared with each node's pin defaults
	// in pin order: Node::pinDefaults is an unordered_map, so the order they
	// are written in flips with every load and save, and that is all that
	// differs.
	HE::UIWidgetTree expected = treeBefore;
	for (HE::UIAnimClip& c : expected.animations) HE::uiAnimStretchToLength(c);
	CHECK(HE::uiWidgetTreeToJson(treeAfter) == HE::uiWidgetTreeToJson(expected));
	auto pinOrdered = [](const std::string& graphJson)
	{
		nlohmann::json j = nlohmann::json::parse(graphJson);
		for (nlohmann::json& n : j["nodes"])
			if (n.contains("pinDefaults"))
				std::sort(n["pinDefaults"].begin(), n["pinDefaults"].end(),
				          [](const nlohmann::json& x, const nlohmann::json& y) { return x["i"] < y["i"]; });
		return j.dump(1);
	};
	CHECK(pinOrdered(a->graphJson) == pinOrdered(graphBefore));

	// ── Played the way Catania's graph plays it, through the game's path.
	WidgetManager wm;
	const int id = wm.createWidget(cm, rel);
	REQUIRE(id != 0);
	wm.showWidget(id);
	const HE::UUID texId = wm.tree(id)->find(logo)->textureAssetId;
	REQUIRE(texId != HE::UUID{});
	std::vector<UIRenderObject> out;
	for (const HE::UIAnimDirection dir : { HE::UIAnimDirection::Forward, HE::UIAnimDirection::Backward })
	{
		const std::string direction = HE::uiAnimDirectionName(dir);
		CAPTURE(direction);
		REQUIRE(wm.playAnimation(id, "Blend", nullptr, dir));
		std::string curve;
		int   distinct = 0;
		float prevA = -1.0f, maxStep = 0.0f, at30 = -1.0f;
		for (int f = 1; f <= 70; ++f)
		{
			wm.tick(1.0f / 60.0f);
			out.clear();
			wm.extract(1920.0f, 1080.0f, out);
			const UIRenderObject* q = nullptr;
			for (const auto& o : out) if (o.textureAssetId == texId) { q = &o; break; }
			REQUIRE(q);
			const float qa = q->color.a;
			if (prevA >= 0.0f)
			{
				maxStep = std::max(maxStep, std::fabs(qa - prevA));
				if (std::fabs(qa - prevA) > 1e-4f) ++distinct;
			}
			prevA = qa;
			if (f == 30) at30 = qa;
			if (f <= 3 || f % 10 == 0)
			{
				char buf[40];
				std::snprintf(buf, sizeof(buf), " f%d=%.3f", f, qa);
				curve += buf;
			}
		}
		MESSAGE("logo quad alpha per 60 Hz frame:" << curve);
		MESSAGE("distinct alpha steps " << distinct << ", largest step " << maxStep);
		// A second of fade: ~60 small steps, half way at half a second, then
		// held (restoreAfterCompleted is off in the graph) until the Delay's
		// Backward takes it down the same way.
		CHECK(distinct >= 55);
		CHECK(maxStep < 0.02f);
		CHECK(at30 == doctest::Approx(0.5f).epsilon(0.05));
		// Over after a second, standing at its end: fully in, or fully out.
		CHECK(prevA == doctest::Approx(dir == HE::UIAnimDirection::Forward ? 1.0f : 0.0f));
		CHECK_FALSE(wm.isPlayingAnimation(id, "Blend"));
	}

	if (!inPlace) fs::remove_all(root, ec);
}

// ── Thema 119, Schritt 4: Pre Construct at design time ──────────────────────
// The canvas shows what the widget's PreConstruct sets (a sandboxed run, see
// docs/widget-pre-construct-design.md §5) — and the document never does: not
// after the frame, not in the live asset a drag commits from INSIDE the frame,
// not in the saved file. The panel is grey as designed and green from the
// graph; the title says "designed" and the graph writes "Placeholder".
TEST_CASE("ui shot: widget designer — Pre Construct shows on the canvas, never in the document")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "precons";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	HE::UIWidgetTree t;
	t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
	const int panel = t.add(HE::UIWidgetType::Panel);
	{
		HE::UIElement& e = *t.find(panel);
		e.name = "Card";
		HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
		e.posX = 300.0f; e.posY = 200.0f; e.sizeX = 500.0f; e.sizeY = 300.0f;
		e.setProp("Color", HE::UIPropValue::ofColor({ 0.4f, 0.4f, 0.4f, 1.0f }));
	}
	const int title = t.add(HE::UIWidgetType::Text);
	{
		HE::UIElement& e = *t.find(title);
		e.name = "Title";
		HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
		e.posX = 20.0f; e.posY = 20.0f; e.sizeX = 300.0f; e.sizeY = 40.0f;
		e.setProp("Text", HE::UIPropValue::ofString("designed"));
	}
	HorizonCode::Graph g;
	{
		HorizonCode::Node ev; ev.type = HorizonCode::NodeType::Event; ev.s = "PreConstruct";
		const int evId = g.addNode(ev);
		HorizonCode::Node col; col.type = HorizonCode::NodeType::ConstColor;
		col.f[0] = 0.1f; col.f[1] = 0.85f; col.f[2] = 0.2f; col.f[3] = 1.0f;
		const int colId = g.addNode(col);
		HorizonCode::Node setC; setC.type = HorizonCode::NodeType::SetProperty;
		setC.elem = panel; setC.s = "Color"; setC.propType = HorizonCode::PinType::Color;
		const int setCId = g.addNode(setC);
		REQUIRE(g.connect(evId, 0, setCId, 0));
		REQUIRE(g.connect(colId, 0, setCId, 2));
		HorizonCode::Node txt; txt.type = HorizonCode::NodeType::ConstString; txt.s = "Placeholder";
		const int txtId = g.addNode(txt);
		HorizonCode::Node setT; setT.type = HorizonCode::NodeType::SetProperty;
		setT.elem = title; setT.s = "Text"; setT.propType = HorizonCode::PinType::String;
		const int setTId = g.addNode(setT);
		REQUIRE(g.connect(setCId, 1, setTId, 0));
		REQUIRE(g.connect(txtId, 0, setTId, 2));
	}
	const std::string rel = "UI/PreCons.hasset";
	UIWidgetAsset asset;
	asset.name      = "PreCons";
	asset.path      = rel;
	asset.treeJson  = HE::uiWidgetTreeToJson(t);
	asset.graphJson = HorizonCode::toJson(g);
	const HE::UUID assetId = cm.registerWidget(std::move(asset));
	REQUIRE(assetId != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	Designer d{ ctx, (root / rel).string() };

	// What the document says about the two elements, read from any tree.
	const auto colorG = [&](const HE::UIWidgetTree& tr)
	{ return tr.find(panel)->getProp("Color").col.g; };
	const auto text = [&](const HE::UIWidgetTree& tr)
	{ return tr.find(title)->getProp("Text").s; };
	const auto assetTree = [&]()
	{
		HE::UIWidgetTree tr;
		const UIWidgetAsset* a = cm.getWidget(assetId);
		REQUIRE(a != nullptr);
		REQUIRE(HE::uiWidgetTreeFromJson(a->treeJson, tr));
		return tr;
	};
	const auto isGreen = [](std::uint8_t r, std::uint8_t g8, std::uint8_t b)
	{ return g8 > 170 && r < 70 && b < 90; };

	// ── The canvas shows the green PreConstruct sets… ───────────────────────
	const he_ui::Image img = d.shoot("widget-designer-pre-construct");
	REQUIRE(img.valid());
	long sx = 0, sy = 0, green = 0;
	for (int y = 0; y < img.height; ++y)
		for (int x = 0; x < img.width; ++x)
		{
			std::uint8_t r, g8, b, a;
			img.pixel(x, y, r, g8, b, a);
			if (isGreen(r, g8, b)) { sx += x; sy += y; ++green; }
		}
	MESSAGE("green canvas pixels: " << green);
	CHECK(green > 5000);

	// The same green through the GPU preview path (the shot above went through
	// the CPU one): the copy both emit from is taken while the shown values are
	// in the tree.
	{
		IRenderer* const before = ctx.renderer;
		UIPreviewRenderer pr;
		pr.cm = &cm;
		ctx.renderer = &pr;
		ctx.backend  = HE::RendererBackend::Metal;
		const he_ui::Image ri = d.shoot("widget-designer-pre-construct-rendered");
		ctx.renderer = before;
		REQUIRE(ri.valid());
		CHECK(pr.calls > 0);
		long rg = 0;
		for (int y = 0; y < ri.height; ++y)
			for (int x = 0; x < ri.width; ++x)
			{
				std::uint8_t r, g8, b, a;
				ri.pixel(x, y, r, g8, b, a);
				if (isGreen(r, g8, b)) ++rg;
			}
		MESSAGE("green canvas pixels through the renderer: " << rg);
		CHECK(rg > 5000);
	}
	d.shoot("widget-designer-pre-construct-again");   // back on the CPU canvas

	// …while the document, between frames, still holds what was designed.
	HE::UIWidgetTree* live = UIEditorPanel::liveTree(rel);
	REQUIRE(live != nullptr);
	CHECK(colorG(*live) == doctest::Approx(0.4f));
	CHECK(text(*live) == "designed");

	// ── A drag commits from inside the canvas frame ─────────────────────────
	// Grab the green card where it is drawn and move it: on release the
	// designer pushes an undo snapshot and writes the live asset, with the
	// shown values still in the tree around it.
	REQUIRE(green > 0);
	const float px = float(sx) / float(green), py = float(sy) / float(green);
	const float posBefore = live->find(panel)->posX;
	ImGuiIO& io = ImGui::GetIO();
	io.AddMousePosEvent(px, py);
	d.frame(false);
	d.frame(true);
	for (int i = 1; i <= 6; ++i)
	{
		io.AddMousePosEvent(px + 12.0f * float(i), py + 3.0f * float(i));
		d.frame(true);
	}
	d.frame(false);
	d.frame(false);
	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);

	live = UIEditorPanel::liveTree(rel);
	REQUIRE(live != nullptr);
	MESSAGE("card x " << posBefore << " -> " << live->find(panel)->posX);
	CHECK(live->find(panel)->posX != doctest::Approx(posBefore));   // the drag did commit
	CHECK(colorG(*live) == doctest::Approx(0.4f));
	CHECK(text(*live) == "designed");
	CHECK(UIEditorPanel::isDirtyByContentPath(rel));
	{
		const HE::UIWidgetTree committed = assetTree();   // the live asset PIE reads
		CHECK(committed.find(panel)->posX == doctest::Approx(live->find(panel)->posX));
		CHECK(colorG(committed) == doctest::Approx(0.4f));
		CHECK(text(committed) == "designed");
	}

	// ── …and the saved file ──────────────────────────────────────────────────
	REQUIRE(UIEditorPanel::saveByContentPath(ctx, rel));
	{
		const HE::UIWidgetTree saved = assetTree();
		CHECK(colorG(saved) == doctest::Approx(0.4f));
		CHECK(text(saved) == "designed");
	}

	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// ── Thema 141: undo kept a fresh parameter only until it was undone to ──────
// "Add Parameter" makes a row that names no property yet. The designer's undo
// snapshot is the tree's JSON, and reading that JSON dropped every declaration
// missing a half ("names nothing", uiWidgetTreeFromJson) — so add, rename,
// Cmd/Ctrl+Z left NO parameter instead of the one that was added. The same
// reader is the tab's load, so Save and reopen dropped it too.
//
// Driven through liveTree + markEdited rather than through the buttons: that
// pair IS what "Add Parameter" and the name field do (change the tree, then
// commitEdit), and it does not depend on where in the Details column the
// parameter list happens to sit (Thema 139 moves it). The undo itself is the
// real shortcut through UIEditorPanel::render.
TEST_CASE("widget designer: undo keeps a parameter that names no property yet (Thema 141)")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "Undo141";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	const std::string rel = "UI/Params141.hasset";
	UIWidgetAsset asset;
	asset.name     = "Params141";
	asset.path     = rel;
	asset.treeJson = HE::uiWidgetTreeToJson(samplePage());
	const HE::UUID assetId = cm.registerWidget(std::move(asset));
	REQUIRE(assetId != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "Params141.hasset").string() };
	d.shoot("widget-designer-warmup");
	// Selecting the Logo is what an author does before exposing one of its
	// properties, and the click is also what gives the panel keyboard focus —
	// the undo shortcut only listens while it has it.
	REQUIRE(d.clickRow(d.hierarchyRowId("Logo##hn2")));

	auto live = [&]() -> HE::UIWidgetTree&
	{
		HE::UIWidgetTree* t = UIEditorPanel::liveTree(rel);
		REQUIRE(t);
		return *t;
	};
	ImGuiIO& io = ImGui::GetIO();
	auto chord = [&](bool shift)
	{
		io.AddKeyEvent(ImGuiMod_Ctrl, true);
		if (shift) io.AddKeyEvent(ImGuiMod_Shift, true);
		io.AddKeyEvent(ImGuiKey_Z, true);
		d.frame(false);
		io.AddKeyEvent(ImGuiKey_Z, false);
		if (shift) io.AddKeyEvent(ImGuiMod_Shift, false);
		io.AddKeyEvent(ImGuiMod_Ctrl, false);
		d.frame(false);
	};
	auto paramNames = [&]
	{
		std::string s;
		for (const HE::UIWidgetParam& p : live().params) s += "[" + p.name + "]";
		return s;
	};
	REQUIRE(live().params.empty());

	// Add Parameter, as the button does it: pointed at the selection, no
	// property yet, one undo step.
	{
		HE::UIWidgetParam p;
		p.name      = "Parameter";
		p.elementId = 2;   // the Logo
		live().params.push_back(p);
		UIEditorPanel::markEdited(ctx, rel);
	}
	// …a second one with nothing to point at — both halves missing, the
	// other way "Add Parameter" leaves a row (nothing selected).
	{
		HE::UIWidgetParam p;
		p.name = "Parameter";
		live().params.push_back(p);
		UIEditorPanel::markEdited(ctx, rel);
	}
	// Rename the first: the name field edits in place and commits on release.
	live().params[0].name = "Label";
	UIEditorPanel::markEdited(ctx, rel);
	d.frame(false);
	REQUIRE(paramNames() == "[Label][Parameter]");

	// Undo takes back exactly the rename — both rows are still there. Before
	// the fix this was "": the snapshot was read strictly and both were gone.
	chord(false);
	CAPTURE(paramNames());
	REQUIRE(live().params.size() == 2);
	CHECK(live().params[0].name == "Parameter");
	CHECK(live().params[0].elementId == 2);
	CHECK(live().params[0].property.empty());
	CHECK(live().params[1].elementId == 0);

	// One more takes back the second add, one more the first.
	chord(false);
	CHECK(paramNames() == "[Parameter]");
	chord(false);
	CHECK(paramNames() == "");
	// Redo brings both adds and the rename back, unfinished rows and all.
	chord(true);
	chord(true);
	chord(true);
	CHECK(paramNames() == "[Label][Parameter]");

	// Save and reopen: the tab's load reads the author's document the same way
	// an undo does, so the half-done rows survive closing the tab.
	REQUIRE(UIEditorPanel::saveByContentPath(ctx, rel));
	UIEditorPanel::forget(d.assetPath);
	d.frame(false);
	d.frame(false);
	CHECK(paramNames() == "[Label][Parameter]");

	// Whoever EMBEDS the component still reads it strictly: neither row names
	// a property, so neither is something a host could set.
	{
		const UIWidgetAsset* a = cm.getWidget(assetId);
		REQUIRE(a);
		HE::UIWidgetTree host;
		REQUIRE(HE::uiWidgetTreeFromJson(a->treeJson, host));
		CHECK(host.params.empty());
	}

	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// ── The arrow keys move the selection (Thema 342) ────────────────────────────
// Only while the canvas has the keyboard; a hold is one undo step; in the
// hierarchy the arrows stay ImGui's.
TEST_CASE("widget designer: the arrow keys move the selection on the canvas, one undo per hold")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "Nudge342";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	const std::string rel = "UI/Nudge342.hasset";
	UIWidgetAsset asset;
	asset.name     = "Nudge342";
	asset.path     = rel;
	asset.treeJson = HE::uiWidgetTreeToJson(samplePage());
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "Nudge342.hasset").string() };
	d.shoot("widget-designer-warmup");
	ImGuiIO& io = ImGui::GetIO();
	auto start = [&]() -> HE::UIElement&
	{
		HE::UIWidgetTree* t = UIEditorPanel::liveTree(rel);
		REQUIRE(t);
		REQUIRE(t->find(4));
		return *t->find(4);   // samplePage: Background 1, Logo 2, Title 3, Start 4
	};
	auto tap = [&](ImGuiKey key, bool shift = false)
	{
		if (shift) io.AddKeyEvent(ImGuiMod_Shift, true);
		io.AddKeyEvent(key, true);
		d.frame(false);
		io.AddKeyEvent(key, false);
		if (shift) io.AddKeyEvent(ImGuiMod_Shift, false);
		d.frame(false);
		d.frame(false);
	};
	REQUIRE(start().posX == doctest::Approx(540.0f));

	// Selected in the hierarchy: the tree has the keyboard, nothing moves.
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));
	tap(ImGuiKey_RightArrow);
	CHECK(start().posX == doctest::Approx(540.0f));

	// A click on the Start button on the canvas: the middle of the canvas is
	// the middle of the page (640, 360), the button's middle is 128 units
	// below it, and a unit is the fit scale (drawCanvas) in pixels.
	ImVec2 at(0.0f, 0.0f);
	for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
		if (std::strstr(w->Name, "##uiw_canvas"))
		{
			const float s = std::min(w->InnerRect.GetWidth() / 1280.0f, w->InnerRect.GetHeight() / 720.0f) * 0.92f;
			at = ImVec2((w->InnerRect.Min.x + w->InnerRect.Max.x) * 0.5f,
			            (w->InnerRect.Min.y + w->InnerRect.Max.y) * 0.5f + 128.0f * s);
		}
	REQUIRE(at.x > 0.0f);
	io.AddMousePosEvent(at.x, at.y);
	d.frame(false);
	d.frame(true);
	d.frame(false);
	d.frame(false);

	tap(ImGuiKey_RightArrow);
	CHECK(start().posX == doctest::Approx(541.0f));
	tap(ImGuiKey_DownArrow, /*shift=*/true);
	CHECK(start().posY == doctest::Approx(470.0f));

	// Two keys in one hold are one step back.
	io.AddKeyEvent(ImGuiKey_LeftArrow, true);
	d.frame(false);
	io.AddKeyEvent(ImGuiKey_UpArrow, true);
	d.frame(false);
	CHECK(start().posX == doctest::Approx(540.0f));
	CHECK(start().posY == doctest::Approx(469.0f));
	io.AddKeyEvent(ImGuiKey_LeftArrow, false);
	io.AddKeyEvent(ImGuiKey_UpArrow, false);
	d.frame(false);
	d.frame(false);
	io.AddKeyEvent(ImGuiMod_Ctrl, true);
	io.AddKeyEvent(ImGuiKey_Z, true);
	d.frame(false);
	io.AddKeyEvent(ImGuiKey_Z, false);
	io.AddKeyEvent(ImGuiMod_Ctrl, false);
	d.frame(false);
	CHECK(start().posX == doctest::Approx(541.0f));
	CHECK(start().posY == doctest::Approx(470.0f));

	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// ── Try (Thema 342) ──────────────────────────────────────────────────────────
// The canvas becomes a live instance. Untouched it is the picture the designer
// drew a frame before; a click ticks its check box and leaves the document alone.
TEST_CASE("ui shot: widget designer — Try runs the widget on the canvas, the document stays as authored")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "Try342";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	HE::UIWidgetTree page = samplePage();
	const int boxId = page.add(HE::UIWidgetType::CheckBox);
	{
		HE::UIElement& box = *page.find(boxId);
		box.name = "Sound";
		HE::uiSetAnchorPreset(box, 0);
		box.pivotX = box.pivotY = 0.0f;
		box.posX = 540.0f; box.posY = 560.0f; box.sizeX = 200.0f; box.sizeY = 40.0f;
	}
	// A menu for a right click on the check box (Try hands those on too).
	const int menuId = page.add(HE::UIWidgetType::ContextMenu);
	{
		HE::UIElement& menu = *page.find(menuId);
		menu.name = "Menu";
		menu.parentId = boxId;
		static_cast<HE::UIContextMenu&>(menu).options = { "One", "Two" };
	}
	REQUIRE(page.find(4));
	page.find(4)->hoverCursor = HE::UICursor::Hand;   // the Start button
	page.find(boxId)->hoverCursor = HE::UICursor::Crosshair;
	const int nameId = page.add(HE::UIWidgetType::TextInput);
	{
		HE::UIElement& name = *page.find(nameId);
		name.name = "Name";
		HE::uiSetAnchorPreset(name, 0);
		name.pivotX = name.pivotY = 0.0f;
		name.posX = 540.0f; name.posY = 620.0f; name.sizeX = 200.0f; name.sizeY = 40.0f;
		name.setProp("Text", HE::UIPropValue::ofString(""));
		name.textAlign = 1;   // centred: the caret and the typing still agree
	}
	// What the picture's offset has to carry besides a position: a rotation's
	// pivot and a clip rectangle.
	{
		HE::UIElement& card = *page.find(page.add(HE::UIWidgetType::Panel));
		card.name = "Card";
		HE::uiSetAnchorPreset(card, 0);
		card.pivotX = card.pivotY = 0.0f;
		card.posX = 80.0f; card.posY = 420.0f; card.sizeX = 300.0f; card.sizeY = 200.0f;
		card.rotation = 8.0f;
		const int listId = page.add(HE::UIWidgetType::ScrollBox);
		HE::UIElement& list = *page.find(listId);
		list.name = "List";
		HE::uiSetAnchorPreset(list, 0);
		list.pivotX = list.pivotY = 0.0f;
		list.posX = 900.0f; list.posY = 100.0f; list.sizeX = 300.0f; list.sizeY = 200.0f;
		HE::UIElement& row = *page.find(page.add(HE::UIWidgetType::Panel));
		row.name = "Row";
		row.parentId = listId;
		// Taller than the box: the scroll bar is part of both pictures.
		row.sizeY = 400.0f;
	}
	int part2Id = 0;
	// An embedded widget, turned and half transparent: at runtime its elements
	// are the ref's children and take both from it; the designer draws them
	// from a tree of their own and has to give them the same.
	{
		HE::UIWidgetTree part;
		part.canvasWidth = 300.0f; part.canvasHeight = 120.0f;
		HE::UIElement& a = *part.find(part.add(HE::UIWidgetType::Panel));
		HE::uiSetAnchorPreset(a, 0);
		a.pivotX = a.pivotY = 0.0f;
		a.posX = 10.0f; a.posY = 10.0f; a.sizeX = 100.0f; a.sizeY = 50.0f;
		a.setProp("Color", HE::UIPropValue::ofColor({ 0.2f, 0.7f, 0.3f, 1.0f }));
		HE::UIElement& b = *part.find(part.add(HE::UIWidgetType::Panel));
		HE::uiSetAnchorPreset(b, 0);
		b.posX = 220.0f; b.posY = 60.0f; b.sizeX = 80.0f; b.sizeY = 40.0f;
		b.rotation = 15.0f;
		UIWidgetAsset partAsset;
		partAsset.name     = "TryPart";
		partAsset.path     = "UI/TryPart.hasset";
		partAsset.treeJson = HE::uiWidgetTreeToJson(part);
		REQUIRE(cm.registerWidget(std::move(partAsset)) != HE::UUID{});

		HE::UIElement& ref = *page.find(page.add(HE::UIWidgetType::WidgetRef));
		ref.name = "Part";
		ref.setProp("Widget", HE::UIPropValue::ofString("UI/TryPart.hasset"));
		HE::uiSetAnchorPreset(ref, 0);
		ref.pivotX = ref.pivotY = 0.5f;
		ref.posX = 250.0f; ref.posY = 200.0f; ref.sizeX = 300.0f; ref.sizeY = 120.0f;
		ref.rotation = 20.0f;
		ref.renderOpacity = 0.5f;

		// The draw order: a second copy across the first, and a page panel
		// added after both. The runtime draws the panel BEFORE either copy's
		// elements (they are a level deeper), and the first copy's before the
		// second's.
		HE::UIElement& ref2 = *page.find(page.add(HE::UIWidgetType::WidgetRef));
		part2Id = ref2.id;
		ref2.name = "Part2";
		ref2.setProp("Widget", HE::UIPropValue::ofString("UI/TryPart.hasset"));
		HE::uiSetAnchorPreset(ref2, 0);
		ref2.pivotX = ref2.pivotY = 0.0f;
		ref2.posX = 300.0f; ref2.posY = 220.0f; ref2.sizeX = 300.0f; ref2.sizeY = 120.0f;
		HE::UIElement& over = *page.find(page.add(HE::UIWidgetType::Panel));
		over.name = "Over";
		HE::uiSetAnchorPreset(over, 0);
		over.pivotX = over.pivotY = 0.0f;
		over.posX = 260.0f; over.posY = 210.0f; over.sizeX = 120.0f; over.sizeY = 60.0f;
	}
	// A uniform scale mode: a preview screen then has another canvas than the
	// authored one, the case Try's "screen" has to resolve the same way.
	page.scaleMode = HE::UICanvasScaleMode::FitInside;
	const std::string rel = "UI/Try342.hasset";
	UIWidgetAsset asset;
	asset.name     = "Try342";
	asset.path     = rel;
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;

	Designer d{ ctx, (root / "UI" / "Try342.hasset").string() };
	ImGuiIO& io = ImGui::GetIO();
	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.shoot("widget-designer-try-off");
	// In draw order: the designer sorts an embedded widget's elements in with
	// the page's as the runtime's graft does (emitTreeQuads).
	auto corner = [](const UIRenderObject& q)
	{
		if (q.rotation == 0.0f) return q.position;
		const glm::vec2 d = q.position - q.rotationPivot;
		const float c = std::cos(q.rotation), s = std::sin(q.rotation);
		return glm::vec2(q.rotationPivot.x + d.x * c - d.y * s, q.rotationPivot.y + d.x * s + d.y * c);
	};
	auto quads = [&]
	{
		std::vector<UIRenderObject> out;
		for (const UIRenderObject& q : renderer.lastQuads)
			if (!isGridQuad(q)) out.push_back(q);
		return out;
	};
	const std::vector<UIRenderObject> authored = quads();
	REQUIRE_FALSE(authored.empty());
	CHECK(UIEditorPanel::tryTree(d.assetPath) == nullptr);

	// Untouched, Try's picture is the designer's: quad for quad, with the
	// rotation pivots and the clip rectangles where the designer has them.
	auto sameAsDesigner = [&](const char* what)
	{
		INFO(what);
		UIEditorPanel::setTryMode(d.assetPath, false);
		d.frame(false);
		d.shoot("widget-designer-try-off");
		const std::vector<UIRenderObject> a = quads();
		UIEditorPanel::setTryMode(d.assetPath, true);
		d.frame(false);
		d.shoot("widget-designer-try-on");
		const std::vector<UIRenderObject> b = quads();
		REQUIRE(b.size() == a.size());
		bool rotated = false, clipped = false;
		for (std::size_t i = 0; i < b.size(); ++i)
		{
			INFO("quad " << i);
			// Where the quad's corner ends up, not how the turn is written: a
			// rotation about one point and the same angle about another with
			// the quad shifted to match are one picture.
			CHECK(corner(b[i]).x == doctest::Approx(corner(a[i]).x).epsilon(1e-3));
			CHECK(corner(b[i]).y == doctest::Approx(corner(a[i]).y).epsilon(1e-3));
			CHECK(b[i].size.x == doctest::Approx(a[i].size.x).epsilon(1e-3));
			CHECK(b[i].size.y == doctest::Approx(a[i].size.y).epsilon(1e-3));
			CHECK(b[i].color.r == doctest::Approx(a[i].color.r));
			CHECK(b[i].color.a == doctest::Approx(a[i].color.a));
			CHECK(b[i].type == a[i].type);
			CHECK(b[i].rotation == doctest::Approx(a[i].rotation));
			for (int c = 0; c < 4; ++c)
				CHECK(b[i].clipRect[c] == doctest::Approx(a[i].clipRect[c]).epsilon(1e-3));
			rotated |= a[i].rotation != 0.0f;
			clipped |= a[i].clipRect.z > 0.0f && a[i].clipRect.w > 0.0f;
		}
		CHECK(rotated);
		CHECK(clipped);
	};
	sameAsDesigner("authored size");
	UIEditorPanel::setPreviewSize(d.assetPath, 3);   // 2560 x 1080: a wider canvas under Fit Inside
	d.frame(false);
	sameAsDesigner("2560 x 1080");
	CHECK(quads().size() == authored.size());
	UIEditorPanel::setPreviewSize(d.assetPath, 0);
	d.frame(false);
	ImGui::GetIO().DisplayFramebufferScale = ImVec2(2.0f, 2.0f);
	sameAsDesigner("a Retina screen");
	ImGui::GetIO().DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
	UIEditorPanel::setTryMode(d.assetPath, false);
	d.frame(false);
	UIEditorPanel::setTryMode(d.assetPath, true);
	d.frame(false);
	const std::string docBefore = HE::uiWidgetTreeToJson(*UIEditorPanel::liveTree(rel));

	auto checked = [&](const HE::UIWidgetTree* t)
	{
		REQUIRE(t);
		const HE::UIElement* e = t->find(boxId);
		REQUIRE(e);
		return e->getProp("Checked").b;
	};
	REQUIRE_FALSE(checked(UIEditorPanel::tryTree(d.assetPath)));

	// A click `below` units under the middle of the page (see the nudge test):
	// the check box's middle is 220 under it, the text field's 280.
	auto click = [&](float below)
	{
		ImVec2 at(0.0f, 0.0f);
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (std::strstr(w->Name, "##uiw_canvas"))
			{
				const float s = std::min(w->InnerRect.GetWidth() / 1280.0f, w->InnerRect.GetHeight() / 720.0f) * 0.92f;
				at = ImVec2((w->InnerRect.Min.x + w->InnerRect.Max.x) * 0.5f,
				            (w->InnerRect.Min.y + w->InnerRect.Max.y) * 0.5f + below * s);
			}
		REQUIRE(at.x > 0.0f);
		io.AddMousePosEvent(at.x, at.y);
		d.frame(false);
		d.frame(true);
		d.frame(false);
		d.frame(false);
	};
	auto tap = [&](ImGuiKey key, bool ctrl = false)
	{
		if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, true);
		io.AddKeyEvent(key, true);
		d.frame(false);
		io.AddKeyEvent(key, false);
		if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, false);
		d.frame(false);
		d.frame(false);
	};
	auto untouched = [&]
	{
		CHECK(HE::uiWidgetTreeToJson(*UIEditorPanel::liveTree(rel)) == docBefore);
		CHECK_FALSE(UIEditorPanel::isDirtyByContentPath(rel));
	};

	click(220.0f);
	d.shoot("widget-designer-try-clicked");
	CHECK(checked(UIEditorPanel::tryTree(d.assetPath)));
	CHECK(UIEditorPanel::selectedElement(d.assetPath) == 0);
	untouched();

	// The pointer takes the cursor the element under it asks for: the Start
	// button's hand (128 units under the middle), the arrow beside it.
	auto hover = [&](float right, float below)
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (std::strstr(w->Name, "##uiw_canvas"))
			{
				const float s = std::min(w->InnerRect.GetWidth() / 1280.0f, w->InnerRect.GetHeight() / 720.0f) * 0.92f;
				io.AddMousePosEvent((w->InnerRect.Min.x + w->InnerRect.Max.x) * 0.5f + right * s,
				                    (w->InnerRect.Min.y + w->InnerRect.Max.y) * 0.5f + below * s);
			}
		d.frame(false);
		d.frame(false);
		return ImGui::GetMouseCursor();
	};
	CHECK(hover(0.0f, 128.0f) == ImGuiMouseCursor_Hand);
	CHECK(hover(300.0f, 128.0f) == ImGuiMouseCursor_Arrow);
	// A crosshair has no ImGui shape: the system cursor goes away and a cross
	// is drawn at the pointer (see the picture).
	CHECK(hover(0.0f, 220.0f) == ImGuiMouseCursor_None);
	d.shoot("widget-designer-try-crosshair");

	// While Try is on the editing panels are switched off: a hierarchy row
	// takes no click.
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));   // the pointer was on it
	CHECK(UIEditorPanel::selectedElement(d.assetPath) == 0);

	// The same click on a Retina screen lands on the same check box.
	io.DisplayFramebufferScale = ImVec2(2.0f, 2.0f);
	d.frame(false);
	click(220.0f);
	CHECK_FALSE(checked(UIEditorPanel::tryTree(d.assetPath)));
	io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
	d.frame(false);

	// Typing goes into the live text field.
	auto typed = [&]
	{
		const HE::UIWidgetTree* t = UIEditorPanel::tryTree(d.assetPath);
		REQUIRE(t);
		REQUIRE(t->find(nameId));
		return t->find(nameId)->getProp("Text").s;
	};
	click(280.0f);
	io.AddInputCharacter('h');
	io.AddInputCharacter('i');
	d.frame(false);
	d.frame(false);
	CHECK(typed() == "hi");
	tap(ImGuiKey_Backspace);
	CHECK(typed() == "h");
	untouched();

	// The gamepad walks the focus as in the game: the D-pad moves it one
	// element a press (held = one step, see `tap`'s three frames) until it
	// stands on the check box, and south ticks that.
	click(220.0f);
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;   // ImGui drops gamepad keys without a backend that has one
	auto focus = [&] { const std::string s = UIEditorPanel::tryStatus(d.assetPath); return s.substr(s.find("Focus:")); };
	const std::string onBox = "Focus: " + UIEditorPanel::tryTree(d.assetPath)->find(boxId)->name;
	std::string last = focus();
	for (int i = 0; i < 6 && focus() != onBox; ++i)
	{
		tap(ImGuiKey_GamepadDpadDown);
		CHECK(focus() != last);
		last = focus();
	}
	REQUIRE(focus() == onBox);
	const bool wasChecked = checked(UIEditorPanel::tryTree(d.assetPath));
	tap(ImGuiKey_GamepadFaceDown);
	CHECK(checked(UIEditorPanel::tryTree(d.assetPath)) != wasChecked);
	io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
	untouched();

	// A right click that does not travel reaches the live widget: the check
	// box's context menu opens (a right DRAG pans the canvas instead).
	auto menuOpen = [&]
	{
		const HE::UIWidgetTree* t = UIEditorPanel::tryTree(d.assetPath);
		REQUIRE(t);
		REQUIRE(t->find(menuId));
		return static_cast<const HE::UIComboBox*>(t->find(menuId))->open;
	};
	click(280.0f);                       // leaves the pointer on the text field
	CHECK_FALSE(menuOpen());
	click(220.0f);                       // …and now on the check box
	io.AddMouseButtonEvent(1, true);
	d.frame(false);
	io.AddMouseButtonEvent(1, false);
	d.frame(false);
	d.frame(false);
	d.shoot("widget-designer-try-right-click");
	CHECK(menuOpen());
	untouched();

	// With an element selected, the keys are still the live widget's: Delete
	// does not delete it, an arrow does not nudge it, Ctrl+Z undoes nothing.
	UIEditorPanel::setTryMode(d.assetPath, false);
	d.frame(false);
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));
	REQUIRE(UIEditorPanel::selectedElement(d.assetPath) == 4);
	UIEditorPanel::setTryMode(d.assetPath, true);
	d.frame(false);
	click(220.0f);
	CHECK(checked(UIEditorPanel::tryTree(d.assetPath)));
	tap(ImGuiKey_Delete);
	tap(ImGuiKey_RightArrow);
	tap(ImGuiKey_Z, /*ctrl=*/true);
	REQUIRE(UIEditorPanel::liveTree(rel)->find(4));
	CHECK(UIEditorPanel::liveTree(rel)->find(4)->posX == doctest::Approx(540.0f));
	CHECK(UIEditorPanel::selectedElement(d.assetPath) == 4);
	untouched();

	// Off again: the authored picture, the live instance gone.
	io.AddMousePosEvent(-1000.0f, -1000.0f);
	UIEditorPanel::setTryMode(d.assetPath, false);
	d.frame(false);
	d.shoot("widget-designer-try-off-again");
	CHECK(UIEditorPanel::tryTree(d.assetPath) == nullptr);
	untouched();

	// A click picks what is drawn on top: where the second copy lies over the
	// page panel added after it, that is the copy (canvas point 340, 250).
	for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
		if (std::strstr(w->Name, "##uiw_canvas"))
		{
			const float s = std::min(w->InnerRect.GetWidth() / 1280.0f, w->InnerRect.GetHeight() / 720.0f) * 0.92f;
			io.AddMousePosEvent((w->InnerRect.Min.x + w->InnerRect.Max.x) * 0.5f + (340.0f - 640.0f) * s,
			                    (w->InnerRect.Min.y + w->InnerRect.Max.y) * 0.5f + (250.0f - 360.0f) * s);
		}
	d.frame(false);
	d.frame(true);
	d.frame(false);
	d.frame(false);
	CHECK(UIEditorPanel::selectedElement(d.assetPath) == part2Id);

	// An embedded widget arrives as big as it was authored (300 x 120), not
	// at the ref type's default box.
	{
		const int added = UIEditorPanel::addWidgetRef(ctx, d.assetPath, "UI/TryPart.hasset");
		const HE::UIElement* e = UIEditorPanel::liveTree(rel)->find(added);
		REQUIRE(e);
		CHECK(e->sizeX == doctest::Approx(300.0f));
		CHECK(e->sizeY == doctest::Approx(120.0f));
	}
	// A drag on a number field covers the element's own range in about two
	// hundred pixels and stays inside it; a field with no range keeps 0.5.
	{
		auto slider = HE::makeUIElement(HE::UIWidgetType::Slider);
		float lo = 0.0f, hi = 0.0f;
		const float mn = slider->getProp("Min").f, mx = slider->getProp("Max").f;
		REQUIRE(mx > mn);
		CHECK(UIEditorPanel::dragSpeedFor(*slider, "Value", lo, hi) == doctest::Approx((mx - mn) / 200.0f));
		CHECK(lo == doctest::Approx(mn));
		CHECK(hi == doctest::Approx(mx));
		CHECK(UIEditorPanel::dragSpeedFor(*slider, "Thickness", lo, hi) == doctest::Approx(0.5f));
		CHECK(lo >= hi);
	}

	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// Details → Surface → Corner Radius stops where the rounding stops: at half the
// element's shorter side. The field is found the way a hand finds it — by
// dragging the fields of the Details column far to the right, top to bottom,
// until the radius moves — so this is the real control and not its formula.
TEST_CASE("widget designer — the Corner Radius field ends at half the shorter side")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "Radius342";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	const std::string rel = "UI/Radius342.hasset";
	UIWidgetAsset asset;
	asset.name     = "Radius342";
	asset.path     = rel;
	asset.treeJson = HE::uiWidgetTreeToJson(samplePage());
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "Radius342.hasset").string() };
	ImGuiIO& io = ImGui::GetIO();
	d.frame(false);
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));
	REQUIRE(UIEditorPanel::selectedElement(d.assetPath) == 4);
	REQUIRE(UIEditorPanel::liveTree(rel)->find(4)->hasSurfaceStyle());
	d.frame(false);
	REQUIRE(d.openSection("Surface"));
	d.frame(false);
	d.frame(false);

	ImGuiWindow* details = nullptr;
	for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
		if (!details && std::strstr(w->Name, "##uiw_details")) details = w;
	REQUIRE(details);
	INFO("details " << details->Name << " at " << details->Pos.x << "," << details->Pos.y
	     << " size " << details->Size.x << "x" << details->Size.y);
	auto radius = [&] { return UIEditorPanel::liveTree(rel)->find(4)->cornerRadius.x; };
	const float authored = radius();
	const float x = details->Pos.x + details->Size.x * 0.7f;
	bool found = false;
	for (float y = details->Pos.y + 8.0f; y < details->Pos.y + details->Size.y - 8.0f && !found; y += 9.0f)
	{
		io.AddMousePosEvent(x, y);
		d.frame(false);
		d.frame(true);
		io.AddMousePosEvent(x + 40.0f, y);
		d.frame(true);
		io.AddMousePosEvent(x + 4000.0f, y);
		d.frame(true);
		d.frame(false);
		d.frame(false);
		found = radius() != authored;
	}
	d.shoot("widget-designer-radius-cap");
	REQUIRE(found);
	const HE::UIElement& e = *UIEditorPanel::liveTree(rel)->find(4);
	const HE::UIWidgetRect r = HE::uiElementRect(*UIEditorPanel::liveTree(rel), e);
	CHECK(radius() == doctest::Approx(std::min(r.w, r.h) * 0.5f));

	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// ── Eye, padlock, search and the canvas menu (Thema 342) ─────────────────────
TEST_CASE("ui shot: widget designer — hidden and locked rows, the search list, the canvas's right-click menu")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "HideLock342";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	const std::string rel = "UI/HideLock342.hasset";
	UIWidgetAsset asset;
	asset.name     = "HideLock342";
	asset.path     = rel;
	asset.treeJson = HE::uiWidgetTreeToJson(samplePage());
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "HideLock342.hasset").string() };
	d.shoot("widget-designer-warmup");
	ImGuiIO& io = ImGui::GetIO();

	// Canvas units → screen, as drawCanvas places them (fit scale, centred).
	auto screenOf = [&](float cx, float cy)
	{
		ImVec2 p(0.0f, 0.0f);
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (std::strstr(w->Name, "##uiw_canvas"))
			{
				const float s = std::min(w->InnerRect.GetWidth() / 1280.0f, w->InnerRect.GetHeight() / 720.0f) * 0.92f;
				p = ImVec2((w->InnerRect.Min.x + w->InnerRect.Max.x) * 0.5f + (cx - 640.0f) * s,
				           (w->InnerRect.Min.y + w->InnerRect.Max.y) * 0.5f + (cy - 360.0f) * s);
			}
		return p;
	};
	auto click = [&](const ImVec2& p, ImGuiMouseButton button = ImGuiMouseButton_Left)
	{
		io.AddMousePosEvent(p.x, p.y);
		d.frame(false);
		io.AddMouseButtonEvent(button, true);
		d.frame(button == ImGuiMouseButton_Left);
		io.AddMouseButtonEvent(button, false);
		d.frame(false);
		d.frame(false);
	};
	auto selected = [&] { return UIEditorPanel::selectedElement(d.assetPath); };
	const ImVec2 onStart = screenOf(640.0f, 488.0f);   // the Start button (4), over the Background (1)
	const ImVec2 onPage  = screenOf(200.0f, 600.0f);   // only the Background there

	click(onStart);
	REQUIRE(selected() == 4);

	// Locked: the click goes through to what lies under it.
	UIEditorPanel::setDesignLocked(d.assetPath, 4, true);
	click(onPage);
	click(onStart);
	CHECK(selected() == 1);
	// …and with that hidden as well, to nothing at all. A hidden parent hides
	// nothing here that is not its child: the page's elements are siblings.
	UIEditorPanel::setDesignHidden(d.assetPath, 1, true);
	click(onStart);
	CHECK(selected() == 0);
	click(onPage);
	CHECK(selected() == 0);
	// None of it is in the document.
	{
		const HE::UIWidgetTree* t = UIEditorPanel::liveTree(rel);
		REQUIRE(t);
		CHECK(t->find(1)->visible);
		CHECK(t->find(1)->renderOpacity == doctest::Approx(1.0f));
		CHECK_FALSE(UIEditorPanel::isDirtyByContentPath(rel));
	}
	d.shoot("widget-designer-hide-lock");

	UIEditorPanel::setDesignLocked(d.assetPath, 4, false);
	UIEditorPanel::setDesignHidden(d.assetPath, 1, false);

	// A right click on an element that is not selected selects it and opens
	// the menu; a right DRAG pans and opens nothing.
	click(onPage);
	REQUIRE(selected() == 1);
	click(onStart, ImGuiMouseButton_Right);
	CHECK(selected() == 4);
	CHECK(ImGui::GetCurrentContext()->OpenPopupStack.Size == 1);
	ImGui::GetCurrentContext()->OpenPopupStack.clear();   // dismissed
	d.frame(false);
	io.AddMousePosEvent(onPage.x, onPage.y);
	d.frame(false);
	io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
	d.frame(false);
	for (int i = 1; i <= 5; ++i) { io.AddMousePosEvent(onPage.x + 8.0f * float(i), onPage.y); d.frame(false); }
	io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
	d.frame(false);
	d.frame(false);
	CHECK(ImGui::GetCurrentContext()->OpenPopupStack.Size == 0);
	CHECK(selected() == 4);

	// The search box: a flat list of the hits, each still a row that selects.
	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	CHECK(UIEditorPanel::hierarchyRowsDrawn() == 4);
	UIEditorPanel::setHierarchyFilter(d.assetPath, "LOG");
	d.frame(false);
	d.frame(false);
	CHECK(UIEditorPanel::hierarchyRowsDrawn() == 1);
	REQUIRE(d.clickRow(d.hierarchyRowId("Logo##hn2")));
	CHECK(selected() == 2);
	UIEditorPanel::setHierarchyFilter(d.assetPath, "text");   // by type: the Title
	d.frame(false);
	CHECK(UIEditorPanel::hierarchyRowsDrawn() == 1);
	UIEditorPanel::setHierarchyFilter(d.assetPath, "");
	d.frame(false);
	CHECK(UIEditorPanel::hierarchyRowsDrawn() == 4);

	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// ── The hierarchy column draws only the rows in view (EDT-1802) ──────────────
// A page of a few hundred elements, scrolled into its middle, with a container
// folded above the view: the clipped column must be the same picture as the one
// with every row submitted, and submit only about a screenful of rows.
TEST_CASE("ui shot: widget designer — the hierarchy clips rows out of view")
{
	Harness harness;

	const std::filesystem::path root = tempRoot();
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	HE::UIWidgetTree page;
	page.canvasWidth = 1280.0f; page.canvasHeight = 720.0f;
	auto add = [&](HE::UIWidgetType type, const std::string& name, int parent) -> int
	{
		const int id = page.add(type);
		HE::UIElement& e = *page.find(id);
		e.name = name;
		e.parentId = parent;
		return id;
	};
	add(HE::UIWidgetType::Panel, "Header", 0);
	const int folded = add(HE::UIWidgetType::VerticalBox, "Folded", 0);
	for (int i = 0; i < 40; ++i) add(HE::UIWidgetType::Text, "Hidden " + std::to_string(i), folded);
	const int list = add(HE::UIWidgetType::VerticalBox, "List", 0);
	int total = 2 + 40 + 1;
	for (int i = 0; i < 300; ++i)
	{
		const int row = add(i % 10 == 0 ? HE::UIWidgetType::Panel : HE::UIWidgetType::Text,
		                    "Row " + std::to_string(i), list);
		++total;
		if (i % 10 == 0)
			for (int k = 0; k < 2; ++k) { add(HE::UIWidgetType::Text, "Cell " + std::to_string(i) + "." + std::to_string(k), row); ++total; }
	}
	add(HE::UIWidgetType::Panel, "Footer", 0);
	++total;

	UIWidgetAsset asset;
	asset.name     = "LongList";
	asset.path     = "UI/LongList.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "LongList.hasset").string() };
	d.height = 900;

	const auto treeWindow = []() -> ImGuiWindow*
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (std::strstr(w->Name, "##uiw_tree")) return w;
		return nullptr;
	};
	UIEditorPanel::setHierarchyRowClipping(false);
	d.shoot("widget-designer-long-warmup");
	ImGuiWindow* tw = treeWindow();
	REQUIRE(tw);
	// Fold the first box (a root, so its id is its label under the column's own).
	tw->StateStorage.SetInt(d.hierarchyRowId("Folded##hn" + std::to_string(folded)), 0);
	d.shoot("widget-designer-long-folded");
	CHECK(UIEditorPanel::hierarchyRowsDrawn() == total - 40);
	ImGui::SetScrollY(tw, tw->ScrollMax.y * 0.5f);
	const he_ui::Image all = d.shoot("widget-designer-long-all");
	REQUIRE(all.valid());
	CHECK(tw->Scroll.y > 1000.0f);

	UIEditorPanel::setHierarchyRowClipping(true);
	const he_ui::Image clipped = d.shoot("widget-designer-long-clipped");
	REQUIRE(clipped.valid());
	const int drawn = UIEditorPanel::hierarchyRowsDrawn();
	INFO("rows submitted with clipping: " << drawn << " of " << total - 40);
	CHECK(drawn > 10);
	CHECK(drawn < 120);
	int differ = 0;
	for (int y = 0; y < all.height; ++y)
		for (int x = 0; x < all.width; ++x)
		{
			std::uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
			all.pixel(x, y, r0, g0, b0, a0);
			clipped.pixel(x, y, r1, g1, b1, a1);
			if (r0 != r1 || g0 != g1 || b0 != b1) ++differ;
		}
	CHECK(differ == 0);
	// The scroll range is the same as with every row laid out.
	const float maxClipped = tw->ScrollMax.y;
	UIEditorPanel::setHierarchyRowClipping(false);
	d.shoot("widget-designer-long-all-again");
	CHECK(tw->ScrollMax.y == doctest::Approx(maxClipped));

	UIEditorPanel::setHierarchyRowClipping(true);
	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove(root / "UI" / "LongList.hasset", ec);
}

// ── The canvas drawn by the renderer ─────────────────────────────────────────
// With a renderer that has a UI preview path, the designer no longer paints an
// ImGui imitation of the widget: it hands the renderer the quads the RUNTIME
// would (HE::uiEmitElement) and shows the picture that comes back. Here the
// "renderer" is the software UI rasterizer (UIPreviewRenderer, top of file), so
// the picture can be looked at; the assertion that matters is that the quads
// ARE the runtime's — the same list WidgetManager::extract produces for the
// same widget at the same size.
TEST_CASE("ui shot: widget designer — the canvas is the renderer's picture of the runtime's quads")
{
	Harness harness;
	const std::filesystem::path root = tempRoot();
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	// The sample page plus a card carrying everything "Schicht 0" stamps on:
	// rounded corners, a border, a gradient, a drop shadow, a rotation.
	HE::UIWidgetTree page = samplePage();
	{
		HE::UIElement& card = *page.find(page.add(HE::UIWidgetType::Panel));
		card.name = "Card";
		HE::uiSetAnchorPreset(card, 0);
		card.pivotX = card.pivotY = 0.0f;
		card.posX = 80.0f; card.posY = 420.0f; card.sizeX = 300.0f; card.sizeY = 200.0f;
		card.setProp("Color", HE::UIPropValue::ofColor({ 0.85f, 0.30f, 0.20f, 1.0f }));
		card.cornerRadius = glm::vec4(24.0f);
		card.borderWidth = 4.0f; card.borderColor = glm::vec4(1.0f, 0.8f, 0.2f, 1.0f);
		card.gradient = true; card.gradientColor = glm::vec4(0.2f, 0.3f, 0.9f, 1.0f);
		card.shadow = true; card.shadowColor = glm::vec4(0.0f, 0.0f, 0.0f, 0.6f);
		card.shadowBlur = 12.0f; card.shadowOffsetX = 6.0f; card.shadowOffsetY = 6.0f;
		card.rotation = 8.0f;
	}
	UIWidgetAsset asset;
	asset.name     = "RenderedPage";
	asset.path     = "UI/RenderedPage.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;   // top-down handle, no V flip

	Designer d{ ctx, (root / "UI" / "RenderedPage.hasset").string() };
	const he_ui::Image img = d.shoot("widget-designer-rendered-canvas");
	REQUIRE(img.valid());
	REQUIRE(renderer.calls > 0);
	REQUIRE(renderer.lastW > 100);
	REQUIRE(renderer.lastH > 100);

	// The designer's element quads, without its grid. The first is the
	// Background panel at the canvas origin, which gives the zoom and offset.
	std::vector<UIRenderObject> designer;
	for (const UIRenderObject& q : renderer.lastQuads)
		if (!isGridQuad(q)) designer.push_back(q);
	REQUIRE_FALSE(designer.empty());
	const glm::vec2 off = designer.front().position;
	const float k = designer.front().size.x / 1280.0f;
	REQUIRE(k > 0.1f);

	// The runtime's quads for the same widget at the same size.
	WidgetManager wm;
	const int id = wm.createWidget(cm, "UI/RenderedPage.hasset");
	REQUIRE(id != 0);
	wm.showWidget(id);
	std::vector<UIRenderObject> runtime;
	wm.extract(1280.0f * k, 720.0f * k, runtime);

	REQUIRE(designer.size() == runtime.size());
	for (std::size_t i = 0; i < runtime.size(); ++i)
	{
		const UIRenderObject& a = designer[i];
		const UIRenderObject& b = runtime[i];
		INFO("quad " << i);
		CHECK(a.position.x - off.x == doctest::Approx(b.position.x).epsilon(1e-3));
		CHECK(a.position.y - off.y == doctest::Approx(b.position.y).epsilon(1e-3));
		CHECK(a.size.x == doctest::Approx(b.size.x).epsilon(1e-3));
		CHECK(a.size.y == doctest::Approx(b.size.y).epsilon(1e-3));
		CHECK(a.color == b.color);
		CHECK(a.type == b.type);
		CHECK(a.cornerRadius == b.cornerRadius);
		CHECK(a.borderWidth == doctest::Approx(b.borderWidth));
		CHECK(a.gradient == b.gradient);
		CHECK(a.blur == doctest::Approx(b.blur));
		CHECK(a.rotation == doctest::Approx(b.rotation));
		CHECK(a.uvMin == b.uvMin);
		CHECK(a.uvMax == b.uvMax);
	}

	// A Retina screen: twice the framebuffer pixels per point. The target and
	// every quad in it double, so the picture stays sharp instead of being
	// stretched over the canvas.
	{
		const uint32_t w1 = renderer.lastW, h1 = renderer.lastH;
		ImGui::GetIO().DisplayFramebufferScale = ImVec2(2.0f, 2.0f);
		d.shoot("widget-designer-rendered-canvas-retina");
		ImGui::GetIO().DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
		CHECK(renderer.lastW >= 2 * w1 - 2);
		CHECK(renderer.lastW <= 2 * w1 + 2);
		CHECK(renderer.lastH >= 2 * h1 - 2);
		CHECK(renderer.lastH <= 2 * h1 + 2);
		std::vector<UIRenderObject> retina;
		for (const UIRenderObject& q : renderer.lastQuads)
			if (!isGridQuad(q)) retina.push_back(q);
		REQUIRE(retina.size() == designer.size());
		CHECK(retina.front().size.x == doctest::Approx(designer.front().size.x * 2.0f).epsilon(1e-3));
	}

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// A material's parameters are rows of the element that uses it: the material's
// own values until one is changed, and then the element's. The canvas draws the
// element with the instance that holds its values, like the runtime will.
TEST_CASE("ui shot: widget designer — a material's parameters are rows of the element")
{
	Harness harness;
	const std::filesystem::path root = tempRoot() / "matparams";
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	const char* matPath = "mem://mats/designer-glow.hasset";
	MaterialAsset mat;
	mat.type = HE::AssetType::Material;
	mat.name = "Glow";
	mat.path = matPath;
	mat.customShaderFragGlsl = "// shader";
	mat.graphParamNames = { "Glow Color", "Strength", "Pulse", "Offset" };
	mat.graphParamTypes = { uint8_t(HE::MatParamKind::Color), uint8_t(HE::MatParamKind::Float),
	                        uint8_t(HE::MatParamKind::Bool),  uint8_t(HE::MatParamKind::Vec2) };
	mat.graphParamMinMax = { 0.0f, 0.0f,  0.0f, 2.0f,  0.0f, 0.0f,  0.0f, 0.0f };
	mat.shaderParamData = { 0.2f, 0.6f, 1.0f, 1.0f,   0.5f, 0, 0, 0,   1.0f, 0, 0, 0,   4.0f, 8.0f, 0, 0 };
	const HE::UUID matId = cm.registerMaterial(std::move(mat));

	HE::UIWidgetTree page = samplePage();
	HE::UIElement* start = nullptr;
	for (auto& ep : page.elements) if (ep && ep->name == "Start") start = ep.get();
	REQUIRE(start);
	start->material = matPath;
	start->materialParams = { { "Strength", { 1.5f, 0.0f, 0.0f, 0.0f } } };
	const int startId = start->id;

	UIWidgetAsset asset;
	asset.name = "MatParams"; asset.path = "UI/MatParams.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;

	Designer d{ ctx, (root / "UI" / "MatParams.hasset").string() };
	d.shoot("widget-designer-matparams-warmup");
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn" + std::to_string(startId))));
	d.frame(false);
	REQUIRE(d.openSection("Material"));
	const he_ui::Image img = d.shoot("widget-designer-material-params");
	REQUIRE(img.valid());

	// The canvas drew the button with an instance of the material that holds
	// the element's Strength, and left the material as it was.
	HE::UUID drawn{};
	for (const UIRenderObject& q : renderer.lastQuads)
		if (q.materialAssetId != HE::UUID{}) drawn = q.materialAssetId;
	REQUIRE(drawn != HE::UUID{});
	CHECK(drawn != matId);
	float v[4] = {};
	REQUIRE(cm.getMaterialParam(drawn, "Strength", v));
	CHECK(v[0] == doctest::Approx(1.5f));
	REQUIRE(cm.getMaterialParam(matId, "Strength", v));
	CHECK(v[0] == doctest::Approx(0.5f));

	// Dragging the value: twenty steps, and the content manager holds as many
	// materials as before — the element's one instance was rewritten, and it
	// is what the canvas draws with.
	const std::string rel = "UI/MatParams.hasset";
	const size_t before = cm.enumerateIds().size();
	for (int step = 1; step <= 20; ++step)
	{
		UIEditorPanel::liveTree(rel)->find(startId)->materialParams =
			{ { "Strength", { 2.0f + 0.1f * static_cast<float>(step), 0.0f, 0.0f, 0.0f } } };
		UIEditorPanel::markEdited(ctx, rel);
		d.frame(false);
		d.frame(false);
	}
	CHECK(cm.enumerateIds().size() == before);
	HE::UUID after{};
	for (const UIRenderObject& q : renderer.lastQuads)
		if (q.materialAssetId != HE::UUID{}) after = q.materialAssetId;
	CHECK(after == drawn);
	REQUIRE(cm.getMaterialParam(after, "Strength", v));
	CHECK(v[0] == doctest::Approx(4.0f));

	// The same for a state effect that needs a shader (a glow while hovered),
	// on an element without a material of its own: one generated material,
	// rewritten as the glow is dragged — and the picture follows, which is the
	// part a material kept under one id could get wrong.
	int bgId = 0;
	for (const auto& ep : UIEditorPanel::liveTree(rel)->elements)
		if (ep && ep->hasMaterialSlot() && ep->material.empty() && ep->id != startId) { bgId = ep->id; break; }
	REQUIRE(bgId != 0);
	UIEditorPanel::setPreviewState(d.assetPath, 1);
	REQUIRE(d.clickRow(d.hierarchyRowId(UIEditorPanel::liveTree(rel)->find(bgId)->name + "##hn" + std::to_string(bgId))));
	SoftwareRenderer sw;
	sw.Initialize(nullptr);
	sw.SetContentManager(&cm);
	auto picture = [&](float glow)
	{
		UIEditorPanel::liveTree(rel)->find(bgId)->stateEffects[0].glow = { 1.0f, 0.2f, 0.1f, glow };
		UIEditorPanel::markEdited(ctx, rel);
		d.frame(false);
		d.frame(false);
		std::vector<uint8_t> px;
		REQUIRE(sw.RasterizeUI(renderer.lastQuads, 1280, 1600, glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), px));
		return px;
	};
	// The drawn glow material's shader source: the numbers are parameters, so a
	// drag must leave it as it is (nothing generated, nothing compiled).
	auto glowSource = [&]
	{
		std::string src;
		for (const UIRenderObject& q : renderer.lastQuads)
			if (const MaterialAsset* m = q.materialAssetId == HE::UUID{} ? nullptr : cm.getMaterial(q.materialAssetId);
			    m && m->name == "UI State Effects") src = m->customShaderFragGlsl;
		return src;
	};
	const std::vector<uint8_t> faint = picture(0.2f);
	const std::string faintSource = glowSource();
	CHECK_FALSE(faintSource.empty());
	const size_t withFx = cm.enumerateIds().size();
	CHECK(withFx == before + 2);   // the canvas's and the design-time run's, one each
	for (int step = 3; step <= 9; ++step) picture(0.1f * static_cast<float>(step));
	const std::vector<uint8_t> strong = picture(1.0f);
	CHECK(cm.enumerateIds().size() == withFx);
	CHECK(faint != strong);
	CHECK(glowSource() == faintSource);
	// A setting that was off comes on: the one case that builds the shader anew.
	UIEditorPanel::liveTree(rel)->find(bgId)->stateEffects[0].sheen = 0.5f;
	// (No picture compared: where the sheen's band is depends on the clock.)
	picture(1.0f);
	CHECK(glowSource() != faintSource);
	CHECK(cm.enumerateIds().size() == withFx);

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// ── The designer's comforts (Thema 342) ──────────────────────────────────────
// The pivot dragged on the canvas, distances while dragging, an embedded widget
// opened by a double click, Try naming what the pointer is on, several elements
// edited at once, the strip of a widget without animations, the palette as a
// list, and the view a document was left with.
TEST_CASE("ui shot: widget designer — pivot drag, open embedded, Try names the hover, several edited at once, the view kept")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "Comfort342";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	{
		HE::UIWidgetTree card;
		card.canvasWidth = 300.0f; card.canvasHeight = 160.0f;
		HE::UIElement& bg = *card.find(card.add(HE::UIWidgetType::Panel));
		HE::uiSetAnchorPreset(bg, 0);
		bg.pivotX = bg.pivotY = 0.0f;
		bg.sizeX = 300.0f; bg.sizeY = 160.0f;
		UIWidgetAsset a;
		a.name = "Card"; a.path = "UI/Card.hasset";
		a.treeJson = HE::uiWidgetTreeToJson(card);
		REQUIRE(cm.registerWidget(std::move(a)) != HE::UUID{});
	}
	const std::string rel = "UI/Comfort342.hasset";
	int refId = 0;
	{
		HE::UIWidgetTree page = samplePage();
		// The Logo (2) turns about its middle, where it was: 540,120 200x200.
		HE::UIElement& logo = *page.find(2);
		logo.texture.clear();
		logo.pivotX = logo.pivotY = 0.5f;
		logo.posX += 100.0f; logo.posY += 100.0f;
		HE::UIElement& ref = *page.find(page.add(HE::UIWidgetType::WidgetRef));
		refId = ref.id;
		ref.name = "Card";
		HE::uiSetAnchorPreset(ref, 0);
		ref.pivotX = ref.pivotY = 0.0f;
		ref.posX = 60.0f; ref.posY = 60.0f; ref.sizeX = 300.0f; ref.sizeY = 160.0f;
		ref.setProp("Widget", HE::UIPropValue::ofString("UI/Card.hasset"));
		// A control with text of its own and no 3×3 grid: the one-row Text Align.
		HE::UIElement& check = *page.find(page.add(HE::UIWidgetType::CheckBox));
		check.name = "Check";
		HE::uiSetAnchorPreset(check, 0);
		check.pivotX = check.pivotY = 0.0f;
		check.posX = 900.0f; check.posY = 560.0f; check.sizeX = 240.0f; check.sizeY = 40.0f;
		check.textAlign = 2;
		UIWidgetAsset asset;
		asset.name = "Comfort342"; asset.path = rel;
		asset.treeJson = HE::uiWidgetTreeToJson(page);
		REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});
	}

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "Comfort342.hasset").string() };
	d.shoot("widget-designer-warmup");
	ImGuiIO& io = ImGui::GetIO();
	auto window = [&](const char* part) -> ImGuiWindow*
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (w->Active && std::strstr(w->Name, part)) return w;
		return nullptr;
	};
	// Canvas units → screen, as drawCanvas places them (fit scale, centred).
	auto screenOf = [&](float cx, float cy)
	{
		ImVec2 p(0.0f, 0.0f);
		if (const ImGuiWindow* w = window("##uiw_canvas"))
		{
			const float s = std::min(w->InnerRect.GetWidth() / 1280.0f, w->InnerRect.GetHeight() / 720.0f) * 0.92f;
			p = ImVec2((w->InnerRect.Min.x + w->InnerRect.Max.x) * 0.5f + (cx - 640.0f) * s,
			           (w->InnerRect.Min.y + w->InnerRect.Max.y) * 0.5f + (cy - 360.0f) * s);
		}
		return p;
	};
	auto click = [&](const ImVec2& p)
	{
		io.AddMousePosEvent(p.x, p.y);
		d.frame(false);
		d.frame(true);
		d.frame(false);
		d.frame(false);
	};
	auto selected = [&] { return UIEditorPanel::selectedElement(d.assetPath); };
	auto tree = [&]() -> HE::UIWidgetTree& { return *UIEditorPanel::liveTree(rel); };

	// No animation: the strip under the canvas is one line.
	{
		const ImGuiWindow* tw = window("##uiw_timeline");
		REQUIRE(tw);
		CHECK(tw->Size.y < 60.0f);
	}

	// ── The pivot, dragged a quarter in: the element stays where it is ───────
	click(screenOf(640.0f, 220.0f));
	REQUIRE(selected() == 2);
	{
		const HE::UIWidgetRect r0 = HE::uiElementRect(tree(), *tree().find(2));
		const ImVec2 a = screenOf(640.0f, 220.0f), b = screenOf(590.0f, 170.0f);
		io.AddMousePosEvent(a.x, a.y);
		d.frame(false);
		d.frame(true);
		io.AddMousePosEvent((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
		d.frame(true);
		io.AddMousePosEvent(b.x, b.y);
		d.frame(true);
		d.frame(false);
		d.frame(false);
		const HE::UIElement& logo = *tree().find(2);
		CHECK(logo.pivotX == doctest::Approx(0.25f).epsilon(0.05));
		CHECK(logo.pivotY == doctest::Approx(0.25f).epsilon(0.05));
		const HE::UIWidgetRect r1 = HE::uiElementRect(tree(), logo);
		CHECK(r1.x == doctest::Approx(r0.x));
		CHECK(r1.y == doctest::Approx(r0.y));
		CHECK(r1.w == doctest::Approx(r0.w));
		CHECK(selected() == 2);
	}

	// ── Distances: the numbers, and a drag that shows them ───────────────────
	{
		float dist[4];
		UIEditorPanel::distancesToFrame({ 10.0f, 20.0f, 30.0f, 40.0f }, { 0.0f, 0.0f, 100.0f, 100.0f }, dist);
		CHECK(dist[0] == doctest::Approx(10.0f));
		CHECK(dist[1] == doctest::Approx(20.0f));
		CHECK(dist[2] == doctest::Approx(60.0f));
		CHECK(dist[3] == doctest::Approx(40.0f));

		click(screenOf(640.0f, 488.0f));
		REQUIRE(selected() == 4);
		const ImVec2 a = screenOf(640.0f, 488.0f);
		io.AddMousePosEvent(a.x, a.y);
		d.frame(false);
		d.frame(true);
		io.AddMousePosEvent(a.x + 60.0f, a.y + 30.0f);
		d.frame(true);
		he_ui::Image held;
		d.frame(true, &held);
		if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
			he_ui::writeBmp(held, std::string(dir) + "/widget-designer-drag-distances.bmp");
		d.frame(false);
		d.frame(false);
		CHECK(tree().find(4)->posX > 540.0f);
	}

	// ── A double click on an embedded widget asks for its own tab ────────────
	{
		CHECK(UIEditorPanel::takeOpenRequest().empty());
		const ImVec2 c = screenOf(210.0f, 140.0f);
		io.AddMousePosEvent(c.x, c.y);
		d.frame(false);
		d.frame(true);
		d.frame(false);
		d.frame(true);
		d.frame(false);
		CHECK(selected() == refId);
		CHECK(UIEditorPanel::takeOpenRequest() == "UI/Card.hasset");
		CHECK(UIEditorPanel::takeOpenRequest().empty());
	}

	// ── A click on the pivot dot is still a click on what lies there ─────────
	{
		// The Background's pivot is put on the Start button: a press on the dot
		// that does not travel picks the button, as a press beside it would.
		const float px = tree().find(4)->posX + 40.0f, py = tree().find(4)->posY + 20.0f;
		HE::UIElement& bg = *tree().find(1);
		bg.pivotX = px / 1280.0f; bg.pivotY = py / 720.0f;
		bg.posX = px; bg.posY = py;
		UIEditorPanel::markEdited(ctx, rel);
		click(screenOf(200.0f, 600.0f));
		REQUIRE(selected() == 1);
		click(screenOf(px, py));
		CHECK(selected() == 4);
		CHECK(tree().find(1)->pivotX == doctest::Approx(px / 1280.0f));
	}

	// ── The palette as a list ────────────────────────────────────────────────
	UIEditorPanel::setPaletteList(true);
	click(screenOf(1020.0f, 580.0f));              // the check box: its Text Align is the one-row grid
	CHECK(tree().find(selected())->name == "Check");
	d.shoot("widget-designer-palette-list");
	UIEditorPanel::setPaletteList(false);

	// ── Try says what the pointer is on ──────────────────────────────────────
	{
		const HE::UIElement& start = *tree().find(4);
		const ImVec2 s = screenOf(start.posX + 100.0f, start.posY + 28.0f);
		UIEditorPanel::setTryMode(d.assetPath, true);
		io.AddMousePosEvent(s.x, s.y);
		d.frame(false);
		d.frame(false);
		d.frame(false);
		const std::string status = UIEditorPanel::tryStatus(d.assetPath);
		INFO("status: " << status);
		CHECK(status.find("Pointer on: Start") != std::string::npos);
		d.shoot("widget-designer-try-status");
		UIEditorPanel::setTryMode(d.assetPath, false);
		d.frame(false);
		CHECK(UIEditorPanel::tryStatus(d.assetPath).empty());
	}

	// ── Several selected: a change in Details goes to all of them ────────────
	{
		click(screenOf(200.0f, 600.0f));               // the Background (1)
		REQUIRE(selected() == 1);
		const ImVec2 onStart = screenOf(tree().find(4)->posX + 100.0f, tree().find(4)->posY + 28.0f);
		io.AddKeyEvent(ImGuiMod_Shift, true);
		click(onStart);
		io.AddKeyEvent(ImGuiMod_Shift, false);
		d.frame(false);
		const int primary = selected();
		REQUIRE((primary == 1 || primary == 4));
		const int other = primary == 1 ? 4 : 1;
		REQUIRE(d.openSection("Surface"));
		d.frame(false);
		d.frame(false);
		const ImGuiWindow* details = window("##uiw_details");
		REQUIRE(details);
		auto radius = [&](int id) { return tree().find(id)->cornerRadius.x; };
		const float was[2] = { radius(primary), radius(other) };
		// The scan drags the second field of every pair (x = 0.7 of the panel):
		// the other element's first field must stay its own.
		const float otherX = tree().find(other)->posX, otherW = tree().find(other)->sizeX;
		const float primaryX = tree().find(primary)->posX;
		const float x = details->Pos.x + details->Size.x * 0.7f;
		bool found = false;
		for (float y = details->Pos.y + 8.0f; y < details->Pos.y + details->Size.y - 8.0f && !found; y += 9.0f)
		{
			io.AddMousePosEvent(x, y);
			d.frame(false);
			d.frame(true);
			io.AddMousePosEvent(x + 40.0f, y);
			d.frame(true);
			io.AddMousePosEvent(x + 90.0f, y);
			d.frame(true);
			d.frame(false);
			d.frame(false);
			found = radius(primary) != was[0];
		}
		d.shoot("widget-designer-multi-edit");
		REQUIRE(found);
		CHECK(radius(other) == doctest::Approx(radius(primary)));
		REQUIRE(tree().find(primary)->posX == doctest::Approx(primaryX));   // the scan never touched X
		CHECK(tree().find(other)->posX == doctest::Approx(otherX));
		CHECK(tree().find(other)->sizeX == doctest::Approx(otherW));
		CHECK(tree().find(other)->posY == doctest::Approx(tree().find(primary)->posY));   // Y it did
		// One release was one undo step, for both.
		io.AddMousePosEvent(screenOf(640.0f, 20.0f).x, screenOf(640.0f, 20.0f).y);
		d.frame(false);
		io.AddKeyEvent(ImGuiMod_Ctrl, true);
		io.AddKeyEvent(ImGuiKey_Z, true);
		d.frame(false);
		io.AddKeyEvent(ImGuiKey_Z, false);
		io.AddKeyEvent(ImGuiMod_Ctrl, false);
		d.frame(false);
		CHECK(radius(primary) == doctest::Approx(was[0]));
		CHECK(radius(other) == doctest::Approx(was[1]));
	}

	// ── The view a document is left with is the one it comes back to ─────────
	UIEditorPanel::keepViewsInMemory(true);
	UIEditorPanel::setCanvasZoom(d.assetPath, 2.0f);
	d.frame(false);
	d.frame(false);
	UIEditorPanel::forget(d.assetPath);
	d.frame(false);
	CHECK(UIEditorPanel::canvasZoom(d.assetPath) == doctest::Approx(2.0f));
	UIEditorPanel::keepViewsInMemory(false);

	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}

// A Carousel and a Toast on the canvas. The carousel draws its arrows and dots
// from a page count the LAYOUT pass caches, so the designer must come out with
// the runtime's quads for it; the toast shows nothing until a message comes,
// and is on the canvas as a handle only.
TEST_CASE("ui shot: widget designer — a Carousel shows its arrows and dots, a Toast its handle")
{
	Harness harness;
	const std::filesystem::path root = tempRoot();
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	HE::UIWidgetTree page = samplePage();
	auto place = [&](int id, float x, float y, float w, float h)
	{
		HE::UIElement& e = *page.find(id);
		HE::uiSetAnchorPreset(e, 0);
		e.pivotX = e.pivotY = 0.0f;
		e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
	};
	const int car = page.add(HE::UIWidgetType::Carousel);
	page.find(car)->name = "Carousel";
	place(car, 80.0f, 400.0f, 420.0f, 240.0f);
	page.find(car)->setProp("Page", HE::UIPropValue::ofInt(1));
	page.find(car)->setProp("Page Color", HE::UIPropValue::ofColor({ 0.10f, 0.11f, 0.14f, 1.0f }));
	const glm::vec4 tints[3] = { { 0.75f, 0.28f, 0.22f, 1.0f }, { 0.20f, 0.55f, 0.35f, 1.0f },
	                             { 0.22f, 0.36f, 0.75f, 1.0f } };
	for (int i = 0; i < 3; ++i)
	{
		const int p = page.add(HE::UIWidgetType::Panel);
		page.find(p)->parentId = car;
		page.find(p)->name = "Page " + std::to_string(i + 1);
		page.find(p)->setProp("Color", HE::UIPropValue::ofColor(tints[i]));
	}
	const int toast = page.add(HE::UIWidgetType::Toast);
	page.find(toast)->name = "Toast";
	place(toast, 560.0f, 420.0f, 320.0f, 44.0f);

	UIWidgetAsset asset;
	asset.name     = "CarouselPage";
	asset.path     = "UI/CarouselPage.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;

	Designer d{ ctx, (root / "UI" / "CarouselPage.hasset").string() };
	const he_ui::Image img = d.shoot("widget-designer-carousel-toast");
	REQUIRE(img.valid());

	std::vector<UIRenderObject> designer;
	for (const UIRenderObject& q : renderer.lastQuads)
		if (!isGridQuad(q)) designer.push_back(q);
	REQUIRE_FALSE(designer.empty());
	const float k = designer.front().size.x / 1280.0f;
	REQUIRE(k > 0.1f);

	WidgetManager wm;
	const int id = wm.createWidget(cm, "UI/CarouselPage.hasset");
	REQUIRE(id != 0);
	wm.showWidget(id);
	std::vector<UIRenderObject> runtime;
	wm.extract(1280.0f * k, 720.0f * k, runtime);
	REQUIRE(designer.size() == runtime.size());
	// The second page's green is there and the other two pages are not.
	auto has = [&](const glm::vec4& c)
	{
		for (const UIRenderObject& q : designer) if (q.type == 0 && q.color == c) return true;
		return false;
	};
	CHECK(has(tints[1]));
	CHECK_FALSE(has(tints[0]));
	CHECK_FALSE(has(tints[2]));

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// The same, for a page that EMBEDS a component: a parameter set on the
// reference, a page child filling the component's slot, and the reference
// inside a clipping panel. The runtime grafts the component into the page; the
// designer lays it out on its own — both have to come out as the same quads.
// An application with Advanced Shader Effects off ships on the software
// renderer, so its designer canvas is the CPU rasterizer's picture: drawn by a
// SoftwareRenderer (RasterizeUI) and uploaded, not handed to the GPU preview.
// Asserted against the app's own frame: the same quads through the same
// rasterizer at the same size give the same pixels.
// The toolbar's State shows the SELECTION as the running application would in
// that state: the button's hovered and pressed colours, the runtime's focus
// ring, the disabled grey — while every other element stays as authored and
// the document is not touched.
TEST_CASE("ui shot: widget designer — the State switch shows the selection hovered, pressed, focused, disabled")
{
	Harness harness;
	const std::filesystem::path root = tempRoot() / "state";
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());
	HE::UIWidgetTree page = samplePage();
	const glm::vec4 normal (0.20f, 0.40f, 0.80f, 1.0f);
	const glm::vec4 hovered(0.30f, 0.60f, 0.95f, 1.0f);
	const glm::vec4 pressed(0.10f, 0.25f, 0.55f, 1.0f);
	{
		HE::UIElement& start = *page.find(4);   // the Button
		REQUIRE(start.type() == HE::UIWidgetType::Button);
		start.setProp("Normal Color",  HE::UIPropValue::ofColor(normal));
		start.setProp("Hovered Color", HE::UIPropValue::ofColor(hovered));
		start.setProp("Pressed Color", HE::UIPropValue::ofColor(pressed));
	}
	UIWidgetAsset asset;
	asset.name = "StatePage"; asset.path = "UI/StatePage.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;

	Designer d{ ctx, (root / "UI" / "StatePage.hasset").string() };
	d.shoot("widget-designer-state-warmup");
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));

	// The button's surface quad: the one whose rect is the button's, in the
	// authored colour family. Found by size, which every state keeps.
	auto buttonQuad = [&]() -> const UIRenderObject*
	{
		const UIRenderObject* best = nullptr;
		for (const UIRenderObject& q : renderer.lastQuads)
			if (!isGridQuad(q) && q.type == 0 && q.borderWidth <= 0.0f &&
			    std::abs(q.size.x / q.size.y - 200.0f / 56.0f) < 0.05f)
				best = best ? best : &q;
		return best;
	};
	auto shootState = [&](int state, const char* name)
	{
		UIEditorPanel::setPreviewState(d.assetPath, state);
		d.shoot(name);
		return renderer.lastQuads;
	};

	shootState(0, "widget-designer-state-normal");
	const UIRenderObject* q = buttonQuad();
	REQUIRE(q);
	CHECK(q->color == normal);
	const std::size_t normalCount = renderer.lastQuads.size();

	shootState(1, "widget-designer-state-hovered");
	q = buttonQuad(); REQUIRE(q);
	CHECK(q->color == hovered);

	shootState(2, "widget-designer-state-pressed");
	q = buttonQuad(); REQUIRE(q);
	CHECK(q->color == pressed);

	// Focused: exactly one more quad, the runtime's ring in its colour.
	const auto focused = shootState(3, "widget-designer-state-focused");
	CHECK(focused.size() == normalCount + 1);
	int rings = 0;
	for (const UIRenderObject& r : focused)
		if (r.borderWidth == 2.0f && r.borderColor == HE::kUIFocusRingColour && r.color.a == 0.0f) ++rings;
	CHECK(rings == 1);

	// Disabled: the authored colour knocked back by the runtime's dim.
	shootState(4, "widget-designer-state-disabled");
	q = buttonQuad(); REQUIRE(q);
	CHECK(q->color.r == doctest::Approx(normal.r * HE::kUIDisabledDim));
	CHECK(q->color.g == doctest::Approx(normal.g * HE::kUIDisabledDim));
	CHECK(q->color.b == doctest::Approx(normal.b * HE::kUIDisabledDim));

	// Only a way of looking: the document still has the button enabled.
	HE::UIWidgetTree* live = UIEditorPanel::liveTree("UI/StatePage.hasset");
	REQUIRE(live);
	CHECK(live->find(4)->enabled);
	CHECK_FALSE(UIEditorPanel::isDirtyByContentPath("UI/StatePage.hasset"));

	UIEditorPanel::setPreviewState(d.assetPath, 0);
	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// Thema 342 step 13: a state effect on a parent carries its children on the
// canvas as it does at runtime, and the Effects section is there to set it.
TEST_CASE("ui shot: widget designer — a hovered parent's state effect moves its children, Effects section")
{
	Harness harness;
	const std::filesystem::path root = tempRoot() / "fx342";
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	const glm::vec4 green(0.1f, 0.9f, 0.2f, 1.0f);
	HE::UIWidgetTree page;
	page.canvasWidth = 1280.0f; page.canvasHeight = 720.0f;
	const int card = page.add(HE::UIWidgetType::Panel);
	{
		HE::UIElement& e = *page.find(card);
		e.name = "Card";
		HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
		e.posX = 300.0f; e.posY = 200.0f; e.sizeX = 400.0f; e.sizeY = 200.0f;
		e.stateEffects[static_cast<int>(HE::UIEffectState::Hovered)].offsetX = 100.0f;
		e.stateEffects[static_cast<int>(HE::UIEffectState::Hovered)].glow = { 1.0f, 1.0f, 0.0f, 1.0f };
	}
	const int chip = page.add(HE::UIWidgetType::Panel);
	{
		HE::UIElement& e = *page.find(chip);
		e.name = "Chip"; e.parentId = card;
		HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
		e.posX = 20.0f; e.posY = 20.0f; e.sizeX = 60.0f; e.sizeY = 30.0f;
		e.setProp("Color", HE::UIPropValue::ofColor(green));
	}
	UIWidgetAsset asset;
	asset.name = "Fx342"; asset.path = "UI/Fx342.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;

	Designer d{ ctx, (root / "UI" / "Fx342.hasset").string() };
	d.shoot("widget-designer-fx-warmup");
	REQUIRE(d.clickRow(d.hierarchyRowId("Card##hn" + std::to_string(card))));
	REQUIRE(d.openSection("Effects"));

	auto chipX = [&]() -> float
	{
		for (const UIRenderObject& q : renderer.lastQuads)
			if (!isGridQuad(q) && q.color == green) return q.position.x;
		return -1.0f;
	};
	UIEditorPanel::setPreviewState(d.assetPath, 0);
	d.shoot("widget-designer-fx-normal");
	const float x0 = chipX();
	REQUIRE(x0 >= 0.0f);

	UIEditorPanel::setPreviewState(d.assetPath, 1);
	const he_ui::Image img = d.shoot("widget-designer-fx-hovered");
	REQUIRE(img.valid());
	const float x1 = chipX();
	CHECK(x1 > x0 + 10.0f);   // 100 canvas units at the canvas zoom, whatever that is

	// The document is as authored: looking is not editing.
	CHECK_FALSE(UIEditorPanel::isDirtyByContentPath("UI/Fx342.hasset"));

	UIEditorPanel::setPreviewState(d.assetPath, 0);
	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

TEST_CASE("ui shot: widget designer — an app on the software renderer gets the CPU picture")
{
	Harness harness;
	const std::filesystem::path root = tempRoot() / "swapp";
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	HE::UIWidgetTree page = samplePage();
	{
		HE::UIElement& card = *page.find(page.add(HE::UIWidgetType::Panel));
		card.name = "Card";
		HE::uiSetAnchorPreset(card, 0);
		card.pivotX = card.pivotY = 0.0f;
		card.posX = 80.0f; card.posY = 420.0f; card.sizeX = 300.0f; card.sizeY = 200.0f;
		card.setProp("Color", HE::UIPropValue::ofColor({ 0.85f, 0.30f, 0.20f, 1.0f }));
		card.cornerRadius = glm::vec4(24.0f);
		card.gradient = true; card.gradientColor = glm::vec4(0.2f, 0.3f, 0.9f, 1.0f);
	}
	UIWidgetAsset asset;
	asset.name = "AppPage"; asset.path = "UI/AppPage.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ProjectManager pm;
	pm.currentProject().appProject = true;
	pm.currentProject().advancedShaderEffects = false;
	ctx.projectManager = &pm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::OpenGL;   // an upload is top-down even here

	Designer d{ ctx, (root / "UI" / "AppPage.hasset").string() };
	const he_ui::Image img = d.shoot("widget-designer-software-app");
	REQUIRE(img.valid());
	CHECK(renderer.calls == 0);          // never the GPU preview
	REQUIRE(renderer.uploads > 0);
	REQUIRE(renderer.upW > 100);
	REQUIRE(renderer.upH > 100);

	WidgetManager wm;
	const int id = wm.createWidget(cm, "UI/AppPage.hasset");
	REQUIRE(id != 0);
	wm.showWidget(id);
	const int uploadsBefore = renderer.uploads;
	d.shoot("widget-designer-software-app-again");
	CHECK(renderer.uploads == uploadsBefore);   // nothing changed, nothing re-drawn

	// The app's own frame (the runtime's quads through a SoftwareRenderer at
	// the authored size) has the card's gradient colour at the card's centre.
	// The quads themselves are pinned equal to the runtime's by the test above;
	// this asks that the CPU rasterizer drew them: that colour is in the upload.
	std::vector<UIRenderObject> runtime;
	wm.extract(1280.0f, 720.0f, runtime);
	SoftwareRenderer sw;
	sw.Initialize(nullptr);
	sw.SetContentManager(&cm);
	std::vector<uint8_t> ref;
	REQUIRE(sw.RasterizeUI(runtime, 1280, 720, glm::vec4(12, 12, 14, 255) / 255.0f, ref));
	auto px = [](const std::vector<uint8_t>& p, int w, int x, int y)
	{ const size_t i = (size_t(y) * w + x) * 4; return glm::ivec3(p[i], p[i + 1], p[i + 2]); };
	const glm::ivec3 want = px(ref, 1280, 230, 520);
	// Find that colour in the upload, within the card: the picture is the
	// same rasterizer at another scale, so the card's centre colour is there.
	bool found = false;
	for (int y = 0; y < renderer.upH && !found; ++y)
		for (int x = 0; x < renderer.upW && !found; ++x)
		{
			const glm::ivec3 c = px(renderer.lastUpload, renderer.upW, x, y);
			found = std::abs(c.r - want.r) <= 2 && std::abs(c.g - want.g) <= 2 && std::abs(c.b - want.b) <= 2;
		}
	CHECK(found);

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

TEST_CASE("ui shot: widget designer — an embedded component draws as the runtime grafts it")
{
	Harness harness;
	const std::filesystem::path root = tempRoot() / "embed";
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	auto place = [](HE::UIWidgetTree& t, HE::UIWidgetType type, const char* name,
	                float x, float y, float w, float h, int parent = 0) -> HE::UIElement&
	{
		HE::UIElement& e = *t.find(t.add(type));
		e.parentId = parent;
		e.name = name;
		HE::uiSetAnchorPreset(e, 0);
		e.pivotX = e.pivotY = 0.0f;
		e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
		return e;
	};

	// The component: a rounded card, a label the host can set, a slot.
	HE::UIWidgetTree card;
	card.canvasWidth = 300.0f; card.canvasHeight = 160.0f;
	{
		HE::UIElement& bg = place(card, HE::UIWidgetType::Panel, "CardBg", 0, 0, 300, 160);
		bg.setProp("Color", HE::UIPropValue::ofColor({ 0.20f, 0.35f, 0.80f, 1.0f }));
		bg.cornerRadius = glm::vec4(16.0f);
		HE::UIElement& label = place(card, HE::UIWidgetType::Text, "Label", 12, 8, 276, 40);
		label.setProp("Text", HE::UIPropValue::ofString("default"));
		place(card, HE::UIWidgetType::NamedSlot, "Body", 12, 60, 276, 88);
		card.params.push_back({ "Label", label.id, "Text", "" });
	}
	{
		UIWidgetAsset a;
		a.name = "Card"; a.path = "UI/Card.hasset";
		a.treeJson = HE::uiWidgetTreeToJson(card);
		REQUIRE(cm.registerWidget(std::move(a)) != HE::UUID{});
	}

	// The page: the card twice, the second one half outside a clipping panel.
	HE::UIWidgetTree page;
	page.canvasWidth = 1280.0f; page.canvasHeight = 720.0f;
	{
		place(page, HE::UIWidgetType::Panel, "Background", 0, 0, 1280, 720);
		HE::UIElement& clip = place(page, HE::UIWidgetType::Panel, "Clip", 500, 100, 400, 300);
		clip.clipChildren = true;
		HE::UIElement& r1 = place(page, HE::UIWidgetType::WidgetRef, "First", 80, 100, 300, 160);
		auto* ref1 = dynamic_cast<HE::UIWidgetRef*>(&r1);
		REQUIRE(ref1);
		ref1->widgetPath = "UI/Card.hasset";
		ref1->paramValues.push_back({ "Label", HE::UIPropValue::ofString("Hello") });
		HE::UIElement& fill = place(page, HE::UIWidgetType::Panel, "Body", 0, 0, 276, 88, r1.id);
		fill.setProp("Color", HE::UIPropValue::ofColor({ 0.20f, 0.80f, 0.30f, 1.0f }));
		HE::UIElement& r2 = place(page, HE::UIWidgetType::WidgetRef, "Second", 300, 200, 300, 160, clip.id);
		auto* ref2 = dynamic_cast<HE::UIWidgetRef*>(&r2);
		REQUIRE(ref2);
		ref2->widgetPath = "UI/Card.hasset";
	}
	{
		UIWidgetAsset a;
		a.name = "EmbedPage"; a.path = "UI/EmbedPage.hasset";
		a.treeJson = HE::uiWidgetTreeToJson(page);
		REQUIRE(cm.registerWidget(std::move(a)) != HE::UUID{});
	}

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;

	Designer d{ ctx, (root / "UI" / "EmbedPage.hasset").string() };
	const he_ui::Image img = d.shoot("widget-designer-rendered-embed");
	REQUIRE(img.valid());
	REQUIRE(renderer.calls > 0);

	std::vector<UIRenderObject> designer;
	for (const UIRenderObject& q : renderer.lastQuads)
		if (!isGridQuad(q)) designer.push_back(q);
	REQUIRE_FALSE(designer.empty());
	const glm::vec2 off = designer.front().position;
	const float k = designer.front().size.x / 1280.0f;

	WidgetManager wm;
	const int id = wm.createWidget(cm, "UI/EmbedPage.hasset");
	REQUIRE(id != 0);
	wm.showWidget(id);
	std::vector<UIRenderObject> runtime;
	wm.extract(1280.0f * k, 720.0f * k, runtime);

	auto describe = [&](const UIRenderObject& q, glm::vec2 o)
	{
		std::ostringstream s;
		s << "pos " << q.position.x - o.x << "," << q.position.y - o.y
		  << " size " << q.size.x << "x" << q.size.y
		  << " col " << q.color.r << "," << q.color.g << "," << q.color.b << "," << q.color.a
		  << " type " << int(q.type) << " clip " << q.clipRect.x - (q.clipRect.z > 0 ? o.x : 0.0f)
		  << "," << q.clipRect.y - (q.clipRect.z > 0 ? o.y : 0.0f) << "," << q.clipRect.z << "," << q.clipRect.w;
		return s.str();
	};
	std::string dl, rl;
	for (const auto& q : designer) dl += describe(q, off) + "\n";
	for (const auto& q : runtime)  rl += describe(q, glm::vec2(0.0f)) + "\n";
	INFO("designer:\n" << dl << "runtime:\n" << rl);
	REQUIRE(designer.size() == runtime.size());
	for (std::size_t i = 0; i < runtime.size(); ++i)
	{
		const UIRenderObject& a = designer[i];
		const UIRenderObject& b = runtime[i];
		INFO("quad " << i);
		CHECK(a.position.x - off.x == doctest::Approx(b.position.x).epsilon(1e-3));
		CHECK(a.position.y - off.y == doctest::Approx(b.position.y).epsilon(1e-3));
		CHECK(a.size.x == doctest::Approx(b.size.x).epsilon(1e-3));
		CHECK(a.size.y == doctest::Approx(b.size.y).epsilon(1e-3));
		CHECK(a.color == b.color);
		CHECK(a.type == b.type);
		CHECK(a.clipRect.z == doctest::Approx(b.clipRect.z).epsilon(1e-3));
		CHECK(a.clipRect.w == doctest::Approx(b.clipRect.w).epsilon(1e-3));
	}

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// The shipped Pause Menu in the designer: the Focus view draws where the pad
// goes from each button and rings the Start Focus, and Bindings lists what a
// property is fed by. The block is the real asset, not a tree built here.
#ifdef HE_EDITOR_DEPS_DIR
TEST_CASE("ui shot: widget designer — the Pause Menu block, Focus view and Bindings")
{
	Harness harness;
	const std::filesystem::path root = tempRoot() / "blocks342";
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());
	// What makes the palette's engine list exist at all.
	cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

	HE::UIWidgetTree page;
	{
		ContentManager lib((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "Widgets").string());
		const UIWidgetAsset* shipped = lib.getWidget(lib.loadAsset("Game/PauseMenu.hasset"));
		REQUIRE(shipped);
		REQUIRE(HE::uiWidgetTreeFromJson(shipped->treeJson, page));
	}
	REQUIRE(page.startFocus != 0);
	// The root row: a nested row's id hangs under its parents' and they start folded.
	int dim = 0;
	for (const auto& e : page.elements)
		if (e && e->name == "Dim") dim = e->id;
	REQUIRE(dim != 0);
	page.find(dim)->setVarBinding("Visible", "Paused");

	UIWidgetAsset asset;
	asset.name = "Pause342"; asset.path = "UI/Pause342.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	{
		HorizonCode::Graph g;
		HorizonCode::Variable paused;
		paused.name = "Paused"; paused.type = HorizonCode::PinType::Bool;
		g.variables.push_back(paused);
		asset.graphJson = HorizonCode::toJson(g);
	}
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	// The path the palette files a game block under: the Game folder is how it
	// tells them from the application components.
	{
		const ContentManager::AssetFileList files = cm.assetFiles(HE::AssetType::Widget);
		REQUIRE(files);
		CHECK(std::any_of(files->begin(), files->end(), [](const ContentManager::AssetFileEntry& a)
		{ return a.path == "Engine/Widgets/Game/PauseMenu.hasset"; }));
	}

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	UIPreviewRenderer renderer;
	renderer.cm = &cm;
	ctx.renderer = &renderer;
	ctx.backend  = HE::RendererBackend::Metal;

	Designer d{ ctx, (root / "UI" / "Pause342.hasset").string() };
	d.shoot("widget-designer-blocks-warmup");
	REQUIRE(d.clickRow(d.hierarchyRowId("Dim##hn" + std::to_string(dim))));
	REQUIRE(d.openSection("Bindings"));
	// The palette's last list is the engine's: scroll it into the picture.
	for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
		if (std::strstr(w->Name, "##uiw_palette")) ImGui::SetScrollY(w, w->ScrollMax.y);
	const he_ui::Image plain = d.shoot("widget-designer-pause-plain");
	REQUIRE(plain.valid());

	UIEditorPanel::setFocusPaths(d.assetPath, true);
	const he_ui::Image focus = d.shoot("widget-designer-pause-focus");
	REQUIRE(focus.valid());
	// The arrows are the only thing that changed between the two frames.
	CHECK(focus.rgba != plain.rgba);
	CHECK_FALSE(UIEditorPanel::isDirtyByContentPath("UI/Pause342.hasset"));

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}
#endif

TEST_CASE("widget designer: Add Binding offers an Image's Texture, but not its Material")
{
	Harness harness;
	const std::filesystem::path root = tempRoot() / "bindtexture";
	std::filesystem::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());
	UIWidgetAsset asset;
	asset.name = "BindTexture"; asset.path = "UI/BindTexture.hasset";
	asset.treeJson = HE::uiWidgetTreeToJson(samplePage());
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	Designer d{ ctx, (root / "UI" / "BindTexture.hasset").string() };
	d.height = 2400;   // the whole property list without scrolling
	for (int i = 0; i < 3; ++i) d.frame(false);
	REQUIRE(d.clickRow(d.hierarchyRowId("Logo##hn2")));
	REQUIRE(d.openSection("Bindings"));
	for (int i = 0; i < 3; ++i) d.frame(false);

	ImGuiIO& io = ImGui::GetIO();
	const auto windowNamed = [](const char* part) -> ImGuiWindow*
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (w->Active && std::strstr(w->Name, part)) return w;
		return nullptr;
	};
	// Every id the pointer meets on its way down a window's left side; stops on
	// `until` with the pointer still there.
	const auto idsDown = [&](ImGuiWindow* w, ImGuiID until)
	{
		std::vector<ImGuiID> ids;
		for (float y = w->Pos.y + 2.0f; y < w->Pos.y + w->Size.y; y += 6.0f)
		{
			io.AddMousePosEvent(w->Pos.x + 30.0f, y);
			d.frame(false);
			ids.push_back(d.frame(false));
			if (ids.back() == until) break;
		}
		return ids;
	};
	ImGuiWindow* details = windowNamed("##uiw_details");
	REQUIRE(details);
	const ImGuiID add = ImHashStr("Add Binding", 0, ImHashStr("Bindings", 0, details->ID));
	REQUIRE(idsDown(details, add).back() == add);
	d.frame(true); d.frame(false); d.frame(false);
	ImGuiWindow* pop = windowNamed("##Popup_");
	REQUIRE(pop);
	const ImGuiID popId = pop->ID;
	const std::vector<ImGuiID> offered = idsDown(pop, 0xffffffffu);
	const auto offers = [&](const char* prop)
	{ return std::find(offered.begin(), offered.end(), ImHashStr(prop, 0, popId)) != offered.end(); };
	CHECK(offers("Visible"));
	CHECK(offers("Texture"));
	CHECK_FALSE(offers("Material"));

	UIEditorPanel::forget(d.assetPath);
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}

// ── Layout and hierarchy controls ────────────────────────────────────────────
// Justify / Reverse Order / Padding per side on a box, and the moves that carry
// a whole subtree and keep it where it is: Alt+arrows, Ctrl+Shift+M (Move To),
// a Ctrl drag on the canvas, and a plain drag of something a box places.
//
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="ui shot: widget designer — layout*"
TEST_CASE("ui shot: widget designer — layout controls and moving subtrees")
{
	Harness harness;
	namespace fs = std::filesystem;
	const fs::path root = tempRoot() / "LayoutMove";
	std::error_code ec;
	fs::remove_all(root, ec);
	fs::create_directories(root / "UI");
	ContentManager cm;
	cm.setContentRoot(root.string());

	HE::UIWidgetTree page = samplePage();   // Background 1, Logo 2, Title 3, Start 4
	{
		HE::UIElement& box = *page.find(page.add(HE::UIWidgetType::VerticalBox));   // 5
		box.name = "Menu";
		HE::uiSetAnchorPreset(box, 0);
		box.pivotX = box.pivotY = 0.0f;
		box.posX = 40.0f; box.posY = 80.0f; box.sizeX = 260.0f; box.sizeY = 560.0f;
		auto& bb = static_cast<HE::UIBoxBase&>(box);
		bb.justify = static_cast<int>(HE::UIBoxJustify::SpaceEvenly);
		bb.reverse = true;
		bb.padLeft = 30.0f;
		for (const char* n : { "A", "B", "C" })   // 6, 7, 8
		{
			HE::UIElement& b = *page.find(page.add(HE::UIWidgetType::Button));
			b.name = n; b.parentId = box.id; b.sizeX = 200.0f; b.sizeY = 60.0f;
		}
	}
	const std::string rel = "UI/LayoutMove.hasset";
	UIWidgetAsset asset;
	asset.name     = "LayoutMove";
	asset.path     = rel;
	asset.treeJson = HE::uiWidgetTreeToJson(page);
	REQUIRE(cm.registerWidget(std::move(asset)) != HE::UUID{});

	HorizonWorld world;
	EditorUndo   undo;
	ContextBits  bits;
	AppContext   ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	Designer d{ ctx, (root / "UI" / "LayoutMove.hasset").string() };
	d.shoot("layout-warmup");
	ImGuiIO& io = ImGui::GetIO();
	auto tree = [&]() -> HE::UIWidgetTree& { HE::UIWidgetTree* t = UIEditorPanel::liveTree(rel); REQUIRE(t); return *t; };
	auto rect = [&](int id) { return HE::uiElementRect(tree(), *tree().find(id)); };
	auto chord = [&](std::initializer_list<ImGuiKey> mods, ImGuiKey key)
	{
		for (ImGuiKey m : mods) io.AddKeyEvent(m, true);
		io.AddKeyEvent(key, true);
		d.frame(false);
		io.AddKeyEvent(key, false);
		for (ImGuiKey m : mods) io.AddKeyEvent(m, false);
		d.frame(false);
		d.frame(false);
	};

	// The box as authored: reversed, evenly spaced, 30 more on the left.
	CHECK(rect(8).y < rect(7).y);
	CHECK(rect(7).y < rect(6).y);
	CHECK(rect(6).x == doctest::Approx(70.0f));

	// ── Alt+Right: Start into the Title above it (a Text), kept in place ──────
	const HE::UIWidgetRect start0 = rect(4);
	REQUIRE(d.clickRow(d.hierarchyRowId("Start##hn4")));
	chord({ ImGuiMod_Alt }, ImGuiKey_RightArrow);
	CHECK(tree().find(4)->parentId == 3);
	CHECK(rect(4).x == doctest::Approx(start0.x));
	CHECK(rect(4).y == doctest::Approx(start0.y));
	d.shoot("layout-alt-right-into-text");
	// One undo step back, one forward.
	chord({ ImGuiMod_Ctrl }, ImGuiKey_Z);
	CHECK(tree().find(4)->parentId == 0);
	chord({ ImGuiMod_Ctrl }, ImGuiKey_Y);
	CHECK(tree().find(4)->parentId == 3);
	// Alt+Left: out again, behind the Title.
	chord({ ImGuiMod_Alt }, ImGuiKey_LeftArrow);
	CHECK(tree().find(4)->parentId == 0);
	CHECK(rect(4).y == doctest::Approx(start0.y));

	// ── Ctrl+Shift+M: Move To, by name ────────────────────────────────────────
	chord({ ImGuiMod_Ctrl, ImGuiMod_Shift }, ImGuiKey_M);
	io.AddInputCharactersUTF8("Logo");
	d.frame(false);
	d.frame(false);
	d.shoot("layout-move-to");
	io.AddKeyEvent(ImGuiKey_Enter, true);
	d.frame(false);
	io.AddKeyEvent(ImGuiKey_Enter, false);
	d.frame(false);
	d.frame(false);
	CHECK(tree().find(4)->parentId == 2);
	CHECK(rect(4).x == doctest::Approx(start0.x));
	CHECK(rect(4).y == doctest::Approx(start0.y));

	// ── The canvas: page units to screen ──────────────────────────────────────
	ImVec2 c0(0.0f, 0.0f);
	float s = 0.0f;
	for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
		if (std::strstr(w->Name, "##uiw_canvas"))
		{
			s = std::min(w->InnerRect.GetWidth() / 1280.0f, w->InnerRect.GetHeight() / 720.0f) * 0.92f;
			c0 = ImVec2((w->InnerRect.Min.x + w->InnerRect.Max.x) * 0.5f - 640.0f * s,
			            (w->InnerRect.Min.y + w->InnerRect.Max.y) * 0.5f - 360.0f * s);
		}
	REQUIRE(s > 0.0f);
	auto at = [&](float x, float y) { return ImVec2(c0.x + x * s, c0.y + y * s); };
	auto dragTo = [&](ImVec2 from, ImVec2 to, bool ctrl, const char* shotName)
	{
		io.AddMousePosEvent(from.x, from.y);
		d.frame(false);
		d.frame(true);
		for (int i = 1; i <= 8; ++i)
		{
			if (ctrl && i == 4) io.AddKeyEvent(ImGuiMod_Ctrl, true);
			io.AddMousePosEvent(from.x + (to.x - from.x) * i / 8.0f, from.y + (to.y - from.y) * i / 8.0f);
			d.frame(true);
		}
		he_ui::Image mid;
		d.frame(true, &mid);
		if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
			he_ui::writeBmp(mid, std::string(dir) + "/" + shotName + ".bmp");
		d.frame(false);
		if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, false);
		d.frame(false);
		io.AddMousePosEvent(-1000.0f, -1000.0f);
		d.frame(false);
	};

	// ── A plain drag carries a box's child out of the box ────────────────────
	const HE::UIWidgetRect a0 = rect(6);
	dragTo(at(a0.x + a0.w * 0.5f, a0.y + a0.h * 0.5f), at(1000.0f, 600.0f), false, "layout-drag-out-of-box");
	CHECK(tree().find(6)->parentId == 1);   // the Background panel under the pointer
	CHECK(rect(6).w == doctest::Approx(a0.w));
	// Where the pointer let go, within what this test's estimate of the
	// canvas scale is worth (it reads the window, the designer its own fit).
	CHECK(rect(6).x + rect(6).w * 0.5f == doctest::Approx(1000.0f).epsilon(0.05));
	CHECK(rect(6).y + rect(6).h * 0.5f == doctest::Approx(600.0f).epsilon(0.05));
	CHECK(tree().childrenOf(5).size() == 2);

	// ── A Ctrl drag hangs a freely placed element into whatever is under it ──
	// Title (a Text) is dragged onto the Logo: with Ctrl any element is a home.
	const HE::UIWidgetRect t0 = rect(3);
	const HE::UIWidgetRect l0 = rect(2);
	dragTo(at(t0.x + 20.0f, t0.y + t0.h * 0.5f), at(l0.x + 40.0f, l0.y + 40.0f), true, "layout-ctrl-drag-into-image");
	CHECK(tree().find(3)->parentId == 2);

	// One undo puts the Title back where it was, under the canvas.
	chord({ ImGuiMod_Ctrl }, ImGuiKey_Z);
	CHECK(tree().find(3)->parentId == 0);
	CHECK(rect(3).x == doctest::Approx(t0.x));

	// The Menu box selected: Details show Justify and the four paddings.
	REQUIRE(d.clickRow(d.hierarchyRowId("Menu##hn5")));
	d.openSection("VerticalBox");
	d.shoot("layout-box-details");

	io.AddMousePosEvent(-1000.0f, -1000.0f);
	d.frame(false);
	UIEditorPanel::forget(d.assetPath);
	fs::remove_all(root, ec);
}
