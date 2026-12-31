// What of a scene's meshes is in memory: heavy LOD levels only near the camera (LODSystem::isStreamedLevel), a scene's
// meshes only while a scene names them (SceneSystems::releaseUnusedMeshes).
#include "doctest.h"
#include <ContentManager/ContentManager.h>
#include <ContentManager/DefaultAssets.h>
#include <HorizonRendering/ClusterArena.h>
#include <HorizonScene/Components/LODComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LODSystem.h>
#include <HorizonScene/SceneSystems.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{

// An n x n grid; from about 260 on its file is heavier than LODSystem::kStreamedLevelBytes.
HE::UUID writeGrid(ContentManager& cm, const std::string& name, int n)
{
	StaticMeshAsset m;
	m.type = HE::AssetType::StaticMesh;
	m.name = name;
	m.path = name + ".hasset";
	for (int y = 0; y <= n; ++y)
		for (int x = 0; x <= n; ++x)
		{
			const float u = static_cast<float>(x) / static_cast<float>(n), v = static_cast<float>(y) / static_cast<float>(n);
			m.vertices.insert(m.vertices.end(), { u, 0.0f, v });
			m.normals.insert(m.normals.end(), { 0.0f, 1.0f, 0.0f });
			m.uvs.insert(m.uvs.end(), { u, v });
		}
	const auto at = [n](int x, int y) { return static_cast<uint32_t>(y * (n + 1) + x); };
	for (int y = 0; y < n; ++y)
		for (int x = 0; x < n; ++x)
			m.indices.insert(m.indices.end(), { at(x, y), at(x + 1, y + 1), at(x + 1, y), at(x, y), at(x, y + 1), at(x + 1, y + 1) });
	REQUIRE(cm.saveAsset(m));
	return m.id;
}

// A block as Catania's are made: the plain mesh first (what physics reads) and again behind the fine one, a far one last.
struct Fixture
{
	fs::path       root;
	HE::UUID       plain, fine, distant, other;
	ContentManager cm;
	HorizonWorld   world;
	Entity         block{};

	explicit Fixture(const char* name) : root(fs::temp_directory_path() / name), cm(root.string())
	{
		std::error_code ec;
		fs::remove_all(root, ec);
		fs::create_directories(root, ec);
		{
			ContentManager author(root.string());
			plain   = writeGrid(author, "Plain", 300);   // heavy too: never streamed all the same
			fine    = writeGrid(author, "Fine", 320);
			distant = writeGrid(author, "Distant", 4);
			other   = writeGrid(author, "Other", 4);
		}
		cm.scanContentDirectory();
		REQUIRE(cm.storedBytes(plain) >= LODSystem::kStreamedLevelBytes);
		REQUIRE(cm.storedBytes(fine) >= LODSystem::kStreamedLevelBytes);
		block = addBlock(world);
	}
	~Fixture() { std::error_code ec; fs::remove_all(root, ec); }

	Entity addBlock(HorizonWorld& w)
	{
		const Entity e = w.createEntity("Block");
		w.registry().emplace<TransformComponent>(e);
		w.registry().emplace<MeshComponent>(e, MeshComponent{ plain });
		LODComponent lod;
		lod.levels = { { plain, 0.0f }, { fine, 8.0f }, { plain, 22.0f }, { distant, 1.0e6f } };
		w.registry().emplace<LODComponent>(e, lod);
		return e;
	}
	Entity addMesh(HorizonWorld& w, const HE::UUID& id)
	{
		const Entity e = w.createEntity("Mesh");
		w.registry().emplace<TransformComponent>(e);
		w.registry().emplace<MeshComponent>(e, MeshComponent{ id });
		return e;
	}
	HE::UUID drawn() { return world.registry().get<MeshComponent>(block).meshAssetId; }
	std::vector<HE::UUID> tick(float distance, double now)
	{
		LODSystem::bindAssetLevels(world, cm);
		return LODSystem::update(world, glm::vec3(distance, 0.0f, 0.0f), cm, now);
	}
	bool arrives(const HE::UUID& id)
	{
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
		while (!cm.isLoaded(id) && std::chrono::steady_clock::now() < until)
		{
			cm.pollAsyncResults();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return cm.isLoaded(id);
	}
};

bool has(const std::vector<HE::UUID>& ids, const HE::UUID& id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }

} // namespace

TEST_CASE("Mesh residency: a heavy middle level is no load ref, but still a ref; first and last level always load")
{
	Fixture f("he_test_residency_refs");
	const LODComponent lod = f.world.registry().get<LODComponent>(f.block);
	CHECK(LODSystem::isStreamedLevel(lod, f.fine, f.cm));
	CHECK_FALSE(LODSystem::isStreamedLevel(lod, f.plain, f.cm));     // levels[2] too: it is levels[0]'s mesh
	CHECK_FALSE(LODSystem::isStreamedLevel(lod, f.distant, f.cm));
	CHECK_FALSE(LODSystem::isStreamedLevel(lod, f.other, f.cm));     // none of its levels
	LODComponent mirrored = lod;
	mirrored.fromAsset = true;
	CHECK_FALSE(LODSystem::isStreamedLevel(mirrored, f.fine, f.cm));

	CHECK(has(SceneSystems::collectAssetRefs(f.world), f.fine));     // what an export packs
	CHECK_FALSE(has(SceneSystems::collectLoadRefs(f.world, f.cm), f.fine));
	CHECK(SceneSystems::preloadAssetRefs(f.world, f.cm) == 2u);
	CHECK(f.cm.isLoaded(f.plain));
	CHECK(f.cm.isLoaded(f.distant));
	CHECK_FALSE(f.cm.isLoaded(f.fine));

	// Named by an entity as its own mesh, it loads with the scene.
	f.addMesh(f.world, f.fine);
	CHECK(has(SceneSystems::collectLoadRefs(f.world, f.cm), f.fine));

	LODSystem::setLevelStreaming(false);   // the headless dump, HE_LOD_STREAM=0
	CHECK_FALSE(LODSystem::isStreamedLevel(lod, f.fine, f.cm));
	LODSystem::setLevelStreaming(true);
}

TEST_CASE("Mesh residency: a streamed level loads on approach, is stood in for meanwhile, and goes when it was left")
{
	Fixture f("he_test_residency_stream");
	SceneSystems::preloadAssetRefs(f.world, f.cm);

	CHECK(f.tick(15.0f, 0.0).empty());
	CHECK(f.drawn() == f.plain);
	CHECK_FALSE(f.cm.isLoadPending(f.fine));   // out of its band and margin

	f.tick(9.0f, 1.0);
	CHECK(f.cm.isLoadPending(f.fine));         // the margin: asked for before it is drawn
	CHECK(f.drawn() == f.plain);
	f.tick(3.0f, 1.1);
	CHECK(f.drawn() == f.plain);               // on its way: the next coarser resident level
	CHECK(f.world.registry().get<LODComponent>(f.block).current == 2);

	REQUIRE(f.arrives(f.fine));
	f.tick(3.0f, 1.2);
	CHECK(f.drawn() == f.fine);
	CHECK(f.world.registry().get<LODComponent>(f.block).current == 1);

	// Standing in it holds it, however long.
	for (int s = 2; s < 20; ++s) CHECK(f.tick(3.0f, s).empty());
	CHECK(f.cm.isLoaded(f.fine));

	// Left: kept for a while, then unloaded, and the renderer is told.
	CHECK(f.tick(15.0f, 20.0).empty());
	CHECK(f.drawn() == f.plain);
	CHECK(f.tick(15.0f, 22.0).empty());
	const std::vector<HE::UUID> gone = f.tick(15.0f, 26.0);
	REQUIRE(gone.size() == 1u);
	CHECK(gone[0] == f.fine);
	CHECK_FALSE(f.cm.isLoaded(f.fine));
	CHECK(f.cm.isLoaded(f.plain));             // as heavy, never released

	// And again.
	f.tick(3.0f, 30.0);
	CHECK(f.drawn() == f.plain);
	REQUIRE(f.arrives(f.fine));
	f.tick(3.0f, 30.1);
	CHECK(f.drawn() == f.fine);
}

TEST_CASE("Mesh residency: a left level another entity draws as its mesh stays")
{
	Fixture f("he_test_residency_shared");
	const Entity user = f.addMesh(f.world, f.fine);
	SceneSystems::preloadAssetRefs(f.world, f.cm);
	f.tick(3.0f, 0.0);
	CHECK(f.drawn() == f.fine);
	f.tick(15.0f, 1.0);
	CHECK(f.tick(15.0f, 10.0).empty());
	CHECK(f.cm.isLoaded(f.fine));
	f.world.destroyEntity(user);
	CHECK(f.tick(15.0f, 12.0).empty());        // looked at anew only after the hold
	CHECK(f.tick(15.0f, 20.0).size() == 1u);
	CHECK_FALSE(f.cm.isLoaded(f.fine));
}

TEST_CASE("Mesh residency: a level whose file is gone is asked for once and stood in for")
{
	Fixture f("he_test_residency_missing");
	SceneSystems::preloadAssetRefs(f.world, f.cm);
	REQUIRE(f.cm.storedBytes(f.fine) > 0u);
	fs::remove(f.root / "Fine.hasset");
	f.tick(3.0f, 0.0);
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
	while (f.cm.isLoadPending(f.fine) && std::chrono::steady_clock::now() < until) f.cm.pollAsyncResults();
	for (int i = 1; i < 4; ++i)
	{
		f.tick(3.0f, i);
		CHECK_FALSE(f.cm.isLoadPending(f.fine));
		CHECK(f.drawn() == f.plain);
	}
}

TEST_CASE("Mesh residency: another scene releases the old one's meshes and keeps the shared ones")
{
	Fixture f("he_test_residency_scene");
	f.addMesh(f.world, f.other);
	f.addMesh(f.world, HE::kDefaultCubeMeshId);
	SceneSystems::preloadAssetRefs(f.world, f.cm);
	f.tick(3.0f, 0.0);
	REQUIRE(f.arrives(f.fine));
	StaticMeshAsset made;                       // exists in memory only
	made.type = HE::AssetType::StaticMesh;
	made.name = "Made";
	const HE::UUID madeId = f.cm.registerStaticMesh(std::move(made));
	f.addMesh(f.world, madeId);

	const std::vector<HE::UUID> before = SceneSystems::collectAssetRefs(f.world);
	f.world.clear();
	f.addMesh(f.world, f.distant);
	CHECK(SceneSystems::releaseUnusedMeshes(f.world, f.cm, nullptr, before) == 3u);   // plain, fine, other
	CHECK_FALSE(f.cm.isLoaded(f.plain));
	CHECK_FALSE(f.cm.isLoaded(f.fine));
	CHECK_FALSE(f.cm.isLoaded(f.other));
	CHECK(f.cm.isLoaded(f.distant));
	CHECK(f.cm.isLoaded(madeId));
	// The scene comes back whole.
	f.block = f.addBlock(f.world);
	SceneSystems::preloadAssetRefs(f.world, f.cm);
	CHECK(f.cm.isLoaded(f.plain));
}

TEST_CASE("Mesh residency: the cluster arena starts again for a changed mesh, not for one unloaded one")
{
	HE::ClusterArena arena;
	const HE::UUID a{ 1, 1 }, b{ 2, 2 }, c{ 3, 3 };
	arena.meshes[a]; arena.meshes[b]; arena.meshes[c];
	std::vector<HE::UUID> there{ a, b, c };
	const auto loaded = [&](const HE::UUID& id) { return has(there, id); };
	CHECK(arena.restartsWithout(a, loaded));             // still loaded: its content changed
	CHECK_FALSE(arena.restartsWithout(HE::UUID{ 9, 9 }, loaded));
	there = { b, c };
	CHECK_FALSE(arena.restartsWithout(a, loaded));       // one leftover of three
	there = { c };
	CHECK(arena.restartsWithout(a, loaded));             // mostly leftovers
}
