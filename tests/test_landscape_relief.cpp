// HE::landscapeTileRelief (topic 355): what a tile loses when it is drawn with a coarser patch, the measure that lets the
// quadtree keep flat ground coarse (LandscapeNodeFlat). And the skirts such a patch is drawn with.
#include "doctest.h"
#include <HorizonScene/LandscapePatchMesh.h>
#include <HorizonScene/LandscapeRelief.h>

#include <algorithm>
#include <set>

using namespace HE;

namespace
{
// The default tile: 256 cells of 2 m, 257 samples a side. A patch is 64 cells, so level 0 has 4 x 4 nodes in the tile,
// level 1 2 x 2, level 2 is the tile and level 3 a node of four tiles.
LandscapeTile tileOf(uint16_t (*height)(int x, int z))
{
	LandscapeTile t;
	t.geometry = LandscapeGeometry{};
	const int dim = t.geometry.hCells + 1;
	t.heights.assign(1, std::vector<uint16_t>(static_cast<size_t>(dim) * dim));
	for (int z = 0; z < dim; ++z)
		for (int x = 0; x < dim; ++x) t.heights[0][static_cast<size_t>(z) * dim + x] = height(x, z);
	return t;
}
} // namespace

TEST_CASE("landscape relief: a plane loses nothing at any level, in whole steps or not")
{
	const LandscapeTileRelief flat = landscapeTileRelief(tileOf([](int, int) { return uint16_t(1000); }), 64, 3);
	REQUIRE(flat.levels.size() == 3);
	CHECK(flat.levels[0].size() == 4);   // level 1: 2 x 2 nodes
	CHECK(flat.levels[1].size() == 1);   // level 2: the tile
	CHECK(flat.levels[2].size() == 1);   // level 3: the tile's share of a node of four
	for (const auto& lv : flat.levels)
		for (float e : lv) CHECK(e == 0.0f);

	// A slope of whole steps a cell, in x and across the quads' diagonal: every coarse triangle is the same plane.
	const LandscapeTileRelief slope = landscapeTileRelief(tileOf([](int x, int z) { return uint16_t(500 + 3 * x + 2 * z); }), 64, 3);
	for (const auto& lv : slope.levels)
		for (float e : lv) CHECK(e == 0.0f);

	// A slope of one step every three cells is rounded: no more than a step away from any coarse lattice.
	const LandscapeTileRelief gentle = landscapeTileRelief(tileOf([](int x, int) { return uint16_t(500 + (x + 1) / 3); }), 64, 3);
	for (const auto& lv : gentle.levels)
		for (float e : lv)
		{
			CHECK(e > 0.0f);
			CHECK(e <= 1.0f);
		}
}

TEST_CASE("landscape relief: a bump is found in the node it lies in, at every level that would lose it")
{
	// One sample 40 steps up at (37, 21): odd coordinates, so every coarser lattice misses it. It lies in the first node of
	// level 1 (cells 0..127) and nowhere else.
	const LandscapeTileRelief r = landscapeTileRelief(tileOf([](int x, int z) { return uint16_t(x == 37 && z == 21 ? 1040 : 1000); }), 64, 3);
	REQUIRE(r.levels.size() == 3);
	CHECK(r.levels[0][0] == doctest::Approx(40.0f));
	CHECK(r.levels[0][1] == 0.0f);
	CHECK(r.levels[0][2] == 0.0f);
	CHECK(r.levels[0][3] == 0.0f);
	CHECK(r.levels[1][0] == doctest::Approx(40.0f));
	CHECK(r.levels[2][0] == doctest::Approx(40.0f));
	// at(): the node that holds a level-0 cell
	CHECK(r.at(1, 10, 10, 256) == doctest::Approx(40.0f));
	CHECK(r.at(1, 200, 10, 256) == 0.0f);
	CHECK(r.at(3, 200, 200, 256) == doctest::Approx(40.0f));
	CHECK_FALSE(r.has(0));
	CHECK(r.has(3));
	CHECK_FALSE(r.has(4));

	// A sample ON the coarse lattice is drawn by it, but its neighbours are not on the surface it spans: the bump shows as the
	// error of the samples around it.
	const LandscapeTileRelief on = landscapeTileRelief(tileOf([](int x, int z) { return uint16_t(x == 64 && z == 64 ? 1040 : 1000); }), 64, 1);
	REQUIRE(on.levels.size() == 1);
	CHECK(on.levels[0][0] > 10.0f);
}

TEST_CASE("landscape patch mesh: the skirts hang from every side of every quadrant")
{
	const LandscapePatchMesh m = LandscapePatchMesh::build(64);
	const int grid = m.vertexCount();
	uint32_t next = 0;
	for (int q = 0; q < 4; ++q)
	{
		CHECK(m.skirtFirst[q] == next);
		CHECK(m.skirtCount[q] == 4u * 32u * 6u);   // four sides of 32 cells, two triangles each
		next += m.skirtCount[q];
		const int i0 = (q & 1) * 32, j0 = (q >> 1) * 32;
		std::set<int> lines;
		for (uint32_t k = m.skirtFirst[q]; k < m.skirtFirst[q] + m.skirtCount[q]; k += 3)
		{
			int above = 0, below = 0;
			for (int c = 0; c < 3; ++c)
			{
				const int v = m.skirtIndices[k + static_cast<uint32_t>(c)];
				REQUIRE(v < grid + 6 * 65);
				int i, j;
				if (v < grid) { i = v % 65; j = v / 65; ++above; }
				else
				{
					// the vertex shader's rule: line 0..2 = j of 0, 32, 64 and line 3..5 = i of 0, 32, 64, t along it
					const int line = (v - grid) / 65, t = (v - grid) % 65;
					i = line < 3 ? t : 32 * (line - 3);
					j = line < 3 ? 32 * line : t;
					lines.insert(line);
					++below;
				}
				// on one of the quadrant's four sides
				REQUIRE(i >= i0);
				REQUIRE(i <= i0 + 32);
				REQUIRE(j >= j0);
				REQUIRE(j <= j0 + 32);
				const bool onSide = i == i0 || i == i0 + 32 || j == j0 || j == j0 + 32;
				REQUIRE(onSide);
			}
			REQUIRE(above >= 1);   // a wall: it hangs from the grid
			REQUIRE(below >= 1);
		}
		CHECK(lines.size() == 4);
	}
	CHECK(next == m.skirtIndices.size());
}
