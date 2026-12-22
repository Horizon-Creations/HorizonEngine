// HE::posedSkinBounds (gpu-driven step 9): the box the skinned depth draws are culled by must hold every posed vertex.
#include "doctest.h"
#include <HorizonRendering/SkinBounds.h>
#include <glm/gtc/matrix_transform.hpp>

TEST_CASE("posedSkinBounds holds every vertex a weighted pose can reach")
{
	HE::AABB bind;
	bind.expand(glm::vec3(-0.5f, 0.0f, -0.5f));
	bind.expand(glm::vec3(0.5f, 2.0f, 0.5f));
	// Two bones: rest, and bent 90 degrees about z around the column's middle (the SKINTEST witness's pose).
	const glm::mat4 bend = glm::translate(glm::mat4(1.0f), glm::vec3(0, 1, 0))
	                     * glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0, 0, 1))
	                     * glm::translate(glm::mat4(1.0f), glm::vec3(0, -1, 0));
	const std::vector<glm::mat4> pal = { glm::mat4(1.0f), bend };
	const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(10, 0, -6));
	const HE::AABB box = HE::posedSkinBounds(bind, pal, world);
	REQUIRE(box.isValid());
	for (int c = 0; c < 8; ++c)
		for (float w : { 0.0f, 0.25f, 0.5f, 1.0f })
		{
			const glm::vec3 p((c & 1) ? 0.5f : -0.5f, (c & 2) ? 2.0f : 0.0f, (c & 4) ? 0.5f : -0.5f);
			const glm::mat4 skin = (1.0f - w) * pal[0] + w * pal[1];
			const glm::vec3 q = glm::vec3(world * skin * glm::vec4(p, 1.0f));
			CHECK(q.x >= box.min.x - 1e-4f); CHECK(q.x <= box.max.x + 1e-4f);
			CHECK(q.y >= box.min.y - 1e-4f); CHECK(q.y <= box.max.y + 1e-4f);
			CHECK(q.z >= box.min.z - 1e-4f); CHECK(q.z <= box.max.z + 1e-4f);
		}
	// The bent tip reaches x = 10 - 1 (the column's top swung to the left of its base): not in the bind-pose box.
	CHECK(box.min.x <= 9.0f + 1e-4f);
	// An unknown bind box stays invalid: never culled.
	CHECK_FALSE(HE::posedSkinBounds(HE::AABB{}, pal, world).isValid());
}
