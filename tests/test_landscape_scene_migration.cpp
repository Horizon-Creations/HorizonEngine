// A scene moved off the single landscape (topic 355, step 9; HE::planSceneLandscapeMigration / applySceneLandscapeMigration):
// the plan's refusals, the shift that puts the terrain's south-west corner at (0, 0), and the scene after it (component swapped on
// the same entity, its chunks gone, every top-level entity moved, children left as they were relative to their parents).
#include "doctest.h"
#include "TestFsUtil.h"
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/HierarchyComponent.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/TerrainPaint.h>
#include <algorithm>
#include <HorizonScene/Components/LandscapeWorldComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/TerrainChunkComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapePackBuild.h>
#include <HorizonScene/LandscapeSource.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>

#include <chrono>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using namespace HE;

namespace
{
TerrainComponent smallTerrain()
{
	TerrainComponent tc;
	tc.sizeX = tc.sizeZ = 1024.0f;
	tc.resolution = 33;
	tc.sculptHeights.assign(33u * 33u, 0.0f);
	for (uint32_t i = 0; i < tc.sculptHeights.size(); ++i) tc.sculptHeights[i] = float(i % 33) * 2.0f;   // a slope along x
	return tc;
}

entt::entity place(HorizonWorld& world, const char* name, const glm::vec3& pos)
{
	const entt::entity e = world.createEntity(name);
	world.registry().get_or_emplace<TransformComponent>(e).position = pos;
	return e;
}
} // namespace

TEST_CASE("scene migration: the plan refuses what a tile world cannot take")
{
	{
		HorizonWorld w;
		place(w, "Nothing", glm::vec3(0.0f));
		CHECK_FALSE(planSceneLandscapeMigration(w).ok());   // no terrain
	}
	{
		HorizonWorld w;
		w.registry().emplace<TerrainComponent>(place(w, "A", glm::vec3(0.0f)), smallTerrain());
		w.registry().emplace<TerrainComponent>(place(w, "B", glm::vec3(5000.0f, 0.0f, 0.0f)), smallTerrain());
		const auto plan = planSceneLandscapeMigration(w);
		CHECK_FALSE(plan.ok());
		CHECK(plan.error.find("more than one") != std::string::npos);
	}
	{
		HorizonWorld w;
		const entt::entity t = place(w, "Turned", glm::vec3(0.0f));
		w.registry().emplace<TerrainComponent>(t, smallTerrain());
		w.registry().get<TransformComponent>(t).rotation.y = 30.0f;
		CHECK_FALSE(planSceneLandscapeMigration(w).ok());
	}
	{
		HorizonWorld w;
		w.registry().emplace<TerrainComponent>(place(w, "Old", glm::vec3(0.0f)), smallTerrain());
		w.registry().emplace<LandscapeWorldComponent>(place(w, "New", glm::vec3(0.0f)));
		CHECK_FALSE(planSceneLandscapeMigration(w).ok());   // a tile landscape already
	}
}

TEST_CASE("scene migration: the scene moves with the ground and the terrain's entity becomes the tile landscape")
{
	const fs::path dir = fs::temp_directory_path() /
	                     ("he_scene_migration_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	he_test::removeAllQuiet(dir);
	fs::create_directories(dir);

	HorizonWorld w;
	auto& reg = w.registry();
	const entt::entity terrain = place(w, "Landscape", glm::vec3(100.0f, 5.0f, 200.0f));
	reg.emplace<TerrainComponent>(terrain, smallTerrain());
	reg.emplace_or_replace<MaterialComponent>(terrain).materialAssetId = kAutoLandscapeGroups[2].materialId;   // Grassland
	const entt::entity house = place(w, "House", glm::vec3(10.0f, 0.0f, -20.0f));
	const entt::entity door = place(w, "Door", glm::vec3(1.0f, 2.0f, 3.0f));
	w.reparentEntity(door, house);
	reg.get<TransformComponent>(door).position = glm::vec3(1.0f, 2.0f, 3.0f);   // local to the house
	// A chunk the terrain made (the TerrainSystem's children of the terrain entity).
	const entt::entity chunk = w.createEntity("TerrainChunk");
	w.reparentEntity(chunk, terrain);
	TerrainChunkComponent cc;
	cc.terrain = terrain;
	reg.emplace<TerrainChunkComponent>(chunk, cc);

	const LandscapeSceneMigration plan = planSceneLandscapeMigration(w);
	REQUIRE_MESSAGE(plan.ok(), plan.error);
	CHECK(plan.terrain == terrain);
	// The south-west corner (100 - 512, 200 - 512) goes to (0, 0); the height stays.
	CHECK(plan.shift.x == doctest::Approx(412.0));
	CHECK(plan.shift.y == doctest::Approx(0.0));
	CHECK(plan.shift.z == doctest::Approx(312.0));
	CHECK(plan.params.yOffsetM == doctest::Approx(5.0f));
	CHECK(plan.textureGroup == 2);

	LandscapeMigrateParams params = plan.params;
	params.geometry.tileM = 512.0f;
	params.geometry.hCells = 32;
	params.geometry.wTexels = 16;
	params.geometry.channels = 12;
	const std::string packPath = (dir / "world.hlp").string();
	const LandscapeBuildResult pack = migrateTerrainToPack(*plan.terrainCopy, packPath, params);
	REQUIRE_MESSAGE(pack.ok, pack.error);

	// A failed pack changes nothing.
	LandscapeBuildResult failed;
	CHECK(applySceneLandscapeMigration(w, plan, failed, "x.hlp") == 0);
	CHECK(reg.all_of<TerrainComponent>(terrain));

	const size_t moved = applySceneLandscapeMigration(w, plan, pack, "Content/Landscape/world.hlp");
	CHECK(moved >= 2);   // the landscape's entity and the house (and whatever top-level entities the world makes itself)
	CHECK_FALSE(reg.all_of<TerrainComponent>(terrain));
	REQUIRE(reg.all_of<LandscapeWorldComponent>(terrain));
	const auto& lw = reg.get<LandscapeWorldComponent>(terrain);
	CHECK(lw.pack == "Content/Landscape/world.hlp");
	CHECK(lw.heightMinM == doctest::Approx(pack.heightMinM));
	CHECK(lw.heightScaleM == doctest::Approx(pack.heightScaleM));
	CHECK(lw.textureGroup == 2);
	CHECK(reg.all_of<MaterialComponent>(terrain));   // the ground keeps its material
	CHECK_FALSE(reg.valid(chunk));
	CHECK(reg.get<TransformComponent>(house).position.x == doctest::Approx(422.0f));
	CHECK(reg.get<TransformComponent>(house).position.z == doctest::Approx(292.0f));
	CHECK(reg.get<TransformComponent>(door).position.x == doctest::Approx(1.0f));   // a child keeps its place on its parent
	CHECK(reg.get<TransformComponent>(door).position.z == doctest::Approx(3.0f));
	CHECK(reg.get<TransformComponent>(terrain).position.x == doctest::Approx(512.0f));

	// The pack covers the ground where the terrain was: 2 x 2 tiles of 512 m from (0, 0).
	std::string err;
	const auto src = LandscapePackSource::open(packPath, &err);
	REQUIRE_MESSAGE(src, err);
	CHECK(src->tilesX() == 2);
	CHECK(src->tilesZ() == 2);

	CHECK_FALSE(planSceneLandscapeMigration(w).ok());   // done: there is no terrain left to move
	he_test::removeAllQuiet(dir);
}

// Owner, 29.11.: the group mix and the foliage layers' own masks stay. The shares are in the weights (layers 8..11) and only
// needed their flag; the masks are a tail of the tile (LandscapeTile::foliageMasks) under an id the layer keeps.
TEST_CASE("scene migration: mixed texture groups and the foliage layers' own masks come along, and survive a save")
{
	const fs::path dir = fs::temp_directory_path() /
	                     ("he_scene_migration_mix_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	he_test::removeAllQuiet(dir);
	fs::create_directories(dir);

	HorizonWorld w;
	auto& reg = w.registry();
	const entt::entity terrain = place(w, "Landscape", glm::vec3(0.0f));
	TerrainComponent tc = smallTerrain();   // 1024 m
	TerrainPaint::ensureWeightmap(tc);
	REQUIRE(TerrainPaint::enableGroupMix(tc, 1));                                   // Forest is the base
	const uint32_t wr = tc.weightRes;
	REQUIRE(tc.layerWeights3.size() == static_cast<size_t>(wr) * wr * 4);
	for (uint32_t z = 0; z < wr; ++z)
		for (uint32_t x = wr / 2; x < wr; ++x)                                       // the east half is Desert (group 3)
		{
			uint8_t* s = &tc.layerWeights3[(static_cast<size_t>(z) * wr + x) * 4];
			s[0] = s[1] = s[2] = 0; s[3] = 255;
		}
	reg.emplace<TerrainComponent>(terrain, tc);
	reg.emplace_or_replace<MaterialComponent>(terrain).materialAssetId = kAutoLandscapeMixMaterialId;
	FoliageComponent fol;
	fol.layers.resize(3);
	fol.layers[0].maskRes = 64;                                                     // 16 m texels: 32 a 512 m tile
	fol.layers[0].densityMask.assign(64 * 64, 255);
	for (int z = 0; z < 64; ++z)
		for (int x = 0; x < 32; ++x) fol.layers[0].densityMask[static_cast<size_t>(z) * 64 + x] = 0;   // nothing in the west half
	fol.layers[1].maskRes = 32;                                                     // 32 m texels: 16 a tile
	fol.layers[1].densityMask.assign(32 * 32, 255);
	fol.layers[1].densityMask[20 * 32 + 20] = 77;                                   // one texel, in tile (1, 1)
	// layer 2 has no mask
	reg.emplace<FoliageComponent>(terrain, fol);

	const LandscapeSceneMigration plan = planSceneLandscapeMigration(w);
	REQUIRE_MESSAGE(plan.ok(), plan.error);
	CHECK(plan.mixBaseGroup == 1);
	CHECK(plan.textureGroup == 1);
	REQUIRE(plan.foliageMaskIds.size() == 3);
	CHECK(plan.foliageMaskIds[0] == 1);
	CHECK(plan.foliageMaskIds[1] == 2);
	CHECK(plan.foliageMaskIds[2] == 0);
	CHECK(plan.nextMaskId == 3);
	REQUIRE(plan.params.foliageMasks.size() == 2);
	CHECK(reg.get<FoliageComponent>(terrain).layers[0].maskId == 0);                // the scene is untouched until the pack is written

	LandscapeMigrateParams params = plan.params;
	params.geometry = LandscapeGeometry{};
	params.geometry.hCells = 32;
	params.geometry.wTexels = 16;
	const std::string packPath = (dir / "mix.hlp").string();
	const LandscapeBuildResult pack = migrateTerrainToPack(*plan.terrainCopy, packPath, params);
	REQUIRE_MESSAGE(pack.ok, pack.error);
	std::string err;
	const auto src = LandscapePackSource::open(packPath, &err);
	REQUIRE_MESSAGE(src, err);
	LandscapeTile west, east;
	REQUIRE(src->load({ 0, 0 }, -1, west));
	REQUIRE(src->load({ 1, 1 }, -1, east));
	// Shares: their own 255 beside the paint's 255, Forest in the west tile, Desert in the east one.
	const auto sums = [](const LandscapeTile& t, int texel, int& paint, int& shares) {
		const uint8_t* p = &t.weights[0][static_cast<size_t>(texel) * 12];
		paint = shares = 0;
		for (int k = 0; k < 8; ++k) paint += p[k];
		for (int k = 8; k < 12; ++k) shares += p[k];
		return p;
	};
	int paint = 0, shares = 0;
	const uint8_t* pw = sums(west, 5 * 16 + 3, paint, shares);
	CHECK(paint == 255);
	CHECK(shares == 255);
	CHECK(pw[8 + 1] == 255);
	const uint8_t* pe = sums(east, 5 * 16 + 12, paint, shares);
	CHECK(paint == 255);
	CHECK(shares == 255);
	CHECK(pe[8 + 3] == 255);
	// Masks: layer 0's west half is bare in the west tile at ITS raster (32 a side), and the east tile has none of it (all 255).
	REQUIRE(west.foliageMask(1) != nullptr);
	CHECK(west.foliageMask(1)->side == 32);
	CHECK(west.foliageMask(1)->density == std::vector<uint8_t>(32 * 32, 0));
	CHECK(east.foliageMask(1) == nullptr);
	CHECK(west.foliageMask(2) == nullptr);
	REQUIRE(east.foliageMask(2) != nullptr);
	CHECK(east.foliageMask(2)->side == 16);
	CHECK(east.foliageMask(2)->density[4 * 16 + 4] == 77);                           // texel (20, 20) of 32 is (4, 4) of tile (1, 1)
	CHECK(std::count(east.foliageMask(2)->density.begin(), east.foliageMask(2)->density.end(), uint8_t(255)) == 16 * 16 - 1);

	REQUIRE(applySceneLandscapeMigration(w, plan, pack, "Content/Landscape/mix.hlp") >= 1);
	const auto& lw = reg.get<LandscapeWorldComponent>(terrain);
	CHECK(lw.groupMix());
	CHECK(lw.mixBaseGroup == 1);
	const auto& moved = reg.get<FoliageComponent>(terrain);
	CHECK(moved.layers[0].maskId == 1);
	CHECK(moved.layers[1].maskId == 2);
	CHECK(moved.layers[2].maskId == 0);
	CHECK(moved.layers[0].densityMask.empty());                                     // it lives in the tiles now
	CHECK(moved.nextMaskId == 3);

	// A removed layer's id is not given out again; and the scene file keeps the ids, the counter and the base group.
	FoliageComponent& live = reg.get<FoliageComponent>(terrain);
	live.layers.erase(live.layers.begin() + 1);
	FoliageLayer* added = live.addLayer();
	REQUIRE(added != nullptr);
	CHECK(live.takeMaskId(*added) == 3);
	std::vector<uint8_t> bytes;
	SceneSerializer ser;
	REQUIRE(ser.saveToMemory(w, bytes));
	HorizonWorld back;
	REQUIRE(ser.loadFromMemory(back, bytes));
	bool found = false;
	for (auto [e, blw, bfol] : back.registry().view<LandscapeWorldComponent, FoliageComponent>().each())
	{
		found = true;
		CHECK(blw.mixBaseGroup == 1);
		REQUIRE(bfol.layers.size() == 3);
		CHECK(bfol.layers[0].maskId == 1);
		CHECK(bfol.layers[2].maskId == 3);
		CHECK(bfol.nextMaskId == 4);
	}
	CHECK(found);
	he_test::removeAllQuiet(dir);
}
