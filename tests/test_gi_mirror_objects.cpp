#include "doctest.h"

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <HorizonRendering/GiMirrorObjects.h>
#include <HorizonRendering/RenderWorld.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <memory>
#include <vector>

// Grass and figures in reflections: what only a reflection ray meets (docs/gi-rendering-gaps-2026-12-22.md, section 6).
// A mirror showed bare ground and no people before.

namespace
{
RenderObject plant(glm::vec3 at, bool castsShadow, bool ao, float radius = 0.5f)
{
	RenderObject o;
	o.transform       = glm::translate(glm::mat4(1.0f), at);
	o.castsShadow     = castsShadow;
	o.contributesAO   = ao;
	o.worldBounds.min = at - glm::vec3(radius);
	o.worldBounds.max = at + glm::vec3(radius);
	return o;
}
// Two bones: quad A on bone 0, quad B on bone 1, and one triangle that spans both.
SkeletalMeshAsset twoBones()
{
	SkeletalMeshAsset m;
	m.type     = HE::AssetType::SkeletalMesh;
	m.vertices = { 0,0,0,  1,0,0,  1,1,0,  0,1,0,   0,2,0,  1,2,0,  1,3,0,  0,3,0 };
	m.uvs.assign(16, 0.5f);
	m.indices  = { 0,1,2, 0,2,3,   4,5,6, 4,6,7,   3,2,4 };
	for (int v = 0; v < 8; ++v)
	{
		const uint32_t bone = v < 4 ? 0u : 1u;
		m.boneIDs.insert(m.boneIDs.end(), { bone, 1u - bone, 0u, 0u });
		m.boneWeights.insert(m.boneWeights.end(), { 0.8f, 0.2f, 0.0f, 0.0f });
	}
	return m;
}
} // namespace

TEST_CASE("Mirror-only plants: unshadowed ones and foliage clusters, not particles, not casters, not far ones")
{
	RenderWorld rw;
	rw.camera.position = glm::vec3(0.0f);
	rw.objects.push_back(plant({ 2, 0, 0 }, false, true));           // grass
	rw.objects.push_back(plant({ 3, 0, 0 }, true, true));            // a caster: in the scene already
	rw.objects.push_back(plant({ 4, 0, 0 }, false, false));          // a particle
	rw.objects.push_back(plant({ 200, 0, 0 }, false, true));         // too far
	rw.objects.push_back(plant({ 5, 0, 0 }, false, true, 30.0f));    // a water plane
	RenderObject glass = plant({ 6, 0, 0 }, false, true);
	glass.opacity = 0.3f;
	rw.objects.push_back(glass);

	auto store = std::make_shared<std::vector<glm::mat4>>();
	for (float x : { 10.0f, 20.0f, 500.0f }) store->push_back(glm::translate(glm::mat4(1.0f), { x, 0, 0 }));
	InstanceBlock block;
	block.matrices = store;
	block.count    = 3;
	RenderObject cluster = plant({ 10, 0, 0 }, true, true);
	cluster.worldBounds   = HE::AABB{};
	cluster.instanceBlock = 0;
	rw.instanceBlocks.push_back(block);
	rw.objects.push_back(cluster);

	ContentManager cm;
	HE::GiMirrorObjects mirror;
	mirror.collect(rw, &cm);
	REQUIRE(mirror.objects().size() == 3);
	std::vector<float> x;
	for (const RenderObject& o : mirror.objects()) { x.push_back(o.transform[3].x); CHECK(o.isCluster() == (x.back() > 5.0f)); }
	std::sort(x.begin(), x.end());
	CHECK(x == std::vector<float>{ 2.0f, 10.0f, 20.0f });

	// The camera moves on: chosen anew at once.
	rw.camera.position = glm::vec3(495.0f, 0.0f, 0.0f);
	mirror.collect(rw, &cm);
	REQUIRE(mirror.objects().size() == 1);
	CHECK(mirror.objects()[0].transform[3].x == 500.0f);
}

TEST_CASE("Mirror-only plants are capped, the nearest stay")
{
	RenderWorld rw;
	rw.camera.position = glm::vec3(0.0f);
	auto store = std::make_shared<std::vector<glm::mat4>>();
	const size_t n = HE::GiMirrorObjects::kMaxPlants * 2;
	for (size_t i = n; i-- > 0;) store->push_back(glm::translate(glm::mat4(1.0f), { 50.0f * static_cast<float>(i) / static_cast<float>(n), 0, 0 }));
	InstanceBlock block;
	block.matrices = store;
	block.count    = static_cast<uint32_t>(n);
	RenderObject cluster;
	cluster.instanceBlock = 0;
	rw.instanceBlocks.push_back(block);
	rw.objects.push_back(cluster);
	ContentManager cm;
	HE::GiMirrorObjects mirror;
	mirror.collect(rw, &cm);
	REQUIRE(mirror.objects().size() == HE::GiMirrorObjects::kMaxPlants);
	for (const RenderObject& o : mirror.objects()) CHECK(o.transform[3].x < 25.0f);
}

TEST_CASE("A figure is cut into one rigid piece per bone, placed by its bone")
{
	ContentManager cm;
	const HE::UUID mesh = cm.registerSkeletalMesh(twoBones());
	RenderWorld rw;
	rw.camera.position = glm::vec3(0.0f);
	SkinnedRenderObject s;
	s.meshAssetId  = mesh;
	s.transform    = glm::translate(glm::mat4(1.0f), { 5, 0, 0 });
	s.boneMatrices = { glm::mat4(1.0f), glm::translate(glm::mat4(1.0f), { 0, 7, 0 }) };
	rw.skinnedObjects.push_back(s);

	HE::GiMirrorObjects mirror;
	mirror.collect(rw, &cm);
	REQUIRE(mirror.objects().size() == 2);
	const RenderObject a = mirror.objects()[0], b = mirror.objects()[1];
	CHECK(a.transform[3].y == 0.0f);
	CHECK(b.transform[3].y == 7.0f);
	CHECK(b.transform[3].x == 5.0f);
	const StaticMeshAsset* pa = cm.getStaticMesh(a.meshAssetId);
	REQUIRE(pa);
	CHECK(pa->indices.size() == 9);    // its quad and the triangle across the joint
	CHECK(pa->vertices.size() == 15);  // four of its own, one of the neighbour's
	CHECK(pa->uvs.size() == 10);
	const StaticMeshAsset* pb = cm.getStaticMesh(b.meshAssetId);
	REQUIRE(pb);
	CHECK(pb->indices.size() == 9);

	// The pieces are made once.
	mirror.collect(rw, &cm);
	REQUIRE(mirror.objects().size() == 2);
	CHECK(mirror.objects()[0].meshAssetId == a.meshAssetId);

	// Too few matrices (an animation that is not there yet) = that piece is left out.
	rw.skinnedObjects[0].boneMatrices.resize(1);
	mirror.collect(rw, &cm);
	CHECK(mirror.objects().size() == 1);
}
