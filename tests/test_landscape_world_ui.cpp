#include "doctest.h"
#include "ImGuiSoftwareRaster.h"
#include "TestFsUtil.h"
#include "LandscapeWorldTools.h"
#include "TerrainTools.h"
#include "StreamingDebugView.h"
#include "EditorApplication.h"   // AppContext
#include "EditorCamera.h"
#include "EditorSelection.h"
#include "EditorTheme.h"
#include "EditorUndo.h"
#include "EditorCommands.h"
#include "McpToolHooks.h"
#include "ProjectManager.h"
#include <HorizonScene/Components/SplineComponent.h>
#include <HorizonScene/WaterLake.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <ContentManager/ContentManager.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonRendering/RenderWorld.h>
#include <HorizonScene/LandscapeEdit.h>
#include <glm/gtc/matrix_transform.hpp>
#include <HorizonScene/LandscapePackBuild.h>
#include <HorizonScene/LandscapeRuntime.h>
#include <HorizonScene/LandscapeSource.h>
#include <imgui.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

// ── The editor's tile-landscape tools (Thema 326, step 6) ─────────────────────────────────────────────────
// The Details panel's "Tile Landscape" section builds packs on a thread (generate, migrate a Terrain, import 16-bit height maps) and the
// component then points at the new pack; the Profiler's Streaming tab shows the store of a running tile landscape. The section and the tab
// are drawn headless and, with HE_UI_DUMP_DIR set, shot (scripts/he_uishot.py).

namespace fs = std::filesystem;
namespace LWT = LandscapeWorldTools;

namespace
{
constexpr int W = 760, H = 1500;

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
		HE::Ed::applyHorizonDarkTheme();
		LWT::resetState();
	}
	~Harness()
	{
		LWT::resetState();
		ImGui::DestroyContext();
	}
};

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

	AppContext make()
	{
		return AppContext{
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
	}
};

fs::path tempDir(const char* tag)
{
	static int n = 0;
	const fs::path p = fs::temp_directory_path() / ("he_landscape_world_ui_" + std::string(tag) + "_" + std::to_string(++n) + "_" +
	                                                  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	he_test::removeAllQuiet(p);
	fs::create_directories(p);
	return p;
}

void dump(const he_ui::Image& img, const char* name)
{
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"))
	{
		fs::create_directories(dir);
		CHECK(he_ui::writeBmp(img, (fs::path(dir) / name).string()));
	}
}

// Pumps until the running build has ended (and the component has been given the result).
void waitForBuild(HorizonWorld& world)
{
	for (int i = 0; i < 6000 && LWT::buildRunning(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
	REQUIRE_FALSE(LWT::buildRunning());
	LWT::pump(world);
}

he_ui::Image drawSectionShot(AppContext& ctx, Entity e)
{
	ImGui::NewFrame();
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
	ImGui::Begin("Details", nullptr, ImGuiWindowFlags_NoSavedSettings);
	LWT::drawSection(ctx, e);
	ImGui::End();
	ImGui::Render();
	return he_ui::rasterize(ImGui::GetDrawData(), W, H);
}

he_ui::Image drawStreamingShot(AppContext& ctx)
{
	ImGui::NewFrame();
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
	ImGui::Begin("Performance Profiler", nullptr, ImGuiWindowFlags_NoSavedSettings);
	StreamingDebugView::draw(ctx);
	ImGui::End();
	ImGui::Render();
	return he_ui::rasterize(ImGui::GetDrawData(), W, H);
}

size_t pixelsOf(const he_ui::Image& img, uint8_t r, uint8_t g, uint8_t b)
{
	size_t n = 0;
	for (int y = 0; y < img.height; ++y)
		for (int x = 0; x < img.width; ++x)
		{
			uint8_t pr, pg, pb, pa;
			img.pixel(x, y, pr, pg, pb, pa);
			if (pr == r && pg == g && pb == b) ++n;
		}
	return n;
}

// Pixels that are not the window's background (read at the corner).
int ink(const he_ui::Image& img)
{
	uint8_t r, g, b, a;
	img.pixel(1, 1, r, g, b, a);
	return img.inkedPixels(r, g, b);
}

// 16-bit little-endian square, the .r16 shape.
void writeR16(const fs::path& file, int side, int fx, int fz)
{
	std::vector<uint16_t> px(static_cast<size_t>(side) * side);
	for (int y = 0; y < side; ++y)
		for (int x = 0; x < side; ++x) px[static_cast<size_t>(y) * side + x] = static_cast<uint16_t>(((fx * side + x) * 400 + (fz * side + y) * 300) & 0xFFFF);
	std::ofstream o(file, std::ios::binary);
	o.write(reinterpret_cast<const char*>(px.data()), static_cast<std::streamsize>(px.size() * 2));
}
} // namespace

TEST_CASE("landscape world tools: generate builds a pack on a thread, the component takes it, the runtime opens it")
{
	Harness h;
	const fs::path dir = tempDir("gen");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	const Entity cam = world.createEntity("Camera");
	world.registry().get_or_emplace<TransformComponent>(cam).position = { 1000.0f, 600.0f, 1000.0f };
	world.registry().emplace<CameraComponent>(cam);

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 4;
	const std::string pack = (dir / "world.hlp").string();
	CHECK_FALSE(LWT::startGenerate(world, entt::null, pack, gs).empty());          // no target entity
	CHECK_FALSE(LWT::startGenerate(world, land, "", gs).empty());                    // no output file
	{
		LWT::GenerateSettings bad = gs;
		bad.tilesX = 0;
		CHECK_FALSE(LWT::startGenerate(world, land, pack, bad).empty());
	}
	REQUIRE(LWT::startGenerate(world, land, pack, gs).empty());
	CHECK_FALSE(LWT::startGenerate(world, land, pack, gs).empty());                  // one build at a time
	waitForBuild(world);
	CHECK_FALSE(LWT::lastStatusIsError());
	CHECK(LWT::lastStatus().find("16 tiles") != std::string::npos);

	const auto& lw = world.registry().get<LandscapeWorldComponent>(land);
	CHECK(fs::path(lw.pack) == fs::path(pack));
	CHECK(lw.heightScaleM == gs.heightRangeM);
	CHECK(lw.heightMinM == 0.0f);
	CHECK(lw.enabled);

	HE::LandscapeRuntime rt;
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());
	CHECK(rt.store()->source().tilesX() == 4);
	CHECK(rt.store()->stats().resident == 16);

	// Again over the SAME path with another seed: the component is switched off for two pumps so the runtime lets go of the old file, then on again.
	gs.seed = 99;
	REQUIRE(LWT::startGenerate(world, land, pack, gs).empty());
	waitForBuild(world);
	CHECK_FALSE(world.registry().get<LandscapeWorldComponent>(land).enabled);
	rt.update(world, 0.016f);
	CHECK_FALSE(rt.active());
	LWT::pump(world);
	LWT::pump(world);
	CHECK(world.registry().get<LandscapeWorldComponent>(land).enabled);
	rt.update(world, 0.016f);
	CHECK(rt.active());
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape world tools: generate writes the tile size and vertex spacing the dialog chose; a geometry that is no tile is refused")
{
	Harness h;
	const fs::path dir = tempDir("geo");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 3;
	const std::string pack = (dir / "geo.hlp").string();
	HE::LandscapeGeometry bad;
	bad.hCells = 100;   // not a power of two
	CHECK_FALSE(LWT::startGenerate(world, land, pack, gs, bad).empty());
	CHECK_FALSE(LWT::buildRunning());

	const HE::LandscapeGeometry chosen = HE::landscapeGeometryFor(128.0f, 1.0f);   // the combos' "128 m" and "1 m"
	REQUIRE(LWT::startGenerate(world, land, pack, gs, chosen).empty());
	waitForBuild(world);
	REQUIRE_FALSE(LWT::lastStatusIsError());
	std::string err;
	const auto src = HE::LandscapePackSource::open(pack, &err);
	REQUIRE_MESSAGE(src, err);
	CHECK(src->geometry() == chosen);
	CHECK(src->geometry().hCells == 128);
	CHECK(src->tilesX() == 3);
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape world tools: migrate takes the scene's Terrain; no Terrain, no migration")
{
	Harness h;
	const fs::path dir = tempDir("mig");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	const std::string pack = (dir / "mig.hlp").string();
	CHECK((LWT::migrationSource(world, land) == entt::null));
	CHECK(LWT::startMigrate(world, land, pack).find("no Terrain") != std::string::npos);

	const Entity ground = world.createEntity("Ground");
	TerrainComponent tc;
	tc.sizeX = tc.sizeZ = 1024.0f;
	tc.resolution = 65;
	tc.sculptHeights.assign(65u * 65u, 0.0f);
	for (uint32_t z = 0; z < 65; ++z)
		for (uint32_t x = 0; x < 65; ++x) tc.sculptHeights[z * 65 + x] = 40.0f + static_cast<float>(x) + 0.5f * static_cast<float>(z);
	world.registry().emplace<TerrainComponent>(ground, tc);
	world.registry().get_or_emplace<TransformComponent>(ground).position = { 0.0f, 10.0f, 0.0f };
	CHECK((LWT::migrationSource(world, land) == ground));

	REQUIRE(LWT::startMigrate(world, land, pack).empty());
	waitForBuild(world);
	REQUIRE_FALSE(LWT::lastStatusIsError());
	const auto& lw = world.registry().get<LandscapeWorldComponent>(land);
	std::string err;
	const auto src = HE::LandscapePackSource::open(lw.pack, &err);
	REQUIRE_MESSAGE(src, err);
	// 1024 m of 16 m between samples: the 2 m vertices and the 256 m tiles a terrain of that size gets (landscapeGeometryForTerrain).
	CHECK(src->tilesX() == 4);
	CHECK(src->tilesZ() == 4);
	CHECK(src->geometry().tileM == 256.0f);
	// The terrain entity's height (10 m) is part of the ground: tile (0,0), sample (0,0) is 40 + 10.
	HE::LandscapeTile t;
	REQUIRE(src->load({ 0, 0 }, 1, t));
	CHECK(lw.heightMinM + t.heights[0][0] * lw.heightScaleM / 65535.0f == doctest::Approx(50.0f).epsilon(0.01));

	// A 300 m island: nine 128 m tiles, not one 512 m tile with most of it empty.
	world.registry().remove<TerrainComponent>(ground);
	const Entity island = world.createEntity("Island");
	TerrainComponent small;
	small.sizeX = small.sizeZ = 300.0f;
	small.resolution = 65;
	small.sculptHeights.assign(65u * 65u, 25.0f);
	world.registry().emplace<TerrainComponent>(island, small);
	const fs::path dir2 = tempDir("mig_island");
	const std::string pack2 = (dir2 / "island.hlp").string();
	REQUIRE(LWT::startMigrate(world, land, pack2).empty());
	waitForBuild(world);
	REQUIRE_FALSE(LWT::lastStatusIsError());
	const auto islandSrc = HE::LandscapePackSource::open(world.registry().get<LandscapeWorldComponent>(land).pack, &err);
	REQUIRE_MESSAGE(islandSrc, err);
	CHECK(islandSrc->geometry().tileM == 128.0f);
	CHECK(islandSrc->tilesX() == 3);
	CHECK(islandSrc->tilesZ() == 3);
	he_test::removeAllQuiet(dir);
	he_test::removeAllQuiet(dir2);
}

TEST_CASE("landscape world tools: import reads a folder of tiles or a picture; a bad one is an error in words and changes nothing")
{
	Harness h;
	const fs::path dir = tempDir("imp");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	const fs::path maps = dir / "maps";
	fs::create_directories(maps);
	for (int fz = 0; fz < 2; ++fz)
		for (int fx = 0; fx < 2; ++fx) writeR16(maps / ("Gaea_x" + std::to_string(fx) + "_y" + std::to_string(fz) + ".r16"), 129, fx, fz);

	LWT::ImportSettings is;
	is.metersPerPixel = 4.0f;
	is.heightRangeM = 800.0f;
	const std::string pack = (dir / "imp.hlp").string();
	CHECK_FALSE(LWT::startImport(world, land, pack, "", is).empty());
	CHECK_FALSE(LWT::startImport(world, land, pack, (dir / "nothing_here").string(), is).empty());
	CHECK_FALSE(fs::exists(pack));
	REQUIRE(LWT::startImport(world, land, pack, maps.string(), is).empty());
	waitForBuild(world);
	REQUIRE_FALSE(LWT::lastStatusIsError());
	const auto& lw = world.registry().get<LandscapeWorldComponent>(land);
	CHECK(lw.heightScaleM == 800.0f);
	const auto src = HE::LandscapePackSource::open(lw.pack);
	REQUIRE(src);
	CHECK(src->tilesX() == 3);   // 258 pixels = 257 gaps of 4 m = 1028 m: just over two tiles
	HE::LandscapeTile t;
	REQUIRE(src->load({ 0, 0 }, 1, t));
	CHECK(t.heights[0][0] == 0);
	CHECK(t.heights[0][1] == 200);   // a sample every 2 m, a pixel every 4 m: halfway between the pixels 0 and 400

	// A single picture in a file that is not a height map.
	{ std::ofstream o(dir / "junk.r16", std::ios::binary); o << "abc"; }
	const std::string pack2 = (dir / "junk.hlp").string();
	REQUIRE(LWT::startImport(world, land, pack2, (dir / "junk.r16").string(), is).empty());
	waitForBuild(world);
	CHECK(LWT::lastStatusIsError());
	CHECK_FALSE(fs::exists(pack2));
	CHECK(fs::path(world.registry().get<LandscapeWorldComponent>(land).pack) == fs::path(pack));   // still the earlier pack
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape world tools: the section draws idle, busy and with a status; cancelling leaves the old pack")
{
	Harness h;
	const fs::path dir = tempDir("ui");
	HorizonWorld world;
	EditorUndo undo;
	undo.setWorld(&world);
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	ContextBits bits;
	AppContext ctx = bits.make();
	ctx.world   = &world;
	ctx.undoSys = &undo;

	const he_ui::Image idle = drawSectionShot(ctx, land);
	dump(idle, "landscape_world_section_idle.bmp");
	CHECK(idle.valid());
	CHECK(ink(idle) > 2000);

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 40;   // enough tiles that the build is still running for the next frames
	const std::string pack = (dir / "big.hlp").string();
	REQUIRE(LWT::startGenerate(world, land, pack, gs).empty());
	const he_ui::Image busy = drawSectionShot(ctx, land);
	dump(busy, "landscape_world_section_busy.bmp");
	CHECK(busy.valid());
	LWT::cancelBuild();
	waitForBuild(world);
	CHECK(LWT::lastStatus() == "Cancelled.");
	CHECK_FALSE(LWT::lastStatusIsError());
	CHECK_FALSE(fs::exists(pack));
	CHECK(world.registry().get<LandscapeWorldComponent>(land).pack.empty());

	// A refusal is drawn as the status line.
	CHECK_FALSE(LWT::startMigrate(world, land, pack).empty());
	const he_ui::Image after = drawSectionShot(ctx, land);
	dump(after, "landscape_world_section_status.bmp");
	CHECK(after.valid());
	he_test::removeAllQuiet(dir);
}

TEST_CASE("streaming view: a running tile landscape shows its tiles and memory; a scene without one shows nothing extra")
{
	Harness h;
	const fs::path dir = tempDir("sv");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	const Entity cam = world.createEntity("Camera");
	world.registry().get_or_emplace<TransformComponent>(cam).position = { 1000.0f, 600.0f, 1000.0f };
	world.registry().emplace<CameraComponent>(cam);
	ContextBits bits;
	AppContext ctx = bits.make();
	EditorCamera editorCamera;
	ctx.world = &world;
	ctx.editorCamera = &editorCamera;

	// No runtime on the world: the tab is what it was.
	const he_ui::Image plain = drawStreamingShot(ctx);
	CHECK(pixelsOf(plain, 70, 170, 90) == 0);

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 4;
	REQUIRE(LWT::startGenerate(world, land, (dir / "sv.hlp").string(), gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());
	REQUIRE(rt.store()->stats().resident == 16);
	world.setLandscapeRuntime(&rt);
	editorCamera.setOrientation(glm::vec3(1000.0f, 300.0f, 1000.0f), glm::vec3(0.0f, 0.0f, -1.0f));

	const he_ui::Image shown = drawStreamingShot(ctx);
	dump(shown, "streaming_tab_tile_landscape.bmp");
	// 16 resident tiles in the map: each 8 x 8 pixels of the "resident" green, one of them framed.
	CHECK(pixelsOf(shown, 70, 170, 90) >= 15 * 8 * 8);
	world.setLandscapeRuntime(nullptr);
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape mode: Create Landscape makes a tile world from the form's shape, small tiles for a small landscape")
{
	Harness h;
	HorizonWorld world;
	ContextBits bits;
	AppContext ctx = bits.make();
	ctx.world = &world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	TerrainComponent shape;                       // what the form builds: 300 m, 0.5 m apart, a slope
	shape.sizeX = shape.sizeZ = 300.0f;
	shape.resolution = 513;
	shape.sculptHeights.assign(513u * 513u, 0.0f);
	for (uint32_t z = 0; z < 513; ++z)
		for (uint32_t x = 0; x < 513; ++x) shape.sculptHeights[static_cast<size_t>(z) * 513 + x] = static_cast<float>(x) * 0.1f;
	REQUIRE(LWT::startCreate(ctx, land, shape).empty());
	waitForBuild(world);
	REQUIRE_FALSE(LWT::lastStatusIsError());
	const auto& lw = world.registry().get<LandscapeWorldComponent>(land);
	REQUIRE_FALSE(lw.pack.empty());
	std::string err;
	const auto src = HE::LandscapePackSource::open(lw.pack, &err);
	REQUIRE_MESSAGE(src, err);
	CHECK(src->geometry().tileM == 128.0f);
	CHECK(src->geometry().hCells == 256);      // 0.59 m between the form's samples: the 0.5 m tile
	CHECK(src->tilesX() == 3);
	CHECK(src->tilesZ() == 3);
	// From (0, 0): the form's west edge (height 0) is tile (0, 0)'s first column, its east edge (51.2 m) is in tile (2, 0).
	HE::LandscapeTile t;
	REQUIRE(src->load({ 0, 0 }, 1, t));
	CHECK(lw.heightMinM + t.heights[0][0] * lw.heightScaleM / 65535.0f == doctest::Approx(0.0f).epsilon(0.01).scale(1.0));
	REQUIRE(src->load({ 2, 0 }, 1, t));
	const int col = static_cast<int>((300.0f - 256.0f) / 0.5f);   // x = 300 m
	CHECK(lw.heightMinM + t.heights[0][static_cast<size_t>(col)] * lw.heightScaleM / 65535.0f == doctest::Approx(51.2f).epsilon(0.02));
	// A second landscape of the same scene does not write over the first one's pack.
	const std::string first = lw.pack;
	const Entity other = world.createEntity("Landscape 2");
	world.registry().emplace<LandscapeWorldComponent>(other);
	REQUIRE(LWT::startCreate(ctx, other, shape).empty());
	waitForBuild(world);
	CHECK(world.registry().get<LandscapeWorldComponent>(other).pack != first);
	std::error_code ec;
	fs::remove(world.registry().get<LandscapeWorldComponent>(other).pack, ec);
	fs::remove(first, ec);
}

// ── The Landscape mode on a tile world (topic 355, step 8) ──────────────────────────────────────────────
// A stroke lives in the edit overlay, megabytes of tiles, not in the world's snapshot: the editor's history keeps the session's
// place with every entry (EditorUndo::setExternalState), so Ctrl+Z takes a stroke back between any other edits.
TEST_CASE("landscape mode on tiles: a brush stroke is one step of the editor's undo history, in order with scene edits")
{
	HE::ProceduralLandscapeParams p;   // the real tile: the default runtime settings are made for it
	p.tilesX = p.tilesZ = 12;
	const auto edits = std::make_shared<HE::LandscapeEditSource>(std::make_shared<HE::ProceduralLandscapeSource>(p));
	HE::LandscapeRuntime rt;
	REQUIRE(rt.begin(edits, HE::LandscapeRuntimeConfig{}));
	const glm::dvec3 cam(3000.0, 900.0, 3000.0);
	for (int i = 0; i < 30000 && !rt.store()->settled(); ++i)
	{
		rt.updateAt(cam, glm::vec3(0.0f), 5.0);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.store()->settled());
	HE::LandscapeEditSession session(rt, *edits);

	HorizonWorld world;
	const Entity box = world.createEntity("Box");
	world.registry().get_or_emplace<TransformComponent>(box).position = { 1.0f, 0.0f, 0.0f };
	EditorUndo undo;
	undo.setWorld(&world);
	undo.setExternalState([&] { return session.position(); }, [&](uint64_t at) { session.moveTo(at); });

	const double bx = 5.5 * 512.0, bz = 5.5 * 512.0;
	const auto ground = [&] {
		float h = 0.0f;
		REQUIRE(session.focus(bx, bz, 30.0));
		REQUIRE(session.heightAt(bx, bz, h));
		return h;
	};
	const auto boxX = [&] {
		for (auto e : world.registry().view<TransformComponent>()) return world.registry().get<TransformComponent>(e).position.x;
		return -1.0f;
	};
	const auto stroke = [&](float by) {
		undo.snapshotNow("Sculpt Landscape");     // what the brush does when the button goes down
		REQUIRE(session.focus(bx, bz, 30.0));
		session.beginStroke();
		TerrainComponent& tc = session.terrain();
		const uint32_t mid = tc.resolution / 2;
		tc.sculptHeights[static_cast<size_t>(mid) * tc.resolution + mid] += by;
		session.endStroke();
	};
	const float h0 = ground();
	stroke(60.0f);                                 // 1: a stroke
	const float h1 = ground();
	REQUIRE(h1 > h0 + 30.0f);
	undo.snapshotNow("Move");                      // 2: a scene edit
	for (auto e : world.registry().view<TransformComponent>()) world.registry().get<TransformComponent>(e).position.x = 7.0f;
	stroke(60.0f);                                 // 3: another stroke
	const float h2 = ground();
	REQUIRE(h2 > h1 + 30.0f);
	CHECK(undo.undoDepth() == 3);
	CHECK(undo.undoLabel() == "Sculpt Landscape");

	REQUIRE(undo.undo());                          // takes stroke 3 back, nothing else
	CHECK(ground() == doctest::Approx(h1).epsilon(0.001));
	CHECK(boxX() == doctest::Approx(7.0f));
	REQUIRE(undo.undo());                          // the move
	CHECK(ground() == doctest::Approx(h1).epsilon(0.001));
	CHECK(boxX() == doctest::Approx(1.0f));
	REQUIRE(undo.undo());                          // stroke 1
	CHECK(ground() == doctest::Approx(h0).epsilon(0.001));
	CHECK_FALSE(undo.canUndo());

	REQUIRE(undo.redoSteps(3));                    // all three at once: the session goes straight to its last place
	CHECK(ground() == doctest::Approx(h2).epsilon(0.001));
	CHECK(boxX() == doctest::Approx(7.0f));
	REQUIRE(undo.undoSteps(2));                    // back over a stroke and the move in one jump
	CHECK(ground() == doctest::Approx(h1).epsilon(0.001));
	CHECK(boxX() == doctest::Approx(1.0f));
}

TEST_CASE("landscape mode on tiles: the mode's panel shows its five tabs and the brush for a tile world; the Details section sends there")
{
	Harness h;
	const fs::path dir = tempDir("mode");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	ContextBits bits;
	AppContext ctx = bits.make();
	EditorCamera editorCamera;
	ctx.world = &world;
	ctx.editorCamera = &editorCamera;
	const auto modeShot = [&] {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("Landscape", nullptr, ImGuiWindowFlags_NoSavedSettings);
		TerrainTools::renderPanel(ctx);
		ImGui::End();
		ImGui::Render();
		return he_ui::rasterize(ImGui::GetDrawData(), W, H);
	};
	CHECK(LWT::hasTileWorld(world));

	// No pack open yet: the tabs and one sentence, not the form that creates a single landscape.
	LWT::setRuntime(nullptr);
	const he_ui::Image empty = modeShot();
	dump(empty, "landscape_mode_tiles_no_pack.bmp");
	const int emptyInk = ink(empty);
	CHECK(emptyInk > 500);

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 4;
	REQUIRE(LWT::startGenerate(world, land, (dir / "mode.hlp").string(), gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	LWT::setRuntime(&rt);   // before the pack opens, as the editor does: an editable runtime opens it with the edit overlay
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());
	world.setLandscapeRuntime(&rt);
	const he_ui::Image sculpt = modeShot();
	dump(sculpt, "landscape_mode_tiles_sculpt.bmp");
	// The other four tabs, each clicked on the strip and shot, then back to Sculpt for the stroke below.
	{
		ImGuiIO& io = ImGui::GetIO();
		const auto clickTab = [&](int tab) {
			io.AddMousePosEvent((float(tab) + 0.5f) * float(W) / 5.0f, 47.0f);
			io.AddMouseButtonEvent(0, true);
			modeShot();
			io.AddMouseButtonEvent(0, false);
			modeShot();
			io.AddMousePosEvent(-100.0f, -100.0f);
			return modeShot();
		};
		const char* names[] = { "landscape_mode_tiles_paint.bmp", "landscape_mode_tiles_foliage.bmp", "landscape_mode_tiles_water.bmp",
		                        "landscape_mode_tiles_setup.bmp" };
		for (int t = 1; t <= 4; ++t)
		{
			const he_ui::Image tab = clickTab(t);
			dump(tab, names[t - 1]);
			CHECK(tab.rgba != sculpt.rgba);
		}
		CHECK(clickTab(0).rgba == sculpt.rgba);
	}
	// the brush rows are there: the picture below the tab strip is another one
	int changed = 0;
	for (int y = 60; y < 400; ++y)
		for (int x = 0; x < sculpt.width; ++x)
		{
			uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
			empty.pixel(x, y, r0, g0, b0, a0);
			sculpt.pixel(x, y, r1, g1, b1, a1);
			changed += (r0 != r1 || g0 != g1 || b0 != b1) ? 1 : 0;
		}
	CHECK(changed > 4000);
	CHECK((LWT::editPosition() >> 32) != 0);              // a session exists (its epoch rides in the upper half) ...
	CHECK((LWT::editPosition() & 0xFFFFFFFFull) == 0);    // ... and stands at its start

	// The Details section has no brush of its own any more: its picture does not change with the mode's tab.
	const he_ui::Image section = drawSectionShot(ctx, land);
	dump(section, "landscape_section_no_brush.bmp");
	CHECK(ink(section) > 1000);

	// ── A stroke through the real brush (brushInViewport), in the Landscape mode, with the editor's own history ──
	EditorUndo undo;
	undo.setWorld(&world);
	undo.setExternalState([] { return LWT::editPosition(); }, [](uint64_t p) { LWT::moveEditTo(p); });
	ctx.undoSys = &undo;
	bits.config.mode = EditorMode::Landscape;
	RenderWorld snap;
	const glm::dvec3 eye(1000.0, 4000.0, 1000.0);
	snap.camera.projection = glm::perspective(glm::radians(60.0f), float(W) / float(H), 1.0f, 20000.0f);
	snap.camera.view = glm::lookAt(glm::vec3(eye), glm::vec3(1000.0f, 0.0f, 1000.2f), glm::vec3(0.0f, 1.0f, 0.0f));
	const auto frame = [&](bool down) {
		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(W * 0.5f, H * 0.5f);
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
		ImGui::NewFrame();
		LWT::brushInViewport(ctx, snap, ImVec2(0, 0), ImVec2(float(W), float(H)), /*navigating=*/false, /*viewportHovered=*/true, 1.0f / 60.0f);
		ImGui::EndFrame();
	};
	const auto place = [] { return LWT::editPosition() & 0xFFFFFFFFull; };
	REQUIRE(place() == 0);
	frame(false);
	for (int i = 0; i < 6; ++i) frame(true);      // the button held: one stroke of Raise
	frame(false);
	CHECK(place() == 1);
	CHECK(rt.edits()->editedKeys().size() >= 1);
	CHECK(undo.undoDepth() == 1);
	CHECK(undo.undoLabel() == "Sculpt Landscape");
	REQUIRE(undo.undo());                         // Ctrl+Z: the world is loaded again AND the stroke is taken back
	CHECK(place() == 0);
	CHECK(LWT::hasTileWorld(world));              // the landscape's entity came back with the snapshot
	REQUIRE(undo.redo());
	CHECK(place() == 1);

	// A scene that still has its single landscape: the click is that brush's, this one stays out.
	const Entity old = world.createEntity("Terrain");
	world.registry().emplace<TerrainComponent>(old);
	for (int i = 0; i < 4; ++i) frame(true);
	frame(false);
	CHECK(place() == 1);
	CHECK(undo.undoDepth() == 1);

	// An entry of a session that is gone (the pack reopened) is not a place in the present one.
	const uint64_t stale = LWT::editPosition();
	LWT::setRuntime(&rt);                          // makes a new session, as a rebuilt pack does
	CHECK(place() == 0);
	LWT::moveEditTo(stale);
	CHECK(place() == 0);

	LWT::setRuntime(nullptr);
	world.setLandscapeRuntime(nullptr);
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape mode on tiles: the Mountain tool grows a formation in the dragged area on release, not on the click")
{
	Harness h;
	const fs::path dir = tempDir("mountain");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	ContextBits bits;
	AppContext ctx = bits.make();
	EditorCamera editorCamera;
	ctx.world = &world;
	ctx.editorCamera = &editorCamera;

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 4;
	REQUIRE(LWT::startGenerate(world, land, (dir / "mountain.hlp").string(), gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	LWT::setRuntime(&rt);
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());
	world.setLandscapeRuntime(&rt);

	EditorUndo undo;
	undo.setWorld(&world);
	undo.setExternalState([] { return LWT::editPosition(); }, [](uint64_t p) { LWT::moveEditTo(p); });
	ctx.undoSys = &undo;
	bits.config.mode = EditorMode::Landscape;
	LWT::setTool(7);   // Mountain, drawModeTab's own numbering (kToolNames)

	RenderWorld snap;
	const glm::dvec3 eye(1000.0, 4000.0, 1000.0);
	snap.camera.projection = glm::perspective(glm::radians(60.0f), float(W) / float(H), 1.0f, 20000.0f);
	snap.camera.view = glm::lookAt(glm::vec3(eye), glm::vec3(1000.0f, 0.0f, 1000.2f), glm::vec3(0.0f, 1.0f, 0.0f));
	const auto frame = [&](float mx, float my, bool down) {
		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(mx, my);
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
		ImGui::NewFrame();
		LWT::brushInViewport(ctx, snap, ImVec2(0, 0), ImVec2(float(W), float(H)), /*navigating=*/false, /*viewportHovered=*/true, 1.0f / 60.0f);
		ImGui::EndFrame();
	};
	const float cx = float(W) * 0.5f, cy = float(H) * 0.5f;

	// A fresh probe session of the same runtime for each read (independent of the brush's own, and never reused: a session
	// that already fits a query keeps its own cached region, which would hide what another session just undid).
	const auto groundNear1000 = [&] {
		HE::LandscapeEditSession probe(rt, *rt.edits());
		float out = 0.0f;
		REQUIRE(probe.focus(1000.0, 1000.0, 10.0));
		REQUIRE(probe.heightAt(1000.0, 1000.0, out));
		return out;
	};
	const auto edited = [&] { return rt.edits()->editedKeys().size(); };

	// A click (press and release at the same pixel): one undo entry (every stroke takes one, win or not), but nothing on
	// the ground moves — the drag was zero, under growMountain's one-metre floor.
	frame(cx, cy, false);
	frame(cx, cy, true);
	frame(cx, cy, false);
	CHECK(undo.undoDepth() == 1);
	CHECK(undo.undoLabel() == "Generate Mountain");
	CHECK(edited() == 0);
	REQUIRE(undo.undo());
	CHECK(undo.undoDepth() == 0);

	// A real drag (press, move about 60 m at this camera's distance, release): grows a formation at the press point and
	// writes it back, one undo entry.
	frame(cx, cy, false);
	frame(cx, cy, true);
	frame(cx + 20.0f, cy, true);
	frame(cx + 20.0f, cy, false);
	CHECK(undo.undoDepth() == 1);
	CHECK(undo.undoLabel() == "Generate Mountain");
	CHECK(edited() >= 1);
	const float after = groundNear1000();
	REQUIRE(undo.undo());                      // takes the mountain back
	CHECK(edited() == 0);
	const float before = groundNear1000();
	CHECK(after > before + 10.0f);              // a real rise near the press point, out of mountainHeight's 120 m default

	LWT::setRuntime(nullptr);
	world.setLandscapeRuntime(nullptr);
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape mode on tiles: Mountain's seed and Rectangle shape, the Foliage target density, the Water brush's level and Erase switch")
{
	Harness h;
	const fs::path dir = tempDir("brushrows");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	ContextBits bits;
	AppContext ctx = bits.make();
	EditorCamera editorCamera;
	ctx.world = &world;
	ctx.editorCamera = &editorCamera;

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 4;
	REQUIRE(LWT::startGenerate(world, land, (dir / "rows.hlp").string(), gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	LWT::setRuntime(&rt);
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());
	world.setLandscapeRuntime(&rt);

	EditorUndo undo;
	undo.setWorld(&world);
	undo.setExternalState([] { return LWT::editPosition(); }, [](uint64_t p) { LWT::moveEditTo(p); });
	ctx.undoSys = &undo;
	bits.config.mode = EditorMode::Landscape;
	const LWT::Brush defaults;
	LWT::Brush& b = LWT::brush();
	b = defaults;

	RenderWorld snap;
	const glm::dvec3 eye(1000.0, 4000.0, 1000.0);
	snap.camera.projection = glm::perspective(glm::radians(60.0f), float(W) / float(H), 1.0f, 20000.0f);
	snap.camera.view = glm::lookAt(glm::vec3(eye), glm::vec3(1000.0f, 0.0f, 1000.2f), glm::vec3(0.0f, 1.0f, 0.0f));
	const auto frame = [&](float mx, float my, bool down) {
		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(mx, my);
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
		ImGui::NewFrame();
		LWT::brushInViewport(ctx, snap, ImVec2(0, 0), ImVec2(float(W), float(H)), /*navigating=*/false, /*viewportHovered=*/true, 1.0f / 60.0f);
		ImGui::EndFrame();
	};
	const float cx = float(W) * 0.5f, cy = float(H) * 0.5f;
	const auto drag = [&](float dx, float dy) {
		frame(cx, cy, false);
		frame(cx, cy, true);
		frame(cx + dx, cy + dy, true);
		frame(cx + dx, cy + dy, false);
	};
	const auto hold = [&](int frames) {
		frame(cx, cy, false);
		for (int i = 0; i < frames; ++i) frame(cx, cy, true);
		frame(cx, cy, false);
	};
	const auto groundNear1000 = [&] {
		HE::LandscapeEditSession probe(rt, *rt.edits());
		float out = 0.0f;
		REQUIRE(probe.focus(1000.0, 1000.0, 10.0));
		REQUIRE(probe.heightAt(1000.0, 1000.0, out));
		return out;
	};
	const auto edited = [&] { return rt.edits()->editedKeys().size(); };

	// ── Mountain: the shown seed makes the mountain, and counts on by one ──
	LWT::setTool(7);
	b.mountainSeed = 7;
	drag(20.0f, 0.0f);
	const float first = groundNear1000();
	CHECK(b.mountainSeed == 8);
	REQUIRE(undo.undo());
	const float flat = groundNear1000();
	CHECK(first > flat + 10.0f);
	b.mountainSeed = 7;
	drag(20.0f, 0.0f);
	CHECK(groundNear1000() == first);            // the same seed, the same drag: the same mountain
	REQUIRE(undo.undo());
	b.mountainSeed = 12345;
	drag(20.0f, 0.0f);
	CHECK(groundNear1000() != first);            // another seed is another mountain
	REQUIRE(undo.undo());

	// Rectangle: corner to corner. A drag along one axis has no area and grows nothing (as a Circle it is a radius, above).
	b.mountainShape = 1;
	drag(20.0f, 0.0f);
	CHECK(edited() == 0);
	REQUIRE(undo.undo());
	drag(20.0f, 20.0f);
	CHECK(edited() >= 1);
	REQUIRE(undo.undo());
	CHECK(edited() == 0);
	b.mountainShape = 0;

	// ── Foliage: the brush pulls the mask toward the target density, not always to nothing ──
	const auto foliageMin = [&] {
		HE::LandscapeEditSession probe(rt, *rt.edits());
		REQUIRE(probe.focus(1000.0, 1000.0, 10.0));
		int low = 255;
		for (uint8_t v : probe.foliageDensity()) low = std::min(low, static_cast<int>(v));
		return low;
	};
	LWT::setTool(9);
	b.strength = 5.0f;
	b.foliageTarget = 0.5f;
	hold(40);
	const int half = foliageMin();
	CHECK(half > 100);
	CHECK(half < 150);
	REQUIRE(undo.undo());
	b.foliageTarget = 0.0f;
	hold(40);
	CHECK(foliageMin() < 20);
	REQUIRE(undo.undo());

	// ── Water: a typed level, and the Erase switch ──
	const auto wetCells = [&](float* level) {
		size_t wet = 0;
		for (const HE::LandscapeTileKey& key : rt.edits()->editedKeys())
		{
			const HE::LandscapeTilePtr tile = rt.edits()->edited(key);
			if (!tile || !tile->hasWater()) continue;
			for (size_t i = 0; i < tile->waterCoverage.size(); ++i)
			{
				if (tile->waterCoverage[i] == 0) continue;
				++wet;
				if (level)
					if (const HE::LandscapeWaterBody* body = rt.edits()->water()->find(tile->waterOwner[i])) *level = body->level;
			}
		}
		return wet;
	};
	LWT::setTool(10);
	b.waterLevelFromGround = false;
	b.waterLevel = flat + 3.0f;
	hold(20);
	CHECK(undo.undoLabel() == "Paint Water");
	float level = -1.0e9f;
	const size_t painted = wetCells(&level);
	CHECK(painted > 0);
	CHECK(level == doctest::Approx(flat + 3.0f).epsilon(0.001));
	b.waterErase = true;                         // the switch, without Ctrl
	hold(40);
	CHECK(undo.undoLabel() == "Erase Water");
	CHECK(wetCells(nullptr) < painted);

	// The stream switches reach the brush, and what they make of the body is in the water table (version 2 carries it).
	REQUIRE(undo.undo());
	REQUIRE(undo.undo());
	b.waterErase = false;
	b.waterLevelFromGround = true;
	b.waterFollowSlope = true;
	b.waterFlowFromSlope = true;
	hold(20);
	bool stream = false, flowAuto = false;
	for (const HE::LandscapeWaterBody& body : rt.edits()->water()->bodies) { stream = stream || body.stream; flowAuto = flowAuto || body.flowAuto; }
	CHECK(stream);
	CHECK(flowAuto);

	b = defaults;
	LWT::setRuntime(nullptr);
	world.setLandscapeRuntime(nullptr);
	he_test::removeAllQuiet(dir);
}

// Thema 329: the auto landscape's two paint-only layers on tiles. Path is a row of the Paint tab (layer 6 by the material's names),
// the pebbles ride on the Water brush into the layer the material calls "Water" (7); erasing water takes only the pebbles back.
TEST_CASE("landscape mode on tiles: Path paints layer 6, the Water brush's pebbles paint and erase the material's Water layer")
{
	Harness h;
	const fs::path dir = tempDir("pebbles");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);
	ContentManager cm(".");
	MaterialAsset mat;
	mat.type = HE::AssetType::Material;
	mat.name = "PebbleTest";
	mat.graphLayerNames = { "Auto", "Grass", "Dirt", "Rock", "Snow", "Puddles", "Path", "Water" };
	world.registry().emplace<MaterialComponent>(land, MaterialComponent{ cm.registerMaterial(std::move(mat)) });
	ContextBits bits;
	AppContext ctx = bits.make();
	EditorCamera editorCamera;
	ctx.world = &world;
	ctx.editorCamera = &editorCamera;
	ctx.contentManager = &cm;

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 4;
	REQUIRE(LWT::startGenerate(world, land, (dir / "pebbles.hlp").string(), gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	LWT::setRuntime(&rt);
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());
	world.setLandscapeRuntime(&rt);

	EditorUndo undo;
	undo.setWorld(&world);
	undo.setExternalState([] { return LWT::editPosition(); }, [](uint64_t p) { LWT::moveEditTo(p); });
	ctx.undoSys = &undo;
	bits.config.mode = EditorMode::Landscape;
	const LWT::Brush defaults;
	LWT::Brush& b = LWT::brush();
	b = defaults;
	b.strength = 5.0f;

	RenderWorld snap;
	const glm::dvec3 eye(1000.0, 4000.0, 1000.0);
	snap.camera.projection = glm::perspective(glm::radians(60.0f), float(W) / float(H), 1.0f, 20000.0f);
	snap.camera.view = glm::lookAt(glm::vec3(eye), glm::vec3(1000.0f, 0.0f, 1000.2f), glm::vec3(0.0f, 1.0f, 0.0f));
	const float cx = float(W) * 0.5f, cy = float(H) * 0.5f;
	const auto hold = [&](int frames) {
		for (int i = 0; i <= frames + 1; ++i)
		{
			ImGuiIO& io = ImGui::GetIO();
			io.AddMousePosEvent(cx, cy);
			io.AddMouseButtonEvent(ImGuiMouseButton_Left, i > 0 && i <= frames);
			ImGui::NewFrame();
			LWT::brushInViewport(ctx, snap, ImVec2(0, 0), ImVec2(float(W), float(H)), /*navigating=*/false, /*viewportHovered=*/true, 1.0f / 60.0f);
			ImGui::EndFrame();
		}
	};
	// Channel `c` of the texel under the cursor (1000, 1000), as the tiles hold it now. The generated world has weight in channels
	// 6 and 7 already, so the checks are against what was there before.
	const auto at = [&](int c) {
		HE::LandscapeEditSession probe(rt, *rt.edits());
		REQUIRE(probe.focus(1000.0, 1000.0, 10.0));
		const TerrainComponent& t = probe.terrain();
		const std::vector<uint8_t>& page = c < 4 ? t.layerWeights : c < 8 ? t.layerWeights2 : t.layerWeights3;
		const uint32_t wr = t.weightRes;
		if (wr == 0 || page.size() != static_cast<size_t>(wr) * wr * 4) return 0;
		const auto texel = [&](double abs, double centre, float size) {
			return std::clamp(static_cast<int>((abs - centre + 0.5 * size) / size * wr), 0, static_cast<int>(wr) - 1);
		};
		const size_t i = static_cast<size_t>(texel(1000.0, probe.centre().z, t.sizeZ)) * wr + static_cast<size_t>(texel(1000.0, probe.centre().x, t.sizeX));
		return static_cast<int>(page[i * 4 + static_cast<size_t>(c % 4)]);
	};
	const int path0 = at(6), water0 = at(7);
	CHECK(water0 < 200);

	// Path: the Paint tab's layer 6.
	LWT::setTool(4);
	b.layer = 6;
	hold(30);
	CHECK(at(6) > 200);
	REQUIRE(undo.undo());
	CHECK(at(6) == path0);

	// Water with Paint Pebbles: the water and the Water layer in one stroke; off, only the water.
	LWT::setTool(10);
	b.waterPebbles = false;
	hold(20);
	CHECK(at(7) == water0);
	REQUIRE(undo.undo());
	b.waterPebbles = true;
	hold(20);
	CHECK(undo.undoLabel() == "Paint Water");
	CHECK(at(7) > 200);
	// A Path painted over the shore stays when the water is erased: the eraser hands back only the pebbles.
	LWT::setTool(4);
	b.layer = 6;
	b.strength = 0.5f;
	hold(3);
	const int pathBefore = at(6);
	CHECK(pathBefore > path0);
	LWT::setTool(10);
	b.strength = 5.0f;
	b.waterErase = true;
	hold(60);
	CHECK(undo.undoLabel() == "Erase Water");
	CHECK(at(7) == 0);
	CHECK(at(6) == pathBefore);

	// A material without a Water layer paints no pebbles.
	REQUIRE(undo.undo());
	REQUIRE(undo.undo());
	REQUIRE(undo.undo());
	CHECK(at(7) == water0);
	MaterialAsset plain;
	plain.type = HE::AssetType::Material;
	plain.name = "NoWaterLayer";
	plain.graphLayerNames = { "Auto", "Grass" };
	world.registry().get<MaterialComponent>(land).materialAssetId = cm.registerMaterial(std::move(plain));
	b.waterErase = false;
	hold(20);
	CHECK(at(7) == water0);

	b = defaults;
	LWT::setRuntime(nullptr);
	world.setLandscapeRuntime(nullptr);
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape mode on tiles: the water table stands in as a terrain for the bodies panel; what the panel changed is one step, nothing changed is none")
{
	Harness h;
	const fs::path dir = tempDir("waterstandin");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 2;
	REQUIRE(LWT::startGenerate(world, land, (dir / "standin.hlp").string(), gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	LWT::setRuntime(&rt);
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());

	HE::LandscapeWaterTable table;
	HE::LandscapeWaterBody lake;
	lake.id = 3;
	lake.level = 12.5f;
	lake.polygon = { { 9000.25, 100.0 }, { 9100.25, 100.0 }, { 9050.25, 200.0 } };   // far out: a float would round it
	table.bodies.push_back(lake);
	rt.edits()->setWaterTable(table);

	// Nothing touched: no step, the same table.
	TerrainComponent tc;
	REQUIRE(LWT::waterStandIn(tc));
	REQUIRE(tc.water.bodies.size() == 1);
	CHECK(tc.water.bodies[0].level == doctest::Approx(12.5f));
	const uint64_t start = LWT::editPosition();
	const HE::LandscapeWaterTable* was = rt.edits()->water();
	LWT::waterStandInDone(tc);
	CHECK(LWT::editPosition() == start);
	CHECK(rt.edits()->water() == was);

	// A body's switch and the field's setting: one step, the outline keeps its doubles, and undo takes it back.
	REQUIRE(LWT::waterStandIn(tc));
	tc.water.bodies[0].physics.enabled = false;
	tc.water.clipToGround = false;
	LWT::waterStandInDone(tc);
	CHECK(LWT::editPosition() == start + 1);
	REQUIRE(rt.edits()->water()->find(3));
	CHECK(!rt.edits()->water()->find(3)->physics.enabled);
	CHECK(!rt.edits()->water()->clipToGround);
	CHECK(rt.edits()->water()->find(3)->polygon[0].x == 9000.25);
	LWT::moveEditTo(start);
	CHECK(rt.edits()->water()->find(3)->physics.enabled);
	CHECK(rt.edits()->water()->clipToGround);

	// The Water tab draws the lake's row through the single landscape's panel, and drawing alone is no edit (a stand-in that did
	// not round-trip exactly would add a step a frame).
	{
		ContextBits bits;
		AppContext ctx = bits.make();
		ctx.world = &world;
		const auto tabShot = [&] {
			ImGui::NewFrame();
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
			ImGui::Begin("Landscape", nullptr, ImGuiWindowFlags_NoSavedSettings);
			LWT::drawModeTab(ctx, 3);
			ImGui::End();
			ImGui::Render();
			return he_ui::rasterize(ImGui::GetDrawData(), W, H);
		};
		// The Setup tab's rows (Apply Group Meshes, Mix Texture Groups) draw for a tile world too.
		ImGui::NewFrame();
		ImGui::Begin("Landscape", nullptr, ImGuiWindowFlags_NoSavedSettings);
		LWT::drawModeTab(ctx, 4);
		ImGui::End();
		ImGui::Render();
		// The Foliage tab: without a Foliage component the single landscape's "Add Foliage Layer" row, with one its layer rows.
		for (int pass = 0; pass < 2; ++pass)
		{
			ImGui::NewFrame();
			ImGui::Begin("Landscape", nullptr, ImGuiWindowFlags_NoSavedSettings);
			LWT::drawModeTab(ctx, 2);
			ImGui::End();
			ImGui::Render();
			if (pass == 0) world.registry().emplace<FoliageComponent>(land, FoliageComponent{});
		}
		tabShot();
		const he_ui::Image with = tabShot();
		dump(with, "landscape_tiles_water_bodies.bmp");
		CHECK(LWT::editPosition() == start);
		rt.edits()->setWaterTable(HE::LandscapeWaterTable{});
		tabShot();
		const he_ui::Image without = tabShot();
		int changed = 0;                          // the body's row and its switches
		for (int y = 0; y < with.height; ++y)
			for (int x = 0; x < with.width; ++x)
			{
				uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
				with.pixel(x, y, r0, g0, b0, a0);
				without.pixel(x, y, r1, g1, b1, a1);
				changed += (r0 != r1 || g0 != g1 || b0 != b1) ? 1 : 0;
			}
		CHECK(changed > 1500);
		rt.edits()->setWaterTable(table);
	}

	// A stand-in made before someone else wrote the table is stale and writes nothing.
	REQUIRE(LWT::waterStandIn(tc));
	tc.water.bodies.clear();
	rt.edits()->setWaterTable(table);
	LWT::waterStandInDone(tc);
	CHECK(rt.edits()->water()->find(3));

	// Clear All Water: the row leaves the table.
	REQUIRE(LWT::waterStandIn(tc));
	tc.water.bodies.clear();
	LWT::waterStandInDone(tc);
	CHECK(rt.edits()->water()->bodies.empty());

	LWT::setRuntime(nullptr);
	he_test::removeAllQuiet(dir);
}

TEST_CASE("landscape mode on tiles: a job over every tile (Fill World With Layer) bakes the edits into the pack, removes their file, and the runtime opens the pack again")
{
	Harness h;
	const fs::path dir = tempDir("packjob");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 2;
	const std::string packPath = (dir / "job.hlp").string();
	REQUIRE(LWT::startGenerate(world, land, packPath, gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	LWT::setRuntime(&rt);
	const auto settle = [&] {
		for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
		{
			rt.update(world, 0.016f);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	};
	settle();
	REQUIRE(rt.active());

	// An edit that is only in memory: a water table with one body. The job saves it first and bakes it in.
	HE::LandscapeWaterTable table;
	HE::LandscapeWaterBody lake;
	lake.id = 2;
	lake.level = 40.0f;
	table.bodies.push_back(lake);
	rt.edits()->setWaterTable(table);
	REQUIRE(LWT::editsUnsaved());

	REQUIRE(LWT::startPackJob(world, "Filling the world with the layer", HE::landscapeFillLayerChange(3, false), nullptr).empty());
	CHECK(LWT::buildRunning());
	CHECK(!LWT::startPackJob(world, "again", HE::landscapeFillLayerChange(1, false), nullptr).empty());   // one at a time
	waitForBuild(world);
	CHECK(!LWT::buildRunning());
	CHECK(!fs::exists(HE::landscapeEditsFile(packPath)));
	{
		std::string err;
		const auto pack = HE::LandscapePackSource::open(packPath, &err);
		REQUIRE_MESSAGE(pack, err);
		REQUIRE(pack->water());
		CHECK(pack->water()->find(2));
		HE::LandscapeTile t;
		REQUIRE(pack->load({ 1, 1 }, -1, t));
		const size_t ch = static_cast<size_t>(t.geometry.channels);
		bool filled = true;
		for (size_t i = 0; i + ch <= t.weights[0].size(); i += ch)
			for (size_t k = 0; k < ch; ++k) filled = filled && t.weights[0][i + k] == (k == 3 ? 255 : 0);
		CHECK(filled);
	}
	// The component was switched off and on (pump): the runtime lets go of the old file and opens the new one.
	for (int i = 0; i < 10; ++i) { LWT::pump(world); rt.update(world, 0.016f); }
	settle();
	REQUIRE(rt.active());
	CHECK(!LWT::editsUnsaved());
	REQUIRE(rt.edits()->water());
	CHECK(rt.edits()->water()->find(2));

	// A job's scene side (the group mix sets the component's base group) happens when the pack is written, not before.
	bool sceneSide = false;
	REQUIRE(LWT::startPackJob(world, "Mixing the texture groups", HE::landscapeGroupMixChange(2), nullptr, [&](HorizonWorld&) { sceneSide = true; }).empty());
	CHECK(!sceneSide);
	waitForBuild(world);
	CHECK(sceneSide);
	{
		std::string err;
		const auto pack = HE::LandscapePackSource::open(packPath, &err);
		REQUIRE_MESSAGE(pack, err);
		HE::LandscapeTile t;
		REQUIRE(pack->load({ 0, 0 }, -1, t));
		if (t.geometry.channels == 12) CHECK(t.weights[0][10] == 255);
	}
	for (int i = 0; i < 10; ++i) { LWT::pump(world); rt.update(world, 0.016f); }
	settle();

	LWT::setRuntime(nullptr);
	he_test::removeAllQuiet(dir);
}

// ── The MCP terrain tools on a tile world (topic 355, step 10) ───────────────────────────────────────────────────────────
// Wired the way EditorApplication wires them: LandscapeWorldTools::mcpTileGround is the hook, so this is the app's path and not a rig's.
TEST_CASE("mcp terrain tools on tiles: read, sculpt, paint and a lake go through the edit session, each one step of the undo history")
{
	using nlohmann::json;
	using HE::Ed::ToolResult;
	Harness h;
	const fs::path dir = tempDir("mcptiles");
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	world.registry().emplace<LandscapeWorldComponent>(land);

	LWT::GenerateSettings gs;
	gs.tilesX = gs.tilesZ = 2;
	REQUIRE(LWT::startGenerate(world, land, (dir / "mcp.hlp").string(), gs).empty());
	waitForBuild(world);
	HE::LandscapeRuntime rt;
	LWT::setRuntime(&rt);
	for (int i = 0; i < 3000 && !(rt.active() && rt.store()->settled()); ++i)
	{
		rt.update(world, 0.016f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	REQUIRE(rt.active());

	EditorUndo undo;
	undo.setWorld(&world);
	undo.setExternalState([] { return LWT::editPosition(); }, [](uint64_t at) { LWT::moveEditTo(at); });
	HE::Ed::EditorCommands cmds;
	cmds.setWorld(&world);
	bool playing = false;
	HE::Ed::McpToolRegistry registry;
	HE::Ed::McpTerrainHooks hooks;
	hooks.tiles = LWT::mcpTileGround(&undo, [&] { return playing; });
	HE::Ed::registerTerrainTools(registry, cmds, std::move(hooks));
	const auto call = [&](const char* name, json args) {
		const HE::Ed::McpTool* t = registry.find(name);
		REQUIRE(t != nullptr);
		return t->handler(args);
	};
	const std::string id = HE::Ed::uuidOf(world, land);
	const auto groundAt = [&](double x, double z) {
		const ToolResult r = call("terrain_heightmap", json{ { "uuid", id }, { "minX", x - 8 }, { "maxX", x + 8 }, { "minZ", z - 8 }, { "maxZ", z + 8 }, { "samples", 3 } });
		REQUIRE_MESSAGE(!r.isError, r.content.dump());
		CHECK(r.content["source"] == "tiles");
		return r.content["heights"][4].get<float>();
	};

	// Listed as editable, with the world's bounds.
	{
		const ToolResult r = call("terrain_info", json{ { "uuid", id } });
		REQUIRE_MESSAGE(!r.isError, r.content.dump());
		REQUIRE(r.content["tileLandscapes"].size() == 1);
		CHECK(r.content["tileLandscapes"][0]["editable"] == true);
		CHECK(r.content["tileLandscapes"][0]["bounds"]["maxX"].get<double>() == doctest::Approx(1024.0));
	}

	// A raise: the ground follows, one undo step, and undo takes it back.
	const float h0 = groundAt(300.0, 300.0);
	{
		const ToolResult r = call("terrain_sculpt", json{ { "uuid", id }, { "x", 300.0 }, { "z", 300.0 }, { "op", "raise" }, { "amount", 10.0 }, { "radius", 12.0 } });
		REQUIRE_MESSAGE(!r.isError, r.content.dump());
		CHECK(r.content["changed"].get<int>() > 0);
		CHECK(r.content["heightAtCenter"].get<float>() == doctest::Approx(h0 + 10.0f).epsilon(0.01));
	}
	CHECK(groundAt(300.0, 300.0) == doctest::Approx(h0 + 10.0f).epsilon(0.01));
	CHECK(undo.undoDepth() == 1);
	CHECK(undo.undoLabel() == "Sculpt Landscape");
	REQUIRE(undo.undo());
	CHECK(groundAt(300.0, 300.0) == doctest::Approx(h0).epsilon(0.001));
	REQUIRE(undo.redo());
	CHECK(groundAt(300.0, 300.0) == doctest::Approx(h0 + 10.0f).epsilon(0.01));

	// Nothing moved: no step. A height no tile can store, an area off the world and play mode are refused in words.
	{
		const ToolResult none = call("terrain_sculpt", json{ { "uuid", id }, { "x", 300.0 }, { "z", 300.0 }, { "amount", 0.0 } });
		REQUIRE_MESSAGE(!none.isError, none.content.dump());
		CHECK(none.content["changed"] == 0);
		CHECK(undo.undoDepth() == 1);
		CHECK(call("terrain_sculpt", json{ { "uuid", id }, { "x", 300.0 }, { "z", 300.0 }, { "op", "set" }, { "height", 1.0e6 } }).isError);
		CHECK(call("terrain_sculpt", json{ { "uuid", id }, { "x", -5000.0 }, { "z", 300.0 } }).isError);
		playing = true;
		const ToolResult play = call("terrain_sculpt", json{ { "uuid", id }, { "x", 300.0 }, { "z", 300.0 } });
		CHECK(play.isError);
		CHECK(play.errorCode == "play_mode");
		CHECK(groundAt(300.0, 300.0) == doctest::Approx(h0 + 10.0f).epsilon(0.01));   // reading is not refused while the game plays
		playing = false;
		CHECK(undo.undoDepth() == 1);
	}

	// Paint: the layer is at the brush centre afterwards.
	{
		const ToolResult r = call("terrain_paint", json{ { "uuid", id }, { "x", 300.0 }, { "z", 300.0 }, { "layer", 2 }, { "radius", 12.0 } });
		REQUIRE_MESSAGE(!r.isError, r.content.dump());
		CHECK(r.content["changed"] == true);
		CHECK(r.content["mixAtCenter"][2].get<float>() > 0.9f);
		CHECK(undo.undoLabel() == "Paint Landscape");
	}

	// A world with mixed texture groups: the region is made with the world's mix, as the mode's own brush makes it.
	{
		for (auto e : world.registry().view<LandscapeWorldComponent>()) world.registry().get<LandscapeWorldComponent>(e).mixBaseGroup = 0;
		const ToolResult r = call("terrain_paint", json{ { "uuid", id }, { "x", 420.0 }, { "z", 300.0 }, { "layer", 1 }, { "radius", 12.0 } });
		REQUIRE_MESSAGE(!r.isError, r.content.dump());
		CHECK(r.content["changed"] == true);
		CHECK(r.content["mixAtCenter"][1].get<float>() > 0.5f);   // the rest is the groups' share layers, which the paint leaves alone
		for (auto e : world.registry().view<LandscapeWorldComponent>()) world.registry().get<LandscapeWorldComponent>(e).mixBaseGroup = -1;
	}

	// A lake from a closed spline: the world's table gets the body, linked to the spline; removing it takes the link away.
	{
		const Entity shore = world.createEntity("Shore");
		world.registry().emplace<TransformComponent>(shore);
		SplineComponent sc;
		sc.closed = true;
		for (int i = 0; i < 16; ++i)
			sc.controlPoints.emplace_back(700.0f + 30.0f * std::cos(0.3927f * i), 0.0f, 700.0f + 30.0f * std::sin(0.3927f * i));
		world.registry().emplace<SplineComponent>(shore, std::move(sc));
		const std::string sp = HE::Ed::uuidOf(world, shore);

		const ToolResult made = call("terrain_lake", json{ { "uuid", id }, { "spline", sp }, { "above", 1.0 }, { "depth", 3.0 } });
		REQUIRE_MESSAGE(!made.isError, made.content.dump());
		CHECK(made.content["changed"] == true);
		CHECK(made.content["body"].get<int>() > 0);
		CHECK(undo.undoLabel() == "Create Lake");
		REQUIRE(rt.edits()->water());
		CHECK(rt.edits()->water()->bodies.size() == 1);
		CHECK(HE::Ed::uuidOf(world, HE::water::lake::linkOf(world, shore).terrain) == id);   // by uuid: undo made the entity again

		CHECK(call("terrain_lake", json{ { "uuid", id }, { "spline", sp } }).isError);   // already a lake
		const ToolResult gone = call("terrain_lake", json{ { "uuid", id }, { "spline", sp }, { "action", "remove" } });
		REQUIRE_MESSAGE(!gone.isError, gone.content.dump());
		CHECK(gone.content["body"] == made.content["body"]);
		CHECK((HE::water::lake::linkOf(world, shore).body == HE::water::kNoBody));
	}
	LWT::setRuntime(nullptr);
}

// The conversion of an old single-landscape scene runs on a thread; its plan holds that scene's entities and its save goes to that
// scene's file. Another scene opened meanwhile must get neither (topic 355 step 25).
TEST_CASE("landscape world tools: a conversion is dropped when another scene was opened during the job")
{
	const fs::path root = tempDir("convert_switch");
	ProjectManager pm;
	REQUIRE(pm.createNewProject(root.string(), "Switch"));
	const fs::path sceneA = root / "Content" / "A.hescene";
	fs::create_directories(sceneA.parent_path());
	{ std::ofstream(sceneA) << "{}"; }

	const auto run = [&](const std::string& openAfterStart) {
		HorizonWorld world;
		TerrainComponent tc;
		tc.sizeX = tc.sizeZ = 256.0f;
		tc.resolution = 33;
		tc.sculptHeights.assign(33u * 33u, 1.0f);
		const entt::entity land = world.createEntity("Landscape");
		world.registry().emplace<TerrainComponent>(land, tc);
		world.registry().get_or_emplace<TransformComponent>(land);

		ContextBits bits;
		bits.scenePath = sceneA.string();
		AppContext ctx = bits.make();
		ctx.world = &world;
		ctx.projectManager = &pm;
		REQUIRE_MESSAGE(LWT::startConvertScene(ctx).empty(), "the conversion starts");
		if (!openAfterStart.empty()) ctx.currentScenePath = openAfterStart;
		LWT::pumpConvert(ctx);   // the result is handed out by a pump even when the job has already ended
		for (int i = 0; i < 6000 && LWT::convertRunning(); ++i)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			LWT::pumpConvert(ctx);
		}
		REQUIRE_FALSE(LWT::convertRunning());
		return std::make_pair(world.registry().all_of<TerrainComponent>(land), fs::exists(root / "Content" / "Landscape" / "A.hlp"));
	};

	// Control: the scene that started it is still open, so the plan is applied.
	const auto kept = run("");
	CHECK_FALSE(kept.first);
	CHECK(kept.second);
	fs::remove(root / "Content" / "Landscape" / "A.hlp");

	// Another scene is open when the job ends: the terrain stays, the pack is gone.
	const auto dropped = run((root / "Content" / "B.hescene").string());
	CHECK(dropped.first);
	CHECK_FALSE(dropped.second);
}
