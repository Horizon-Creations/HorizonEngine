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

LandscapeTileRelief landscapeTileRelief(const LandscapeTile& tile, int patchCells, int maxLevel)
{
	LandscapeTileRelief out;
	const int hCells = tile.geometry.hCells, dim = hCells + 1;
	if (tile.heights.empty() || tile.heights[0].size() != static_cast<size_t>(dim) * dim || patchCells <= 0) return out;
	const uint16_t* h = tile.heights[0].data();
	for (int level = 1; level <= maxLevel && (hCells >> level) >= 1 && (hCells % (1 << level)) == 0; ++level)
	{
		const int step = 1 << level, cells = hCells >> level;
		const int n = std::max(hCells / (patchCells << level), 1), span = hCells / n;
		std::vector<int> worst(static_cast<size_t>(n) * n, 0);   // in steps * `step`, so the lattice's interpolation stays whole numbers
		for (int cz = 0; cz < cells; ++cz)
			for (int cx = 0; cx < cells; ++cx)
			{
				const int x0 = cx * step, z0 = cz * step;
				const int h00 = h[z0 * dim + x0], h10 = h[z0 * dim + x0 + step], h01 = h[(z0 + step) * dim + x0], h11 = h[(z0 + step) * dim + x0 + step];
				int w = 0;
				for (int z = 0; z <= step; ++z)
					for (int x = 0; x <= step; ++x)
					{
						// The quad's diagonal runs from (0, 0) to (1, 1): one triangle holds x >= z, the other the rest.
						const int drawn = x >= z ? h00 * step + x * (h10 - h00) + z * (h11 - h10) : h00 * step + x * (h11 - h01) + z * (h01 - h00);
						w = std::max(w, std::abs(drawn - static_cast<int>(h[(z0 + z) * dim + x0 + x]) * step));
					}
				int& node = worst[static_cast<size_t>(std::min(z0 / span, n - 1)) * n + static_cast<size_t>(std::min(x0 / span, n - 1))];
				node = std::max(node, w);
			}
		std::vector<float> lv(worst.size());
		for (size_t i = 0; i < worst.size(); ++i) lv[i] = static_cast<float>(worst[i]) / static_cast<float>(step);
		out.levels.push_back(std::move(lv));
	}
	return out;
}

} // namespace HE
