#include "doctest.h"

#include "McpToolHooks.h"
#include "EditorCommands.h"

#include <HorizonScene/TerrainMeshGenerator.h>   // terrainHeightAt
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/SplineComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h>
#include <HorizonScene/Components/TransformComponent.h>

#include <cmath>
#include <string>
#include <vector>

// ─── Shaping the ground from outside the editor ──────────────────────────────
// The terrain tools work on a tile landscape through the editor's edit session.
// What they do to real tiles (read, sculpt, paint, a lake, undo) is asked in
// tests/test_landscape_world_ui.cpp, which has a pack and a runtime. Here, with
// a stand-in for the edit session: what is registered, what a client is told
// about an entity that is not a tile landscape, and that a request a client can
// correct is refused under the code it branches on, before any ground is touched.

using HE::Ed::EditorCommands;
using HE::Ed::McpTerrainHooks;
using HE::Ed::McpTool;
using HE::Ed::McpToolRegistry;
using HE::Ed::ToolResult;
using nlohmann::json;

namespace {

struct Fixture
{
	HorizonWorld    world;
	EditorCommands  cmds;
	McpToolRegistry registry;

	bool playing = false;
	// The stand-in edit session: one 100 m region, handed out for every area, and
	// a count of the undo steps the tools took.
	bool             reachable = true;
	TerrainComponent region;
	int              steps = 0;

	Fixture()
	{
		cmds.setWorld(&world);
		region.sizeX = 100.0f; region.sizeZ = 100.0f;
		region.resolution = 17;
		region.seed = 0;

		McpTerrainHooks th;
		th.tiles.playing = [this] { return playing; };
		th.tiles.whyNot  = [this] { return reachable ? std::string() : std::string("The landscape's pack is not open."); };
		th.tiles.extent  = [](glm::dvec2& size, float& lo, float& hi) { size = glm::dvec2(1024.0); lo = -500.0f; hi = 500.0f; return true; };
		th.tiles.region  = [this](HorizonWorld&, double x, double z, double, glm::dvec3& centre) {
			centre = glm::dvec3(x, 0.0, z);
			return &region;
		};
		th.tiles.step    = [this](const char*, const std::function<void()>& edit) { edit(); ++steps; };
		th.tiles.heightAt = [](double, double, float& out, bool& exact) { out = 0.0f; exact = true; return true; };
		HE::Ed::registerTerrainTools(registry, cmds, std::move(th));
	}

	Entity makeLandscape()
	{
		const Entity e = world.createEntity("Landscape");
		world.registry().emplace<LandscapeWorldComponent>(e).pack = "Content/Landscape/World.hlp";
		return e;
	}

	ToolResult call(const std::string& name, const json& args = json::object())
	{
		const McpTool* t = registry.find(name);
		REQUIRE_MESSAGE(t != nullptr, "no such tool registered: " << name);
		return t->handler(args);
	}

	std::string uuid(Entity e) { return HE::Ed::uuidOf(world, e); }
};

std::string codeOf(const ToolResult& r) { return r.isError ? r.errorCode : std::string("ok"); }

} // namespace


TEST_CASE("Every terrain tool arrives with a schema and a name a client can use")
{
	Fixture f;

	const char* expected[] = { "terrain_info", "terrain_heightmap",
	                           "terrain_sculpt", "terrain_mountain", "terrain_paint",
	                           "terrain_lake" };
	for (const char* name : expected)
	{
		const McpTool* t = f.registry.find(name);
		REQUIRE_MESSAGE(t != nullptr, "missing tool: " << name);
		CHECK(McpToolRegistry::enforceNameRule(t->name));
		CHECK(t->inputSchema.is_object());
		CHECK(t->inputSchema["type"] == "object");
		CHECK_FALSE(t->description.empty());
	}

	// The three that change the scene are marked — that flag is what makes the
	// bridge write the `MCP:` console line a human searches for afterwards.
	CHECK(f.registry.find("terrain_sculpt")->mutates);
	CHECK(f.registry.find("terrain_mountain")->mutates);
	CHECK(f.registry.find("terrain_paint")->mutates);
	CHECK_FALSE(f.registry.find("terrain_info")->mutates);
	CHECK_FALSE(f.registry.find("terrain_heightmap")->mutates);
}

TEST_CASE("terrain_info lists the tile landscapes, and says when one cannot be reached")
{
	Fixture f;
	const Entity land = f.makeLandscape();

	const ToolResult all = f.call("terrain_info");
	REQUIRE_MESSAGE(!all.isError, codeOf(all));
	REQUIRE(all.content["tileLandscapes"].size() == 1);
	CHECK(all.content["tileLandscapes"][0]["uuid"] == f.uuid(land));
	CHECK(all.content["tileLandscapes"][0]["pack"] == "Content/Landscape/World.hlp");
	CHECK(all.content["tileLandscapes"][0]["editable"] == true);
	CHECK(all.content["tileLandscapes"][0]["bounds"]["maxX"].get<double>() == doctest::Approx(1024.0));

	// Not reachable right now (no open pack, a pack job): listed, not editable, and
	// asking for it by uuid answers with the reason.
	f.reachable = false;
	CHECK(f.call("terrain_info").content["tileLandscapes"][0]["editable"] == false);
	const ToolResult one = f.call("terrain_info", json{ { "uuid", f.uuid(land) } });
	CHECK(codeOf(one) == "invalid_payload");
	CHECK(one.errorMessage.find("pack is not open") != std::string::npos);
}

TEST_CASE("A landscape of the old single kind is named as one, not as 'not a landscape'")
{
	Fixture f;
	const Entity old = f.world.createEntity("Old Ground");
	f.world.registry().emplace<TerrainComponent>(old);

	const ToolResult r = f.call("terrain_sculpt", json{ { "uuid", f.uuid(old) }, { "x", 0.0 }, { "z", 0.0 } });
	CHECK(codeOf(r) == "invalid_payload");
	CHECK(r.errorMessage.find("converts it") != std::string::npos);
	CHECK(f.call("terrain_info").content["tileLandscapes"].empty());
	CHECK(f.steps == 0);
}

TEST_CASE("A dab that moves the ground is one step of the edit session, one that moves nothing is none")
{
	Fixture f;
	const std::string id = f.uuid(f.makeLandscape());

	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", id }, { "x", 300.0 }, { "z", 300.0 },
		{ "op", "raise" }, { "radius", 10.0 }, { "falloff", 0.0 }, { "amount", 5.0 } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"].get<int>() > 0);
	CHECK(r.content["heightAtCenter"].get<float>() == doctest::Approx(5.0f));
	CHECK(f.steps == 1);
	// The region is centred under the dab, so its middle vertex took it.
	CHECK(f.region.sculptHeights[8 * 17 + 8] == doctest::Approx(5.0f));

	const ToolResult none = f.call("terrain_sculpt", json{
		{ "uuid", id }, { "x", 300.0 }, { "z", 300.0 }, { "amount", 0.0 } });
	REQUIRE_MESSAGE(!none.isError, codeOf(none));
	CHECK(none.content["changed"] == 0);
	CHECK(none.content["regenerated"] == false);
	CHECK(f.steps == 1);
}


TEST_CASE("terrain_mountain grows on the region under its centre and hands its paths back as world points")
{
	Fixture f;
	const std::string id = f.uuid(f.makeLandscape());

	const ToolResult r = f.call("terrain_mountain", json{
		{ "uuid", id }, { "x", 300.0 }, { "z", 400.0 }, { "radius", 30.0 },
		{ "maxHeight", 20.0 }, { "paths", 1 } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"].get<int>() > 0);
	CHECK(r.content["touchedMax"].get<float>() > 5.0f);
	CHECK(f.steps == 1);
	// The centre is the region's middle, so the paths lie around the world centre
	// that was asked for, not around the region's own zero.
	REQUIRE(r.content["paths"].size() == 1);
	for (const json& pt : r.content["paths"][0])
	{
		CHECK(std::abs(pt[0].get<float>() - 300.0f) <= 31.0f);
		CHECK(std::abs(pt[2].get<float>() - 400.0f) <= 31.0f);
	}
}

TEST_CASE("terrain_sculpt refuses what a client can correct, under the code it branches on")
{
	Fixture f;
	const Entity e = f.makeLandscape();

	CHECK(codeOf(f.call("terrain_sculpt", json{
		{ "uuid", "not-a-uuid" }, { "x", 0.0 }, { "z", 0.0 } })) == "not_found");

	// An entity that exists but is not a landscape — the mistake a "not found"
	// would send a client in a circle over.
	const Entity crate = f.world.createEntity("Crate");
	CHECK(codeOf(f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(crate) }, { "x", 0.0 }, { "z", 0.0 } })) == "invalid_payload");

	CHECK(codeOf(f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "op", "melt" } })) == "invalid_payload");

	CHECK(codeOf(f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "radius", 0.0 }, { "falloff", 0.0 } })) == "invalid_payload");

	// x and z are the position, and a missing one is not the same as zero.
	CHECK(codeOf(f.call("terrain_sculpt", json{ { "uuid", f.uuid(e) },
	                                            { "x", 200.0 } })) == "invalid_payload");

	f.playing = true;
	CHECK(codeOf(f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "amount", 5.0 } })) == "play_mode");
}

TEST_CASE("terrain_mountain refuses what a client can correct, under the code it branches on")
{
	Fixture f;
	const Entity e = f.makeLandscape();
	const std::string id = f.uuid(e);
	auto with = [&](json extra) {
		json a{ { "uuid", id }, { "x", 200.0 }, { "z", -50.0 }, { "radius", 20.0 } };
		for (auto it = extra.begin(); it != extra.end(); ++it) a[it.key()] = it.value();
		return codeOf(f.call("terrain_mountain", a));
	};

	CHECK(codeOf(f.call("terrain_mountain", json{
		{ "uuid", "not-a-uuid" }, { "x", 0.0 }, { "z", 0.0 }, { "radius", 5.0 } })) == "not_found");
	// No centre, and no size at all — neither is the same as zero.
	CHECK(codeOf(f.call("terrain_mountain", json{
		{ "uuid", id }, { "x", 200.0 }, { "radius", 20.0 } })) == "invalid_payload");
	CHECK(codeOf(f.call("terrain_mountain", json{
		{ "uuid", id }, { "x", 200.0 }, { "z", -50.0 } })) == "invalid_payload");
	// Only one of the two ellipse radii and no round one to fall back on.
	CHECK(codeOf(f.call("terrain_mountain", json{
		{ "uuid", id }, { "x", 200.0 }, { "z", -50.0 }, { "radiusX", 20.0 } })) == "invalid_payload");

	CHECK(with({ { "radius", 0.0 } })     == "invalid_payload");
	CHECK(with({ { "radiusZ", -3.0 } })   == "invalid_payload");
	CHECK(with({ { "falloff", -1.0 } })   == "invalid_payload");
	CHECK(with({ { "roughness", 1.5 } })  == "invalid_payload");
	CHECK(with({ { "octaves", 0 } })      == "invalid_payload");
	CHECK(with({ { "octaves", 13 } })     == "invalid_payload");
	CHECK(with({ { "frequency", 0.0 } })  == "invalid_payload");
	CHECK(with({ { "ridges", 1.5 } })     == "invalid_payload");
	CHECK(with({ { "erosion", -0.1 } })   == "invalid_payload");
	CHECK(with({ { "terraces", -1 } })    == "invalid_payload");
	CHECK(with({ { "terraceSharpness", 2.0 } }) == "invalid_payload");
	CHECK(with({ { "paths", 9 } })        == "invalid_payload");
	CHECK(with({ { "pathWidth", 0.0 } })  == "invalid_payload");
	CHECK(with({ { "pathMaxGrade", 0.0 } }) == "invalid_payload");
	// None of those left anything behind.
	CHECK(f.steps == 0);

	f.playing = true;
	CHECK(with({}) == "play_mode");
}

TEST_CASE("terrain_paint refuses a layer a landscape does not have")
{
	Fixture f;
	const Entity e = f.makeLandscape();

	CHECK(codeOf(f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "layer", 12 } })) == "invalid_payload");
	CHECK(codeOf(f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "layer", -1 } })) == "invalid_payload");
	CHECK(codeOf(f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "layer", 0 }, { "strength", 3.0 } })) == "invalid_payload");

	f.playing = true;
	CHECK(codeOf(f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "layer", 1 } })) == "play_mode");
}

// ── The brush maths on its own ───────────────────────────────────────────────
// TerrainSculpt is a value in, a value out — worth asking directly, because the
// tools above can only show that SOMETHING moved.

TEST_CASE("TerrainSculpt::apply falls off linearly and stops at radius + falloff")
{
	TerrainComponent tc;
	tc.sizeX = 100.0f; tc.sizeZ = 100.0f; tc.resolution = 101; tc.seed = 0;

	const TerrainSculpt::Result r = TerrainSculpt::apply(
		tc, 0.0f, 0.0f, TerrainSculpt::Op::Raise, 10.0f, 10.0f, 4.0f);
	REQUIRE(r.ok);
	CHECK(r.changed > 0);

	// Sampled between grid points, so the tolerance is the grid's, not the
	// brush's: 101 snaps to 129 and one cell is 0.78 m of a 4 m ramp.
	CHECK(terrainHeightAt(tc, 0.0f, 0.0f)  == doctest::Approx(4.0f));   // full strength
	CHECK(terrainHeightAt(tc, 9.0f, 0.0f)  == doctest::Approx(4.0f));   // inside the disc
	CHECK(terrainHeightAt(tc, 15.0f, 0.0f) == doctest::Approx(2.0f).epsilon(0.05)); // halfway
	CHECK(terrainHeightAt(tc, 25.0f, 0.0f) == doctest::Approx(0.0f));   // past it
}

TEST_CASE("TerrainSculpt::apply smooths toward the neighbourhood, not toward zero")
{
	TerrainComponent tc;
	tc.sizeX = 100.0f; tc.sizeZ = 100.0f; tc.resolution = 33; tc.seed = 0;
	TerrainSculpt::ensureHeights(tc);
	// A single spike on an otherwise flat field.
	tc.sculptHeights[16 * 33 + 16] = 30.0f;

	const TerrainSculpt::Result r = TerrainSculpt::apply(
		tc, 0.0f, 0.0f, TerrainSculpt::Op::Smooth, 8.0f, 0.0f, 1.0f);
	REQUIRE(r.ok);
	// The spike came down, its neighbours came up, and the mean is roughly kept.
	CHECK(tc.sculptHeights[16 * 33 + 16] < 10.0f);
	CHECK(tc.sculptHeights[16 * 33 + 17] > 0.0f);
}

TEST_CASE("TerrainSculpt::apply is honest about a terrain it cannot touch")
{
	TerrainComponent tc;
	tc.sizeX = 0.0f;   // degenerate
	CHECK_FALSE(TerrainSculpt::apply(tc, 0, 0, TerrainSculpt::Op::Raise, 5, 0, 1).ok);

	TerrainComponent ok;
	ok.sizeX = 50.0f; ok.sizeZ = 50.0f; ok.resolution = 17;
	// A legal request that lands nowhere: ok, and nothing changed.
	const TerrainSculpt::Result off = TerrainSculpt::apply(
		ok, 900.0f, 900.0f, TerrainSculpt::Op::Raise, 5, 0, 1);
	CHECK(off.ok);
	CHECK(off.changed == 0);
	CHECK_FALSE(ok.regionDirty);
}

TEST_CASE("TerrainSculpt op names round-trip and an unknown one is refused")
{
	using Op = TerrainSculpt::Op;
	for (Op op : { Op::Raise, Op::Lower, Op::Set, Op::Flatten, Op::Smooth, Op::Roughen })
	{
		Op back{};
		REQUIRE(TerrainSculpt::opFromName(TerrainSculpt::opName(op), back));
		CHECK(static_cast<int>(back) == static_cast<int>(op));
	}
	Op unused{};
	CHECK_FALSE(TerrainSculpt::opFromName("erode", unused));
	CHECK_FALSE(TerrainSculpt::opFromName(nullptr, unused));
}

// ── terrain_lake ─────────────────────────────────────────────────────────────
// The lake itself (water at a level, the bed, undo) is asked on real tiles in
// test_landscape_world_ui.cpp and in test_water_lake.cpp; here, what is refused
// before the lake layer is reached.

namespace {

// A closed spline of sixteen points on a circle (world XZ).
Entity makeLakeSpline(Fixture& f, float cx, float cz, float r)
{
	const Entity e = f.world.createEntity("Shore");
	f.world.registry().emplace<TransformComponent>(e);
	SplineComponent s;
	s.closed = true;
	for (int i = 0; i < 16; ++i)
	{
		const float a = 6.2831853f * static_cast<float>(i) / 16.0f;
		s.controlPoints.emplace_back(cx + r * std::cos(a), 0.0f, cz + r * std::sin(a));
	}
	f.world.registry().emplace<SplineComponent>(e, std::move(s));
	return e;
}

} // namespace

TEST_CASE("terrain_lake is registered, marked as mutating, and says what it takes")
{
	Fixture f;
	const McpTool* t = f.registry.find("terrain_lake");
	REQUIRE(t != nullptr);
	CHECK(McpToolRegistry::enforceNameRule(t->name));
	CHECK(t->mutates);
	CHECK_FALSE(t->description.empty());
	CHECK(t->inputSchema["type"] == "object");
	CHECK(t->inputSchema["required"].size() == 2);
}

TEST_CASE("terrain_lake refuses what a client can correct, under the code it branches on")
{
	Fixture f;
	const Entity e = f.makeLandscape();
	const Entity sp = makeLakeSpline(f, 300.0f, 300.0f, 15.0f);
	const std::string id = f.uuid(e);

	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id } })) == "invalid_payload");                         // no spline
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", "no-such-uuid" } })) == "not_found");
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", id } })) == "invalid_payload");       // a landscape is no spline
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "action", "flood" } })) == "invalid_payload");
	// Reshaping what is not a lake yet says so.
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "action", "reshape" } })) == "invalid_payload");
	CHECK(f.steps == 0);                                                                                         // none of that left anything

	f.playing = true;
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "action", "remove" } })) == "play_mode");
}
