#include "doctest.h"
#include <HorizonRendering/FoliageGpuCull.h>
#include <glm/gtc/matrix_transform.hpp>
#include <functional>
#include <string>
#include <vector>

// GPU-driven step 25: the CPU half of the D3D12 foliage cull (the kernel and the buffers are the renderer's).

namespace
{
	// A view looking down -Z from the origin, 90 degrees, to 100 m.
	Frustum lookingDownZ()
	{
		return Frustum::fromViewProj(glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 100.0f));
	}
	HE::AABB boxAt(const glm::vec3& c)
	{
		HE::AABB b; b.expand(c - glm::vec3(1.0f)); b.expand(c + glm::vec3(1.0f)); return b;
	}
	// Two plants of a layer with two levels: one in front of the view (z = -20), one behind it (z = +20).
	struct Field
	{
		std::vector<glm::mat4> local{ glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, -20)), glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, 20)) };
		FoliageGpuLayer rec;
		HE::FoliageCullLayer layer;
		Field()
		{
			rec.levels = 2; rec.from[1] = 50.0f; rec.refScale = 1.0f; rec.parentYScale = 1.0f; rec.drawDistanceSq = 1.0e8f;
			rec.local = &local;
			layer.rec = &rec; layer.slot0 = 2;   // this layer's levels are slots 2 and 3 of 4
			layer.pscale = 1.0f;
			for (glm::vec4& s : layer.sph) s = glm::vec4(0, 0, 0, 1.0f);   // unit sphere at the plant's origin
		}
	};
}

TEST_CASE("planFoliageCull: the views a job's box meets and what a slot can get")
{
	Field f;
	FoliageGpuJob inView;  inView.first = 0; inView.count = 1; inView.level = 0; inView.keep[0] = 1; inView.bounds = boxAt({ 0, 0, -20 });
	FoliageGpuJob behind;  behind.first = 1; behind.count = 1; behind.level = 0; behind.keep[0] = 1; behind.bounds = boxAt({ 0, 0, 20 });
	FoliageGpuJob open;    open.first = 0; open.count = 2; open.level = -1; open.levelMask = 0b11; open.keep[0] = 2; open.keep[1] = 1;   // no box: always
	f.rec.jobs = { inView, behind, open };
	f.rec.jobs[0].castsShadow = true;

	const Frustum views[1] = { lookingDownZ() };
	std::vector<uint32_t> mask; std::vector<uint64_t> cap;
	HE::planFoliageCull({ &f.layer, 1 }, views, 4, false, mask, cap);
	REQUIRE(mask.size() == 3);
	CHECK(mask[0] == 1u);
	CHECK(mask[1] == 0u);   // behind the camera
	CHECK(mask[2] == 1u);   // an invalid box is never culled
	CHECK(cap[2] == 1 + 2);   // slot 2 = level 0: the first job, and the straddler's keep
	CHECK(cap[3] == 1);       // level 1: the straddler's keep only

	HE::planFoliageCull({ &f.layer, 1 }, views, 4, /*shadow=*/true, mask, cap);
	CHECK(mask[0] == 1u);
	CHECK(mask[2] == 0u);   // a job that does not cast is in no shadow view
}

TEST_CASE("foliageCullKey: equal for the same jobs, different for anything the planner or the tables read")
{
	Field f;
	FoliageGpuJob j; j.first = 0; j.count = 2; j.level = -1; j.levelMask = 0b11; j.keep[0] = 2; j.keep[1] = 2; j.bounds = boxAt({ 0, 0, -20 });
	f.rec.jobs = { j, j };
	f.rec.jobs[1].first = 2;
	auto keyOf = [&] { std::vector<uint32_t> w{ 7u }; HE::foliageCullKey({ &f.layer, 1 }, w); return w; };

	const std::vector<uint32_t> base = keyOf();
	CHECK(base.front() == 7u);   // the backend's words stay in front
	CHECK(keyOf() == base);
	FoliageGpuLayer copy = f.rec;   // the extract hands over a rebuilt record with the same content on a standing camera
	f.layer.rec = &copy;
	CHECK(keyOf() == base);

	// Every field in turn: a key that missed one would keep a stale cull when only that field moved.
	const std::vector<std::pair<const char*, std::function<void()>>> edits = {
		{ "job first",       [&] { copy.jobs[1].first = 3; } },
		{ "job count",       [&] { copy.jobs[1].count = 1; } },
		{ "job level",       [&] { copy.jobs[1].level = 1; } },
		{ "job levelMask",   [&] { copy.jobs[1].levelMask = 1; } },
		{ "job castsShadow", [&] { copy.jobs[1].castsShadow = true; } },
		{ "job had",         [&] { copy.jobs[1].had = 1; } },
		{ "job bounds",      [&] { copy.jobs[1].bounds.max.y += 1.0f; } },
		{ "job keep",        [&] { copy.jobs[1].keep[1] = 1; } },
		{ "job added",       [&] { copy.jobs.push_back(j); } },
		{ "layer slot0",     [&] { f.layer.slot0 = 0; } },
		{ "layer pscale",    [&] { f.layer.pscale = 2.0f; } },
		{ "layer sphere",    [&] { f.layer.sph[1].w = 3.0f; } },
		{ "parent",          [&] { copy.parent[3].x = 1.0f; } },
		{ "camera",          [&] { copy.camera.z = 1.0f; } },
		{ "draw distance",   [&] { copy.drawDistanceSq = 1.0f; } },
		{ "refScale",        [&] { copy.refScale = 2.0f; } },
		{ "parentYScale",    [&] { copy.parentYScale = 2.0f; } },
		{ "hysteresis",      [&] { copy.hysteresis = 1.0f; } },
		{ "levels",          [&] { copy.levels = 1; } },
		{ "level start",     [&] { copy.from[1] = 60.0f; } },
	};
	for (const auto& [what, edit] : edits)
	{
		copy = f.rec; f.layer = HE::FoliageCullLayer{ &copy, 2, 1.0f, {} };
		for (glm::vec4& s : f.layer.sph) s = glm::vec4(0, 0, 0, 1.0f);
		REQUIRE(keyOf() == base);   // the baseline again before each edit
		edit();
		CHECK_MESSAGE(keyOf() != base, (std::string("a change of the ") + what + " is not in the key"));
	}
}

TEST_CASE("expectFoliageCounts: the straddler's level, thinning and the plant's own sphere")
{
	Field f;
	f.rec.camera = glm::vec3(0.0f);
	FoliageGpuJob j; j.first = 0; j.count = 2; j.level = -1; j.levelMask = 0b11; j.keep[0] = 2; j.keep[1] = 2;
	f.rec.jobs = { j };
	const Frustum views[1] = { lookingDownZ() };
	std::vector<uint32_t> mask, expect; std::vector<uint64_t> cap; uint32_t held = 0;
	HE::planFoliageCull({ &f.layer, 1 }, views, 4, false, mask, cap);
	HE::expectFoliageCounts({ &f.layer, 1 }, views, mask, 4, expect, held);
	REQUIRE(expect.size() == 4);
	// Both plants are 20 m away: level 0 (the next level starts at 50). The one behind the camera fails the sphere test.
	CHECK(expect[2] == 1);
	CHECK(expect[3] == 0);
	CHECK(held == 0);

	f.layer.pscale = -1.0f;   // the plant test off: the job's box alone (none here)
	HE::expectFoliageCounts({ &f.layer, 1 }, views, mask, 4, expect, held);
	CHECK(expect[2] == 2);
}
