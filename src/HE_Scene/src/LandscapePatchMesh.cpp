#include "HorizonScene/LandscapePatchMesh.h"

namespace HE
{

LandscapePatchMesh LandscapePatchMesh::build(int cells)
{
	LandscapePatchMesh m;
	// The grid plus six skirt rows is (cells + 1) * (cells + 7) vertices, all of which a uint16 index must reach: 252 is the largest even count.
	if (cells < 2 || (cells & 1) || cells > 252) return m;
	m.cells = cells;
	const int half = cells / 2, stride = cells + 1;
	m.indices.reserve(static_cast<size_t>(cells) * cells * 6);
	for (int q = 0; q < 4; ++q)
	{
		const int i0 = (q & 1) * half, j0 = (q >> 1) * half;
		m.quadrantFirst[q] = static_cast<uint32_t>(m.indices.size());
		for (int j = j0; j < j0 + half; ++j)
			for (int i = i0; i < i0 + half; ++i)
			{
				const uint16_t v00 = static_cast<uint16_t>(j * stride + i), v10 = static_cast<uint16_t>(v00 + 1);
				const uint16_t v01 = static_cast<uint16_t>(v00 + stride), v11 = static_cast<uint16_t>(v01 + 1);
				// the "\" diagonal v00-v11
				m.indices.insert(m.indices.end(), { v00, v11, v10, v00, v01, v11 });
			}
		m.quadrantCount[q] = static_cast<uint32_t>(m.indices.size()) - m.quadrantFirst[q];
	}
	// The skirts: a wall under each of a quadrant's four sides, between the side's own vertices and their copies below.
	const int base = stride * stride;
	const auto surface = [&](int line, int t) { return static_cast<uint16_t>(line < 3 ? line * half * stride + t : t * stride + (line - 3) * half); };
	const auto below = [&](int line, int t) { return static_cast<uint16_t>(base + line * stride + t); };
	for (int q = 0; q < 4; ++q)
	{
		const int i0 = (q & 1) * half, j0 = (q >> 1) * half;
		m.skirtFirst[q] = static_cast<uint32_t>(m.skirtIndices.size());
		const int lines[4] = { j0 / half, j0 / half + 1, 3 + i0 / half, 3 + i0 / half + 1 };
		const int from[4] = { i0, i0, j0, j0 };
		for (int s = 0; s < 4; ++s)
			for (int t = from[s]; t < from[s] + half; ++t)
			{
				const uint16_t a = surface(lines[s], t), b = surface(lines[s], t + 1), a2 = below(lines[s], t), b2 = below(lines[s], t + 1);
				m.skirtIndices.insert(m.skirtIndices.end(), { a, b, b2, a, b2, a2 });
			}
		m.skirtCount[q] = static_cast<uint32_t>(m.skirtIndices.size()) - m.skirtFirst[q];
	}
	return m;
}

LandscapeMorphSource landscapeMorphSource(int i, int j)
{
	LandscapeMorphSource s;
	const bool oi = (i & 1) != 0, oj = (j & 1) != 0;
	if (!oi && !oj) return s;
	s.n = 2;
	if (oi && !oj) { s.aI = i - 1; s.aJ = j;     s.bI = i + 1; s.bJ = j; }
	else if (!oi && oj) { s.aI = i; s.aJ = j - 1; s.bI = i;     s.bJ = j + 1; }
	else { s.aI = i - 1; s.aJ = j - 1; s.bI = i + 1; s.bJ = j + 1; }
	return s;
}

} // namespace HE
