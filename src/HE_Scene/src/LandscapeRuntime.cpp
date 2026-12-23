#include "HorizonScene/LandscapeRuntime.h"
#include "HorizonScene/LandscapeEdit.h"

#include <atomic>

#include "HorizonScene/LandscapeGpuLayout.h"
#include <Diagnostics/Profiler.h>
#include "HorizonScene/LandscapePatchMesh.h"

#include "HorizonScene/Components/CameraComponent.h"
#include "HorizonScene/Components/FoliageComponent.h"
#include "HorizonScene/Components/LandscapeWorldComponent.h"
#include "HorizonScene/Components/MaterialComponent.h"
#include "HorizonScene/Components/NavAgentComponent.h"
#include "HorizonScene/Components/NavMeshComponent.h"
#include "HorizonScene/Components/TransformComponent.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/LandscapeExport.h"
#include "HorizonScene/PhysicsWorld.h"
#include "HorizonScene/TransformHierarchy.h"

#include <Diagnostics/Log.h>
#include <JobSystem/JobSystem.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>

#include <algorithm>
#include <cmath>

namespace HE
{
static_assert(PhysicsWorld::kGroundOwner == 0xFFFFFFFEu, "LandscapeRuntime's default ground owner is PhysicsWorld::kGroundOwner");
namespace
{
// A key over what a layer's scatter depends on (not the runtime state, not the mask, which a tile landscape ignores): nothing else
// watches the landscape's layer settings, so the runtime does.
uint64_t foliageKey(const std::vector<FoliageLayer>& layers, bool visible)
{
	uint64_t h = 1469598103934665603ull;
	const auto mix = [&h](const void* d, size_t n) {
		const uint8_t* p = static_cast<const uint8_t*>(d);
		for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
	};
	mix(&visible, sizeof(visible));
	const size_t n = layers.size();
	mix(&n, sizeof(n));
	for (const FoliageLayer& l : layers)
	{
		mix(&l.visible, sizeof(l.visible));
		mix(&l.meshAssetId, sizeof(l.meshAssetId));
		mix(&l.materialAssetId, sizeof(l.materialAssetId));
		mix(&l.density, sizeof(l.density));
		mix(&l.seed, sizeof(l.seed));
		mix(&l.maskId, sizeof(l.maskId));   // which of the tiles' masks is this layer's
		mix(&l.minScale, sizeof(l.minScale));
		mix(&l.maxScale, sizeof(l.maxScale));
		mix(&l.drawDistance, sizeof(l.drawDistance));
		mix(&l.bucketSize, sizeof(l.bucketSize));
		mix(&l.slopeMin, sizeof(l.slopeMin));
		mix(&l.slopeMax, sizeof(l.slopeMax));
		mix(&l.heightMin, sizeof(l.heightMin));
		mix(&l.heightMax, sizeof(l.heightMax));
		mix(&l.weightLayer, sizeof(l.weightLayer));
		const size_t lods = l.lods.size();
		mix(&lods, sizeof(lods));
		for (const FoliageLod& lod : l.lods) { mix(&lod.meshAssetId, sizeof(lod.meshAssetId)); mix(&lod.materialAssetId, sizeof(lod.materialAssetId)); mix(&lod.distance, sizeof(lod.distance)); mix(&lod.density, sizeof(lod.density)); }
	}
	return h | 1;   // never 0
}

// One counter for the process, not one a runtime: a renderer keeps its images while the generation is the one it built them for, and
// two runtimes that both said "1" (the editor's world and a play world, a tool's second scene) would be one landscape to it.
std::atomic<uint64_t> g_generation{ 0 };

bool fail(std::string* error, const std::string& why)
{
	if (error) *error = why;
	return false;
}
} // namespace

void LandscapeRuntime::setReliefLod(bool on)
{
	static const bool allowed = [] { const char* e = std::getenv("HE_LANDSCAPE_RELIEF_LOD"); return !(e && *e == '0'); }();
	m_reliefLod = on && allowed;
}

std::string LandscapeRuntime::memoryReport() const
{
	if (!active()) return "no landscape";
	const double mb = 1.0 / (1024.0 * 1024.0);
	const LandscapeStoreStats st = m_store->stats();
	const LandscapeTileImageLayout tl = LandscapeTileImageLayout::forGeometry(m_source->geometry());
	const double slot = double(tl.heightW) * tl.heightH * 2.0 + double(tl.weightPages) * tl.weightW * tl.weightH * 4.0;
	size_t reliefBytes = 0;
	for (const auto& kv : m_relief)
		for (const auto& lv : kv.second.levels) reliefBytes += lv.size() * sizeof(float);
	char b[320];
	std::snprintf(b, sizeof(b), "tiles on the CPU %.0f MB (%zu resident, budget %.0f MB, a tile %.0f KB); atlas on the GPU %.0f MB allocated for %zu slots "
	              "(%.0f KB a slot, %zu in use = %.0f MB); coarse world %.1f MB; relief %.2f MB",
	              double(st.residentBytes) * mb, st.resident, double(m_config.store.byteBudget) * mb, st.resident ? double(st.residentBytes) / double(st.resident) / 1024.0 : 0.0,
	              slot * double(m_atlas->capacity()) * mb, m_atlas->capacity(), slot / 1024.0, m_atlas->stats().used, slot * double(m_atlas->stats().used) * mb,
	              m_winCoarse ? double(m_winCoarse->bytes()) * mb : 0.0, double(reliefBytes) * mb);
	return b;
}

// One stored height step (a slope in whole steps is that far from its coarse lattice), and no less than 2 cm.
float LandscapeRuntime::reliefToleranceSteps() const
{
	return std::max(1.0f, 0.02f * 65535.0f / std::max(m_quadtree.maxY - m_quadtree.minY, 1e-3f)) + 0.01f;
}

// The levels above the tiles (LandscapeRelief.h): what each of their nodes loses against the coarse world's finest grid, made
// on a worker whenever that grid is another one (a new window, an edit), and how many tiles in memory under each node have
// relief below that grid. A node there is flat when it loses at most half the tolerance against the finest grid and no tile
// under it loses more than the other half against its own samples: together at most the tolerance against the ground itself.
// Until the worker is done no such node is flat, and the selection is the distance's: the two differ by the tolerance at most.
void LandscapeRuntime::updateCoarseRelief()
{
	const int K = m_quadtree.tileLevels + 1;   // the level of the coarse world's finest grid
	if (m_coarseReliefJob.valid() && m_coarseReliefJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		m_coarseRelief = m_coarseReliefJob.get();
	const bool current = m_coarseRelief && m_coarseRelief->of == m_winCoarse.get() && m_coarseRelief->revision == m_coarseRevision;
	if (!current)
	{
		m_coarseRelief.reset();
		if (!m_coarseReliefJob.valid() && m_winCoarse && !m_winCoarse->heights.empty())
		{
			// On the engine's pool, not a thread of its own; the packaged task keeps the result in a future reset() can wait for.
			auto job = std::make_shared<std::packaged_task<std::shared_ptr<const CoarseRelief>()>>(
				[coarse = m_winCoarse, revision = m_coarseRevision, cells = m_quadtree.patchCells, top = m_quadtree.topLevel(), K] {
					auto r = std::make_shared<CoarseRelief>();
					r->of = coarse.get();
					r->revision = revision;
					const LandscapeGrid16& g = coarse->heights[0];
					for (int i = 1; K + i <= top; ++i)
					{
						CoarseRelief::Level lv;
						lv.error = landscapeLatticeRelief(g.v.data(), g.w, g.h, 1 << i, cells << i, lv.nx, lv.nz);
						r->levels.push_back(std::move(lv));
					}
					return std::shared_ptr<const CoarseRelief>(std::move(r));
				});
			m_coarseReliefJob = job->get_future();
			globalPool().post([job] { (*job)(); }, "LandscapeCoarseRelief");
		}
	}
	if (!m_roughDirty && m_roughWin == m_winTile && !m_roughCount.empty()) return;
	// Tiles in memory that are rough below the finest coarse grid, counted per node of every level from that grid's up.
	const int hCells = m_source->geometry().hCells, levels = std::max(m_quadtree.topLevel() - K + 1, 1);
	const float tol = reliefToleranceSteps() * 0.5f;
	m_roughCount.assign(static_cast<size_t>(levels), {});
	m_roughNx.assign(static_cast<size_t>(levels), 0);
	for (int i = 0; i < levels; ++i)
	{
		const int nodeTiles = std::max((m_quadtree.patchCells << (K + i)) / hCells, 1);
		const int nx = (m_quadtree.tilesX + nodeTiles - 1) / nodeTiles, nz = (m_quadtree.tilesZ + nodeTiles - 1) / nodeTiles;
		m_roughNx[static_cast<size_t>(i)] = nx;
		m_roughCount[static_cast<size_t>(i)].assign(static_cast<size_t>(nx) * static_cast<size_t>(nz), 0);
	}
	for (const auto& [key, relief] : m_relief)
	{
		if (relief.has(K) && relief.at(K, 0, 0, hCells) <= tol) continue;   // (unknown at that level counts as rough)
		const int tx = key.x - m_winTile.x, tz = key.z - m_winTile.z;
		if (tx < 0 || tz < 0 || tx >= m_quadtree.tilesX || tz >= m_quadtree.tilesZ) continue;
		for (int i = 0; i < levels; ++i)
		{
			const int nodeTiles = std::max((m_quadtree.patchCells << (K + i)) / hCells, 1);
			++m_roughCount[static_cast<size_t>(i)][static_cast<size_t>(tz / nodeTiles) * static_cast<size_t>(m_roughNx[static_cast<size_t>(i)]) + static_cast<size_t>(tx / nodeTiles)];
		}
	}
	m_roughDirty = false;
	m_roughWin = m_winTile;
}

bool LandscapeRuntime::begin(std::shared_ptr<const LandscapeTileSource> source, const LandscapeRuntimeConfig& config, std::string* error)
{
	reset();
	if (!beginWith(std::move(source), config, error))
	{
		reset();
		return false;
	}
	return true;
}

bool LandscapeRuntime::beginFromPack(const std::string& path, const LandscapeRuntimeConfig& config, std::string* error)
{
	std::string err;
	// `path` is what the component names (LandscapeWorldComponent::pack): project-relative or absolute. findLandscapePack resolves it
	// against m_projectRoot; a path it cannot find (no project root set, or none of the three tries is a file) is opened exactly as
	// written, so a tool or test that already hands in a resolved/CWD-relative path keeps working.
	const std::filesystem::path resolved = findLandscapePack(path, m_projectRoot);
	const std::filesystem::path packFile = resolved.empty() ? std::filesystem::path(path) : resolved;
	auto pack = LandscapePackSource::open(packFile.string(), &err);
	if (!pack) return (reset(), fail(error, "landscape pack '" + path + "': " + err));
	// Edits live in a file beside the pack (LandscapeEdit.h): whoever opens the pack shows them. An editable runtime gets the overlay
	// even without one, so the first dab has somewhere to go.
	std::shared_ptr<const LandscapeTileSource> source = pack;
	const std::filesystem::path editsFile = landscapeEditsFile(packFile);
	std::error_code ec;
	if (m_editable || std::filesystem::is_regular_file(editsFile, ec))
	{
		const uint64_t world = pack->identity();
		auto overlay = std::make_shared<LandscapeEditSource>(std::move(pack));
		overlay->setWorldId(world);   // an edits file left over from another build of this path is not this world's
		overlay->loadFile(editsFile);
		source = std::move(overlay);
	}
	const bool ok = begin(std::move(source), config, error);
	if (ok) { m_pack = path; m_packFile = packFile; }
	return ok;
}

bool LandscapeRuntime::beginWith(std::shared_ptr<const LandscapeTileSource> source, const LandscapeRuntimeConfig& configIn, std::string* error)
{
	if (!source) return fail(error, "no tile source");
	// What the shaders have room for (LandscapeShaderSource.h): eight tile mips, twelve weight channels in three pages.
	const LandscapeGeometry& geo = source->geometry();
	if (geo.channels > 12) return fail(error, "the tile has " + std::to_string(geo.channels) + " weight channels: the shader holds 12 (three pages)");
	// The render window (see the header): the first tiles until an update says where the camera is. A world that fits is its own window.
	const int W = configIn.renderWindowTiles;
	if (W != 0 && (W < 4 * configIn.atlasWindow || W % configIn.atlasWindow != 0))
		return fail(error, "renderWindowTiles has to be 0 or a multiple of atlasWindow, at least four of them");
	const bool windowed = W > 0 && (source->tilesX() > W || source->tilesZ() > W);
	const int winX = windowed ? std::min(source->tilesX(), W) : source->tilesX(), winZ = windowed ? std::min(source->tilesZ(), W) : source->tilesZ();
	const std::shared_ptr<const LandscapeCoarseWorld> winCoarse = source->coarseWindow({ 0, 0 }, winX, winZ);
	const LandscapeCoarseWorld* coarse = winCoarse.get();
	if (!coarse || !coarse->valid()) return fail(error, "the tile source has no coarse world (a version 1 pack): the far levels have no data");
	if (coarse->heights.size() > 16) return fail(error, "the coarse world has " + std::to_string(coarse->heights.size()) + " grids: the shader holds 16");
	const LandscapeGeometry& g = source->geometry();

	// The pack says what its heights mean; the config's numbers are for a source that does not.
	LandscapeRuntimeConfig config = configIn;
	{
		float mn = 0.0f, sc = 0.0f;
		if (source->heightRange(mn, sc)) { config.heightMinM = mn; config.heightScaleM = sc; }
	}
	LandscapeQuadtreeConfig q = LandscapeQuadtreeConfig::fromGeometry(g, winX, winZ);   // the quadtree's world is the window
	// The tile levels are exactly those below the coarse world's raster: one number, taken from the pack.
	q.tileLevels = coarse->heightLevel - 1;
	if (q.tileLevels < 0) return fail(error, "the coarse world starts at tile level 0: no tile level would be drawn");
	// What the shaders have room for (uHeightRect[8]): the levels read from a tile, which are those below the coarse raster. A tile's
	// last mip IS that raster and is never read from the tile, so a 0.5 m tile (nine mips, 0.5 .. 128 m) fits and 0.25 m does not.
	if (q.tileLevels + 1 > 8)
		return fail(error, "the tile has " + std::to_string(q.tileLevels + 1) + " height mips below the coarse raster: the shader holds 8 (0.5 m between vertices is the finest)");
	// HE_LANDSCAPE_RANGE_FACTOR: the measurement's switch for the geometry's density (level L reaches rangeFactor * its patch size;
	// 6 is the default). morphStart follows so that the seam rule below holds.
	if (const char* e = std::getenv("HE_LANDSCAPE_RANGE_FACTOR"); e && *e)
	{
		config.rangeFactor = std::clamp(static_cast<float>(std::atof(e)), 1.5f, 12.0f);
		config.morphStart = std::max(config.morphStart, 1.45f / config.rangeFactor);
	}
	q.rangeFactor = config.rangeFactor;
	q.morphStart = config.morphStart;
	if (q.rangeFactor * q.morphStart < 1.4143f) return fail(error, "rangeFactor * morphStart is below sqrt(2): the morph would leave cracks between levels");
	q.minY = config.heightMinM;
	q.maxY = config.heightMinM + config.heightScaleM;
	if (std::abs(q.cellSize(q.tileLevels + 1) - coarse->cellM(0)) > 1e-3f * coarse->cellM(0))
		return fail(error, "the coarse world's raster does not equal the first coarse quadtree level's cell size");
	int needWindow = 2 * static_cast<int>(std::ceil(config.store.loadRadius * config.store.keepFactor / g.tileM)) + 2;
	// The loaded disc never spans more tiles than the world has, and small tiles make it many: the slot table grows to hold it (a
	// power of two; 256 a side is 65 536 entries) instead of refusing a 128 m world for a radius that fitted a 512 m one. A windowed
	// world keeps its table: its render window is counted in atlas windows.
	needWindow = std::min(needWindow, std::max(source->tilesX(), source->tilesZ()));
	if (!windowed)
		while (config.atlasWindow < needWindow && config.atlasWindow < 256) config.atlasWindow *= 2;
	if (config.store.keepAll)
	{
		// No streaming: every tile is resident, so every tile is a layer of the atlas's GPU arrays and an entry of the slot table.
		const size_t tiles = static_cast<size_t>(source->tilesX()) * static_cast<size_t>(source->tilesZ());
		if (tiles > static_cast<size_t>(kLandscapeKeepAllMaxTiles))
			return fail(error, "the world has " + std::to_string(tiles) + " tiles: without streaming at most " + std::to_string(kLandscapeKeepAllMaxTiles)
			                       + " can be kept (each is a layer of the GPU atlas). Switch streaming on for this world");
		config.store.loadRadius = std::max(config.store.loadRadius, static_cast<float>(q.minLoadRadius()));
		needWindow = std::max(source->tilesX(), source->tilesZ());
		while (config.atlasWindow < needWindow) config.atlasWindow *= 2;   // a power of two the whole world fits: every tile its own entry
	}
	if (!q.fitsStore(config.store.loadRadius))
		return fail(error, "loadRadius " + std::to_string(config.store.loadRadius) + " m is below the " + std::to_string(q.minLoadRadius()) +
		                       " m the fine levels need");
	if (config.atlasWindow < needWindow)
		return fail(error, "atlasWindow " + std::to_string(config.atlasWindow) + " is below the " + std::to_string(needWindow) + " tiles the loaded disc spans");

	m_source = std::move(source);
	// An overlay handed in directly (a tool, a test) is edited like one made from a pack. The source is const to everyone who reads it;
	// editing is the one writer, on the main thread.
	m_edits = std::const_pointer_cast<LandscapeEditSource>(std::dynamic_pointer_cast<const LandscapeEditSource>(m_source));
	m_config = config;
	m_quadtree = q;
	m_windowed = windowed;
	m_winTile = { 0, 0 };
	m_winCoarse = winCoarse;
	// The load job measures each tile's relief (LandscapeRelief.h): the tile levels, and the coarse world's finest grid (the
	// next level, the tile's own samples at that stride) for the levels above them.
	config.store.reliefLevels = q.tileLevels + 1;
	config.store.reliefPatchCells = q.patchCells;
	config.store.packForGpu = true;             // and puts it into the atlas layout (LandscapeTile::packed)
	m_store = std::make_unique<LandscapeStore>(m_source, config.store);
	m_atlas = std::make_unique<LandscapeAtlas>(m_store->stats().maxTiles, config.atlasWindow);
	m_generation = ++g_generation;
	m_renderStatic.reset();
	return true;
}

// Keeps the render window around the camera. It moves in steps of the slot table's size (so a tile's table entry is the same in window
// coordinates as in the world's) and only when the camera has left the middle band, so a walk back and forth does not move it twice.
void LandscapeRuntime::placeWindow()
{
	if (!m_windowed) return;
	const int W = m_config.renderWindowTiles, D = m_config.atlasWindow;
	const int worldX = m_source->tilesX(), worldZ = m_source->tilesZ();
	const double tileM = m_quadtree.tileM;
	const auto place = [&](double cam, int current, int world) {
		if (world <= W) return 0;
		const int camTile = static_cast<int>(std::floor(cam / tileM));
		const int inWindow = camTile - current;
		if (inWindow >= W / 2 - D && inWindow < W / 2 + D) return current;   // still in the middle band
		const int want = static_cast<int>(std::floor((camTile - W / 2) / static_cast<double>(D) + 0.5)) * D;
		const int last = ((world - W + D - 1) / D) * D;                       // the last origin that still reaches the world's end
		return std::clamp(want, 0, last);
	};
	const LandscapeTileKey want{ place(m_camera.x, m_winTile.x, worldX), place(m_camera.z, m_winTile.z, worldZ) };
	if (want == m_winTile) return;
	const int winX = std::min(W, worldX - want.x), winZ = std::min(W, worldZ - want.z);
	std::shared_ptr<const LandscapeCoarseWorld> coarse = m_source->coarseWindow(want, winX, winZ);
	if (!coarse || !coarse->valid()) return;   // the source cannot say what is there: the window stays where it has data
	m_winTile = want;
	m_winCoarse = std::move(coarse);
	m_quadtree.tilesX = winX;
	m_quadtree.tilesZ = winZ;
	m_renderStatic.reset();
	if (m_windowKeepsAtlas)
	{
		// Only the far data is another: the tiles' images and the slot table do not change when the window moves (a tile's table entry
		// is the same in both windows, the corner being a multiple of the table's size). So the renderer is told "the far data changed"
		// and nothing near the camera is touched: no tile is uploaded again, nothing falls back to the far levels.
		++m_coarseRevision;
		return;
	}
	// A backend that cannot swap the far data alone (IRenderer::Capabilities::landscapeCoarseRevision) only knows "another landscape":
	// every image is made again, and so the atlas starts empty and its tiles are uploaded again over the next frames.
	m_generation = ++g_generation;
	m_atlas = std::make_unique<LandscapeAtlas>(m_store->stats().maxTiles, m_config.atlasWindow);
	m_pendingUploads.clear();
	m_pendingReleases.clear();
	m_pendingTable.clear();
}

void LandscapeRuntime::coarseChanged(const std::vector<LandscapeTileKey>* keys)
{
	// The far levels of these tiles are other data now: a picture painted from them (a virtual texture page over ground the atlas
	// does not hold) is stale, although no tile was taken up.
	if (keys) m_changedTiles.insert(keys->begin(), keys->end());
	++m_coarseRevision;
	if (!active()) return;
	// The window's coarse world again: a crop is a copy, and an overlay hands out another object once it has its first edit.
	if (auto coarse = m_source->coarseWindow(m_winTile, m_quadtree.tilesX, m_quadtree.tilesZ); coarse && coarse->valid()) m_winCoarse = std::move(coarse);
}

void LandscapeRuntime::reset()
{
	if (m_physics) m_ground.clear(*m_physics);
	m_foliage.clear();
	m_water.clear();
	m_farWater.clear();
	m_gi.clear();
	if (m_nav) m_nav->clear();
	m_foliageKey = 0;
	m_store.reset();
	m_atlas.reset();
	m_relief.clear();
	if (m_coarseReliefJob.valid()) m_coarseReliefJob.wait();   // it holds the coarse world it reads; done in a moment
	m_coarseReliefJob = {};
	m_coarseRelief.reset();
	m_roughCount.clear();
	m_roughDirty = true;
	m_source.reset();
	m_edits.reset();
	m_packFile.clear();
	m_pack.clear();
	m_pendingUploads.clear();
	m_pendingReleases.clear();
	m_pendingTable.clear();
	m_haveCamera = m_hasLastCamera = false;
	m_renderStatic.reset();
}

void LandscapeRuntime::update(HorizonWorld& world, float dt, double budgetMs, const glm::dvec3* cameraOverride)
{
	// The scene says whether there is a tile landscape: the first enabled LandscapeWorldComponent.
	const LandscapeWorldComponent* comp = nullptr;
	for (auto e : world.registry().view<LandscapeWorldComponent>())
	{
		const auto& c = world.registry().get<LandscapeWorldComponent>(e);
		if (c.enabled && !c.pack.empty()) { comp = &c; m_landscapeEntity = static_cast<uint32_t>(e); break; }
	}
	if (!comp) { if (active()) reset(); m_failedPack.clear(); return; }
	// The ground's material, read every frame (it can be changed while the landscape runs): the entity's own, as a TerrainComponent's
	// landscape has it, else the texture group's Auto Landscape material. None (a null id): the flat layer colours.
	{
		const auto* mc = world.registry().try_get<MaterialComponent>(static_cast<entt::entity>(m_landscapeEntity));
		m_materialId = mc ? mc->materialAssetId : HE::UUID{};
		m_materialPath.clear();
		if (m_materialId == HE::UUID{} && comp->textureGroup >= 0 && comp->textureGroup < kAutoLandscapeGroupCount)
		{
			const AutoLandscapeGroup& grp = autoLandscapeGroup(static_cast<AutoLandscapeGroupId>(comp->textureGroup));
			m_materialId = grp.materialId;
			m_materialPath = grp.materialPath;
		}
	}
	// It failed before with the same path AND the same project root (beginFromPack resolves a relative path against m_projectRoot): a
	// changed path, or a project root that now resolves it differently, is a new try.
	// ... and so is the streaming switch: a world too large to keep whole starts once streaming is on again.
	if (!active() && comp->pack == m_failedPack && m_projectRoot == m_failedProjectRoot && m_failedKeepAll == !comp->streaming) return;
	if (!active() || m_pack != comp->pack || m_config.store.keepAll == comp->streaming)   // the pack, or the streaming switch, changed
	{
		LandscapeRuntimeConfig cfg;
		cfg.store.keepAll = !comp->streaming;
		cfg.store.loadRadius = comp->loadRadius;
		cfg.store.byteBudget = static_cast<size_t>(comp->budgetMB) * 1024 * 1024;
		cfg.heightMinM = comp->heightMinM;
		cfg.heightScaleM = comp->heightScaleM;
		cfg.textureGroup = comp->textureGroup;
		cfg.textureMeters = comp->textureMeters;
		std::string err;
		++m_beginAttempts;
		if (!beginFromPack(comp->pack, cfg, &err))
		{
			HE_LOG_WARN(World, "Landscape: %s", err.c_str());
			m_failedPack = comp->pack;
			m_failedProjectRoot = m_projectRoot;
			m_failedKeepAll = !comp->streaming;
			return;
		}
		m_failedPack.clear();
	}
	if (!active()) return;

	const auto run = [&](const glm::dvec3& camera)
	{
		// A jump (teleport, respawn) is not a speed.
		glm::vec3 v(0.0f);
		if (m_hasLastCamera && dt > 0.0f)
		{
			v = glm::vec3((camera - m_lastCamera) / static_cast<double>(dt));
			if (glm::length(v) > 300.0f) v = glm::vec3(0.0f);
		}
		// the landscape entity's foliage layers, scattered per tile; no component (or removed) means none
		const FoliageComponent* fol = world.registry().try_get<FoliageComponent>(static_cast<entt::entity>(m_landscapeEntity));
		if (fol) { const uint64_t key = foliageKey(fol->layers, fol->visible); if (key != m_foliageKey) { setFoliageLayers(fol->visible ? fol->layers : std::vector<FoliageLayer>{}); m_foliageKey = key; } }
		else if (m_foliageKey != 0) { setFoliageLayers({}); m_foliageKey = 0; }
		if (m_nav)
		{
			// who walks: the agents, and where the moving ones are going
			m_navAnchors.clear();
			for (auto [e, agent, tc] : world.registry().view<NavAgentComponent, TransformComponent>().each())
			{
				m_navAnchors.push_back(glm::dvec3(worldPositionOf(world, e)) + world.origin());
				if (agent.moving) m_navAnchors.push_back(glm::dvec3(agent.targetPos) + world.origin());
			}
		}
		updateAt(camera, v, budgetMs, world.origin());
		if (m_nav)
			for (auto [e, nmc] : world.registry().view<NavMeshComponent>().each())
			{
				if (nmc.navMesh != m_nav->navMesh()) m_nav->attach(nmc);
				break;
			}
		m_lastCamera = camera;
		m_hasLastCamera = true;
	};
	if (cameraOverride) { run(*cameraOverride); return; }
	for (auto e : world.registry().view<TransformComponent, CameraComponent>())
	{
		run(glm::dvec3(worldPositionOf(world, e)) + world.origin());
		return;
	}
}

void LandscapeRuntime::updateAt(const glm::dvec3& cameraAbsolute, const glm::vec3& velocity, double budgetMs, const glm::dvec3& origin)
{
	if (!active()) return;
	m_camera = cameraAbsolute;
	m_haveCamera = true;
	placeWindow();
	// The meter (LandscapeMeter.h): what the frame before this one paid after its update, then this update's own parts.
	const auto msSince = [](std::chrono::steady_clock::time_point t) { return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t).count(); };
	if (m_meter.frames > 0)
	{
		m_meter.selectMs.add(m_frameSelectMs);
		m_meter.selections.add(static_cast<float>(m_frameSelections));
		m_meter.packMs.add(m_framePackMs);
		m_meter.uploads.add(static_cast<float>(m_frameUploads));
		if (m_frameStarvedPct >= 0.0f) m_meter.starvedPct.add(m_frameStarvedPct);
	}
	++m_meter.frames;
	m_frameSelectMs = m_framePackMs = 0.0f;
	m_frameSelections = m_frameUploads = 0;
	m_frameStarvedPct = -1.0f;
	LandscapeAnchor a;
	a.position = cameraAbsolute;
	a.velocity = velocity;
	auto t0 = std::chrono::steady_clock::now();
	{
		HE_PROFILE_SCOPE_N("Landscape::store");
		m_store->update({ a }, budgetMs);
	}
	m_meter.storeMs.add(msSince(t0));

	t0 = std::chrono::steady_clock::now();
	std::vector<LandscapeAtlas::Upload> up;
	std::vector<LandscapeAtlas::Release> rel;
	std::vector<LandscapeAtlas::TableUpdate> tab;
	m_atlas->sync(*m_store, up, rel, tab, m_config.maxUploadsPerFrame);
	for (auto& u : up)
	{
		// A tile's first upload ends its wait (an edited tile is uploaded again: not a wait).
		if (!m_relief.count(u.key))
			if (const double w = m_store->sinceScheduledMs(u.key); w >= 0.0) m_meter.waitMs.add(static_cast<float>(w));
		// The load job's; a tile put there by an edit (LandscapeStore::replace) has none and is measured here.
		if (u.tile) m_relief[u.key] = u.tile->relief ? *u.tile->relief : landscapeTileRelief(*u.tile, m_quadtree.patchCells, m_quadtree.tileLevels + 1);
		m_changedTiles.insert(u.key);
		m_pendingUploads.push_back(std::move(u));
	}
	for (auto& r : rel) { m_relief.erase(r.key); m_pendingReleases.push_back(r); }
	for (auto& t : tab) m_pendingTable.push_back(t);
	if (!up.empty() || !rel.empty()) m_roughDirty = true;
	if (m_reliefLod) updateCoarseRelief();
	// Tiles the atlas holds and nothing on the CPU reads keep no decoded copy (LandscapeStore::shedData). The readers are
	// all around an anchor: physics (its radius), the foliage (its layers' draw distance, kept a quarter farther), the GI and
	// water regions and the navigation (2 km at most). HE_LANDSCAPE_DATA_RADIUS=0 keeps every copy (the A/B).
	if (m_config.cpuDataRadiusM > 0.0f)
	{
		static const bool shedOn = [] { const char* e = std::getenv("HE_LANDSCAPE_DATA_RADIUS"); return !(e && *e == '0'); }();
		float reach = std::max(m_config.cpuDataRadiusM, m_ground.config().radius * 1.25f);
		for (const FoliageLayer& l : m_foliage.layers()) reach = std::max(reach, (l.drawDistance + m_foliage.config().margin) * m_foliage.config().keepFactor);
		std::vector<glm::dvec3> anchors = m_physicsAnchors;
		anchors.insert(anchors.end(), m_navAnchors.begin(), m_navAnchors.end());
		anchors.push_back(cameraAbsolute);
		if (shedOn) m_store->shedData(anchors, reach + m_quadtree.tileM, [this](LandscapeTileKey k) { return m_atlas->contains(k); });
	}
	m_meter.atlasMs.add(msSince(t0));

	{
		HE_PROFILE_SCOPE_N("Landscape::foliage");
		m_foliage.update(*m_store, { cameraAbsolute }, m_config.heightMinM, m_config.heightScaleM);
	}
	m_water.update(*m_store, cameraAbsolute, { m_config.heightMinM, m_config.heightScaleM }, m_source->water());
	static const bool farWaterOn = [] { const char* e = std::getenv("HE_FAR_WATER"); return !(e && *e == '0'); }();   // =0: the A/B
	if (farWaterOn) m_farWater.update(m_source, m_source->water());
	m_gi.update(*m_store, cameraAbsolute, { m_config.heightMinM, m_config.heightScaleM });
	m_gi.updateFar(m_winCoarse.get(), m_winTile, m_coarseRevision, cameraAbsolute, { m_config.heightMinM, m_config.heightScaleM });
	if (m_nav) m_nav->update(*m_store, m_navAnchors, m_config.heightMinM, m_config.heightScaleM);

	if (m_physics)
	{
		std::vector<glm::dvec3> anchors = m_physicsAnchors;
		anchors.push_back(cameraAbsolute);
		LandscapePhysicsConfig pc = m_ground.config();
		pc.reportAs = m_landscapeEntity;
		m_ground.setConfig(pc);
		HE_PROFILE_SCOPE_N("Landscape::ground");
		m_ground.update(*m_physics, *m_store, anchors, origin, m_config.heightMinM, m_config.heightScaleM);
	}
}

void LandscapeRuntime::tilesReplaced(const std::vector<std::pair<LandscapeTileKey, std::shared_ptr<const LandscapeTile>>>& tiles)
{
	if (active()) m_store->replace(tiles);
}

glm::dvec2 LandscapeRuntime::worldSizeM() const
{
	if (!m_source) return glm::dvec2(0.0);
	const double tileM = m_source->geometry().tileM;
	return glm::dvec2(m_source->tilesX() * tileM, m_source->tilesZ() * tileM);
}

void LandscapeRuntime::tileChanged(const std::vector<LandscapeTileKey>& keys)
{
	if (!active()) return;
	m_store->invalidate(keys);
	m_farWater.tilesChanged(keys);
}

void LandscapeRuntime::setNavigation(const LandscapeNavConfig* config)
{
	if (!config) { m_nav.reset(); m_navAnchors.clear(); return; }
	m_nav = std::make_unique<LandscapeNavigation>(*config);
}

void LandscapeRuntime::setFoliageLayers(const std::vector<FoliageLayer>& layers)
{
	m_foliage.setLayers(layers);
}

void LandscapeRuntime::setPhysics(PhysicsWorld* physics, const LandscapePhysicsConfig& config)
{
	if (m_physics && m_physics != physics) m_ground.clear(*m_physics);
	m_physics = physics;
	m_ground = LandscapePhysics(config);
}

bool LandscapeRuntime::groundHolds(const glm::vec3& worldPosition, const glm::dvec3& origin) const
{
	return m_physics && m_store && m_ground.holdsAt(worldPosition, origin, *m_store);
}

void LandscapeRuntime::buildFrame(const glm::dmat4& viewProjRelative, const glm::dvec3& origin, bool zeroToOne, LandscapeFrame& out)
{
	out = LandscapeFrame{};
	if (!active() || !m_haveCamera) return;
	const LandscapeCoarseWorld* coarse = m_winCoarse.get();
	// Everything a renderer sees is in WINDOW coordinates: absolute minus the window's corner. The quadtree's world is the window, the
	// origin and the camera are moved by the same amount, and the atlas (whose keys are the world's) is asked with the corner added.
	// A world that fits the window has its corner at 0 and these are the absolute numbers.
	const glm::dvec3 corner(m_winTile.x * static_cast<double>(m_quadtree.tileM), 0.0, m_winTile.z * static_cast<double>(m_quadtree.tileM));
	const glm::dvec3 absoluteOrigin = origin;
	const glm::dvec3 originW = origin - corner, cameraW = m_camera - corner;

	// The frustum in window space: n . (p - o) + d = n . p + (d - n . o)
	LandscapeFrustum fr = LandscapeFrustum::fromViewProjection(viewProjRelative, zeroToOne);
	for (glm::dvec4& p : fr.planes) p.w -= p.x * originW.x + p.y * originW.y + p.z * originW.z;

	const LandscapeAtlas* atlas = m_atlas.get();
	const LandscapeTileKey win = m_winTile;
	// A node whose ground is flat stays whole (LandscapeRelief.h): every tile under it within the tolerance at its level. The
	// tolerance is the data's own accuracy, one stored height step (a slope in whole steps is that far from its coarse lattice),
	// and no less than 2 cm.
	LandscapeNodeFlat flat;
	if (m_reliefLod)
		flat = [this, win, corner](int level, int ix, int iz) {
			// No flat node with cells over reliefMaxCellM (32 m): from there on the picture is no longer the same. With 64 m cells
			// the ground's fine pattern at eye height came out in rows (the same frame with and without: 11 % of the ground's
			// pixels off by more than 8/255; at 32 m not one, at four camera positions down to 0.6 m above the ground). What a
			// fragment is given per pixel is interpolated over the triangle, and over one that large not finely enough.
			// Looked into on 30.11.: it is the triangle's size, with the float step far from the floating origin on top. 32 m is
			// bit-identical from 1 to 137 km out; 64 m shows at 28 km and beyond; uncapped cells show from 4 km out when the
			// camera is a metre up and looks down. So the limit stays whatever the origin is; only a position made per fragment
			// instead of interpolated would lift it.
			// HE_LANDSCAPE_RELIEF_MAX_CELL=<metres>: another limit, for the comparison.
			static const float maxCellEnv = [] { const char* e = std::getenv("HE_LANDSCAPE_RELIEF_MAX_CELL"); return e && *e ? static_cast<float>(std::atof(e)) : 0.0f; }();
			if (m_quadtree.cellSize(level) > (maxCellEnv > 0.0f ? maxCellEnv : m_config.reliefMaxCellM) * 1.001f) return false;
			const float tolSteps = reliefToleranceSteps();
			const int hCells = m_source->geometry().hCells;
			// A node that crosses the edge of a virtual texture tier is split there (setTierRects).
			{
				const double s = m_quadtree.patchSize(level), x0 = ix * s + corner.x, z0 = iz * s + corner.z;
				for (const glm::dvec4& r : m_tierRects)
				{
					if (!(r.z > r.x && r.w > r.y)) continue;
					const bool inside = x0 >= r.x && z0 >= r.y && x0 + s <= r.z && z0 + s <= r.w;
					const bool outside = x0 >= r.z || z0 >= r.w || x0 + s <= r.x || z0 + s <= r.y;
					if (!inside && !outside) return false;
				}
			}
			// Above the tiles: the coarse world's own measure and the rough tiles under the node (updateCoarseRelief).
			if (level > m_quadtree.tileLevels)
			{
				const size_t i = static_cast<size_t>(level - m_quadtree.tileLevels - 1);
				if (!m_coarseRelief || i >= m_roughCount.size() || ix < 0 || iz < 0 || ix >= m_roughNx[i]) return false;
				const size_t at = static_cast<size_t>(iz) * static_cast<size_t>(m_roughNx[i]) + static_cast<size_t>(ix);
				if (at >= m_roughCount[i].size() || m_roughCount[i][at] > 0) return false;
				if (i == 0) return true;   // the finest coarse grid is the tiles' own samples
				if (i - 1 >= m_coarseRelief->levels.size()) return false;
				const CoarseRelief::Level& lv = m_coarseRelief->levels[i - 1];
				return ix < lv.nx && iz < lv.nz && lv.error[static_cast<size_t>(iz) * static_cast<size_t>(lv.nx) + static_cast<size_t>(ix)] <= tolSteps * 0.5f;
			}
			const int64_t c0 = static_cast<int64_t>(m_quadtree.patchCells) << level;   // the node's side in level-0 cells
			const int64_t x0 = ix * c0, z0 = iz * c0;
			for (int64_t tz = z0 / hCells; tz * hCells < z0 + c0; ++tz)
				for (int64_t tx = x0 / hCells; tx * hCells < x0 + c0; ++tx)
				{
					if (tx >= m_quadtree.tilesX || tz >= m_quadtree.tilesZ) continue;
					const auto it = m_relief.find({ static_cast<int>(tx) + win.x, static_cast<int>(tz) + win.z });
					if (it == m_relief.end() || !it->second.has(level)) return false;
					const int cx = static_cast<int>(std::max<int64_t>(x0 - tx * hCells, 0)), cz = static_cast<int>(std::max<int64_t>(z0 - tz * hCells, 0));
					if (it->second.at(level, cx, cz, hCells) > tolSteps) return false;
				}
			return true;
		};
	const auto selectT0 = std::chrono::steady_clock::now();
	LandscapeSelectStats selectStats;
	const auto patches = selectLandscapePatches(m_quadtree, cameraW, &fr, [atlas, win](int tx, int tz) { return atlas->contains({ tx + win.x, tz + win.z }); }, flat,
	                                            &selectStats);
	m_frameSelectMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - selectT0).count();
	// The frame's starved share is the worst of its selections' (the camera's and every shadow cascade's alike: ground a
	// pass could not draw finely is late whichever pass it is).
	if (selectStats.tileRangeM2 > 0.0)
		m_frameStarvedPct = std::max(m_frameStarvedPct, static_cast<float>(100.0 * selectStats.starvedM2 / selectStats.tileRangeM2));
	++m_frameSelections;

	out.active = true;
	out.patches.reserve(patches.size());
	for (const LandscapePatch& p : patches)
	{
		LandscapeFrame::Patch d;
		d.level = p.level;
		d.ix = p.ix;
		d.iz = p.iz;
		d.quadrants = p.quadrants;
		d.skirt = p.skirt;
		d.coarse = p.level > m_quadtree.tileLevels;
		d.gridIndex = d.coarse ? std::min(p.level - (m_quadtree.tileLevels + 1), static_cast<int>(coarse->heights.size()) - 1) : 0;
		d.x0 = static_cast<float>(p.x0 - originW.x);
		d.z0 = static_cast<float>(p.z0 - originW.z);
		d.size = p.size;
		const float lo = m_quadtree.rangeOf(p.level - 1), hi = m_quadtree.rangeOf(p.level);
		d.morphStart = lo + (hi - lo) * m_quadtree.morphStart;
		d.morphEnd = hi;
		out.patches.push_back(d);
	}
	out.uploads = std::move(m_pendingUploads);
	out.releases = std::move(m_pendingReleases);
	out.tableUpdates = std::move(m_pendingTable);
	m_pendingUploads.clear();
	m_pendingReleases.clear();
	m_pendingTable.clear();
	out.tableWindow = m_atlas->window();
	out.slotCapacity = static_cast<uint16_t>(m_atlas->capacity());
	out.coarse = coarse;
	out.coarseGeneration = m_generation;
	out.origin = originW;
	out.cameraAbsolute = cameraW;
	out.uvOrigin = absoluteOrigin;
	out.windowTile = m_winTile;
	out.slabDistance = landscapeMorphDistance(m_quadtree, cameraW, cameraW.x, cameraW.z);   // dx = dz = 0: the vertical term alone
	out.worldMaxX = static_cast<float>(m_quadtree.tilesX * static_cast<double>(m_quadtree.tileM));
	out.worldMaxZ = static_cast<float>(m_quadtree.tilesZ * static_cast<double>(m_quadtree.tileM));
	out.tileM = m_quadtree.tileM;
	out.tilesX = m_quadtree.tilesX;
	out.tilesZ = m_quadtree.tilesZ;
	out.heightMinM = m_config.heightMinM;
	out.heightScaleM = m_config.heightScaleM;
	out.tileLevels = m_quadtree.tileLevels;
}

std::array<glm::vec4, 12> LandscapeRuntimeConfig::defaultLayerColors()
{
	// grass, rock, sand, snow, dirt, forest floor, then six neighbours that are told apart on screen
	return { glm::vec4(0.22f, 0.40f, 0.12f, 1), glm::vec4(0.42f, 0.40f, 0.38f, 1), glm::vec4(0.76f, 0.68f, 0.45f, 1), glm::vec4(0.92f, 0.94f, 0.96f, 1),
	         glm::vec4(0.35f, 0.26f, 0.17f, 1), glm::vec4(0.12f, 0.26f, 0.10f, 1), glm::vec4(0.55f, 0.50f, 0.30f, 1), glm::vec4(0.30f, 0.30f, 0.34f, 1),
	         glm::vec4(0.60f, 0.35f, 0.25f, 1), glm::vec4(0.25f, 0.45f, 0.45f, 1), glm::vec4(0.70f, 0.70f, 0.20f, 1), glm::vec4(0.50f, 0.20f, 0.50f, 1) };
}

void LandscapeRuntime::buildRenderFrame(const glm::dmat4& viewProjRelative, const glm::dvec3& origin, bool zeroToOne, LandscapeRenderFrame& out)
{
	out = LandscapeRenderFrame{};
	LandscapeFrame f;
	buildFrame(viewProjRelative, origin, zeroToOne, f);
	if (!f.active) return;
	const LandscapeCoarseWorld* coarse = f.coarse;
	if (!coarse || !coarse->valid()) return;

	if (!m_renderStatic || m_renderStatic->generation != f.coarseGeneration || m_renderStatic->coarseRevision != m_coarseRevision)
	{
		auto w = std::make_shared<LandscapeRenderStatic>();
		w->coarseRevision = m_coarseRevision;
		const LandscapeGeometry& g = m_source->geometry();
		const LandscapeTileImageLayout tl = LandscapeTileImageLayout::forGeometry(g);
		const LandscapeCoarseImageLayout cl = LandscapeCoarseImageLayout::forCoarse(*coarse);
		w->generation = f.coarseGeneration;
		w->tileM = f.tileM;
		w->heightMinM = f.heightMinM;
		w->heightScaleM = f.heightScaleM;
		w->worldMaxX = f.worldMaxX;
		w->worldMaxZ = f.worldMaxZ;
		w->tilesX = f.tilesX;
		w->tilesZ = f.tilesZ;
		w->hCells = g.hCells;
		w->wTexels = g.wTexels;
		w->tileLevels = f.tileLevels;
		w->tableWindow = f.tableWindow;
		w->slotCapacity = f.slotCapacity;
		w->heightW = tl.heightW;
		w->heightH = tl.heightH;
		w->weightW = tl.weightW;
		w->weightH = tl.weightH;
		w->weightPages = tl.weightPages;
		w->heightLevels = static_cast<int>(std::min<size_t>(tl.heightRect.size(), 8));
		for (int i = 0; i < w->heightLevels; ++i)
		{
			w->heightRect[i][0] = tl.heightRect[static_cast<size_t>(i)].x;
			w->heightRect[i][1] = tl.heightRect[static_cast<size_t>(i)].y;
			w->heightRect[i][2] = tl.heightRect[static_cast<size_t>(i)].w;
			w->heightRect[i][3] = tl.heightRect[static_cast<size_t>(i)].h;
		}
		w->coarseW = cl.width;
		w->coarseH = cl.height;
		w->coarseGridCount = static_cast<int>(std::min<size_t>(cl.grids.size(), 16));
		for (int i = 0; i < w->coarseGridCount; ++i)
		{
			w->coarseGrid[i][0] = cl.grids[static_cast<size_t>(i)].w;
			w->coarseGrid[i][1] = cl.grids[static_cast<size_t>(i)].h;
			w->coarseGrid[i][2] = cl.grids[static_cast<size_t>(i)].rowOffset;
		}
		w->coarseWeightW = cl.weightW;
		w->coarseWeightH = cl.weightH;
		landscapePackCoarse(*coarse, cl, w->coarseHeights, w->coarseWeights);
		if (const LandscapeFarTable* farTable = m_source->farImage())
			farTable->assemble(w->farW, w->farH, w->farMips, m_winTile.x, m_winTile.z, m_quadtree.tilesX, m_quadtree.tilesZ);
		for (int i = 0; i < 12; ++i)
			for (int c = 0; c < 4; ++c) w->layerColor[i][c] = m_config.layerColors[static_cast<size_t>(i)][c];
		if (m_config.textureGroup >= 0 && m_config.textureGroup < kAutoLandscapeGroupCount)
		{
			const AutoLandscapeGroup& grp = autoLandscapeGroup(static_cast<AutoLandscapeGroupId>(m_config.textureGroup));
			w->albedoArrayPath = grp.arrayPaths[0];
			w->normalArrayPath = grp.arrayPaths[1];
			w->maskArrayPath = grp.arrayPaths[2];
			w->textureMeters = m_config.textureMeters > 0.0f ? m_config.textureMeters : 8.0f;
		}
		const LandscapePatchMesh mesh = LandscapePatchMesh::build(64);
		w->patchCells = mesh.cells;
		w->patchIndices = mesh.indices;
		for (int q = 0; q < 4; ++q)
		{
			w->quadrantFirst[q] = mesh.quadrantFirst[q];
			w->quadrantCount[q] = mesh.quadrantCount[q];
			w->skirtFirst[q] = mesh.skirtFirst[q];
			w->skirtCount[q] = mesh.skirtCount[q];
		}
		w->skirtIndices = mesh.skirtIndices;
		m_renderStatic = std::move(w);
	}

	out.active = true;
	out.world = m_renderStatic;
	out.origin = f.origin;
	out.uvOrigin = f.uvOrigin;
	out.cameraRel = glm::vec3(f.cameraAbsolute - f.origin);
	out.slabDistance = f.slabDistance;
	out.materialId = m_materialId;
	out.materialPath = m_materialPath;
	out.patches.reserve(f.patches.size());
	for (const LandscapeFrame::Patch& p : f.patches)
	{
		LandscapeRenderPatch d;
		d.level = p.level;
		d.quadrants = p.quadrants;
		d.skirt = p.skirt;
		d.coarse = p.coarse;
		d.gridIndex = p.gridIndex;
		d.cornerX = p.ix * 64;
		d.cornerZ = p.iz * 64;
		d.x0 = p.x0;
		d.z0 = p.z0;
		d.size = p.size;
		d.morphStart = p.morphStart;
		d.morphEnd = p.morphEnd;
		out.patches.push_back(d);
	}
	const LandscapeTileImageLayout tl = LandscapeTileImageLayout::forGeometry(m_source->geometry());
	out.uploads.reserve(f.uploads.size());
	const auto packT0 = std::chrono::steady_clock::now();
	for (LandscapeAtlas::Upload& u : f.uploads)
	{
		LandscapeRenderUpload r;
		r.slot = u.slot;
		// The load job's bytes, taken (a tile is uploaded once; one uploaded again, after an edit or a new atlas, is packed here).
		if (u.tile && u.tile->packed && u.tile->packed->heights.size() == static_cast<size_t>(tl.heightW) * static_cast<size_t>(tl.heightH))
		{
			r.heights = std::move(u.tile->packed->heights);
			r.pages = std::move(u.tile->packed->pages);
			u.tile->packed.reset();
		}
		else if (u.tile) landscapePackTile(*u.tile, tl, r.heights, r.pages);
		u.tile.reset();   // the store's tile is not held past the copy
		out.uploads.push_back(std::move(r));
	}
	if (!f.uploads.empty())
	{
		m_framePackMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - packT0).count();
		m_frameUploads += static_cast<int>(f.uploads.size());
	}
	out.tableUpdates.reserve(f.tableUpdates.size());
	for (const LandscapeAtlas::TableUpdate& t : f.tableUpdates) out.tableUpdates.push_back({ t.index, t.slot });
}

LandscapeProvider LandscapeRuntime::renderProvider(std::function<glm::dvec3()> origin)
{
	return [this, origin = std::move(origin)](const glm::dmat4& vp, bool zeroToOne, LandscapeRenderFrame& out) {
		buildRenderFrame(vp, origin ? origin() : glm::dvec3(0.0), zeroToOne, out);
	};
}

LandscapeProvider LandscapeRuntime::renderProvider(const HorizonWorld& world)
{
	return renderProvider([&world]() { return world.origin(); });
}

} // namespace HE
