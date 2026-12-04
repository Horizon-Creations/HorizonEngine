#include "doctest.h"

#include "../src/HE_Editor/TerrainSync.h"

#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>

#include <nlohmann/json.hpp>

#include <memory>
#include <vector>

// The component blob of an entity that carries grids (TerrainSync.h): what is left of the landscape sync after the
// single landscape went (topic 355, step 11). The patches that carried the grids themselves went with it.

using HE::Ed::TerrainSync;

namespace {

struct Machine
{
	HorizonWorld world;
	Entity       terrain = entt::null;
	int          id = 0;

	TerrainComponent& tc() { return world.registry().get<TerrainComponent>(terrain); }
};

// Every machine starts from the same landscape, as a session does (snapshot).
std::unique_ptr<Machine> makeMachine(int id, bool sculpted = true, bool foliage = false)
{
	auto m = std::make_unique<Machine>();
	m->id = id;
	m->terrain = m->world.createEntity("Landscape");
	TerrainComponent tc;
	tc.sizeX = tc.sizeZ = 64.0f;
	tc.resolution = 65;   // already on the 2ⁿ+1 ladder
	if (sculpted) tc.sculptHeights.assign(65u * 65u, 0.0f);
	tc.dirty = false;
	tc.builtRes = 65;
	m->world.registry().emplace<TerrainComponent>(m->terrain, std::move(tc));
	if (foliage)
	{
		FoliageComponent fol;
		fol.layers[0].maskRes = 32;
		fol.dirty = false;
		fol.layers[0].dirty = false;
		m->world.registry().emplace<FoliageComponent>(m->terrain, std::move(fol));
	}
	return m;
}
} // namespace

TEST_CASE("Landscape sync: the component blob leaves the grids out, and the receiver keeps its own")
{
	auto m = makeMachine(1, true, true);
	TerrainSculpt::apply(m->tc(), 0.0f, 0.0f, TerrainSculpt::Op::Raise, 6.0f, 2.0f, 4.0f);
	TerrainPaint::ensureWeightmap(m->tc());
	const std::vector<float> heights = m->tc().sculptHeights;

	const std::vector<std::uint8_t> blob = TerrainSync::serializeWithoutGrids(m->world, m->terrain);
	const nlohmann::json j = nlohmann::json::from_cbor(blob);
	REQUIRE(j.contains("terrain"));
	CHECK_FALSE(j["terrain"].contains("sculptHeightsB64"));
	CHECK_FALSE(j["terrain"].contains("layerWeightsB64"));
	CHECK(j.contains("foliage"));
	// Set aside, not taken away.
	CHECK(m->tc().sculptHeights == heights);
	CHECK_FALSE(m->tc().layerWeights.empty());

	// A peer's whole-entity blob: same settings, no grids.
	auto peer = makeMachine(2, true, true);
	peer->tc().sculptHeights = heights;
	peer->tc().layerWeights = m->tc().layerWeights;
	peer->tc().weightRes = m->tc().weightRes;
	peer->tc().weightsDirty = false;
	REQUIRE(TerrainSync::replaceKeepingGrids(peer->world, peer->terrain, blob));
	CHECK(peer->tc().sculptHeights == heights);
	CHECK(peer->tc().layerWeights == m->tc().layerWeights);
	CHECK_FALSE(peer->tc().dirty);
	CHECK(peer->tc().builtRes == 65);
	CHECK(peer->world.registry().all_of<FoliageComponent>(peer->terrain));

	// A full blob (an older sender, a session undo) still brings its grids.
	const std::vector<std::uint8_t> full = SceneSerializer().serializeEntityComponents(m->world, m->terrain);
	peer->tc().sculptHeights.assign(65u * 65u, 9.0f);
	REQUIRE(TerrainSync::replaceKeepingGrids(peer->world, peer->terrain, full));
	CHECK(peer->tc().sculptHeights == heights);
	CHECK(peer->tc().dirty);
}
