#pragma once
#include "HorizonScene/LandscapeTile.h"

#include <vector>

namespace HE
{

// ── How much relief a tile has that a coarser patch would lose (topic 355) ──
// The quadtree picks a patch's level by distance alone: flat sand is drawn with the same million vertices as a mountain,
// and seen flat those triangles are thinner than a pixel (every pixel's quad is shaded once per triangle touching it).
// This is the measure that lets the selection stop early: for every level L >= 1 and every node of that level inside the
// tile, the largest distance between the tile's level-0 heights and the surface a patch of level L draws there (the
// level-L lattice, each quad split along the patch mesh's diagonal, LandscapePatchMesh.h). It is a property of the
// data alone, never of the camera, so a node that is drawn coarse is drawn coarse from every distance: nothing pops.
//
// In stored height steps (uint16); times heightScaleM / 65535 for metres.
struct LandscapeTileRelief
{
	// levels[L - 1]: n x n values, n = nodes of level L along the tile's side (1 when a node is the tile or larger, then the
	// value is the whole tile's at that level).
	std::vector<std::vector<float>> levels;

	bool  has(int level) const { return level >= 1 && static_cast<size_t>(level) <= levels.size(); }
	// The node of `level` that holds the tile-local level-0 cell (cellX, cellZ).
	float at(int level, int cellX, int cellZ, int hCells) const;
};

// Levels 1..maxLevel, as far as the tile's raster goes (a level whose cell is larger than the tile is left out).
LandscapeTileRelief landscapeTileRelief(const LandscapeTile& tile, int patchCells, int maxLevel);

// The same measure over any raster of dimX x dimZ samples: the surface drawn from every `step`-th sample (each quad split along
// the patch mesh's diagonal) against all of them, the worst per node of `nodeCells` cells a side (nodesX x nodesZ values, in
// height steps). The tile's is this with the tile's level 0; the coarse world's (LandscapeRuntime, the levels above the tiles)
// is this with its finest grid, whose samples are the tiles' own at a coarser stride: all levels are one lattice.
std::vector<float> landscapeLatticeRelief(const uint16_t* heights, int dimX, int dimZ, int step, int nodeCells, int& nodesX, int& nodesZ);

} // namespace HE
