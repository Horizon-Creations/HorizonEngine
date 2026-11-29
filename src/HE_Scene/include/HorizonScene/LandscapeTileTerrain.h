#pragma once
#include "HorizonScene/Components/TerrainComponent.h"
#include "HorizonScene/LandscapeSource.h"
#include "HorizonScene/LandscapeTile.h"
#include "HorizonScene/LandscapeWaterData.h"

#include <functional>
#include <memory>

namespace HE
{

// ── A tile, seen as a TerrainComponent (Thema 326, step 3) ───────────────────────
// Foliage scatter, water fields (water::), shore clipping and every other piece of the single landscape take a TerrainComponent
// and read its size, heights and paint weights. A tile has exactly that data: a square of tileM metres, a height raster, up to
// twelve weight channels. So instead of teaching each of them about tiles, a tile is converted into a TerrainComponent that
// lives on the STACK of whoever works with it.
//
// NEVER put the result into a registry. A TerrainComponent in a registry is picked up by TerrainSystem (it builds chunk meshes), by
// the physics (an implicit height field body under the ground fields of LandscapePhysics) and by the render extractor's GI
// landscape table (four entries in all): all three would treat a tile as a landscape of its own.
//
// Local space of the result is the one of every TerrainComponent: centred, x and z in [-tileM / 2, tileM / 2]. `sculptHeights` hold
// absolute metres (heightMinM + stored * heightScaleM / 65535), so the terrain's world position has a y of 0 and height rules
// ("only above 300 m") judge the same numbers the renderer and the physics use. The weights are the tile's level 0, de-interleaved
// into the component's three pages (channels 0-3, 4-7, 8-11).
struct LandscapeTileTerrainParams
{
	float heightMinM = 0.0f;
	float heightScaleM = 3000.0f;
	// Mixed texture groups (LandscapeWorldComponent::mixBaseGroup): a region terrain made with a group here has groupMix on, so the
	// paint functions leave the share layers 8..11 alone and the group brush writes them. -1 = twelve paint layers.
	int   mixBaseGroup = -1;
};

// An empty-sized terrain (sizeX == 0) for a tile that cannot be represented: no level 0, or more height samples than a TerrainComponent
// can hold (kTerrainMaxResolution).
TerrainComponent landscapeTileTerrain(const LandscapeTile& tile, const LandscapeTileTerrainParams& params);

// The tile's centre in the absolute world: the terrain's local origin.
inline glm::dvec3 landscapeTileCentre(LandscapeTileKey key, const LandscapeGeometry& g)
{
	return { (key.x + 0.5) * static_cast<double>(g.tileM), 0.0, (key.z + 0.5) * static_cast<double>(g.tileM) };
}

// ── A square of tiles as ONE TerrainComponent (water) ─────────────────────────────
// Water sheets are built from the lattice of one water::Field (WaterMesh.h): a shore that runs across the border of two Fields would be
// contoured twice, from different cells on each side, and the two sheets would not meet. So water is built over a REGION of n x n
// resident tiles, as one terrain, and seams can only be at the region's border. The region carries
//   * heights: the tiles' level 0 side by side, (n * hCells + 1) squared; the border samples the tiles share are identical, so the assembly
//     is exact. A TerrainComponent holds at most kTerrainMaxResolution (1025) samples a side: n * hCells + 1 <= 1025, which is n <= 4
//     for the 256-cell tile (2 km). A larger n is refused.
//   * the paint weights, de-interleaved into the three pages, at n * wTexels;
//   * a water::Field of n * wTexels cells with the tiles' coverage and owner rasters and the pack's bodies that occur in it (ids global),
//     with the world's clip settings.
// Space is the terrain's: centred, x and z in [-n * tileM / 2, n * tileM / 2]; the centre in the absolute world is `centre`. Heights and
// body levels are absolute metres (the terrain sits at y = 0).
struct LandscapeRegionTerrain
{
	TerrainComponent terrain;
	LandscapeTileKey origin;        // the region's lowest tile (x, z)
	int              n = 0;         // tiles a side
	glm::dvec3       centre{ 0.0 }; // absolute world position of the terrain's local origin
	bool             hasWater = false;
	// The tiles' painted foliage density side by side (LandscapeTile::foliageDensity), foliageRes a side, laid over the terrain like
	// its weights. Always filled (255 where a tile has none), so a brush has something to paint into.
	std::vector<uint8_t> foliageDensity;
	uint32_t             foliageRes = 0;
	// The foliage layers' own masks over the region (LandscapeTile::foliageMasks side by side): one per id any tile of the
	// region carries, `side` = n x the tiles' side for that id, 255 where a tile has none. A layer nobody painted here is not
	// in the list: foliageMaskFor() makes it.
	std::vector<LandscapeFoliageMask> foliageMasks;
	// The region's mask of layer `id`, made (255 everywhere, `tileSide` texels a tile) when the region has none yet. Null for id 0.
	LandscapeFoliageMask* foliageMaskFor(uint8_t id, uint16_t tileSide)
	{
		if (id == 0 || tileSide == 0 || n < 1) return nullptr;
		for (LandscapeFoliageMask& m : foliageMasks)
			if (m.id == id) return &m;
		LandscapeFoliageMask m;
		m.id = id;
		m.side = static_cast<uint16_t>(tileSide * n);
		m.density.assign(static_cast<size_t>(m.side) * m.side, 255);
		foliageMasks.push_back(std::move(m));
		return &foliageMasks.back();
	}
};

// `tileAt` hands out the resident tile of a key (null when it is not in memory). False when any tile of the region is missing, `n` is
// out of range, or the heights would not fit a TerrainComponent. `waterTable` null: no Field is built (the terrain is heights and weights).
//
// A tile finer than 2 m between vertices (topic 355, step 7): `heightLevel` takes the heights from that mip of the tiles instead
// of level 0 (weights, foliage and water stay at their own raster, which does not follow the vertices), so a reader that wants
// the ground and not every vertex keeps its area and its cost: landscapeRegionLevel() below. `maxResolution` is what the caller
// can hold: a TerrainComponent that becomes meshes or a body 1025, a brush's region kLandscapeRegionMaxResolution.
inline constexpr uint32_t kLandscapeRegionMaxResolution = 4097;   // 4 tiles of 0.5 m, 67 MB of heights while a stroke is open
bool landscapeRegionTerrain(const std::function<std::shared_ptr<const LandscapeTile>(LandscapeTileKey)>& tileAt, LandscapeTileKey origin, int n,
                            const LandscapeTileTerrainParams& params, const LandscapeWaterTable* waterTable, LandscapeRegionTerrain& out,
                            int heightLevel = 0, uint32_t maxResolution = kTerrainMaxResolution);

// How many tiles a side cover `metres` of ground (at least 1), and the finest mip of them that fits `maxResolution` samples a side.
// For the default tile and 2048 m that is 4 tiles at level 0, as before; 0.5 m tiles are read at level 2, 128 m tiles 16 a side.
inline int landscapeRegionTiles(const LandscapeGeometry& g, float metres)
{
	return std::max(1, static_cast<int>(metres / g.tileM + 0.5f));
}
inline int landscapeRegionLevel(const LandscapeGeometry& g, int n, uint32_t maxResolution = kTerrainMaxResolution)
{
	int level = 0;
	while (level + 1 < g.heightLevels() && static_cast<uint32_t>(n) * static_cast<uint32_t>(g.hCells >> level) + 1u > maxResolution) ++level;
	return level;
}

} // namespace HE
