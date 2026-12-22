#include "doctest.h"
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/RenderWorld.h>
#include <HorizonRendering/GpuScene.h>
#include <HorizonRendering/ShadowCache.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/Components/LODComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <MaterialGraph/MaterialParamLimits.h>
#include <cstring>
#include <random>
#include <vector>

// GPU-driven step 4: the extractor keeps the static mesh objects across frames and
// rebuilds only the entities whose inputs changed. The kept objects may only ever be
// what a full walk would build, so every frame is compared against an extractor with
// the incremental walk off, while entities move, spawn, die and change materials.

namespace
{
	struct Scene
	{
		ContentManager cm;
		HorizonWorld   world;
		HE::UUID       box, two, mat, mat2;
		std::vector<Entity> ents;

		Scene()
		{
			StaticMeshAsset m; m.type = HE::AssetType::StaticMesh; m.name = "box";
			m.indices = { 0, 1, 2, 0, 2, 3 };
			m.boundsMin[0] = m.boundsMin[1] = m.boundsMin[2] = -1.0f;
			m.boundsMax[0] = m.boundsMax[1] = m.boundsMax[2] =  1.0f;
			box = cm.registerStaticMesh(m);
			m.name = "two"; m.id = HE::UUID{};
			m.sections = { MeshSection{ 0, 3, "", {} }, MeshSection{ 3, 3, "", {} } };
			two = cm.registerStaticMesh(m);
			MaterialAsset a; a.type = HE::AssetType::Material; a.name = "tint";
			a.graphParamNames = { "Tint", "Rough" };
			a.shaderParamData.assign(HE::kMatParamFloats, 0.25f);
			mat = cm.registerMaterial(a);
			a.name = "other"; a.id = HE::UUID{};
			mat2 = cm.registerMaterial(a);
		}

		Entity add(std::mt19937& rng)
		{
			std::uniform_real_distribution<float> u(-50.0f, 50.0f);
			const Entity e = world.createEntity("M");
			auto& reg = world.registry();
			TransformComponent t;
			t.position = { u(rng), u(rng) * 0.1f, u(rng) };
			reg.emplace_or_replace<TransformComponent>(e, t);
			MeshComponent mc;
			mc.meshAssetId = (rng() % 7 == 0) ? two : box;
			mc.castsShadow = rng() % 2 == 0;
			reg.emplace_or_replace<MeshComponent>(e, mc);
			if (rng() % 3 == 0)
			{
				MaterialComponent mm;
				mm.materialAssetId = mat;
				if (rng() % 2) mm.paramOverrides.push_back({ "Tint", { 1.0f, 0.5f, 0.25f, 1.0f } });
				reg.emplace<MaterialComponent>(e, mm);
			}
			ents.push_back(e);
			return e;
		}
	};

	bool sameBits(const glm::mat4& a, const glm::mat4& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }

	// Every field the walk writes, over the static mesh prefix. Returns the first slot that differs, or -1.
	long firstDifference(const RenderWorld& a, const RenderWorld& b)
	{
		if (a.meshObjectCount != b.meshObjectCount) return 0;
		for (size_t i = 0; i < a.meshObjectCount; ++i)
		{
			const RenderObject& x = a.objects[i];
			const RenderObject& y = b.objects[i];
			bool same = x.entityId == y.entityId && x.meshAssetId == y.meshAssetId
			         && x.materialAssetId == y.materialAssetId && sameBits(x.transform, y.transform)
			         && x.worldBounds.isValid() == y.worldBounds.isValid()
			         && x.worldBounds.min == y.worldBounds.min && x.worldBounds.max == y.worldBounds.max
			         && x.lod == y.lod && x.castsShadow == y.castsShadow && x.receivesShadow == y.receivesShadow
			         && x.paramOverride == y.paramOverride && x.sections.size() == y.sections.size();
			for (size_t k = 0; same && k < x.sections.size(); ++k)
				same = x.sections[k].materialAssetId == y.sections[k].materialAssetId
				    && x.sections[k].indexOffset == y.sections[k].indexOffset;
			if (!same) return static_cast<long>(i);
		}
		return -1;
	}

	// The same texels to draw, whatever order the rects came in.
	bool sameDraw(const HE::ShadowPageCache::Cascade& a, const HE::ShadowPageCache::Cascade& b)
	{
		const auto sorted = [](std::vector<HE::ShadowPageCache::Rect> r) {
			std::sort(r.begin(), r.end(), [](const auto& x, const auto& y) { return x.y0 != y.y0 ? x.y0 < y.y0 : x.x0 < y.x0; });
			return r;
		};
		const auto equal = [&](const std::vector<HE::ShadowPageCache::Rect>& x, const std::vector<HE::ShadowPageCache::Rect>& y) {
			return x.size() == y.size() && std::memcmp(sorted(x).data(), sorted(y).data(), x.size() * sizeof(x[0])) == 0;
		};
		return a.full == b.full && a.fullStatic == b.fullStatic && equal(a.rects, b.rects) && equal(a.staticRects, b.staticRects);
	}
}

TEST_CASE("Extract delta: an unchanged frame rebuilds nothing, one moved entity rebuilds one object")
{
	Scene s;
	std::mt19937 rng(7);
	for (int i = 0; i < 2500; ++i) s.add(rng);   // more than one block of the parallel walk (2048)
	RenderExtractor ex; ex.setContentManager(&s.cm);
	RenderWorld rw;
	ex.extract(s.world, rw, 1.0f);
	CHECK(rw.objectsAllDirty);
	CHECK(rw.meshObjectCount == 2500);
	const RenderObject* storage = rw.objects.data();

	ex.extract(s.world, rw, 1.0f);
	CHECK_FALSE(rw.objectsAllDirty);
	CHECK(rw.dirtyObjects.empty());
	CHECK(rw.objects.data() == storage);

	auto& t = s.world.registry().get<TransformComponent>(s.ents[1234]);
	t.position.x += 1.0f; t.dirty = true;
	ex.extract(s.world, rw, 1.0f);
	REQUIRE(rw.dirtyObjects.size() == 1);
	CHECK(rw.objects[rw.dirtyObjects[0]].entityId == static_cast<uint32_t>(s.ents[1234]));
	CHECK_FALSE(rw.objectsAllDirty);

	// A spawn rebuilds its own new slot, a destroy only the slot the pool moved into the hole.
	s.add(rng);
	ex.extract(s.world, rw, 1.0f);
	CHECK_FALSE(rw.objectsAllDirty);
	CHECK(rw.dirtyObjects == std::vector<uint32_t>{ 2500u });
	s.world.destroyEntity(s.ents[100]);
	ex.extract(s.world, rw, 1.0f);
	CHECK_FALSE(rw.objectsAllDirty);
	CHECK(rw.meshObjectCount == 2500);
	CHECK(rw.dirtyObjects.size() <= 1);

	// A material edited in place (the writable getter) rebuilds everything once.
	s.cm.getMaterialMutable(s.mat)->shaderParamData[4] = 0.75f;
	ex.extract(s.world, rw, 1.0f);
	CHECK(rw.objectsAllDirty);
	ex.extract(s.world, rw, 1.0f);
	CHECK(rw.dirtyObjects.empty());
}

TEST_CASE("Extract delta: 1000 frames of moves, spawns, destroys and material changes equal the full walk")
{
	Scene s;
	std::mt19937 rng(42);
	for (int i = 0; i < 2300; ++i) s.add(rng);
	RenderExtractor inc;  inc.setContentManager(&s.cm);  inc.setVerify(true);
	inc.setCookStatic(true);   // superseded by the incremental walk: must change nothing
	RenderExtractor full; full.setContentManager(&s.cm); full.setIncremental(false);
	RenderWorld rw;
	HE::GpuSceneMirror gpu;   // the GPU tables follow the same dirty lists
	// So does the shadow cache: from them it must mark what comparing every object marks.
	ShadowData sun;
	sun.enabled = true; sun.cascadeCount = 1;
	sun.cascadeViewProj[0] = glm::ortho(-64.0f, 64.0f, -64.0f, 64.0f, 0.05f, 200.0f)
	                       * glm::lookAt(glm::vec3(0.0f, 100.0f, 0.0f), glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
	HE::ShadowPageCache partial, whole;
	size_t kept = 0, rebuilt = 0, gpuBad = 0, shadowBad = 0, shadowDrawn = 0;
	for (int frame = 0; frame < 1000; ++frame)
	{
		auto& reg = s.world.registry();
		const int ops = static_cast<int>(rng() % 4);   // some frames change nothing
		for (int k = 0; k < ops; ++k)
		{
			Entity e = s.ents[rng() % s.ents.size()];
			if (!reg.valid(e)) continue;
			switch (rng() % 10)
			{
			// Across as well: under the shadow cache's sun its old and new place are other pages.
			case 0: { auto& t = reg.get<TransformComponent>(e); t.position.y += 0.5f; t.position.x = -t.position.x; t.dirty = true; break; }
			case 1: s.add(rng); break;
			case 2: s.world.destroyEntity(e); break;
			case 3: reg.get<MeshComponent>(e).visible = !reg.get<MeshComponent>(e).visible; break;
			case 4: reg.get<MeshComponent>(e).meshAssetId = reg.get<MeshComponent>(e).meshAssetId == s.box ? s.two : s.box; break;
			case 5: reg.get<MeshComponent>(e).castsShadow = !reg.get<MeshComponent>(e).castsShadow; break;
			case 6:
			{
				auto& m = reg.get_or_emplace<MaterialComponent>(e);
				m.materialAssetId = m.materialAssetId == s.mat ? s.mat2 : s.mat;
				break;
			}
			case 7:
			{
				auto& m = reg.get_or_emplace<MaterialComponent>(e);
				if (m.materialAssetId == HE::UUID{}) m.materialAssetId = s.mat;
				if (m.paramOverrides.empty()) m.paramOverrides.push_back({ "Rough", { 0.0f, 0.0f, 0.0f, 0.0f } });
				m.paramOverrides[0].value[0] += 0.125f;   // a write in place: same vector, same size
				break;
			}
			case 8: if (auto* m = reg.try_get<MaterialComponent>(e)) { m->slotOverrides.resize(2); m->slotOverrides[1] = s.mat2; } break;
			default:
			{
				if (frame % 97 == 0) s.cm.getMaterialMutable(s.mat2)->shaderParamData[0] += 0.5f;
				break;
			}
			}
		}
		inc.extract(s.world, rw, 1.0f);
		RenderWorld ref;
		full.extract(s.world, ref, 1.0f);
		const long diff = firstDifference(rw, ref);
		if (diff >= 0) { FAIL_CHECK("frame " << frame << " differs at object " << diff); break; }
		if (rw.objectsAllDirty) ++rebuilt; else ++kept;
		gpu.update(rw);
		if (!gpu.matchesRebuild(rw)) ++gpuBad;
		ref.meshObjectCount = 0;   // no prefix: every object is compared
		partial.begin(sun, 1024, 1); partial.trackObjects(rw); partial.finish();
		whole.begin(sun, 1024, 1); whole.trackObjects(ref); whole.finish();
		if (!sameDraw(partial.cascade(0), whole.cascade(0))) ++shadowBad;
		if (frame > 0 && partial.pagesDrawn() > 0) ++shadowDrawn;
	}
	CHECK(inc.verifyMismatchCount() == 0);
	CHECK(gpuBad == 0);
	CHECK(shadowBad == 0);
	CHECK(shadowDrawn > 100);
	CHECK(kept > 500);   // most frames kept their objects; spawns and destroys rebuild
	MESSAGE("frames kept " << kept << ", rebuilt " << rebuilt);
}
