#pragma once
#include "HorizonScene/LandscapeSource.h"

#include <ContentManager/Assets.h>
#include <JobSystem/JobSystem.h>
#include <glm/vec3.hpp>

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace HE
{

// ── Flat water beyond the water region (docs/landscape-far-water-design-2026-12-23.md) ─────────────────────────────
// LandscapeWater builds the water of a region of 2 x 2 km around the camera. This is the rest of the world's: once per landscape a
// background job reads every tile's water and keeps, per cell of 32 m, the body that owns it. From that map the world's flat bodies are
// meshed in blocks of 16 x 16 tiles, coarse where the water is wide. LandscapeWorldProxies draws a block as one entity with the engine's
// water material, so the far water is shaded by exactly what shades the near water and nothing changes at the border but the mesh.
//
// A cell is wet when any part of it is: the sheet reaches up to a cell under the bank, and the ground hides it there (the visible coast is
// where the ground comes up through it). Left out: streams (they follow the ground), bodies with fewer than kFarWaterMinCells cells that are
// water all over (a river reach: the far ground does not resolve its bed), and the tiles of the region (the hole).
struct LandscapeFarWaterHole
{
	LandscapeTileKey origin;
	int              n = 0;   // tiles a side, 0 = no hole
	bool operator==(const LandscapeFarWaterHole& o) const { return n == o.n && (n == 0 || origin == o.origin); }
	bool contains(int x, int z) const { return x >= origin.x && x < origin.x + n && z >= origin.z && z < origin.z + n; }
};

class LandscapeFarWater
{
public:
	static constexpr float  kFarWaterCellM = 32.0f;
	static constexpr int    kFarWaterBlockTiles = 16;
	static constexpr size_t kFarWaterMinCells = 16;

	explicit LandscapeFarWater(ThreadPool* pool = nullptr) : m_pool(pool ? pool : &globalPool()) {}
	~LandscapeFarWater() { clear(); }
	LandscapeFarWater(const LandscapeFarWater&) = delete;
	LandscapeFarWater& operator=(const LandscapeFarWater&) = delete;

	// Main thread, once a frame. Starts reading when it sees a source with water, takes the map when it is complete, then follows edits.
	// A world the region covers whole is never read.
	void update(const std::shared_ptr<const LandscapeTileSource>& source, const LandscapeWaterTable* table);
	// An edit committed these tiles to the source: read again at the next update().
	void tilesChanged(const std::vector<LandscapeTileKey>& keys);
	void clear();

	// 0 until the map is complete, then another number whenever a block may look different.
	uint64_t revision() const { return m_revision; }
	int blocksX() const { return m_ready ? (m_source->tilesX() + kFarWaterBlockTiles - 1) / kFarWaterBlockTiles : 0; }
	int blocksZ() const { return m_ready ? (m_source->tilesZ() + kFarWaterBlockTiles - 1) / kFarWaterBlockTiles : 0; }
	// The block's sheets without the hole, vertices relative to `centre` (absolute metres). False: no water in it. Two triangles never
	// overlap, and every edge inside the far water, also between two blocks made with the same hole, has a triangle on both sides with
	// the same two ends. A block's outer vertices depend on the tiles next to it: a changed hole concerns the blocks within one tile of it.
	bool blockMesh(int blockX, int blockZ, const LandscapeFarWaterHole& hole, StaticMeshAsset& out, glm::dvec3& centre) const;

	// The map of a finished world as bytes, for the pack an export ships (landscapePackSetTails): a source that hands them out
	// (LandscapeTileSource::farWaterMap) is not read, and its far water is there in the first frame. Reads every tile, on all workers.
	// Empty: the world has no water, or the region covers it. Little endian:
	//   u32 version (1)  u32 tilesX  u32 tilesZ  u32 cells a tile side, then per tile, row-major:
	//   u16 n (0 dry, 1 = one body all over, else cells x cells)  n x u16 body  u16 m  m x { u16 body  u16 cells that are its water all over }
	static std::vector<uint8_t> bakeMap(const LandscapeTileSource& source);

private:
	struct Tile
	{
		std::vector<uint16_t> owner;                       // empty = dry, one entry = that body all over, else cells x cells
		std::vector<std::pair<uint16_t, uint16_t>> full;   // body, how many cells are its water all over
		bool operator==(const Tile&) const = default;
	};
	struct Scan
	{
		std::shared_ptr<const LandscapeTileSource> source;
		std::vector<Tile>  tiles;
		std::atomic<int>   rowsLeft{ 0 };
		std::atomic<int>   running{ 0 };
		std::atomic<bool>  closed{ false };
	};
	static bool needed(const LandscapeTileSource& source);   // the world is larger than the region
	static int  cellsPerTile(const LandscapeGeometry& g);
	static Tile readTile(const LandscapeTileSource& source, LandscapeTileKey key, int cells);
	static bool readMap(const std::vector<uint8_t>& bytes, const LandscapeTileSource& source, std::vector<Tile>& out);
	void refreshLevels();

	ThreadPool*                                m_pool;
	std::shared_ptr<const LandscapeTileSource> m_source;
	std::shared_ptr<Scan>                      m_scan;
	CancelToken                                m_token;
	std::vector<Tile>                          m_tiles;
	std::vector<LandscapeTileKey>              m_dirty;
	const LandscapeWaterTable*                 m_table = nullptr;
	std::map<uint16_t, float>                  m_levels;      // the bodies that are drawn far
	int                                        m_cells = 0;   // cells a tile side, a power of two
	uint64_t                                   m_revision = 0;
	uint64_t                                   m_nextRevision = 1;
	bool                                       m_ready = false;
};

} // namespace HE
