#include "doctest.h"
#include "ImGuiSoftwareRaster.h"
#include "TestFsUtil.h"
#include "StreamingDebugView.h"
#include "ShaderBuildHint.h"
#include "EditorApplication.h"   // AppContext
#include "EditorCamera.h"
#include "EditorSelection.h"
#include "EditorTheme.h"
#include "EditorUndo.h"
#include <ContentManager/ContentManager.h>
#include <DebugDraw/DebugDraw.h>
#include <HorizonScene/CellSplit.h>
#include <HorizonScene/CellStreamer.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapeRuntime.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <imgui.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

// ── The profiler's Streaming tab and the editor's cell split (Thema 153, S. 6) ─
// splitOpenScene / mergeOpenScene are the editor half of HE::CellSplit: where
// the files go (beside the scene, project-relative in the manifest), what the
// undo history says, what is left on disk. The tab itself is drawn and, with
// HE_UI_DUMP_DIR set, shot (scripts/he_uishot.py).

namespace fs = std::filesystem;

namespace
{
constexpr int W = 760, H = 900;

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
	}
	~Harness() { ImGui::DestroyContext(); }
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

// A row of 100 m props along +X, `perCell` in each of `cells` squares.
void fillWorld(HorizonWorld& w, int cells, int perCell)
{
	for (int c = 0; c < cells; ++c)
		for (int i = 0; i < perCell; ++i)
		{
			const Entity e = w.createEntity("Prop " + std::to_string(c) + "." + std::to_string(i));
			TransformComponent t;
			t.position = { c * 100.0f + 10.0f + i, 0.0f, 50.0f };
			w.addComponent(e, t);
			w.registry().emplace<MeshComponent>(e);
		}
}

size_t meshCount(HorizonWorld& w) { return w.registry().view<MeshComponent>().size(); }

void frame(AppContext& ctx, he_ui::Image* shot = nullptr)
{
	ImGui::NewFrame();
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
	ImGui::Begin("Performance Profiler", nullptr, ImGuiWindowFlags_NoSavedSettings);
	StreamingDebugView::draw(ctx);
	ImGui::End();
	ImGui::Render();
	if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), W, H);
}

void dump(const he_ui::Image& img, const char* name)
{
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"))
	{
		fs::create_directories(dir);
		CHECK(he_ui::writeBmp(img, (fs::path(dir) / name).string()));
	}
}
} // namespace

TEST_CASE("streaming view: split beside the scene file, one undo step each, merge puts it back")
{
	const fs::path proj = fs::temp_directory_path() / "he_streaming_view_proj";
	he_test::removeAllQuiet(proj);
	fs::create_directories(proj / "Content" / "World.cells");
	// Left over from an earlier split with another grid, and a file that is not a cell.
	{ std::ofstream(proj / "Content" / "World.cells" / "cell_9_9.hescene") << "{}"; }
	{ std::ofstream(proj / "Content" / "World.cells" / "notes.txt") << "mine"; }

	ContentManager cm((proj / "Content").string());
	HorizonWorld   world;
	EditorUndo     undo;
	undo.setWorld(&world);
	fillWorld(world, 3, 4);
	ContextBits bits;
	AppContext ctx = bits.make();
	ctx.world          = &world;
	ctx.undoSys        = &undo;
	ctx.contentManager = &cm;

	HE::CellSplitOptions o;
	o.cellSize = 100.0f;
	std::string message;
	// Never saved: there is nowhere to put the cells yet.
	CHECK_FALSE(StreamingDebugView::splitOpenScene(ctx, o, message));
	CHECK(message.find("Save the scene") != std::string::npos);
	CHECK_FALSE(undo.canUndo());

	bits.scenePath = (proj / "Content" / "World.hescene").string();
	REQUIRE(StreamingDebugView::splitOpenScene(ctx, o, message));
	CHECK(meshCount(world) == 0);
	HE::CellManifest m;
	REQUIRE(HE::CellManifest::parse(world.cellManifestJson(), m));
	CHECK(m.dir == "Content/World.cells");   // project-relative, as the game reads it
	CHECK(m.cells.size() == 3);
	for (int x = 0; x < 3; ++x)
		CHECK(fs::exists(proj / "Content" / "World.cells" / ("cell_" + std::to_string(x) + "_0.hescene")));
	CHECK_FALSE(fs::exists(proj / "Content" / "World.cells" / "cell_9_9.hescene"));   // stale cell gone
	CHECK(fs::exists(proj / "Content" / "World.cells" / "notes.txt"));                // the rest stays
	CHECK(undo.canUndo());
	CHECK(StreamingDebugView::manifestOf(world) != nullptr);

	// The overlay draws the squares and the two rings for a split scene.
	DebugDrawBuffer lines;
	StreamingDebugView::appendCellLines(world, glm::vec3(50.0f, 10.0f, 50.0f), lines);
	CHECK(lines.lines().size() >= 3 * 4 + 2 * 96);

	// A preview anchor besides the camera gets a pair of rings of its own, drawn at its
	// radiusScale, and its cells are judged by the nearest of the two.
	HE::CellAnchor pin;
	pin.position    = { 250.0, 1.7, 50.0 };
	pin.radiusScale = 2.0f;
	DebugDrawBuffer withPin;
	StreamingDebugView::appendCellLines(world, glm::vec3(50.0f, 10.0f, 50.0f), { pin }, withPin);
	CHECK(withPin.lines().size() >= lines.lines().size() + 2 * 96);
	// The tab keeps such anchors for the Scene window; none to begin with.
	CHECK(StreamingDebugView::previewPins().empty());
	StreamingDebugView::previewPins().push_back(pin);

	REQUIRE(StreamingDebugView::mergeOpenScene(ctx, message));
	CHECK(meshCount(world) == 12);
	CHECK(world.cellManifestJson().empty());
	CHECK(StreamingDebugView::manifestOf(world) == nullptr);
	// They were set in the scene as it was split: another manifest, and they are gone.
	CHECK(StreamingDebugView::previewPins().empty());
	DebugDrawBuffer none;
	StreamingDebugView::appendCellLines(world, glm::vec3(0.0f), none);
	CHECK(none.lines().empty());

	// Undo takes back the merge (split again), then the split (whole again).
	REQUIRE(undo.undo());
	CHECK(meshCount(world) == 0);
	CHECK_FALSE(world.cellManifestJson().empty());
	REQUIRE(undo.undo());
	CHECK(meshCount(world) == 12);
	CHECK(world.cellManifestJson().empty());

	// A merge whose cells are gone changes nothing and adds no history.
	REQUIRE(undo.redo());
	he_test::removeQuiet(proj / "Content" / "World.cells" / "cell_1_0.hescene");
	const bool couldRedo = undo.canRedo();
	CHECK_FALSE(StreamingDebugView::mergeOpenScene(ctx, message));
	CHECK(message.find("cell_1_0") != std::string::npos);
	CHECK(meshCount(world) == 0);
	CHECK(undo.canRedo() == couldRedo);

	he_test::removeAllQuiet(proj);
}

TEST_CASE("ui shot: the profiler's Streaming tab, a split scene seen from the editor camera")
{
	Harness h;
	const fs::path proj = fs::temp_directory_path() / "he_streaming_view_shot";
	he_test::removeAllQuiet(proj);
	fs::create_directories(proj / "Content");
	ContentManager cm((proj / "Content").string());
	HorizonWorld   world;
	EditorUndo     undo;
	undo.setWorld(&world);
	fillWorld(world, 6, 5);
	EditorCamera cam;
	ContextBits bits;
	bits.scenePath = (proj / "Content" / "World.hescene").string();
	AppContext ctx = bits.make();
	ctx.world          = &world;
	ctx.undoSys        = &undo;
	ctx.contentManager = &cm;
	ctx.editorCamera   = &cam;

	// Unsplit first: the tab offers the split.
	he_ui::Image before;
	frame(ctx);
	frame(ctx, &before);
	dump(before, "streaming_tab_unsplit.bmp");

	HE::CellSplitOptions o;
	o.cellSize = 100.0f;
	std::string message;
	REQUIRE(StreamingDebugView::splitOpenScene(ctx, o, message));
	he_ui::Image after;
	frame(ctx);
	frame(ctx, &after);
	dump(after, "streaming_tab_split.bmp");
	CHECK(after.valid());
	CHECK(after.width == W);

	he_test::removeAllQuiet(proj);
}

// ── The tile landscape (Thema 348) ───────────────────────────────────────────
// The overlay's squares lie on the tiles' corner heights and are coloured by what
// the store does with each tile; a tile the store dropped since the last look is
// red for a moment, in the overlay and on the tab's map.
namespace
{
bool settleAt(HE::LandscapeRuntime& rt, const glm::dvec3& cam)
{
	for (int i = 0; i < 60000; ++i)
	{
		rt.updateAt(cam, glm::vec3(0.0f), 5.0);
		if (rt.store()->settled()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return false;
}

size_t linesOf(const DebugDrawBuffer& b, const glm::vec3& col)
{
	size_t n = 0;
	for (const DebugLine& l : b.lines()) n += l.color == col;
	return n;
}
} // namespace

TEST_CASE("streaming view: the tile landscape's tiles in the Scene window, with the ones just dropped")
{
	HorizonWorld world;
	DebugDrawBuffer none;
	StreamingDebugView::appendLandscapeTileLines(world, glm::vec3(0.0f), none);
	CHECK(none.lines().empty());   // no landscape, nothing

	HE::ProceduralLandscapeParams p;
	p.tilesX = p.tilesZ = 32;      // 16.4 km: two corners lie well beyond each other's keep radius
	p.octaves = 4;                 // cheap to generate; the shape does not matter here
	auto src = std::make_shared<HE::ProceduralLandscapeSource>(p);
	HE::LandscapeRuntimeConfig cfg;
	cfg.rangeFactor = 3.0f;        // so a short load radius fits (fitsStore): fewer tiles to load at each corner
	cfg.store.loadRadius = 4600.0f;
	HE::LandscapeRuntime rt;
	std::string err;
	REQUIRE_MESSAGE(rt.begin(src, cfg, &err), err);
	world.setLandscapeRuntime(&rt);

	const glm::vec3 kResident(0.25f, 0.85f, 0.35f), kDropped(0.95f, 0.25f, 0.20f);
	const glm::dvec3 a(1000.0, 900.0, 1000.0), b(15000.0, 900.0, 15000.0);
	REQUIRE(settleAt(rt, a));
	DebugDrawBuffer atA;
	StreamingDebugView::appendLandscapeTileLines(world, glm::vec3(a), atA);
	CHECK(linesOf(atA, kResident) >= 4 * rt.store()->residentKeys().size() / 2);   // half the resident tiles at least lie in reach
	CHECK(linesOf(atA, kDropped) == 0);
	// On the ground: the procedural heights stay within the source's range, plus the lift.
	float hMin = 0.0f, hScale = 0.0f;
	REQUIRE(src->heightRange(hMin, hScale));
	for (const DebugLine& l : atA.lines())
	{
		CHECK(l.start.y >= hMin);
		CHECK(l.start.y <= hMin + hScale + 2.5f);
	}

	REQUIRE(settleAt(rt, b));
	DebugDrawBuffer atB, backAtA;
	StreamingDebugView::appendLandscapeTileLines(world, glm::vec3(b), atB);
	CHECK(linesOf(atB, kResident) > 0);
	// The tiles around A left memory: seen from A, they are red now.
	StreamingDebugView::appendLandscapeTileLines(world, glm::vec3(a), backAtA);
	CHECK(linesOf(backAtA, kDropped) >= 4 * 30);
	CHECK(linesOf(backAtA, kResident) == 0);

	// The tab with the camera back over A: the map shows the dropped tiles red, the HLOD line says none are baked.
	{
		Harness h;
		EditorCamera cam;
		cam.setOrientation(glm::vec3(a), glm::vec3(1.0f, -0.3f, 1.0f));
		ContextBits bits;
		AppContext ctx = bits.make();
		ctx.world = &world;
		ctx.editorCamera = &cam;
		he_ui::Image shot;
		frame(ctx);
		frame(ctx, &shot);
		dump(shot, "streaming_tab_landscape.bmp");
		CHECK(shot.valid());
	}
	world.setLandscapeRuntime(nullptr);
}

// ── Shaders compiling in the background (Metal) ─────────────────────────────
// Objects whose material pipeline is still building are not drawn; this card over
// the Scene window is why. Shot for scripts/he_uishot.py, and the contract that it
// says nothing once the last build is in.
TEST_CASE("ui shot: the Compiling shaders hint over the viewport")
{
	Harness h;
	const auto draw = [&](int pending, int total) {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(float(W), 300.0f));
		ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
		const ImVec2 p0 = ImGui::GetCursorScreenPos();
		const ImVec2 p1(p0.x + ImGui::GetContentRegionAvail().x, p0.y + ImGui::GetContentRegionAvail().y);
		ImGui::GetWindowDrawList()->AddRectFilled(p0, p1, IM_COL32(54, 74, 98, 255));   // a sky-ish stand-in for the render
		const size_t before = ImGui::GetWindowDrawList()->VtxBuffer.Size;
		HE::Ed::drawShaderBuildHint(pending, total, p0, p1);
		const bool drew = ImGui::GetWindowDrawList()->VtxBuffer.Size != before;
		ImGui::End();
		ImGui::Render();
		return std::pair{ drew, he_ui::rasterize(ImGui::GetDrawData(), W, 300) };
	};
	const auto building = draw(5, 8);
	CHECK(building.first);
	dump(building.second, "shader_build_hint.bmp");
	CHECK_FALSE(draw(0, 0).first);
	CHECK_FALSE(draw(0, 8).first);
}
