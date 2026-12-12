#include "doctest.h"
#include <HorizonRendering/GeometryPool.h>
#include <random>

// GPU-driven step 5: the shared vertex/index pool. Ranges never overlap, a freed range comes back only after the
// frames in flight, a full pool grows instead of failing, and churn (sculpt, cell streaming) plateaus.

namespace
{
	bool overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }
}

TEST_CASE("GeometryPool: aligned, disjoint ranges; growth keeps the old ones")
{
	HE::GeometryPool pool(1024, 512);
	std::vector<HE::GeometryPool::Range> rs;
	for (int i = 0; i < 40; ++i) rs.push_back(pool.allocate(96 + 32 * (i % 5), 36 + 12 * (i % 3)));
	CHECK(pool.vertexCapacity() > 1024);   // it grew
	CHECK(pool.indexCapacity() > 512);
	for (size_t i = 0; i < rs.size(); ++i)
	{
		CHECK(rs[i].vbOffset % HE::GeometryPool::kVertexAlign == 0);
		CHECK(rs[i].ibOffset % HE::GeometryPool::kIndexAlign == 0);
		CHECK(rs[i].vbOffset + rs[i].vbBytes <= pool.vertexCapacity());
		CHECK(rs[i].baseVertex() * HE::GeometryPool::kVertexAlign == rs[i].vbOffset);
		for (size_t j = 0; j < i; ++j)
		{
			CHECK_FALSE(overlap(rs[i].vbOffset, rs[i].vbBytes, rs[j].vbOffset, rs[j].vbBytes));
			CHECK_FALSE(overlap(rs[i].ibOffset, rs[i].ibBytes, rs[j].ibOffset, rs[j].ibBytes));
		}
	}
	CHECK_FALSE(pool.allocate(0, 12).valid());
}

TEST_CASE("GeometryPool: a released range is reused only after its frames in flight, and neighbours coalesce")
{
	HE::GeometryPool pool(4096, 4096);
	const auto a = pool.allocate(1024, 1024);
	const auto b = pool.allocate(1024, 1024);
	pool.release(a, 2);
	pool.release(b, 2);
	CHECK(pool.allocate(2048, 2048).vbOffset >= 2048);   // a and b still in flight
	pool.tick();
	CHECK(pool.pendingReleases() == 2);
	pool.tick();
	CHECK(pool.pendingReleases() == 0);
	const auto c = pool.allocate(2048, 2048);   // a + b merged back into one range at the start
	CHECK(c.vbOffset == 0);
	CHECK(c.ibOffset == 0);
}

TEST_CASE("GeometryPool: 60 s of sculpt-like churn plateaus instead of growing")
{
	HE::GeometryPool pool(1 << 20, 1 << 20);
	std::mt19937 rng(3);
	std::vector<HE::GeometryPool::Range> live;
	for (int i = 0; i < 64; ++i) live.push_back(pool.allocate(32 * (100 + rng() % 400), 4 * (300 + rng() % 900)));
	uint64_t capAfterWarm = 0;
	for (int frame = 0; frame < 3600; ++frame)   // 60 s at 60 fps: a few chunks replaced every frame
	{
		for (int k = 0; k < 3; ++k)
		{
			const size_t i = rng() % live.size();
			pool.release(live[i], 3);
			live[i] = pool.allocate(32 * (100 + rng() % 400), 4 * (300 + rng() % 900));
		}
		pool.tick();
		if (frame == 600) capAfterWarm = pool.vertexCapacity() + pool.indexCapacity();
	}
	CHECK(pool.vertexCapacity() + pool.indexCapacity() == capAfterWarm);
	MESSAGE("high water ", pool.highWater(), " capacity ", pool.vertexCapacity() + pool.indexCapacity());
}
