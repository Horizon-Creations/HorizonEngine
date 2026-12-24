#include "doctest.h"
#include <Renderer/IRenderer.h>
#include <HorizonScene/Components/HierarchyComponent.h>

#include <Math/AABB.h>
#include <HorizonRendering/FrameCull.h>
#include <HorizonRendering/FrustumCuller.h>
#include <HorizonRendering/OcclusionCuller.h>
#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/RenderWorld.h>
#include <HorizonRendering/CommandBuffer.h>
#include <HorizonRendering/SsaoKernel.h>
#include <HorizonRendering/SkyNoise3D.h>
#include <HorizonRendering/SkyEnvBake.h>
#include <HorizonRendering/WeatherParticleSeed.h>
#include <HorizonRendering/SkyFrameParams.h>
#include <HorizonRendering/LightPacking.h>
#include <HorizonRendering/GiLandscape.h>
#include <HorizonRendering/GiInstanceSurface.h>
#include <HorizonRendering/UnderwaterSurfaceShared.h>
#include <ContentManager/TextureArrayBuild.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <MaterialGraph/MaterialParamLimits.h>
#include <Physics/WaterWaves.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <ContentManager/DefaultAssets.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/EntityActive.h>
#include <HorizonScene/LODSystem.h>
#include "TestFsUtil.h"
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/LODComponent.h>
#include <HorizonScene/Components/SkeletalMeshComponent.h>
#include <HorizonScene/Components/LightComponent.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

TEST_CASE("RenderExtractor: real mesh bounds when a ContentManager is set, invalid (kept visible) otherwise")
{
	// A mesh whose real bounds are a 4-unit box (much bigger than the unit cube).
	ContentManager cm;
	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "big";
	mesh.indices = {0,1,2};
	mesh.boundsMin[0] = mesh.boundsMin[1] = mesh.boundsMin[2] = -2.0f;
	mesh.boundsMax[0] = mesh.boundsMax[1] = mesh.boundsMax[2] =  2.0f;
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("obj");
	world.registry().emplace<TransformComponent>(e, TransformComponent{}); // identity
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);

	// With the ContentManager, worldBounds should be the real 4-unit box.
	{
		RenderExtractor ex;
		ex.setContentManager(&cm);
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		CHECK(rw.objects[0].worldBounds.min.x == doctest::Approx(-2.0f));
		CHECK(rw.objects[0].worldBounds.max.x == doctest::Approx( 2.0f));
	}
	// Without a ContentManager the real bounds are unknown, so the object is left with
	// INVALID bounds — the conservative frustum culler then keeps it visible rather than
	// culling a large mesh against a tiny unit-cube proxy (the cause of in-view meshes
	// vanishing while streaming / on LOD swaps).
	{
		RenderExtractor ex;
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		CHECK_FALSE(rw.objects[0].worldBounds.isValid());
	}
}

TEST_CASE("FrustumCuller keeps objects with unknown (invalid) bounds visible")
{
	// A mesh whose real bounds aren't resolved yet must never be culled — otherwise a
	// large in-view mesh vanishes while streaming / mid LOD swap. The extractor leaves
	// such objects' worldBounds invalid; the culler must treat them as visible.
	RenderWorld rw;
	rw.camera.view       = glm::lookAt(glm::vec3(0,0,5), glm::vec3(0,0,0), glm::vec3(0,1,0));
	rw.camera.projection = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);

	RenderObject visibleBox;   // a valid box far off to the side → should be culled
	visibleBox.worldBounds.expand({ 900.0f, 900.0f, 0.0f });
	visibleBox.worldBounds.expand({ 901.0f, 901.0f, 1.0f });
	RenderObject unknown;       // invalid bounds (default) → must be kept visible
	rw.objects = { visibleBox, unknown };

	FrustumCuller culler;
	std::vector<uint8_t> vis;
	culler.cull(rw, vis);
	REQUIRE(vis.size() == 2);
	CHECK(vis[0] == 0u);   // valid box outside the frustum → culled
	CHECK(vis[1] == 1u);   // unknown/invalid bounds → kept visible
}

TEST_CASE("FrustumCuller over a compact bounds array answers exactly as over the objects")
{
	// The Metal passes cull a per-walk copy of the refined bounds (audit lever 7): same test,
	// 24 bytes per object instead of a RenderObject each. Boxes inside, outside, across the
	// planes and invalid ones, enough to go through the parallel chunks.
	RenderWorld rw;
	rw.camera.view       = glm::lookAt(glm::vec3(0, 2, 5), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
	rw.camera.projection = glm::perspective(glm::radians(60.0f), 1.6f, 0.1f, 80.0f);
	std::vector<HE::AABB> bounds;
	for (int i = 0; i < 5000; ++i)
	{
		RenderObject o;
		if (i % 97 != 0)   // every 97th stays invalid
		{
			const glm::vec3 c(float((i * 37) % 200) - 100.0f, float((i * 11) % 40) - 20.0f, -float((i * 53) % 150));
			o.worldBounds.expand(c);
			o.worldBounds.expand(c + glm::vec3(0.5f + float(i % 5)));
		}
		rw.objects.push_back(o);
		bounds.push_back(o.worldBounds);
	}
	FrustumCuller culler;
	const glm::mat4 vp = rw.camera.projection * rw.camera.view;
	std::vector<uint8_t> fromObjects, fromBounds;
	culler.cull(rw, vp, fromObjects);
	culler.cull(bounds, vp, fromBounds);
	CHECK(fromObjects == fromBounds);
	const size_t kept = static_cast<size_t>(std::count(fromBounds.begin(), fromBounds.end(), uint8_t(1)));
	CHECK(kept > 50u);
	CHECK(kept < 4950u);   // both answers occur, the comparison means something
}

TEST_CASE("FrameCull refines once per walk and every cull over it matches the objects")
{
	RenderWorld rw;
	rw.camera.view       = glm::lookAt(glm::vec3(0, 2, 5), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
	rw.camera.projection = glm::perspective(glm::radians(60.0f), 1.6f, 0.1f, 80.0f);
	for (int i = 0; i < 3000; ++i)
	{
		RenderObject o;
		o.meshAssetId = HE::UUID{ uint64_t(1 + i % 7), 1 };
		o.transform   = glm::translate(glm::mat4(1.0f), glm::vec3(float((i * 37) % 200) - 100.0f, float((i * 11) % 40) - 20.0f, -float((i * 53) % 150)));
		const glm::vec3 c(o.transform[3]);
		o.worldBounds.expand(c - glm::vec3(50.0f));   // the walk's coarse bound, bigger than the mesh
		o.worldBounds.expand(c + glm::vec3(50.0f));
		rw.objects.push_back(o);
	}
	const HE::AABB local{ glm::vec3(-0.5f), glm::vec3(0.5f) };
	int resolved = 0;
	auto localBounds = [&](const RenderObject& o) -> const HE::AABB*
	{
		++resolved;
		return o.meshAssetId.hi == 3 ? nullptr : &local;   // one mesh is not resolved yet
	};
	FrustumCuller culler;
	RenderSorter  sorter;
	FrameCull     fc;
	const glm::mat4 vp = rw.camera.projection * rw.camera.view;

	std::vector<uint8_t> coarse;
	fc.cull(culler, rw, /*walk=*/1, vp, coarse);   // nothing refined: the objects themselves
	CHECK(!fc.holds(rw, 1));

	fc.refine(rw, 1, localBounds);
	CHECK(resolved == 7);   // each of the 7 meshes asked once, not each of the 3000 objects
	CHECK(fc.holds(rw, 1));
	fc.refine(rw, 1, localBounds);                  // same walk: nothing to do
	CHECK(resolved == 7);   // each of the 7 meshes asked once, not each of the 3000 objects
	CHECK(!fc.holds(rw, 2));                        // another walk does not read the copy

	std::vector<uint8_t> viaCopy, viaObjects;
	fc.cull(culler, rw, 1, vp, viaCopy);
	culler.cull(rw, vp, viaObjects);
	CHECK(viaCopy == viaObjects);
	const size_t kept = static_cast<size_t>(std::count(viaCopy.begin(), viaCopy.end(), uint8_t(1)));
	const size_t keptCoarse = static_cast<size_t>(std::count(coarse.begin(), coarse.end(), uint8_t(1)));
	CHECK(kept < keptCoarse);                       // the refined bounds cull more than the walk's coarse ones

	HE::AABB box;
	for (const RenderObject& o : rw.objects) box.expand(o.worldBounds);
	const HE::AABB got = fc.sceneBox(rw, 1);
	CHECK(got.min == box.min);
	CHECK(got.max == box.max);

	fc.refine(rw, 2, localBounds);                  // a new walk starts over
	CHECK(resolved == 14);
	CHECK(fc.holds(rw, 2));
}

TEST_CASE("FrameCull keeps the camera cull for the frame, camera and variant that asked")
{
	RenderWorld rw;
	rw.camera.view       = glm::lookAt(glm::vec3(0, 2, 5), glm::vec3(0, 0, 0), glm::vec3(0, 1, 0));
	rw.camera.projection = glm::perspective(glm::radians(60.0f), 1.6f, 0.1f, 80.0f);
	rw.camera.position   = glm::vec3(0, 2, 5);
	for (int i = 0; i < 500; ++i)
	{
		RenderObject o;
		o.meshAssetId = HE::UUID{ uint64_t(1 + i % 5), 1 };
		o.transform   = glm::translate(glm::mat4(1.0f), glm::vec3(float((i * 37) % 60) - 30.0f, 0.0f, -float((i * 53) % 90)));
		o.worldBounds.expand(glm::vec3(o.transform[3]) - glm::vec3(0.5f));
		o.worldBounds.expand(glm::vec3(o.transform[3]) + glm::vec3(0.5f));
		rw.objects.push_back(o);
	}
	const HE::AABB local{ glm::vec3(-0.5f), glm::vec3(0.5f) };
	auto localBounds = [&](const RenderObject&) -> const HE::AABB* { return &local; };
	FrustumCuller culler;
	RenderSorter  sorter;
	FrameCull     fc;
	std::vector<uint8_t>  vis, vis2;
	std::vector<uint32_t> sorted, sorted2;

	// Before the walk is refined nothing is kept: the bounds may still change.
	fc.cullCamera(culler, sorter, rw, 1, /*frame=*/10, 0, vis, sorted);
	fc.refine(rw, 1, localBounds);
	fc.cullCamera(culler, sorter, rw, 1, 10, 0, vis, sorted);
	REQUIRE(!sorted.empty());

	// A hit gives the same answer even when an object moved (the cache is the frame's, not the data's).
	const uint32_t k = sorted.front();   // a visible object, the nearest of its mesh
	rw.objects[k].transform = glm::translate(glm::mat4(1.0f), glm::vec3(1000.0f));
	fc.cullCamera(culler, sorter, rw, 1, 10, 0, vis2, sorted2);
	CHECK(vis2 == vis);
	CHECK(sorted2 == sorted);

	// Another frame recomputes: the moved object now sorts last of its mesh, the walk's bounds keep it visible.
	std::vector<uint8_t> v3; std::vector<uint32_t> s3;
	fc.cullCamera(culler, sorter, rw, 1, 11, 0, v3, s3);
	CHECK(v3 == vis);
	CHECK(s3 != sorted);
	// ...and so does another variant of the same frame (occlusion on / off).
	std::vector<uint32_t> s4;
	rw.objects[k].transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 2.0f, 4.0f));   // next to the camera
	fc.cullCamera(culler, sorter, rw, 1, 11, 0, v3, s4);
	CHECK(s4 == s3);                                   // same frame and variant: the kept answer
	fc.cullCamera(culler, sorter, rw, 1, 11, /*variant=*/1, v3, s4);
	CHECK(s4 != s3);

	rw.camera.view = glm::lookAt(glm::vec3(5, 2, 0), glm::vec3(0, 0, -20), glm::vec3(0, 1, 0));
	std::vector<uint8_t> v5; std::vector<uint32_t> s5;
	fc.cullCamera(culler, sorter, rw, 1, 11, 1, v5, s5);
	CHECK(v5 != v3);               // another camera misses
}

TEST_CASE("RenderSorter::fillInstancePairs writes the same records wide and serial")
{
	for (uint32_t count : { 3u, 100u, 10000u })
	{
		std::vector<uint8_t> a(size_t(count) * 128), b(size_t(count) * 128);
		auto fill = [](uint32_t k, glm::mat4* pair)
		{
			pair[1] = glm::translate(glm::mat4(1.0f), glm::vec3(float(k), float(k % 7), -float(k % 13)));
			pair[0] = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f)) * pair[1];
		};
		RenderSorter::fillInstancePairs(a.data(), count, fill);
		for (uint32_t k = 0; k < count; ++k)
		{
			glm::mat4 pair[2];
			fill(k, pair);
			std::memcpy(b.data() + size_t(k) * 128, pair, sizeof(pair));
		}
		CHECK(a == b);
	}
}

TEST_CASE("InstanceRun: spans and the copied list give the same pairs and the same ring bytes")
{
	// 9000 matrices cut into spans of 3, 5000 and 3997 (one span past the wide threshold), as
	// pieces of a foliage block and a single object would be; the copied list is all of them.
	const uint32_t total = 9000;
	std::vector<glm::mat4> all(total);
	for (uint32_t i = 0; i < total; ++i)
		all[i] = glm::translate(glm::mat4(1.0f), glm::vec3(float(i), float(i % 5), -float(i % 11)));
	const std::vector<InstanceSpan> spans = { { all.data(), 3 }, { all.data() + 3, 5000 }, { all.data() + 5003, 3997 } };
	const InstanceRun inPlace(spans.data(), spans.size(), nullptr, total);
	const InstanceRun copied(nullptr, 0, all.data(), total);
	CHECK(inPlace.size() == total);
	CHECK(copied.size() == total);

	const glm::mat4 vp = glm::scale(glm::mat4(1.0f), glm::vec3(0.5f));
	auto fill = [&vp](const glm::mat4& model, glm::mat4* pair) { pair[0] = vp * model; pair[1] = model; };
	std::vector<uint8_t> a(size_t(total) * 128), b(size_t(total) * 128);
	RenderSorter::fillInstancePairs(a.data(), inPlace, fill);
	RenderSorter::fillInstancePairs(b.data(), copied, fill);
	CHECK(a == b);

	std::vector<glm::mat4> ringA(total), ringB(total);
	RenderSorter::copyInstanceModels(reinterpret_cast<uint8_t*>(ringA.data()), sizeof(glm::mat4), inPlace);
	RenderSorter::copyInstanceModels(reinterpret_cast<uint8_t*>(ringB.data()), sizeof(glm::mat4), copied);
	CHECK(ringA == all);
	CHECK(ringB == all);
	// Records of two matrices with the model in the second half (the node-graph twin's layout).
	std::vector<glm::mat4> rec(size_t(total) * 2, glm::mat4(0.0f));
	RenderSorter::copyInstanceModels(reinterpret_cast<uint8_t*>(rec.data()) + sizeof(glm::mat4), 2 * sizeof(glm::mat4), inPlace);
	bool recOk = true;
	for (uint32_t i = 0; i < total; ++i) recOk = recOk && rec[2 * i + 1] == all[i] && rec[2 * i] == glm::mat4(0.0f);
	CHECK(recOk);

	// The two forms of one DepthBatchList batch read the same.
	RenderSorter::DepthBatchList list;
	list.transforms = all;
	RenderSorter::DepthBatch b0{};
	b0.first = 0; b0.count = total;
	std::vector<uint8_t> c(size_t(total) * 128);
	RenderSorter::fillInstancePairs(c.data(), list.run(b0), fill);
	CHECK(c == a);
	list.useSpans = true;
	list.spans = spans;
	b0.spanFirst = 0; b0.spanCount = static_cast<uint32_t>(spans.size());
	list.transforms.clear();
	std::vector<uint8_t> d(size_t(total) * 128);
	RenderSorter::fillInstancePairs(d.data(), list.run(b0), fill);
	CHECK(d == a);
}

TEST_CASE("RenderSorter::sortByMesh: the counting sort gives the comparison sort's order")
{
	// Mesh (hi, lo) ascending, then object index ascending: what the std::sort it replaced did.
	// 700 distinct meshes force the id table to grow (1024 slots, half full at 512).
	for (uint32_t distinctMeshes : { 1u, 7u, 700u })
	{
		RenderWorld world;
		std::vector<uint8_t> visible;
		uint64_t seed = 0x9E3779B97F4A7C15ull + distinctMeshes;
		auto next = [&seed] { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return seed >> 33; };
		const uint32_t n = 20000;
		world.objects.resize(n);
		for (uint32_t i = 0; i < n; ++i)
		{
			const uint64_t m = next() % distinctMeshes;
			world.objects[i].meshAssetId.hi = (m * 0x100000001B3ull) ^ 0xABCDull;   // not in index order
			world.objects[i].meshAssetId.lo = m * 7u + 1u;
			visible.push_back(next() % 5 != 0);
		}
		RenderSorter sorter;
		std::vector<uint32_t> got;
		sorter.sortByMesh(world, visible, got);

		std::vector<uint32_t> want;
		for (uint32_t i = 0; i < n; ++i) if (visible[i]) want.push_back(i);
		std::sort(want.begin(), want.end(), [&](uint32_t a, uint32_t b)
		{
			const HE::UUID& x = world.objects[a].meshAssetId; const HE::UUID& y = world.objects[b].meshAssetId;
			if (x.hi != y.hi) return x.hi < y.hi;
			if (x.lo != y.lo) return x.lo < y.lo;
			return a < b;
		});
		CHECK(got == want);
		// A second call on the same sorter (its scratch is reused) and an empty frame.
		sorter.sortByMesh(world, visible, got);
		CHECK(got == want);
		std::vector<uint8_t> none(n, 0);
		sorter.sortByMesh(world, none, got);
		CHECK(got.empty());
	}
}

TEST_CASE("FrameCull::refine: every object gets the bound the serial walk gives it, wide or not")
{
	for (uint32_t count : { 50u, 9000u })   // under and over the wide threshold
	{
		RenderWorld a, b;
		a.objects.resize(count);
		for (uint32_t i = 0; i < count; ++i)
		{
			RenderObject& o = a.objects[i];
			o.meshAssetId.hi = 1; o.meshAssetId.lo = 1 + i % 13;
			o.transform = glm::translate(glm::mat4(1.0f), glm::vec3(float(i), float(i % 7), 0.0f));
			o.worldBounds = HE::AABB{};   // invalid: the walk gave none
		}
		b.objects = a.objects;
		// Mesh lo == 13 is "not resolved": it keeps what the walk gave it.
		auto local = [](const RenderObject& o) -> const HE::AABB*
		{
			static HE::AABB boxes[14];
			if (o.meshAssetId.lo == 13) return nullptr;
			HE::AABB& bx = boxes[o.meshAssetId.lo];
			bx = HE::AABB{};
			bx.expand(glm::vec3(-1.0f, -1.0f, -1.0f) * float(o.meshAssetId.lo));
			bx.expand(glm::vec3( 1.0f,  2.0f,  1.0f) * float(o.meshAssetId.lo));
			return &bx;
		};
		FrameCull fc;
		fc.refine(a, 5, local);
		for (RenderObject& o : b.objects)   // the old serial loop
			if (const HE::AABB* l = local(o)) o.refineWorldBounds(*l);
		bool same = true;
		for (uint32_t i = 0; i < count; ++i)
		{
			same = same && a.objects[i].worldBounds.isValid() == b.objects[i].worldBounds.isValid();
			if (a.objects[i].worldBounds.isValid())
				same = same && a.objects[i].worldBounds.min == b.objects[i].worldBounds.min
				            && a.objects[i].worldBounds.max == b.objects[i].worldBounds.max;
		}
		CHECK(same);
		CHECK(fc.holds(a, 5));
	}
}

TEST_CASE("RenderExtractor: a LOD level with a material of its own draws with it, the other levels with the entity's")
{
	// The baked far landscape: levels 1.. carry a material (LODLevel::materialId). The level-0 mesh is the entity's
	// own; the far meshes are NOT LOD0, which is the path that asks the slot resolver for the entity's material and
	// used to hand it back over the level's (found on a real exported game: 252 swapped objects, an identical frame).
	ContentManager cm;
	auto mesh = [&](const char* name, bool twoSections) {
		StaticMeshAsset m; m.type = HE::AssetType::StaticMesh; m.name = name;
		m.indices = { 0, 1, 2, 3, 4, 5 };
		if (twoSections)
		{
			MeshSection a; a.indexCount = 3; MeshSection b; b.indexOffset = 3; b.indexCount = 3;
			m.sections = { a, b };
		}
		m.boundsMin[0] = m.boundsMin[1] = m.boundsMin[2] = -1.0f;
		m.boundsMax[0] = m.boundsMax[1] = m.boundsMax[2] =  1.0f;
		return cm.registerStaticMesh(m);
	};
	MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "landscape";
	const HE::UUID land = cm.registerMaterial(ma);
	ma.name = "far"; const HE::UUID far = cm.registerMaterial(ma);

	for (const bool twoSections : { false, true })
	{
		CAPTURE(twoSections);
		const HE::UUID m0 = mesh("lod0", twoSections), m1 = mesh("lod1", twoSections), m2 = mesh("lod2", twoSections);
		HorizonWorld world;
		auto& reg = world.registry();
		auto e = world.createEntity("Chunk");
		reg.emplace<TransformComponent>(e, TransformComponent{ .position = glm::vec3(0.f) });
		MeshComponent mc; mc.meshAssetId = m0;
		reg.emplace<MeshComponent>(e, mc);
		MaterialComponent mat; mat.materialAssetId = land;
		reg.emplace<MaterialComponent>(e, mat);
		LODComponent lod;
		lod.levels = { { m0, 10.f }, { m1, 50.f, far }, { m2, 1e9f, far } };
		reg.emplace<LODComponent>(e, lod);

		RenderExtractor ex; ex.setContentManager(&cm);
		const std::pair<glm::vec3, HE::UUID> cases[] = {
			{ glm::vec3(5.f, 0.f, 0.f),   land },    // level 0: the entity's material
			{ glm::vec3(30.f, 0.f, 0.f),  far },     // level 1
			{ glm::vec3(500.f, 0.f, 0.f), far },     // level 2
		};
		for (const auto& [cam, want] : cases)
		{
			LODSystem::update(world, cam);
			RenderWorld rw;
			ex.extract(world, rw, 1.0f);
			REQUIRE(rw.objects.size() == 1);
			CHECK(rw.objects[0].materialAssetId == want);
			if (want == far) CHECK(rw.objects[0].sections.empty());   // a level material is a whole-mesh draw
		}
	}
}

TEST_CASE("RenderExtractor: a LOD level's shadow mesh and Masked materials end up in RenderObject::shadowCaster")
{
	ContentManager cm;
	MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "bark";
	const HE::UUID bark = cm.registerMaterial(ma);
	ma.name = "leaves"; ma.blendMode = 1; const HE::UUID leaves = cm.registerMaterial(ma);
	auto mesh = [&](const char* name, bool tree) {
		StaticMeshAsset m; m.type = HE::AssetType::StaticMesh; m.name = name;
		m.indices = { 0, 1, 2, 3, 4, 5, 6, 7, 8 };
		if (tree)
		{
			MeshSection a, b, c;   // two solid neighbours (merged), then the leaves
			a.indexCount = b.indexCount = c.indexCount = 3; b.indexOffset = 3; c.indexOffset = 6;
			a.materialId = b.materialId = bark; c.materialId = leaves;
			m.sections = { a, b, c };
		}
		m.boundsMin[0] = m.boundsMin[1] = m.boundsMin[2] = -1.0f;
		m.boundsMax[0] = m.boundsMax[1] = m.boundsMax[2] =  1.0f;
		return cm.registerStaticMesh(m);
	};
	const HE::UUID full = mesh("full", true), small = mesh("small", true), block = mesh("block", false);
	HorizonWorld world;
	auto& reg = world.registry();
	auto add = [&](const HE::UUID& id) {
		auto e = world.createEntity("e");
		reg.emplace<TransformComponent>(e, TransformComponent{ .position = glm::vec3(0.f) });
		MeshComponent mc; mc.meshAssetId = id;
		reg.emplace<MeshComponent>(e, mc);
		return e;
	};
	add(block);
	add(full);
	for (int i = 0; i < 2; ++i)   // two of them: they share one caster
	{
		LODComponent lod;
		lod.levels = { { full, 10.f, {}, small }, { small, 1e9f } };
		reg.emplace<LODComponent>(add(full), lod);
	}
	LODComponent solid;   // a stand-in without holes works on every backend
	solid.levels = { { full, 10.f, {}, block }, { small, 1e9f } };
	reg.emplace<LODComponent>(add(full), solid);
	LODSystem::update(world, glm::vec3(0.f));

	for (const bool capable : { false, true })
	{
		CAPTURE(capable);
		RenderExtractor ex; ex.setContentManager(&cm); ex.setMaskedShadowsCapable(capable);
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 5);
		int blocks = 0, fulls = 0, trees = 0, solids = 0;
		int32_t shared = -1;
		for (const RenderObject& o : rw.objects)
		{
			if (o.meshAssetId == block) { ++blocks; CHECK(o.shadowCaster == -1); continue; }
			REQUIRE(o.meshAssetId == full);   // what is drawn stays what it was
			if (rw.shadowMeshOf(o) == full)
			{
				++fulls;
				CHECK((o.shadowCaster >= 0) == capable);   // holes only where the backend can cut them
				continue;
			}
			REQUIRE(o.shadowCaster >= 0);
			if (rw.shadowMeshOf(o) == block)
			{
				++solids;
				CHECK(rw.shadowCasters[static_cast<size_t>(o.shadowCaster)].parts.empty());
				continue;
			}
			++trees;
			CHECK(rw.shadowMeshOf(o) == small);
			if (shared >= 0) CHECK(o.shadowCaster == shared);
			shared = o.shadowCaster;
			const ShadowCaster& c = rw.shadowCasters[static_cast<size_t>(o.shadowCaster)];
			REQUIRE(c.parts.size() == 2);
			CHECK(c.parts[0] == ShadowCaster::Part{ 0, 6, {} });
			CHECK(c.parts[1] == ShadowCaster::Part{ 6, 3, leaves });
		}
		CHECK(blocks == 1); CHECK(solids == 1);
		CHECK(fulls == (capable ? 1 : 3));   // without the mask a stand-in with holes is not used
		CHECK(trees == (capable ? 2 : 0));
	}
}

TEST_CASE("RenderExtractor: the camera's pre-passes cut the holes of the DRAWN mesh (prepassCaster), whatever casts its shadow")
{
	ContentManager cm;
	MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "bark";
	const HE::UUID bark = cm.registerMaterial(ma);
	ma.name = "leaves"; ma.blendMode = 1; ma.graphParamNames = { "Cut" }; ma.shaderParamData = std::vector<float>(64, 0.5f);
	const HE::UUID leaves = cm.registerMaterial(ma);
	ma.name = "petals";
	const HE::UUID petals = cm.registerMaterial(ma);
	auto mesh = [&](const char* name, bool tree) {
		StaticMeshAsset m; m.type = HE::AssetType::StaticMesh; m.name = name;
		m.indices = { 0, 1, 2, 3, 4, 5 };
		if (tree)
		{
			MeshSection a, b;
			a.indexCount = b.indexCount = 3; b.indexOffset = 3;
			a.materialId = bark; b.materialId = leaves;
			m.sections = { a, b };
		}
		m.boundsMin[0] = m.boundsMin[1] = m.boundsMin[2] = -1.0f;
		m.boundsMax[0] = m.boundsMax[1] = m.boundsMax[2] =  1.0f;
		return cm.registerStaticMesh(m);
	};
	const HE::UUID tree = mesh("tree", true), standIn = mesh("standIn", false), card = mesh("card", false);
	HorizonWorld world;
	auto& reg = world.registry();
	auto add = [&](const HE::UUID& id, bool casts = true) {
		auto e = world.createEntity("e");
		reg.emplace<TransformComponent>(e, TransformComponent{ .position = glm::vec3(0.f) });
		MeshComponent mc; mc.meshAssetId = id; mc.castsShadow = casts;
		reg.emplace<MeshComponent>(e, mc);
		return static_cast<uint32_t>(e);
	};
	const uint32_t plain = add(card), full = add(tree), grass = add(tree, /*casts=*/false), lod = add(tree);
	LODComponent lc; lc.levels = { { tree, 10.f, {}, standIn }, { standIn, 1e9f } };
	reg.emplace<LODComponent>(static_cast<entt::entity>(lod), lc);
	const uint32_t over = add(card);   // a whole-mesh override with a parameter of its own
	MaterialComponent mat; mat.materialAssetId = leaves;
	MaterialParamOverride ov; ov.name = "Cut"; ov.value[0] = 2.0f; mat.paramOverrides.push_back(ov);
	reg.emplace<MaterialComponent>(static_cast<entt::entity>(over), mat);
	const uint32_t bare = add(tree);   // the leaves' slot overridden with bark: nothing left to cut
	MaterialComponent slots; slots.slotOverrides = { HE::UUID{}, bark };
	reg.emplace<MaterialComponent>(static_cast<entt::entity>(bare), slots);
	const uint32_t two = add(tree);   // the same override and parameter, the first slot overridden with another Masked material
	mat.slotOverrides = { petals };
	reg.emplace<MaterialComponent>(static_cast<entt::entity>(two), mat);
	LODSystem::update(world, glm::vec3(0.f));

	for (const bool capable : { false, true })
		for (const bool shadows : { false, true })
		{
			CAPTURE(capable);
			CAPTURE(shadows);
			RenderExtractor ex; ex.setContentManager(&cm);
			ex.setMaskedPrepassCapable(capable); ex.setMaskedShadowsCapable(shadows);
			RenderWorld rw;
			ex.extract(world, rw, 1.0f);
			REQUIRE(rw.objects.size() == 7);
			auto objOf = [&](uint32_t e) -> const RenderObject& {
				for (const RenderObject& o : rw.objects) if (o.entityId == e) return o;
				FAIL("no such object"); return rw.objects[0];
			};
			CHECK(objOf(plain).prepassCaster == -1);
			CHECK(objOf(bare).prepassCaster == -1);
			// The shadow pass's own data does not depend on the pre-passes'.
			CHECK((objOf(full).shadowCaster >= 0) == shadows);
			CHECK(objOf(grass).shadowCaster == -1);
			REQUIRE(objOf(lod).shadowCaster >= 0);
			CHECK(rw.shadowMeshOf(objOf(lod)) == standIn);
			for (const uint32_t e : { full, grass, lod, over }) CHECK((objOf(e).prepassCaster >= 0) == capable);
			if (!capable) continue;

			const ShadowCaster& c = rw.shadowCasters[static_cast<size_t>(objOf(full).prepassCaster)];
			CHECK(c.meshAssetId == tree);
			REQUIRE(c.parts.size() == 2);
			CHECK(c.parts[0] == ShadowCaster::Part{ 0, 3, {} });
			CHECK(c.parts[1] == ShadowCaster::Part{ 3, 3, leaves });
			CHECK(objOf(grass).prepassCaster == objOf(full).prepassCaster);   // one run for the three
			CHECK(objOf(lod).prepassCaster == objOf(full).prepassCaster);     // not the stand-in it casts with
			if (shadows) CHECK(objOf(full).shadowCaster == objOf(full).prepassCaster);
			const ShadowCaster& w = rw.shadowCasters[static_cast<size_t>(objOf(over).prepassCaster)];
			REQUIRE(w.parts.size() == 1);
			CHECK(w.parts[0] == ShadowCaster::Part{ 0, 0, leaves });
			REQUIRE(w.paramOverride.size() == HE::kMatParamFloats);
			CHECK(w.paramOverride[0] == 2.0f);
			CHECK(w.paramsOf(w.parts[0]) == w.paramOverride);
			// The parameter is the leaves': the petals' slot draws plain, as GeometryPass hands it to the scene.
			const ShadowCaster& t = rw.shadowCasters[static_cast<size_t>(objOf(two).prepassCaster)];
			REQUIRE(t.parts.size() == 2);
			CHECK(t.parts[0] == ShadowCaster::Part{ 0, 3, petals });
			CHECK(t.paramsOf(t.parts[0]).empty());
			REQUIRE(t.paramsOf(t.parts[1]).size() == HE::kMatParamFloats);
			CHECK(t.paramsOf(t.parts[1])[0] == 2.0f);

			// A pre-pass's runs: cut where the holes change, the caster of the run is the drawn mesh's.
			std::vector<uint32_t> order;
			for (const uint32_t e : { full, grass, lod, bare, plain, over })
				order.push_back(static_cast<uint32_t>(&objOf(e) - rw.objects.data()));
			RenderSorter::DepthBatchList runs;
			RenderSorter::batchDepthRuns(rw, order, RenderSorter::DepthFilter::AoContributors, kNoOwnerEntity, runs);
			REQUIRE(runs.batches.size() == 4);
			CHECK(runs.batches[0].count == 3); CHECK(runs.batches[0].shadowCaster == objOf(full).prepassCaster);
			CHECK(runs.batches[1].count == 1); CHECK(runs.batches[1].shadowCaster == -1);
			CHECK(runs.batches[2].meshAssetId == card); CHECK(runs.batches[2].shadowCaster == -1);
			CHECK(runs.batches[3].meshAssetId == card); CHECK(runs.batches[3].shadowCaster == objOf(over).prepassCaster);
		}
}

TEST_CASE("RenderExtractor: the wide mesh walk gives every object the fields the entity's components say, in view order")
{
	// 6000 entities = three blocks of the wide walk. Mixed on purpose: single-section meshes (bounds
	// memo), a two-slot mesh (the serial fix-up), whole-mesh and slot overrides, param overrides, an
	// unregistered mesh (no bounds), hidden and switched-off entities, and ones with no mesh at all.
	ContentManager cm;
	std::vector<HE::UUID> plain;
	for (int k = 0; k < 5; ++k)
	{
		StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "plain" + std::to_string(k);
		mesh.indices = { 0, 1, 2 };
		mesh.boundsMin[0] = mesh.boundsMin[1] = mesh.boundsMin[2] = -1.0f - float(k);
		mesh.boundsMax[0] = mesh.boundsMax[1] = mesh.boundsMax[2] =  1.0f + float(k);
		plain.push_back(cm.registerStaticMesh(mesh));
	}
	MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "m";
	ma.graphParamNames = { "Tint" }; ma.shaderParamData = std::vector<float>(64, 0.5f);
	const HE::UUID matA = cm.registerMaterial(ma);
	ma.name = "ov"; const HE::UUID matOv = cm.registerMaterial(ma);
	StaticMeshAsset two; two.type = HE::AssetType::StaticMesh; two.name = "two";
	two.indices = { 0, 1, 2, 3, 4, 5 };
	MeshSection s0; s0.indexCount = 3; s0.materialId = matA;
	MeshSection s1; s1.indexOffset = 3; s1.indexCount = 3; s1.materialId = matOv;
	two.sections = { s0, s1 };
	two.boundsMin[0] = two.boundsMin[1] = two.boundsMin[2] = -2.0f;
	two.boundsMax[0] = two.boundsMax[1] = two.boundsMax[2] =  2.0f;
	const HE::UUID twoId = cm.registerStaticMesh(two);
	const HE::UUID missing{ 0xDEADBEEFull, 0x1234ull };

	HorizonWorld world;
	auto& reg = world.registry();
	for (uint32_t i = 0; i < 6000; ++i)
	{
		auto e = world.createEntity("e" + std::to_string(i));
		TransformComponent t; t.position = glm::vec3(float(i % 97), float(i % 13), -float(i % 31));
		reg.emplace<TransformComponent>(e, t);
		if (i % 37 == 0) continue;                                 // no mesh at all
		MeshComponent mc;
		mc.meshAssetId = i % 11 == 0 ? twoId : i % 29 == 0 ? missing : plain[i % 5];
		mc.visible = i % 17 != 0;
		mc.castsShadow = i % 3 != 0;
		mc.receivesShadow = i % 7 != 0;
		reg.emplace<MeshComponent>(e, mc);
		if (i % 5 == 1)
		{
			MaterialComponent mat; mat.materialAssetId = matA;
			if (i % 10 == 1) { MaterialParamOverride ov; ov.name = "Tint"; ov.value[0] = 2.0f; mat.paramOverrides.push_back(ov); }
			if (i % 15 == 1) mat.slotOverrides = { matOv };
			reg.emplace<MaterialComponent>(e, mat);
		}
		if (i % 23 == 0) HE::setEntityActive(reg, e, false);
	}

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);

	size_t k = 0;
	std::unordered_map<HE::UUID, HE::AABB> local;   // the meshes' bounds, as the test sees them
	for (int j = 0; j < 5; ++j)
		local[plain[j]] = HE::AABB{ glm::vec3(-1.0f - float(j)), glm::vec3(1.0f + float(j)) };
	local[twoId] = HE::AABB{ glm::vec3(-2.0f), glm::vec3(2.0f) };
	const HE::ActiveFilter active(reg);
	bool allOk = true;
	for (auto [e, t, mesh] : reg.view<TransformComponent, MeshComponent>().each())
	{
		if (!mesh.visible || active.off(e)) continue;
		REQUIRE(k < rw.objects.size());
		const RenderObject& o = rw.objects[k++];
		bool ok = o.entityId == static_cast<uint32_t>(e) && o.meshAssetId == mesh.meshAssetId
		       && o.transform == t.worldMatrix && o.castsShadow == mesh.castsShadow
		       && o.receivesShadow == mesh.receivesShadow;
		const MaterialComponent* mc = reg.try_get<MaterialComponent>(e);
		const bool multi = mesh.meshAssetId == twoId;
		HE::UUID wantMat = mc ? mc->materialAssetId : HE::UUID{};
		if (!multi && mc && mesh.meshAssetId != missing && mc->slotOverride(0) != HE::UUID{}) wantMat = mc->slotOverride(0);
		ok = ok && o.materialAssetId == wantMat;
		const auto it = local.find(mesh.meshAssetId);
		if (it == local.end()) ok = ok && !o.worldBounds.isValid();
		else
		{
			const HE::AABB want = it->second.transformed(t.worldMatrix);
			ok = ok && o.worldBounds.min == want.min && o.worldBounds.max == want.max;
		}
		ok = ok && (multi ? o.sections.size() == 2 || o.sections.empty() : o.sections.empty());
		const bool wantParam = mc && !mc->paramOverrides.empty() && wantMat == mc->materialAssetId;
		ok = ok && (o.paramOverride.empty() != wantParam);
		allOk = allOk && ok;
		if (!ok) { INFO("entity ", uint32_t(e)); CHECK(ok); break; }
	}
	CHECK(allOk);
	CHECK(k == rw.objects.size());
	CHECK(k > 4000);   // the mix draws most of them
}

TEST_CASE("RenderExtractor: a param override past slot 16 still reaches the HeParams block")
{
	// kMatMaxParams was raised from 16 to 32 (the Desert landscape material had used all 16);
	// the override merge loop that locates a named parameter's slot stayed hard-coded to
	// `k < 16`, so an override on a parameter at index 16..31 was accepted but silently never
	// written into the block. Pin a parameter past the old limit and check it lands.
	ContentManager cm;
	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "m";
	mesh.indices = { 0, 1, 2 };
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "manyParams";
	const size_t farSlot = static_cast<size_t>(HE::kMatMaxParams) - 1;   // past the old 16-slot cap
	ma.graphParamNames.resize(farSlot + 1);
	for (size_t i = 0; i <= farSlot; ++i) ma.graphParamNames[i] = "P" + std::to_string(i);
	ma.graphParamNames[farSlot] = "Tint";
	ma.shaderParamData = std::vector<float>((farSlot + 1) * 4, 0.1f);
	const HE::UUID matId = cm.registerMaterial(ma);

	HorizonWorld world;
	auto& reg = world.registry();
	auto e = world.createEntity("e");
	reg.emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	reg.emplace<MeshComponent>(e, mc);
	MaterialComponent mat; mat.materialAssetId = matId;
	MaterialParamOverride ov; ov.name = "Tint"; ov.value[0] = 9.0f; ov.value[1] = 8.0f;
	mat.paramOverrides.push_back(ov);
	reg.emplace<MaterialComponent>(e, mat);

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);

	REQUIRE(rw.objects.size() == 1);
	REQUIRE(rw.objects[0].paramOverride.size() == size_t(HE::kMatParamFloats));
	CHECK(rw.objects[0].paramOverride[farSlot * 4 + 0] == 9.0f);
	CHECK(rw.objects[0].paramOverride[farSlot * 4 + 1] == 8.0f);
}

TEST_CASE("RenderExtractor: engine water's WaveA/B/C at slot 16..31 take the scene wind")
{
	// The wind loop over the WaveA/B/C knobs was capped at `k < 16`, so a water material whose
	// knobs sit past the old limit kept the sea of the material and ignored the Environment's wind.
	ContentManager cm;
	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "m";
	mesh.indices = { 0, 1, 2 };
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "water32";
	ma.id = HE::kEngineWaterMaterialId;
	const size_t slotA = 20, slotB = 25, slotC = 31;
	ma.graphParamNames.resize(size_t(HE::kMatMaxParams));
	for (size_t i = 0; i < ma.graphParamNames.size(); ++i) ma.graphParamNames[i] = "P" + std::to_string(i);
	ma.graphParamNames[slotA] = "WaveA"; ma.graphParamNames[slotB] = "WaveB"; ma.graphParamNames[slotC] = "WaveC";
	ma.shaderParamData = std::vector<float>(size_t(HE::kMatParamFloats), 0.0f);
	for (size_t s : { slotA, slotB, slotC })
	{
		ma.shaderParamData[s * 4 + 0] = 10.0f;  // direction
		ma.shaderParamData[s * 4 + 1] = 1.0f;   // speed
		ma.shaderParamData[s * 4 + 2] = 10.0f;  // length
		ma.shaderParamData[s * 4 + 3] = 1.0f;   // steepness
	}
	const HE::UUID matId = cm.registerMaterial(ma);
	REQUIRE(matId == HE::kEngineWaterMaterialId);

	HorizonWorld world;
	auto& reg = world.registry();
	EnvironmentComponent env; env.windDirection = 90.0f; env.windSpeed = 3.0f;
	reg.emplace<EnvironmentComponent>(world.createEntity("env"), env);
	auto e = world.createEntity("water");
	reg.emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	reg.emplace<MeshComponent>(e, mc);
	MaterialComponent mat; mat.materialAssetId = matId;
	reg.emplace<MaterialComponent>(e, mat);

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);

	REQUIRE(rw.objects.size() == 1);
	REQUIRE(rw.objects[0].paramOverride.size() == size_t(HE::kMatParamFloats));
	for (size_t s : { slotA, slotB, slotC })
	{
		const HE::water::WaveTrain want = HE::water::windTrain({ 10.0f, 1.0f, 10.0f, 1.0f }, 90.0f, 3.0f);
		const auto& b = rw.objects[0].paramOverride;
		CHECK(b[s * 4 + 0] == doctest::Approx(want.directionDeg));
		CHECK(b[s * 4 + 2] == doctest::Approx(want.length));
		CHECK(b[s * 4 + 0] != doctest::Approx(10.0f)); // the wind really moved it
	}
}

TEST_CASE("AABB build and ray intersection")
{
	const float verts[] = { -1,-1,-1,  1,1,1,  0,0,0 };
	HE::AABB box = HE::AABB::fromPositions(verts, 3);
	REQUIRE(box.isValid());
	CHECK(box.min == glm::vec3(-1));
	CHECK(box.max == glm::vec3( 1));

	float t = 0;
	// Straight-on hit
	CHECK(box.intersectRay({ 0, 0, -5 }, { 0, 0, 1 }, t));
	CHECK(t == doctest::Approx(4.0f));
	// Pointing away
	CHECK_FALSE(box.intersectRay({ 0, 0, -5 }, { 0, 0, -1 }, t));
	// Parallel miss
	CHECK_FALSE(box.intersectRay({ 5, 0, -5 }, { 0, 0, 1 }, t));
	// Origin inside
	CHECK(box.intersectRay({ 0, 0, 0 }, { 1, 0, 0 }, t));
	CHECK(t == doctest::Approx(0.0f));
}

TEST_CASE("AABB transform")
{
	HE::AABB box;
	box.expand({ -1, -1, -1 });
	box.expand({  1,  1,  1 });

	const glm::mat4 m = glm::translate(glm::mat4(1.0f), { 10, 0, 0 })
	                  * glm::scale(glm::mat4(1.0f), { 2, 2, 2 });
	HE::AABB moved = box.transformed(m);
	CHECK(moved.min.x == doctest::Approx(8.0f));
	CHECK(moved.max.x == doctest::Approx(12.0f));
	CHECK(moved.min.y == doctest::Approx(-2.0f));
}

TEST_CASE("Frustum culls boxes outside the view")
{
	// Camera at origin looking down -Z
	const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 0),
	                                   glm::vec3(0, 0, -1),
	                                   glm::vec3(0, 1, 0));
	const glm::mat4 proj = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
	const Frustum frustum = Frustum::fromViewProj(proj * view);

	auto boxAt = [](glm::vec3 center)
	{
		HE::AABB b;
		b.expand(center - glm::vec3(0.5f));
		b.expand(center + glm::vec3(0.5f));
		return b;
	};

	CHECK(frustum.intersects(boxAt({ 0, 0, -10 })));      // straight ahead
	CHECK_FALSE(frustum.intersects(boxAt({ 0, 0, 10 })));  // behind camera
	CHECK_FALSE(frustum.intersects(boxAt({ 50, 0, -10 }))); // far off to the right
	CHECK_FALSE(frustum.intersects(boxAt({ 0, 0, -200 }))); // beyond far plane
	CHECK(frustum.intersects(boxAt({ 0, 0, -99.9f })));    // straddling far plane
}

TEST_CASE("FrustumCuller marks objects via world bounds")
{
	RenderWorld world;
	world.camera.view = glm::lookAt(glm::vec3(0, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
	world.camera.projection = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);

	auto makeObj = [](glm::vec3 pos)
	{
		RenderObject o;
		o.transform = glm::translate(glm::mat4(1.0f), pos);
		HE::AABB b;
		b.expand(pos - glm::vec3(0.5f));
		b.expand(pos + glm::vec3(0.5f));
		o.worldBounds = b;
		return o;
	};
	world.objects.push_back(makeObj({ 0, 0, -5 }));  // visible
	world.objects.push_back(makeObj({ 0, 0, 50 }));  // behind camera
	world.objects.push_back(RenderObject{});         // invalid bounds → never culled

	FrustumCuller culler;
	std::vector<uint8_t> visible;
	culler.cull(world, visible);
	REQUIRE(visible.size() == 3);
	CHECK(visible[0]);
	CHECK_FALSE(visible[1]);
	CHECK(visible[2]);
}

TEST_CASE("FrustumCuller parallel cull matches sequential for large object counts")
{
	// Build a camera frustum looking down -Z
	RenderWorld world;
	world.camera.view = glm::lookAt(glm::vec3(0, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
	world.camera.projection = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);

	// 256 objects: alternating visible (in front) and invisible (behind camera)
	for (int i = 0; i < 256; ++i)
	{
		RenderObject o;
		const float z = (i % 2 == 0) ? -float(i + 1) : float(i + 1); // negative = visible
		glm::vec3 pos(0, 0, z);
		HE::AABB b;
		b.expand(pos - glm::vec3(0.4f));
		b.expand(pos + glm::vec3(0.4f));
		o.worldBounds = b;
		world.objects.push_back(o);
	}

	FrustumCuller culler;
	std::vector<uint8_t> visible;
	culler.cull(world, visible);

	REQUIRE(visible.size() == 256);
	for (int i = 0; i < 256; ++i)
	{
		const float z = (i % 2 == 0) ? -float(i + 1) : float(i + 1);
		const bool expectVisible = (z < 0.0f && z > -100.0f);
		if (expectVisible)
			CHECK(visible[i] != 0);
		else
			CHECK(visible[i] == 0);
	}
}

TEST_CASE("RenderSorter groups by mesh and sorts front-to-back")
{
	RenderWorld world;
	world.camera.position = { 0, 0, 0 };

	HE::UUID meshA; meshA.hi = 1; meshA.lo = 1;
	HE::UUID meshB; meshB.hi = 2; meshB.lo = 2;

	auto makeObj = [](HE::UUID mesh, float z)
	{
		RenderObject o;
		o.meshAssetId = mesh;
		o.transform   = glm::translate(glm::mat4(1.0f), { 0, 0, z });
		return o;
	};
	world.objects.push_back(makeObj(meshB, -10)); // 0
	world.objects.push_back(makeObj(meshA, -20)); // 1
	world.objects.push_back(makeObj(meshA,  -5)); // 2
	world.objects.push_back(makeObj(meshB,  -1)); // 3

	std::vector<uint8_t> visible(4, 1u);
	visible[0] = 0u; // culled — must not appear

	RenderSorter sorter;
	std::vector<uint32_t> order;
	sorter.sort(world, visible, order);

	REQUIRE(order.size() == 3);
	// meshA group first (lower id), front-to-back inside the group
	CHECK(order[0] == 2);
	CHECK(order[1] == 1);
	CHECK(order[2] == 3);
}

TEST_CASE("Repro: a placed mesh dead-center in view must not be culled")
{
	ContentManager cm;
	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "box";
	mesh.indices = {0,1,2};
	mesh.boundsMin[0]=mesh.boundsMin[1]=mesh.boundsMin[2]=-1.0f;
	mesh.boundsMax[0]=mesh.boundsMax[1]=mesh.boundsMax[2]= 1.0f;
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("obj");
	TransformComponent t; t.position = glm::vec3(10.0f, 0.0f, 0.0f);
	world.registry().emplace<TransformComponent>(e, t);
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);

	EditorCameraOverride cam;
	cam.active = true;
	cam.position = glm::vec3(10.0f, 0.0f, 20.0f);
	cam.view = glm::lookAt(cam.position, glm::vec3(10.0f,0.0f,0.0f), glm::vec3(0,1,0));

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 16.0f/9.0f, &cam);
	REQUIRE(rw.objects.size() == 1);
	INFO("worldBounds min=(", rw.objects[0].worldBounds.min.x, ",", rw.objects[0].worldBounds.min.y, ",", rw.objects[0].worldBounds.min.z, ") max=(", rw.objects[0].worldBounds.max.x, ",", rw.objects[0].worldBounds.max.y, ",", rw.objects[0].worldBounds.max.z, ")");
	INFO("transform col3=(", rw.objects[0].transform[3][0], ",", rw.objects[0].transform[3][1], ",", rw.objects[0].transform[3][2], ")");

	FrustumCuller culler;
	std::vector<uint8_t> vis;
	culler.cull(rw, vis);
	REQUIRE(vis.size() == 1);
	CHECK(vis[0] == 1u);   // dead-center placed mesh must be visible
}

// ─── Mesh sections through the extractor ─────────────────────────────────────
// The extractor is the one place a MeshSection's material reference becomes a
// draw-ready UUID (RenderObject::sections). Three reference shapes exist: a
// baked UUID (packed build), a loose path (editor content, resolved through
// loadAsset once and cached), and an empty one (= the mesh's own material).

TEST_CASE("RenderExtractor resolves a multi-section mesh's slots to material UUIDs")
{
	const std::filesystem::path root = std::filesystem::temp_directory_path() / "he_test_sections";
	he_test::removeAllQuiet(root);
	std::filesystem::create_directories(root);
	ContentManager cm(root.string());

	// Slot 1's material lives on disk under a path only (loose content).
	MaterialAsset onDisk;
	onDisk.type = HE::AssetType::Material; onDisk.name = "slot1"; onDisk.path = "slot1.hasset";
	REQUIRE(cm.saveAsset(onDisk));
	// Slot 0's material is referenced by baked UUID (a registered runtime asset).
	MaterialAsset baked; baked.type = HE::AssetType::Material; baked.name = "slot0";
	const HE::UUID bakedId = cm.registerMaterial(baked);

	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "multi";
	mesh.indices = { 0,1,2, 3,4,5, 6,7,8 };
	mesh.boundsMin[0]=mesh.boundsMin[1]=mesh.boundsMin[2]=-1.0f;
	mesh.boundsMax[0]=mesh.boundsMax[1]=mesh.boundsMax[2]= 1.0f;
	MeshSection s0; s0.indexOffset = 0; s0.indexCount = 3; s0.materialId   = bakedId;
	MeshSection s1; s1.indexOffset = 3; s1.indexCount = 3; s1.materialPath = "slot1.hasset";
	MeshSection s2; s2.indexOffset = 6; s2.indexCount = 3; // empty = the mesh's own material
	mesh.sections = { s0, s1, s2 };
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("multi");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);
	REQUIRE(rw.objects.size() == 1); // still ONE object: sections ride on it, not beside it
	const RenderObject& o = rw.objects[0];
	REQUIRE(o.sections.size() == 3);
	CHECK(o.sections[0].indexOffset == 0); CHECK(o.sections[0].indexCount == 3);
	CHECK(o.sections[0].materialAssetId == bakedId);
	CHECK(o.sections[1].indexOffset == 3);
	CHECK(o.sections[1].materialAssetId == cm.idForPath("slot1.hasset")); // loaded on the way
	CHECK(o.sections[1].materialAssetId != HE::UUID{});
	CHECK(o.sections[2].indexOffset == 6);
	CHECK(o.sections[2].materialAssetId == HE::UUID{});
	// The bounds were read before the slot resolution could move the asset pool.
	CHECK(o.worldBounds.min.x == doctest::Approx(-1.0f));

	// Second frame: the path is now resident and answered by idForPath, same result.
	RenderWorld rw2;
	ex.extract(world, rw2, 1.0f);
	REQUIRE(rw2.objects.size() == 1);
	REQUIRE(rw2.objects[0].sections.size() == 3);
	CHECK(rw2.objects[0].sections[1].materialAssetId == o.sections[1].materialAssetId);

	he_test::removeAllQuiet(root);
}

TEST_CASE("RenderExtractor: a slot whose material path does not exist resolves to null and stays quiet")
{
	const std::filesystem::path root = std::filesystem::temp_directory_path() / "he_test_sections_missing";
	he_test::removeAllQuiet(root);
	std::filesystem::create_directories(root);
	ContentManager cm(root.string());

	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "multi";
	mesh.indices = { 0,1,2, 3,4,5 };
	MeshSection s0; s0.indexCount = 3; s0.materialPath = "nowhere/a.hasset";
	MeshSection s1; s1.indexOffset = 3; s1.indexCount = 3; s1.materialPath = "nowhere/b.hasset";
	mesh.sections = { s0, s1 };
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("multi");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);

	RenderExtractor ex; ex.setContentManager(&cm);
	for (int frame = 0; frame < 3; ++frame) // the miss is remembered, not retried per frame
	{
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		REQUIRE(rw.objects[0].sections.size() == 2);
		CHECK(rw.objects[0].sections[0].materialAssetId == HE::UUID{}); // = the mesh's own material
		CHECK(rw.objects[0].sections[1].materialAssetId == HE::UUID{});
		CHECK(rw.objects[0].sections[1].indexOffset == 3);          // the range is still intact
	}
	he_test::removeAllQuiet(root);
}

TEST_CASE("RenderExtractor: a slot material that appears after first sight is picked up once the content moved")
{
	const std::filesystem::path root = std::filesystem::temp_directory_path() / "he_test_sections_late";
	he_test::removeAllQuiet(root);
	std::filesystem::create_directories(root);
	ContentManager cm(root.string());

	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "multi";
	mesh.indices = { 0,1,2, 3,4,5 };
	MeshSection s0; s0.indexCount = 3; s0.materialPath = "late/a.hasset";
	MeshSection s1; s1.indexOffset = 3; s1.indexCount = 3;
	mesh.sections = { s0, s1 };
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("multi");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);

	// Each frame the way a backend does it: setContentManager, then extract.
	RenderExtractor ex;
	auto slot0 = [&]
	{
		ex.setContentManager(&cm);
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		REQUIRE(rw.objects[0].sections.size() == 2);
		return rw.objects[0].sections[0].materialAssetId;
	};
	CHECK(slot0() == HE::UUID{});

	// The file arrives behind this manager's back (another program, a pull):
	// written through a second manager on the same root. Nothing here moved,
	// so the miss is still remembered — no lookup per frame.
	{
		ContentManager other(root.string());
		MaterialAsset m; m.type = HE::AssetType::Material; m.name = "a"; m.path = "late/a.hasset";
		REQUIRE(other.saveAsset(m));
	}
	CHECK(slot0() == HE::UUID{});

	// The editor's content refresh says so; the next frame looks once more.
	const uint64_t before = cm.contentEpoch();
	cm.noteContentChanged();
	CHECK(cm.contentEpoch() != before);
	const HE::UUID found = slot0();
	CHECK(found != HE::UUID{});
	CHECK(found == cm.idForPath("late/a.hasset"));

	// A save through this manager moves it too.
	const uint64_t e1 = cm.contentEpoch();
	MaterialAsset m2; m2.type = HE::AssetType::Material; m2.name = "b"; m2.path = "late/b.hasset";
	REQUIRE(cm.saveAsset(m2));
	CHECK(cm.contentEpoch() != e1);
	he_test::removeAllQuiet(root);
}

TEST_CASE("RenderExtractor: an entity material override replaces every slot (whole-mesh draw)")
{
	ContentManager cm;
	MaterialAsset a; a.type = HE::AssetType::Material; a.name = "a";
	MaterialAsset b; b.type = HE::AssetType::Material; b.name = "b";
	const HE::UUID idA = cm.registerMaterial(a);
	const HE::UUID idB = cm.registerMaterial(b);
	MaterialAsset ov; ov.type = HE::AssetType::Material; ov.name = "override";
	const HE::UUID idOv = cm.registerMaterial(ov);

	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "multi";
	mesh.indices = { 0,1,2, 3,4,5 };
	MeshSection s0; s0.indexCount = 3; s0.materialId = idA;
	MeshSection s1; s1.indexOffset = 3; s1.indexCount = 3; s1.materialId = idB;
	mesh.sections = { s0, s1 };
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("multi");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);
	world.registry().emplace<MaterialComponent>(e, MaterialComponent{ idOv });

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);
	REQUIRE(rw.objects.size() == 1);
	CHECK(rw.objects[0].sections.empty());        // no per-slot draws …
	CHECK(rw.objects[0].materialAssetId == idOv); // … the override draws the whole mesh
}

TEST_CASE("RenderExtractor: a one-section mesh carries no slot table (legacy draw path)")
{
	ContentManager cm;
	MaterialAsset a; a.type = HE::AssetType::Material; a.name = "a";
	const HE::UUID idA = cm.registerMaterial(a);
	StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "single";
	mesh.indices = { 0,1,2 };
	MeshSection s0; s0.indexCount = 3; s0.materialId = idA;
	mesh.sections = { s0 };
	const HE::UUID meshId = cm.registerStaticMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("single");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);
	REQUIRE(rw.objects.size() == 1);
	CHECK(rw.objects[0].sections.empty());
	CHECK(rw.objects[0].materialAssetId == HE::UUID{}); // the mesh's own material, as always
}

// ─── Per-slot overrides (MaterialComponent::slotOverrides) ───────────────────
// Precedence per slot: the slot override, else the whole-mesh override, else
// the slot's own material. The whole-mesh-only case above stays the fast path.

namespace
{
	// A two-slot mesh whose slots reference materials by baked id.
	HE::UUID registerTwoSlotMesh(ContentManager& cm, HE::UUID idA, HE::UUID idB, const char* name = "multi")
	{
		StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = name;
		mesh.indices = { 0,1,2, 3,4,5 };
		MeshSection s0; s0.indexCount = 3; s0.materialId = idA;
		MeshSection s1; s1.indexOffset = 3; s1.indexCount = 3; s1.materialId = idB;
		mesh.sections = { s0, s1 };
		return cm.registerStaticMesh(mesh);
	}
	HE::UUID registerMaterial(ContentManager& cm, const char* name)
	{
		MaterialAsset a; a.type = HE::AssetType::Material; a.name = name;
		return cm.registerMaterial(a);
	}
}

TEST_CASE("RenderExtractor: a slot override replaces only its slot; a whole-mesh override fills the rest")
{
	ContentManager cm;
	const HE::UUID idA  = registerMaterial(cm, "a");
	const HE::UUID idB  = registerMaterial(cm, "b");
	const HE::UUID idOv = registerMaterial(cm, "override");
	const HE::UUID idS1 = registerMaterial(cm, "slot1-override");
	const HE::UUID meshId = registerTwoSlotMesh(cm, idA, idB);

	HorizonWorld world;
	auto e = world.createEntity("multi");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = meshId;
	world.registry().emplace<MeshComponent>(e, mc);
	MaterialComponent mat;
	mat.slotOverrides = { HE::UUID{}, idS1 }; // slot 1 only
	world.registry().emplace<MaterialComponent>(e, mat);

	RenderExtractor ex; ex.setContentManager(&cm);
	SUBCASE("no whole-mesh override: slot 0 keeps its own material")
	{
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		REQUIRE(rw.objects[0].sections.size() == 2);
		CHECK(rw.objects[0].sections[0].materialAssetId == idA);
		CHECK(rw.objects[0].sections[1].materialAssetId == idS1);
		CHECK(rw.objects[0].sections[1].indexOffset == 3); // the range is untouched
		CHECK(rw.objects[0].materialAssetId == HE::UUID{});
	}
	SUBCASE("with a whole-mesh override: it covers slot 0, the slot override still wins slot 1")
	{
		world.registry().get<MaterialComponent>(e).materialAssetId = idOv;
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		REQUIRE(rw.objects[0].sections.size() == 2); // per-slot draws now, not the whole-mesh one
		CHECK(rw.objects[0].sections[0].materialAssetId == idOv);
		CHECK(rw.objects[0].sections[1].materialAssetId == idS1);
		CHECK(rw.objects[0].materialAssetId == idOv);
	}
	SUBCASE("a list of nulls is no override: the whole-mesh draw stays")
	{
		auto& m = world.registry().get<MaterialComponent>(e);
		m.materialAssetId = idOv;
		m.slotOverrides   = { HE::UUID{}, HE::UUID{} };
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		CHECK(rw.objects[0].sections.empty());
		CHECK(rw.objects[0].materialAssetId == idOv);
	}
	SUBCASE("a one-section mesh: the slot-0 override becomes the whole draw's material")
	{
		StaticMeshAsset single; single.type = HE::AssetType::StaticMesh; single.name = "single";
		single.indices = { 0,1,2 };
		MeshSection s0; s0.indexCount = 3; s0.materialId = idA;
		single.sections = { s0 };
		world.registry().get<MeshComponent>(e).meshAssetId = cm.registerStaticMesh(single);
		auto& m = world.registry().get<MaterialComponent>(e);
		m.slotOverrides = { idS1 };
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.objects.size() == 1);
		CHECK(rw.objects[0].sections.empty());
		CHECK(rw.objects[0].materialAssetId == idS1);
	}
}

TEST_CASE("RenderExtractor: a slot override also reaches a skinned mesh (one draw per slot)")
{
	ContentManager cm;
	const HE::UUID idA  = registerMaterial(cm, "skin");
	const HE::UUID idB  = registerMaterial(cm, "eyes");
	const HE::UUID idS1 = registerMaterial(cm, "eyes-override");

	SkeletalMeshAsset mesh; mesh.type = HE::AssetType::SkeletalMesh; mesh.name = "hero";
	mesh.indices = { 0,1,2, 3,4,5, 6,7,8 };
	MeshSection s0; s0.indexCount = 6; s0.materialId = idA;
	MeshSection s1; s1.indexOffset = 6; s1.indexCount = 3; s1.materialId = idB;
	mesh.sections = { s0, s1 };
	const HE::UUID meshId = cm.registerSkeletalMesh(mesh);

	HorizonWorld world;
	auto e = world.createEntity("hero");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	SkeletalMeshComponent smc; smc.meshAssetId = meshId;
	world.registry().emplace<SkeletalMeshComponent>(e, smc);

	RenderExtractor ex; ex.setContentManager(&cm);
	SUBCASE("no override: the asset's slots, as they are")
	{
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.skinnedObjects.size() == 1);
		REQUIRE(rw.skinnedObjects[0].sections.size() == 2);
		CHECK(rw.skinnedObjects[0].sections[0].materialAssetId == idA);
		CHECK(rw.skinnedObjects[0].sections[1].materialAssetId == idB);
		CHECK(rw.skinnedObjects[0].sections[1].indexOffset == 6);
		CHECK(rw.skinnedObjects[0].sections[1].indexCount  == 3);
	}
	SUBCASE("slot 1 overridden")
	{
		MaterialComponent mat; mat.slotOverrides = { HE::UUID{}, idS1 };
		world.registry().emplace<MaterialComponent>(e, mat);
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.skinnedObjects.size() == 1);
		REQUIRE(rw.skinnedObjects[0].sections.size() == 2);
		CHECK(rw.skinnedObjects[0].sections[0].materialAssetId == idA);
		CHECK(rw.skinnedObjects[0].sections[1].materialAssetId == idS1);
	}
	SUBCASE("whole-mesh override alone: the pre-section single draw")
	{
		MaterialComponent mat; mat.materialAssetId = idS1;
		world.registry().emplace<MaterialComponent>(e, mat);
		RenderWorld rw;
		ex.extract(world, rw, 1.0f);
		REQUIRE(rw.skinnedObjects.size() == 1);
		CHECK(rw.skinnedObjects[0].sections.empty());
		CHECK(rw.skinnedObjects[0].materialAssetId == idS1);
	}
}

// ─── LOD slot mapping ────────────────────────────────────────────────────────
// A LOD level is its own asset with its own section table; the entity's slots
// are LOD0's. lodSlotMap says which LOD0 slot a level's section stands in for.

TEST_CASE("lodSlotMap: by material reference first, by index second, -1 past LOD0's slots")
{
	const HE::UUID idA = HE::UUID::generate(), idB = HE::UUID::generate(), idC = HE::UUID::generate();
	auto sec = [](HE::UUID id, const char* path = "") {
		MeshSection s; s.indexCount = 3; s.materialId = id; s.materialPath = path; return s;
	};
	const std::vector<MeshSection> lod0 = { sec(idA), sec(idB), sec({}, "loose/c.hasset") };

	// Same materials, other order → by reference.
	CHECK(HE::lodSlotMap({ sec(idB), sec(idA) }, lod0) == std::vector<int32_t>{ 1, 0 });
	// A loose path matches a loose path.
	CHECK(HE::lodSlotMap({ sec({}, "loose/c.hasset") }, lod0) == std::vector<int32_t>{ 2 });
	// Unknown materials (a LOD imported with its own duplicates) → by index.
	CHECK(HE::lodSlotMap({ sec(idC), sec(idC) }, lod0) == std::vector<int32_t>{ 0, 1 });
	// Mixed: the one that matches goes by name, the other by its position.
	CHECK(HE::lodSlotMap({ sec(idC), sec(idA) }, lod0) == std::vector<int32_t>{ 0, 0 });
	// More sections than LOD0 has slots → the extra ones map to nothing.
	CHECK(HE::lodSlotMap({ sec(idC), sec(idC), sec(idC), sec(idC) }, lod0)
	      == std::vector<int32_t>{ 0, 1, 2, -1 });
	// Two EMPTY references do not "match" — they fall to the index.
	const std::vector<MeshSection> lod0Empty = { sec({}), sec({}) };
	CHECK(HE::lodSlotMap({ sec({}), sec({}) }, lod0Empty) == std::vector<int32_t>{ 0, 1 });
	// Empty inputs.
	CHECK(HE::lodSlotMap({}, lod0).empty());
	CHECK(HE::lodSlotMap({ sec(idA) }, {}) == std::vector<int32_t>{ -1 });
}

TEST_CASE("RenderExtractor: a slot override follows the entity onto a LOD level through the slot map")
{
	ContentManager cm;
	const HE::UUID idA  = registerMaterial(cm, "a");
	const HE::UUID idB  = registerMaterial(cm, "b");
	const HE::UUID idA1 = registerMaterial(cm, "a-lod1");  // LOD1's own duplicates
	const HE::UUID idB1 = registerMaterial(cm, "b-lod1");
	const HE::UUID idOv = registerMaterial(cm, "slot0-override");
	const HE::UUID lod0 = registerTwoSlotMesh(cm, idA, idB, "lod0");
	// LOD1 lists its (own) materials in the OTHER order and one of LOD0's by id.
	const HE::UUID lod1 = registerTwoSlotMesh(cm, idB, idA1, "lod1");
	(void)idB1;

	HorizonWorld world;
	auto e = world.createEntity("lodded");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = lod1;           // LODSystem picked level 1 this frame
	world.registry().emplace<MeshComponent>(e, mc);
	LODComponent lod; lod.levels = { { lod0, 10.0f }, { lod1, 100.0f } }; lod.current = 1;
	world.registry().emplace<LODComponent>(e, lod);
	MaterialComponent mat; mat.slotOverrides = { idOv }; // LOD0's slot 0 (= material a)
	world.registry().emplace<MaterialComponent>(e, mat);

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);
	REQUIRE(rw.objects.size() == 1);
	REQUIRE(rw.objects[0].sections.size() == 2);
	// LOD1 section 0 references b → LOD0 slot 1 (by id): no override there, own material.
	CHECK(rw.objects[0].sections[0].materialAssetId == idB);
	// LOD1 section 1 references a-lod1 (unknown to LOD0) → by index: LOD0 slot 1,
	// no override there either → keeps its own a-lod1.
	CHECK(rw.objects[0].sections[1].materialAssetId == idA1);

	// Now LOD1 with a section that maps to slot 0 by index: the override lands.
	const HE::UUID lod1b = registerTwoSlotMesh(cm, idA1, idB1, "lod1b");
	world.registry().get<MeshComponent>(e).meshAssetId = lod1b;
	world.registry().get<LODComponent>(e).levels[1].meshId = lod1b;
	RenderWorld rw2;
	ex.extract(world, rw2, 1.0f);
	REQUIRE(rw2.objects.size() == 1);
	REQUIRE(rw2.objects[0].sections.size() == 2);
	CHECK(rw2.objects[0].sections[0].materialAssetId == idOv); // slot 0 override, via the map
	CHECK(rw2.objects[0].sections[1].materialAssetId == idB1); // LOD1's own material stays

	// Drawing LOD0 itself: the override applies directly.
	world.registry().get<MeshComponent>(e).meshAssetId = lod0;
	RenderWorld rw3;
	ex.extract(world, rw3, 1.0f);
	REQUIRE(rw3.objects.size() == 1);
	REQUIRE(rw3.objects[0].sections.size() == 2);
	CHECK(rw3.objects[0].sections[0].materialAssetId == idOv);
	CHECK(rw3.objects[0].sections[1].materialAssetId == idB);
}

TEST_CASE("RenderExtractor: a LOD section with no material at all takes the LOD0 slot's")
{
	ContentManager cm;
	const HE::UUID idA = registerMaterial(cm, "a");
	const HE::UUID idB = registerMaterial(cm, "b");
	const HE::UUID lod0 = registerTwoSlotMesh(cm, idA, idB, "lod0");
	// LOD1 assembled without any material reference (an in-memory simplification).
	StaticMeshAsset m1; m1.type = HE::AssetType::StaticMesh; m1.name = "lod1";
	m1.indices = { 0,1,2, 3,4,5 };
	MeshSection s0; s0.indexCount = 3;
	MeshSection s1; s1.indexOffset = 3; s1.indexCount = 3;
	m1.sections = { s0, s1 };
	const HE::UUID lod1 = cm.registerStaticMesh(m1);

	HorizonWorld world;
	auto e = world.createEntity("lodded");
	world.registry().emplace<TransformComponent>(e, TransformComponent{});
	MeshComponent mc; mc.meshAssetId = lod1;
	world.registry().emplace<MeshComponent>(e, mc);
	LODComponent lod; lod.levels = { { lod0, 10.0f }, { lod1, 100.0f } }; lod.current = 1;
	world.registry().emplace<LODComponent>(e, lod);

	RenderExtractor ex; ex.setContentManager(&cm);
	RenderWorld rw;
	ex.extract(world, rw, 1.0f);
	REQUIRE(rw.objects.size() == 1);
	REQUIRE(rw.objects[0].sections.size() == 2);
	CHECK(rw.objects[0].sections[0].materialAssetId == idA); // inherited from LOD0 slot 0
	CHECK(rw.objects[0].sections[1].materialAssetId == idB); // … and slot 1

	// The same LOD1 with a whole-mesh override on the entity: the override wins, whole draw.
	MaterialComponent mat; mat.materialAssetId = idB;
	world.registry().emplace<MaterialComponent>(e, mat);
	RenderWorld rw2;
	ex.extract(world, rw2, 1.0f);
	REQUIRE(rw2.objects.size() == 1);
	CHECK(rw2.objects[0].sections.empty());
	CHECK(rw2.objects[0].materialAssetId == idB);
}

// ─── Shared cross-backend renderer helpers (audit 1a) ─────────────────────────
// These pure functions used to exist as one private copy per backend (OpenGL,
// Metal, Vulkan, D3D11, D3D12). The copies were kept in sync by hand, guarded
// only by comments. These tests are what replaces those comments: they pin the
// exact numbers the five backends have to agree on.

TEST_CASE("SsaoKernel: deterministic and inside the +Z unit hemisphere")
{
	const std::vector<glm::vec3> a = HE::BuildSSAOKernel(HE::kSsaoKernelSize);
	const std::vector<glm::vec3> b = HE::BuildSSAOKernel(HE::kSsaoKernelSize);
	REQUIRE(a.size() == static_cast<size_t>(HE::kSsaoKernelSize));

	// Same seed → same samples on every call and in every backend. If this ever
	// drifts, GL/Metal/Vulkan/D3D stop producing the same ambient occlusion.
	for (size_t i = 0; i < a.size(); ++i)
	{
		CHECK(a[i].x == b[i].x);
		CHECK(a[i].y == b[i].y);
		CHECK(a[i].z == b[i].z);
	}

	for (size_t i = 0; i < a.size(); ++i)
	{
		INFO("sample ", i);
		CHECK(a[i].z >= 0.0f);                    // hemisphere oriented to +Z (tangent space)
		CHECK(glm::length(a[i]) <= 1.0f);         // inside the unit sphere
		// Packed toward the origin: |sample| <= 0.1 + 0.9*t^2 with t = i/n.
		const float t   = static_cast<float>(i) / static_cast<float>(a.size());
		const float cap = 0.1f + 0.9f * t * t;
		CHECK(glm::length(a[i]) <= cap + 1e-5f);
	}
	// The very first sample is squeezed into the innermost 10% of the hemisphere.
	CHECK(glm::length(a[0]) <= 0.1f);

	// Exact value pin: the kernel is uploaded verbatim to five different GPUs.
	CHECK(a[0].x == doctest::Approx(-0.0183749106f));
	CHECK(a[0].y == doctest::Approx( 0.0315782912f));
	CHECK(a[0].z == doctest::Approx( 0.0095498776f));
}

TEST_CASE("SsaoKernel: rotation noise lies in the tangent plane; RGBA variant matches")
{
	const std::vector<glm::vec3> n    = HE::BuildSSAONoise(HE::kSsaoNoiseCount);
	const std::vector<glm::vec4> nRgba = HE::BuildSSAONoiseRGBA(HE::kSsaoNoiseCount);
	REQUIRE(n.size() == 16);
	REQUIRE(nRgba.size() == 16);

	for (size_t i = 0; i < n.size(); ++i)
	{
		INFO("noise ", i);
		CHECK(n[i].z == 0.0f);            // rotation happens IN the tangent plane
		CHECK(n[i].x >= -1.0f); CHECK(n[i].x < 1.0f);
		CHECK(n[i].y >= -1.0f); CHECK(n[i].y < 1.0f);
		// Vulkan uploads the padded form; it must be the same numbers.
		CHECK(nRgba[i].x == n[i].x);
		CHECK(nRgba[i].y == n[i].y);
		CHECK(nRgba[i].z == n[i].z);
		CHECK(nRgba[i].w == 0.0f);
	}
	CHECK(n[0].x == doctest::Approx( 0.7702374458f));
	CHECK(n[0].y == doctest::Approx( 0.1023778915f));
}

// FNV-1a over the raw bytes — a change of a single texel changes the digest.
static uint64_t heFnv1a(const void* data, size_t bytes)
{
	const unsigned char* p = static_cast<const unsigned char*>(data);
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < bytes; ++i) { h ^= p[i]; h *= 1099511628211ull; }
	return h;
}

TEST_CASE("SkyNoise3D: generated volume is byte-pinned")
{
	// HISTORY: the "pixelige Wolken" bug was fixed by replacing a 2D FBM with this
	// 3D noise volume, and the fix was validated by proving every backend baked
	// BYTE-IDENTICAL data. These digests are that proof, frozen. A failure here
	// means the sky changed on all five backends at once — re-pin only if that is
	// what you intended.
	const std::vector<uint16_t> v8 = HE::BuildSkyNoise3D(8);
	REQUIRE(v8.size() == 8u * 8u * 8u * 2u);          // interleaved RG16
	CHECK(heFnv1a(v8.data(), v8.size() * sizeof(uint16_t)) == 0x4018d777b550a138ull);

	const std::vector<uint16_t> v16 = HE::BuildSkyNoise3D(16);
	REQUIRE(v16.size() == 16u * 16u * 16u * 2u);
	CHECK(heFnv1a(v16.data(), v16.size() * sizeof(uint16_t)) == 0x00c5555fdb46da21ull);

	// R channel of voxel (0,0,0) is starHash(0,0,0) = 0 — the value-noise lattice
	// must line up with the shader's starHash or the stars/nebula shift.
	CHECK(v16[0] == 0u);

	// Deterministic across calls (no static state, no RNG carry-over).
	CHECK(HE::BuildSkyNoise3D(8) == v8);

	// The size every backend actually bakes, and the only one that takes the
	// threaded path (n >= 32) and wraps the 48³ Worley jitter table. Pinned from the
	// serial per-voxel-hash3 bake before the B7 speed-up (10.7 s -> 0.45 s).
	const std::vector<uint16_t> v256 = HE::BuildSkyNoise3D(256);
	REQUIRE(v256.size() == 256u * 256u * 256u * 2u);
	CHECK(heFnv1a(v256.data(), v256.size() * sizeof(uint16_t)) == 0x79c8e92e96950cc9ull);
}

TEST_CASE("SkyEnvBake: the IBL ambient cube face is pinned and backend-independent")
{
	// This bake IS the ambient light every lit surface receives, and OpenGL and
	// Metal must produce the same bytes from it (it used to be 88 duplicated lines
	// in each). A failure here means the ambient lighting changed on both backends
	// at once — re-pin only if that is what you intended.
	const glm::vec3 sun = glm::normalize(glm::vec3(0.3f, 0.6f, 0.2f));

	// The face-direction convention is the cubemap contract (slice order
	// +X,-X,+Y,-Y,+Z,-Z, shared by GL and Metal — no per-backend axis flip).
	CHECK(HE::SkyEnvFaceDirection(0, 0.0f, 0.0f) == glm::vec3( 1.0f, 0.0f, 0.0f));
	CHECK(HE::SkyEnvFaceDirection(1, 0.0f, 0.0f) == glm::vec3(-1.0f, 0.0f, 0.0f));
	CHECK(HE::SkyEnvFaceDirection(2, 0.0f, 0.0f) == glm::vec3( 0.0f, 1.0f, 0.0f));
	CHECK(HE::SkyEnvFaceDirection(3, 0.0f, 0.0f) == glm::vec3( 0.0f,-1.0f, 0.0f));
	CHECK(HE::SkyEnvFaceDirection(4, 0.0f, 0.0f) == glm::vec3( 0.0f, 0.0f, 1.0f));
	CHECK(HE::SkyEnvFaceDirection(5, 0.0f, 0.0f) == glm::vec3( 0.0f, 0.0f,-1.0f));

	// Digest over all six faces at 4². Quantised to 12 bits first, deliberately:
	// the bake is float and a raw-bits pin would be hostage to the compiler's
	// contraction choices, whereas the visible result is an 8-bit-ish colour.
	// Verified stable at -O0/-O2/-g and bit-identical to the pre-unification code.
	std::vector<uint16_t> q;
	for (int f = 0; f < 6; ++f)
	{
		const std::vector<float> face = HE::BuildSkyEnvFace(4, f, sun);
		REQUIRE(face.size() == 4u * 4u * 4u);          // RGBA32F, faceN² texels
		for (size_t i = 0; i < face.size(); ++i)
		{
			if (i % 4 == 3) CHECK(face[i] == 1.0f);    // alpha is always opaque
			const float c = glm::clamp(face[i], 0.0f, 1.0f);
			q.push_back(static_cast<uint16_t>(c * 4095.0f + 0.5f));
		}
	}
	// Re-pinned with the twilight-sky fix (atmoRaySphere's miss sentinel + the
	// twilight wedge + the horizon-derived ground haze). This sun is HIGH, so the
	// twilight terms are all zero here and the change is confined to the eight
	// just-below-horizon texels the widened ground band now reaches: 0.0007 on a
	// 0.24 value, a fifth of one 8-bit step. Daylight ambient is unchanged; what
	// the fix moves is dusk and dawn, which this sun does not sample.
	CHECK(heFnv1a(q.data(), q.size() * sizeof(uint16_t)) == 0x6991c028c3256941ull);

	// Row granularity must reproduce the whole-face path EXACTLY: OpenGL fans the
	// six faces out row-per-task over the thread pool while Metal loops the rows
	// serially, and the two have to bake identical cubes.
	for (int f = 0; f < 6; ++f)
	{
		const std::vector<float> whole = HE::BuildSkyEnvFace(8, f, sun);
		std::vector<float>       rows(8u * 8u * 4u);
		for (int t = 0; t < 8; ++t)
			HE::BuildSkyEnvFaceRow(8, f, t, sun, &rows[static_cast<size_t>(t) * 8 * 4]);
		CHECK(whole == rows);
	}

	// Sanity on the model itself: straight down is the flat ground colour, and the
	// bake keeps a sun disk (that is what carries the sun's energy into the
	// ambient — the shader's own skyColor drops it).
	const glm::vec3 down = HE::SkyColorCPU(glm::vec3(0.0f, -1.0f, 0.0f), sun);
	CHECK(down.r == doctest::Approx(0.24f));
	CHECK(down.g == doctest::Approx(0.23f));
	CHECK(down.b == doctest::Approx(0.21f));
	// The sun disk is pinned by VALUE, not by a ">" threshold. The 4x4 face digest
	// above cannot see it at all — the disk is pow(dot,1800)*14, far too tight to
	// land on any texel of a 4x4 face — so halving the amplitude or the exponent
	// slipped through a bare `atSun.r > 10.0f`. These two samples close that:
	//   - straight at the sun pins the AMPLITUDE (the 14.0 term),
	//   - 1.6 degrees off pins the EXPONENT: pow(cos(1.6deg), 1800) is near half,
	//     so the disk's falloff width is what this number measures.
	// Tolerance is 1%, not a tight epsilon: these are ~30-iteration float sums, so
	// FP contraction moves them ~0.2% between -O0 and -O2 and between compilers.
	// 1% still catches what matters — halving the amplitude shifts atSun by ~12%,
	// and 1800->1200 shifts the off-axis sample by ~18%.
	const glm::vec3 atSun = HE::SkyColorCPU(sun, sun);
	CHECK(atSun.r == doctest::Approx(17.118f).epsilon(0.01));
	CHECK(atSun.g == doctest::Approx(16.583f).epsilon(0.01));
	CHECK(atSun.b == doctest::Approx(15.523f).epsilon(0.01));

	const glm::vec3 sunAxis = glm::normalize(glm::cross(sun, glm::vec3(0.0f, 1.0f, 0.0f)));
	const float     theta   = 1.6f * 3.14159265f / 180.0f;
	const glm::vec3 offSun  = glm::normalize(sun * std::cos(theta) + sunAxis * std::sin(theta));
	const glm::vec3 atOff   = HE::SkyColorCPU(offSun, sun);
	CHECK(atOff.r == doctest::Approx(9.899f).epsilon(0.01));
	// Deterministic across calls (pure functions, no cached state).
	CHECK(HE::BuildSkyEnvFace(4, 0, sun) == HE::BuildSkyEnvFace(4, 0, sun));
}

// The GI-reflection sky cube (topic 173) is the sky PASS rasterised into six
// faces, with SkyCubeFaceInvViewProj standing in for the camera. The sky shader
// takes its view direction as normalize(M*(ndc,+1,1)/w - M*(ndc,-1,1)/w), so for
// every texel that must be the direction a cube SAMPLE of that texel means —
// SkyEnvFaceDirection, the convention m_skyEnvCube is uploaded in and both
// backends sample. A wrong sign here mirrors the clouds in every reflection
// without any other symptom. Row order differs per rasteriser: Metal puts NDC
// y = +1 in row 0, OpenGL puts NDC y = -1 there.
TEST_CASE("SkyCubeFaceInvViewProj: the sky pass sees each texel's cube direction on both row orders")
{
	const glm::vec3 cam(12.0f, 305.0f, -40.0f); // off-origin: the camera must cancel out
	const int N = 8;
	for (int rowZeroAtTop = 0; rowZeroAtTop < 2; ++rowZeroAtTop)
		for (int f = 0; f < 6; ++f)
		{
			const glm::mat4 m = HE::SkyCubeFaceInvViewProj(f, cam, rowZeroAtTop != 0);
			for (int t = 0; t < N; ++t)
				for (int s = 0; s < N; ++s)
				{
					const float u = (s + 0.5f) / N * 2.0f - 1.0f;   // texel column → cube u
					const float v = (t + 0.5f) / N * 2.0f - 1.0f;   // texel row → cube v
					const float x = u;
					const float y = rowZeroAtTop ? -v : v;          // row → NDC y
					const glm::vec4 p1 = m * glm::vec4(x, y,  1.0f, 1.0f);
					const glm::vec4 p0 = m * glm::vec4(x, y, -1.0f, 1.0f);
					const glm::vec3 dir = glm::normalize(glm::vec3(p1) / p1.w - glm::vec3(p0) / p0.w);
					const glm::vec3 want = glm::normalize(HE::SkyEnvFaceDirection(f, u, v));
					CHECK(glm::dot(dir, want) > 0.99999f);
				}
			// The near point sits at the camera side of the direction (clouds
			// march from the camera, not from the origin).
			const glm::vec4 p0 = m * glm::vec4(0.0f, 0.0f, -1.0f, 1.0f);
			CHECK(glm::distance(glm::vec3(p0) / p0.w, cam) < 1.0f);
		}
}

// The sky used to fall off a cliff at sunset: atmoRaySphere returned a POSITIVE
// near distance for "the sun ray misses the planet", which the sun-visibility test
// read as "shadowed" — so every sample whose sun ray cleared the planet entirely
// was skipped, and the scattering integral hit exactly zero at sunY = 0. On screen
// that was a black sky under clouds the sun was still lighting, with a hard bright
// band along the horizon. This pins the shape of the ramp, not its exact values.
TEST_CASE("SkyEnvBake: the sky darkens smoothly through sunset, never off a cliff")
{
	// Sun sinking along +X, sampled from well above the horizon into deep night.
	const float elev[] = { 0.20f, 0.10f, 0.05f, 0.02f, 0.0f, -0.02f, -0.05f,
	                       -0.09f, -0.14f, -0.20f, -0.28f };
	auto sunAt = [](float y) {
		return glm::normalize(glm::vec3(std::sqrt(std::max(1e-6f, 1.0f - y * y)), y, 0.0f));
	};
	auto lum = [](const glm::vec3& c) { return 0.299f * c.r + 0.587f * c.g + 0.114f * c.b; };

	const glm::vec3 zenith(0.0f, 1.0f, 0.0f);
	const glm::vec3 antiSun = glm::normalize(glm::vec3(-1.0f, 0.03f, 0.0f)); // horizon, away from the sun

	float prevZ = lum(HE::SkyColorCPU(zenith,  sunAt(elev[0])));
	float prevA = lum(HE::SkyColorCPU(antiSun, sunAt(elev[0])));
	for (size_t i = 1; i < std::size(elev); ++i)
	{
		const glm::vec3 s = sunAt(elev[i]);
		const float z = lum(HE::SkyColorCPU(zenith,  s));
		const float a = lum(HE::SkyColorCPU(antiSun, s));

		// Never black. The old code gave 0.008 at the zenith while the sun was
		// still ABOVE the horizon, and 0.019 on the anti-sun horizon.
		CHECK(z > 0.015f);
		CHECK(a > 0.015f);
		// No step steeper than 3x — the cliff was 9x at the zenith and 35x on the
		// anti-sun horizon in ONE step.
		CHECK(prevZ < z * 3.0f);
		CHECK(prevA < a * 3.0f);
		// The zenith only ever dims. The anti-solar horizon is allowed a small
		// rise: that band really does brighten for a few minutes after sunset
		// (the Belt of Venus), and the twilight wedge reproduces it. Bounded, so
		// an accidental flat lift of the whole sky still trips this.
		CHECK(z <= prevZ + 1e-4f);
		CHECK(a <= prevA * 1.25f + 1e-4f);
		prevZ = z; prevA = a;
	}

	// Twilight is warm toward the sun and cool away from it — the wedge is a
	// direction-dependent term, not a flat lift of the whole sky.
	const glm::vec3 dusk    = sunAt(-0.08f);
	const glm::vec3 toSun   = HE::SkyColorCPU(glm::normalize(glm::vec3( 1.0f, 0.05f, 0.0f)), dusk);
	const glm::vec3 awaySun = HE::SkyColorCPU(glm::normalize(glm::vec3(-1.0f, 0.05f, 0.0f)), dusk);
	CHECK(toSun.r > toSun.b);        // warm on the sun side
	CHECK(awaySun.b > awaySun.r);    // cool opposite it
	CHECK(toSun.r > awaySun.r * 3.0f);

	// ...and it is gone by the middle of the night, rather than leaving a
	// permanent glow pinned at the sunY clamp.
	const glm::vec3 midnight = HE::SkyColorCPU(glm::normalize(glm::vec3(1.0f, 0.05f, 0.0f)),
	                                           glm::vec3(0.0f, -1.0f, 0.0f));
	CHECK(midnight.r < midnight.b);
}

TEST_CASE("SeedWeatherParticles: both backend lane layouts carry identical particles")
{
	// The two backends' simulation shaders read the 8-float record differently, so
	// the seeder takes the lane order as a parameter. What must NOT differ is the
	// particles themselves: same positions, same seeds, same velocities — only
	// their slots move. Before this was shared, GL and Metal each had their own
	// copy of the RNG and the lane maths, so a change to one silently desynced the
	// look of a downpour between backends.
	IRenderer::GpuParticleParams p{};
	p.cameraPos   = { 10.0f, 5.0f, -3.0f };
	p.boxTop      = 20.0f;
	p.boxHalf     = 15.0f;
	p.groundLevel = 0.0f;
	p.fallSpeed   = 9.0f;
	p.windVec     = { 2.0f, 0.0f, -1.0f };
	p.isSnow      = false;

	constexpr int kN = 4;
	std::vector<float> gl(kN * HE::kWeatherParticleFloats, 0.0f);
	HE::SeedWeatherParticles(p, kN, HE::WeatherParticleLayout::PosVelLifeSeed, gl.data());
	std::vector<float> mt(kN * HE::kWeatherParticleFloats, 0.0f);
	HE::SeedWeatherParticles(p, kN, HE::WeatherParticleLayout::PosLifeVelSeed, mt.data());

	for (int i = 0; i < kN; ++i)
	{
		const float* g = &gl[static_cast<size_t>(i) * HE::kWeatherParticleFloats];
		const float* m = &mt[static_cast<size_t>(i) * HE::kWeatherParticleFloats];
		// Lanes 0..2 (position) and lane 7 (seed) are layout-invariant.
		for (int k = 0; k < 3; ++k) CHECK(g[k] == m[k]);
		CHECK(g[7] == m[7]);
		// The permutation itself: GL [vx,vy,vz,life], Metal [life,vx,vy,vz].
		CHECK(g[3] == m[4]);  // vx
		CHECK(g[4] == m[5]);  // vy
		CHECK(g[5] == m[6]);  // vz
		CHECK(g[6] == m[3]);  // life
		// Life expires exactly as the drop reaches the ground plane.
		CHECK(g[6] == doctest::Approx((g[1] - p.groundLevel) / p.fallSpeed));
		// The pool is spread evenly so `step(seed, coverage)` keeps a coverage
		// fraction alive — an uneven spread would make coverage non-linear.
		CHECK(g[7] == doctest::Approx((i + 0.5f) / static_cast<float>(kN)));
	}

	// Pin the RNG itself: these are the first record's values. The generator is a
	// fixed golden-ratio start value plus an LCG precisely so a downpour looks the
	// same on every backend and every run — reseeding it is a visual change.
	CHECK(gl[0] == doctest::Approx(22.322083f).epsilon(0.0001));
	CHECK(gl[1] == doctest::Approx(6.524979f).epsilon(0.0001));
	CHECK(gl[2] == doctest::Approx(-10.547133f).epsilon(0.0001));

	// Snow is blown around far less than rain by the same wind (0.3 vs 1.2), and
	// that is the only thing isSnow changes here — positions must be untouched.
	std::vector<float> snow(kN * HE::kWeatherParticleFloats, 0.0f);
	p.isSnow = true;
	HE::SeedWeatherParticles(p, kN, HE::WeatherParticleLayout::PosVelLifeSeed, snow.data());
	CHECK(snow[0] == doctest::Approx(gl[0]));
	CHECK(snow[1] == doctest::Approx(gl[1]));
	CHECK(snow[3] == doctest::Approx(p.windVec.x * 0.3f));
	CHECK(gl[3]   == doctest::Approx(p.windVec.x * 1.2f));
	CHECK(snow[4] == doctest::Approx(-p.fallSpeed)); // gravity is unchanged
}

TEST_CASE("CloudWindVector: 0 degrees drifts toward -Z (north), clockwise from there")
{
	IRenderer::EnvironmentSettings env;
	env.windSpeed = 1.0f;

	// windDirection is the compass direction the clouds drift TOWARD.
	env.windDirection = 0.0f;                       // north = -Z
	glm::vec3 w = HE::CloudWindVector(env);
	CHECK(w.x == doctest::Approx(0.0f).epsilon(1e-6));
	CHECK(w.y == 0.0f);
	CHECK(w.z == doctest::Approx(-0.025f));

	env.windDirection = 90.0f;                      // east = +X
	w = HE::CloudWindVector(env);
	CHECK(w.x == doctest::Approx(0.025f));
	CHECK(w.z == doctest::Approx(0.0f).epsilon(1e-6));

	env.windDirection = 180.0f;                     // south = +Z
	w = HE::CloudWindVector(env);
	CHECK(w.z == doctest::Approx(0.025f));

	env.windDirection = 270.0f;                     // west = -X
	w = HE::CloudWindVector(env);
	CHECK(w.x == doctest::Approx(-0.025f));

	// Speed scales linearly; the horizontal plane is never left.
	env.windDirection = 30.0f;
	env.windSpeed     = 4.0f;
	w = HE::CloudWindVector(env);
	CHECK(w.y == 0.0f);
	CHECK(glm::length(w) == doctest::Approx(0.1f));

	env.windSpeed = 0.0f;
	CHECK(glm::length(HE::CloudWindVector(env)) == doctest::Approx(0.0f));
}

TEST_CASE("RenderWorld::dominantDirectionalLight picks the brightest directional light")
{
	RenderWorld rw;

	// No lights at all → false, direction falls back to the sky-dome sun, colour
	// is HARD ZERO (never the environment sun, see the header comment).
	{
		glm::vec3 toward(0.0f), color(1.0f);
		CHECK(rw.dominantDirectionalLight(toward, color) == false);
		CHECK(color == glm::vec3(0.0f));
		CHECK(glm::length(toward) == doctest::Approx(1.0f));
	}

	// Point/spot lights are NOT candidates however bright.
	{
		LightData p; p.type = 1; p.intensity = 100.0f; p.direction = glm::vec3(0,-1,0);
		LightData s; s.type = 2; s.intensity = 100.0f; s.direction = glm::vec3(0,-1,0);
		rw.lights = { p, s };
		glm::vec3 toward(0.0f), color(1.0f);
		CHECK(rw.dominantDirectionalLight(toward, color) == false);
		CHECK(color == glm::vec3(0.0f));
	}

	// Brightest directional wins; `toward` is the NEGATED travel direction.
	{
		LightData dim;    dim.type = 0;    dim.intensity = 0.5f; dim.direction = glm::vec3(1,0,0);
		dim.color = glm::vec3(1,0,0);
		LightData bright; bright.type = 0; bright.intensity = 3.0f; bright.direction = glm::vec3(0,-1,0);
		bright.color = glm::vec3(0,1,0);
		LightData point;  point.type = 1;  point.intensity = 99.0f; point.direction = glm::vec3(0,0,-1);
		rw.lights = { dim, point, bright };

		glm::vec3 toward(0.0f), color(0.0f);
		CHECK(rw.dominantDirectionalLight(toward, color) == true);
		CHECK(toward.x == doctest::Approx(0.0f));
		CHECK(toward.y == doctest::Approx(1.0f));   // light travels -Y → toward is +Y
		CHECK(toward.z == doctest::Approx(0.0f));
		CHECK(color.g == doctest::Approx(3.0f));    // color * intensity
		CHECK(color.r == doctest::Approx(0.0f));
	}

	// Zero-intensity directionals are skipped entirely.
	{
		LightData off; off.type = 0; off.intensity = 0.0f; off.direction = glm::vec3(0,-1,0);
		rw.lights = { off };
		glm::vec3 toward(0.0f), color(1.0f);
		CHECK(rw.dominantDirectionalLight(toward, color) == false);
		CHECK(color == glm::vec3(0.0f));
	}

	// TIE-BREAK: the comparison is a strict `>`, so on equal intensity the FIRST
	// light in extractor order wins. Backends relied on this implicitly.
	{
		LightData first;  first.type = 0;  first.intensity = 2.0f;
		first.direction = glm::vec3(0,-1,0); first.color = glm::vec3(1,0,0);
		LightData second; second.type = 0; second.intensity = 2.0f;
		second.direction = glm::vec3(0,-1,0); second.color = glm::vec3(0,0,1);
		rw.lights = { first, second };
		glm::vec3 toward(0.0f), color(0.0f);
		CHECK(rw.dominantDirectionalLight(toward, color) == true);
		CHECK(color.r == doctest::Approx(2.0f));   // first won
		CHECK(color.b == doctest::Approx(0.0f));
	}

	// A degenerate (zero-length) direction is treated as "nothing shines" — the
	// normalize would otherwise produce NaNs on five GPUs.
	{
		LightData bad; bad.type = 0; bad.intensity = 5.0f; bad.direction = glm::vec3(0.0f);
		rw.lights = { bad };
		glm::vec3 toward(0.0f), color(1.0f);
		CHECK(rw.dominantDirectionalLight(toward, color) == false);
		CHECK(color == glm::vec3(0.0f));
	}
}

TEST_CASE("BuildPackedLightArray: order, filtering and encoding are the shader contract")
{
	RenderWorld rw;
	LightData dir;   dir.type = 0;   dir.intensity = 5.0f;
	LightData pt;    pt.type  = 1;   pt.intensity  = 2.0f;
	pt.position = glm::vec3(1,2,3); pt.range = 7.0f; pt.color = glm::vec3(1,0.5f,0.25f);
	pt.direction = glm::vec3(0,-1,0); pt.spotAngleCos = 0.0f;
	LightData off;   off.type = 1;   off.intensity = 0.0f;   // switched off → skipped
	LightData spot;  spot.type = 2;  spot.intensity = 3.0f;
	spot.position = glm::vec3(-1,0,0); spot.range = 0.0f;     // range 0 → clamped
	spot.spotAngleCos = 0.7f; spot.direction = glm::vec3(0,0,-1);

	rw.lights = { dir, pt, off, spot };
	const HE::PackedLightArray a = HE::BuildPackedLightArray(rw);

	// Directional and zero-intensity lights are dropped; the rest keep extractor order.
	REQUIRE(a.count == 2);
	CHECK(a.posRange[0] == glm::vec4(1,2,3,7));
	CHECK(a.colorType[0].x == doctest::Approx(2.0f));       // color * intensity
	CHECK(a.colorType[0].y == doctest::Approx(1.0f));
	CHECK(a.colorType[0].w == doctest::Approx(1.0f));       // LightType point
	CHECK(a.dirCos[0].w    == doctest::Approx(0.0f));

	CHECK(a.posRange[1].x == doctest::Approx(-1.0f));
	CHECK(a.posRange[1].w == doctest::Approx(1e-4f));       // range floored, never 0
	CHECK(a.colorType[1].w == doctest::Approx(2.0f));       // LightType spot
	CHECK(a.dirCos[1].w    == doctest::Approx(0.7f));

	// Hard clamp at 8 accepted lights — the uniform arrays are exactly that long.
	rw.lights.clear();
	for (int i = 0; i < 20; ++i)
	{
		LightData l; l.type = 1; l.intensity = 1.0f;
		l.position = glm::vec3(static_cast<float>(i), 0.0f, 0.0f);
		rw.lights.push_back(l);
	}
	const HE::PackedLightArray full = HE::BuildPackedLightArray(rw);
	CHECK(full.count == HE::kMaxLightWindow);
	CHECK(full.posRange[0].x == doctest::Approx(0.0f));     // first eight, in order
	CHECK(full.posRange[7].x == doctest::Approx(7.0f));
}

TEST_CASE("BuildMaskedLocalLights: counts within the 8-light window, fills the first 4")
{
	RenderWorld rw;
	auto local = [](float x) { LightData l; l.type = 1; l.intensity = 1.0f;
	                           l.position = glm::vec3(x,0,0); l.range = 5.0f; return l; };

	// A directional light INSIDE the window consumes a window slot but no mask
	// channel — the fragment shader's channel index counts type != 0 only.
	LightData dir; dir.type = 0; dir.intensity = 1.0f;
	rw.lights = { dir, local(1), local(2), local(3), local(4), local(5) };
	const HE::PackedLocalShadowLights m = HE::BuildMaskedLocalLights(rw);
	CHECK(m.count == HE::kMaxMaskedLocalLights);            // clamped to 4
	CHECK(m.posRange[0].x == doctest::Approx(1.0f));
	CHECK(m.posRange[3].x == doctest::Approx(4.0f));
	CHECK(m.posRange[3].w == doctest::Approx(5.0f));

	// Lights BEYOND the 8-light window are invisible here even if the first eight
	// slots hold no local light at all.
	rw.lights.clear();
	for (int i = 0; i < 8; ++i) { LightData d; d.type = 0; d.intensity = 1.0f; rw.lights.push_back(d); }
	rw.lights.push_back(local(99.0f));
	const HE::PackedLocalShadowLights none = HE::BuildMaskedLocalLights(rw);
	CHECK(none.count == 0);

	// Unlike BuildPackedLightArray this scan does NOT filter on intensity: the
	// shader's channel counter doesn't either, so dropping dark lights here would
	// shift every later light's mask channel.
	rw.lights.clear();
	LightData dark = local(1.0f); dark.intensity = 0.0f;
	rw.lights = { dark, local(2.0f) };
	const HE::PackedLocalShadowLights dk = HE::BuildMaskedLocalLights(rw);
	CHECK(dk.count == 2);
	CHECK(dk.posRange[0].x == doctest::Approx(1.0f));
}

TEST_CASE("BuildClusterLights: scatter, window split, mask channels and caps are the shader contract")
{
	// Camera at the origin looking down -Z (GL convention, the matrices the
	// scatter projects with), 60° vertical fov, 16:9.
	RenderWorld rw;
	rw.camera.view       = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	rw.camera.projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
	rw.camera.position   = glm::vec3(0.0f);

	auto local = [](glm::vec3 p, float range, uint8_t type = 1) {
		LightData l; l.type = type; l.intensity = 1.0f; l.position = p; l.range = range; return l; };
	auto cell = [](int x, int y, int z) { return (z * HE::kClusterGridY + y) * HE::kClusterGridX + x; };
	auto inCell = [&](const HE::ClusterLightBuild& b, int x, int y, int z, uint32_t li) {
		const glm::uvec2 g = b.grid[cell(x, y, z)];
		for (uint32_t k = 0; k < g.y; ++k) if (b.indices[g.x + k] == li) return true;
		return false;
	};

	SUBCASE("one light straight ahead lands in the centre column of its depth slices")
	{
		rw.lights = { local(glm::vec3(0.0f, 0.0f, -10.0f), 1.0f) };
		const HE::ClusterLightBuild b = HE::BuildClusterLights(rw, false, false);
		REQUIRE(b.lightCount == 1);
		CHECK(b.grid.size() == static_cast<size_t>(HE::kClusterCount));
		CHECK(b.params.x == doctest::Approx(HE::kClusterGridX));
		CHECK(b.params.z == doctest::Approx(HE::kClusterGridZ));
		CHECK(b.camFwd.z == doctest::Approx(-1.0f));
		CHECK(b.camFwd.w == doctest::Approx(HE::kClusterNear));
		// log slice of view-z 9..11 with 24 slices over 0.1..1000: 11 and 12.
		const float sliceScale = HE::kClusterGridZ / std::log(HE::kClusterFar / HE::kClusterNear);
		const int z0 = static_cast<int>(std::log(9.0f  / HE::kClusterNear) * sliceScale);
		const int z1 = static_cast<int>(std::log(11.0f / HE::kClusterNear) * sliceScale);
		CHECK(inCell(b, HE::kClusterGridX / 2, HE::kClusterGridY / 2, z0, 0));
		CHECK(inCell(b, HE::kClusterGridX / 2, HE::kClusterGridY / 2, z1, 0));
		CHECK_FALSE(inCell(b, 0, 0, z0, 0));                      // not the screen corner
		CHECK_FALSE(inCell(b, HE::kClusterGridX / 2, HE::kClusterGridY / 2, 0, 0)); // not the near slice
		// 4 vec4 per light, in the documented order.
		REQUIRE(b.lights.size() == 4);
		CHECK(b.lights[0] == glm::vec4(0.0f, 0.0f, -10.0f, 1.0f));
		CHECK(b.lights[3].x == doctest::Approx(1.0f));            // range
		CHECK(b.lights[3].y == doctest::Approx(0.0f));            // no atlas layer
		CHECK(b.lights[3].z == doctest::Approx(0.0f));            // no mask channel
	}

	SUBCASE("screen rows use a TOP-LEFT origin: a light above the centre lands in the upper rows")
	{
		rw.lights = { local(glm::vec3(0.0f, 3.0f, -10.0f), 1.0f) };
		const HE::ClusterLightBuild b = HE::BuildClusterLights(rw, false, false);
		REQUIRE(b.lightCount == 1);
		const float sliceScale = HE::kClusterGridZ / std::log(HE::kClusterFar / HE::kClusterNear);
		const int z = static_cast<int>(std::log(10.0f / HE::kClusterNear) * sliceScale);
		bool upper = false, lower = false;
		for (int y = 0; y < HE::kClusterGridY; ++y)
			if (inCell(b, HE::kClusterGridX / 2, y, z, 0)) (y < HE::kClusterGridY / 2 ? upper : lower) = true;
		CHECK(upper);
		CHECK_FALSE(lower);
	}

	SUBCASE("bottomLeftOrigin (OpenGL gl_FragCoord) mirrors the rows and nothing else")
	{
		rw.lights = { local(glm::vec3(2.0f, 3.0f, -10.0f), 1.0f) };
		const HE::ClusterLightBuild top = HE::BuildClusterLights(rw, false, false);
		const HE::ClusterLightBuild gl  = HE::BuildClusterLights(rw, false, false, /*bottomLeftOrigin=*/true);
		REQUIRE(top.lightCount == 1);
		REQUIRE(gl.lightCount == 1);
		CHECK(gl.lights == top.lights);
		CHECK(gl.params == top.params);
		CHECK(gl.camFwd == top.camFwd);
		// Above the centre: upper rows top-left, lower rows bottom-left — and
		// exactly the mirrored cell set (same columns, same slices).
		int touched = 0;
		for (int z = 0; z < HE::kClusterGridZ; ++z)
			for (int y = 0; y < HE::kClusterGridY; ++y)
				for (int x = 0; x < HE::kClusterGridX; ++x)
				{
					const bool t = inCell(top, x, y, z, 0);
					CHECK(t == inCell(gl, x, HE::kClusterGridY - 1 - y, z, 0));
					if (t) { ++touched; CHECK(y < HE::kClusterGridY / 2); }
				}
		CHECK(touched > 0);
	}

	SUBCASE("FillMaterialClusterParams hands over the gate and the grid, nothing else")
	{
		rw.lights = { local(glm::vec3(0.0f, 0.0f, -10.0f), 1.0f) };
		const HE::ClusterLightBuild b = HE::BuildClusterLights(rw, false, false);
		HE::MaterialShaderLibrary::Lighting ml;
		HE::FillMaterialLightWindow(rw, ml, false);
		const HE::MaterialShaderLibrary::Lighting window = ml;
		CHECK(ml.clusterParams[0] == 0.0f);                       // default: gate off
		HE::FillMaterialClusterParams(b, ml);
		for (int c = 0; c < 4; ++c)
		{
			CHECK(ml.clusterParams[c] == b.params[c]);
			CHECK(ml.clusterCamFwd[c] == b.camFwd[c]);
		}
		CHECK(ml.clusterParams[0] > 0.5f);                        // the shader's gate test
		// The window is untouched: a plain material reading the same block
		// still sees its point light (the clustered variant skips it itself).
		CHECK(ml.counts[0] == window.counts[0]);
		CHECK(ml.counts[0] == doctest::Approx(1.0f));
		CHECK(std::memcmp(ml.lightPos, window.lightPos, sizeof(ml.lightPos)) == 0);
		CHECK(std::memcmp(ml.lightParams, window.lightParams, sizeof(ml.lightParams)) == 0);
	}

	SUBCASE("directional lights stay in the window; local lights leave it; lights behind the camera vanish")
	{
		LightData dir; dir.type = 0; dir.intensity = 2.0f; dir.direction = glm::vec3(0.0f, -1.0f, 0.0f);
		rw.lights = { local(glm::vec3(0.0f, 0.0f, -5.0f), 1.0f), dir,
		              local(glm::vec3(0.0f, 0.0f, +5.0f), 1.0f) }; // behind the camera
		const HE::ClusterLightBuild b = HE::BuildClusterLights(rw, false, false);
		CHECK(b.lightCount == 1);
		CHECK(b.droppedLights == 0);                              // behind ≠ dropped, just culled
		const HE::DirectionalLightWindow w = HE::BuildDirectionalLightWindow(rw);
		REQUIRE(w.count == 1);
		CHECK(w.pos[0].w == doctest::Approx(0.0f));
		CHECK(w.color[0].w == doctest::Approx(2.0f));
		CHECK(w.params[0].y == doctest::Approx(-1.0f));           // built-in "no atlas layer"
	}

	SUBCASE("GI mask channel and atlas layer follow the window's exact scans")
	{
		LightData dir; dir.type = 0; dir.intensity = 1.0f;
		LightData a = local(glm::vec3(1.0f, 0.0f, -10.0f), 1.0f); a.shadowLayer = 6;
		LightData c = local(glm::vec3(-1.0f, 0.0f, -10.0f), 1.0f, 2);
		rw.lights = { dir, a, c };
		const HE::ClusterLightBuild on = HE::BuildClusterLights(rw, true, true);
		REQUIRE(on.lightCount == 2);
		CHECK(on.lights[0 * 4 + 3].y == doctest::Approx(7.0f));   // layer 6 → stored + 1
		CHECK(on.lights[0 * 4 + 3].z == doctest::Approx(1.0f));   // channel 0 → stored + 1
		CHECK(on.lights[1 * 4 + 3].y == doctest::Approx(0.0f));   // casts no local shadow
		CHECK(on.lights[1 * 4 + 3].z == doctest::Approx(2.0f));   // channel 1 (dir consumed none)
		CHECK(on.lights[1 * 4 + 0].w == doctest::Approx(2.0f));   // spot
		// Neither gate set → both lanes 0, whatever the light says.
		const HE::ClusterLightBuild off = HE::BuildClusterLights(rw, false, false);
		CHECK(off.lights[0 * 4 + 3].y == doctest::Approx(0.0f));
		CHECK(off.lights[0 * 4 + 3].z == doctest::Approx(0.0f));
		// Beyond the 8-light window there is no mask channel even with GI on.
		rw.lights.clear();
		for (int i = 0; i < 9; ++i) rw.lights.push_back(local(glm::vec3(0.0f, 0.0f, -10.0f - i), 1.0f));
		const HE::ClusterLightBuild many = HE::BuildClusterLights(rw, false, true);
		REQUIRE(many.lightCount == 9);
		CHECK(many.lights[3 * 4 + 3].z == doctest::Approx(4.0f)); // 4th local light → channel 3
		CHECK(many.lights[4 * 4 + 3].z == doctest::Approx(0.0f)); // 5th: mask is RGBA, no channel
		CHECK(many.lights[8 * 4 + 3].z == doctest::Approx(0.0f)); // 9th: outside the window
	}

	SUBCASE("caps: the 8-light limit is gone, the 256-light cap and the index cap drop whole lights")
	{
		rw.lights.clear();
		for (int i = 0; i < 300; ++i)
			rw.lights.push_back(local(glm::vec3((i % 10) - 5.0f, (i / 10) % 5 - 2.0f, -20.0f - i / 50), 0.5f));
		const HE::ClusterLightBuild b = HE::BuildClusterLights(rw, false, false);
		CHECK(b.lightCount == HE::kMaxClusteredLights);
		CHECK(b.droppedLights == 300 - HE::kMaxClusteredLights);
		CHECK(b.lights.size() == static_cast<size_t>(HE::kMaxClusteredLights) * 4);
		CHECK(b.indices.size() <= static_cast<size_t>(HE::kMaxClusterIndices));
		// Every grid entry stays inside the index list.
		for (const glm::uvec2& g : b.grid) CHECK(g.x + g.y <= b.indices.size());

		// A light whose bounds swallow the camera covers the WHOLE grid — and a
		// handful of those exhaust the index cap, dropping the rest entirely
		// rather than lighting some tiles and not others.
		rw.lights.clear();
		for (int i = 0; i < 40; ++i) rw.lights.push_back(local(glm::vec3(0.0f), 2000.0f));
		const HE::ClusterLightBuild huge = HE::BuildClusterLights(rw, false, false);
		CHECK(huge.lightCount == HE::kMaxClusterIndices / HE::kClusterCount);
		CHECK(huge.lightCount + huge.droppedLights == 40);
		CHECK(huge.indices.size() == static_cast<size_t>(huge.lightCount) * HE::kClusterCount);
	}

	SUBCASE("no light at all still yields non-empty buffers")
	{
		rw.lights.clear();
		const HE::ClusterLightBuild b = HE::BuildClusterLights(rw, false, false);
		CHECK(b.lightCount == 0);
		CHECK(b.lights.size() == 1);
		CHECK(b.indices.size() == 1);
		for (const glm::uvec2& g : b.grid) CHECK(g.y == 0u);
	}
}

TEST_CASE("RenderSorter: transparency partition uses the tinted opacity")
{
	std::vector<DrawCall> calls(4);
	calls[0].opacity = 1.0f;                                            // opaque
	calls[1].opacity = 0.5f;                                            // translucent material
	calls[2].opacity = 1.0f; calls[2].instanceTint.a = 0.25f;           // tint-driven fade
	calls[3].opacity = 0.9995f;                                         // within the epsilon → opaque

	CHECK(RenderSorter::isTransparent(calls[0]) == false);
	CHECK(RenderSorter::isTransparent(calls[1]) == true);
	CHECK(RenderSorter::isTransparent(calls[2]) == true);
	CHECK(RenderSorter::isTransparent(calls[3]) == false);
	CHECK(RenderSorter::effectiveOpacity(calls[2]) == doctest::Approx(0.25f));

	std::vector<const DrawCall*> opaque, transparent;
	RenderSorter::partitionByOpacity(calls, opaque, transparent);
	REQUIRE(opaque.size() == 2);
	REQUIRE(transparent.size() == 2);
	// Record order is preserved inside each bucket (the opaque pass batches runs).
	CHECK(opaque[0] == &calls[0]);
	CHECK(opaque[1] == &calls[3]);
	CHECK(transparent[0] == &calls[1]);
	CHECK(transparent[1] == &calls[2]);
}

TEST_CASE("RenderSorter: the section-unaware partition keeps slot 0 and drops the other slots")
{
	// A backend that draws the whole index buffer per DrawCall (none since the
	// section port — D3D11, D3D12 and Vulkan all pass sectionAware now) must of
	// a multi-section mesh's per-slot draws only ever see slot 0 (the mesh's
	// own material, one draw, as before sections existed). Whole-mesh draws
	// (sectionIndex -1) pass untouched. That is the DEFAULT mode: a caller that
	// says nothing must never get a later slot handed to it.
	std::vector<DrawCall> calls(4);
	calls[0].sectionIndex = -1;                                   // plain one-section mesh
	calls[1].sectionIndex = 0;  calls[1].indexCount = 36;         // slot 0 of a sectioned mesh
	calls[2].sectionIndex = 1;  calls[2].indexOffset = 36; calls[2].indexCount = 24;
	calls[3].sectionIndex = 2;  calls[3].opacity = 0.5f;          // a translucent later slot

	std::vector<const DrawCall*> opaque, transparent;
	RenderSorter::partitionByOpacity(calls, opaque, transparent);
	REQUIRE(opaque.size() == 2);
	CHECK(opaque[0] == &calls[0]);
	CHECK(opaque[1] == &calls[1]);
	CHECK(transparent.empty());

	// The section-AWARE mode (D3D11, D3D12, Vulkan — each applies indexOffset/
	// indexCount per draw) gets every slot, still in record order and still
	// split by opacity.
	RenderSorter::partitionByOpacity(calls, opaque, transparent, /*sectionAware=*/true);
	REQUIRE(opaque.size() == 3);
	CHECK(opaque[0] == &calls[0]);
	CHECK(opaque[1] == &calls[1]);
	CHECK(opaque[2] == &calls[2]);
	REQUIRE(transparent.size() == 1);
	CHECK(transparent[0] == &calls[3]);
}

TEST_CASE("RenderSorter: blended pass is ordered farthest-first")
{
	const glm::vec3 camPos(0.0f, 0.0f, 0.0f);
	std::vector<DrawCall> calls(3);
	calls[0].transform[3] = glm::vec4(5.0f, 0.0f, 0.0f, 1.0f);
	calls[1].transform[3] = glm::vec4(50.0f, 0.0f, 0.0f, 1.0f);
	calls[2].transform[3] = glm::vec4(20.0f, 0.0f, 0.0f, 1.0f);

	std::vector<const DrawCall*> t = { &calls[0], &calls[1], &calls[2] };
	RenderSorter::sortBackToFront(t, camPos);
	CHECK(t[0] == &calls[1]);   // 50
	CHECK(t[1] == &calls[2]);   // 20
	CHECK(t[2] == &calls[0]);   //  5

	// Squared distance is only a sort key — same order as the true distance.
	CHECK(RenderSorter::backToFrontKey(calls[1].transform, camPos) == doctest::Approx(2500.0f));
}

TEST_CASE("SkyFrameParams: one EnvironmentSettings translation for every backend")
{
	// The constant buffer is memcpy'd straight to the GPU — the size is a contract
	// with the MSL/GLSL/HLSL struct.
	CHECK(sizeof(HE::SkyFrameParams) == 64 + 19 * 16);

	IRenderer::EnvironmentSettings env;
	env.windDirection    = 90.0f;
	env.windSpeed        = 2.0f;
	env.cloudCoverage    = 0.75f;
	env.timeOfDay        = 0.25f;
	env.moonPhase        = 0.3f;
	env.flash            = 0.5f;
	env.rainAmount       = 0.4f;
	env.cloudQuality     = 2;
	env.starTwinkle      = 0.8f;
	env.nebulaCoverage   = 0.6f;
	env.cloudMode        = 1;
	env.nebulaQuality    = 2;
	env.godRays          = 0.9f;
	env.shootingStars    = 0.1f;
	env.cloudStyle       = 0;
	env.cloudInterShadows = false;
	env.cloudEvolution   = 1.5f;

	HE::SkyFrameInputs in;
	in.sunDir         = glm::vec3(0.0f, 1.0f, 0.0f);
	in.cameraPos      = glm::vec3(1.0f, 2.0f, 3.0f);
	in.time           = 12.5f;
	in.hasMoonTexture = true;
	in.lowResClouds   = true;

	const HE::SkyFrameParams p = HE::BuildSkyFrameParams(env, in);

	// wind.xyz is exactly CloudWindVector; wind.w is the lightning flash.
	const glm::vec3 w = HE::CloudWindVector(env);
	CHECK(p.wind.x == doctest::Approx(w.x));
	CHECK(p.wind.z == doctest::Approx(w.z));
	CHECK(p.wind.w == doctest::Approx(0.5f));
	// drift.xyz is the wind integrated over time (CloudDrift, process-wide state, so only its
	// shape is checked here; test_sky_shader covers the values); drift.w is the dome cloud height.
	CHECK(std::isfinite(p.drift.x));
	CHECK(std::isfinite(p.drift.z));
	{
		IRenderer::EnvironmentSettings tall = env;
		tall.cloudDomeHeight = 2.5f;
		CHECK(HE::BuildSkyFrameParams(tall, in).drift.w == doctest::Approx(2.5f));
		tall.cloudDomeHeight = 0.0f;                  // a broken value must not collapse the dome
		CHECK(HE::BuildSkyFrameParams(tall, in).drift.w >= 0.1f);
	}
	CHECK(p.drift.w == doctest::Approx(1.0f));      // cloudDomeHeight, the classic look by default
	{
		CHECK(p.shape.x == doctest::Approx(0.0f));    // cloudType 0: the look before cloud types existed
		IRenderer::EnvironmentSettings typed = env;
		typed.cloudType = 4;
		CHECK(HE::BuildSkyFrameParams(typed, in).shape.x == doctest::Approx(4.0f));
		typed.cloudType = 99;                         // a broken value must not index past the table
		CHECK(HE::BuildSkyFrameParams(typed, in).shape.x == doctest::Approx(4.0f));
		typed.cloudType = -3;
		CHECK(HE::BuildSkyFrameParams(typed, in).shape.x == doctest::Approx(0.0f));
	}

	CHECK(p.sunDir.w   == doctest::Approx(1.0f));    // has-moon flag
	CHECK(p.sunColor.w == doctest::Approx(0.3f));    // lunar phase
	CHECK(p.params.x   == doctest::Approx(0.25f));   // timeOfDay
	CHECK(p.params.y   == doctest::Approx(0.75f));   // coverage
	CHECK(p.params.z   == doctest::Approx(12.5f));   // wall clock
	CHECK(p.cameraPos.x == doctest::Approx(1.0f));
	CHECK(p.cameraPos.w == doctest::Approx(1.0f));   // cloudMode
	CHECK(p.nebulaColor2.w == doctest::Approx(2.0f)); // nebula quality
	CHECK(p.nebulaColor3.w == doctest::Approx(0.9f)); // god rays
	CHECK(p.auroraColorTop.w == doctest::Approx(0.1f)); // meteors
	// neb2 = (nebulaCoverage, cloudStyle, cloudInterShadows, cloudEvolution)
	CHECK(p.neb2.x == doctest::Approx(0.6f));
	CHECK(p.neb2.y == doctest::Approx(0.0f));
	CHECK(p.neb2.z == doctest::Approx(0.0f));
	CHECK(p.neb2.w == doctest::Approx(1.5f));

	// star2 = (twinkle, cloudQuality, composite-low-res-clouds, rainAmount)
	CHECK(p.star2.x == doctest::Approx(0.8f));
	CHECK(p.star2.y == doctest::Approx(2.0f));
	CHECK(p.star2.z == doctest::Approx(1.0f));
	CHECK(p.star2.w == doctest::Approx(0.4f));

	// The cloud PRE-PASS asks for lowResClouds = false-vs-true independently; only
	// star2.z changes, everything else stays byte-identical.
	HE::SkyFrameInputs in2 = in; in2.lowResClouds = false;
	const HE::SkyFrameParams q = HE::BuildSkyFrameParams(env, in2);
	CHECK(q.star2.z == doctest::Approx(0.0f));
	CHECK(q.star2.w == doctest::Approx(p.star2.w));
	CHECK(q.wind    == p.wind);
}

// ─── Cascaded-shadow-map fit ─────────────────────────────────────────────────
// RenderExtractor::fitDirectionalShadow is built from three free functions in
// HorizonRendering/RenderExtractor.h. They are free precisely so the maths can
// be pinned here: reaching the same numbers through extract() would mean
// building a whole ECS world and then reverse-engineering a cascade matrix.

TEST_CASE("fitCascadeSphere: sphere through the slice's near and far corner rings")
{
	// A slice of a narrow frustum (tan(halfFov) = 0.2 on both axes), [1, 2].
	// This is the ordinary case: the centre lands INSIDE the slice and the sphere
	// touches both corner rings, which is what "fit" means here.
	const HE::CascadeSphere s = HE::fitCascadeSphere(1.0f, 2.0f, 0.2f, 0.2f);
	CHECK(s.centerDistance == doctest::Approx(1.62f));

	// Corner-ring distances from that centre — equal, and both inside the radius.
	const float dNear = std::sqrt(0.08f + (1.0f - 1.62f) * (1.0f - 1.62f)); // |(0.2,0.2)|² = 0.08
	const float dFar  = std::sqrt(0.32f + (2.0f - 1.62f) * (2.0f - 1.62f)); // |(0.4,0.4)|² = 0.32
	CHECK(dNear == doctest::Approx(dFar));
	CHECK(s.radius == doctest::Approx(0.6875f));  // ceil(0.681469 * 16) / 16
	CHECK(s.radius >= dNear);

	// 90° fov, square aspect, slice [1, 3]: the unquantised centre would sit at
	// z = 6, BEHIND the far plane, so the fit clamps it to the far plane and the
	// sphere degenerates to the far ring's circumsphere, r = |(3, 3)| = sqrt(18).
	const HE::CascadeSphere wide = HE::fitCascadeSphere(1.0f, 3.0f, 1.0f, 1.0f);
	CHECK(wide.centerDistance == doctest::Approx(3.0f));
	CHECK(wide.radius == doctest::Approx(4.25f));  // ceil(sqrt(18) * 16) / 16
}

TEST_CASE("fitCascadeSphere: the radius is quantised, so small fov drift cannot swim the shadows")
{
	// The radius IS the cascade's texel size. If it wobbled with a hair of aspect
	// drift (a resized viewport, a fov slider), the texel grid would wobble with
	// it and the shadow edges would crawl. Quantising to 1/16 absorbs that.
	const float base = HE::fitCascadeSphere(0.1f, 40.0f, 1.3333f, 1.0f).radius;
	CHECK(base * 16.0f == doctest::Approx(std::round(base * 16.0f)));
	CHECK(HE::fitCascadeSphere(0.1f, 40.0f, 1.3333f + 1e-5f, 1.0f).radius == base);
	CHECK(HE::fitCascadeSphere(0.1f, 40.0f, 1.3333f + 3e-4f, 1.0f).radius == base);

	// A degenerate (near-zero-extent) slice still yields a usable radius — a
	// zero-width ortho box would make the cascade projection singular.
	CHECK(HE::fitCascadeSphere(5.0f, 5.001f, 0.0f, 0.0f).radius >= 0.01f);
}

TEST_CASE("computeCascadeSplits: blends the logarithmic and the uniform split series")
{
	float u[4] = {}, l[4] = {}, s[4] = {};

	// lambda = 0 → the uniform series verbatim.
	HE::computeCascadeSplits(0.1f, 250.0f, 3, 0.0f, u);
	CHECK(u[0] == doctest::Approx(0.1f));
	CHECK(u[1] == doctest::Approx(83.4f));
	CHECK(u[2] == doctest::Approx(166.7f));
	CHECK(u[3] == doctest::Approx(250.0f));

	// lambda = 1 → the logarithmic series, near * (far/near)^(i/n).
	HE::computeCascadeSplits(0.1f, 250.0f, 3, 1.0f, l);
	CHECK(l[0] == doctest::Approx(0.1f));
	CHECK(l[1] == doctest::Approx(0.1f * std::pow(250.0f / 0.1f, 1.0f / 3.0f)));
	CHECK(l[2] == doctest::Approx(0.1f * std::pow(250.0f / 0.1f, 2.0f / 3.0f)));
	CHECK(l[3] == doctest::Approx(250.0f));

	// The extractor's lambda = 0.5 is exactly the mean of the two, strictly
	// increasing, and pinned at both ends (the last split IS the shadow distance).
	HE::computeCascadeSplits(0.1f, 250.0f, 3, 0.5f, s);
	for (int i = 0; i <= 3; ++i) CHECK(s[i] == doctest::Approx(0.5f * (u[i] + l[i])));
	CHECK(s[0] < s[1]);
	CHECK(s[1] < s[2]);
	CHECK(s[2] < s[3]);
	CHECK(s[0] == doctest::Approx(0.1f));
	CHECK(s[3] == doctest::Approx(250.0f));
}

TEST_CASE("cascadeTexelSnapOffset: anchors the shadow texel grid to the world")
{
	constexpr float kRes    = 2048.0f;
	const float     halfRes = kRes * 0.5f;
	const float     crad    = 12.5f;
	// A cascade centre deliberately off the texel grid.
	const glm::vec3 center(3.7f, 1.3f, -8.9f);
	const glm::vec3 dir  = glm::normalize(glm::vec3(-0.4f, -0.8f, -0.3f)); // light travel dir
	const glm::mat4 view = glm::lookAt(center - dir * 40.0f, center, glm::vec3(0, 1, 0));
	glm::mat4       proj = glm::ortho(-crad, crad, -crad, crad, 0.05f, 80.0f);

	const glm::vec4 before = (proj * view) * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
	CHECK(std::abs(before.x * halfRes - std::round(before.x * halfRes)) > 1e-3f); // really unaligned
	CHECK(std::abs(before.y * halfRes - std::round(before.y * halfRes)) > 1e-3f);

	// The shift is sub-texel — it may never move the cascade by a whole texel.
	const glm::vec2 off = HE::cascadeTexelSnapOffset(proj * view, kRes);
	CHECK(std::abs(off.x) <= 1.0f / halfRes);
	CHECK(std::abs(off.y) <= 1.0f / halfRes);

	// Applied the way the extractor applies it, the (fixed) world origin lands on
	// a whole shadow texel — that is what locks the grid to the world instead of
	// to the camera-following cascade centre.
	proj[3][0] += off.x;
	proj[3][1] += off.y;
	const glm::vec4 after = (proj * view) * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
	CHECK(std::abs(after.x * halfRes - std::round(after.x * halfRes)) < 1e-3f);
	CHECK(std::abs(after.y * halfRes - std::round(after.y * halfRes)) < 1e-3f);

	// Idempotent: an already-snapped projection asks for no further shift.
	const glm::vec2 off2 = HE::cascadeTexelSnapOffset(proj * view, kRes);
	CHECK(std::abs(off2.x) < 1e-5f);
	CHECK(std::abs(off2.y) < 1e-5f);
}

// The project's Shadows page reaches the cascade fit through
// RenderExtractor::setShadowSettings (IRenderer::SetShadowSettings on the
// GL/Metal backends). A backend that never calls it must fit exactly the
// historical 3 × 250 m; one that does gets the count and the distance it asked
// for, and an out-of-range count is clamped rather than overrunning ShadowData.
TEST_CASE("RenderExtractor: setShadowSettings drives the cascade count and distance")
{
	HorizonWorld world;
	// A sun and one caster: the fit needs a directional light above the
	// 0.1 intensity floor and at least one object to bound.
	{
		auto sun = world.createEntity("sun");
		world.registry().emplace<TransformComponent>(sun, TransformComponent{});
		LightComponent l; l.type = HE::LightType::Directional; l.intensity = 2.0f;
		world.registry().emplace<LightComponent>(sun, l);
		auto e = world.createEntity("obj");
		world.registry().emplace<TransformComponent>(e, TransformComponent{});
		world.registry().emplace<MeshComponent>(e, MeshComponent{});
	}

	// Untouched: the constants the extractor always used.
	{
		RenderExtractor ex;
		RenderWorld rw;
		ex.extract(world, rw, 16.0f / 9.0f);
		REQUIRE(rw.shadow.enabled);
		CHECK(rw.shadow.cascadeCount == 3);
		CHECK(rw.shadow.cascadeSplit[2] == doctest::Approx(250.0f).epsilon(0.01));
		CHECK(rw.shadow.cascadeSplit[0] < rw.shadow.cascadeSplit[1]);
		CHECK(rw.shadow.cascadeSplit[1] < rw.shadow.cascadeSplit[2]);
	}
	// The project's word: two cascades over 50 metres.
	{
		RenderExtractor ex;
		ex.setShadowSettings(50.0f, 2, 0.5f, 1024);
		RenderWorld rw;
		ex.extract(world, rw, 16.0f / 9.0f);
		REQUIRE(rw.shadow.enabled);
		CHECK(rw.shadow.cascadeCount == 2);
		CHECK(rw.shadow.cascadeSplit[1] == doctest::Approx(50.0f).epsilon(0.01));
		CHECK(rw.shadow.cascadeSplit[2] == 0.0f);   // never written
		CHECK(rw.shadow.cascadeSplit[0] < rw.shadow.cascadeSplit[1]);
	}
	// Uniform vs. logarithmic splits move the FIRST boundary, not the last.
	{
		RenderExtractor uni, log;
		uni.setShadowSettings(250.0f, 3, 0.0f, 2048);
		log.setShadowSettings(250.0f, 3, 1.0f, 2048);
		RenderWorld ru, rl;
		uni.extract(world, ru, 16.0f / 9.0f);
		log.extract(world, rl, 16.0f / 9.0f);
		CHECK(rl.shadow.cascadeSplit[0] < ru.shadow.cascadeSplit[0]);
		CHECK(ru.shadow.cascadeSplit[2] == doctest::Approx(rl.shadow.cascadeSplit[2]));
	}
	// Out of range is clamped, never trusted: 0 → 1, 9 → 3 (what every
	// cascade consumer is built for), a negative distance → 1 m.
	{
		RenderExtractor ex;
		ex.setShadowSettings(250.0f, 9, 0.5f, 2048);
		RenderWorld rw;
		ex.extract(world, rw, 16.0f / 9.0f);
		CHECK(rw.shadow.cascadeCount == 3);
		ex.setShadowSettings(-5.0f, 0, 0.5f, 2048);
		ex.extract(world, rw, 16.0f / 9.0f);
		CHECK(rw.shadow.cascadeCount == 1);
		CHECK(rw.shadow.cascadeSplit[0] > 0.0f);
		CHECK(rw.shadow.cascadeSplit[0] <= 1.0f + 1e-3f);
	}
}

// ─── GI shader-kernel drift guard ────────────────────────────────────────────
// The ray-traced-GI shading maths exists as a family of hand-kept ports: one
// per API dialect (GLSL / HLSL / MSL) and, for the ray kernels, one per
// traversal path (software BVH vs. hardware ray query). They are held in sync
// by discipline alone — nothing forces it, and a divergence shows up only as a
// rendering difference on one backend, which is exactly the kind of bug nobody
// notices for months. This compares the constants and the small shared function
// bodies across the copies that live in their own source FILES; the copies
// embedded as C++ string literals in the backend translation units are named in
// each file's sync-comment block instead (they are being migrated and would
// make this test fight the backend rework).
namespace shaderdrift
{
namespace fs = std::filesystem;

// Locate the checkout (the directory holding src/HE_Rendering/shaders). This
// test reads SOURCE files, so the build tree alone is not enough: seed the walk
// with the directory this TU was compiled from and with the process CWD (the
// build dir lives inside the checkout), then walk up from both.
inline fs::path findRepoRoot()
{
	std::error_code ec;
	std::vector<fs::path> seeds;
	fs::path self(__FILE__);
	if (!self.is_absolute()) self = fs::current_path(ec) / self;
	seeds.push_back(self.parent_path());
	seeds.push_back(fs::current_path(ec));
	for (fs::path seed : seeds)
		for (int up = 0; up < 8 && !seed.empty(); ++up, seed = seed.parent_path())
			if (fs::exists(seed / "src" / "HE_Rendering" / "shaders" / "gi_probe.comp", ec))
				return seed;
	return {};
}

// Read a source file with its line endings NORMALISED to '\n'.
//
// .gitattributes sets `* text=auto`, so a Windows checkout materialises these
// files with CRLF while macOS/Linux get LF. Read verbatim (binary, so the reader
// is not at the mercy of the platform's text-mode translation), then strip the
// '\r' explicitly — the needles below are C++ string literals written with '\n',
// and a multi-line one can never match CRLF content. That is not hypothetical:
// the SSR/Fresnel needle added in 619e098 turned Windows CI red and left the
// other two platforms green, because every OTHER check here matches within a
// single line and so never noticed the difference.
inline std::string readFile(const fs::path& p)
{
	std::ifstream f(p, std::ios::binary);
	std::ostringstream ss;
	ss << f.rdbuf();
	std::string s = ss.str();
	s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
	return s;
}

// Comments differ freely between the copies (each explains its own dialect), and
// several of them quote the very constants below — strip them before matching.
inline std::string stripLineComments(const std::string& src)
{
	std::string out;
	out.reserve(src.size());
	for (size_t i = 0; i < src.size();)
	{
		if (src[i] == '/' && i + 1 < src.size() && src[i + 1] == '/')
		{
			while (i < src.size() && src[i] != '\n') ++i;
			continue;
		}
		out += src[i++];
	}
	return out;
}

// Reduce a captured snippet to a dialect-neutral, formatting-neutral form:
// collapse whitespace, rewrite the HLSL type/intrinsic spellings to their GLSL
// equivalents, and canonicalise every numeric literal (so 8 == 8.0 and
// 1e-4 == 0.0001). What survives is the part that must actually agree.
inline std::string canonicalise(const std::string& s)
{
	std::string ws;
	bool inSpace = false;
	for (char c : s)
	{
		if (std::isspace(static_cast<unsigned char>(c))) { inSpace = true; continue; }
		if (inSpace && !ws.empty()) ws += ' ';
		inSpace = false;
		ws += c;
	}
	// Order matters: uint2 before int2, float4x4 before float4.
	static const char* kDialect[][2] = {
		{ "float4x4", "mat4" }, { "float3x3", "mat3" },
		{ "uint2", "uvec2" },   { "uint3", "uvec3" },
		{ "float2", "vec2" },   { "float3", "vec3" },  { "float4", "vec4" },
		{ "int2", "ivec2" },    { "int3", "ivec3" },   { "int4", "ivec4" },
		{ "frac(", "fract(" },  { "lerp(", "mix(" },
	};
	for (const auto& r : kDialect)
	{
		const size_t n = std::string(r[0]).size();
		for (size_t p = ws.find(r[0]); p != std::string::npos; p = ws.find(r[0], p + 1))
			ws.replace(p, n, r[1]);
	}
	static const std::regex kNum(R"([0-9]*\.?[0-9]+(?:[eE][+-]?[0-9]+)?)");
	std::string out;
	size_t last = 0;
	for (auto it = std::sregex_iterator(ws.begin(), ws.end(), kNum);
	     it != std::sregex_iterator(); ++it)
	{
		out.append(ws, last, static_cast<size_t>(it->position()) - last);
		char buf[64];
		std::snprintf(buf, sizeof buf, "%.9g", std::atof(it->str().c_str()));
		out += buf;
		last = static_cast<size_t>(it->position() + it->length());
	}
	out.append(ws, last, std::string::npos);
	return out;
}

// Every capture of every match, joined — so a constant that appears N times is
// compared N times, and a copy that lost one occurrence is caught too.
inline std::string extract(const std::string& text, const char* pattern)
{
	const std::regex re(pattern);
	std::string joined;
	for (auto it = std::sregex_iterator(text.begin(), text.end(), re);
	     it != std::sregex_iterator(); ++it)
		for (size_t g = 1; g < it->size(); ++g)
		{
			if (!joined.empty()) joined += " | ";
			joined += (*it)[g].str();
		}
	return canonicalise(joined);
}

struct SharedConstant
{
	const char* name;
	// One pattern shared by every copy, or one per copy where the dialects spell
	// the surrounding code differently (workgroup size, tile-size declaration).
	std::vector<const char*> patterns;
};

inline void checkGroup(const std::vector<const char*>& names,
                       const std::vector<std::string>& sources,
                       const std::vector<SharedConstant>& constants)
{
	for (const SharedConstant& c : constants)
	{
		std::vector<std::string> vals;
		for (size_t i = 0; i < sources.size(); ++i)
			vals.push_back(extract(sources[i], c.patterns.size() == 1 ? c.patterns[0]
			                                                         : c.patterns[i]));
		// Empty means the pattern stopped matching everywhere — the code moved, and
		// the guard would silently pass. That is a failure too.
		CHECK_MESSAGE(!vals[0].empty(), "no match for '", std::string(c.name), "' in ", std::string(names[0]),
		              " - the drift guard's pattern is stale");
		for (size_t i = 1; i < vals.size(); ++i)
			CHECK_MESSAGE(vals[i] == vals[0], std::string(c.name), " drifted: ", std::string(names[0]), " has '",
			              vals[0], "', ", std::string(names[i]), " has '", vals[i], "'");
	}
}

} // namespace shaderdrift

TEST_CASE("shaderdrift::readFile normalises CRLF, so multi-line needles match everywhere")
{
	// readFile's normalisation is load-bearing but invisible on the platforms most
	// of us develop on: `* text=auto` only materialises CRLF on the Windows
	// runner, so dropping it again would turn exactly one job red, and only for
	// multi-line needles (single-line regexes swallow the \r via \\s*). 619e098
	// shipped that state for two weeks. Pin the behaviour where every platform
	// checks it, instead of relying on Windows CI to notice a second time.
	namespace fs = std::filesystem;
	const fs::path tmp = fs::temp_directory_path() / "he_test_crlf_readfile.txt";
	{
		std::ofstream f(tmp, std::ios::binary);
		f << "float NdV = clamp(dot(n, V), 0.0, 1.0);\r\nvec3 fresnelSpec = specColor;\r\n";
	}
	const std::string text = shaderdrift::readFile(tmp);
	he_test::removeQuiet(tmp);

	CHECK(text.find('\r') == std::string::npos);
	CHECK(text.find("float NdV = clamp(dot(n, V), 0.0, 1.0);\n"
	                "vec3 fresnelSpec = specColor;") != std::string::npos);
}

TEST_CASE("GI kernels: the constants the hand-kept copies must share")
{
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		// Not run from a checkout: there is nothing to compare, and failing here
		// would report a build layout, not shader drift.
		MESSAGE("GI shader sources not found - drift comparison skipped");
		return;
	}
	const fs::path sh = root / "src" / "HE_Rendering" / "shaders";

	SUBCASE("shadow-ray kernels")
	{
		const std::vector<const char*> names = { "gi_shadow.comp", "gi_shadow_hw.hlsl" };
		std::vector<std::string> src;
		for (const char* n : names) src.push_back(stripLineComments(readFile(sh / n)));
		checkGroup(names, src, {
			{ "surface origin bias",  { R"(\+ N \* ([0-9.]+))" } },
			{ "sun ray tMin/tMax",    { R"((?:giSceneAnyHit|GI_OCCLUDED)\(origin, dir, ([0-9.]+), ([0-9.]+)\))" } },
			{ "local-light skip",     { R"(distL <= ([0-9.]+)\))" } },
			{ "local ray tMin/slack", { R"(dirL, ([0-9.]+), max\(distL - ([0-9.]+), ([0-9.]+)\)\))" } },
			{ "cone jitter hash",     { R"(v = v \* (\d+)u \+ (\d+)u;[\s\S]*?v \^= v >> (\d+)u;[\s\S]*?h\.xy >> (\d+)u\) \* \(1\.0 / ([0-9.]+)\))" } },
			{ "workgroup size",       { R"(local_size_x = (\d+), local_size_y = (\d+))",
			                            R"(numthreads\((\d+), (\d+), 1\))" } },
		});
	}

	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";

	SUBCASE("cone-jitter hash: every copy, the embedded ones included")
	{
		// Thema 131: the old fract(sin(seed * 13.37 ...)) hash went constant once the
		// never-reset float seed passed ~1e5 — the penumbra vanished after minutes of
		// editor time, on whichever copy still had it. Every giHash2/giHash2R
		// definition (shadow AND reflection kernels) must be the integer PCG3D offset
		// plus the R2 frame step, with the same constants, including the copies living in C++ string literals,
		// which the subcase above cannot reach.
		const std::vector<std::pair<const char*, fs::path>> files = {
			{ "gi_shadow.comp",     sh / "gi_shadow.comp" },
			{ "gi_shadow_hw.hlsl",  sh / "gi_shadow_hw.hlsl" },
			{ "gi_refl.comp",       sh / "gi_refl.comp" }, // Vulkan reflection kernel, its own giHash2/giPcg3d copy
			{ "gi_refl_hw.hlsl",    sh / "gi_refl_hw.hlsl" }, // the D3D12 DXR twin (generated from kGiReflCSHLSL)
			{ "HlslSources.h",      be / "D3D_Shared" / "HlslSources.h" },
			{ "OpenGLRenderer.cpp", be / "OpenGL" / "OpenGLRenderer.cpp" },
			{ "MetalRenderer.mm",   be / "Metal" / "MetalRenderer.mm" },
		};
		const char* kDef  = R"(\w+2 giHash2R? *\(\w+2 gid, float seed\))";
		const char* kHash = R"(\w+2 giHash2R? *\(\w+2 gid, float seed\)\s*\{\s*\w+3 h = giPcg3dR?\(\w+3\(gid, 0u\)\);\s*)"
		                    R"(return frac(?:t)?\(\w+2\(h\.xy >> (\d+)u\) \* \(1\.0 / ([0-9.]+)\) \+ seed \* \w+2\(([0-9.]+), ([0-9.]+)\)\);\s*\})";
		const char* kPcg  = R"(\w+3 giPcg3dR?\(\w+3 v\)\s*\{\s*v = v \* (\d+)u \+ (\d+)u;\s*)"
		                    R"(v\.x \+= v\.y \* v\.z; v\.y \+= v\.z \* v\.x; v\.z \+= v\.x \* v\.y;\s*v \^= v >> (\d+)u;\s*)"
		                    R"(v\.x \+= v\.y \* v\.z; v\.y \+= v\.z \* v\.x; v\.z \+= v\.x \* v\.y;\s*return v;\s*\})";
		// One canonical capture string per match, so a file holding three copies is
		// checked three times.
		auto perMatch = [](const std::string& text, const char* pattern)
		{
			const std::regex re(pattern);
			std::vector<std::string> out;
			for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it)
			{
				std::string joined;
				for (size_t g = 1; g < it->size(); ++g) joined += (g > 1 ? " | " : "") + (*it)[g].str();
				out.push_back(canonicalise(joined));
			}
			return out;
		};
		std::string refHash, refPcg;
		for (const auto& [fileName, path] : files)
		{
			const std::string name = fileName; // doctest prints a bare const char* as a bool
			const std::string s = stripLineComments(readFile(path));
			const size_t defs = perMatch(s, kDef).size();
			const std::vector<std::string> hashes = perMatch(s, kHash), pcgs = perMatch(s, kPcg);
			CHECK_MESSAGE(defs > 0, "no giHash2 definition in ", name, " - the drift guard's pattern is stale");
			CHECK_MESSAGE(hashes.size() == defs, name, " has ", defs, " giHash2 definitions but ",
			              hashes.size(), " of them use the integer PCG hash");
			CHECK_MESSAGE(pcgs.size() == defs, name, " has ", defs, " giHash2 definitions but ",
			              pcgs.size(), " giPcg3d bodies");
			for (const std::string& h : hashes)
			{
				if (refHash.empty()) refHash = h;
				CHECK_MESSAGE(h == refHash, "giHash2 drifted in ", name, ": '", h, "' vs '", refHash, "'");
			}
			for (const std::string& p : pcgs)
			{
				if (refPcg.empty()) refPcg = p;
				CHECK_MESSAGE(p == refPcg, "giPcg3d drifted in ", name, ": '", p, "' vs '", refPcg, "'");
			}
		}
	}

	SUBCASE("sun rays per pixel: every shadow kernel, the embedded ones included")
	{
		// Thema 134 §5.2: the sun-ray count arrives in the params block's .y lane
		// of the local-extra row, and sample k continues the pixel's R2 walk at
		// seed * spp + k. A kernel still tracing one ray ignores the setting on
		// its backend/path only; one with another seed formula repeats or skips
		// R2 points and leaves a different, slower-converging noise.
		const std::vector<std::tuple<const char*, fs::path, size_t>> files = {
			{ "gi_shadow.comp",     sh / "gi_shadow.comp",                     1 },
			{ "gi_shadow_hw.hlsl",  sh / "gi_shadow_hw.hlsl",                  1 },
			{ "HlslSources.h",      be / "D3D_Shared" / "HlslSources.h",       1 },
			{ "OpenGLRenderer.cpp", be / "OpenGL" / "OpenGLRenderer.cpp",      1 },
			{ "MetalRenderer.mm",   be / "Metal" / "MetalRenderer.mm",         2 }, // kGIShadowMSL + kGISWMSL
		};
		const std::regex kCount(R"(uint spp = uint\(max\((?:uLocalExtra|P\.extra)\.y, 1\.0\)\);)");
		const std::regex kSeed(R"(giHash2\(gid(?:\.xy)?, (?:uFrame|P\.frame)\.x \* float\(spp\) \+ float\(k\)\))");
		const std::regex kMean(R"(sunVis \+= [^;]*\? (?:0\.0 : 1\.0|1\.0 : 0\.0);\s*\}\s*sunVis /= float\(spp\);)");
		auto count = [](const std::string& s, const std::regex& re)
		{ return static_cast<size_t>(std::distance(std::sregex_iterator(s.begin(), s.end(), re), std::sregex_iterator())); };
		for (const auto& [fileName, path, expected] : files)
		{
			const std::string name = fileName;
			const std::string s = stripLineComments(readFile(path));
			CHECK_MESSAGE(count(s, kCount) == expected, name, ": ray-count read found ", count(s, kCount), "x, expected ", expected);
			CHECK_MESSAGE(count(s, kSeed)  == expected, name, ": seed*spp+k sample found ", count(s, kSeed), "x, expected ", expected);
			CHECK_MESSAGE(count(s, kMean)  == expected, name, ": averaged sun visibility found ", count(s, kMean), "x, expected ", expected);
		}
	}

	SUBCASE("shadow temporal pass: history tolerance and neighbourhood clamp")
	{
		// Thema 131 §3 A/C: the clamp box is the range of 3x3 raw MEANS over a 5x5
		// footprint plus a slack, and the reprojection tolerance follows one texel's
		// world footprint. Four hand-kept copies; one drifting brings back the torn,
		// crawling GI shadow edge on exactly that backend.
		const std::vector<const char*> names = { "gi_temporal.frag", "HlslSources.h",
		                                         "OpenGLRenderer.cpp", "MetalRenderer.mm" };
		const std::vector<std::string> src = {
			stripLineComments(readFile(sh / "gi_temporal.frag")),
			stripLineComments(readFile(be / "D3D_Shared" / "HlslSources.h")),
			stripLineComments(readFile(be / "OpenGL" / "OpenGLRenderer.cpp")),
			stripLineComments(readFile(be / "Metal" / "MetalRenderer.mm")),
		};
		checkGroup(names, src, {
			{ "history tolerance", { R"(tolerance = max\(clamp\(([0-9.]+) \* clip\.w, ([0-9.]+), ([0-9.]+)\), min\(footprint, ([0-9.]+)\)\))" } },
			{ "clamp footprint",   { R"(float r5\[(\d+)\];)" } },
			{ "clamp box mean",    { R"(nMin = min\(nMin, s / ([0-9.]+)\);)" } },
			{ "clamp slack",       { R"(clamp\(histA, nMin - ([0-9.]+), nMax \+ ([0-9.]+)\))" } },
			// Thema 134 §4.2: bilinear history, reprojected as a motion vector
			// from the pixel centre (NOT the absolute prevUV, which dissolves
			// static contact edges), 4 taps each gated by the surface test and
			// renormalised. A copy falling back to the point lookup brings back
			// the shadow trailing a panning camera on that backend only.
			{ "history motion vector", { R"(hf\s*= \(\w+\.?\w* \+ \(prevUV - curUV\)\) \* hsz - ([0-9.]+);)" } },
			{ "history taps",          { R"(for \(int j = 0; j < (\d+); \+\+j\)\s*\{\s*(?:const )?\w+2\s+o\s*= \w+2\(float\(j & (\d+)\), float\(j >> (\d+)\)\);)" } },
			{ "history tap gate",      { R"(if \(length\(pv\.xyz - h\.rgb\) < (tolerance)\) \{ hAcc \+= h\.a \* bw\.x \* bw\.y; hWsum \+= bw\.x \* bw\.y; \})" } },
			{ "history renormalise",   { R"(histA = hWsum > ([0-9.e+-]+) \? hAcc / hWsum : ([0-9.]+);)" } },
			{ "history weight gate",   { R"(w = hWsum > ([0-9.e+-]+) \? clamp\([\w.]+, ([0-9.]+), ([0-9.]+)\) : ([0-9.]+);)" } },
		});
	}

	SUBCASE("shadow spatial filter: the four a-trous copies")
	{
		// Thema 134 §4.3/§5.3: the edge-aware a-trous that replaced the 3x3 box.
		// The value stop is the one that matters — without it (or with a
		// different scale) the filter softens every shadow (rmse x7 in the
		// measurement); the plane/normal stops keep it off other surfaces.
		const std::vector<const char*> names = { "gi_atrous.frag", "HlslSources.h",
		                                         "OpenGLRenderer.cpp", "MetalRenderer.mm" };
		const std::vector<std::string> src = {
			stripLineComments(readFile(sh / "gi_atrous.frag")),
			stripLineComments(readFile(be / "D3D_Shared" / "HlslSources.h")),
			stripLineComments(readFile(be / "OpenGL" / "OpenGLRenderer.cpp")),
			stripLineComments(readFile(be / "Metal" / "MetalRenderer.mm")),
		};
		checkGroup(names, src, {
			{ "B3 weights",        { R"(h\[5\] = (?:float\[5\]\(|\{ ?)([0-9./ ,]+?)(?:\)| ?\});)" } },
			{ "kernel taps",       { R"(h\[x \+ (\d+)\] \* h\[y \+ (\d+)\])" } },
			{ "plane stop",        { R"(exp\(-abs\(dot\(n, q\.xyz - pv\.xyz\)\) / \(([0-9.]+) \* fp\)\))" } },
			{ "normal power",      { R"(pow\(max\(dot\(n, normalize\([^;]*?\.xyz\)\), ([0-9.]+)\), ([0-9.]+)\);)" } },
			{ "value stop",        { R"(exp\(-abs\(v - c\) / \(([0-9.]+) \* sig \+ ([0-9.e+-]+)\)\))" } },
			{ "Bernoulli sigma",   { R"(sig\s*= sqrt\(max\(c \* \(1\.0 - c\), ([0-9.]+)\) / max\([\w.]+, ([0-9.]+)\)\))" } },
			{ "footprint",         { R"(fp\s*= max\(max\(min\(length\(gxp - pv\.xyz\), length\(gxm - pv\.xyz\)\),\s*min\(length\(gyp - pv\.xyz\), length\(gym - pv\.xyz\)\)\), ([0-9.e+-]+)\))" } },
			{ "early-out range",   { R"(if \(c < ([0-9.e+-]+) \|\| c > 1\.0 - ([0-9.e+-]+)\))" } },
			{ "early-out reach",   { R"(o \* \(([0-9.]+) \* st\) \* texel)" } },
			{ "early-out equal",   { R"(\) - c\) < ([0-9.e+-]+);)" } },
		});
	}

	SUBCASE("DDGI probe-update kernels")
	{
		const std::vector<const char*> names = { "gi_probe.comp", "gi_probe_hw.hlsl" };
		std::vector<std::string> src;
		for (const char* n : names) src.push_back(stripLineComments(readFile(sh / n)));
		checkGroup(names, src, {
			{ "octahedral tile size", { R"(const int kOctSize = (\d+);)" } },
			{ "texel -> direction",   { R"(\w*2\(texel\) \+ ([0-9.]+)\) / float\(kOctSize\) \* ([0-9.]+) - ([0-9.]+))" } },
			{ "sun bounce ray",       { R"(hitNormal \* ([0-9.]+), uSunDirRadius\.xyz, ([0-9.]+), ([0-9.]+)\))" } },
			{ "local bounce ray",     { R"(hitNormal \* ([0-9.]+), L, ([0-9.]+), max\(d - ([0-9.]+), ([0-9.]+)\)\))" } },
			{ "grid spacing floors",  { R"(max\(uGridOrigin\.w, ([0-9.e+-]+)\))" } },
			{ "hysteresis clamp",     { R"(clamp\(uRayParams\.y, ([0-9.]+), ([0-9.]+)\))" } },
			{ "hysteresis converge",  { R"((?:mix|lerp)\(baseH, ([0-9.]+),)" } },
			{ "irradiance delta gain",{ R"(oldIrr\.rgb\) \* ([0-9.]+))" } },
			{ "octDecode body",       { R"(octDecode\((?:vec2|float2) e\)\s*\{([^}]*\}[^}]*)\})" } },
			{ "workgroup size",       { R"(local_size_x = (\d+), local_size_y = (\d+))",
			                            R"(numthreads\((\d+), (\d+), 1\))" } },
		});
	}

	SUBCASE("DDGI probe sampling on the shading side")
	{
		// kLightingPreamble (graph materials, every backend) vs. the Vulkan
		// built-in PBR shader. They must agree or a graph material and a built-in
		// material standing side by side disagree about indirect light.
		const std::string lib = readFile(root / "src" / "HE_Rendering" / "src" / "material" /
		                                 "MaterialShaderLibrary.cpp");
		// Anchored on the declaration itself, so the sync-comment block above it
		// (which names this test) cannot be mistaken for the literal's start.
		const size_t decl  = lib.find("kLightingPreamble = R\"(");
		const size_t open  = (decl == std::string::npos) ? std::string::npos
		                                                 : lib.find("R\"(", decl);
		const size_t close = (open == std::string::npos) ? std::string::npos
		                                                 : lib.find(")\";", open + 3);
		REQUIRE(close != std::string::npos); // the preamble literal moved or was renamed

		// The OpenGL backend keeps two MORE copies, as embedded string literals
		// rather than files: its built-in scene shader, and the GI-reflection
		// kernel, which shades a traced hit from the same probe field (a
		// reflected surface disagreeing with the same surface seen directly is
		// exactly the drift this catches). docs/gi-reflections-plan.md §7 asked
		// for them to be pinned here the moment a second copy appeared.
		const std::string gl = readFile(root / "src" / "HE_Rendering" / "src" /
		                                "Backends" / "OpenGL" / "OpenGLRenderer.cpp");
		auto glslLiteral = [&](const char* literal) -> std::string
		{
			const std::string decl = std::string("static const char* ") + literal + " = R\"GLSL(";
			const size_t body = gl.find(decl);
			REQUIRE(body != std::string::npos); // literal renamed/moved
			const size_t from = body + decl.size();
			const size_t to   = gl.find(")GLSL\";", from);
			REQUIRE(to != std::string::npos);
			return stripLineComments(gl.substr(from, to - from));
		};

		// The D3D12/D3D11 reflection kernel (kGiReflCSHLSL, HlslSources.h) is the
		// fifth copy: a hit shaded from the same probe field in HLSL. Sliced by its
		// literal name, like the GL ones.
		const std::string hlslAll = readFile(root / "src" / "HE_Rendering" / "src" /
		                                     "Backends" / "D3D_Shared" / "HlslSources.h");
		const std::string hlslDecl = "inline constexpr const char* kGiReflCSHLSL = R\"HLSL(";
		const size_t hlslAt = hlslAll.find(hlslDecl);
		REQUIRE(hlslAt != std::string::npos); // literal renamed/moved
		const size_t hlslFrom = hlslAt + hlslDecl.size();
		const size_t hlslTo   = hlslAll.find(")HLSL\";", hlslFrom);
		REQUIRE(hlslTo != std::string::npos);

		// gi_refl.comp (Vulkan, Thema 191 step 6) is the sixth copy: a whole
		// file, like scene.frag above (not sliced by literal name — there is
		// only one GLSL reflection kernel per file on this backend).
		const std::vector<const char*> names = { "kLightingPreamble", "scene.frag",
		                                         "kUnlitFS (GL)", "kGiReflCS (GL)",
		                                         "kGiReflCSHLSL (D3D)", "gi_refl.comp (Vulkan)" };
		const std::vector<std::string> src = {
			stripLineComments(lib.substr(open + 3, close - open - 3)),
			stripLineComments(readFile(sh / "scene.frag")),
			glslLiteral("kUnlitFS"),
			glslLiteral("kGiReflCS"),
			stripLineComments(hlslAll.substr(hlslFrom, hlslTo - hlslFrom)),
			stripLineComments(readFile(sh / "gi_refl.comp")),
		};
		checkGroup(names, src, {
			// HLSL spells the parameter `float3 n`, and the regex runs before
			// canonicalise() rewrites the dialect, so the D3D copy has its own.
			{ "octEncode body",         { R"(OctEncode\(vec3 n\)\s*\{([^}]*)\})",
			                              R"(OctEncode\(vec3 n\)\s*\{([^}]*)\})",
			                              R"(OctEncode\(vec3 n\)\s*\{([^}]*)\})",
			                              R"(OctEncode\(vec3 n\)\s*\{([^}]*)\})",
			                              R"(OctEncode\(float3 n\)\s*\{([^}]*)\})",
			                              R"(OctEncode\(vec3 n\)\s*\{([^}]*)\})" } },
			{ "octahedral tile size",   { R"(const float kOct = ([0-9.]+);)",
			                              R"(const int GI_PROBE_OCT = (\d+);)",
			                              R"(const int GI_PROBE_OCT = (\d+);)",
			                              R"(const int kOctSize = (\d+);)",
			                              R"(const int kOctSize = (\d+);)",
			                              R"(const int kOctSize = (\d+);)" } },
			{ "probe distance floor",   { R"(max\(length\(toProbe\), ([0-9.e+-]+)\))" } },
			{ "trilinear weight cutoff",{ R"(weight <= ([0-9.e+-]+)\) continue)" } },
			{ "backface weight floor",  { R"(weight \*= max\(([0-9.]+), dot\(N, dirToProbe\))" } },
			{ "chebyshev sharpen",      { R"(chebyshev = (chebyshev \* chebyshev \* chebyshev);)" } },
			{ "chebyshev floor",        { R"(weight \*= max\(chebyshev, ([0-9.]+)\))" } },
			{ "irradiance normaliser",  { R"(sumColor / max\(sumWeight, ([0-9.e+-]+)\))" } },
		});
	}

	SUBCASE("SSR composite mirrors heLitP's Fresnel ambSpec term")
	{
		// The deferred reflection pass (kSSRCompositeFS) re-adds exactly the
		// specular-IBL term heLitP skips via heLight.ssr.w — if the two drift,
		// SSR-off deferred no longer matches forward. The roughness-aware
		// Schlick line must appear byte-identically in BOTH string literals.
		const std::string lib = readFile(root / "src" / "HE_Rendering" / "src" /
		                                 "material" / "MaterialShaderLibrary.cpp");
		const std::string needle =
			"        float NdV = clamp(dot(n, V), 0.0, 1.0);\n"
			"        vec3 fresnelSpec = specColor\n"
			"            + (max(vec3(1.0 - rough), specColor) - specColor) * pow(1.0 - NdV, 5.0);";
		const size_t first = lib.find(needle);
		REQUIRE(first != std::string::npos); // term moved/reworded — update BOTH copies + this needle
		CHECK(lib.find(needle, first + 1) != std::string::npos);
	}

	SUBCASE("The forward SSR cascade is one mix in all six hand-kept copies")
	{
		// docs/ssr-cross-backend-plan.md B5/C5/D. The forward reflection cascade
		// is written out six times: once in the shared preamble (graph
		// materials, every backend), once in GL's built-in scene shader, once in
		// Metal's MSL, since checkpoint B once in Vulkan's scene.frag, since
		// checkpoint C once in D3D11's kSceneHLSL and since checkpoint D once in
		// D3D12's own kSceneHLSL. All six mix the SAME
		// half-res trace into the SAME specular-IBL term, and the roughness fade
		// has to happen with the same knee and off the same uniform lanes. Drift
		// is invisible: nothing fails to build, a graph material and a built-in
		// one beside it simply stop agreeing about what the mirror looks like —
		// the exact failure this file already guards for GI and specular AA.
		//
		// The `.z * 0.7, .z` shape is what pins this to the SSR stage: the
		// GI-reflection stage one line above uses `.y` for its max-roughness
		// lane, and the trace's own roughFade is not called `fade`.
		const std::string lib = readFile(root / "src" / "HE_Rendering" / "src" /
		                                 "material" / "MaterialShaderLibrary.cpp");
		const std::string gl  = readFile(root / "src" / "HE_Rendering" / "src" /
		                                 "Backends" / "OpenGL" / "OpenGLRenderer.cpp");
		const std::string mtl = readFile(root / "src" / "HE_Rendering" / "src" /
		                                 "Backends" / "Metal" / "MetalRenderer.mm");
		const std::string dx11 = readFile(root / "src" / "HE_Rendering" / "src" /
		                                  "Backends" / "D3D11" / "D3D11Renderer.cpp");
		const std::string dx12 = readFile(root / "src" / "HE_Rendering" / "src" /
		                                  "Backends" / "D3D12" / "D3D12Renderer.cpp");
		const std::vector<const char*> names = { "kLightingPreamble", "kUnlitFS (GL)",
		                                         "fragmentMain (Metal)", "scene.frag (Vulkan)",
		                                         "kSceneHLSL (D3D11)", "kSceneHLSL (D3D12)" };
		const std::vector<std::string> src = {
			stripLineComments(lib), stripLineComments(gl), stripLineComments(mtl),
			stripLineComments(readFile(sh / "scene.frag")), stripLineComments(dx11),
			stripLineComments(dx12),
		};
		checkGroup(names, src, {
			// Captures the fade knee (0.7) and the intensity lane (y) in one go,
			// so a copy that keeps the knee but reads the wrong lane still fails.
			// HLSL spells the mix `lerp` — canonicalise() rewrites that, but only
			// AFTER the regex has run, so the two D3D copies need their own
			// pattern (identical to each other; the two backends share the text).
			{ "SSR fade knee + intensity lane",
			  { R"(float fade = 1\.0 - smoothstep\(\S+\.z \* ([0-9.]+), \S+\.z, w?[Rr]ough\);\s*)"
			    R"(envSpec = mix\(envSpec, \w+\.rgb, \w+\.a \* \S+\.(\w) \* fade\);)",
			    R"(float fade = 1\.0 - smoothstep\(\S+\.z \* ([0-9.]+), \S+\.z, w?[Rr]ough\);\s*)"
			    R"(envSpec = mix\(envSpec, \w+\.rgb, \w+\.a \* \S+\.(\w) \* fade\);)",
			    R"(float fade = 1\.0 - smoothstep\(\S+\.z \* ([0-9.]+), \S+\.z, w?[Rr]ough\);\s*)"
			    R"(envSpec = mix\(envSpec, \w+\.rgb, \w+\.a \* \S+\.(\w) \* fade\);)",
			    R"(float fade = 1\.0 - smoothstep\(\S+\.z \* ([0-9.]+), \S+\.z, w?[Rr]ough\);\s*)"
			    R"(envSpec = mix\(envSpec, \w+\.rgb, \w+\.a \* \S+\.(\w) \* fade\);)",
			    R"(float fade = 1\.0 - smoothstep\(\S+\.z \* ([0-9.]+), \S+\.z, w?[Rr]ough\);\s*)"
			    R"(envSpec = lerp\(envSpec, \w+\.rgb, \w+\.a \* \S+\.(\w) \* fade\);)",
			    R"(float fade = 1\.0 - smoothstep\(\S+\.z \* ([0-9.]+), \S+\.z, w?[Rr]ough\);\s*)"
			    R"(envSpec = lerp\(envSpec, \w+\.rgb, \w+\.a \* \S+\.(\w) \* fade\);)" } },
		});
		// And the Fresnel the mixed envSpec is weighted by. Vulkan carried a flat
		// F0 here until B5 reversed that drift banner — with the cascade mixing
		// INTO this term, a different weight would have made the same mirror look
		// different on a built-in material than on a graph one. checkGroup cannot
		// carry this comparison: MaterialShaderLibrary.cpp holds TWO copies of the
		// line (heLitP and the deferred composite, guarded by the subcase above)
		// against one everywhere else, and extract() joins matches.
		CHECK_MESSAGE(src[3].find("(max(vec3(1.0 - rough), F0) - F0) * pow(1.0 - NdV, 5.0)")
		              != std::string::npos,
		              "scene.frag lost the roughness-aware Schlick weight - back to the "
		              "flat-F0 drift docs/ssr-cross-backend-plan.md B5 reversed");
	}

	SUBCASE("specular AA (A6) is the same widening in every copy")
	{
		// docs/anti-aliasing-plan.md A6. Four hand-kept copies of one formula:
		// the shared preamble (graph materials, every backend), the GL built-in
		// scene shader, the GL G-buffer shader and the Metal scene MSL (which
		// carries the built-in forward AND G-buffer shaders in one literal).
		// Drift here is invisible: nothing fails to build, the image just gets a
		// different amount of highlight widening depending on which shader drew
		// the surface — a graph material and a built-in one side by side start
		// disagreeing, exactly the failure this file already guards for GI.
		const std::string lib = readFile(root / "src" / "HE_Rendering" / "src" /
		                                 "material" / "MaterialShaderLibrary.cpp");
		const std::string gl  = readFile(root / "src" / "HE_Rendering" / "src" /
		                                 "Backends" / "OpenGL" / "OpenGLRenderer.cpp");
		const std::string mtl = readFile(root / "src" / "HE_Rendering" / "src" /
		                                 "Backends" / "Metal" / "MetalRenderer.mm");
		// checkGroup joins every match, so it cannot be used here: the GL file
		// carries TWO copies (scene + G-buffer) against one in the others, and
		// the joined strings would differ by count alone. Compare the DISTINCT
		// values instead — that still catches one copy drifting away, which is
		// the failure mode, and stays indifferent to how many copies a file has.
		const std::vector<std::pair<const char*, std::string>> files = {
			{ "kLightingPreamble", stripLineComments(lib) },
			{ "OpenGLRenderer.cpp", stripLineComments(gl) },
			{ "MetalRenderer.mm",  stripLineComments(mtl) },
		};
		auto distinct = [](const std::string& text, const char* pattern) {
			const std::regex re(pattern);
			std::vector<std::string> out;
			for (auto it = std::sregex_iterator(text.begin(), text.end(), re);
			     it != std::sregex_iterator(); ++it)
			{
				std::string joined;
				for (size_t g = 1; g < it->size(); ++g)
				{
					if (!joined.empty()) joined += " | ";
					joined += (*it)[g].str();
				}
				if (std::find(out.begin(), out.end(), joined) == out.end())
					out.push_back(joined);
			}
			return out;
		};
		const std::vector<std::pair<const char*, const char*>> constants = {
			{ "variance gain",     R"(variance = ([0-9.]+) \* (?:heLight\.specAA\.x|uSpecAA|strength) \* \(dot\(du, du\) \+ dot\(dv, dv\)\);)" },
			{ "kernel cap",        R"(kernelRough = min\(([0-9.]+) \* variance, ([0-9.]+)\);)" },
			{ "widened roughness", R"(widened\s+= clamp\(alpha \* alpha \+ kernelRough, ([0-9.]+), ([0-9.]+)\);)" },
		};
		for (const auto& [name, pattern] : constants)
		{
			std::string reference;
			for (const auto& [file, text] : files)
			{
				const std::vector<std::string> vals = distinct(text, pattern);
				CHECK_MESSAGE(vals.size() == 1, name, ": ", file, " has ", vals.size(),
				              " distinct spellings - the copies inside one file drifted");
				if (vals.empty()) continue;
				if (reference.empty()) reference = vals[0];
				CHECK_MESSAGE(vals[0] == reference, name, " drifted: ", file, " has '",
				              vals[0], "', expected '", reference, "'");
			}
			CHECK_MESSAGE(!reference.empty(), "no match for '", name,
			              "' anywhere - this drift guard's pattern is stale");
		}
		// The widening must never sharpen — the one property that keeps "specular
		// AA on" from ever being the crisper image.
		for (const auto& [file, text] : files)
			CHECK_MESSAGE(text.find("max(perceptualRough, sqrt(sqrt(widened)))") != std::string::npos,
			              file, " lost the never-sharpen clamp");
	}
}

TEST_CASE("heLitP: the reflection stages hang off their own gates, not the sky cube's (Thema 126)")
{
	// The forward SSR and GI-reflection stages of heLitP used to sit INSIDE the
	// `heLight.fog.z > 0.5` block (fog.z = heSkyEnv bound). Vulkan raised ssr.x
	// and never fog.z, so every graph-material reflection on Vulkan was thrown
	// away without a trace in any log — the gate the backend set was simply
	// never reached. Two halves keep that from coming back: the preamble keeps
	// the stages outside the sky block, and every backend that ships the sky
	// cube and the AO buffer actually raises their gates.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - gate structure check skipped");
		return;
	}
	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";
	const std::string lib = stripLineComments(readFile(root / "src" / "HE_Rendering" / "src" /
	                                                   "material" / "MaterialShaderLibrary.cpp"));

	SUBCASE("SSR and GI reflections are not nested in the heSkyEnv block")
	{
		const size_t fn = lib.find("vec3 heLitP(");
		REQUIRE(fn != std::string::npos);
		const size_t gate = lib.find("if (heLight.fog.z > 0.5)", fn);
		REQUIRE(gate != std::string::npos);
		const size_t open = lib.find('{', gate);
		REQUIRE(open != std::string::npos);
		size_t close = open;
		for (int depth = 0; close < lib.size(); ++close)
		{
			if (lib[close] == '{') ++depth;
			else if (lib[close] == '}' && --depth == 0) break;
		}
		REQUIRE(close < lib.size());
		const std::string skyBlock = lib.substr(open, close - open);
		// The block this test is about — the sky sample, nothing else.
		CHECK(skyBlock.find("texture(heSkyEnv, Rrough)") != std::string::npos);
		CHECK_MESSAGE(skyBlock.find("heSSRFwd") == std::string::npos,
		              "the forward SSR stage is back inside the fog.z (heSkyEnv) block - "
		              "a backend with SSR but no sky cube loses every reflection again");
		CHECK_MESSAGE(skyBlock.find("heGIReflFwd") == std::string::npos,
		              "the GI-reflection stage is back inside the fog.z (heSkyEnv) block");
		const size_t ssr = lib.find("texture(heSSRFwd", fn);
		const size_t gir = lib.find("texture(heGIReflFwd", fn);
		CHECK(ssr != std::string::npos);
		CHECK(gir != std::string::npos);
		// Still ONE specular term for all three sources: without that gate a
		// backend with no cube and no trace (any of them before its first sky
		// bake, or with the cube unavailable) would grow a Fresnel term over
		// black where it had none.
		CHECK(lib.find("if (heLight.fog.z > 0.5 || heLight.giRefl.z > 0.5 || heLight.ssr.x > 0.5)", fn)
		      != std::string::npos);
	}

	SUBCASE("All five backends raise the sky-cube and AO gates of graph materials")
	{
		// D3D11 and D3D12 joined in Schritt 3: their fillMatLight set no lit.fog
		// field at all, so graph materials there had no sky ambient, no specular
		// IBL, no SSAO and no height fog.
		const std::vector<std::pair<const char*, std::string>> fills = {
			{ "OpenGLRenderer.cpp", stripLineComments(readFile(be / "OpenGL" / "OpenGLRenderer.cpp")) },
			{ "MetalRenderer.mm",   stripLineComments(readFile(be / "Metal" / "MetalRenderer.mm")) },
			{ "VulkanRenderer.cpp", stripLineComments(readFile(be / "Vulkan" / "VulkanRenderer.cpp")) },
			{ "D3D11Renderer.cpp",  stripLineComments(readFile(be / "D3D11" / "D3D11Renderer.cpp")) },
			{ "D3D12Renderer.cpp",  stripLineComments(readFile(be / "D3D12" / "D3D12Renderer.cpp")) },
		};
		const std::regex fogZ(R"(\.fog\[2\]\s*=\s*\w+\s*\?\s*1\.0f\s*:\s*0\.0f;)");
		const std::regex fogW(R"(\.fog\[3\]\s*=\s*\w+\s*\?\s*1\.0f\s*:\s*0\.0f;)");
		for (const auto& [file, text] : fills)
		{
			CHECK_MESSAGE(std::regex_search(text, fogZ), std::string(file), " no longer raises heLight.fog.z (heSkyEnv)");
			CHECK_MESSAGE(std::regex_search(text, fogW), std::string(file), " no longer raises heLight.fog.w (heAO)");
		}
	}

	SUBCASE("Vulkan binds exactly what its gates promise")
	{
		// The gate and the descriptor must be decided by the SAME flag: fog.z with
		// a white cube bound would tint everything white, fog.w with the white
		// stand-in would silently drop occlusion.
		const std::string vk = stripLineComments(readFile(be / "Vulkan" / "VulkanRenderer.cpp"));
		CHECK(vk.find("lit.fog[2] = m_skyEnvValid      ? 1.0f : 0.0f;") != std::string::npos);
		CHECK(vk.find("lit.fog[3] = m_ssaoRanThisFrame ? 1.0f : 0.0f;") != std::string::npos);
		CHECK(vk.find("m_skyEnvValid ? m_skyEnvView : m_whiteCubeView") != std::string::npos);
		CHECK(vk.find("m_ssaoRanThisFrame ? m_ssaoBlurRT.view  : m_whiteAlbedoView") != std::string::npos);
		CHECK(vk.find("wr(15, 15, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, nullptr, &skyII);") != std::string::npos);
		CHECK(vk.find("wr(16, 16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, nullptr, &aoII);") != std::string::npos);
		// And the cube is the SHARED bake, not a fourth hand-kept sky.
		CHECK(vk.find("HE::BuildSkyEnvFaceRow(") != std::string::npos);
	}

	SUBCASE("D3D11 and D3D12 bind exactly what their gates promise")
	{
		// Same rule as Vulkan: gate and view come from ONE flag. Neither backend
		// had a sky cube before, so both bake the shared one — before the first
		// fillMatLight of the frame, which reads the flag.
		const fs::path inc = root / "src" / "HE_Rendering" / "include" / "Backends";
		const std::string d11  = stripLineComments(readFile(be / "D3D11" / "D3D11Renderer.cpp"));
		const std::string d12  = stripLineComments(readFile(be / "D3D12" / "D3D12Renderer.cpp"));
		const std::string bind = stripLineComments(readFile(inc / "D3D11" / "D3D11MaterialBindings.h"));
		for (const std::string* src : { &d11, &d12 })
		{
			CHECK(src->find("HE::BuildSkyEnvFaceRow(") != std::string::npos);
			CHECK(src->find("const bool skyEnvBound = p.m_skyEnvValid;") != std::string::npos);
			CHECK(src->find("lit.fog[2] = skyEnvBound ? 1.0f : 0.0f;") != std::string::npos);
			CHECK(src->find("lit.fog[3] = aoActive    ? 1.0f : 0.0f;") != std::string::npos);
			const size_t bake = src->find("p.updateSkyEnvCube(");
			const size_t fill = src->find("fillMatLight(false, false);");
			REQUIRE(bake != std::string::npos);
			REQUIRE(fill != std::string::npos);
			CHECK_MESSAGE(bake < fill, "the sky cube must be baked before fillMatLight reads m_skyEnvValid");
		}

		// D3D11: the AO gate is the built-in shader's own (the SRV it reads at
		// t2 is not the white dummy), and heAO's t16 is the built-in pass's
		// forward SSR result — the material draw must hand it back, or every
		// built-in draw after a graph material reflects the occlusion buffer.
		CHECK(d11.find("fillMatLight(giShadingActive, aoWanted && aoSRV != p.whiteSRV.Get());") != std::string::npos);
		CHECK(d11.find("Texture2D    uSSRFwd    : register(t16);") != std::string::npos);
		CHECK(d11.find("p.m_skyEnvValid ? p.m_skyEnvSRV.Get() : nullptr,") != std::string::npos);
		CHECK(d11.find("aoSRV, p.m_matWeightSampler.Get());") != std::string::npos);
		CHECK(d11.find("HE::d3d11mat::RestoreBuiltinSkyEnvAOSlots(ctx, ssrSRV);") != std::string::npos);
		// The cube goes up through the helper the WARP orientation case samples
		// back (test_material_graph.cpp), not through a private copy of it.
		CHECK(d11.find("HE::d3d11mat::UploadSkyEnvCube(ctx, m_skyEnvTex.Get(),") != std::string::npos);
		CHECK(d11.find("HE::d3d11mat::SkyEnvCubeSrvDesc()") != std::string::npos);
		CHECK(bind.find("constexpr UINT kSkyEnvSrvSlot     = 15;") != std::string::npos);
		CHECK(bind.find("constexpr UINT kSkyEnvSamplerSlot = 15;") != std::string::npos);
		CHECK(bind.find("constexpr UINT kAOSrvSlot         = 16;") != std::string::npos);
		CHECK(bind.find("ctx->PSSetShaderResources(kAOSrvSlot, 1, &builtinSSR);") != std::string::npos);
		// …and those registers are where the HLSL pin table puts the preamble's
		// (raw source: the pin rows name their binding only in the comment).
		const std::string libRaw = readFile(root / "src" / "HE_Rendering" / "src" / "material" /
		                                    "MaterialShaderLibrary.cpp");
		CHECK(libRaw.find("{ Stage::Fragment, 0, 15, 15 },     // heSkyEnv") != std::string::npos);
		CHECK(libRaw.find("{ Stage::Fragment, 0, 16, 16,  0 }, // heAO") != std::string::npos);

		// D3D12: both views are written into the draw's OWN block, after the
		// template copy (the copy would overwrite them otherwise), under the flags
		// the gates were raised with.
		CHECK(d12.find("const bool matAOActive = aoWanted && p.ssaoBlurRT != nullptr;") != std::string::npos);
		CHECK(d12.find("fillMatLight(giShadingActive, matAOActive);") != std::string::npos);
		const size_t copy = d12.find("CopyDescriptorsSimple(D3D12RendererImpl::k_matSrvPerDraw, p.matSrvCpu(blk)");
		const std::regex sky(R"(if \(p\.m_skyEnvValid\)\s*p\.srvForSkyEnvCube\(p\.matSrvCpu\(blk \+ HE::d3d12mat::kSlotSkyEnv\)\);)");
		const std::regex ao(R"(if \(matAOActive\)\s*p\.srvIntoHeapSlot\(p\.ssaoBlurRT\.Get\(\), DXGI_FORMAT_R8_UNORM,\s*p\.matSrvCpu\(blk \+ HE::d3d12mat::kSlotAO\)\);)");
		std::smatch skyM, aoM;
		REQUIRE(copy != std::string::npos);
		REQUIRE(std::regex_search(d12, skyM, sky));
		REQUIRE(std::regex_search(d12, aoM, ao));
		CHECK(static_cast<size_t>(skyM.position(0)) > copy);
		CHECK(static_cast<size_t>(aoM.position(0)) > copy);
	}

	SUBCASE("D3D12 writes the draw's landscape weightmap into heLandscapeWeights (t14)")
	{
		// Thema 155: block slot 9 stayed the template's null view, so a painted
		// terrain showed layer 0 only. The weightmap is the DRAW's, chosen like D3D11 / Vulkan /
		// GL — the chunk's own, else the layer-0 default — and written AFTER the
		// template copy, which would overwrite it otherwise.
		const std::string d12 = stripLineComments(readFile(be / "D3D12" / "D3D12Renderer.cpp"));
		const size_t own  = d12.find("heWeights = p.resolveGraphTexture(cl, dc.weightmapTextureId, {}, m_contentManager);");
		const size_t def  = d12.find("heWeights = p.resolveGraphTexture(cl, HE::kDefaultLayer0WeightTextureId, {}, m_contentManager);");
		const size_t copy = d12.find("CopyDescriptorsSimple(D3D12RendererImpl::k_matSrvPerDraw, p.matSrvCpu(blk)");
		const std::regex wr(R"(if \(heWeights\)\s*p\.srvForTexture\(heWeights, p\.matSrvCpu\(blk \+ HE::d3d12mat::kSlotLandscapeWeights\)\);)");
		std::smatch wrM;
		REQUIRE(own  != std::string::npos);
		REQUIRE(def  != std::string::npos);
		REQUIRE(copy != std::string::npos);
		REQUIRE(std::regex_search(d12, wrM, wr));
		CHECK(own < def);
		CHECK(def < copy);
		CHECK(static_cast<size_t>(wrM.position(0)) > copy);
	}
}

TEST_CASE("Clustered lighting: heLitP's forward twin matches the deferred resolve's (Thema 117)")
{
	// MaterialShaderLibrary.cpp carries the cluster shading twice: the clustered
	// deferred resolve (heClusterShadow + heClusterLighting, Metal, verified on
	// hardware) and the forward HE_CLUSTERED block of kLightingPreamble
	// (heFwdClusterShadow + heFwdClusterLights, what fragmentClustered compiles
	// for every graph material). They must shade a cluster light identically.
	// Documented differences, normalised away before the compare: the forward
	// twin samples with textureLod(…, 0.0) (FXC rejects gradient samples in the
	// per-pixel-length loop; the atlas and the mask have one mip), reads the grid
	// from heLight instead of heResolve, and calls its own shadow function.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("MaterialShaderLibrary.cpp not found - drift comparison skipped");
		return;
	}
	const std::string src = stripLineComments(
		readFile(root / "src" / "HE_Rendering" / "src" / "material" / "MaterialShaderLibrary.cpp"));
	REQUIRE_FALSE(src.empty());

	// Text from `from` (searched at/after `after`) through the next "\n}\n".
	auto cut = [&](const std::string& after, const std::string& from) -> std::string {
		const size_t a = src.find(after);
		REQUIRE_MESSAGE(a != std::string::npos, "anchor not found: ", after);
		const size_t b = src.find(from, a);
		REQUIRE_MESSAGE(b != std::string::npos, "block not found: ", from);
		const size_t e = src.find("\n}\n", b);
		REQUIRE(e != std::string::npos);
		return src.substr(b, e + 3 - b);
	};
	auto replaceAll = [](std::string s, const std::string& what, const std::string& with) {
		for (size_t p = s.find(what); p != std::string::npos; p = s.find(what, p + with.size()))
			s.replace(p, what.size(), with);
		return s;
	};

	SUBCASE("atlas shadow")
	{
		const std::string sig = "(vec4 posType, vec4 params, vec3 worldPos, vec3 n) {";
		std::string fwd = cut("float heFwdClusterShadow" + sig, "    int base");
		const std::string res = cut("float heClusterShadow" + sig, "    int base");
		CHECK(fwd.find("textureLod(heLocalShadow") != std::string::npos);
		fwd = replaceAll(fwd, "textureLod(heLocalShadow", "texture(heLocalShadow");
		fwd = replaceAll(fwd, ", float(layer)), 0.0).r", ", float(layer))).r");
		CHECK(fwd == res);
	}
	SUBCASE("cell pick and per-light loop")
	{
		std::string fwd = cut("vec3 heFwdClusterLights(", "    float nearZ");
		std::string res = cut("vec3 heClusterLighting(",  "    float nearZ");
		CHECK(fwd.find("textureLod(heGILocal, uv, 0.0)") != std::string::npos);
		fwd = replaceAll(fwd, "textureLod(heGILocal, uv, 0.0)", "texture(heGILocal, uv)");
		fwd = replaceAll(fwd, "heFwdClusterShadow(", "heClusterShadow(");
		res = replaceAll(res, "heResolve.cluster", "heLight.cluster");
		CHECK(fwd == res);
	}
	SUBCASE("heLitP skips the window's point/spot lights exactly when it adds the cluster's")
	{
		const std::string litp = cut("vec3 heLitP(vec3 baseColor, vec3 N, float metallic, float roughness, vec3 worldPos,",
		                             "    if (heLight.viewMode.x");
		CHECK(litp.find("bool heClustered = heLight.clusterParams.x > 0.5;") != std::string::npos);
		CHECK(litp.find("if (heClustered && type != 0) continue;") != std::string::npos);
		CHECK(litp.find("if (heClustered)\n        result += heFwdClusterLights(") != std::string::npos);
	}
}

TEST_CASE("UI image quads sample their texture undecoded on Metal and GL (Thema 107)")
{
	// The UI pass writes sRGB numbers straight into a Unorm target (Metal:
	// BGRA8Unorm swapchain, GL: GL_FRAMEBUFFER_SRGB off), and the widget designer
	// shows the raw bytes. An image quad that borrowed the material graph's
	// texture (uploaded _sRGB, decoded to linear on sample) came out too dark:
	// the Catania logo's orange (216,128,24) became (175,55,2), "orange in the
	// designer, red in the game". The fix is a UI-only cache uploaded without
	// the decode; the graph cache must keep decoding, materials light in linear.
	// There is no GPU under ctest, so this pins the wiring in the source.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - UI texture pin skipped");
		return;
	}
	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";
	const std::vector<std::pair<const char*, std::string>> files = {
		{ "MetalRenderer.mm",   stripLineComments(readFile(be / "Metal" / "MetalRenderer.mm")) },
		{ "OpenGLRenderer.cpp", stripLineComments(readFile(be / "OpenGL" / "OpenGLRenderer.cpp")) },
	};
	for (const auto& [file, text] : files)
	{
		REQUIRE_MESSAGE(!text.empty(), file, " not readable");
		// The image quad binds the UI cache, never the graph cache.
		CHECK_MESSAGE(text.find("ResolveUITexture(obj.textureAssetId") != std::string::npos,
		              file, ": the UI image quad no longer resolves through ResolveUITexture");
		CHECK_MESSAGE(text.find("ResolveGraphTexture(obj.textureAssetId") == std::string::npos,
		              file, ": a UI image quad samples the sRGB-decoding graph texture again");
		// ResolveUITexture uploads with the decode switched off, and the upload
		// helper actually honours that switch.
		CHECK_MESSAGE(text.find("/*honourSrgb=*/false") != std::string::npos,
		              file, ": ResolveUITexture uploads with the sRGB flag again");
		CHECK_MESSAGE(text.find("tex->srgb && honourSrgb") != std::string::npos,
		              file, ": the upload helper ignores honourSrgb");
		// A re-import must reach the UI copy too, or the game keeps the old pixels.
		CHECK_MESSAGE(text.find("{ &m_graphTexCache, &m_uiTexCache }") != std::string::npos,
		              file, ": texture invalidation no longer drops the UI cache");
	}
}

TEST_CASE("UI image quads have a texture path on D3D11 and D3D12 (Thema 157)")
{
	// Before Thema 157 neither D3D UI pass read UIRenderObject::textureAssetId:
	// an Image widget (and any textured Panel/Border/Button) drew as a solid quad
	// in its tint, white by default — measured on the RTX 4070 with the
	// HE_DUMP_UITEST=image witness. The fix mirrors GL's mode 2: a UI-only cache
	// uploaded WITHOUT the sRGB decode (Thema 107), bound on t0, mode 2 in the
	// pixel shader. Nothing fails to build when a piece goes missing, the quad
	// just turns white (or too dark) again — so pin the wiring in the source.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - D3D UI image pin skipped");
		return;
	}
	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";
	const std::string d3d11 = stripLineComments(readFile(be / "D3D11" / "D3D11Renderer.cpp"));
	const std::string d3d12 = stripLineComments(readFile(be / "D3D12" / "D3D12Renderer.cpp"));
	REQUIRE_MESSAGE(!d3d11.empty(), "D3D11Renderer.cpp not readable");
	REQUIRE_MESSAGE(!d3d12.empty(), "D3D12Renderer.cpp not readable");

	const std::vector<std::pair<const char*, const std::string*>> files = {
		{ "D3D11Renderer.cpp", &d3d11 },
		{ "D3D12Renderer.cpp", &d3d12 },
	};
	for (const auto& [file, text] : files)
	{
		// Shader: the glyph branch is bounded, or mode 2 would run into it.
		CHECK_MESSAGE(text->find("if (uMode > 0.5f && uMode < 1.5f)") != std::string::npos,
		              std::string(file), ": the glyph branch swallows the image mode again");
		CHECK_MESSAGE(text->find("if (uMode > 1.5f)") != std::string::npos,
		              std::string(file), ": the UI pixel shader has no textured-quad branch");
		// Pass: a textured quad asks for mode 2.
		CHECK_MESSAGE(text->find("obj.type == 2 ? 1.0f : (textured ? 2.0f : 0.0f)") != std::string::npos,
		              std::string(file), ": the UI pass never selects the image mode");
		// Upload without the decode, and the helper honours the switch.
		CHECK_MESSAGE(text->find("/*honourSrgb=*/false") != std::string::npos,
		              std::string(file), ": UI images upload with the sRGB flag again");
		CHECK_MESSAGE(text->find("tex->srgb && honourSrgb") != std::string::npos,
		              std::string(file), ": the upload helper ignores honourSrgb");
	}
	// D3D11: own cache, dropped on a re-import.
	CHECK(d3d11.find("resolveUITexture(obj.textureAssetId, cm)") != std::string::npos);
	CHECK(d3d11.find("resolveGraphTexture(obj.textureAssetId") == std::string::npos);
	CHECK(d3d11.find("uiTexCache.erase(key)") != std::string::npos);
	// D3D12: the UI pass binds only m_uiAtlasHeap, so the images need their own
	// region there (not the 16 font slots); uploads are recorded before the draws.
	// The backdrop's mips (Thema 342) follow that region in the same heap.
	CHECK(d3d12.find("= k_maxUIFontAtlases + k_maxUIImages;") != std::string::npos);
	CHECK(d3d12.find("hd.NumDescriptors = k_uiBackdropSlot + k_maxUIBackdropMips;") != std::string::npos);
	CHECK(d3d12.find("uiImageSlotFor(cmd, obj.textureAssetId, cm)") != std::string::npos);
	CHECK(d3d12.find("m_uiImageCache.find(graphTexKey(id, {}))") != std::string::npos);
	// heBackdrop (Thema 342) fails the same silent way: without the snapshot a frosted UI material is white.
	for (const auto& [file, text] : files)
		CHECK_MESSAGE(text->find("m_uiMatFrag.find(\"heBackdrop\")") != std::string::npos,
		              std::string(file), ": no UI material asks for the backdrop any more");
	CHECK(d3d11.find("ctx->GenerateMips(m_uiBackdropSRV.Get())") != std::string::npos);
	CHECK(d3d12.find("snapshotUIBackdrop(cmd, target)") != std::string::npos);
}

TEST_CASE("specular AA widening: the numbers the shader copies implement")
{
	// The formula itself (Kaplanyan/Filament normal filtering), so its BEHAVIOUR
	// is pinned and not just the spelling of its constants: strength 0 is an
	// exact no-op, a flat surface is untouched however hard it is pushed, and a
	// turning normal only ever widens the lobe.
	auto widen = [](float perceptualRough, float strength, float normalVariance) {
		if (strength <= 0.0f) return perceptualRough;
		const float variance    = 0.15f * strength * normalVariance;
		const float kernelRough = std::min(2.0f * variance, 0.25f);
		const float alpha       = perceptualRough * perceptualRough;
		const float widened     = std::clamp(alpha * alpha + kernelRough, 0.0f, 1.0f);
		return std::max(perceptualRough, std::sqrt(std::sqrt(widened)));
	};

	// Off means off — bit-exact, which is what "disabled = the image is identical
	// to the feature never having existed" has to mean.
	CHECK(widen(0.30f, 0.0f, 4.0f) == 0.30f);
	// A flat face has no in-pixel normal variation, so no strength can change it.
	CHECK(widen(0.30f, 400.0f, 0.0f) == 0.30f);
	// A turning normal widens, and more turn widens more.
	const float mild = widen(0.30f, 1.0f, 0.02f);
	const float hard = widen(0.30f, 1.0f, 0.50f);
	CHECK(mild > 0.30f);
	CHECK(hard > mild);
	// It never sharpens, and never runs past fully rough.
	CHECK(widen(0.95f, 1.0f, 10.0f) <= 1.0f);
	CHECK(widen(0.95f, 1.0f, 10.0f) >= 0.95f);
}

TEST_CASE("Dome clouds: Metal and GL march and shadow them the same way")
{
	// Perf audit A1/A3 (Thema 103). The sky-dome clouds (cloudMode 0) are written
	// out twice: Metal's kSkyMSL and GL's SkyShaderSource.h, which D3D and Vulkan
	// cross-compile. Both skip the rays the horizon fade zeroes, size the step
	// budget by that fade, and cast the cloud-shadow map from the dome's own
	// field. Drift is invisible: nothing fails to build, one backend just marches
	// more steps or darkens the ground from a different field than the other.
	// Each pattern is anchored on its neighbour line, because both files carry
	// other `horizon` fades and dir.y early-outs (3D clouds, aurora, cirrus).
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("sky shader sources not found - drift comparison skipped");
		return;
	}
	const std::string gl  = stripLineComments(readFile(root / "src" / "HE_Rendering" / "include" /
	                                                   "HorizonRendering" / "SkyShaderSource.h"));
	const std::string mtl = stripLineComments(readFile(root / "src" / "HE_Rendering" / "src" /
	                                                   "Backends" / "Metal" / "MetalRenderer.mm"));
	checkGroup({ "SkyShaderSource.h (GL)", "MetalRenderer.mm" }, { gl, mtl }, {
		{ "early-out where the fade is 0",
		  { R"(if \(dir\.y < ([0-9.]+)\)\s*\{\s*return overcastBand\(baseSky, ov \* smoothstep\(([-0-9.]+), ([-0-9.]+), dir\.y\))" } },
		{ "horizon fade",
		  { R"(float horizon = smoothstep\(([0-9.]+), ([0-9.]+), dir\.y\);\s*float s0 = kCloudBase)" } },
		{ "fade-coupled step budget",
		  { R"(N = max\(qBaseN, int\(float\(N\) \* ([^;]+)\)\);)" } },
		{ "dome shadow: dome units per cloudH",
		  { R"((domeMid) = midY / cloudH;\s*\w+\s+dxz\s+= xz / cloudH;)" } },
		{ "dome shadow: sun-march steps",   { R"(const int MD = ([0-9]+);)" } },
		{ "dome shadow: density field",     { R"(dens \+= (cloudShadowDensity)\(dp,)" } },
		{ "dome shadow: optical depth",     { R"(exp\(-dens \* dds \* ([0-9.]+) \* densMul\))" } },
		// The shadow's normalisation must stay the one the view march uses, or a
		// cloud's ground shadow stops being as dark as the cloud looks opaque.
		{ "dome view march: optical depth",
		  { R"(float opticalDepth = dens \* ds \* ([0-9.]+) \* clamp\()" } },
	});

	// The budget formula itself (both copies, pinned above): above the fade band
	// it is the old count, inside it never exceeds the old count nor drops under
	// the base count, and over a landscape view's sky it saves a real share.
	auto smooth = [](float a, float b, float x) {
		const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	auto oldN = [](float y, int base, int maxN) {
		return static_cast<int>(std::clamp(static_cast<float>(base) / std::max(y, 0.12f),
		                                   static_cast<float>(base), static_cast<float>(maxN)));
	};
	auto newN = [&](float y, int base, int maxN) {
		if (y < 0.03f) return 0;                       // early-out, nothing marched
		const int n = oldN(y, base, maxN);
		return std::max(base, static_cast<int>(static_cast<float>(n) *
		                                       std::sqrt(std::sqrt(smooth(0.03f, 0.22f, y)))));
	};
	const int kQuality[3][2] = { { 8, 18 }, { 12, 32 }, { 16, 64 } };
	for (const auto& q : kQuality)
	{
		for (float y = 0.22f; y <= 1.0f; y += 0.01f)
			CHECK(newN(y, q[0], q[1]) == oldN(y, q[0], q[1]));
		for (float y = 0.03f; y < 0.22f; y += 0.001f)
		{
			CHECK(newN(y, q[0], q[1]) <= oldN(y, q[0], q[1]));
			CHECK(newN(y, q[0], q[1]) >= q[0]);
		}
		// The audit's landscape camera: pitch -0.25 rad, vertical FOV 60°, 884 rows.
		long before = 0, after = 0;
		for (int r = 0; r < 884; ++r)
		{
			const float ndc = 1.0f - 2.0f * (static_cast<float>(r) + 0.5f) / 884.0f;
			const float y   = std::sin(-0.25f + std::atan(ndc * std::tan(0.5236f)));
			if (y >= 0.02f) before += oldN(y, q[0], q[1]);   // the old 0.02 early-out
			after += newN(y, q[0], q[1]);
		}
		CHECK(static_cast<double>(after) < 0.85 * static_cast<double>(before));
	}
}

TEST_CASE("Sky-View LUT: Metal's host code and kSkyMSL agree on its size and horizon")
{
	// Perf audit A4 (Thema 103). The sky pass reads atmoScatter from a baked
	// 2D LUT (skyViewLutFragment / atmoScatterLut). Its size is written twice
	// (host texture, shader mapping) and its bottom row sits exactly on
	// skyColor's horizon clamp. Drift in either is invisible to the build: the
	// shader just reads between the wrong texels, and the horizon band — the
	// sky's steepest gradient — gets smeared.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("Metal renderer source not found - LUT drift check skipped");
		return;
	}
	const std::string mtl = stripLineComments(readFile(root / "src" / "HE_Rendering" / "src" /
	                                                   "Backends" / "Metal" / "MetalRenderer.mm"));
	auto grab = [&](const char* pattern) {
		std::vector<std::smatch> out;
		const std::regex re(pattern);
		for (auto it = std::sregex_iterator(mtl.begin(), mtl.end(), re); it != std::sregex_iterator(); ++it)
			out.push_back(*it);
		return out;
	};
	const auto host = grab(R"(static constexpr int kSkyLutW = ([0-9]+), kSkyLutH = ([0-9]+);)");
	const auto msl  = grab(R"(constant int\s+kSkyLutW\s+= ([0-9]+), kSkyLutH = ([0-9]+);)");
	REQUIRE(host.size() == 1);
	REQUIRE(msl.size() == 1);
	CHECK(host[0][1] == msl[0][1]);
	CHECK(host[0][2] == msl[0][2]);

	// Every horizon clamp (skyColor, atmoScatterLut) is the same, and the LUT's
	// bottom row is its elevation.
	const auto clamps = grab(R"(normalize\(float3\(dir\.x, max\(dir\.y, ([0-9.]+)\), dir\.z\)\))");
	REQUIRE(clamps.size() >= 2);
	for (const auto& c : clamps)
		CHECK(c[1] == clamps[0][1]);
	const auto el0 = grab(R"(constant float kSkyLutEl0 = ([0-9.]+);)");
	REQUIRE(el0.size() == 1);
	CHECK(std::stod(el0[0][1]) == doctest::Approx(std::asin(std::stod(clamps[0][1]))).epsilon(1e-6));

	// The Mie term is baked phase-free and multiplied in per pixel; both halves
	// must carry the same exposure the analytic atmoScatter does.
	CHECK(grab(R"(o\.mie\s+= float4\(a\.sumM \* kAtmoBM \* 20\.0, 1\.0\);)").size() == 1);
	CHECK(grab(R"(atmoPhaseRayleigh\(dot\(d, s\)\) \* 20\.0)").size() == 1);
	CHECK(grab(R"(\+ s\.sumM \* kAtmoBM \* atmoPhaseMie\(mu\)\) \* 20\.0;)").size() == 1);
	CHECK(grab(R"(lutMie\.sample\(lutSamp, uv\)\.rgb \* atmoPhaseMie\(dot\(d, sunDir\)\))").size() == 1);
}

namespace nebuladrift
{
using namespace shaderdrift;

// The text between `open` and the next `close` after it; empty if either is missing.
inline std::string rawBlock(const std::string& src, const std::string& open, const std::string& close)
{
	const size_t a = src.find(open);
	if (a == std::string::npos) return {};
	const size_t b = src.find(close, a + open.size());
	if (b == std::string::npos) return {};
	return src.substr(a + open.size(), b - a - open.size());
}

struct ShaderFunction
{
	int         definitions = 0;   // bodies carrying this name (prototypes not counted)
	std::string params;            // between the signature's parentheses
	std::string body;              // from '{' to its matching '}'
};

// `<type> name(...) { ... }` starting a line, found by name rather than by line
// number, so the guard survives every edit above or inside the function.
inline ShaderFunction findFunction(const std::string& src, const std::string& name)
{
	ShaderFunction fn;
	const std::regex sig("(^|\\n)[A-Za-z_][A-Za-z0-9_]*[ \\t]+" + name + "[ \\t]*\\(");
	for (auto it = std::sregex_iterator(src.begin(), src.end(), sig); it != std::sregex_iterator(); ++it)
	{
		size_t p = static_cast<size_t>(it->position() + it->length());
		const size_t paramsBegin = p;
		for (int depth = 1; p < src.size() && depth > 0; ++p)
			depth += src[p] == '(' ? 1 : src[p] == ')' ? -1 : 0;
		const size_t paramsEnd = p - 1;
		while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
		if (p >= src.size() || src[p] != '{') continue;   // a prototype
		const size_t bodyBegin = p;
		for (int depth = 0; p < src.size(); ++p)
		{
			if (src[p] == '{') ++depth;
			else if (src[p] == '}' && --depth == 0) { ++p; break; }
		}
		++fn.definitions;
		fn.params = src.substr(paramsBegin, paramsEnd - paramsBegin);
		fn.body   = src.substr(bodyBegin, p - bodyBegin);
	}
	return fn;
}

inline std::string replaceAll(std::string s, const std::string& from, const std::string& to)
{
	for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size()))
		s.replace(p, from.size(), to);
	return s;
}

// GL reads these as loose uniforms; Metal's nebula() takes them as parameters.
inline const std::vector<std::pair<std::string, std::string>>& uniformToParam()
{
	static const std::vector<std::pair<std::string, std::string>> k = {
		{ "uNebulaColor2", "nebColor2" }, { "uNebulaColor3", "nebColor3" },
		{ "uNebulaSeed", "nebulaSeed" },  { "uNebulaHiFi", "nebQuality" },
		{ "uNebulaCover", "nebCover" },
	};
	return k;
}

// The two dialect differences the copies are allowed: how the noise volume is
// fetched (global sampler vs. threaded texture + sampler) and where the nebula
// settings come from (uniforms vs. parameters). canonicalise() goes first so a
// call wrapped over two lines still reads ", noiseTex, noiseSamp".
inline std::string normaliseGL(const std::string& body)
{
	std::string s = replaceAll(canonicalise(body), "texture(uNoise, ", "heNoise(");
	for (const auto& [uniform, param] : uniformToParam())
		s = std::regex_replace(s, std::regex("\\b" + uniform + "\\b"), param);
	return s;
}
inline std::string normaliseMetal(const std::string& body)
{
	std::string s = replaceAll(canonicalise(body), "noiseTex.sample(noiseSamp, ", "heNoise(");
	return replaceAll(s, ", noiseTex, noiseSamp", "");
}

// Where two normalised bodies part, with a little context from each — the
// bodies themselves run to kilobytes and would bury the one changed token.
inline std::string firstDifference(const std::string& gl, const std::string& mtl)
{
	size_t i = 0;
	while (i < gl.size() && i < mtl.size() && gl[i] == mtl[i]) ++i;
	if (i == gl.size() && i == mtl.size()) return {};
	const size_t from = i > 40 ? i - 40 : 0;
	return "at offset " + std::to_string(i) + ": GL '..." + gl.substr(from, 100) +
	       "...' vs Metal '..." + mtl.substr(from, 100) + "...'";
}

// Every function of `src` that `roots` reach through calls, roots included.
inline std::vector<std::string> callClosure(const std::string& src, std::vector<std::string> roots)
{
	static const std::regex kCall(R"(\b([A-Za-z_][A-Za-z0-9_]*)\s*\()");
	std::set<std::string> looked(roots.begin(), roots.end());   // builtins repeat dozens of times
	for (size_t i = 0; i < roots.size(); ++i)
	{
		const std::string body = findFunction(src, roots[i]).body;
		for (auto it = std::sregex_iterator(body.begin(), body.end(), kCall); it != std::sregex_iterator(); ++it)
		{
			const std::string callee = (*it)[1].str();
			if (looked.insert(callee).second && findFunction(src, callee).definitions > 0)
				roots.push_back(callee);
		}
	}
	std::sort(roots.begin(), roots.end());
	return roots;
}

inline std::vector<std::string> splitArgs(const std::string& list)
{
	std::vector<std::string> out;
	std::stringstream ss(list);
	for (std::string a; std::getline(ss, a, ',');)
	{
		const size_t b = a.find_first_not_of(" \t\n"), e = a.find_last_not_of(" \t\n");
		out.push_back(b == std::string::npos ? std::string() : a.substr(b, e - b + 1));
	}
	return out;
}
} // namespace nebuladrift

TEST_CASE("Realistic clouds: the blue-noise dither tile is one permutation, identical in GL and MSL")
{
	// skyBlueDither replaces skyIgn as the ray-start jitter of the Realistic march (the diagonal hatching).
	// The 16x16 void-and-cluster table is pasted into both dialects; a one-sided edit would give one backend
	// another dither. Every entry must be a distinct rank (k + 0.5) / 256, so the tile is a permutation.
	using namespace nebuladrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("sky shader sources not found - dither table comparison skipped");
		return;
	}
	const std::string glFile  = readFile(root / "src" / "HE_Rendering" / "include" /
	                                     "HorizonRendering" / "SkyShaderSource.h");
	const std::string mtlFile = readFile(root / "src" / "HE_Rendering" / "src" /
	                                     "Backends" / "Metal" / "MetalRenderer.mm");
	const auto table = [](const std::string& src, const std::string& open, const std::string& close)
	{
		std::vector<double> v;
		const size_t a = src.find(open);
		if (a == std::string::npos) return v;
		const size_t b = src.find(close, a);
		if (b == std::string::npos) return v;
		std::stringstream ss(src.substr(a + open.size(), b - a - open.size()));
		for (std::string tok; std::getline(ss, tok, ',');)
			if (tok.find_first_of("0123456789") != std::string::npos) v.push_back(std::atof(tok.c_str()));
		return v;
	};
	const std::vector<double> gl  = table(glFile,  "kSkyBlue16[256] = float[256](", ");");
	const std::vector<double> mtl = table(mtlFile, "kSkyBlue16[256] = {", "};");
	REQUIRE(gl.size() == 256);
	REQUIRE(mtl.size() == 256);
	CHECK(gl == mtl);
	std::vector<int> rank;
	for (double x : gl) rank.push_back(static_cast<int>(std::lround(x * 256.0 - 0.5)));
	std::sort(rank.begin(), rank.end());
	for (int k = 0; k < 256; ++k) CHECK(rank[k] == k);
	// The Realistic march uses it, the classic march and the aurora keep the structured one.
	CHECK(glFile.find("float jitter = skyBlueDither(gl_FragCoord.xy);") != std::string::npos);
	CHECK(mtlFile.find("float jitter = skyBlueDither(fragCoord);") != std::string::npos);
}

TEST_CASE("Realistic clouds: the quality constants of the march (weather-map cadence, sun-march skip) are the same numbers in GL and MSL")
{
	// The Realistic march evaluates the weather map on every qColEvery-th step (Low / Medium / High). The two dialects spell the quality test differently; the numbers must match, and High stays exact.
	using namespace nebuladrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("sky shader sources not found - march constants comparison skipped");
		return;
	}
	const std::string glFile  = readFile(root / "src" / "HE_Rendering" / "include" /
	                                     "HorizonRendering" / "SkyShaderSource.h");
	const std::string mtlFile = readFile(root / "src" / "HE_Rendering" / "src" /
	                                     "Backends" / "Metal" / "MetalRenderer.mm");
	const auto numbers = [](const std::string& src, const std::string& type, const std::string& name)
	{
		std::vector<double> v;
		const size_t a = src.find(type + " " + name + " = ");
		if (a == std::string::npos) return v;
		const std::string line = src.substr(a, src.find(';', a) - a);
		for (size_t i = line.find('?'); i != std::string::npos && i < line.size(); ++i)
			if (line[i] == '?' || line[i] == ':')
			{
				const size_t j = line.find_first_not_of(" (", i + 1);
				if (j == std::string::npos || !std::isdigit(static_cast<unsigned char>(line[j]))) continue;
				char* endp = nullptr;
				const double d = std::strtod(line.c_str() + j, &endp);
				if (*endp == ' ' || *endp == ')' || *endp == '\0') v.push_back(d);
			}
		return v;
	};
	const std::vector<double> gl = numbers(glFile, "int", "qColEvery"), mtl = numbers(mtlFile, "int", "qColEvery");
	REQUIRE(gl.size() == 3);
	CHECK(gl == mtl);
	CHECK(gl.back() == 1.0);                        // High stays exact: every step, no interpolation
	// The opacity under which a step skips the sun march: 0 for High (never), the same threshold in both dialects.
	const std::vector<double> sGl = numbers(glFile, "float", "qSkipA"), sMtl = numbers(mtlFile, "float", "qSkipA");
	REQUIRE(sGl.size() == 2);
	CHECK(sGl == sMtl);
	CHECK(sGl.front() == 0.0);
	// The adaptive march: the fine step as a fraction of the coarse one (Low / Medium / High), and the distance and the
	// opacity limits of the fine mode. Same numbers in both dialects; the fine step only ever gets finer with quality.
	const std::vector<double> fGl = numbers(glFile, "float", "qFineF"), fMtl = numbers(mtlFile, "float", "qFineF");
	REQUIRE(fGl.size() == 3);
	CHECK(fGl == fMtl);
	CHECK(fGl[0] > fGl[1]);
	CHECK(fGl[1] > fGl[2]);
	for (const std::string* src : { &glFile, &mtlFile })
	{
		CHECK(src->find("float tFineMax = maxDist * 0.12;") != std::string::npos);
		CHECK(src->find("if (!fine && dens > 0.01 && t < tFineMax && T > 0.4)") != std::string::npos);
		CHECK(src->find("bool fineNext = fine && emptyRun < 2 && T > 0.4;") != std::string::npos);
	}
}

TEST_CASE("Realistic clouds: the cloud-type table (cell size, tower profile) is the same numbers in GL and MSL")
{
	using namespace nebuladrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("sky shader sources not found - cloud type table comparison skipped");
		return;
	}
	const std::string glFile  = readFile(root / "src" / "HE_Rendering" / "include" /
	                                     "HorizonRendering" / "SkyShaderSource.h");
	const std::string mtlFile = readFile(root / "src" / "HE_Rendering" / "src" /
	                                     "Backends" / "Metal" / "MetalRenderer.mm");
	// Every "return vecN(a, b, c, d);" of cloudShapeParams, as one flat list of numbers.
	const auto table = [](const std::string& src, const std::string& head, const std::string& ctor)
	{
		std::vector<double> v;
		const size_t a = src.find(head);
		if (a == std::string::npos) return v;
		const size_t end = src.find("\n}\n", a);
		for (size_t i = src.find(ctor + "(", a); i != std::string::npos && i < end; i = src.find(ctor + "(", i + 1))
		{
			const size_t close = src.find(')', i);
			std::string args = src.substr(i + ctor.size() + 1, close - i - ctor.size() - 1);
			for (char& c : args) if (c == ',') c = ' ';
			const char* p = args.c_str();
			char* endp = nullptr;
			for (double d = std::strtod(p, &endp); endp != p; d = std::strtod(p, &endp)) { v.push_back(d); p = endp; }
		}
		return v;
	};
	const std::vector<double> gl  = table(glFile,  "vec4 cloudShapeParams()", "vec4");
	const std::vector<double> mtl = table(mtlFile, "float4 cloudShapeParams(float4 drift)", "float4");
	REQUIRE(gl.size() == 5 * 4);                    // types 1..4 and the default: four numbers each
	CHECK(gl == mtl);
	// The default type multiplies by one and caps nothing: the picture before cloud types existed.
	CHECK(gl[16] == 1.0);
	CHECK(gl[18] == 1.0);
}

TEST_CASE("Nebula: Metal's kSkyMSL copy matches the GL sky shader after normalisation")
{
	// Nebula parity analysis 01.10.2026, point 3 (PR review A13). D3D11, D3D12 and
	// Vulkan cross-compile GL's SkyShaderSource.h; Metal's kSkyMSL is the one
	// hand-kept copy. A one-sided nebula edit builds fine on every backend and
	// only shows as a different sky on one of them. So: cut nebula() and every
	// helper it reaches out of both sources, strip what the dialects may spell
	// differently, and require the rest to be identical — every constant, every
	// branch, every operator.
	using namespace nebuladrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("sky shader sources not found - nebula drift comparison skipped");
		return;
	}
	const std::string glFile  = readFile(root / "src" / "HE_Rendering" / "include" /
	                                     "HorizonRendering" / "SkyShaderSource.h");
	const std::string mtlFile = readFile(root / "src" / "HE_Rendering" / "src" /
	                                     "Backends" / "Metal" / "MetalRenderer.mm");
	// The shader text only: kSkyFS with the //#SKYFUNC# block it splices in, and kSkyMSL.
	const std::string gl = stripLineComments(
		rawBlock(glFile, "kSkyFS = R\"GLSL(", ")GLSL\"") +
		rawBlock(glFile, "kSkyFuncGLSL = R\"GLSL(", ")GLSL\""));
	const std::string mtl     = stripLineComments(rawBlock(mtlFile, "kSkyMSL = R\"MSL(", ")MSL\""));
	const std::string prelude = rawBlock(glFile, "kSkyVulkanPrelude = R\"GLSL(", ")GLSL\"");
	REQUIRE(!gl.empty());
	REQUIRE(!mtl.empty());
	REQUIRE(!prelude.empty());

	// What to compare comes from the code, not from a list kept beside it: nebula()
	// and celestialDir() (which makes its cdir argument), plus everything they call.
	// A helper only one side calls, or inlines, shows up as different sets.
	const std::vector<std::string> fns = callClosure(gl, { "nebula", "celestialDir" });
	CHECK(fns == callClosure(mtl, { "nebula", "celestialDir" }));
	for (const char* known : { "nebIso", "starFbm3", "starNoise3", "worleyNoise3", "mwRift" })
		CHECK_MESSAGE(std::find(fns.begin(), fns.end(), known) != fns.end(),
		              known, " is no longer reached from nebula() - is the call scan broken?");

	for (const std::string& name : fns)
	{
		CAPTURE(name);
		const ShaderFunction g = findFunction(gl, name);
		const ShaderFunction m = findFunction(mtl, name);
		REQUIRE(g.definitions == 1);
		REQUIRE(m.definitions == 1);
		const std::string diff = firstDifference(normaliseGL(g.body), normaliseMetal(m.body));
		CHECK_MESSAGE(diff.empty(), name, "() drifted between GL and Metal ", diff);

		// Signatures: Metal threads the noise volume through every helper, and
		// nebula() additionally takes as parameters what GL reads as uniforms.
		const std::string gp = canonicalise(g.params);
		const std::string mp = replaceAll(canonicalise(m.params),
		                                  ", texture3d<float> noiseTex, sampler noiseSamp", "");
		if (name == "nebula")
			CHECK(mp.rfind(gp + ",", 0) == 0);
		else
			CHECK(gp == mp);
	}

	// The body diff equates uNebulaSeed with Metal's nebulaSeed, but cannot see
	// whether both read the same SkyFrameParams slot. Vulkan/D3D get theirs from
	// the prelude's #defines, Metal from its call site: the two must agree.
	const ShaderFunction mNeb = findFunction(mtl, "nebula");
	std::vector<std::string> mParams;
	for (const std::string& p : splitArgs(mNeb.params))
		mParams.push_back(p.substr(p.find_last_of(" &") + 1));
	auto callArgs = [](const std::string& src) {
		static const std::regex kCallSite(R"((?:col|celestial) \+= nebula\(([^;]*)\);)");
		std::vector<std::vector<std::string>> calls;
		for (auto it = std::sregex_iterator(src.begin(), src.end(), kCallSite); it != std::sregex_iterator(); ++it)
			calls.push_back(splitArgs((*it)[1].str()));
		return calls;
	};
	const auto glCalls  = callArgs(gl);
	const auto mtlCalls = callArgs(mtl);
	REQUIRE(glCalls.size() == 1);
	REQUIRE(mtlCalls.size() == 1);
	REQUIRE(mtlCalls[0].size() == mParams.size());
	std::map<std::string, std::string> slotOf;   // uniform -> SkyFrameParams field
	static const std::regex kDefine(R"(#define\s+(u[A-Za-z0-9_]+)\s+heSky\.([A-Za-z0-9_.]+))");
	for (auto it = std::sregex_iterator(prelude.begin(), prelude.end(), kDefine); it != std::sregex_iterator(); ++it)
		slotOf[(*it)[1].str()] = (*it)[2].str();
	int slotsChecked = 0;
	for (size_t i = 0; i < mParams.size(); ++i)
	{
		std::string uniform = i < glCalls[0].size() ? glCalls[0][i] : std::string();
		for (const auto& [u, param] : uniformToParam())
			if (param == mParams[i]) uniform = u;
		const auto slot = slotOf.find(uniform);
		if (slot == slotOf.end()) continue;   // dir, cdir, the noise volume
		CHECK_MESSAGE(mtlCalls[0][i] == "p." + slot->second, "nebula() parameter ", mParams[i],
		              ": Metal passes ", mtlCalls[0][i], ", GL's ", uniform, " is heSky.", slot->second);
		++slotsChecked;
	}
	// sunDir, intensity, colours 1-3, seed, quality, coverage.
	CHECK(slotsChecked == 8);

	// Negative controls: the normalisation must not be so forgiving that it
	// equates real edits — a changed constant, or two swapped settings.
	const ShaderFunction gNeb = findFunction(gl, "nebula");
	REQUIRE(normaliseGL(gNeb.body).size() > 5000);
	CHECK(!firstDifference(normaliseGL(gNeb.body),
	                       normaliseMetal(replaceAll(mNeb.body, "2.05 * intensity", "2.06 * intensity"))).empty());
	CHECK(!firstDifference(normaliseGL(std::regex_replace(gNeb.body, std::regex(R"(\buNebulaSeed\b)"), "uNebulaHiFi")),
	                       normaliseMetal(mNeb.body)).empty());
}

TEST_CASE("D3D12 main swapchain follows the window size (Thema 112)")
{
	// The D3D12 swapchain, its RTVs and the swapchain-path scene depth were
	// created once at Initialize and never resized: after a window resize DXGI
	// stretched the start-size image over the new client area, while ImGui laid
	// itself out for the new DisplaySize. Nothing fails to build and there is no
	// GPU under ctest, so this pins the wiring in the source:
	//  - ResizeBuffers exists and gets the SAME flags the swapchain was created
	//    with (ALLOW_TEARING on capable machines; 0 there is INVALID_CALL),
	//  - Render() checks the size before it waits on / resets this frame slot,
	//  - after ResizeBuffers the back buffers and RTVs are re-fetched and the
	//    scene depth follows.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("D3D12 renderer source not found - swapchain resize pin skipped");
		return;
	}
	const std::string src = stripLineComments(readFile(root / "src" / "HE_Rendering" / "src" /
	                                                   "Backends" / "D3D12" / "D3D12Renderer.cpp"));
	REQUIRE(!src.empty());
	auto count = [&](const char* pattern) {
		const std::regex re(pattern);
		return std::distance(std::sregex_iterator(src.begin(), src.end(), re), std::sregex_iterator());
	};
	CHECK(count(R"(scd\.Flags\s*=\s*m_impl->swapchainFlags;)") == 1);
	CHECK(count(R"(->ResizeBuffers\(\s*k_frameCount\s*,[^;]*swapchainFlags\s*\))") == 1);

	// The resize routine: flush, drop the buffers, resize, re-fetch + re-view, depth.
	const size_t fn = src.find("bool resizeSwapchainIfNeeded()");
	REQUIRE(fn != std::string::npos);
	const size_t fnEnd = src.find("\n    }\n", fn);
	REQUIRE(fnEnd != std::string::npos);
	const std::string body = src.substr(fn, fnEnd - fn);
	const size_t wait   = body.find("waitForAllFrames()");
	const size_t drop   = body.find("renderTargets[i].Reset()");
	const size_t resize = body.find("ResizeBuffers(");
	const size_t get    = body.find("GetBuffer(");
	const size_t rtv    = body.find("CreateRenderTargetView(");
	const size_t depth  = body.find("createSceneDepth(");
	const size_t index  = body.find("GetCurrentBackBufferIndex()");
	for (size_t at : { wait, drop, resize, get, rtv, depth, index })
		REQUIRE(at != std::string::npos);
	CHECK(wait < drop);
	CHECK(drop < resize);
	CHECK(resize < get);
	CHECK(get < rtv);
	CHECK(resize < depth);
	CHECK(resize < index);

	// Render() resizes before it touches this frame slot.
	const size_t render = src.find("void D3D12Renderer::Render()");
	REQUIRE(render != std::string::npos);
	const size_t call = src.find("p.resizeSwapchainIfNeeded()", render);
	const size_t slot = src.find("p.waitForFrame(p.frameIndex)", render);
	REQUIRE(call != std::string::npos);
	REQUIRE(slot != std::string::npos);
	CHECK(call < slot);
}

TEST_CASE("Vulkan extracts with this frame's sun: one setDayNight at the frame's top (Thema 131, 146)")
{
	// The cascades (EncodeShadowMap), the decal depth pre-pass, GI and SSAO
	// each extract the scene on their own, ahead of DrawScene() — and only
	// DrawScene() pushed the day-night state into the extractor. They fit and
	// traced against the PREVIOUS frame's sun while the scene pass shaded with
	// the current one: a one-frame lag of the GI shadow edge (Thema 131) and,
	// with GI off, of the CSM cascades (Thema 146). The state is now pushed
	// once at the top of the two places that record a frame — Render() and
	// RenderSceneImage() — before the first extraction, and nowhere else.
	// Metal pushes setDayNight before every GI extraction; D3D11/D3D12/GL
	// extract once per frame after it. No GPU under ctest, so this pins the
	// order in the source.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("Vulkan renderer source not found - day-night pin skipped");
		return;
	}
	const std::string src = stripLineComments(readFile(root / "src" / "HE_Rendering" / "src" /
	                                                   "Backends" / "Vulkan" / "VulkanRenderer.cpp"));
	REQUIRE(!src.empty());
	auto bodyOf = [&](const char* signature) {
		const size_t fn = src.find(signature);
		REQUIRE(fn != std::string::npos);
		const size_t fnEnd = src.find("\n}\n", fn);
		REQUIRE(fnEnd != std::string::npos);
		return src.substr(fn, fnEnd - fn);
	};
	// The same environment at both (the whole settings struct since the seasons, Thema 330: it
	// carries the sun arc's tilt too), so every pass agrees on the sun.
	const std::regex dayNight(R"(m_extractor\.setDayNight\(\s*m_environment\s*\))");

	// Render(): before the viewport frame and before the swapchain branch's
	// own cascades, decal depth and scene.
	{
		const std::string body = bodyOf("void VulkanRenderer::Render()");
		std::smatch m;
		REQUIRE(std::regex_search(body, m, dayNight));
		const size_t at = static_cast<size_t>(m.position(0));
		for (const char* pass : { "DrawViewportFrame(", "EncodeShadowMap(", "EncodeDecalDepth(", "DrawScene(" })
		{
			const size_t p = body.find(pass);
			REQUIRE_MESSAGE(p != std::string::npos, pass);
			CHECK_MESSAGE(at < p, pass);
		}
	}
	// RenderSceneImage(): records DrawViewportFrame on its own.
	{
		const std::string body = bodyOf("bool VulkanRenderer::RenderSceneImage(");
		std::smatch m;
		REQUIRE(std::regex_search(body, m, dayNight));
		const size_t p = body.find("DrawViewportFrame(");
		REQUIRE(p != std::string::npos);
		CHECK(static_cast<size_t>(m.position(0)) < p);
	}
	// Nowhere else: no pass in between re-pushes it (with other fields, say),
	// so the frame's sun has one source. Exactly the two calls above.
	size_t calls = 0;
	for (size_t at = src.find("m_extractor.setDayNight("); at != std::string::npos;
	     at = src.find("m_extractor.setDayNight(", at + 1))
		++calls;
	CHECK(calls == 2);
}

TEST_CASE("Vulkan and Metal record a frame inside one extractor FrameScope (Thema 162)")
{
	// Vulkan extracted on its own in five places per frame (cascades, decal depth pre-pass, GI,
	// SSAO, the scene) and, unlike Metal, never opened a RenderExtractor::FrameScope: every one of
	// them was a FULL walk of the registry, ~26 ms each at 50k entities
	// (docs/render-extractor-shadow-pass-plan.md 2.2). Inside the scope the first extract walks and
	// the others answer from its copy. The scope has to be open before the first pass of each of
	// the two places that record a frame, and it must not be opened a third time inside: a nested
	// scope's endFrame() would close the outer one and the rest of the frame would walk again.
	// No GPU under ctest, so this pins the order in the source.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - extractor FrameScope pin skipped");
		return;
	}
	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";
	const auto bodyOf = [](const std::string& src, const char* signature) {
		const size_t fn = src.find(signature);
		REQUIRE_MESSAGE(fn != std::string::npos, signature);
		const size_t fnEnd = src.find("\n}\n", fn);
		REQUIRE_MESSAGE(fnEnd != std::string::npos, signature);
		return src.substr(fn, fnEnd - fn);
	};
	const auto count = [](const std::string& hay, const char* needle) {
		size_t n = 0;
		for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
		return n;
	};
	const char* kScope = "RenderExtractor::FrameScope";

	const std::string vk = stripLineComments(readFile(be / "Vulkan" / "VulkanRenderer.cpp"));
	REQUIRE(!vk.empty());
	// Render(): before the viewport frame and before the swapchain branch's own cascades,
	// decal depth and scene.
	{
		const std::string body = bodyOf(vk, "void VulkanRenderer::Render()");
		const size_t scope = body.find(kScope);
		REQUIRE_MESSAGE(scope != std::string::npos, "VulkanRenderer::Render opens no extractor FrameScope");
		for (const char* pass : { "DrawViewportFrame(", "EncodeShadowMap(", "EncodeDecalDepth(", "DrawScene(" })
		{
			const size_t p = body.find(pass);
			REQUIRE_MESSAGE(p != std::string::npos, pass);
			CHECK_MESSAGE(scope < p, pass);
		}
	}
	// RenderSceneImage(): records DrawViewportFrame on its own.
	{
		const std::string body = bodyOf(vk, "bool VulkanRenderer::RenderSceneImage(");
		const size_t scope = body.find(kScope);
		REQUIRE_MESSAGE(scope != std::string::npos, "VulkanRenderer::RenderSceneImage opens no extractor FrameScope");
		const size_t p = body.find("DrawViewportFrame(");
		REQUIRE(p != std::string::npos);
		CHECK(scope < p);
	}
	// Exactly those two: the viewport frame they share must not open one of its own.
	CHECK(count(vk, kScope) == 2);

	// Metal keeps the scope it has had since Thema 153, ahead of its first pass.
	{
		const std::string mtl = stripLineComments(readFile(be / "Metal" / "MetalRenderer.mm"));
		REQUIRE(!mtl.empty());
		const std::string body = bodyOf(mtl, "void MetalRenderer::EncodeFrame(");
		const size_t scope = body.find(kScope);
		REQUIRE(scope != std::string::npos);
		const size_t p = body.find("EncodeShadowMap(");
		REQUIRE(p != std::string::npos);
		CHECK(scope < p);
		CHECK(count(mtl, kScope) == 1);
	}
}

TEST_CASE("The frame is walked before the shadow pass, through the function the pass itself calls (Thema 162, Schritt 4)")
{
	// The shadow pass used to be the first extract of a Metal or Vulkan frame, so it paid the one
	// full walk and the profiler booked the biggest cost of the frame under it. The walk is now the
	// frame's: one call just before the pass (MetalRenderer::ExtractFrame, VulkanRenderer::extractFrame),
	// and the pass's own extract() is the key check that m_renderWorld holds that walk at the pass's
	// aspect. That only stays a key check while both calls push the same inputs: a setter that differs
	// (the shadow settings, the content manager, the day-night state) makes the pass a SECOND full walk,
	// which no image test, no unit test of the extractor and no lavapipe job can see. So both calls go
	// through one function, and the pass pushes and extracts nothing by itself. D3D11, D3D12 and
	// OpenGL extract once per frame in DrawScene and run their shadow pass off that result.
	// No GPU under ctest, so this pins the source.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - frame-walk pin skipped");
		return;
	}
	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";
	const auto bodyOf = [](const std::string& src, const char* signature) {
		const size_t fn = src.find(signature);
		REQUIRE_MESSAGE(fn != std::string::npos, signature);
		const size_t fnEnd = src.find("\n}\n", fn);
		REQUIRE_MESSAGE(fnEnd != std::string::npos, signature);
		return src.substr(fn, fnEnd - fn);
	};
	const auto count = [](const std::string& hay, const char* needle) {
		size_t n = 0;
		for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
		return n;
	};
	// What the shadow pass must not do itself: every one of these goes through the helper.
	const auto passPushesNothing = [&](const std::string& pass, const char* helper, const char* what) {
		CHECK_MESSAGE(pass.find(helper) != std::string::npos, std::string(what), " does not call ", std::string(helper));
		for (const char* own : { "m_extractor.extract(", "m_extractor.setDayNight(",
		                         "m_extractor.setContentManager(", "m_extractor.setShadowSettings(" })
			CHECK_MESSAGE(pass.find(own) == std::string::npos, std::string(what), " calls ", std::string(own), " on its own");
	};

	// Metal: the walk sits in EncodeFrame, after the FrameScope and before the pass; the helper pushes
	// this frame's sun and the content manager and then walks.
	{
		const std::string mtl = stripLineComments(readFile(be / "Metal" / "MetalRenderer.mm"));
		REQUIRE(!mtl.empty());
		const std::string frame = bodyOf(mtl, "void MetalRenderer::EncodeFrame(");
		const size_t scope = frame.find("RenderExtractor::FrameScope");
		const size_t walk  = frame.find("ExtractFrame(");
		const size_t bound = frame.find("RefineObjectBounds();");
		const size_t pass  = frame.find("EncodeShadowMap(");
		REQUIRE(scope != std::string::npos);
		REQUIRE_MESSAGE(walk != std::string::npos, "MetalRenderer::EncodeFrame takes no frame walk");
		REQUIRE_MESSAGE(bound != std::string::npos, "MetalRenderer::EncodeFrame refines no bounds before its first pass");
		REQUIRE(pass != std::string::npos);
		CHECK(scope < walk);
		CHECK_MESSAGE(walk < pass, "the frame's walk comes after the shadow pass");
		CHECK_MESSAGE(walk < bound, "the bounds are refined before the walk exists");
		CHECK_MESSAGE(bound < pass, "the bounds are refined after the shadow pass");
		CHECK(count(frame, "ExtractFrame(") == 1);

		const std::string helper = bodyOf(mtl, "void MetalRenderer::ExtractFrame(");
		const size_t sun = helper.find("m_extractor.setDayNight(");
		const size_t cm  = helper.find("m_extractor.setContentManager(");
		const size_t ex  = helper.find("m_extractor.extract(");
		REQUIRE(sun != std::string::npos);
		REQUIRE(cm != std::string::npos);
		REQUIRE(ex != std::string::npos);
		CHECK(sun < cm);
		CHECK(cm < ex);

		passPushesNothing(bodyOf(mtl, "void MetalRenderer::EncodeShadowMap("), "ExtractFrame(",
		                  "MetalRenderer::EncodeShadowMap");
	}

	// Vulkan: the same at the two places that record a frame (Render() without a viewport,
	// DrawViewportFrame). The sun is pushed once at the top of Render()/RenderSceneImage() (the
	// pin above), so the helper pushes the shadow settings and the content manager only.
	{
		const std::string vk = stripLineComments(readFile(be / "Vulkan" / "VulkanRenderer.cpp"));
		REQUIRE(!vk.empty());
		for (const char* sig : { "void VulkanRenderer::Render()", "void VulkanRenderer::DrawViewportFrame(" })
		{
			const std::string body = bodyOf(vk, sig);
			const size_t walk  = body.find("extractFrame(");
			const size_t bound = body.find("refineObjectBounds();");
			const size_t pass  = body.find("EncodeShadowMap(");
			REQUIRE_MESSAGE(walk != std::string::npos, std::string(sig), " takes no frame walk");
			REQUIRE_MESSAGE(bound != std::string::npos, std::string(sig), " refines no bounds before its first pass");
			REQUIRE_MESSAGE(pass != std::string::npos, std::string(sig));
			CHECK_MESSAGE(walk < pass, std::string(sig), " walks after the shadow pass");
			CHECK_MESSAGE(walk < bound, std::string(sig), " refines the bounds before the walk exists");
			CHECK_MESSAGE(bound < pass, std::string(sig), " refines the bounds after the shadow pass");
			CHECK_MESSAGE(count(body, "extractFrame(") == 1, std::string(sig));
		}
		const std::string helper = bodyOf(vk, "void VulkanRenderer::extractFrame(");
		const size_t shadow = helper.find("m_extractor.setShadowSettings(");
		const size_t cm     = helper.find("m_extractor.setContentManager(");
		const size_t ex     = helper.find("m_extractor.extract(");
		REQUIRE(shadow != std::string::npos);
		REQUIRE(cm != std::string::npos);
		REQUIRE(ex != std::string::npos);
		CHECK(shadow < cm);
		CHECK(cm < ex);
		CHECK_MESSAGE(helper.find("setDayNight(") == std::string::npos,
		              "the sun has one source in Vulkan: the top of Render()/RenderSceneImage()");

		passPushesNothing(bodyOf(vk, "void VulkanRenderer::EncodeShadowMap("), "extractFrame(",
		                  "VulkanRenderer::EncodeShadowMap");
	}

	// D3D11, D3D12, OpenGL: exactly one walk site per frame (OpenGL's previewExtractor is another
	// extractor, for thumbnails), so their shadow pass has none of its own.
	for (const char* file : { "D3D11/D3D11Renderer.cpp", "D3D12/D3D12Renderer.cpp", "OpenGL/OpenGLRenderer.cpp" })
	{
		const std::string src = stripLineComments(readFile(be / file));
		REQUIRE_MESSAGE(!src.empty(), std::string(file));
		CHECK_MESSAGE(count(src, "m_extractor.extract(") == 1, std::string(file), " extracts more than once per frame");
	}
}

TEST_CASE("GI instances get their material colour before the acceleration update (Thema 154)")
{
	// The extractor leaves RenderObject::baseColor white; resolveWorldMaterialScalars
	// fills it. Vulkan's runGi() extracts on its own and called updateGiAccel()
	// without the resolve, so every GI instance bounced white and a red floor
	// gave the same probe field as a grey one (colour bleed exactly 0).
	// D3D11/D3D12 resolve right before their updateGiAccel. No GPU under ctest,
	// so this pins the order in the source: extract -> resolve -> updateGiAccel.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - GI material-resolve pin skipped");
		return;
	}
	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";

	const std::string vk = stripLineComments(readFile(be / "Vulkan" / "VulkanRenderer.cpp"));
	REQUIRE(!vk.empty());
	const size_t fn = vk.find("void VulkanRenderer::runGi(");
	REQUIRE(fn != std::string::npos);
	const size_t fnEnd = vk.find("\n}\n", fn);
	REQUIRE(fnEnd != std::string::npos);
	const std::string body = vk.substr(fn, fnEnd - fn);
	const size_t extract = body.find("m_extractor.extract(");
	const size_t resolve = body.find("HE::resolveWorldMaterialScalars(m_renderWorld, m_contentManager);");
	const size_t accel   = body.find("updateGiAccel();");
	REQUIRE(extract != std::string::npos);
	REQUIRE(accel != std::string::npos);
	REQUIRE_MESSAGE(resolve != std::string::npos,
	                "VulkanRenderer::runGi no longer resolves material scalars - GI instances bounce white");
	CHECK(extract < resolve);
	CHECK(resolve < accel);

	for (const char* file : { "D3D11/D3D11Renderer.cpp", "D3D12/D3D12Renderer.cpp" })
	{
		const std::string src = stripLineComments(readFile(be / file));
		REQUIRE(!src.empty());
		const size_t r = src.find("HE::resolveWorldMaterialScalars(p.m_renderWorld, m_contentManager);");
		const size_t a = src.find("p.updateGiAccel(m_contentManager, p.m_renderWorld");
		REQUIRE_MESSAGE(r != std::string::npos, std::string(file));
		REQUIRE_MESSAGE(a != std::string::npos, std::string(file));
		CHECK_MESSAGE(r < a, std::string(file), " updates the GI instances before resolving their material colour");
	}
}

TEST_CASE("D3D11 main swapchain follows the window size (Thema 128)")
{
	// Same bug as Thema 112 on D3D11: the back buffer, its RTV and the
	// swapchain-path depth were created once at Initialize, so after a resize
	// DXGI stretched the start-size image (ImGui shrunk into a corner). No GPU
	// under ctest, so this pins the wiring in the source:
	//  - ResizeBuffers exists and gets the creation flags (scd.Flags is never
	//    set, so 0),
	//  - before it, every back-buffer reference goes: unbind from the immediate
	//    context, drop the RTV, flush (D3D11 destroys views lazily),
	//  - after it, the RTV is re-made and the scene depth follows,
	//  - Render() checks the size before anything touches the swapchain RTV.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("D3D11 renderer source not found - swapchain resize pin skipped");
		return;
	}
	const std::string src = stripLineComments(readFile(root / "src" / "HE_Rendering" / "src" /
	                                                   "Backends" / "D3D11" / "D3D11Renderer.cpp"));
	REQUIRE(!src.empty());
	auto count = [&](const char* pattern) {
		const std::regex re(pattern);
		return std::distance(std::sregex_iterator(src.begin(), src.end(), re), std::sregex_iterator());
	};
	CHECK(count(R"(scd\.Flags\s*=)") == 0);
	CHECK(count(R"(->ResizeBuffers\([^;]*DXGI_FORMAT_UNKNOWN\s*,\s*0\s*\))") == 1);
	CHECK(count(R"(m_impl->hwnd\s*=\s*hwnd;)") == 1);

	const size_t fn = src.find("bool resizeSwapchainIfNeeded()");
	REQUIRE(fn != std::string::npos);
	const size_t fnEnd = src.find("\n    }\n", fn);
	REQUIRE(fnEnd != std::string::npos);
	const std::string body = src.substr(fn, fnEnd - fn);
	const size_t client = body.find("GetClientRect(hwnd");
	const size_t unbind = body.find("OMSetRenderTargets(0, nullptr, nullptr)");
	const size_t drop   = body.find("rtv.Reset()");
	const size_t flush  = body.find("Flush()");
	const size_t resize = body.find("ResizeBuffers(");
	const size_t rtv    = body.find("createRTV()");
	const size_t depth  = body.find("createDepth(");
	const size_t size   = body.find("width = w");
	for (size_t at : { client, unbind, drop, flush, resize, rtv, depth, size })
		REQUIRE(at != std::string::npos);
	CHECK(client < unbind);
	CHECK(unbind < resize);
	CHECK(drop < flush);
	CHECK(flush < resize);
	CHECK(resize < rtv);
	CHECK(resize < depth);
	CHECK(resize < size);

	// Render() resizes before it binds or clears the swapchain RTV.
	const size_t render = src.find("void D3D11Renderer::Render()");
	REQUIRE(render != std::string::npos);
	const size_t call  = src.find("p.resizeSwapchainIfNeeded()", render);
	const size_t useRt = src.find("p.rtv", render);
	REQUIRE(call != std::string::npos);
	REQUIRE(useRt != std::string::npos);
	CHECK(call < useRt);
	CHECK(call < src.find("DrawViewportFrame()", render));

	// The viewport target the editor's ImGui frame already handed out as a raw
	// SRV pointer must outlive this frame's overlay: createViewportRT retires
	// it instead of releasing it, and only the NEXT Render() drops it (before
	// it can rebuild — and retire — again). Released in place it was a
	// use-after-free that crashed the NVIDIA driver thread on random resizes.
	const size_t vfn = src.find("void createViewportRT(uint32_t w, uint32_t h)");
	REQUIRE(vfn != std::string::npos);
	const size_t retire = src.find("retiredViewportSRVs.push_back(std::move(viewportSRV))", vfn);
	const size_t reset  = src.find("viewportSRV.Reset()", vfn);
	REQUIRE(retire != std::string::npos);
	REQUIRE(reset != std::string::npos);
	CHECK(retire < reset);
	const size_t clear   = src.find("p.retiredViewportSRVs.clear()", render);
	const size_t rebuild = src.find("p.createViewportRT(", render);
	REQUIRE(clear != std::string::npos);
	REQUIRE(rebuild != std::string::npos);
	CHECK(clear < rebuild);
	CHECK(clear < src.find("m_overlayCallback(nullptr)", render));
}

// ─── OcclusionCuller ──────────────────────────────────────────────────────────
// The rules the culler must honour, each as a scene: a wall in front of the
// camera and something behind it. "Kept" is the conservative answer, so every
// case where the occluder is not trustworthy expects nothing culled.
namespace
{
	struct OcclusionScene
	{
		ContentManager cm;
		RenderWorld    rw;

		OcclusionScene()
		{
			// Eye at the origin looking down -Z, 60° vertical fov, 16:9.
			rw.camera.position   = glm::vec3(0.0f);
			rw.camera.view       = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			rw.camera.projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
		}

		// Axis-aligned box mesh, 12 triangles, loose (stride-3) layout unless
		// `cooked` asks for the packed interleaved (stride-8) one.
		HE::UUID box(const char* name, glm::vec3 half, bool cooked = false,
		             std::vector<MeshSection> sections = {})
		{
			StaticMeshAsset m; m.type = HE::AssetType::StaticMesh; m.name = name;
			const glm::vec3 c[8] = {
				{ -half.x, -half.y, -half.z }, {  half.x, -half.y, -half.z },
				{  half.x,  half.y, -half.z }, { -half.x,  half.y, -half.z },
				{ -half.x, -half.y,  half.z }, {  half.x, -half.y,  half.z },
				{  half.x,  half.y,  half.z }, { -half.x,  half.y,  half.z } };
			for (const glm::vec3& p : c)
			{
				if (cooked)
					m.interleaved.insert(m.interleaved.end(), { p.x, p.y, p.z, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f });
				else
					m.vertices.insert(m.vertices.end(), { p.x, p.y, p.z });
			}
			m.indices = { 0,1,2, 0,2,3,  4,6,5, 4,7,6,  0,4,5, 0,5,1,
			              3,2,6, 3,6,7,  1,5,6, 1,6,2,  0,3,7, 0,7,4 };
			if (cooked) { m.cooked = true; m.vertexCount = 8; }
			m.boundsMin[0] = -half.x; m.boundsMin[1] = -half.y; m.boundsMin[2] = -half.z;
			m.boundsMax[0] =  half.x; m.boundsMax[1] =  half.y; m.boundsMax[2] =  half.z;
			m.sections = std::move(sections);
			return cm.registerStaticMesh(std::move(m));
		}

		HE::UUID material(float opacity = 1.0f, uint8_t blendMode = 0, const char* wpo = "")
		{
			MaterialAsset ma; ma.type = HE::AssetType::Material; ma.name = "m";
			ma.opacity = opacity; ma.blendMode = blendMode; ma.customShaderVertGlsl = wpo;
			return cm.registerMaterial(std::move(ma));
		}

		// Adds an object at `pos` with the box's real world bounds; returns its index.
		size_t add(HE::UUID mesh, glm::vec3 pos, glm::vec3 half, HE::UUID material = {})
		{
			RenderObject o;
			o.meshAssetId     = mesh;
			o.materialAssetId = material;
			o.transform       = glm::translate(glm::mat4(1.0f), pos);
			o.worldBounds.min = pos - half;
			o.worldBounds.max = pos + half;
			rw.objects.push_back(o);
			return rw.objects.size() - 1;
		}

		std::vector<uint8_t> run(OcclusionCuller& oc, const ContentManager* which)
		{
			std::vector<uint8_t> vis;
			FrustumCuller().cull(rw, vis);
			oc.refine(rw, which, vis);
			return vis;
		}
		std::vector<uint8_t> run(OcclusionCuller& oc) { return run(oc, &cm); }
	};

	OcclusionCuller enabledCuller()
	{
		OcclusionCuller oc;
		OcclusionCuller::Settings s; s.enabled = true;
		oc.setSettings(s);
		return oc;
	}
}

TEST_CASE("OcclusionCuller: a cube behind a wall is hidden, the wall and a cube beside it stay")
{
	OcclusionScene sc;
	// The wall (8 wide, 4 high, 5 ahead) covers x/z up to 0.8 and y/z up to
	// 0.4 of a 60° / 16:9 view (edges at 1.03 and 0.58): room beside and
	// above it for the witnesses that must stay.
	const glm::vec3 wallHalf(4.0f, 2.0f, 0.1f), cubeHalf(0.5f);
	const HE::UUID wallMesh = sc.box("wall", wallHalf), cubeMesh = sc.box("cube", cubeHalf);
	const size_t wall   = sc.add(wallMesh, { 0.0f, 0.0f, -5.0f }, wallHalf);
	const size_t hidden = sc.add(cubeMesh, { 0.0f, 0.0f, -10.0f }, cubeHalf);
	const size_t beside = sc.add(cubeMesh, { 9.5f, 0.0f, -10.0f }, cubeHalf); // x/z 0.9..1.0
	const size_t before = sc.add(cubeMesh, { 0.0f, 0.0f, -3.0f },  cubeHalf);
	// Straddles the wall's top edge (y/z 0.35..0.45): partially visible = visible.
	const size_t peek   = sc.add(cubeMesh, { 0.0f, 4.0f, -10.0f }, cubeHalf);

	OcclusionCuller oc = enabledCuller();
	const auto vis = sc.run(oc);
	CHECK(vis[wall]   == 1);
	CHECK(vis[hidden] == 0);
	CHECK(vis[beside] == 1);
	CHECK(vis[before] == 1);
	CHECK(vis[peek]   == 1);
	// The wall and the near cube (4.7 % of the frame) qualify as occluders; the
	// far cubes (0.4 %) do not.
	CHECK(oc.stats().occluders == 2);
	CHECK(oc.stats().occluderTriangles == 24);
	CHECK(oc.stats().tested == 5);
	CHECK(oc.stats().culled == 1);
	CHECK(oc.width() == 256);
	CHECK(oc.height() == 144);               // 256 / (16/9)
}

// A floor under the camera has triangles that run from in front of the eye to behind it. Cut
// just before the eye they project to pixels millions of units off screen, where float no longer
// holds the plane of 1/w: the floor then claimed to be nearer than a figure standing on it.
TEST_CASE("OcclusionCuller: a floor that runs under the camera never claims to be nearer than it is")
{
	OcclusionScene sc;
	const glm::vec3 floorHalf(24.0f, 0.1f, 17.0f), figureHalf(0.4f, 0.9f, 0.3f);
	sc.add(sc.box("floor", floorHalf), glm::vec3(0.0f), floorHalf);
	const size_t figure = sc.add(sc.box("figure", figureHalf), { 0.0f, 1.0f, 0.0f }, figureHalf);

	OcclusionCuller oc = enabledCuller();
	int culled = 0, wrong = 0;
	float worst = 0.0f;
	for (int step = 0; step < 720; ++step)
	{
		// Around the figure, a little above it and looking at it, like a follow camera.
		const float a = glm::radians(static_cast<float>(step) * 0.5f);
		const glm::vec3 eye(5.0f * std::sin(a), 2.3f, 5.0f * std::cos(a));
		sc.rw.camera.position = eye;
		sc.rw.camera.view     = glm::lookAt(eye, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		culled += sc.run(oc)[figure] == 0;

		// Every written pixel against the nearest box the ray through its centre meets.
		const glm::mat4 inv = glm::inverse(sc.rw.camera.view);
		const float tanY = 1.0f / sc.rw.camera.projection[1][1], tanX = 1.0f / sc.rw.camera.projection[0][0];
		for (int y = 0; y < oc.height(); y += 3)
			for (int x = 0; x < oc.width(); x += 3)
			{
				const float d = oc.depth()[static_cast<size_t>(y) * oc.width() + x];
				if (d <= 0.0f) continue;
				const glm::vec3 dir = glm::vec3(inv * glm::vec4(((x + 0.5f) / oc.width() * 2.0f - 1.0f) * tanX,
				                                                (1.0f - (y + 0.5f) / oc.height() * 2.0f) * tanY, -1.0f, 0.0f));
				float best = 0.0f; // 1/w of the nearest solid thing on this ray (dir has view depth 1)
				for (const RenderObject& o : sc.rw.objects)
				{
					const glm::vec3 t0 = (o.worldBounds.min - eye) / dir, t1 = (o.worldBounds.max - eye) / dir;
					const glm::vec3 lo = glm::min(t0, t1), hi = glm::max(t0, t1);
					const float in = std::max({ lo.x, lo.y, lo.z }), out = std::min({ hi.x, hi.y, hi.z });
					if (in > 0.0f && in <= out * 1.0001f) best = std::max(best, 1.0f / in);
				}
				if (best > 0.0f) worst = std::max(worst, d / best);
				wrong += best > 0.0f && d > best * 1.001f;
			}
	}
	CHECK(culled == 0);
	CHECK(wrong == 0);
	CHECK(worst < 1.001f);
}

TEST_CASE("OcclusionCuller: disabled, or without a ContentManager, changes nothing")
{
	OcclusionScene sc;
	const glm::vec3 wallHalf(4.0f, 4.0f, 0.1f), cubeHalf(0.5f);
	sc.add(sc.box("wall", wallHalf), { 0.0f, 0.0f, -5.0f }, wallHalf);
	const size_t hidden = sc.add(sc.box("cube", cubeHalf), { 0.0f, 0.0f, -10.0f }, cubeHalf);

	OcclusionCuller off; // default settings: enabled = false
	CHECK(sc.run(off)[hidden] == 1);
	CHECK(off.stats().culled == 0);

	OcclusionCuller on = enabledCuller();
	CHECK(sc.run(on, nullptr)[hidden] == 1);
	CHECK(on.stats().occluders == 0);
}

TEST_CASE("OcclusionCuller: only a trustworthy occluder hides anything")
{
	const glm::vec3 wallHalf(4.0f, 4.0f, 0.1f), cubeHalf(0.5f);

	auto hiddenBehind = [&](auto&& configure) -> bool
	{
		OcclusionScene sc;
		const HE::UUID wallMesh = sc.box("wall", wallHalf);
		const size_t wall   = sc.add(wallMesh, { 0.0f, 0.0f, -5.0f }, wallHalf);
		const size_t hidden = sc.add(sc.box("cube", cubeHalf), { 0.0f, 0.0f, -10.0f }, cubeHalf);
		configure(sc, sc.rw.objects[wall]);
		OcclusionCuller oc = enabledCuller();
		return sc.run(oc)[hidden] == 0;
	};

	// Control: the plain wall does hide the cube.
	CHECK(hiddenBehind([](OcclusionScene&, RenderObject&) {}));
	// An opaque material (explicit) is as good as the built-in draw.
	CHECK(hiddenBehind([](OcclusionScene& sc, RenderObject& w) { w.materialAssetId = sc.material(); }));
	// Translucent by opacity, by blend mode, masked, or moved by WPO: not an occluder.
	CHECK_FALSE(hiddenBehind([](OcclusionScene& sc, RenderObject& w) { w.materialAssetId = sc.material(0.5f); }));
	CHECK_FALSE(hiddenBehind([](OcclusionScene& sc, RenderObject& w) { w.materialAssetId = sc.material(1.0f, 2); }));
	CHECK_FALSE(hiddenBehind([](OcclusionScene& sc, RenderObject& w) { w.materialAssetId = sc.material(1.0f, 1); }));
	CHECK_FALSE(hiddenBehind([](OcclusionScene& sc, RenderObject& w) { w.materialAssetId = sc.material(1.0f, 0, "vec3 heWpo = vec3(0.0);"); }));
	// A material the ContentManager does not know: could be anything.
	CHECK_FALSE(hiddenBehind([](OcclusionScene&, RenderObject& w) { w.materialAssetId = HE::UUID{ 1, 2 }; }));
	// Per-instance fade, and the particle/icon opt-out.
	CHECK_FALSE(hiddenBehind([](OcclusionScene&, RenderObject& w) { w.instanceTint.a = 0.5f; }));
	CHECK_FALSE(hiddenBehind([](OcclusionScene&, RenderObject& w) { w.contributesAO = false; }));
	// A wall whose mesh is not resident is no occluder either.
	CHECK_FALSE(hiddenBehind([](OcclusionScene&, RenderObject& w) { w.meshAssetId = HE::UUID{ 3, 4 }; }));
}

TEST_CASE("OcclusionCuller: unknown bounds and near-plane contact are always kept")
{
	OcclusionScene sc;
	const glm::vec3 wallHalf(4.0f, 4.0f, 0.1f), cubeHalf(0.5f);
	const HE::UUID wallMesh = sc.box("wall", wallHalf), cubeMesh = sc.box("cube", cubeHalf);
	sc.add(wallMesh, { 0.0f, 0.0f, -5.0f }, wallHalf);
	const size_t unknown = sc.add(cubeMesh, { 0.0f, 0.0f, -10.0f }, cubeHalf);
	sc.rw.objects[unknown].worldBounds = HE::AABB{}; // the extractor's "not resident yet"
	OcclusionCuller oc = enabledCuller();
	CHECK(sc.run(oc)[unknown] == 1);

	// A wall that passes THROUGH the camera (its box straddles the near plane)
	// still rasterizes — clipped — and still hides what is behind it …
	OcclusionScene sc2;
	const glm::vec3 bigHalf(20.0f, 20.0f, 3.0f);
	sc2.add(sc2.box("big", bigHalf), { 0.0f, 0.0f, -1.0f }, bigHalf);
	const size_t behind = sc2.add(sc2.box("cube", cubeHalf), { 0.0f, 0.0f, -10.0f }, cubeHalf);
	OcclusionCuller oc2 = enabledCuller();
	CHECK(sc2.run(oc2)[behind] == 0);
	CHECK(oc2.stats().occluders == 1);

	// … while an OCCLUDEE touching the near plane is never tested away.
	OcclusionScene sc3;
	sc3.add(sc3.box("big", bigHalf), { 0.0f, 0.0f, -1.0f }, bigHalf);
	const size_t touching = sc3.add(sc3.box("cube", cubeHalf), { 0.0f, 0.0f, 0.2f }, cubeHalf);
	OcclusionCuller oc3 = enabledCuller();
	CHECK(sc3.run(oc3)[touching] == 1);
}

TEST_CASE("OcclusionCuller: an occluder never culls itself, and a nearer wall hides a farther one")
{
	OcclusionScene sc;
	const glm::vec3 wallHalf(4.0f, 4.0f, 0.1f);
	const HE::UUID wallMesh = sc.box("wall", wallHalf);
	const size_t front = sc.add(wallMesh, { 0.0f, 0.0f, -5.0f }, wallHalf);
	const size_t back  = sc.add(wallMesh, { 0.0f, 0.0f, -6.0f }, wallHalf);
	OcclusionCuller oc = enabledCuller();
	const auto vis = sc.run(oc);
	CHECK(vis[front] == 1);
	CHECK(vis[back]  == 0);
	CHECK(oc.stats().occluders == 2); // both qualified; the back one lost
}

TEST_CASE("OcclusionCuller: a cooked (interleaved) occluder works like a loose one")
{
	OcclusionScene sc;
	const glm::vec3 wallHalf(4.0f, 4.0f, 0.1f), cubeHalf(0.5f);
	sc.add(sc.box("wall", wallHalf, /*cooked*/ true), { 0.0f, 0.0f, -5.0f }, wallHalf);
	const size_t hidden = sc.add(sc.box("cube", cubeHalf), { 0.0f, 0.0f, -10.0f }, cubeHalf);
	OcclusionCuller oc = enabledCuller();
	CHECK(sc.run(oc)[hidden] == 0);
	CHECK(oc.stats().occluderTriangles == 12);
}

TEST_CASE("OcclusionCuller: a multi-section occluder rasterizes its opaque slots only")
{
	// The wall's index buffer split in two slots: the first four triangles (front
	// face + back face — the two faces that matter head-on) and the eight side
	// triangles. When the FRONT/BACK slot is translucent the wall is see-through
	// for the culler even though its rim is opaque.
	OcclusionScene sc;
	const glm::vec3 wallHalf(4.0f, 4.0f, 0.1f), cubeHalf(0.5f);
	MeshSection faces; faces.indexOffset = 0;  faces.indexCount = 12;
	MeshSection rim;   rim.indexOffset   = 12; rim.indexCount   = 24;
	const HE::UUID wallMesh = sc.box("wall", wallHalf, false, { faces, rim });
	const HE::UUID cubeMesh = sc.box("cube", cubeHalf);
	const HE::UUID opaque = sc.material(), glass = sc.material(0.3f);

	auto scene = [&](HE::UUID facesMat, HE::UUID rimMat) {
		sc.rw.objects.clear();
		const size_t wall = sc.add(wallMesh, { 0.0f, 0.0f, -5.0f }, wallHalf);
		sc.rw.objects[wall].sections = { RenderSection{ 0, 12, facesMat }, RenderSection{ 12, 24, rimMat } };
		return sc.add(cubeMesh, { 0.0f, 0.0f, -10.0f }, cubeHalf);
	};
	OcclusionCuller oc = enabledCuller();
	{
		const size_t hidden = scene(opaque, opaque);
		CHECK(sc.run(oc)[hidden] == 0);
		CHECK(oc.stats().occluderTriangles == 12);
	}
	{
		const size_t hidden = scene(opaque, glass);
		CHECK(sc.run(oc)[hidden] == 0);           // the rim is not needed head-on
		CHECK(oc.stats().occluderTriangles == 4);  // …and was not rasterized
	}
	{
		const size_t hidden = scene(glass, opaque);
		CHECK(sc.run(oc)[hidden] == 1);           // see-through faces: keep
	}
}

TEST_CASE("OcclusionCuller: occluder budget — small things and heavy meshes are not occluders")
{
	OcclusionScene sc;
	const glm::vec3 wallHalf(4.0f, 4.0f, 0.1f), cubeHalf(0.5f);
	const size_t wall   = sc.add(sc.box("wall", wallHalf), { 0.0f, 0.0f, -5.0f }, wallHalf);
	const size_t hidden = sc.add(sc.box("cube", cubeHalf), { 0.0f, 0.0f, -10.0f }, cubeHalf);
	(void)wall;

	OcclusionCuller oc;
	OcclusionCuller::Settings s; s.enabled = true;
	s.maxOccluderTriangles = 6; // the box has 12
	oc.setSettings(s);
	CHECK(sc.run(oc)[hidden] == 1);
	CHECK(oc.stats().occluders == 0);

	s.maxOccluderTriangles = 16384;
	s.minOccluderScreenArea = 0.9f; // the wall covers well under 90 % of the frame
	oc.setSettings(s);
	CHECK(sc.run(oc)[hidden] == 1);
	CHECK(oc.stats().occluders == 0);
}

// ─── GI reflections on the auto landscape material (Thema 173, Schritt 3) ─────
// The auto material's BaseColor hangs on texture-array samples the CPU fold
// cannot reach, so a reflection hit on it was plain white. Its GI landscape
// entry (GiLandscape.h, layerCount = kGiLandAuto) rebuilds the graph's masks
// from the hit's slope and height over the slices' mean colours.
namespace
{
HE::GiLandscape autoLandFixture()
{
	HE::GiLandscape L;
	L.layerCount    = HE::kGiLandAuto;
	L.layerColor[0] = { 1, 0, 0, 0 }; // grass
	L.layerColor[1] = { 0, 1, 0, 0 }; // dirt
	L.layerColor[2] = { 0, 0, 1, 0 }; // rock
	L.layerColor[3] = { 1, 1, 1, 0 }; // snow
	L.autoWet   = { 0.5f, 0.5f, 0.5f, 0.0f };   // no puddles
	L.autoSlope = { 0.12f, 0.12f, 0.0f, 0.03f }; // rock 0.12+0.12, no dirt patches
	L.autoSnow  = { 320.0f, 6.0f, 0.45f, 0.0f }; // the witness's snow line
	return L;
}
glm::vec3 slopeNormal(float slope) // 1 - n.y = slope, leaning toward +x
{
	const float ny = 1.0f - slope;
	return { std::sqrt(std::max(0.0f, 1.0f - ny * ny)), ny, 0.0f };
}
bool near3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f)
{
	return glm::all(glm::lessThan(glm::abs(a - b), glm::vec3(eps)));
}
} // namespace

TEST_CASE("GI auto landscape: a backend without the per-hit kernel gets the ground colour, not white")
{
	// D3D11, D3D12 and Vulkan shade a landscape chunk from one flat colour (HE::giInstanceSurface). The CPU fold
	// cannot fold the auto material's texture-array BaseColor, so that colour was plain white.
	HE::GiLandscape L = autoLandFixture();
	std::vector<HE::GiLandscape> lands{ L };
	RenderObject chunk;
	chunk.landscapeIndex = 0;
	chunk.instanceTint   = glm::vec4(1.0f);
	// Without the scene's landscapes it stays what it was: the object's own colour.
	CHECK(near3(HE::giInstanceSurface(chunk, nullptr).albedo, { 1, 1, 1 }));
	CHECK(near3(HE::giInstanceSurface(chunk, nullptr, nullptr).albedo, { 1, 1, 1 }));
	// With them: grass on flat ground, whatever the snow line (a flat colour cannot know the height).
	CHECK(near3(HE::giInstanceSurface(chunk, nullptr, &lands).albedo, { 1, 0, 0 }));
	// Dirt Amount mixes dirt into the ground.
	lands[0].autoSlope.z = 0.5f;
	CHECK(near3(HE::giInstanceSurface(chunk, nullptr, &lands).albedo, { 0.5f, 0.5f, 0 }));
	// The instance tint still multiplies.
	chunk.instanceTint = glm::vec4(0.5f, 1.0f, 1.0f, 1.0f);
	CHECK(near3(HE::giInstanceSurface(chunk, nullptr, &lands).albedo, { 0.25f, 0.5f, 0 }));
	// A chunk of no landscape, a bad index and a painted landscape keep their own colour.
	RenderObject plain;
	CHECK(near3(HE::giInstanceSurface(plain, nullptr, &lands).albedo, { 1, 1, 1 }));
	chunk.landscapeIndex = 3;
	chunk.instanceTint   = glm::vec4(1.0f);
	CHECK(near3(HE::giInstanceSurface(chunk, nullptr, &lands).albedo, { 1, 1, 1 }));
	lands[0].layerCount = 2;
	chunk.landscapeIndex = 0;
	CHECK(near3(HE::giInstanceSurface(chunk, nullptr, &lands).albedo, { 1, 1, 1 }));
}

TEST_CASE("GI auto landscape: the hit colour follows the material's slope and height masks")
{
	HE::GiLandscape L = autoLandFixture();
	const glm::vec3 low(0.0f, 300.0f, 0.0f), high(0.0f, 330.0f, 0.0f);
	// Flat, below the snow line → grass.
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, low, slopeNormal(0.0f)), { 1, 0, 0 }));
	// Past Rock Slope + Rock Blend → rock.
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, low, slopeNormal(0.5f)), { 0, 0, 1 }));
	// Just below the rock slope: the scree belt turns the ground to dirt.
	const glm::vec3 belt = HE::giAutoLandscapeAlbedo(L, low, slopeNormal(0.115f));
	CHECK(belt.y > 0.9f);
	CHECK(belt.x < 0.1f);
	// Above the snow line and flat → snow; above it but a cliff → rock shows through.
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, high, slopeNormal(0.0f)), { 1, 1, 1 }));
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, high, slopeNormal(0.6f)), { 0, 0, 1 }));
	// Halfway up the snow blend: half snow.
	const glm::vec3 halfSnow = HE::giAutoLandscapeAlbedo(L, glm::vec3(0, 323, 0), slopeNormal(0.0f));
	CHECK(halfSnow.y == doctest::Approx(0.5f).epsilon(0.01));
	// Dirt Amount = the patches' expected share of the flat ground.
	L.autoSlope.z = 0.35f;
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, low, slopeNormal(0.0f)), { 0.65f, 0.35f, 0.0f }));
	// Puddles: their share of FLAT ground only — not on slopes, not under snow.
	L.autoSlope.z = 0.0f;
	L.autoWet.w   = 0.5f;
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, low, slopeNormal(0.0f)), { 0.75f, 0.25f, 0.25f }));
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, low, slopeNormal(0.5f)), { 0, 0, 1 }));
	CHECK(near3(HE::giAutoLandscapeAlbedo(L, high, slopeNormal(0.0f)), { 1, 1, 1 }));
}

TEST_CASE("GI auto landscape: recognised by its parameter names, slice means sRGB-decoded")
{
	// The parameter block of an auto material as an instance carries it (one
	// vec4 slot per name), plus a per-entity override of Snow Height.
	const std::vector<std::pair<const char*, float>> params = {
		{ HE::kAutoLandscapeParamGroundTile, 2.0f },  { HE::kAutoLandscapeParamRockSlope, 0.2f },
		{ HE::kAutoLandscapeParamRockBlend, 0.0f },   { HE::kAutoLandscapeParamDirtAmount, 0.35f },
		{ HE::kAutoLandscapeParamSnowHeight, 60.0f }, { HE::kAutoLandscapeParamSnowBlend, 6.0f },
		{ HE::kAutoLandscapeParamSnowMaxSlope, 0.45f },
		{ HE::kAutoLandscapeParamPuddleAmount, 0.32f }, { HE::kAutoLandscapeParamPuddleMaxSlope, 0.03f } };
	MaterialAsset ma;
	for (const auto& [name, v] : params)
	{
		ma.graphParamNames.push_back(name);
		ma.shaderParamData.insert(ma.shaderParamData.end(), { v, 0.0f, 0.0f, 0.0f });
	}
	ma.graphTexturePaths = { HE::kAutoLandscapeNormalArray, HE::kAutoLandscapeAlbedoArray };
	auto ov = [](const std::string& name, float& v) {
		if (name != HE::kAutoLandscapeParamSnowHeight) return false;
		v = 320.0f;
		return true;
	};
	HE::GiLandscape L;
	CHECK(HE::giAutoLandscapeParams(ma, ov, L) == 1); // the albedo array's slot, wherever it sits
	CHECK(L.layerCount == HE::kGiLandAuto);
	CHECK(L.autoSlope.x == doctest::Approx(0.2f));
	CHECK(L.autoSlope.y == doctest::Approx(0.01f)); // width floored: no smoothstep(e, e, x)
	CHECK(L.autoSlope.z == doctest::Approx(0.35f));
	CHECK(L.autoSlope.w == doctest::Approx(0.03f));
	CHECK(L.autoSnow.x == doctest::Approx(320.0f)); // the override wins over the slot
	CHECK(L.autoSnow.y == doctest::Approx(6.0f));
	CHECK(L.autoSnow.z == doctest::Approx(0.45f));
	CHECK(L.autoWet.w == doctest::Approx(0.2f));    // Puddle Amount 0.32 ≈ 1/5 of flat ground

	// A layer-blend or plain graph material lacks the names → not auto.
	MaterialAsset other = ma;
	other.graphParamNames.erase(other.graphParamNames.begin() + 4); // no Snow Height
	other.shaderParamData.resize(other.graphParamNames.size() * 4);
	HE::GiLandscape untouched;
	CHECK(HE::giAutoLandscapeParams(other, {}, untouched) == -1);
	CHECK(untouched.layerCount == 0);
	// Without the albedo array among its textures → not auto either.
	other = ma;
	other.graphTexturePaths = { HE::kAutoLandscapeNormalArray };
	CHECK(HE::giAutoLandscapeParams(other, {}, untouched) == -1);

	// Five solid slices, 32×32 with the full mip chain, sRGB: the mean is the
	// decoded colour (188/255 sRGB ≈ 0.5 linear), not the raw byte.
	TextureAsset t;
	t.width = t.height = 32;
	t.channels = 4;
	t.mipLevels = 6;
	t.layers = 5;
	t.srgb = true;
	const size_t slice = HE::textureArraySliceBytes(32, 32, 6);
	t.data.resize(slice * 5);
	const uint8_t cols[5][3] = { { 188, 0, 0 }, { 0, 188, 0 }, { 0, 0, 188 }, { 255, 255, 255 }, { 188, 188, 188 } };
	for (size_t s = 0; s < 5; ++s)
		for (size_t i = 0; i < slice; i += 4)
		{
			uint8_t* p = t.data.data() + s * slice + i;
			p[0] = cols[s][0]; p[1] = cols[s][1]; p[2] = cols[s][2]; p[3] = 255;
		}
	REQUIRE(HE::giAutoLandscapeSliceMeans(t, L));
	const float half = std::pow((188.0f / 255.0f + 0.055f) / 1.055f, 2.4f);
	CHECK(near3(glm::vec3(L.layerColor[0]), { half, 0, 0 }));
	CHECK(near3(glm::vec3(L.layerColor[2]), { 0, 0, half }));
	CHECK(near3(glm::vec3(L.layerColor[3]), { 1, 1, 1 }));
	CHECK(near3(glm::vec3(L.autoWet), glm::vec3(half * 0.675f))); // half rim, half water
	CHECK(L.autoWet.w == doctest::Approx(0.2f));                   // the share survives
	// Linear (non-sRGB) data stays as stored.
	t.srgb = false;
	REQUIRE(HE::giAutoLandscapeSliceMeans(t, L));
	CHECK(near3(glm::vec3(L.layerColor[0]), { 188.0f / 255.0f, 0, 0 }));
	// Fewer than five slices → no entry.
	t.layers = 4;
	t.data.resize(slice * 4);
	CHECK_FALSE(HE::giAutoLandscapeSliceMeans(t, L));
}

TEST_CASE("GI auto landscape: slice means read each layer's first VARIANT, and a block array is decoded one level at a time (Thema 180 Schritt 6)")
{
	// 13 slices = 4 layers x 3 variants + WetGround (Thema 180 Schritt 3). The first variant of Grass,
	// Dirt, Rock, Snow sits at 0, 3, 6, 9, WetGround at 12; every other slice is a black decoy, so a
	// reader that takes slices 0..4 (the V = 1 layout) sees Grass, black, black, Dirt, black.
	constexpr uint32_t kSize = 32, kMips = 6, kDepth = 13;
	const uint8_t cols[5][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 255 }, { 255, 0, 255 } };
	auto colourOf = [&](uint32_t slice, int out[3])
	{
		out[0] = out[1] = out[2] = 0;
		for (int g = 0; g < 5; ++g)
			if (slice == static_cast<uint32_t>(HE::autoLandscapeSliceOf(g, 0, kDepth)))
				for (int c = 0; c < 3; ++c) out[c] = cols[g][c];
	};
	const auto expectMeans = [&](const HE::GiLandscape& L, const char* what)
	{
		CAPTURE(std::string(what));
		for (int g = 0; g < 4; ++g)
			CHECK(near3(glm::vec3(L.layerColor[g]), glm::vec3(cols[g][0], cols[g][1], cols[g][2]) / 255.0f));
		CHECK(near3(glm::vec3(L.autoWet), glm::vec3(cols[4][0], cols[4][1], cols[4][2]) / 255.0f * 0.675f));
	};

	// RGBA8.
	TextureAsset rgba;
	rgba.width = rgba.height = kSize; rgba.channels = 4; rgba.mipLevels = kMips; rgba.layers = kDepth;
	rgba.srgb = false;
	const size_t rgbaSlice = HE::textureArraySliceBytes(kSize, kSize, kMips);
	rgba.data.resize(rgbaSlice * kDepth);
	for (uint32_t s = 0; s < kDepth; ++s)
	{
		int c[3]; colourOf(s, c);
		for (size_t i = 0; i < rgbaSlice; i += 4)
		{
			uint8_t* p = rgba.data.data() + s * rgbaSlice + i;
			p[0] = static_cast<uint8_t>(c[0]); p[1] = static_cast<uint8_t>(c[1]); p[2] = static_cast<uint8_t>(c[2]); p[3] = 255;
		}
	}
	HE::GiLandscape L;
	REQUIRE(HE::giAutoLandscapeSliceMeans(rgba, L));
	expectMeans(L, "RGBA8, V = 3");

	// BC1: every 4x4 block of every level is one solid colour (both endpoints equal, indices 0), so the
	// decode is exact for these colours. The slice bytes are what the packer writes (textureArraySliceBytes).
	TextureAsset bc1 = rgba;
	bc1.format = ::TextureFormat::BC1;
	const size_t bc1Slice = HE::textureArraySliceBytes(kSize, kSize, kMips, ::TextureFormat::BC1);
	bc1.data.assign(bc1Slice * kDepth, 0);
	for (uint32_t s = 0; s < kDepth; ++s)
	{
		int c[3]; colourOf(s, c);
		const uint16_t c565 = static_cast<uint16_t>(((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3));
		uint8_t* at = bc1.data.data() + s * bc1Slice;
		for (uint32_t l = 0, w = kSize, h = kSize; l < kMips; ++l, w = std::max(1u, w >> 1), h = std::max(1u, h >> 1))
			for (uint32_t b = 0, n = ((w + 3) / 4) * ((h + 3) / 4); b < n; ++b, at += 8)
			{
				at[0] = at[2] = static_cast<uint8_t>(c565 & 255);
				at[1] = at[3] = static_cast<uint8_t>(c565 >> 8);
			}
	}
	REQUIRE(HE::textureArrayPayloadValid(bc1));
	HE::GiLandscape Lb;
	REQUIRE(HE::giAutoLandscapeSliceMeans(bc1, Lb));
	expectMeans(Lb, "BC1, V = 3");

	// BC7 / ASTC have no CPU decoder: the GI keeps its default colours.
	TextureAsset bc7 = bc1;
	bc7.format = ::TextureFormat::BC7;
	bc7.data.assign(HE::textureArraySliceBytes(kSize, kSize, kMips, ::TextureFormat::BC7) * kDepth, 0);
	CHECK_FALSE(HE::giAutoLandscapeSliceMeans(bc7, Lb));
}

TEST_CASE("GI auto landscape: the three kernel copies carry the reference's masks (Thema 173)")
{
	// No GPU under ctest: pin the copies of HE::giAutoLandscapeAlbedo in the
	// Metal HW/SW reflection kernels and the GL one to the reference's terms,
	// and that each kernel hands the HIT NORMAL to the landscape lookup.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - GI auto landscape pin skipped");
		return;
	}
	const fs::path be = root / "src" / "HE_Rendering" / "src" / "Backends";
	const std::string mtl = stripLineComments(readFile(be / "Metal" / "MetalRenderer.mm"));
	const std::string gl  = stripLineComments(readFile(be / "OpenGL" / "OpenGLRenderer.cpp"));
	REQUIRE(!mtl.empty());
	REQUIRE(!gl.empty());
	auto count = [](const std::string& s, const std::string& needle) {
		size_t n = 0;
		for (size_t at = s.find(needle); at != std::string::npos; at = s.find(needle, at + 1)) ++n;
		return n;
	};
	for (const char* term : { "smoothstep(rs - rb, rs, slope)", "smoothstep(rs, rs + rb, slope)",
	                          "autoSnow.z + 0.1, slope)", "smoothstep(0.2 * pms, pms, slope)" })
	{
		CHECK_MESSAGE(count(mtl, term) == 2, "Metal: ", term);
		CHECK_MESSAGE(count(gl, term) == 1, "OpenGL: ", term);
	}
	CHECK(count(mtl, "landWeights, hitPos, hitN, painted, rvtTables, rvtHot, rvtCold, footprint,") == 2);
	// A landscape drawn from the RVT reads the pages first (giRvtAlbedo), in both Metal kernels, at the screen pixel's
	// footprint through the mirror, and reports the page it wants (feedback).
	CHECK(count(mtl, "if (giRvtAlbedo(L, rvtTables[li], rvtHot, rvtCold, hitPos, footprint, albedoOut, rvtP, rvtFb, fbLane)) return true;") == 2);
	CHECK(count(mtl, "(length(Pw - P.camPos.xyz) + dist) * P.rvt.x * giRvtStretch(rd, hitN)") == 2);
	CHECK(count(mtl, "rvtFb[((key ^ (uint(rvtP.y) * 40503u)) * 2654435761u) >> 20] = key;") == 2);
	CHECK(count(mtl, "if (L.cfg.w < -0.5) { albedoOut = giAutoLandAlbedo(L, hitPos, hitN); return true; }") == 2);
	CHECK(count(gl, "albedo = giAutoLandAlbedo(li, hitPos, hitN);") == 1);
}

TEST_CASE("GI reflections: D3D12/Vulkan read a landscape's RVT pages too (Thema \"GI-Reflexionen auf Windows nachziehen\")")
{
	// Windows port of MetalRenderer.mm's giRvtAlbedo (the Metal doc: docs/gi-rvt-metal-2026-11-20.md): a GI-
	// reflection hit on a landscape drawn from the Runtime Virtual Texture reads the pages instead of the folded
	// per-layer means. The shared HLSL kernel (kGiReflCSHLSL) feeds BOTH D3D11 and D3D12's SW path, and the DXR
	// HW kernel (gi_refl_hw.hlsl) is a generated copy of it (scripts/gen_gi_hw_hlsl.py) — so the two HLSL
	// copies and the hand-kept GLSL one (gi_refl.comp, Vulkan's SW and HW kernel) must all carry the same text.
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("renderer sources not found - D3D12/Vulkan RVT drift pin skipped");
		return;
	}
	const fs::path shared = root / "src" / "HE_Rendering" / "src" / "Backends" / "D3D_Shared" / "HlslSources.h";
	const fs::path hwHlsl = root / "src" / "HE_Rendering" / "shaders" / "gi_refl_hw.hlsl";
	const fs::path glRefl   = root / "src" / "HE_Rendering" / "shaders" / "gi_refl.comp";
	const std::string hlsl   = stripLineComments(readFile(shared));
	const std::string hlslHw = stripLineComments(readFile(hwHlsl));
	const std::string gl1    = stripLineComments(readFile(glRefl));
	REQUIRE(!hlsl.empty());
	REQUIRE(!hlslHw.empty());
	REQUIRE(!gl1.empty());
	auto count = [](const std::string& s, const std::string& needle) {
		size_t n = 0;
		for (size_t at = s.find(needle); at != std::string::npos; at = s.find(needle, at + 1)) ++n;
		return n;
	};
	// giRvtAlbedo itself: HLSL takes the landscape index (fxc does not take resource objects through a ternary or
	// a local variable), GLSL the same for its sampler array (device-feature guard, same convention as the
	// weightmap lookup already in every one of these kernels).
	CHECK(count(hlsl,   "bool giRvtAlbedo(GiLand L, int li, float3 hitPos, float footprint, out float3 albedoOut)") == 1);
	CHECK(count(hlslHw, "bool giRvtAlbedo(GiLand L, int li, float3 hitPos, float footprint, out float3 albedoOut)") == 1);
	CHECK(count(gl1, "bool giRvtAlbedo(int li, vec3 hitPos, float footprint, out vec3 albedoOut)") == 1);
	// The call site's footprint: uRays.w (radians per screen pixel, the real output height/FOV) replaces Metal's
	// P.rvt.x; giRvtStretch and the roughness^2 lobe widening are ported verbatim.
	CHECK(count(hlsl,   "* uRays.w * giRvtStretch(Rs, hitN)\n                                + dist * rough * rough;") == 1);
	CHECK(count(hlslHw, "* uRays.w * giRvtStretch(Rs, hitN)\n                                + dist * rough * rough;") == 1);
	CHECK(count(gl1, "* uRays.w * giRvtStretch(Rs, hitN)\n                            + dist * rough * rough;") == 1);
	// rvtB.y = border + 256 * volume id (fmod/mod), the same page-border/volume-id packing as Metal and RvtLookup.h.
	for (const std::string& s : { hlsl, hlslHw })
		CHECK(count(s, "bd = fmod(L.rvtB.y, 256.0);") == 1);
	CHECK(count(gl1, "bd = mod(rvtB.y, 256.0);") == 1);
	// GILand/GiLand grew by rvtA/rvtB (192 -> 224 bytes) in every copy (the host mirrors assert the same).
	CHECK(count(hlsl,   "float4 rvtA; float4 rvtB; };") == 1);
	CHECK(count(hlslHw, "float4 rvtA; float4 rvtB; };") == 1);
	CHECK(count(gl1, "vec4 rvtA; vec4 rvtB; };") == 1);
	// The call site itself, in every kernel copy (shared SW HLSL feeds D3D11 and D3D12, hw HLSL is D3D12's
	// DXR path, the GLSL file is Vulkan's): a hit takes the RVT colour before the paint/auto means.
	for (const std::string& s : { hlsl, hlslHw })
		CHECK(count(s, "if (giRvtAlbedo(L, li, hitPos, footprint, rvtAlbedo))\n                    albedo = rvtAlbedo;") == 1);
	CHECK(count(gl1, "if (giRvtAlbedo(li, hitPos, footprint, rvtAlbedo))\n                albedo = rvtAlbedo;") == 1);
}

TEST_CASE("Underwater fog: the Vulkan shader carries the shared surface text")
{
	using namespace shaderdrift;
	const fs::path root = findRepoRoot();
	if (root.empty())
	{
		MESSAGE("source checkout not found - underwater surface comparison skipped");
		return;
	}
	// postfx_underwaterfog.frag is compiled offline, so it cannot splice @SURF@ the way the GL and D3D
	// passes do: it holds a copy of HE::underwaterSurfaceFunctions(GLSL). When the wave trains or the
	// formula change, this fails until the .frag carries the new text (and the .spv is rebuilt).
	const std::string frag = readFile(root / "src" / "HE_Rendering" / "shaders" / "postfx_underwaterfog.frag");
	const std::string text = HE::underwaterSurfaceFunctions(HE::SurfaceLang::GLSL);
	CHECK_MESSAGE(frag.find(text) != std::string::npos,
	              "postfx_underwaterfog.frag no longer carries HE::underwaterSurfaceFunctions(GLSL):\n" << text);
	// The 128 B push-constant block: the fog sends the surface, not the depth parameters.
	CHECK(frag.find("vec4 surfWave;") != std::string::npos);
	CHECK(frag.find("vec4 surfParams;") != std::string::npos);
}

TEST_CASE("GI auto landscape: a season material's arrays bounce the season's colours (Thema 330 step 6)")
{
	// Baked means only (CHUNK_TXSM): every slice gets its own colour, so the test sees which slice was read.
	auto arrayOf = [](uint32_t depth) {
		TextureAsset t;
		t.width = t.height = 4; t.channels = 4; t.mipLevels = 1; t.layers = depth;
		t.sliceMeans.resize(size_t(depth) * 3);
		for (uint32_t s = 0; s < depth; ++s)
			for (int i = 0; i < 3; ++i) t.sliceMeans[size_t(s) * 3 + i] = (static_cast<float>(s) + 1.0f) / 100.0f + 0.001f * i;
		return t;
	};
	auto meanOf = [](const TextureAsset& t, uint32_t s) { return glm::vec3(t.sliceMeans[s * 3], t.sliceMeans[s * 3 + 1], t.sliceMeans[s * 3 + 2]); };
	auto tintOf = [](int k) { return glm::vec3(HE::kAutoLandscapeSeasonTint[k][0], HE::kAutoLandscapeSeasonTint[k][1], HE::kAutoLandscapeSeasonTint[k][2]); };

	// Mountains with seasons, V = 1: 7 blocks + WetGround = 8 slices. Grass reads blocks 4 / 0 / 5 / 6, Dirt is tinted.
	const HE::AutoLandscapeSeasonLayout mtn = HE::autoLandscapeSeasonLayout(HE::AutoLandscapeGroupId::Mountains);
	const TextureAsset m = arrayOf(8);
	HE::GiLandscape L;
	REQUIRE(HE::giAutoLandscapeSliceMeans(m, L, &mtn, 1.0f));                    // summer: the four summer blocks, untinted
	CHECK(near3(glm::vec3(L.layerColor[0]), meanOf(m, 0)));
	CHECK(near3(glm::vec3(L.layerColor[1]), meanOf(m, 1)));
	CHECK(near3(glm::vec3(L.layerColor[2]), meanOf(m, 2)));
	CHECK(near3(glm::vec3(L.autoWet), meanOf(m, 7) * 0.675f));                // WetGround stays the last slice
	REQUIRE(HE::giAutoLandscapeSliceMeans(m, L, &mtn, 3.0f));                    // winter: grass from block 6, dirt in winter's tint
	CHECK(near3(glm::vec3(L.layerColor[0]), meanOf(m, 6)));
	CHECK(near3(glm::vec3(L.layerColor[1]), meanOf(m, 1) * tintOf(3)));
	CHECK(near3(glm::vec3(L.layerColor[2]), meanOf(m, 2)));                   // rock does not change
	REQUIRE(HE::giAutoLandscapeSliceMeans(m, L, &mtn, 2.5f));                    // half way autumn -> winter
	CHECK(near3(glm::vec3(L.layerColor[0]), 0.5f * (meanOf(m, 5) + meanOf(m, 6))));
	REQUIRE(HE::giAutoLandscapeSliceMeans(m, L, &mtn, 3.5f));                    // winter -> spring wraps round
	CHECK(near3(glm::vec3(L.layerColor[0]), 0.5f * (meanOf(m, 6) + meanOf(m, 4))));

	// Forest, V = 3, no season blocks: floor and roots tinted, autumn leaves (Roots v3 = slice 5) on part of the floor.
	const HE::AutoLandscapeSeasonLayout fst = HE::autoLandscapeSeasonLayout(HE::AutoLandscapeGroupId::Forest);
	const TextureAsset f = arrayOf(13);
	REQUIRE(HE::giAutoLandscapeSliceMeans(f, L, &fst, 1.0f));
	CHECK(near3(glm::vec3(L.layerColor[0]), meanOf(f, 0)));                   // summer: no leaves, white tint
	REQUIRE(HE::giAutoLandscapeSliceMeans(f, L, &fst, 2.0f));
	const float cover = (0.65f - 0.15f) / 0.8f;
	CHECK(near3(glm::vec3(L.layerColor[0]), glm::mix(meanOf(f, 0) * tintOf(2), meanOf(f, 5) * tintOf(2), cover)));
	CHECK(near3(glm::vec3(L.layerColor[1]), meanOf(f, 3) * tintOf(2)));
	CHECK(near3(glm::vec3(L.layerColor[2]), meanOf(f, 6)));
}
