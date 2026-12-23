#pragma once
#include "HorizonScene/Components/TerrainComponent.h"
#include "HorizonScene/LandscapeSource.h"
#include "HorizonScene/LandscapeTileTerrain.h"

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace HE
{

class LandscapeRuntime;

// ── Sculpt and paint on a tile landscape that write back (Thema 326) ──────────────────────────────────────────�
// A pack is write-once (fixed index, blobs back to back), so an edit never touches it. Three pieces, design in
// docs/landscape-world-scale-sculpt-writeback-design-2026-11-06.md:
//
//   LandscapeEditSource       an overlay in front of any source: edited tiles answer from memory, the rest from the base, and the coarse
//                             world is a patched copy. Saved as a sidecar file beside the pack ("<pack>.edits"), which every runtime reads.
//   landscapeWriteRegionTerrain   the inverse of landscapeRegionTerrain: an edited region terrain back into tiles.
//   LandscapeEditSession      what a tool drives: put the brush somewhere, edit the TerrainComponent it hands out with the brushes of the
//                             single landscape (TerrainSculpt, TerrainPaint), commit. Strokes are undo steps.

using LandscapeTilePtr = std::shared_ptr<const LandscapeTile>;

// A heightmap laid over the ground, on top of the tiles and their brush edits: a picture of heights with a place, a size and a turn.
// Nothing is written anywhere: a tile under a stamp gets it added when the tile is LOADED (LandscapeEditSource::load), so a stamp that
// is not moved costs nothing per frame, and moving one is "these tiles changed". The brushes keep editing the ground underneath.
// The editor makes these from entities (LandscapeStamps.h); an export bakes them into the shipped pack like brush edits.
struct LandscapeStamp
{
	std::shared_ptr<const std::vector<float>> image;   // w * h values in 0..1, row 0 at the stamp's -Z edge
	int    w = 0, h = 0;
	double x = 0.0, z = 0.0;                           // centre, absolute metres
	float  sizeX = 256.0f, sizeZ = 256.0f;             // metres
	float  yaw = 0.0f;                                 // radians around +Y
	float  heightM = 50.0f;                            // what a value of 1 adds; negative digs
	float  falloff = 0.2f;                             // share of the way from the edge to the centre over which the stamp fades in
	bool operator==(const LandscapeStamp& o) const
	{
		return image == o.image && w == o.w && h == o.h && x == o.x && z == o.z && sizeX == o.sizeX && sizeZ == o.sizeZ && yaw == o.yaw
		    && heightM == o.heightM && falloff == o.falloff;
	}
};

class LandscapeEditSource final : public LandscapeTileSource
{
public:
	explicit LandscapeEditSource(std::shared_ptr<const LandscapeTileSource> base);

	const LandscapeGeometry& geometry() const override { return m_base->geometry(); }
	int  tilesX() const override { return m_base->tilesX(); }
	int  tilesZ() const override { return m_base->tilesZ(); }
	bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const override;   // job pool: the map is behind a mutex
	bool loadWater(LandscapeTileKey key, LandscapeTile& out) const override;
	bool heightRange(float& minM, float& scaleM) const override { return m_base->heightRange(minM, scaleM); }
	const LandscapeCoarseWorld* coarse() const override { return m_coarse.valid() ? &m_coarse : m_base->coarse(); }
	// The base's window with the edited tiles inside it laid over. For a base that has a whole coarse world this is a crop of the
	// patched copy; for one that has none (a pack in coarse regions) the window is patched as it is asked for.
	std::shared_ptr<const LandscapeCoarseWorld> coarseWindow(LandscapeTileKey origin, int tilesX, int tilesZ) const override;
	// The base's water table, or the overlay's own once a water brush changed it (setWaterTable): saved in the edits file, baked
	// into the pack with the tiles.
	const LandscapeWaterTable* water() const override { return m_water ? m_water.get() : m_base->water(); }
	void setWaterTable(LandscapeWaterTable table);
	bool waterEdited() const { return m_water != nullptr; }
	const LandscapeHlodTable* hlod() const override { return m_base->hlod(); }
	// The far image of the world as it is edited, once the editor baked one (setFarImage, main thread): the pack's own shows the
	// ground before the edits. The runtime takes it up on its next coarseChanged().
	const LandscapeFarTable* farImage() const override { return m_far ? m_far.get() : m_base->farImage(); }
	void setFarImage(std::shared_ptr<const LandscapeFarTable> table) { m_far = std::move(table); }
	// The pack under the overlay: what a far bake hashes the unedited tiles by.
	std::shared_ptr<const LandscapeTileSource> baseShared() const { return m_base; }
	const LandscapeTileSource& base() const { return *m_base; }

	// Main thread. A tile with every level (buildMips); null takes the edit away (the base's tile shows again). The coarse copy is
	// patched for the tiles set (a removed one from the base, which costs a tile load), unless `patchCoarse` is false: a stroke in
	// progress sets tiles dab by dab and patches once, at its end (the chain above grid 0 is rebuilt whole each time).
	void set(const std::vector<std::pair<LandscapeTileKey, LandscapeTilePtr>>& tiles, bool patchCoarse = true);
	LandscapeTilePtr edited(LandscapeTileKey key) const;
	std::vector<LandscapeTileKey> editedKeys() const;
	bool dirty() const { return m_dirty; }   // edits not saved yet

	// Stamps (LandscapeStamp). Main thread. Replaces them all and returns the tiles whose content that changes: the footprints of every
	// stamp that came, went or changed (hand them to LandscapeRuntime::tileChanged). The coarse copy is patched for those tiles.
	// `heightScaleM`: metres of a stored 65535 above a stored 0, used when the base does not say (heightRange).
	// `patchCoarse` false leaves the coarse copy (the far levels) as it was: the caller hands the keys to patchCoarseFor later.
	std::vector<LandscapeTileKey> setStamps(std::vector<LandscapeStamp> stamps, float heightScaleM, bool patchCoarse = true);
	void patchCoarseFor(const std::vector<LandscapeTileKey>& keys);
	size_t stampCount() const;
	bool   stamped(LandscapeTileKey key) const;
	std::vector<LandscapeTileKey> stampedKeys() const;
	// `tile` (this key's tile without stamps) as it is shown: with the stamps over it, or the same pointer when none reaches it.
	LandscapeTilePtr shown(LandscapeTileKey key, LandscapeTilePtr tile) const;
	// A number that changes when the tile's content does: of the edited tile's encoded bytes, else `baseHash(key)`.
	uint64_t contentHash(LandscapeTileKey key, const std::function<uint64_t(LandscapeTileKey)>& baseHash) const;

	// Which world the edits belong to (LandscapePackSource::identity()), written into the edits file and checked when one is loaded: a pack
	// that was generated, migrated or imported again under the same path is another world, and the old file's tiles must not land on it.
	// 0 (the default, and what a file without a stamp says) is not checked.
	void     setWorldId(uint64_t id) { m_worldId = id; }
	uint64_t worldId() const { return m_worldId; }

	// The sidecar: little endian, u32 magic 'HLE1'  u32 version (1)  u32 count  u64 worldId, then per tile  i32 x  i32 z  u32 size  and
	// `size` bytes of an encodeLandscapeTile blob. Written beside and renamed over; an empty overlay removes the file. Loading keeps every
	// whole record of the pack's geometry and stops at the first that is not (a file cut short by a crash loses its tail, not the rest);
	// a file stamped for another world gives nothing.
	// shortcut: the whole file again on every save (a megabyte a tile), make it an append-only log when a world has thousands of edited tiles.
	bool save(const std::filesystem::path& file, std::string* error = nullptr);
	size_t loadFile(const std::filesystem::path& file);   // tiles taken in

private:
	std::shared_ptr<const LandscapeTileSource> m_base;
	std::shared_ptr<const LandscapeFarTable> m_far;   // the editor's bake (setFarImage); null: the base's
	mutable std::mutex m_mutex;
	std::map<std::pair<int, int>, LandscapeTilePtr> m_tiles;
	LandscapeCoarseWorld m_coarse;   // a copy of the base's, made at the first edit
	bool m_dirty = false;
	uint64_t m_worldId = 0;
	std::shared_ptr<const LandscapeWaterTable> m_water;                     // null: the base's
	// shortcut: every table a stroke replaced stays alive (a water job may still read it through water()'s pointer); a few hundred
	// bytes a stroke, hand out shared pointers when sessions paint thousands of lakes
	std::vector<std::shared_ptr<const LandscapeWaterTable>> m_waterRetired;
	// Never changed once made (a job-pool load holds its own reference): the stamps and, per tile, which of them reach it.
	struct StampSet
	{
		std::vector<LandscapeStamp> stamps;
		std::map<std::pair<int, int>, std::vector<uint32_t>> tiles;
		float heightScaleM = 0.0f;
	};
	std::shared_ptr<const StampSet> m_stampSet;
	std::shared_ptr<const StampSet> stampSet() const;
	std::vector<LandscapeTileKey> footprint(const LandscapeStamp& s) const;
	void applyStamps(const StampSet& set, LandscapeTileKey key, LandscapeTile& tile) const;
};

// Where a pack's edits live.
inline std::filesystem::path landscapeEditsFile(const std::filesystem::path& pack) { return pack.string() + ".edits"; }

// The region terrain (landscapeRegionTerrain: n x n tiles from `origin`, absolute metres, three weight pages) back into whole tiles.
// `current(key)` is each tile as it is now: its water rasters are carried over, and a tile whose level 0 comes out the same is left out
// of `out`. Heights are quantised to 16 bit (heightMinM + v / 65535 * heightScaleM, clamped); a sample two tiles share is written to
// both. False when the terrain is not an n x n region of this geometry or a tile is missing. The tiles in `out` have all their mips.
bool landscapeWriteRegionTerrain(const TerrainComponent& terrain, const LandscapeGeometry& geometry, LandscapeTileKey origin, int n,
                                 const LandscapeTileTerrainParams& params,
                                 const std::function<LandscapeTilePtr(LandscapeTileKey)>& current,
                                 std::vector<std::pair<LandscapeTileKey, LandscapeTilePtr>>& out,
                                 const std::vector<uint8_t>* foliageDensity = nullptr,   // the region's (LandscapeRegionTerrain), written back too
                                 const std::vector<LandscapeFoliageMask>* foliageMasks = nullptr);   // and the layers' own (side = n x a tile's)

// A streaming rewrite of `packPath` with the overlay's tiles in place of the pack's (water table, cell HLOD and far image carried over):
// what "bake the edits" and the export's copy do. Written beside and renamed over. `edits` must be an overlay of this pack's world.
// shortcut: every unchanged tile is decoded once for its share of the coarse world (seconds for 100 km), hand the writer the stored samples
// when that shows up in an export's time.
//
// With `change` it is also a job over EVERY tile of the world (the Landscape mode's Fill With Layer, the foliage masks' resets,
// drying water nobody owns): each tile is read as the overlay shows it and handed to `change`, which says whether it touched it
// (level 0 only; the mips are made again here). Any thread; `edits` must then be an overlay nobody else writes. `progress`
// gets (tiles done, tiles in all) and returns false to cancel, which leaves the pack as it was.
// shortcut: one tile after the other on the calling thread (a tile is decoded and encoded again: about a minute per 10 000),
// batch them on threads like buildPack when a world of that size is filled often.
using LandscapeTileChange = std::function<bool(LandscapeTileKey, LandscapeTile&)>;
bool landscapePackBakeEdits(const std::string& packPath, const LandscapeEditSource& edits, std::string* error = nullptr,
                            const LandscapeTileChange& change = {}, const std::function<bool(size_t, size_t)>& progress = {});

// The changes the Landscape mode's rows ask for.
//   Fill With Layer: every texel is `layer` alone. On a world with mixed texture groups the group shares (channels 8-11) stay.
LandscapeTileChange landscapeFillLayerChange(int layer, bool groupMix);
//   A foliage mask, the one of all layers (`maskId` 0) or a layer's own: `value` 0..255 fills it, < 0 takes it away (the layer
//   grows everywhere again). A layer's own mask is made at `side` texels a tile when the tile has none (0: the paint raster).
LandscapeTileChange landscapeFoliageMaskChange(uint8_t maskId, int value, int side = 0);
//   Mixed texture groups switched on (`baseGroup` 0..3: channels 8-11 become the groups' shares, every texel all `baseGroup`;
//   what was painted on them is folded into layer 0, as TerrainPaint::enableGroupMix does) or off (< 0: the shares go).
//   Only a tile of twelve channels has the four.
LandscapeTileChange landscapeGroupMixChange(int baseGroup);
//   Water cells whose owner is not one of `liveBodies` dry up (the cells a row left behind when it went from the water table).
LandscapeTileChange landscapeDryOwnerlessWaterChange(std::vector<uint16_t> liveBodies);

class LandscapeEditSession
{
public:
	// The runtime must run on `edits` (LandscapeRuntime::edits()). Both outlive the session.
	LandscapeEditSession(LandscapeRuntime& runtime, LandscapeEditSource& edits);

	// Puts the editing region where a brush of `radiusM` (falloff included) at absolute (x, z) fits with a sample to spare: 1, 2 or 4 tiles
	// a side (never 3: a TerrainComponent's resolution is 2^k + 1). A brush that already fits the current region keeps it, so a stroke does
	// not re-assemble per dab; otherwise what was edited is committed first. False: the brush is too large (more than about 1.9 tiles
	// across), outside the world, or a tile cannot be read.
	bool focus(double absX, double absZ, double radiusM);
	bool hasRegion() const { return m_n > 0; }
	// The region as a terrain: centred on centre(), heights in absolute metres. Edit it with the single landscape's brushes, then commit().
	TerrainComponent& terrain() { return m_region.terrain; }
	// The region's painted foliage density (LandscapeRegionTerrain::foliageDensity, foliageRes() a side): paint it, then commit().
	std::vector<uint8_t>& foliageDensity() { return m_region.foliageDensity; }
	// Mixed texture groups: the world's base group (LandscapeWorldComponent::mixBaseGroup, -1 = off). The region terrain is
	// made with it from the next focus() on, so TerrainPaint keeps the share layers apart and paintInGroup works.
	void setMixBaseGroup(int group)
	{
		if (group == m_params.mixBaseGroup) return;
		commit();
		m_params.mixBaseGroup = group;
		m_n = 0;
	}
	// One foliage layer's own mask over the region (FoliageLayer::maskId; LandscapeRegionTerrain::foliageMaskFor): paint it, then
	// commit(). A layer nobody painted in this region gets a mask at the paint raster. Null for id 0 or without a region.
	LandscapeFoliageMask* foliageMask(uint8_t id)
	{
		return m_n > 0 ? m_region.foliageMaskFor(id, static_cast<uint16_t>(m_edits.geometry().weightDim(0))) : nullptr;
	}
	uint32_t foliageRes() const { return m_region.foliageRes; }
	const glm::dvec3& centre() const { return m_region.centre; }
	// Metres of a stored height 0 and of 65535 above it: what a height is quantised to when it is written back.
	const LandscapeTileTerrainParams& params() const { return m_params; }
	// Ground height at an absolute position inside the region (the brushes' own bilinear rule); false outside.
	bool heightAt(double absX, double absZ, float& outM) const;

	// A stroke is one undo step, however many commits it has.
	void beginStroke();
	// Writes what changed in the region back: into the overlay, and into the store in place (the atlas uploads the tile again into its
	// slot, nothing blinks). Returns the tiles that changed. Cheap enough per dab (at most 16 tiles compared).
	size_t commit();
	// Closes the stroke: the coarse world takes the changed tiles (the far levels), and the tiles are dropped from the store once so
	// that everything built from a tile (ground bodies, foliage, navigation, water sheets) is built again from the new one.
	void endStroke();

	// The world's water table replaced as one undo step (inside a stroke: part of it): a body's settings, the shore clipping, a
	// lake detached from its spline, every body gone. The tiles' water cells are not touched.
	void setWaterTable(LandscapeWaterTable table);

	bool canUndo() const { return m_undoAt > 0; }
	bool canRedo() const { return m_undoAt < m_steps.size(); }
	bool undo();
	bool redo();
	// Where the session stands in its strokes, counted from its start (steps that fell off the front included), and the way
	// back to such a place: the editor's undo history keeps one with every entry (EditorUndo::setExternalState), so a stroke is
	// undone and redone with everything else. A place before the oldest step still held is as far back as that step.
	uint64_t position() const { return m_dropped + m_undoAt; }
	void     moveTo(uint64_t position);

private:
	struct Change { LandscapeTileKey key; LandscapeTilePtr before, after; };   // before null: the tile was not edited yet
	// A step is the tiles a stroke changed and, when it changed the water table (a body made, a lake's link, a setting), the table
	// before and after (the runtime's water is made again from a table that is another object: LandscapeWater::update).
	struct Step
	{
		std::vector<Change> tiles;
		bool water = false;
		LandscapeWaterTable waterBefore, waterAfter;
		bool empty() const { return tiles.empty() && !water; }
	};
	void apply(const std::vector<std::pair<LandscapeTileKey, LandscapeTilePtr>>& tiles, bool finish);
	LandscapeTilePtr read(LandscapeTileKey key) const;

	LandscapeRuntime&    m_runtime;
	LandscapeEditSource& m_edits;
	LandscapeRegionTerrain m_region;
	mutable std::map<std::pair<int, int>, LandscapeTilePtr> m_tiles;   // the region's tiles as they are now: a dab compares against these, not against a fresh load
	int   m_n = 0;
	std::vector<uint16_t> m_regionBodies;   // the bodies the region had when it was assembled: one that is gone at commit() was removed
	LandscapeTileTerrainParams m_params;
	bool  m_inStroke = false;
	Step  m_stroke;
	std::vector<Step> m_steps;
	size_t m_undoAt = 0;
	uint64_t m_dropped = 0;                       // steps that fell off the front
	static constexpr size_t kMaxSteps = 64;       // as many as the editor's history holds (EditorUndo::kMaxEntries)
};

} // namespace HE
