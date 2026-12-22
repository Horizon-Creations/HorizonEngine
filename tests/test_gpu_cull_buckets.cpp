#include "doctest.h"
#include <HorizonRendering/FrustumCuller.h>
#include <HorizonRendering/GpuCullBuckets.h>
#include <HorizonRendering/GpuScene.h>
#include <HorizonRendering/RenderWorld.h>
#include <glm/gtc/matrix_transform.hpp>
#include <unordered_map>

// GPU-driven step 23: which objects a GPU cull's buckets take. Backend-free (the D3D12 cull and its draws are the renderer's).

namespace
{
	// 12 objects on a line, three meshes {1,1} {1,2} {1,3}; object i has a second tint when i % 4 == 3.
	struct Scene
	{
		RenderWorld         world;
		HE::GpuSceneMirror  mirror;
		std::unordered_map<HE::UUID, HE::GpuMeshEntry> cache;

		Scene()
		{
			world.objects.resize(14);   // two objects past the mesh prefix
			for (uint32_t i = 0; i < 12; ++i)
			{
				RenderObject& o = world.objects[i];
				o.entityId        = 100 + i;
				o.meshAssetId     = HE::UUID{ 1, 1 + (i % 3) };
				o.materialAssetId = HE::UUID{ 2, 1 + (i % 2) };
				o.transform       = glm::translate(glm::mat4(1.0f), glm::vec3(float(i) * 10.0f, 0.0f, 0.0f));
				o.worldBounds.expand(glm::vec3(float(i) * 10.0f - 0.5f));
				o.worldBounds.expand(glm::vec3(float(i) * 10.0f + 0.5f));
				if (i % 4 == 3) o.instanceTint = glm::vec4(1.0f, 0.5f, 0.5f, 1.0f);
			}
			world.meshObjectCount = 12;
			world.objectsAllDirty = true;
			world.walkSerial      = 1;
			mirror.update(world);
			cache = { { HE::UUID{ 1, 1 }, { 0, 36, 0, 0 } }, { HE::UUID{ 1, 2 }, { 36, 6, 24, 0 } } };   // {1,3} not in the pool
			mirror.resolveMeshes([this](const HE::UUID& id, HE::GpuMeshEntry& e, HE::UUID& material, bool& coming) {
				const auto it = cache.find(id);
				if (it == cache.end()) return false;
				e = it->second; material = HE::UUID{}; coming = false;
				return true;
			});
		}
	};
}

TEST_CASE("GpuCullBuckets: a shadow bucket per mesh, a mesh outside the pool and a non-caster")
{
	Scene s;
	s.world.objects[4].castsShadow = false;   // mesh {1,2}: not a caster
	HE::CullBuckets b;
	HE::buildShadowBuckets(s.world, s.mirror.instances(), s.mirror.meshes(), b);

	CHECK(b.buckets == 2);                       // {1,1} and {1,2}; {1,3} is not resident
	CHECK(b.bucketOf.size() == 12);
	CHECK(b.bucketOf[0] == b.bucketOf[3]);        // same mesh, same bucket
	CHECK(b.bucketOf[0] != b.bucketOf[1]);
	CHECK(b.bucketOf[4] == HE::kNoBucket);        // a non-caster belongs to nobody ...
	CHECK(b.cpuPrefix == std::vector<uint32_t>{ 2, 5, 8, 11 });   // ... and a caster of the missing mesh to the CPU
	CHECK(b.bucketCount[b.bucketOf[0]] == 4);
	CHECK(b.bucketCount[b.bucketOf[1]] == 3);
	CHECK(b.bucketBase[0] == 0);
	CHECK(b.bucketBase[1] == b.bucketCount[0]);
	CHECK(b.bucketed == 7);
	CHECK(b.bucketRep[b.bucketOf[1]] == 1);
}

TEST_CASE("GpuCullBuckets: a Masked caster stays on the CPU when the backend draws it through its mask")
{
	Scene s;
	s.world.objects[0].maskedShadow = true;   // mesh {1,1}
	HE::CullBuckets solid, masked;
	HE::buildShadowBuckets(s.world, s.mirror.instances(), s.mirror.meshes(), solid);
	HE::buildShadowBuckets(s.world, s.mirror.instances(), s.mirror.meshes(), masked, /*maskedToCpu=*/true);

	CHECK(solid.bucketOf[0] != HE::kNoBucket);   // drawn solid, as a backend without masked shadows does
	CHECK(masked.bucketOf[0] == HE::kNoBucket);
	CHECK(masked.cpuPrefix.front() == 0);        // the CPU draws it, in sorted order with the other CPU casters
	CHECK(masked.bucketed == solid.bucketed - 1);
	CHECK(masked.bucketOf[3] != HE::kNoBucket);       // its mesh-mates stay in one bucket (numbered by first sight, so not the same index)
	CHECK(masked.bucketOf[3] == masked.bucketOf[6]);
	CHECK(masked.bucketCount[masked.bucketOf[3]] == 3);
}

TEST_CASE("GpuCullBuckets: a camera bucket is what GeometryPass batches by")
{
	Scene s;
	HE::CullBuckets b;
	HE::buildCameraBuckets(s.world, s.mirror.instances(), s.mirror.meshes(), [](const RenderObject&) { return true; }, b);
	// Mesh {1,1}: objects 0,3,6,9; materials alternate with i % 2, the tint changes at i % 4 == 3 -> {0,6} {3,9} are tinted
	// apart ... every bucket holds objects that agree on mesh, material, tint and the shadow opt-out.
	REQUIRE(b.buckets > 2);
	for (uint32_t i = 0; i < 12; ++i)
	{
		if (b.bucketOf[i] == HE::kNoBucket) continue;
		const RenderObject& rep = s.world.objects[b.bucketRep[b.bucketOf[i]]];
		const RenderObject& o   = s.world.objects[i];
		CHECK(o.meshAssetId == rep.meshAssetId);
		CHECK(o.materialAssetId == rep.materialAssetId);
		CHECK(o.instanceTint == rep.instanceTint);
	}
	uint32_t sum = 0;
	for (uint32_t c : b.bucketCount) sum += c;
	CHECK(sum == b.bucketed);
	CHECK(b.bucketed + b.cpuPrefix.size() == 12);   // every prefix object is on one list

	s.world.objects[0].receivesShadow = false;      // the shadow opt-out splits a bucket
	HE::CullBuckets c;
	HE::buildCameraBuckets(s.world, s.mirror.instances(), s.mirror.meshes(), [](const RenderObject&) { return true; }, c);
	CHECK(c.buckets == b.buckets + 1);

	HE::CullBuckets d;   // a predicate that refuses: the CPU keeps the object
	HE::buildCameraBuckets(s.world, s.mirror.instances(), s.mirror.meshes(),
	                       [](const RenderObject& o) { return o.entityId != 101; }, d);
	CHECK(d.bucketOf[1] == HE::kNoBucket);
	CHECK(std::find(d.cpuPrefix.begin(), d.cpuPrefix.end(), 1u) != d.cpuPrefix.end());
}

TEST_CASE("GpuCullBuckets: the CPU's count of what a frustum sees in buckets")
{
	Scene s;
	HE::CullBuckets b;
	HE::buildShadowBuckets(s.world, s.mirror.instances(), s.mirror.meshes(), b);
	// The objects sit on the diagonal (x = y = z = 10 i): a box [-5, 55]^3 holds objects 0..5.
	const glm::mat4 vp = glm::ortho(-5.0f, 55.0f, -5.0f, 55.0f, -55.0f, 5.0f);
	FrustumCuller culler;
	std::vector<uint8_t> vis;
	// objects 0..5, minus the CPU's ones (2 and 5: mesh {1,3}) -> 0,1,3,4
	CHECK(HE::countVisibleBucketed(culler, s.world, vp, b, vis) == 4);
	CHECK(HE::countVisibleBucketed(culler, s.world, glm::ortho(200.0f, 201.0f, 200.0f, 201.0f, -201.0f, -200.0f), b, vis) == 0);
}
