#include "doctest.h"
#include <HorizonRendering/GpuScene.h>
#include <HorizonRendering/RenderWorld.h>
#include <glm/gtc/matrix_transform.hpp>

// GPU-driven step 4: the GPU scene tables follow the extractor's dirty list, so a frame
// with nothing changed copies 0 bytes and one moved object copies its 144-byte record
// (and once more the next frame, when its previous matrix catches up).

namespace
{
	RenderWorld makeWorld(uint32_t n)
	{
		RenderWorld w;
		w.objects.resize(n + 2);   // two trailing objects outside the mesh prefix (billboards, ropes)
		for (uint32_t i = 0; i < n; ++i)
		{
			RenderObject& o = w.objects[i];
			o.entityId    = 100 + i;
			o.meshAssetId = HE::UUID{ 1, 1 + (i % 3) };
			o.transform   = glm::translate(glm::mat4(1.0f), glm::vec3(float(i), 0.0f, 0.0f));
			o.worldBounds.expand(glm::vec3(float(i) - 0.5f));
			o.worldBounds.expand(glm::vec3(float(i) + 0.5f));
			if (i % 4 == 0) o.paramOverride.assign(64, float(i));
			if (i % 5 == 0) o.sections = { RenderSection{ 0, 3 }, RenderSection{ 3, 3 } };
		}
		w.meshObjectCount = n;
		w.objectsAllDirty = true;
		w.walkSerial      = 1;
		return w;
	}
}

TEST_CASE("GpuScene: full build, then an unchanged frame uploads nothing")
{
	RenderWorld w = makeWorld(1000);
	HE::GpuSceneMirror m;
	m.update(w);
	CHECK(m.instances().size() == 1000);
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Instances).size() == 1);
	CHECK(m.uploadBytes() == 1000 * (sizeof(HE::GpuInstance) + sizeof(HE::GpuInstanceExtra)) + 250 * 64 * sizeof(float) + 200 * 2 * sizeof(HE::GpuSection));
	CHECK(m.instances()[4].paramIndex >= 0);
	CHECK(m.instances()[5].sectionCount == 2);
	CHECK(m.instances()[1].meshId != m.instances()[0].meshId);
	CHECK(m.instances()[3].meshId == m.instances()[0].meshId);

	w.objectsAllDirty = false;
	w.dirtyObjects.clear();
	++w.walkSerial; m.update(w);
	CHECK(m.uploadBytes() == 0);
}

TEST_CASE("GpuScene: a moved object uploads its record, then its previous matrix catches up once")
{
	RenderWorld w = makeWorld(100);
	HE::GpuSceneMirror m;
	m.update(w);
	w.objectsAllDirty = false;

	const glm::vec4 before = m.instances()[42].world[0];
	w.objects[42].transform = glm::translate(glm::mat4(1.0f), glm::vec3(50.0f, 1.0f, 0.0f));
	w.dirtyObjects = { 42 };
	++w.walkSerial; m.update(w);
	CHECK(m.uploadBytes() == sizeof(HE::GpuInstance));
	CHECK(m.instances()[42].world[1].w == doctest::Approx(1.0f));
	CHECK(m.instances()[42].prevWorld[0] == before);   // last frame's matrix as the previous one

	w.dirtyObjects.clear();
	++w.walkSerial; m.update(w);
	CHECK(m.uploadBytes() == sizeof(HE::GpuInstance));
	CHECK(m.instances()[42].prevWorld[0] == m.instances()[42].world[0]);

	++w.walkSerial; m.update(w);
	CHECK(m.uploadBytes() == 0);
}

TEST_CASE("GpuScene: params and sections are patched in their own tables")
{
	RenderWorld w = makeWorld(40);
	HE::GpuSceneMirror m;
	m.update(w);
	w.objectsAllDirty = false;

	// A changed override: the instance and its one param entry.
	w.objects[8].paramOverride[0] = 7.0f;
	w.dirtyObjects = { 8 };
	++w.walkSerial; m.update(w);
	CHECK(m.uploadBytes() == sizeof(HE::GpuInstance) + 64 * sizeof(float));
	CHECK(m.params()[size_t(m.instances()[8].paramIndex) * 64] == 7.0f);

	// The override gone: its entry is freed and reused by the next object that gets one.
	const int32_t freed = m.instances()[8].paramIndex;
	w.objects[8].paramOverride.clear();
	w.objects[9].paramOverride.assign(64, 3.0f);
	w.dirtyObjects = { 8, 9 };
	++w.walkSerial; m.update(w);
	CHECK(m.instances()[8].paramIndex == -1);
	CHECK(m.instances()[9].paramIndex == freed);

	// A third section: a new run, the old one left as garbage.
	w.objects[10].sections.push_back(RenderSection{ 6, 3 });
	w.dirtyObjects = { 10 };
	++w.walkSerial; m.update(w);
	CHECK(m.instances()[10].sectionCount == 3);
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Sections).size() == 1);
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Sections)[0].bytes == 3 * sizeof(HE::GpuSection));
}

TEST_CASE("GpuScene: an invalid bound is picked up once a refine fills it")
{
	RenderWorld w = makeWorld(10);
	w.objects[3].worldBounds = HE::AABB{};
	HE::GpuSceneMirror m;
	m.update(w);
	CHECK((m.instances()[3].flags & HE::kInstBoundsValid) == 0);
	w.objectsAllDirty = false;
	w.objects[3].refineWorldBounds(HE::AABB{ glm::vec3(-1.0f), glm::vec3(1.0f) });
	++w.walkSerial; m.update(w);
	CHECK((m.instances()[3].flags & HE::kInstBoundsValid) != 0);
	CHECK(m.uploadBytes() == sizeof(HE::GpuInstance));
	++w.walkSerial; m.update(w);
	CHECK(m.uploadBytes() == 0);
}

TEST_CASE("GpuScene: a spawn grows the table by its slot, a destroy shrinks it without a full upload")
{
	RenderWorld w = makeWorld(20);
	HE::GpuSceneMirror m;
	m.update(w);
	w.objectsAllDirty = false;

	RenderWorld bigger = makeWorld(21);
	bigger.objectsAllDirty = false;
	bigger.walkSerial = 2;
	bigger.dirtyObjects = { 20 };
	m.update(bigger);
	CHECK(m.instances().size() == 21);
	// Object 20 carries params (every 4th) and two sections (every 5th): its record, one param entry, two sections.
	const size_t one = sizeof(HE::GpuInstance) + 64 * sizeof(float) + 2 * sizeof(HE::GpuSection);
	CHECK(m.uploadBytes() == one);

	// The pool moved its last entity (slot 20) into the hole at 4 and dropped the tail.
	RenderWorld smaller = makeWorld(20);
	smaller.objects[4] = bigger.objects[20];
	smaller.objectsAllDirty = false;
	smaller.walkSerial = 3;
	smaller.dirtyObjects = { 4 };
	m.update(smaller);
	CHECK(m.instances().size() == 20);
	CHECK(m.instances()[4].paramIndex >= 0);   // slot 4 had an entry and keeps it for the moved object's params
	CHECK(m.instances()[4].sectionCount == 2);
	CHECK(m.uploadBytes() == one);   // only slot 4: the dropped tail costs no upload
}

TEST_CASE("GpuScene: a walk the mirror did not see rebuilds it whole, the same walk twice changes nothing")
{
	RenderWorld w = makeWorld(50);
	HE::GpuSceneMirror m;
	m.update(w);
	w.objectsAllDirty = false;
	w.objects[7].transform[3].x += 2.0f;
	w.dirtyObjects = { 7 };
	w.walkSerial += 2;   // one walk in between went to another consumer: its dirty list is lost
	m.update(w);
	CHECK(m.uploadBytes() == m.bytes(HE::GpuSceneMirror::Instances) + m.bytes(HE::GpuSceneMirror::Params)
	                       + m.bytes(HE::GpuSceneMirror::Sections) + m.bytes(HE::GpuSceneMirror::Extras));
	CHECK(m.matchesRebuild(w));
	m.update(w);         // the same walk again
	CHECK(m.uploadBytes() == 0);
	CHECK(m.matchesRebuild(w));
}

TEST_CASE("GpuScene: a tint or landscape weight change reaches the extras table and nothing else of the instance")
{
	RenderWorld w = makeWorld(12);
	HE::GpuSceneMirror m;
	m.update(w);
	w.objectsAllDirty = false;
	w.objects[3].instanceTint = glm::vec4(0.5f, 0.25f, 1.0f, 0.75f);
	w.objects[3].weightmapTextureId = HE::UUID{ 9, 9 };
	w.dirtyObjects = { 3 };
	++w.walkSerial; m.update(w);
	CHECK(m.extras()[3].tint == glm::vec4(0.5f, 0.25f, 1.0f, 0.75f));
	CHECK(m.extras()[3].weightmapId == m.textureIdOf(HE::UUID{ 9, 9 }));
	CHECK(m.extras()[2].weightmapId == 0u);
	REQUIRE(m.dirtyRanges(HE::GpuSceneMirror::Extras).size() == 1);
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Extras)[0].offset == 3 * sizeof(HE::GpuInstanceExtra));
	CHECK(m.uploadBytes() == sizeof(HE::GpuInstance) + sizeof(HE::GpuInstanceExtra));
	CHECK(m.matchesRebuild(w));
}

TEST_CASE("GpuScene: the mesh table fills from the backend's cache, waits for unloaded meshes, follows a sculpt")
{
	RenderWorld w = makeWorld(30);   // three meshes {1,1} {1,2} {1,3}
	HE::GpuSceneMirror m;
	m.update(w);
	std::unordered_map<HE::UUID, HE::GpuMeshEntry> cache{ { HE::UUID{ 1, 1 }, { 0, 36, 0, 0 } },
	                                                     { HE::UUID{ 1, 2 }, { 36, 6, 24, 0 } } };   // {1,3} not uploaded yet
	const HE::GpuSceneMirror::MeshLookup lookup = [&](const HE::UUID& id, HE::GpuMeshEntry& e) {
		const auto it = cache.find(id);
		if (it == cache.end()) return false;
		e = it->second;
		return true;
	};
	m.resolveMeshes(lookup);
	REQUIRE(m.meshes().size() == 4);   // [0] = none
	const uint32_t a = m.instances()[0].meshId, b = m.instances()[1].meshId, c = m.instances()[2].meshId;
	CHECK(m.meshes()[a].resident == 1);
	CHECK(m.meshes()[b].firstIndex == 36);
	CHECK(m.meshes()[b].baseVertex == 24);
	CHECK(m.meshes()[c].resident == 0);
	CHECK(m.meshesMatch(lookup));
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Meshes).size() == 1);   // ids 1 and 2, one range

	m.resolveMeshes(lookup);   // nothing new
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Meshes).empty());

	cache[HE::UUID{ 1, 3 }] = { 42, 3, 30, 0 };   // a draw uploaded it
	CHECK_FALSE(m.meshesMatch(lookup));         // verify would catch a missed resolve
	m.resolveMeshes(lookup);
	CHECK(m.meshes()[c].firstIndex == 42);
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Meshes).size() == 1);

	m.invalidateMesh(HE::UUID{ 1, 2 });   // sculpt: dropped, then uploaded at a new place
	cache.erase(HE::UUID{ 1, 2 });
	m.resolveMeshes(lookup);
	CHECK(m.meshes()[b].resident == 0);
	CHECK(m.dirtyRanges(HE::GpuSceneMirror::Meshes).size() == 1);   // the zeroed entry goes up too
	cache[HE::UUID{ 1, 2 }] = { 100, 6, 50, 0 };
	m.resolveMeshes(lookup);
	CHECK(m.meshes()[b].firstIndex == 100);
	CHECK(m.meshesMatch(lookup));
}
