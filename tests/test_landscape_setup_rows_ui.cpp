#include "doctest.h"
#include "ImGuiSoftwareRaster.h"

#include "TerrainTools.h"
#include "EditorApplication.h"   // AppContext
#include "EditorSelection.h"
#include "EditorUndo.h"
#include "EditorTheme.h"
#include "EditorWidgets.h"

#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/FoliageSystem.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/LayerMeshPresets.h>
#include <HorizonScene/Components/TerrainComponent.h>   // the ground a layer is scattered over
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/SplineComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonRendering/RenderWorld.h>
#include <ContentManager/DefaultAssets.h>
#include <ContentManager/ContentManager.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>

#include <imgui.h>
#include <imgui_internal.h>   // GetHoveredID / FindWindowByName: which item the pointer is on
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

// ── Setup's rows on the landscape entity, driven headless ─────────────────────
// Apply Group Meshes and the material's foliage set (Apply Foliage) act on the landscape ENTITY's foliage layers, whatever
// the ground is: TerrainTools::applyGroupMeshesRow / foliageSetRows, which the tile world's Setup tab draws
// (LandscapeWorldTools::drawModeTab). Driven here on an entity with a material and a Foliage component, in the panel's
// window, found and clicked the way a user does. (These cases were part of the single landscape's panel test until
// topic 355, step 11.)
using namespace HE::Ed;

namespace
{
	constexpr int W = 360, H = 520;
	// The panel window is taller than the viewport frame: the Landscape panel is a card,
	// a segmented tab control, a scrolling body and a pinned brush, and the Foliage and
	// Mountain pages need the room to show every control without scrolling. The viewport
	// frames keep W x H, so the pixel-to-metre scale the stroke tests rely on is untouched.
	constexpr int PH = 760;

	struct Harness
	{
		Harness()
		{
			ImGui::CreateContext();
			ImGuiIO& io = ImGui::GetIO();
			io.DisplaySize = ImVec2(float(W), float(PH));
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

	// Everything AppContext insists on being given, in one place (the same
	// shape as the Outliner test's). The panel reads editorConfig.mode, world
	// and undoSys; contentManager and renderer stay null, which every path
	// the brush takes tolerates.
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
			config.mode = EditorMode::Landscape;
			return ctx;
		}
	};

	constexpr const char* kPanelWindow = "Landscape###Quick Settings";
	Entity g_land = entt::null;   // the entity the rows are drawn for, set by each case

	// One frame of the panel at a fixed place, with the pointer where the
	// caller put it. Returns the id ImGui says the pointer is on.
	ImGuiID panelFrame(AppContext& ctx, bool mouseDown, he_ui::Image* shot = nullptr)
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, mouseDown);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W) - 20.0f, float(PH) - 20.0f));
		ImGui::Begin(kPanelWindow, nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		// The two rows as the tile world's Setup tab draws them (LandscapeWorldTools.cpp, drawModeTab).
		{
			auto& reg = ctx.world->registry();
			const MaterialComponent* mc = reg.valid(g_land) ? reg.try_get<MaterialComponent>(g_land) : nullptr;
			TerrainTools::applyGroupMeshesRow(ctx, g_land, mc ? HE::autoLandscapeGroupOfMaterial(mc->materialAssetId) : -1);
			TerrainTools::foliageSetRows(ctx, g_land, mc && ctx.contentManager ? ctx.contentManager->getMaterial(mc->materialAssetId) : nullptr);
		}
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
		const ImGuiID hovered = ImGui::GetHoveredID();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), W, PH);
		return hovered;
	}

	ImGuiID idAt(AppContext& ctx, float x, float y)
	{
		ImGui::GetIO().AddMousePosEvent(x, y);
		panelFrame(ctx, false);
		return panelFrame(ctx, false);
	}

	void clickAt(AppContext& ctx, float x, float y)
	{
		ImGui::GetIO().AddMousePosEvent(x, y);
		panelFrame(ctx, false);
		panelFrame(ctx, false);
		panelFrame(ctx, true);
		panelFrame(ctx, false);
		panelFrame(ctx, false);
	}

	// A widget label inside the panel. The panel's own items (the card, the tab control)
	// live in the window itself; the tab's content and the pinned brush live in two child
	// windows, and an id is hashed against the window it was submitted in - so a label
	// can match under any of the three. An item inside an open TreeNode (the Mountain
	// page's "More" group) is hashed against the node's id as well, so `inTree` names
	// that node by its full label, "##" suffix included.
	struct PanelRef { const char* label; const char* inTree = nullptr; };
	PanelRef panelId(const char* label, const char* inTree = nullptr) { return { label, inTree }; }

	ImGuiID refIdIn(ImGuiWindow* w, const PanelRef& ref)
	{
		if (!ref.inTree) return w->GetID(ref.label);
		return ImHashStr(ref.label, 0, w->GetID(ref.inTree));
	}

	bool idMatches(ImGuiID hovered, const PanelRef& ref)
	{
		ImGuiWindow* w = ImGui::FindWindowByName(kPanelWindow);
		REQUIRE(w != nullptr);
		if (hovered == refIdIn(w, ref)) return true;
		for (ImGuiWindow* c : w->DC.ChildWindows)
			if (c && hovered == refIdIn(c, ref)) return true;
		return false;
	}

	// Where an item is, found the way a user finds it: by moving the pointer
	// over the panel until ImGui reports that id. Coarse grid first, so the
	// scan stays a few thousand frames.
	bool locate(AppContext& ctx, PanelRef ref, float& outX, float& outY)
	{
		for (float y = 14.0f; y < float(PH) - 14.0f; y += 4.0f)
			for (float x = 14.0f; x < float(W) - 14.0f; x += 6.0f)
				if (idMatches(idAt(ctx, x, y), ref)) { outX = x; outY = y; return true; }
		return false;
	}

	void dump(const he_ui::Image& img, const char* name)
	{
		if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
			he_ui::writeBmp(img, std::string(dir) + "/" + name + ".bmp");
	}

}

TEST_CASE("landscape ui: Apply Group Meshes adds the group's layers, never removes or repeats one")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	ContentManager cm(".");
	cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());
	for (const HE::AutoLandscapeGroup& g : HE::kAutoLandscapeGroups)
		REQUIRE_MESSAGE(cm.loadAsset(g.materialPath) == g.materialId, g.name);

	const Entity terrain = world.createEntity("Landscape");
	g_land = terrain;
	reg.emplace<TransformComponent>(terrain);
	MaterialComponent mc;
	mc.materialAssetId = HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Forest).materialId;
	reg.emplace<MaterialComponent>(terrain, mc);
	// A layer the author made: it carries a mesh of its own and tuned numbers, and must survive.
	FoliageComponent fol;
	fol.layers[0].name = "My Bush";
	fol.layers[0].meshAssetId = HE::UUID{ 0xABCDEFULL, 0x1ULL };
	fol.layers[0].density = 0.777f;
	reg.emplace<FoliageComponent>(terrain, fol);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) panelFrame(ctx, false);

	float bx = 0.0f, by = 0.0f;
	REQUIRE_MESSAGE(locate(ctx, panelId("Apply Group Meshes"), bx, by), "no Apply Group Meshes button in Setup");

	const auto layerNames = [&] {
		std::vector<std::string> n;
		for (const FoliageLayer& l : reg.get<FoliageComponent>(terrain).layers) n.push_back(l.name);
		return n;
	};
	const size_t depth0 = undo.undoDepth();
	clickAt(ctx, bx, by);
	// Forest's four kinds, after the author's own layer (which is untouched).
	CHECK(layerNames() == std::vector<std::string>{ "My Bush", "Fern", "Forest Stump", "Fallen Log", "Mossy Rock" });
	{
		const FoliageComponent& f = reg.get<FoliageComponent>(terrain);
		CHECK(f.layers[0].density == 0.777f);
		CHECK(f.layers[0].meshAssetId == HE::UUID{ 0xABCDEFULL, 0x1ULL });
		CHECK(f.layers[1].meshAssetId == HE::layerMeshLevel0(HE::LayerMeshKind::Fern));
		// Forest's row: the Mossy Rock stands from 0.13, not Mountains' 0.15.
		CHECK(f.layers[4].slopeMin == 0.13f);
	}
	CHECK(undo.undoDepth() == depth0 + 1);

	// Again: nothing is missing, so nothing is added and no undo step is spent.
	clickAt(ctx, bx, by);
	CHECK(layerNames().size() == 5u);
	CHECK(undo.undoDepth() == depth0 + 1);

	// Another group (its material on the entity; the group picker is the Details section's): every layer stays, and Apply
	// adds that group's kinds beside them.
	reg.get<MaterialComponent>(terrain).materialAssetId = HE::kAutoLandscapeMaterialId;
	CHECK(layerNames().size() == 5u);
	clickAt(ctx, bx, by);
	CHECK(layerNames().size() == 5u + 6u);
	CHECK(layerNames()[5] == "Grass Tuft");
	CHECK(reg.get<FoliageComponent>(terrain).layers[0].name == "My Bush");
}

// Thema 327 step 4: a material with no Landscape Foliage node (every engine group
// material, and any custom one nobody set the node on) carries no `foliageSetId`,
// so the button that applies a set must not even offer itself there — there is
// nothing to apply, and showing a disabled row would just be another thing to
// explain in a tool nobody is forced to use.
TEST_CASE("landscape ui: Apply Foliage does not appear for a material with no foliage set")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	ContentManager cm(".");
	cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

	const Entity terrain = world.createEntity("Landscape");
	g_land = terrain;
	reg.emplace<TransformComponent>(terrain);
	MaterialComponent mc;
	mc.materialAssetId = HE::kAutoLandscapeMaterialId;   // the built-in Mountains material: no node
	reg.emplace<MaterialComponent>(terrain, mc);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) panelFrame(ctx, false);

	float bx = 0.0f, by = 0.0f;
	CHECK_FALSE(locate(ctx, panelId("Apply Foliage"), bx, by));
}

// Thema 327 step 4: the one place that turns a LandscapeFoliageLayer asset (the
// Landscape Foliage node's set, step 3) into something that actually scatters.
// Placeholder meshes stand in for real foliage meshes (a human provides those
// later, design §0); this proves the WIRING — entries become tagged layers that
// FoliageSystem scatters exactly like a hand-added one — not any particular mesh.
TEST_CASE("landscape ui: Apply Foliage materializes a set's entries, tags them, and re-apply "
          "refreshes them without touching a hand-added layer or what the author tuned on its own")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	ContentManager cm(".");
	cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

	// Placeholder meshes (Thema 163/182's own instancing/pooling needs only a mesh
	// UUID to scatter against, not a real file — the human supplies real foliage
	// meshes later, design §0).
	const HE::UUID tuftMesh{ 0x7001ULL, 0x1ULL };
	const HE::UUID rockMesh{ 0x7002ULL, 0x1ULL };

	LandscapeFoliageLayerAsset set;
	set.name = "Test Set";
	set.densityScale = 2.0f;   // "make this biome sparser/denser" (design §3), applies at Apply time
	{
		LandscapeFoliageEntry e;
		e.name = "Tuft"; e.meshAssetId = tuftMesh; e.density = 0.2f;
		e.slopeMin = 0.0f; e.slopeMax = 0.5f; e.paintLayer = 1;
		set.entries.push_back(e);
	}
	{
		LandscapeFoliageEntry e;
		e.name = "Rock"; e.meshAssetId = rockMesh; e.density = 0.05f;
		e.slopeMin = 0.4f; e.heightMin = 10.0f; e.paintLayer = 2;
		set.entries.push_back(e);
	}
	const HE::UUID setId = cm.registerLandscapeFoliageLayer(set);

	MaterialAsset mat;
	mat.foliageSetId = setId;   // as if a Landscape Foliage node named it (step 3)
	const HE::UUID matId = cm.registerMaterial(mat);

	const Entity terrain = world.createEntity("Landscape");
	g_land = terrain;
	reg.emplace<TransformComponent>(terrain);
	MaterialComponent mc;
	mc.materialAssetId = matId;
	reg.emplace<MaterialComponent>(terrain, mc);
	// A layer the author made by hand: no tag, must survive untouched.
	FoliageComponent fol;
	fol.layers[0].name = "My Bush";
	fol.layers[0].meshAssetId = HE::UUID{ 0xABCDEFULL, 0x1ULL };
	fol.layers[0].density = 0.777f;
	reg.emplace<FoliageComponent>(terrain, fol);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) panelFrame(ctx, false);

	float bx = 0.0f, by = 0.0f;
	REQUIRE_MESSAGE(locate(ctx, panelId("Apply Foliage"), bx, by), "no Apply Foliage button in Setup");

	const size_t depth0 = undo.undoDepth();
	clickAt(ctx, bx, by);
	{
		const FoliageComponent& f = reg.get<FoliageComponent>(terrain);
		REQUIRE(f.layers.size() == 3u);
		CHECK(f.layers[0].name == "My Bush");          // untouched
		CHECK(f.layers[0].density == 0.777f);
		CHECK(f.layers[0].sourceAssetId == HE::UUID{});
		CHECK(f.layers[1].name == "Tuft");
		CHECK(f.layers[1].sourceAssetId == setId);
		CHECK(f.layers[1].sourceEntry == 0);
		CHECK(f.layers[1].meshAssetId == tuftMesh);
		CHECK(f.layers[1].density == doctest::Approx(0.4f));   // 0.2 * densityScale 2.0
		CHECK(f.layers[1].slopeMax == 0.5f);
		CHECK(f.layers[1].weightLayer == 1);
		CHECK(f.layers[1].dirty);
		CHECK(f.layers[2].name == "Rock");
		CHECK(f.layers[2].sourceAssetId == setId);
		CHECK(f.layers[2].sourceEntry == 1);
		CHECK(f.layers[2].heightMin == 10.0f);
		CHECK(f.layers[2].weightLayer == 2);
	}
	CHECK(undo.undoDepth() == depth0 + 1);

	// Tune the applied layer by hand (visibility, a painted mask, its own seed) and
	// edit the set's entry — re-apply must refresh the asset-owned fields and bring
	// no new layer, but leave the hand-tuned per-scene state exactly as it was.
	{
		FoliageComponent& f = reg.get<FoliageComponent>(terrain);
		f.layers[1].visible = false;
		f.layers[1].seed = 999;
		f.layers[1].densityMask.assign(16, 128);
		f.layers[1].maskRes = 4;
	}
	LandscapeFoliageLayerAsset* mutSet = cm.getLandscapeFoliageLayerMutable(setId);
	REQUIRE(mutSet);
	mutSet->entries[0].name    = "Tuft v2";
	mutSet->entries[0].density = 0.3f;

	clickAt(ctx, bx, by);
	{
		const FoliageComponent& f = reg.get<FoliageComponent>(terrain);
		REQUIRE(f.layers.size() == 3u);                // no duplicate, the tag found its layer again
		CHECK(f.layers[1].name == "Tuft v2");           // asset-owned field refreshed
		CHECK(f.layers[1].density == doctest::Approx(0.6f));   // 0.3 * densityScale 2.0
		CHECK(f.layers[1].visible == false);            // the editor's own state, untouched
		CHECK(f.layers[1].seed == 999);
		CHECK(f.layers[1].densityMask.size() == 16u);
		CHECK(f.layers[0].name == "My Bush");           // the hand-added layer, still untouched
	}
	CHECK(undo.undoDepth() == depth0 + 2);
}

// Thema 327 step 7: the review's scenario for the passive pull in the "Foliage
// Set" row — a material names a set EngineContent has not pulled yet. The first
// frame's ask is a true no-op (an unknown UUID, step 4's own comment: nothing is
// in any pak/disk/remote registry for it). The set then "arrives" the way a real
// sync delivers it: a file appears under the EngineContent root and the editor's
// own refresh re-indexes it (ContentManager::scanContentDirectory(), which bumps
// contentEpoch() — the same signal the "##arr" texture-array fix keys on). Before
// this fix the function-static s_asked set only ever asked once per UUID per
// process, so a file that arrived after that first ask was never picked up and
// "Apply Foliage" stayed disabled until the editor restarted.
TEST_CASE("landscape ui: Apply Foliage recovers once a pending foliage set arrives, "
          "without an editor restart")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	struct TempDir
	{
		std::filesystem::path path;
		explicit TempDir(const char* name)
		{
			path = std::filesystem::temp_directory_path() / name;
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
			std::filesystem::create_directories(path);
		}
		~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
	};
	TempDir projectRoot("he_test_tt_foliage_pending_project");
	TempDir engineRoot("he_test_tt_foliage_pending_engine");

	ContentManager cm(projectRoot.path.string());
	cm.setEngineContentRoot(engineRoot.path.string());

	// As if a Landscape Foliage node (step 3) named a set the editor has not
	// seen a file for yet — freshly generated, so it cannot collide with a UUID
	// any other test case asked this same TerrainTools.cpp translation unit
	// about (the retry map is a function-static, shared by every TEST_CASE in
	// this binary).
	const HE::UUID setId = HE::UUID::generate();

	MaterialAsset mat;
	mat.foliageSetId = setId;
	const HE::UUID matId = cm.registerMaterial(mat);

	const Entity terrain = world.createEntity("Landscape");
	g_land = terrain;
	reg.emplace<TransformComponent>(terrain);
	MaterialComponent mc;
	mc.materialAssetId = matId;
	reg.emplace<MaterialComponent>(terrain, mc);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) panelFrame(ctx, false);

	float bx = 0.0f, by = 0.0f;
	REQUIRE_MESSAGE(locate(ctx, panelId("Apply Foliage"), bx, by), "no Apply Foliage button in Setup");

	// Not resident, nothing on disk yet: the ask made inside panelFrame() above
	// is a clean no-op. Clicking must do nothing.
	const size_t depth0 = undo.undoDepth();
	clickAt(ctx, bx, by);
	CHECK_FALSE(reg.any_of<FoliageComponent>(terrain));
	CHECK(undo.undoDepth() == depth0);
	CHECK(cm.getLandscapeFoliageLayer(setId) == nullptr);

	// The set "arrives": EngineContent writes the real file under the engine
	// content root, and the editor's own refresh re-indexes it — in production
	// this is what bumps contentEpoch() (ContentManager::scanContentDirectory()).
	{
		ContentManager author(engineRoot.path.string());
		LandscapeFoliageLayerAsset set;
		set.type = HE::AssetType::LandscapeFoliageLayer;
		set.name = "LF_Pending";
		set.path = "LandscapeFoliage/LF_Pending.hasset";
		set.id   = setId;
		LandscapeFoliageEntry e;
		e.name = "Tuft"; e.meshAssetId = HE::UUID{ 0x7003ULL, 0x1ULL }; e.density = 0.3f;
		set.entries.push_back(e);
		REQUIRE(author.saveAsset(set));
	}
	cm.scanContentDirectory();

	// One more frame: the retry must fire now that the epoch moved, queuing the
	// real disk load — it has not completed on THIS frame yet, the panel never
	// blocks for it.
	panelFrame(ctx, false);
	CHECK(cm.getLandscapeFoliageLayer(setId) == nullptr);

	// Drain the async read, the same way ContentManager's own worker completes it.
	bool loaded = false;
	for (int i = 0; i < 400 && !loaded; ++i)
	{
		cm.pollAsyncResults(16);
		loaded = cm.getLandscapeFoliageLayer(setId) != nullptr;
		if (!loaded) std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	REQUIRE_MESSAGE(loaded, "the retried loadAssetAsync never resolved the pending set");

	// One more draw: the row now shows the set, and Apply Foliage works without
	// any restart.
	panelFrame(ctx, false);
	REQUIRE(locate(ctx, panelId("Apply Foliage"), bx, by));
	clickAt(ctx, bx, by);
	const FoliageComponent* fol = reg.try_get<FoliageComponent>(terrain);
	REQUIRE(fol);
	bool found = false;
	for (const FoliageLayer& l : fol->layers)
		if (l.sourceAssetId == setId) { found = true; CHECK(l.name == "Tuft"); }
	CHECK(found);
	CHECK(undo.undoDepth() == depth0 + 1);
}

// Step 9 review-fix (point 1): ContentManager only LOGS
// validateLandscapeFoliageLayer's problems when it loads a LFOL chunk
// (LandscapeFoliageLayerJson.cpp / ContentManager.cpp) — it never rejects or
// repairs them, so a hand-edited or stale .hasset can still reach Apply with a
// negative density, an inverted min/max or slope range, or an unordered LOD
// list. Apply must clamp every numeric field to what FoliageSystem actually
// scatters against, not hand it straight through.
TEST_CASE("landscape ui: Apply Foliage clamps out-of-range values from the asset "
          "instead of writing them straight into the layer")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	ContentManager cm(".");
	cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

	const HE::UUID badMesh{ 0x7101ULL, 0x1ULL };
	const HE::UUID negMesh{ 0x7102ULL, 0x1ULL };

	LandscapeFoliageLayerAsset set;
	set.name = "Bad Ranges Set";
	{
		LandscapeFoliageEntry e;
		e.name = "BadRanges"; e.meshAssetId = badMesh; e.density = 0.3f;
		e.minScale = 2.0f;  e.maxScale = 0.5f;            // inverted
		e.slopeMin = 1.5f;  e.slopeMax = -0.5f;           // out of [0,1] and inverted
		e.heightMin = 100.0f; e.heightMax = -100.0f;      // inverted
		e.drawDistance   = -10.0f;                        // must be positive
		e.bucketSize     = 0.0f;                          // must be positive (a scatter-grid divisor)
		e.shadowDistance = -5.0f;                         // must be >= 0
		e.lodHysteresis  = -2.0f;                         // must be >= 0
		LandscapeFoliageLod lod0; lod0.distance = 50.0f; lod0.density = 2.0f;    // out of [0,1]
		LandscapeFoliageLod lod1; lod1.distance = 10.0f; lod1.density = -1.0f;   // out of [0,1] and out of order
		e.lods.push_back(lod0);
		e.lods.push_back(lod1);
		set.entries.push_back(e);
	}
	{
		LandscapeFoliageEntry e;
		e.name = "NegDensity"; e.meshAssetId = negMesh; e.density = -5.0f;   // must never scatter negatively
		set.entries.push_back(e);
	}
	const HE::UUID setId = cm.registerLandscapeFoliageLayer(set);

	MaterialAsset mat;
	mat.foliageSetId = setId;
	const HE::UUID matId = cm.registerMaterial(mat);

	const Entity terrain = world.createEntity("Landscape");
	g_land = terrain;
	reg.emplace<TransformComponent>(terrain);
	MaterialComponent mc;
	mc.materialAssetId = matId;
	reg.emplace<MaterialComponent>(terrain, mc);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) panelFrame(ctx, false);

	float bx = 0.0f, by = 0.0f;
	REQUIRE_MESSAGE(locate(ctx, panelId("Apply Foliage"), bx, by), "no Apply Foliage button in Setup");
	clickAt(ctx, bx, by);

	FoliageComponent& f = reg.get<FoliageComponent>(terrain);
	REQUIRE(f.layers.size() == 2u);
	FoliageLayer* bad = nullptr;
	FoliageLayer* neg = nullptr;
	for (FoliageLayer& l : f.layers)
	{
		if (l.sourceAssetId == setId && l.sourceEntry == 0) bad = &l;
		if (l.sourceAssetId == setId && l.sourceEntry == 1) neg = &l;
	}
	REQUIRE(bad);
	REQUIRE(neg);

	CHECK(bad->minScale     == doctest::Approx(0.5f));     // swapped into min <= max
	CHECK(bad->maxScale     == doctest::Approx(2.0f));
	CHECK(bad->slopeMin     == doctest::Approx(0.0f));      // clamped into 0..1, then swapped
	CHECK(bad->slopeMax     == doctest::Approx(1.0f));
	CHECK(bad->heightMin    == doctest::Approx(-100.0f));   // swapped into min <= max
	CHECK(bad->heightMax    == doctest::Approx(100.0f));
	CHECK(bad->drawDistance   > 0.0f);                      // negative rejected, a positive default kept
	CHECK(bad->bucketSize     > 0.0f);                      // zero rejected (it divides the scatter grid)
	CHECK(bad->shadowDistance >= 0.0f);
	CHECK(bad->lodHysteresis  >= 0.0f);
	REQUIRE(bad->lods.size() == 2u);
	CHECK(bad->lods[0].distance == doctest::Approx(10.0f));  // sorted ascending by distance
	CHECK(bad->lods[0].density  == doctest::Approx(0.0f));   // -1 clamped into 0..1
	CHECK(bad->lods[1].distance == doctest::Approx(50.0f));
	CHECK(bad->lods[1].density  == doctest::Approx(1.0f));   // 2.0 clamped into 0..1

	CHECK(neg->density == doctest::Approx(0.0f));   // negative density clamped, never scatters backwards

	// Not just the fields: the scatter itself must tolerate the corrected ranges
	// (no crash, no NaN instances), and the clamped-to-zero density must really
	// spawn nothing rather than something with a garbage transform.
	// Scattered as a tile scatters (FoliageSystem::scatterLayer on a terrain that is no entity): flat ground of 100 m.
	TerrainComponent ground;
	ground.sizeX = 100.0f; ground.sizeZ = 100.0f; ground.seed = 0; ground.weightRes = 64;
	FoliageSystem::scatterLayer(ground, glm::vec3(0.0f), *bad);
	FoliageSystem::scatterLayer(ground, glm::vec3(0.0f), *neg);
	CHECK_FALSE(bad->cachedInstances.empty());
	for (const auto& m : bad->cachedInstances)
	{
		CHECK(std::isfinite(m[3].x));
		CHECK(std::isfinite(m[3].y));
		CHECK(std::isfinite(m[3].z));
	}
	CHECK(neg->cachedInstances.empty());
}

// Step 9 review-fix (point 2): the reuse pass used to grab ANY layer with no
// mesh and no asset tag, even one the author had already started hand-tuning
// (a name, a placement rule, a painted mask) before picking a mesh — an empty
// FoliageComponent starts with exactly one such layer (FoliageComponent.h),
// and an author can set its rules up before its mesh. Apply must never
// silently adopt that layer, name or index collision with an asset entry or
// not.
TEST_CASE("landscape ui: Apply Foliage never adopts a hand-tuned layer that has no mesh yet, "
          "even when its name collides with an asset entry's")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	ContentManager cm(".");
	cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

	const HE::UUID tuftMesh{ 0x7201ULL, 0x1ULL };

	LandscapeFoliageLayerAsset set;
	set.name = "Collide Set";
	{
		LandscapeFoliageEntry e;
		e.name = "Helper Rule";       // same name as the hand layer below, on purpose
		e.meshAssetId = tuftMesh; e.density = 0.1f;
		set.entries.push_back(e);
	}
	const HE::UUID setId = cm.registerLandscapeFoliageLayer(set);

	MaterialAsset mat;
	mat.foliageSetId = setId;
	const HE::UUID matId = cm.registerMaterial(mat);

	const Entity terrain = world.createEntity("Landscape");
	g_land = terrain;
	reg.emplace<TransformComponent>(terrain);
	MaterialComponent mc;
	mc.materialAssetId = matId;
	reg.emplace<MaterialComponent>(terrain, mc);

	// The author set placement rules and painted a mask on this landscape's one
	// starter layer, same name as the asset entry above, but never picked a
	// mesh — a plausible, real editing order (rules first, mesh later).
	FoliageComponent fol;
	fol.layers[0].name        = "Helper Rule";
	fol.layers[0].slopeMin    = 0.2f;
	fol.layers[0].slopeMax    = 0.6f;
	fol.layers[0].weightLayer = 3;
	fol.layers[0].maskRes     = 4;
	fol.layers[0].densityMask.assign(16, 200);
	reg.emplace<FoliageComponent>(terrain, fol);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) panelFrame(ctx, false);

	float bx = 0.0f, by = 0.0f;
	REQUIRE_MESSAGE(locate(ctx, panelId("Apply Foliage"), bx, by), "no Apply Foliage button in Setup");
	clickAt(ctx, bx, by);

	const FoliageComponent& f = reg.get<FoliageComponent>(terrain);
	REQUIRE(f.layers.size() == 2u);   // the hand layer kept, a new one added — never merged into one

	// The hand layer: completely untouched, still mesh-less, still unmarked.
	CHECK(f.layers[0].name == "Helper Rule");
	CHECK(f.layers[0].meshAssetId == HE::UUID{});
	CHECK(f.layers[0].slopeMin == doctest::Approx(0.2f));
	CHECK(f.layers[0].slopeMax == doctest::Approx(0.6f));
	CHECK(f.layers[0].weightLayer == 3);
	CHECK(f.layers[0].densityMask.size() == 16u);
	CHECK(f.layers[0].sourceAssetId == HE::UUID{});
	CHECK(f.layers[0].sourceEntry == -1);

	// The asset entry got its OWN new layer instead of stealing the hand one.
	CHECK(f.layers[1].name == "Helper Rule");      // same text, different layer
	CHECK(f.layers[1].meshAssetId == tuftMesh);
	CHECK(f.layers[1].sourceAssetId == setId);
	CHECK(f.layers[1].sourceEntry == 0);
}

// Step 10/11 review-fix: the same guard also has to see a layer whose ONLY hand-tuning
// is one scalar field (default name, mesh, mask, LODs, weight layer): a slope/height
// rule, density, seed, scale range, draw/shadow distance, bucket size, the shadow/AO
// switches, LOD hysteresis or visibility. Each SUBCASE changes exactly one field;
// "pristine" is the positive control: an untouched starter is still reused, so the
// test discriminates.
TEST_CASE("landscape ui: Apply Foliage reuses only a starter layer whose hand-tunable fields are default")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	ContentManager cm(".");
	cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

	const HE::UUID tuftMesh{ 0x7301ULL, 0x1ULL };

	LandscapeFoliageLayerAsset set;
	set.name = "Rule Set";
	{
		LandscapeFoliageEntry e;
		e.name = "Tuft"; e.meshAssetId = tuftMesh; e.density = 0.1f;
		set.entries.push_back(e);
	}
	const HE::UUID setId = cm.registerLandscapeFoliageLayer(set);

	MaterialAsset mat;
	mat.foliageSetId = setId;
	const HE::UUID matId = cm.registerMaterial(mat);

	const Entity terrain = world.createEntity("Landscape");
	g_land = terrain;
	reg.emplace<TransformComponent>(terrain);
	MaterialComponent mc;
	mc.materialAssetId = matId;
	reg.emplace<MaterialComponent>(terrain, mc);

	FoliageComponent fol;                       // one default starter layer
	bool handTuned = true;
	SUBCASE("pristine starter")  { handTuned = false; }
	SUBCASE("slopeMin")          { fol.layers[0].slopeMin  = 0.3f; }
	SUBCASE("slopeMax")          { fol.layers[0].slopeMax  = 0.7f; }
	SUBCASE("heightMin")         { fol.layers[0].heightMin = 5.0f; }
	SUBCASE("heightMax")         { fol.layers[0].heightMax = 50.0f; }
	SUBCASE("density")           { fol.layers[0].density        = 0.5f; }
	SUBCASE("seed")              { fol.layers[0].seed           = 7; }
	SUBCASE("minScale")          { fol.layers[0].minScale       = 0.5f; }
	SUBCASE("maxScale")          { fol.layers[0].maxScale       = 2.0f; }
	SUBCASE("drawDistance")      { fol.layers[0].drawDistance   = 150.0f; }
	SUBCASE("bucketSize")        { fol.layers[0].bucketSize     = 64.0f; }
	SUBCASE("castsShadow")       { fol.layers[0].castsShadow    = false; }
	SUBCASE("contributesAO")     { fol.layers[0].contributesAO  = false; }
	SUBCASE("shadowDistance")    { fol.layers[0].shadowDistance = 40.0f; }
	SUBCASE("lodHysteresis")     { fol.layers[0].lodHysteresis  = 5.0f; }
	SUBCASE("visible")           { fol.layers[0].visible        = false; }
	const FoliageLayer before = fol.layers[0];
	reg.emplace<FoliageComponent>(terrain, fol);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) panelFrame(ctx, false);

	float bx = 0.0f, by = 0.0f;
	REQUIRE_MESSAGE(locate(ctx, panelId("Apply Foliage"), bx, by), "no Apply Foliage button in Setup");
	clickAt(ctx, bx, by);

	const FoliageComponent& f = reg.get<FoliageComponent>(terrain);
	if (handTuned)
	{
		REQUIRE(f.layers.size() == 2u);                  // the rule layer kept, a new one added
		CHECK(f.layers[0].sourceAssetId == HE::UUID{});
		CHECK(f.layers[0].meshAssetId == HE::UUID{});
		CHECK(f.layers[0].slopeMin  == before.slopeMin);
		CHECK(f.layers[0].slopeMax  == before.slopeMax);
		CHECK(f.layers[0].heightMin == before.heightMin);
		CHECK(f.layers[0].heightMax == before.heightMax);
		CHECK(f.layers[0].density        == before.density);
		CHECK(f.layers[0].seed           == before.seed);
		CHECK(f.layers[0].minScale       == before.minScale);
		CHECK(f.layers[0].maxScale       == before.maxScale);
		CHECK(f.layers[0].drawDistance   == before.drawDistance);
		CHECK(f.layers[0].bucketSize     == before.bucketSize);
		CHECK(f.layers[0].castsShadow    == before.castsShadow);
		CHECK(f.layers[0].contributesAO  == before.contributesAO);
		CHECK(f.layers[0].shadowDistance == before.shadowDistance);
		CHECK(f.layers[0].lodHysteresis  == before.lodHysteresis);
		CHECK(f.layers[0].visible        == before.visible);
		CHECK(f.layers[1].sourceAssetId == setId);
		CHECK(f.layers[1].meshAssetId == tuftMesh);
	}
	else
	{
		REQUIRE(f.layers.size() == 1u);                  // the starter itself was reused
		CHECK(f.layers[0].sourceAssetId == setId);
		CHECK(f.layers[0].meshAssetId == tuftMesh);
	}
}
