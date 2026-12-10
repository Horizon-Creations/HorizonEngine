#pragma once
#include <HorizonScene/HorizonWorld.h>   // Entity
#include <HorizonScene/LandscapeEdit.h>  // LandscapeTileChange, LandscapeWaterTable
#include <HorizonScene/LandscapeTile.h>  // LandscapeGeometry
#include <HorizonScene/WaterBrush.h>     // kDefaultBedSlope
#include <functional>
#include <string>

struct AppContext;
class  EditorUndo;
struct TerrainComponent;
struct ImVec2;
class  RenderWorld;
namespace HE { class LandscapeRuntime; }
namespace HE::Ed { struct McpTileGround; }

// ── The Details panel's "Tile Landscape" section (Thema 326, step 6) ───────────────────────────────────────
// What the editor offers for a world-scale landscape (LandscapeWorldComponent): the component's own settings, and the three ways to make
// the pack file it streams from (HE::LandscapePackBuild): a procedural world, the scene's Terrain migrated into tiles, and an import of
// 16-bit height maps (one picture, or a World Machine / Gaea tile set). A build runs on its own thread for as long as it takes (a 100 km
// world is minutes), shows a progress bar and can be cancelled; when it ends the component points at the new pack and the runtime starts
// again from it.
//
// Sculpting and painting by hand: "Edit Tiles" arms a brush in the Scene viewport that works on the tiles under it and writes them back
// (HE::LandscapeEditSession); the edits are a file beside the pack and are baked into the shipped pack by the export.
// Not here: the water of a migrated terrain (see LandscapePackBuild.h), and the Landscape mode's other tools (foliage, water, mountain).
namespace LandscapeWorldTools
{
	// Once a frame, from the editor's main loop (next to the landscape runtime's update): takes in a build that finished, points the
	// component at the pack and makes the runtime open it again. Needs no ImGui; safe to call with no build running.
	void pump(HorizonWorld& world);

	// ── Converting a scene off the single landscape (topic 355, step 9; HE::planSceneLandscapeMigration) ──
	// The open scene's Terrain becomes a tile world: a copy of the scene file is kept beside it (<scene>.before-tiles.hescene), the
	// pack is written on a worker to <project>/Content/Landscape/<scene>.hlp, then the scene moves so the landscape starts at (0, 0),
	// the editor camera with it, the entity gets its LandscapeWorldComponent and the scene is saved. "" = started, else why not.
	std::string startConvertScene(AppContext& ctx);
	bool        convertRunning();
	// Once a frame with the editor's context: finishes a conversion, and converts a scene that still has the single landscape as
	// soon as it is open (once a scene; one that cannot be converted says why): nothing draws that landscape any more.
	void pumpConvert(AppContext& ctx);

	// The section's body for an entity that has a LandscapeWorldComponent. Drawn by InspectorPanel.
	// `afterEdit` is called right after each widget that edits the component (the Details panel's undo tracking hangs on the last item).
	void drawSection(AppContext& ctx, Entity entity, const std::function<void()>& afterEdit = {});

	// ── What the section's buttons do, without the widgets (the UI test and scripts drive these) ──
	struct GenerateSettings
	{
		int   tilesX = 8, tilesZ = 8;   // 512 m tiles: 196 x 196 is 100 km
		int   seed = 1337;
		int   octaves = 12;
		float heightRangeM = 3000.0f;
	};
	struct ImportSettings
	{
		float metersPerPixel = 2.0f;
		float heightMinM = 0.0f;
		float heightRangeM = 3000.0f;
		bool  flipFileRows = false;
		bool  paintFromShape = true;
	};
	// Each starts a build into `outPath` for `target` (an entity with a LandscapeWorldComponent) and returns "" or why it could not start
	// (another build is running, nothing to migrate, an empty path ...). The result arrives through pump().
	// `geometry`: the tile size and vertex spacing the pack is written with (HE::landscapeGeometryFor; the default tile is 512 m at 2 m).
	// A migration takes them from the terrain (HE::landscapeGeometryForTerrain).
	std::string startGenerate(HorizonWorld& world, Entity target, const std::string& outPath, const GenerateSettings& s,
	                          const HE::LandscapeGeometry& geometry = {});
	std::string startMigrate(HorizonWorld& world, Entity target, const std::string& outPath);
	std::string startImport(HorizonWorld& world, Entity target, const std::string& outPath, const std::string& fileOrFolder, const ImportSettings& s,
	                        const HE::LandscapeGeometry& geometry = {});
	bool        buildRunning();
	void        cancelBuild();
	// The last build's one-line outcome ("" before any), and whether it failed.
	const std::string& lastStatus();
	bool        lastStatusIsError();
	// The Terrain a migration would take: `near` if it has one, else the first in the scene; entt::null for none.
	Entity      migrationSource(HorizonWorld& world, Entity nearEntity);
	// Forgets the section's remembered state (tests; a project switch).
	void        resetState();

	// ── Sculpt and paint on the tiles (HE::LandscapeEditSession) ──
	// The runtime the brush edits: the editor's own, handed in once (the world only holds it const). Null takes it away.
	void        setRuntime(HE::LandscapeRuntime* runtime);
	// Play-in-editor runs: nothing may write the tiles then (a lake following its spline, a lake action), because the edits
	// are the pack's and stopping play does not take them back. Set every frame before pump().
	void        setPlaying(bool playing);
	// Drawn inside the Scene viewport next to TerrainTools::sculptInViewport: the brush cursor on the tile landscape and the stroke under the
	// left button, while "Edit Tiles" is on in the section. A stroke is one undo step of the section's own Undo Stroke / Redo Stroke.
	void        brushInViewport(AppContext& ctx, const RenderWorld& sceneSnapshot, const ImVec2& rectMin, const ImVec2& rectMax,
	                            bool navigating, bool viewportHovered, float dt);
	// Writes the edits beside the pack ("<pack>.edits"); "" or why it failed. Called by the section's button and when the scene is saved.
	std::string saveEdits();
	// A native file dialog for a stamp's heightmap file (16-bit PNG / PGM / .r16 ...). The chosen path goes into `entity`'s
	// LandscapeStampComponent, or with a null entity into the Stamp tool's field; taken up by pump().
	void browseStampFile(AppContext& ctx, Entity entity);
	// The heightmap file the Stamp tool's next stamp gets, set from outside the section (the Stamp Heightmap window).
	void setStampToolFile(const std::string& path);
	// One stroke of the Water tool at an absolute place, without a viewport: a lake `radius` wide, 4 m above the ground there, with a
	// bed dug under it. What the headless dump paints (HE_DUMP_TILEWATER); false when no editing region holds it.
	bool paintLake(double absX, double absZ, float radius);
	// True while there are edits no file holds yet.
	bool        editsUnsaved();

	// ── The Landscape mode on a tile world (topic 355, step 8) ──
	// A scene with a LandscapeWorldComponent: the mode's panel is drawn by drawModeTab (TerrainTools::renderPanel draws the tab strip:
	// 0 Sculpt, 1 Paint, 2 Foliage, 3 Water, 4 Setup) and the tab arms the brush; there is no separate switch.
	// The Landscape mode's Create form: `target` (an entity with a LandscapeWorldComponent) gets a pack made from `shape`, the
	// landscape the form describes (size, resolution, heights from noise or a heightmap), with its south-west corner at (0, 0).
	// The pack is written on the build thread into the project's Content/Landscape; pump() gives it to the component. "" or why not.
	std::string startCreate(AppContext& ctx, Entity target, const TerrainComponent& shape);
	bool        hasTileWorld(HorizonWorld& world);
	void        drawModeTab(AppContext& ctx, int tab);
	// A job over every tile of the open pack: the pack is written again with the edits and `change` in it and opened again.
	// "" or why it did not start. While it runs (buildRunning) the brushes wait.
	// `done` runs on the main thread once the pack is written (not after a failed or cancelled job): the scene's side of the change.
	std::string startPackJob(HorizonWorld& world, const char* label, HE::LandscapeTileChange change, const HE::LandscapeWaterTable* table,
	                         std::function<void(HorizonWorld&)> done = {});
	// The tile world's water table as a stand-in terrain (bodies and field settings, no cells) for the single landscape's water
	// panels, and what they changed back into the table as one step. False without an open pack.
	bool        waterStandIn(TerrainComponent& tc);
	void        waterStandInDone(const TerrainComponent& tc);
	// The mode's current brush (drawModeTab's own numbering, Mountain is 7): drawModeTab sets it from its tab's picker; a
	// headless witness or a test that drives brushInViewport directly without the picker sets it here instead.
	void        setTool(int tool);
	// The brush's settings as the mode's tabs show them. drawModeTab edits them; a test or a headless witness that drives
	// brushInViewport without the panel sets them here.
	struct Brush
	{
		float radius = 40.0f, falloff = 20.0f, strength = 0.5f;
		int   layer = 0;
		int   group = 0;                                           // Paint on a world with mixed texture groups: the group painted
		int   foliageLayer = -1;                                   // Foliage: the layer whose own mask is painted; -1 = the mask of all layers
		float foliageTarget = 0.0f;                                // Foliage: the density the brush pulls toward (0 thins out); Ctrl grows back to 1
		float mountainHeight = 120.0f;
		int   mountainSeed = 1;
		int   mountainShape = 0;                                   // 0 Circle (centre out to the rim), 1 Rectangle (corner to corner)
		float mountainRidges = 0.6f, mountainErosion = 0.4f;       // TerrainGenerate::Params: the realistic relief, on here by default
		int   mountainTerraces = 0, mountainPaths = 0;
		float mountainPathWidth = 4.0f;
		bool  mountainSplines = true;                              // a spline entity per path
		bool  waterErase = false;                                  // Water: the stroke erases (Ctrl turns it around)
		bool  waterLevelFromGround = true;                         // the level is the ground under the stroke's first point plus the offset
		float waterLevel = 0.0f;                                   // else this height, absolute metres
		float waterLevelOffset = 0.3f;
		bool  waterDig = false;
		float waterDepth = 2.0f;
		float waterBedSlope = HE::water::kDefaultBedSlope;
		float waterBedRoughness = 0.0f;
		bool  waterCloseBed = false;                               // erasing gives the dug ground back
		bool  waterFollowSlope = false;                            // a stroke on dry ground paints a stream (WB::Params::followSlope)
		bool  waterFlowFromSlope = false;                          // the painted body's current comes from the ground (autoFlow)
		bool  waterPebbles = false;                                // also paint the material's Water layer (river-bed pebbles, Thema 329)
	};
	Brush&      brush();
	// The edit session's place in its strokes, kept with every entry of the editor's undo history (EditorUndo::setExternalState), so a
	// stroke is one step of that history.
	uint64_t    editPosition();
	void        moveEditTo(uint64_t position);
	// What the MCP terrain tools need to read and edit the tile world (McpToolHooks.h): the edit session's region, one step of
	// the editor's undo history around an edit, and the ground's height. `undo` (null: no history) must outlive the tools.
	HE::Ed::McpTileGround mcpTileGround(EditorUndo* undo, std::function<bool()> isPlaying);
}
