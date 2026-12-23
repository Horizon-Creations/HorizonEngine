#pragma once
#include "HorizonScene/LandscapeCellHlod.h"
#include "HorizonScene/LandscapeFarMap.h"
#include "HorizonScene/LandscapeTile.h"
#include "HorizonScene/LandscapeWaterData.h"

#include <cstdint>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace HE
{

// ── The coarse world: always resident ────────────────────────────────────────
// What a level of the quadtree draws when its node spans more tiles than can be in memory (levels above
// LandscapeQuadtreeConfig::tileLevels). Heights are the tiles' own mip samples laid side by side, so a patch of
// the first coarse level meets the last tile level exactly: grid 0 is tile mip `heightLevel` (32 m for the default
// tile, 3137 x 3137 samples for 100 km), the next grids are point-sampled by 2, one for each coarser quadtree level (64 m, 128 m, 256 m ...). Weights are
// the tiles' coarsest mip (128 m, 4 x 4 texels a tile) side by side: blurry by design from about 6 km out.
struct LandscapeGrid16
{
	int                   w = 0, h = 0;
	std::vector<uint16_t> v;
	uint16_t at(int x, int z) const   // clamped: a patch at the world's edge reads the last row/column
	{
		x = x < 0 ? 0 : (x >= w ? w - 1 : x);
		z = z < 0 ? 0 : (z >= h ? h - 1 : z);
		return v[static_cast<size_t>(z) * w + x];
	}
};

struct LandscapeCoarseWorld
{
	int   tilesX = 0, tilesZ = 0;
	float tileM = 0.0f;
	int   heightLevel = 0;               // the tile mip grid 0 is made of
	int   cellsPerTile = 0;              // height cells a tile contributes on grid 0 (hCells >> heightLevel)
	std::vector<LandscapeGrid16> heights; // [i]: grid 0 point-sampled by 2^i
	int   weightLevel = 0;               // the tile mip the weights are made of
	int   texelsPerTile = 0;             // weight texels a tile contributes (wTexels >> weightLevel)
	int   channels = 0;
	int   weightsW = 0, weightsH = 0;
	std::vector<uint8_t> weights;        // weightsW x weightsH x channels, interleaved
	float cellM(int i) const { return tileM / static_cast<float>(cellsPerTile) * static_cast<float>(1 << i); }
	bool  valid() const { return !heights.empty() && cellsPerTile > 0 && tileM > 0.0f; }
	size_t bytes() const
	{
		size_t b = weights.size();
		for (const auto& g : heights) b += g.v.size() * 2;
		return b;
	}
};

// One tile's share of the coarse world, taken from a tile decoded with at least heightLevel + 1 levels.
struct LandscapeCoarseSample
{
	std::vector<uint16_t> heights;   // (cellsPerTile + 1)^2 samples of the tile's mip `heightLevel`, edges included
	std::vector<uint8_t>  weights;   // texelsPerTile^2 x channels of the tile's mip `weightLevel`
};

// Mip levels of the coarse world for a tile geometry: heights from mip `firstCoarseLevel` (tileLevels + 1), weights from the
// coarsest mip. Clamped to what the geometry has.
struct LandscapeCoarseLayout
{
	int heightLevel = 0, weightLevel = 0;
	static LandscapeCoarseLayout forGeometry(const LandscapeGeometry& g, int firstCoarseLevel = 4);
};
// The first coarse level a world of this geometry is built with: mip 4, and one more for every halving of the vertex spacing
// below 2 m (topic 355, step 7). So the coarse world stays at 32 m however fine the tiles are: grid 0 of a 100 km world is
// 3137 x 3137 samples at 2 m, 1 m and 0.5 m alike, where mip 4 of a 0.5 m tile (8 m) would be sixteen times that, always resident.
inline int landscapeFirstCoarseLevel(const LandscapeGeometry& g)
{
	int level = 4;
	for (float spacing = g.tileM / static_cast<float>(g.hCells ? g.hCells : 1); spacing < 1.99f; spacing *= 2.0f) ++level;
	return level;
}
LandscapeCoarseSample landscapeCoarseSampleOf(const LandscapeTile& tile, const LandscapeCoarseLayout& layout);

// A tile of the world grid. (x, z) = (0, 0) is the corner at the absolute origin.
struct LandscapeTileKey
{
	int x = 0;
	int z = 0;
	bool operator==(const LandscapeTileKey& o) const { return x == o.x && z == o.z; }
	bool operator!=(const LandscapeTileKey& o) const { return !(*this == o); }
};

struct LandscapeTileKeyHash
{
	size_t operator()(const LandscapeTileKey& k) const
	{
		return static_cast<size_t>(static_cast<uint32_t>(k.x)) * 73856093u ^ static_cast<size_t>(static_cast<uint32_t>(k.z)) * 19349663u;
	}
};

// Where the tiles of a world come from. load() is called from the job pool, several tiles at a
// time: an implementation must be safe for that and must not touch the scene.
class LandscapeTileSource
{
public:
	virtual ~LandscapeTileSource() = default;

	virtual const LandscapeGeometry& geometry() const = 0;
	// The world is tilesX x tilesZ tiles; a key outside is not loaded.
	virtual int  tilesX() const = 0;
	virtual int  tilesZ() const = 0;
	// Decodes the first `maxLevels` levels (< 0: all). False: the tile is missing or unreadable.
	virtual bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const = 0;
	// The tile's water rasters, for a reader that wants every tile of the world (LandscapeFarWater); the rest of `out` is unspecified. As
	// thread-safe as load().
	virtual bool loadWater(LandscapeTileKey key, LandscapeTile& out) const { return load(key, 1, out); }
	// Metres of a stored height 0 and of 65535 above it. False when the source does not say (the caller then needs its own).
	virtual bool heightRange(float& minM, float& scaleM) const { (void)minM; (void)scaleM; return false; }
	// The always-resident coarse world, or null when the source has none (a version 1 pack). Valid as long as the source.
	virtual const LandscapeCoarseWorld* coarse() const { return nullptr; }
	// The coarse world of a WINDOW of tiles: tilesX x tilesZ from `origin` (clipped to the world by the caller), with its own grids above
	// grid 0. This is what a runtime draws the far levels from (LandscapeRuntime's render window), so that a world larger than memory
	// never needs its whole coarse world at once. The default crops coarse(); a source that can read the window from disk or compute it
	// overrides this and may then have no coarse() at all. Null: the source has no far data. `origin` is a multiple of 64 tiles whenever
	// the window is not the whole world, so the point-sampled grids of a window are the same samples as the whole world's.
	virtual std::shared_ptr<const LandscapeCoarseWorld> coarseWindow(LandscapeTileKey origin, int tilesX, int tilesZ) const;
	// The bodies of water the tiles' owner ids name, or null when the world has no water (then its tiles carry none).
	virtual const LandscapeWaterTable* water() const { return nullptr; }
	// The baked HLOD proxies of the world's entity cells (LandscapeCellHlod.h), or null when the world has none.
	virtual const LandscapeHlodTable* hlod() const { return nullptr; }
	// The baked far image (LandscapeFarMap.h), or null when the world has none (it is then shaded from the coarse weights).
	virtual const LandscapeFarTable* farImage() const { return nullptr; }
	// The world's water in coarse cells as LandscapeFarWater::bakeMap wrote it, or null: then whoever draws the far water reads the tiles.
	virtual const std::vector<uint8_t>* farWaterMap() const { return nullptr; }
};

// ── Procedural world ─────────────────────────────────────────────────────────
// The engine's fBm (terrainFbm) over the whole world, so a 100 km test world exists without any data:
// heights over the full 16 bit range, weights from height band x slope x noise, normalised to 255.
// This is the measurement and test source of Thema 326; a real world comes from a pack.
struct ProceduralLandscapeParams
{
	LandscapeGeometry geometry;
	int    tilesX = 196;          // 196 x 512 m = 100.4 km
	int    tilesZ = 196;
	int    seed = 1337;
	int    octaves = 12;
	float  baseFrequency = 6.0f;  // cycles over the world
	float  heightScale = 3000.0f; // metres for the full 16 bit range (only the weight slope uses it)
	int    roughLsb = 0;          // +-LSB white noise on the heights: real surveyed data is not noise-free
	// Water: every cell whose ground is below this many metres is water (coverage 255) of body 1, whose level is this. Off by default (any
	// value below -1e8): a world with no sea has no water table and its tiles carry no water streams.
	float  seaLevelM = -1.0e9f;
};

class ProceduralLandscapeSource final : public LandscapeTileSource
{
public:
	explicit ProceduralLandscapeSource(ProceduralLandscapeParams p);
	const LandscapeGeometry& geometry() const override { return m_p.geometry; }
	int  tilesX() const override { return m_p.tilesX; }
	int  tilesZ() const override { return m_p.tilesZ; }
	bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const override;
	// Built on first use from every tile of the world (generate() each): fast for the small worlds of the tests, minutes
	// for 100 km. Real worlds read it from their pack.
	const LandscapeCoarseWorld* coarse() const override;
	bool heightRange(float& minM, float& scaleM) const override { minM = 0.0f; scaleM = m_p.heightScale; return true; }
	const LandscapeWaterTable* water() const override { return m_p.seaLevelM > -1.0e8f ? &m_water : nullptr; }

	// The whole pyramid of one tile. Deterministic: the same key gives the same bytes.
	LandscapeTile generate(LandscapeTileKey key) const;

private:
	ProceduralLandscapeParams m_p;
	LandscapeWaterTable       m_water;   // body 1 at the sea level, when there is one
	mutable std::once_flag    m_coarseOnce;
	mutable LandscapeCoarseWorld m_coarse;
};

// ── Pack file ────────────────────────────────────────────────────────────────
// One file for the whole world, little endian. Version 2 (written today); version 1 (no coarse world, 32-byte header) is still read.
//   u32 magic 'HLP1' (0x31504c48)  u32 version  u32 tilesX  u32 tilesZ
//   f32 tileM  u16 hCells  u16 wTexels  u8 channels  u8 coarseHeightLevel  u8 coarseWeightLevel  u8[5] 0      -> offset 0..31 (as version 1)
//   version 2 only: u64 coarseOffset  u32 coarseHeightSize  u32 coarseWeightSize  f32 heightMinM  f32 heightScaleM  u8[4] 0
//                   u64 waterTableOffset (0 = no water; LandscapeWaterData.h)                                           -> offset 32..63
//   (metres of a stored height 0 and of 65535 above it; scale 0 = not said)
//   index: tilesX * tilesZ entries, row-major (z * tilesX + x), each  u64 offset  u32 size   (size 0: no tile)  -> right after the header
//   then the tile blobs (LandscapeTile container, see LandscapeTile.h), back to back,
//   then the coarse world: a height grid blob and a weight grid blob (LandscapeTile.h, "Grids"), at coarseOffset,
//   then the water table (LandscapeWaterData.h) at waterTableOffset,
//   then, optionally, the cell HLOD table (LandscapeCellHlod.h, LandscapeHlodTable::encode) followed by a 20-byte TRAILER at the very end of
//   the file: u64 hlodOffset  u64 hlodSize  u32 magic 'HLDF' (kLandscapePackHlodMagic). A tail section, not a version bump: a pack without it
//   ends in the water table or the coarse world, which a reader finds by the magic not being there, and an older reader never looks past
//   the sections its header names, so it reads a pack with a trailer as before.
//   The baked far image (LandscapeFarMap.h, LandscapeFarTable::encode) is a second tail section of the same shape with the magic 'HLFM'
//   (kLandscapeFarMagic). It is written BEFORE the cell HLOD section, so the HLOD trailer stays the last 20 bytes (a reader from before the
//   far image still finds it); the far trailer is the 20 bytes in front of where the HLOD table starts, or the last 20 without one.
//   The far water's map (LandscapeFarWater::bakeMap) is a third one, magic 'HLFW', in front of the far image for the same reason. It is
//   what the pack's tiles say, so only what does not touch them keeps it: baking edits into a pack leaves it out, an export makes it last.
// coarseHeightLevel 255 = the pack has no coarse world. Grid sizes: heights (tilesX * (hCells >> level) + 1) x (tilesZ * ...),
// weights (tilesX * (wTexels >> level)) x (tilesZ * ...).
constexpr uint32_t kLandscapePackMagic   = 0x31504c48u;
constexpr uint32_t kLandscapePackVersion = 2;
constexpr size_t   kLandscapePackHeaderBytesV1 = 32;
constexpr size_t   kLandscapePackHeaderBytes   = 64;   // version 2
constexpr size_t   kLandscapePackIndexEntryBytes = 12;
//   A world with more than kLandscapePackWholeCoarseMaxTiles tiles a side keeps its coarse world in REGIONS instead: the header's levels
//   are set, its coarse offset and sizes are 0, and after the water table comes a section with a trailer of the same shape and the magic
//   'HLCR':  u32 magic  u32 version (1)  u32 regionTiles  u32 regionsX  u32 regionsZ, then per region (row-major)  u64 offset
//   u32 heightSize  u32 weightSize, then the regions' grid blobs (heights (tiles * cells + 1) squared, weights tiles * texels squared,
//   both clipped at the world's end). It lies in front of the far image and belongs to the pack's core: a rewrite of the tail
//   sections keeps it. A reader from before it sees a coarse section of size 0 and refuses the pack.
constexpr uint32_t kLandscapePackCoarseRegionMagic = 0x52434c48u;   // 'HLCR'
constexpr int      kLandscapeCoarseRegionTiles = 64;                // the step a render window moves in
constexpr int      kLandscapePackWholeCoarseMaxTiles = 256;         // a render window: up to here the coarse world is one piece
constexpr uint32_t kLandscapePackHlodMagic = 0x46444c48u;   // 'HLDF'
constexpr uint32_t kLandscapePackFarWaterMagic = 0x57464c48u;   // 'HLFW'
constexpr size_t   kLandscapePackHlodTrailerBytes = 20;

// Writes a pack: tiles are appended in the order add() is called (any order, each key once), the index
// is written by finish(). Streams to disk, so a 4 GB world needs no 4 GB of memory.
class LandscapePackWriter
{
public:
	LandscapePackWriter() = default;
	~LandscapePackWriter();
	// `firstCoarseLevel`: the tile mip the coarse world's heights are made of (the quadtree's tileLevels + 1); < 0 writes no coarse world.
	// `heightMinM` / `heightScaleM`: metres of a stored height 0 and of 65535 above it, kept in the header (0 scale = not said).
	bool begin(const std::string& path, const LandscapeGeometry& geometry, int tilesX, int tilesZ, int firstCoarseLevel = 4,
	           float heightMinM = 0.0f, float heightScaleM = 0.0f);
	// `blob` is an encodeLandscapeTile() result; its geometry has to be the pack's. `coarse`: this tile's share of the coarse
	// world (landscapeCoarseSampleOf); without it the writer decodes the blob to get it, which costs a tile decode.
	bool add(LandscapeTileKey key, const std::vector<uint8_t>& blob, const LandscapeCoarseSample* coarse = nullptr);
	// The bodies of water the tiles' owner ids name. Before finish(); none = no table, and a reader sees a world without water.
	void setWaterTable(const LandscapeWaterTable& table) { m_water = table; m_hasWater = true; }
	// The baked HLOD proxies of the entity cells. Before finish(); an empty table writes nothing.
	void setHlodTable(const LandscapeHlodTable& table) { m_hlod = table; }
	// The baked far image. Before finish(); an empty table writes nothing.
	void setFarTable(const LandscapeFarTable& table) { m_far = table; }
	// How the coarse world is laid out: 0 = whole, n > 0 = in regions of n x n tiles, < 0 (the default) = whole up to
	// kLandscapePackWholeCoarseMaxTiles tiles a side and regions of kLandscapeCoarseRegionTiles beyond. Before finish().
	// shortcut: the writer still holds the whole coarse world until finish() (2.7 GB for 1000 km), write a region when its last tile
	// was added once worlds of that size are built.
	void setCoarseRegions(int regionTiles) { m_coarseRegionTiles = regionTiles; }
	bool finish();
	size_t tilesWritten() const { return m_written; }

private:
	std::ofstream         m_out;
	LandscapeGeometry     m_geometry;
	int                   m_tilesX = 0, m_tilesZ = 0;
	std::vector<uint64_t> m_offset;
	std::vector<uint32_t> m_size;
	uint64_t              m_pos = 0;
	size_t                m_written = 0;
	bool                  m_open = false;
	LandscapeCoarseLayout m_layout;
	float                 m_heightMinM = 0.0f, m_heightScaleM = 0.0f;
	bool                  m_withCoarse = false;
	LandscapeWaterTable   m_water;
	bool                  m_hasWater = false;
	LandscapeHlodTable    m_hlod;
	LandscapeFarTable     m_far;
	int                   m_coarseRegionTiles = -1;
	LandscapeCoarseWorld  m_coarse;     // grid 0 and the weights; the point-sampled grids are made when it is read
	std::vector<uint8_t>  m_coarseSeen; // per tile
};

// Reads a pack. The index stays in memory (12 bytes a tile: 460 KB for 100 km), the file stays open.
class LandscapePackSource final : public LandscapeTileSource
{
public:
	// Null for a file that is missing, not a pack, or whose index runs past its end.
	static std::shared_ptr<LandscapePackSource> open(const std::string& path, std::string* error = nullptr);
	~LandscapePackSource() override;

	const LandscapeGeometry& geometry() const override { return m_geometry; }
	int  tilesX() const override { return m_tilesX; }
	int  tilesZ() const override { return m_tilesZ; }
	bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const override;
	bool loadWater(LandscapeTileKey key, LandscapeTile& out) const override { return load(key, kLandscapeWaterOnly, out); }
	// Null for a pack that keeps its coarse world in regions (a world larger than a render window): ask coarseWindow.
	const LandscapeCoarseWorld* coarse() const override { return m_coarse.valid() ? &m_coarse : nullptr; }
	std::shared_ptr<const LandscapeCoarseWorld> coarseWindow(LandscapeTileKey origin, int tilesX, int tilesZ) const override;
	// Tiles a side of one coarse region, 0 for a pack that keeps the coarse world whole; and the tile mip the coarse heights are made of
	// (-1: the pack has no coarse world). What a rewrite of the pack hands its writer so the copy is laid out the same way.
	int  coarseRegionTiles() const { return m_regions.regionTiles; }
	int  coarseHeightLevel() const { return m_coarse.valid() ? m_coarse.heightLevel : m_regions.offset.empty() ? -1 : m_regions.heightLevel; }
	const LandscapeWaterTable* water() const override { return m_hasWater ? &m_water : nullptr; }
	const LandscapeHlodTable* hlod() const override { return m_hlod.cellCount() > 0 ? &m_hlod : nullptr; }
	const LandscapeFarTable* farImage() const override { return m_far.empty() ? nullptr : &m_far; }
	const std::vector<uint8_t>* farWaterMap() const override { return m_farWater.empty() ? nullptr : &m_farWater; }
	int  version() const { return m_version; }
	bool heightRange(float& minM, float& scaleM) const override { minM = m_heightMinM; scaleM = m_heightScaleM; return m_heightScaleM > 0.0f; }
	bool has(LandscapeTileKey key) const;
	// Stored bytes of a tile, 0 for none, and where in the file they start (for tools that read the file themselves).
	uint32_t storedSize(LandscapeTileKey key) const;
	uint64_t storedOffset(LandscapeTileKey key) const;
	// FNV-1a of a tile's stored bytes: changes when the tile does. 0 for no tile or a read error.
	uint64_t storedHash(LandscapeTileKey key) const;
	// The tile's blob as it is stored (an encodeLandscapeTile result), for a rewrite that copies it. False for no tile or a read error.
	bool readStored(LandscapeTileKey key, std::vector<uint8_t>& blob) const;
	// Bytes of the file without its tail sections (the cell HLOD table, the far image): where a rewrite of them starts.
	uint64_t coreSize() const { return m_coreSize; }
	// A number for THIS world's content: of the size, the geometry and the tile index (where every tile lies and how large it is stored,
	// which follows its content). The same after a copy of the file, another after the world was built again. Never 0.
	uint64_t identity() const { return m_identity; }

private:
	LandscapePackSource() = default;
	bool readAt(uint64_t offset, uint8_t* dst, size_t n) const;

	LandscapeGeometry     m_geometry;
	int                   m_tilesX = 0, m_tilesZ = 0;
	int                   m_version = 0;
	float                 m_heightMinM = 0.0f, m_heightScaleM = 0.0f;
	LandscapeCoarseWorld  m_coarse;
	LandscapeWaterTable   m_water;
	bool                  m_hasWater = false;
	LandscapeHlodTable    m_hlod;
	LandscapeFarTable     m_far;
	std::vector<uint8_t>  m_farWater;
	std::vector<uint64_t> m_offset;
	std::vector<uint32_t> m_size;
	uint64_t              m_fileSize = 0;
	uint64_t              m_coreSize = 0;
	uint64_t              m_identity = 1;
	struct CoarseRegions
	{
		int regionTiles = 0, regionsX = 0, regionsZ = 0, heightLevel = 0, weightLevel = 0;
		std::vector<uint64_t> offset;                 // of the region's height blob; the weight blob follows it
		std::vector<uint32_t> heightSize, weightSize;
	};
	CoarseRegions         m_regions;                  // empty: the coarse world is m_coarse, whole
	int                   m_fd = -1;                 // POSIX pread: no lock between workers
	mutable std::mutex    m_mutex;                   // Windows: one HANDLE, one reader at a time
	void*                 m_handle = nullptr;         // Windows HANDLE opened with FILE_SHARE_DELETE (see .cpp)
};

// The part of a coarse world that lies over tilesX x tilesZ tiles from `origin` (clipped to the world), as a coarse world of its own:
// grid 0 and the weights copied, the grids above sampled from the copy. With `origin` a multiple of 2^(grids - 1) cells (64 tiles is
// one for every world a runtime draws) they are the whole world's own samples.
LandscapeCoarseWorld landscapeCoarseCrop(const LandscapeCoarseWorld& coarse, LandscapeTileKey origin, int tilesX, int tilesZ);

// Puts these tiles' share into a coarse world again (grid 0 and the weights, then the point-sampled grids above): what an edited tile
// needs so the far levels show it. Tiles need the mips the coarse world is made of (LandscapeTile::buildMips). Keys outside are skipped.
void landscapeCoarsePatch(LandscapeCoarseWorld& coarse, const std::vector<std::pair<LandscapeTileKey, std::shared_ptr<const LandscapeTile>>>& tiles);

// Rewrites the tail sections of an existing pack in ONE copy of the file (written to a sibling, renamed over). For each of the three: null
// keeps what the pack has, an empty table removes the section, anything else replaces it. False (and the pack untouched) for a file that
// is not a pack or cannot be written beside.
bool landscapePackSetTails(const std::string& packPath, const LandscapeHlodTable* hlod, const LandscapeFarTable* farTable, std::string* error = nullptr,
                           const std::vector<uint8_t>* farWater = nullptr);

} // namespace HE
