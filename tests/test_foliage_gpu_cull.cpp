#include "doctest.h"
#include <HorizonRendering/FoliageGpuCull.h>
#include <glm/gtc/matrix_transform.hpp>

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
