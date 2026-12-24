#pragma once
#include "HorizonScene/Components/FoliageComponent.h"
#include "HorizonScene/LandscapeAtlas.h"
#include "HorizonScene/LandscapeFarWater.h"
#include "HorizonScene/LandscapeFoliage.h"
#include "HorizonScene/LandscapeGi.h"
#include "HorizonScene/LandscapeNavigation.h"
#include "HorizonScene/LandscapePhysics.h"
#include "HorizonScene/LandscapeQuadtree.h"
#include "HorizonScene/LandscapeMeter.h"
#include "HorizonScene/LandscapeRelief.h"
#include "HorizonScene/LandscapeSource.h"
#include "HorizonScene/LandscapeStore.h"
#include "HorizonScene/LandscapeWater.h"

#include <Renderer/LandscapeRenderFrame.h>

#include <array>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

class HorizonWorld;
class PhysicsWorld;

namespace HE
{

class LandscapeEditSource;   // LandscapeEdit.h

// What a world may have for LandscapeStoreConfig::keepAll (LandscapeWorldComponent::streaming off): 32 x 32 tiles, 16 km a side.
// Every resident tile is a layer of the atlas's height and weight arrays, about half a megabyte of GPU memory each (0.5 GB at this cap).
constexpr int kLandscapeKeepAllMaxTiles = 1024;

// ── The world-scale landscape of a running scene (Thema 326, step 2, part A) ──────
// Owns the pieces and runs them in order, once a frame: the camera drives the LandscapeStore (tiles in memory), the
// LandscapeAtlas follows the store (which tile in which GPU layer), and buildFrame() turns the camera's frustum into the
// patch list plus the uploads a renderer has to do first. The application owns one, like CellRuntime, and calls
// update() with the world and buildFrame() with the camera's matrices it has just rendered; the render extractor is not
// involved (so the landscape cannot touch the GI landscape table of TerrainComponents).
//
// Space: the store and the quadtree work in ABSOLUTE world coordinates (double). The frame hands the renderer origin-relative
// float positions: absolute minus the world's floating origin, which stays within a few tens of kilometres of the camera.
struct LandscapeRuntimeConfig
{
	LandscapeStoreConfig store;               // loadRadius, byte budget, ...
	int      atlasWindow = 64;                // tiles per side of the slot table, a power of two
	// The render window: a world with more tiles a side than this is drawn as a window of this many around the camera (131 km for the
	// default tile), which moves with it in steps of atlasWindow tiles. Everything always in memory for the far levels (the coarse
	// world, the far image) is then the window's, not the world's, so the world's size is bounded by its file and not by memory. A
	// multiple of atlasWindow, at least four of them; 0 = always the whole world. A world that fits is drawn exactly as without one.
	int      renderWindowTiles = 256;
	size_t   maxUploadsPerFrame = 8;
	// The coarsest cell a flat node may be drawn with (setReliefLod): larger triangles change the picture near the camera
	// (LandscapeRuntime.cpp, the flat rule).
	float    reliefMaxCellM = 32.0f;
	// A tile farther than this (or than the farthest reader of decoded tiles, whichever is more) from the camera and every
	// physics / navigation anchor keeps its place in the atlas and no decoded copy (LandscapeStore::shedData). 0 = all keep it.
	float    cpuDataRadiusM = 3000.0f;
	float    heightMinM = 0.0f;               // metres of a stored height 0 ...
	float    heightScaleM = 3000.0f;          // ... and of 65535 above it
	// World-UV ground: the albedo array of this texture group (HE::AutoLandscapeGroupId), one tile per `textureMeters`; -1 = flat colours.
	int      textureGroup = -1;
	float    textureMeters = 8.0f;
	// The quadtree's reach (LandscapeQuadtreeConfig): level L is drawn out to rangeFactor * its patch size. A smaller factor needs a
	// smaller loadRadius (fitsStore) and shows the coarse levels sooner; rangeFactor * morphStart has to stay >= sqrt(2) for the seams.
	float    rangeFactor = 6.0f;
	float    morphStart = 0.6f;
	// The flat colour of each of the twelve paint layers until the material graph takes over (LandscapeShaderSource.h).
	std::array<glm::vec4, 12> layerColors = defaultLayerColors();
	static std::array<glm::vec4, 12> defaultLayerColors();
};

// What a renderer needs for one frame. Positions are origin-relative; heights are metres.
struct LandscapeFrame
{
	struct Patch
	{
		int      level = 0;
		uint8_t  quadrants = 15;      // which quarters to draw (LandscapePatchMesh::quadrantFirst/Count)
		bool     coarse = false;      // true: heights from the coarse world grid `gridIndex`, false: from the tile atlas
		int      gridIndex = 0;       // coarse only: LandscapeCoarseWorld::heights[gridIndex]
		int      ix = 0, iz = 0;      // node index at this level; the shader's global corner cell is ix * 64, iz * 64 (uPatch.yz)
		float    x0 = 0.0f, z0 = 0.0f;  // corner of the node, origin-relative
		float    size = 0.0f;         // node edge in metres
		float    morphStart = 0.0f;   // distances (landscapeMorphDistance) between which the odd vertices morph, see LandscapeQuadtree.h
		float    morphEnd = 0.0f;
		bool     skirt = false;       // LandscapePatch::skirt
	};
	bool                              active = false;
	std::vector<Patch>                patches;
	std::vector<LandscapeAtlas::Upload>      uploads;       // tiles to put into the atlas before drawing
	std::vector<LandscapeAtlas::Release>     releases;
	std::vector<LandscapeAtlas::TableUpdate> tableUpdates;  // changed entries of the slot table (in order)
	int                               tableWindow = 0;
	uint16_t                          slotCapacity = 0;
	const LandscapeCoarseWorld*       coarse = nullptr;      // valid as long as the runtime is; upload once (coarseGeneration)
	uint64_t                          coarseGeneration = 0;  // changes when the runtime began again
	// WINDOW coordinates (LandscapeRuntime's render window): the frame's "world" is the window, so `origin`, `cameraAbsolute`, the patches'
	// node indices, `worldMax*` and `tilesX/Z` are all relative to the window's corner tile `windowTile`. For a world that fits the
	// window the corner is (0, 0) and these are the absolute numbers. `uvOrigin` is the floating origin in ABSOLUTE metres: what the
	// world-UV phase of the ground textures is made from, so a window move does not shift them.
	glm::dvec3                        origin{ 0.0 };         // window position = relative + origin
	glm::dvec3                        cameraAbsolute{ 0.0 };
	glm::dvec3                        uvOrigin{ 0.0 };
	LandscapeTileKey                  windowTile{ 0, 0 };
	float                             slabDistance = 0.0f;   // camera to the height slab [minY, maxY]: the vertical term of every morph distance
	float                             worldMaxX = 0.0f, worldMaxZ = 0.0f;   // absolute extent: fragments beyond are discarded
	float                             tileM = 0.0f;
	int                               tilesX = 0, tilesZ = 0;
	float                             heightMinM = 0.0f, heightScaleM = 0.0f;
	int                               tileLevels = 0;
};

class LandscapeRuntime
{
public:
	// Starts on a source (a pack, or a procedural one in tests). Derives the quadtree from the source's geometry and the
	// coarse world's first level, and checks the rules that tie the parts together: the coarse world's raster is the first
	// coarse quadtree level, the store loads far enough for the tile levels (fitsStore) and the slot table is wider than the
	// loaded disc. A broken rule is an error and the runtime stays inactive.
	bool begin(std::shared_ptr<const LandscapeTileSource> source, const LandscapeRuntimeConfig& config, std::string* error = nullptr);
	bool beginFromPack(const std::string& path, const LandscapeRuntimeConfig& config, std::string* error = nullptr);
	void reset();

	// What a pack path naming something other than an absolute file means (LandscapeWorldComponent::pack: "project-relative or absolute").
	// Set once by the owner (EditorApplication, GameApplication) from its ContentManager's project; empty (the default) tries a relative
	// path only against the working directory, as before this existed — what tools and tests that already hand in a resolved path want.
	void setProjectRoot(std::filesystem::path root) { m_projectRoot = std::move(root); }
	bool active() const { return m_store != nullptr; }
	// The source's baked HLOD proxies of the entity cells (LandscapeCellHlod.h), null when it has none; and the camera the last update streamed around.
	const LandscapeHlodTable* hlod() const { return m_source ? m_source->hlod() : nullptr; }
	const glm::dvec3& cameraAbsolute() const { return m_camera; }

	// The scene's tile landscape (the first entity with a LandscapeWorldComponent) drives the runtime: it begins when the
	// component appears or changes its pack, resets when it goes. Then the camera moves the store. Main thread.
	// `cameraOverride`: an absolute position to stream around instead of the scene's first CameraComponent (the editor's own camera, which is not
	// an entity); null = the scene's camera.
	void update(HorizonWorld& world, float dt, double budgetMs = 1.0, const glm::dvec3* cameraOverride = nullptr);
	// The same without a world: the camera's absolute position and velocity, and the world's floating origin (what the ground is built
	// relative to; update(world, ...) passes world.origin()).
	void updateAt(const glm::dvec3& cameraAbsolute, const glm::vec3& velocity, double budgetMs = 1.0, const glm::dvec3& origin = glm::dvec3(0.0));

	// Ground for physics (step 3). With a PhysicsWorld attached every update gives the tiles near the camera, and near the extra
	// anchors, a Jolt height field (LandscapePhysics.h); a null world detaches and takes the ground away. Call update() BEFORE the
	// physics step. Detach (null) before the physics world is destroyed. `anchors`: absolute positions of whatever else needs ground (players, vehicles), set again each frame.
	void setPhysics(PhysicsWorld* physics, const LandscapePhysicsConfig& config = {});
	void setPhysicsAnchors(std::vector<glm::dvec3> anchors) { m_physicsAnchors = std::move(anchors); }
	// PhysicsWorld::setRegionHold's test for a landscape: a body over a tile whose ground is not built yet is held.
	bool groundHolds(const glm::vec3& worldPosition, const glm::dvec3& origin) const;
	const LandscapePhysics& ground() const { return m_ground; }

	// Foliage (step 3b). With a FoliageComponent on the landscape's entity (no TerrainComponent beside it, or the single-landscape system would
	// scatter it too) its layers are scattered per tile around the camera (LandscapeFoliage.h); update(world, ...) keeps them in step with
	// the component. Without a world, setFoliageLayers does the same by hand. The draws are what the renderer extracts (part B).
	void setFoliageLayers(const std::vector<FoliageLayer>& layers);
	const LandscapeFoliage& foliage() const { return m_foliage; }

	// Water (step 3c). A source with a table of bodies (a pack that has one, or a procedural world with a sea) gets a water region of n x n tiles
	// around the camera (LandscapeWater.h): the sheets to draw and the answer to "is there water here". No table, no region.
	std::shared_ptr<const LandscapeWaterRegion> waterRegion() const { return m_water.region(); }
	bool waterSurfaceAt(double x, double z, LandscapeWaterQuery& out) const { return m_water.surfaceAt(x, z, out); }
	const LandscapeWater& water() const { return m_water; }
	const LandscapeFarWater& farWater() const { return m_farWater; }   // the world's flat water beyond that region (LandscapeFarWater.h)
	void foliageDraws(std::vector<LandscapeFoliageDraw>& out) const { m_foliage.draws(out); }

	// GI (step 4). The height clipmap around the camera (LandscapeGi.h), kept in step by update()/updateAt(); RenderExtractor
	// reads it (HorizonWorld::landscapeRuntime()) and turns it into the GI shadow kernel's HE::GiHeightfield. Inactive
	// (LandscapeGiHeightfield::active() == false) until the first window finishes building.
	const LandscapeGiHeightfield& giHeightfield() const { return m_gi.heightfield(); }
	const LandscapeGiHeightfield& giFarHeightfield() const { return m_gi.farHeightfield(); }   // the ground past the clipmap (LandscapeGi.h)
	const LandscapeGiStats&       giStats() const { return m_gi.stats(); }

	// Navigation (step 3). With a config the runtime builds a tiled navmesh around the anchors (LandscapeNavigation.h); null takes it away. Anchors
	// are absolute positions of whatever walks. update(world, ...) uses the scene's nav agents (where they stand and, while they move, where they
	// are going) and puts the mesh into the scene's NavMeshComponent, which is what NavigationSystem reads; updateAt takes `setNavigationAnchors`.
	// A path to a tile that has no mesh yet fails like a path off any navmesh: ask again a moment later.
	void setNavigation(const LandscapeNavConfig* config);
	void setNavigationAnchors(std::vector<glm::dvec3> anchors) { m_navAnchors = std::move(anchors); }
	const LandscapeNavigation* navigation() const { return m_nav.get(); }

	// The frame for the camera that was just rendered with `viewProjRelative` (origin-relative world to clip). `zeroToOne`: the
	// backend's clip depth range. Moves the uploads and table changes collected since the last frame into `out`.
	void buildFrame(const glm::dmat4& viewProjRelative, const glm::dvec3& origin, bool zeroToOne, LandscapeFrame& out);
	// The same for a renderer: patches, and the images packed into bytes (LandscapeRenderFrame.h). Executing it is the renderer's duty, like
	// the frame's; the static images are made once per landscape and shared. Call it from the main thread, once per rendered frame.
	void buildRenderFrame(const glm::dmat4& viewProjRelative, const glm::dvec3& origin, bool zeroToOne, LandscapeRenderFrame& out);
	// buildRenderFrame as the callback IRenderer::SetLandscapeProvider takes; `origin` says what the floating origin is at each call. The runtime
	// (and, for the second form, the world) has to outlive the renderer's use of it.
	LandscapeProvider renderProvider(std::function<glm::dvec3()> origin);
	LandscapeProvider renderProvider(const HorizonWorld& world);

	// An edit (sculpt/paint write-back, Thema 326 step 14) committed these tiles to the source: drop them from the store so the
	// next update() reads them again, which makes the atlas give the slot back on its next sync() and take it up again once the
	// tile is resident. Physics, foliage, navigation and water do not yet react (later steps); the coarse world does not either,
	// since nothing before the edit overlay (step 15) can make it stale. A runtime that is not active ignores this.
	void tileChanged(const std::vector<LandscapeTileKey>& keys);
	// Editing (LandscapeEdit.h). A runtime that is editable, or whose pack has an edits file beside it, runs on an overlay of the pack:
	// edits() is that overlay (null otherwise) and packFile() the pack it belongs to. tilesReplaced puts tiles into the store in place
	// (a stroke in progress), coarseChanged says the overlay's coarse world changed (the far levels are uploaded again).
	void setEditable(bool on) { m_editable = on; }
	// The material the ground is drawn with (LandscapeRenderFrame::materialId). update() sets it every frame from the scene (the
	// landscape entity's MaterialComponent, else the texture group's material); a caller that drives the runtime without a scene
	// (updateAt: tools, tests) sets it here.
	void setMaterialId(const HE::UUID& id) { m_materialId = id; m_materialPath.clear(); }
	const HE::UUID& materialId() const { return m_materialId; }
	const std::string& materialPath() const { return m_materialPath; }
	// The tiles the atlas took up since the last call (streamed in, edited, read again): what a painted picture of the ground (a
	// virtual texture page) under them was made from is stale. A set, so it stays bounded when nobody asks.
	void takeChangedTiles(std::vector<LandscapeTileKey>& out) const { out.assign(m_changedTiles.begin(), m_changedTiles.end()); m_changedTiles.clear(); }
	// The whole world's edge lengths in metres (not the render window's).
	glm::dvec2 worldSizeM() const;
	LandscapeEditSource* edits() const { return m_edits.get(); }
	// The same overlay, kept alive by the caller: a far bake on a worker reads it while the runtime may be reset.
	std::shared_ptr<LandscapeEditSource> editsShared() const { return m_edits; }
	// Counts every change of the far data (coarseChanged): the editor's automatic far bake watches it.
	uint64_t coarseRevision() const { return m_coarseRevision; }
	const std::filesystem::path& packFile() const { return m_packFile; }
	void tilesReplaced(const std::vector<std::pair<LandscapeTileKey, std::shared_ptr<const LandscapeTile>>>& tiles);
	void coarseChanged(const std::vector<LandscapeTileKey>* keys = nullptr);   // `keys`: the tiles whose far data changed (takeChangedTiles names them)
	// What a move of the render window is to the renderer. True: only the far data changed (coarseRevision), the tile atlas and the slot
	// table stay, nothing near the camera is uploaded again. False (the default, safe with any backend): another landscape, the atlas
	// begins again. Set it from IRenderer::Capabilities::landscapeCoarseRevision of the backend that draws this runtime.
	void setWindowKeepsAtlas(bool keeps) { m_windowKeepsAtlas = keeps; }
	// The render window's corner tile and whether the world is larger than the window at all.
	LandscapeTileKey windowTile() const { return m_winTile; }
	// The window's coarse world (its tile (0, 0) is windowTile()): the far levels' heights and weights, always in memory. Null before begin.
	const LandscapeCoarseWorld* windowCoarse() const { return m_winCoarse.get(); }
	bool windowed() const { return m_windowed; }

	const LandscapeStore*  store() const { return m_store.get(); }
	const LandscapeAtlas*  atlas() const { return m_atlas.get(); }
	const LandscapeQuadtreeConfig& quadtree() const { return m_quadtree; }
	const LandscapeRuntimeConfig&  config() const { return m_config; }
	// Flat ground is drawn with coarser patches (LandscapeRelief.h, LandscapeNodeFlat). Off by default: the patches then
	// carry LandscapePatch::skirt, which only a renderer with Capabilities::landscapeSkirts draws, so the owner turns it on
	// for such a renderer. HE_LANDSCAPE_RELIEF_LOD=0 keeps it off (the A/B).
	void setReliefLod(bool on);
	bool reliefLod() const { return m_reliefLod; }
	// The rectangles (absolute min x, min z, max x, max z) whose inside is drawn differently from their outside: the virtual
	// texture tiers of the ground (RvtLandscape names them each tick; index 0 the fine one, 1 the far one; a zero-size
	// rectangle = none). A flat node that crosses the edge of one is split there like any other, so a tier is not lost to a
	// patch that is larger than it: on flat ground the whole world is otherwise ONE patch, which lies in no tier. Const: it is
	// the reader of the world's runtime who knows them.
	void setTierRects(const glm::dvec4& fine, const glm::dvec4& far_) const { m_tierRects[0] = fine; m_tierRects[1] = far_; }
	// What the streaming costs a frame and how late the ground is (LandscapeMeter.h). resetMeter() starts a measurement.
	const LandscapeMeter& meter() const { return m_meter; }
	// Where the landscape's memory is, in a line: the tiles decoded on the CPU, the atlas the renderer holds for them (as
	// allocated: every slot, used or not), the coarse world. Megabytes.
	std::string memoryReport() const;
	void resetMeter() { m_meter.reset(); }
	// How often update() tried to start from a pack (a failing pack counts once, not once a frame).
	int beginAttempts() const { return m_beginAttempts; }

private:
	bool beginWith(std::shared_ptr<const LandscapeTileSource> source, const LandscapeRuntimeConfig& config, std::string* error);

	std::shared_ptr<const LandscapeTileSource> m_source;
	std::filesystem::path          m_projectRoot;
	LandscapeRuntimeConfig         m_config;
	LandscapeQuadtreeConfig        m_quadtree;
	bool                           m_reliefLod = false;
	mutable glm::dvec4             m_tierRects[2] = { glm::dvec4(0.0), glm::dvec4(0.0) };   // setTierRects
	// The relief of the levels above the tiles (updateCoarseRelief).
	struct CoarseRelief
	{
		struct Level { int nx = 0, nz = 0; std::vector<float> error; };   // per node, height steps
		const LandscapeCoarseWorld* of = nullptr;
		uint64_t                    revision = 0;
		std::vector<Level>          levels;   // [i - 1]: the coarse grid i (level tileLevels + 1 + i) against grid 0
	};
	std::shared_ptr<const CoarseRelief>              m_coarseRelief;      // of the coarse window drawn now, else null
	std::future<std::shared_ptr<const CoarseRelief>> m_coarseReliefJob;
	std::vector<std::vector<uint16_t>>               m_roughCount;        // [level - tileLevels - 1][node]: rough tiles in memory under it
	std::vector<int>                                 m_roughNx;
	bool                                             m_roughDirty = true;
	LandscapeTileKey                                 m_roughWin{ 0, 0 };
	void  updateCoarseRelief();
	float reliefToleranceSteps() const;
	LandscapeMeter                 m_meter;
	float                          m_frameSelectMs = 0.0f, m_framePackMs = 0.0f, m_frameStarvedPct = -1.0f;   // since the last update()
	int                            m_frameSelections = 0, m_frameUploads = 0;
	std::unique_ptr<LandscapeStore> m_store;
	std::unique_ptr<LandscapeAtlas> m_atlas;
	glm::dvec3 m_camera{ 0.0 };
	glm::dvec3 m_lastCamera{ 0.0 };
	bool       m_haveCamera = false;
	bool       m_hasLastCamera = false;
	uint64_t   m_generation = 0;
	uint64_t   m_coarseRevision = 0;
	void       placeWindow();
	bool       m_windowed = false;                         // the world has more tiles a side than the render window
	bool       m_windowKeepsAtlas = false;
	bool       m_failedKeepAll = false;                    // the streaming switch at the failed try (m_failedPack)
	LandscapeTileKey m_winTile{ 0, 0 };                    // the window's corner; m_quadtree's world is the window
	std::shared_ptr<const LandscapeCoarseWorld> m_winCoarse;
	bool       m_editable = false;
	std::shared_ptr<LandscapeEditSource> m_edits;   // m_source, when it is an overlay
	std::filesystem::path m_packFile;
	std::shared_ptr<const LandscapeRenderStatic> m_renderStatic;   // for m_generation
	std::string m_pack;
	std::string m_failedPack;   // a pack that could not start: not tried again until the component names another
	std::filesystem::path m_failedProjectRoot;   // m_projectRoot at that failed try: a changed root is also a new try
	int         m_beginAttempts = 0;
	PhysicsWorld*                            m_physics = nullptr;
	LandscapePhysics                         m_ground;
	LandscapeFoliage                         m_foliage;
	LandscapeWater                           m_water;
	LandscapeFarWater                        m_farWater;
	LandscapeGi                              m_gi;
	std::unique_ptr<LandscapeNavigation>     m_nav;
	std::vector<glm::dvec3>                  m_navAnchors;
	uint64_t                                 m_foliageKey = 0;   // of the layer settings last given to m_foliage; 0 = none
	std::vector<glm::dvec3>                  m_physicsAnchors;
	HE::UUID                                 m_materialId{};                    // the ground's material this frame (update())
	std::string                              m_materialPath;                    // its asset path when it is the texture group's
	uint32_t                                 m_landscapeEntity = 0xFFFFFFFEu;   // PhysicsWorld::kGroundOwner until a component names the entity
	mutable std::unordered_set<LandscapeTileKey, LandscapeTileKeyHash> m_changedTiles;   // takeChangedTiles
	// What each tile in the atlas would lose at a coarser level (LandscapeRelief.h), made when the tile is uploaded.
	std::unordered_map<LandscapeTileKey, LandscapeTileRelief, LandscapeTileKeyHash> m_relief;
	std::vector<LandscapeAtlas::Upload>      m_pendingUploads;
	std::vector<LandscapeAtlas::Release>     m_pendingReleases;
	std::vector<LandscapeAtlas::TableUpdate> m_pendingTable;
};

} // namespace HE
