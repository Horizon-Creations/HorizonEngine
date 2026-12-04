#include "HorizonScene/LandscapeRelief.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace HE
{

float LandscapeTileRelief::at(int level, int cellX, int cellZ, int hCells) const
{
	const std::vector<float>& v = levels[static_cast<size_t>(level - 1)];
	const int n = static_cast<int>(std::lround(std::sqrt(static_cast<double>(v.size()))));
	const int span = std::max(hCells / std::max(n, 1), 1);
	const int nx = std::clamp(cellX / span, 0, n - 1), nz = std::clamp(cellZ / span, 0, n - 1);
	return v[static_cast<size_t>(nz) * static_cast<size_t>(n) + static_cast<size_t>(nx)];
}

std::vector<float> landscapeLatticeRelief(const uint16_t* h, int dimX, int dimZ, int step, int nodeCells, int& nodesX, int& nodesZ)
{
	nodesX = nodesZ = 0;
	if (!h || dimX < 2 || dimZ < 2 || step < 1 || nodeCells < step) return {};
	const int cellsX = (dimX - 1 + step - 1) / step, cellsZ = (dimZ - 1 + step - 1) / step;
	nodesX = std::max((dimX - 1 + nodeCells - 1) / nodeCells, 1);
	nodesZ = std::max((dimZ - 1 + nodeCells - 1) / nodeCells, 1);
	// a sample past the raster's edge is the edge's (a node that reaches beyond the world is drawn clamped onto it)
	const auto at = [&](int x, int z) { return static_cast<int>(h[static_cast<size_t>(std::min(z, dimZ - 1)) * static_cast<size_t>(dimX) + static_cast<size_t>(std::min(x, dimX - 1))]); };
	std::vector<int> worst(static_cast<size_t>(nodesX) * static_cast<size_t>(nodesZ), 0);   // in steps * `step`: the interpolation stays whole numbers
	for (int cz = 0; cz < cellsZ; ++cz)
		for (int cx = 0; cx < cellsX; ++cx)
		{
			const int x0 = cx * step, z0 = cz * step;
			const int h00 = at(x0, z0), h10 = at(x0 + step, z0), h01 = at(x0, z0 + step), h11 = at(x0 + step, z0 + step);
			int w = 0;
			const int zEnd = std::min(step, dimZ - 1 - z0), xEnd = std::min(step, dimX - 1 - x0);
			for (int z = 0; z <= zEnd; ++z)
				for (int x = 0; x <= xEnd; ++x)
				{
					// The quad's diagonal runs from (0, 0) to (1, 1): one triangle holds x >= z, the other the rest.
					const int drawn = x >= z ? h00 * step + x * (h10 - h00) + z * (h11 - h10) : h00 * step + x * (h11 - h01) + z * (h01 - h00);
					w = std::max(w, std::abs(drawn - at(x0 + x, z0 + z) * step));
				}
			int& node = worst[static_cast<size_t>(std::min(z0 / nodeCells, nodesZ - 1)) * static_cast<size_t>(nodesX) + static_cast<size_t>(std::min(x0 / nodeCells, nodesX - 1))];
			node = std::max(node, w);
		}
	std::vector<float> out(worst.size());
	for (size_t i = 0; i < worst.size(); ++i) out[i] = static_cast<float>(worst[i]) / static_cast<float>(step);
	return out;
}

LandscapeTileRelief landscapeTileRelief(const LandscapeTile& tile, int patchCells, int maxLevel)
{
	LandscapeTileRelief out;
	const int hCells = tile.geometry.hCells, dim = hCells + 1;
	if (tile.heights.empty() || tile.heights[0].size() != static_cast<size_t>(dim) * dim || patchCells <= 0) return out;
	for (int level = 1; level <= maxLevel && (hCells >> level) >= 1 && (hCells % (1 << level)) == 0; ++level)
	{
		// a node larger than the tile: the tile is one node of it
		int nx = 0, nz = 0;
		out.levels.push_back(landscapeLatticeRelief(tile.heights[0].data(), dim, dim, 1 << level, std::min(patchCells << level, hCells), nx, nz));
	}
	return out;
}

} // namespace HE
