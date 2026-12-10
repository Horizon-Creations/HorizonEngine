// HE::splitRvtTilePatches (all five backends, Thema 355 step 27): the tile ground's patches a virtual texture serves are
// split QUADRANT by quadrant, so a flat km node that straddles the fine tier's edge gives the quarters inside to the tier.
#include "doctest.h"
#include <HorizonRendering/RvtTilePatches.h>

using namespace HE;

namespace
{
LandscapeRenderPatch patchAt(float x0, float z0, float size)
{
	LandscapeRenderPatch p;
	p.x0 = x0; p.z0 = z0; p.size = size;
	return p;
}
}

TEST_CASE("splitRvtTilePatches: a patch across the rectangle's edge gives the quarters inside, keeps the rest")
{
	LandscapeRenderFrame f;
	f.cameraRel = glm::vec3(-5000.0f);   // far from every patch: no native near view
	f.patches = { patchAt(0, 0, 1000), patchAt(5000, 5000, 1000), patchAt(500, 0, 1000) };
	std::vector<LandscapeRenderPatch> inside;
	splitRvtTilePatches(f, glm::dvec2(0, 0), glm::dvec2(1000, 1000), 0.0f, inside);

	REQUIRE(inside.size() == 2);
	CHECK(inside[0].x0 == 0.0f);   CHECK(inside[0].quadrants == 15);   // wholly inside
	CHECK(inside[1].x0 == 500.0f); CHECK(inside[1].quadrants == 0b0101);   // x 500..1000 = its left quarters (q & 1 == 0)
	REQUIRE(f.patches.size() == 2);
	CHECK(f.patches[0].x0 == 5000.0f); CHECK(f.patches[0].quadrants == 15);
	CHECK(f.patches[1].x0 == 500.0f);  CHECK(f.patches[1].quadrants == 0b1010);   // x 1000..1500 stays with the coarser tier
}

TEST_CASE("splitRvtTilePatches: the native near view and the floating origin")
{
	LandscapeRenderFrame f;
	f.uvOrigin = glm::dvec3(10000.0, 0.0, 0.0);   // patch corners are relative to it
	f.cameraRel = glm::vec3(50.0f, 0.0f, 50.0f);
	f.patches = { patchAt(0, 0, 100), patchAt(200, 0, 100) };
	std::vector<LandscapeRenderPatch> inside;
	splitRvtTilePatches(f, glm::dvec2(10000, 0), glm::dvec2(11000, 1000), 30.0f, inside);
	// the first lies under the camera (kept with the material), the second is served
	REQUIRE(inside.size() == 1);
	CHECK(inside[0].x0 == 200.0f);
	REQUIRE(f.patches.size() == 1);
	CHECK(f.patches[0].x0 == 0.0f);
	CHECK(f.patches[0].quadrants == 15);
}
