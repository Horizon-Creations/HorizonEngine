#include "doctest.h"

#include "McpToolHooks.h"
#include "EditorCommands.h"
#include "EditorUndo.h"
#include "CollabUndo.h"

#include <HorizonScene/TerrainMeshGenerator.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/TransformHierarchy.h>
#include <HorizonScene/WaterBrush.h>
#include <HorizonScene/WaterField.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/SplineComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h>
#include <HorizonScene/Components/TransformComponent.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// ─── Shaping the ground from outside the editor ──────────────────────────────
// The five terrain tools exist because entity_set_components can only hand a
// landscape over as base64. What is worth asking of them is what a running
// editor could not be asked without a project, a window and a pair of eyes:
//
//   • does a dab at a WORLD position move the ground under that position and
//     nowhere else — the terrain sits at a non-zero origin in most of these
//     cases on purpose, because a landscape at [0,0,0] hides every missing
//     conversion,
//   • is the edit really a gateway command (does undo put the ground back),
//   • do the never-serialised runtime fields survive the round trip through the
//     scene JSON — the weightmap texture uuid above all, because losing it
//     registers a SECOND texture on the next tick and abandons the first, once
//     per call, invisibly,
//   • does a request that touches nothing come back as "nothing happened"
//     rather than as a refusal, and does a refusal arrive under the code a
//     client is supposed to branch on.

using HE::Ed::EditorCommands;
using HE::Ed::McpTerrainHooks;
using HE::Ed::McpTool;
using HE::Ed::McpToolRegistry;
using HE::Ed::Origin;
using HE::Ed::ToolResult;
using nlohmann::json;

namespace {

// The gateway wired the way EditorApplication wires it, minus the editor —
// modelled on tests/test_mcp_tools_entity.cpp's harness on purpose, so there is
// one theory of how the editor behaves rather than two.
struct Fixture
{
	HorizonWorld    world;
	EditorCommands  cmds;
	EditorUndo      snapshotUndo;
	CollabUndo      collabUndo;
	McpToolRegistry registry;

	HE::Ed::SnapshotUndoSink snapshotSink{ &snapshotUndo, [this] { return playing; } };
	HE::Ed::CollabUndoSink   collabSink{ &collabUndo };

	bool playing   = false;
	int  regenCalls = 0;

	Fixture()
	{
		snapshotUndo.setWorld(&world);
		cmds.setWorld(&world);

		EditorCommands::Hooks h;
		h.isPlaying = [this] { return playing; };
		h.inSession = [] { return false; };
		h.nowMs     = [] { return std::uint64_t{ 0 }; };
		cmds.setHooks(std::move(h));
		cmds.setUndoSinks(&snapshotSink, &collabSink);

		McpTerrainHooks th;
		th.regenerate = [this] { ++regenCalls; };
		HE::Ed::registerTerrainTools(registry, cmds, std::move(th));
	}

	// A landscape at a deliberately non-zero origin: 100×100 metres centred on
	// (200, 0, -50), flat (seed 0) unless a test says otherwise.
	Entity makeTerrain(const glm::vec3& at = glm::vec3(200.0f, 0.0f, -50.0f),
	                   std::uint32_t res = 17)
	{
		const Entity e = world.createEntity("Landscape");
		auto& reg = world.registry();
		TransformComponent xf;
		xf.position = at;
		reg.emplace<TransformComponent>(e, xf);
		TerrainComponent tc;
		tc.sizeX = 100.0f; tc.sizeZ = 100.0f;
		tc.resolution = res;
		tc.seed = 0;
		reg.emplace<TerrainComponent>(e, tc);
		return e;
	}

	ToolResult call(const std::string& name, const json& args = json::object())
	{
		const McpTool* t = registry.find(name);
		REQUIRE_MESSAGE(t != nullptr, "no such tool registered: " << name);
		return t->handler(args);
	}

	std::string uuid(Entity e) { return HE::Ed::uuidOf(world, e); }

	TerrainComponent& terrain(Entity e) { return world.registry().get<TerrainComponent>(e); }
};

std::string codeOf(const ToolResult& r) { return r.isError ? r.errorCode : std::string("ok"); }

// World Y of the ground under a world XZ, read the way the renderer reads it.
float groundAt(Fixture& f, Entity e, float wx, float wz)
{
	const auto& tc = f.terrain(e);
	const glm::vec3 wp = HE::worldPositionOf(f.world, e);
	return wp.y + terrainHeightAt(tc, wx - wp.x, wz - wp.z);
}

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

TEST_CASE("terrain_info lists a tile landscape apart, and a terrain tool on one says what it is")
{
	Fixture f;
	const Entity land = f.world.createEntity("Tile Ground");
	auto& lw = f.world.registry().emplace<LandscapeWorldComponent>(land);
	lw.pack = "Content/Landscape/World.hlp";

	const ToolResult all = f.call("terrain_info");
	REQUIRE_MESSAGE(!all.isError, codeOf(all));
	CHECK(all.content["count"] == 0);
	REQUIRE(all.content["tileLandscapes"].size() == 1);
	CHECK(all.content["tileLandscapes"][0]["uuid"] == f.uuid(land));
	CHECK(all.content["tileLandscapes"][0]["pack"] == "Content/Landscape/World.hlp");
	CHECK(all.content["tileLandscapes"][0]["editable"] == false);

	const ToolResult one = f.call("terrain_info", json{ { "uuid", f.uuid(land) } });
	CHECK(one.isError);
	CHECK(one.errorMessage.find("tile landscape") != std::string::npos);
}

TEST_CASE("terrain_info finds the landscapes and reports the world rectangle they cover")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	const ToolResult all = f.call("terrain_info");
	REQUIRE_MESSAGE(!all.isError, codeOf(all));
	REQUIRE(all.content["count"] == 1);
	const json& t = all.content["terrains"][0];

	CHECK(t["uuid"] == f.uuid(e));
	CHECK(t["name"] == "Landscape");
	// Bounds are WORLD, so the terrain's own position has to be in them.
	CHECK(t["bounds"]["minX"].get<float>() == doctest::Approx(150.0f));
	CHECK(t["bounds"]["maxX"].get<float>() == doctest::Approx(250.0f));
	CHECK(t["bounds"]["minZ"].get<float>() == doctest::Approx(-100.0f));
	CHECK(t["bounds"]["maxZ"].get<float>() == doctest::Approx(0.0f));
	CHECK(t["gridStep"][0].get<float>() == doctest::Approx(100.0f / 16.0f));
	CHECK(t["sculpted"] == false);
	CHECK(t["painted"] == false);
	// 17 is already 2⁴+1, so nothing is going to move under the client.
	CHECK_FALSE(t.contains("resolutionSnapsTo"));

	// The same call for one uuid answers with just that one.
	const ToolResult one = f.call("terrain_info", json{ { "uuid", f.uuid(e) } });
	REQUIRE_MESSAGE(!one.isError, codeOf(one));
	CHECK(one.content["count"] == 1);
}

TEST_CASE("terrain_info warns that a non-2ⁿ+1 resolution will move under the client")
{
	Fixture f;
	f.makeTerrain(glm::vec3(0.0f), /*res=*/128);

	const ToolResult info = f.call("terrain_info");
	REQUIRE_MESSAGE(!info.isError, codeOf(info));
	CHECK(info.content["terrains"][0]["resolutionSnapsTo"] == 129);
}

TEST_CASE("terrain_sculpt raises the ground under the world position it was given")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	// Dead centre of the landscape, in WORLD coordinates.
	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "op", "raise" }, { "radius", 10.0 }, { "falloff", 0.0 }, { "amount", 5.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"].get<int>() > 0);
	CHECK(r.content["heightAtCenter"].get<float>() == doctest::Approx(5.0f));

	// Under the brush: raised. Well outside it: untouched. A brush that got the
	// world→local conversion wrong would land 200 metres away, i.e. off the
	// landscape entirely — which is exactly why the terrain is not at the origin.
	CHECK(groundAt(f, e, 200.0f, -50.0f) == doctest::Approx(5.0f));
	CHECK(groundAt(f, e, 240.0f, -90.0f) == doctest::Approx(0.0f));

	// It went through the gateway, so the editor can take it back. Undo restores
	// a whole-world snapshot, which mints new entt handles — the uuid is the only
	// address that survives it, which is exactly why the tools take one.
	CHECK(f.regenCalls == 1);
	const std::string id = f.uuid(e);
	REQUIRE(f.snapshotUndo.undo());
	const Entity after = HE::Ed::entityByUuid(f.world, id);
	REQUIRE((after != entt::null));
	CHECK(groundAt(f, after, 200.0f, -50.0f) == doctest::Approx(0.0f));
}

TEST_CASE("terrain_sculpt 'set' lands on the world height it was asked for, offset and all")
{
	Fixture f;
	// The landscape itself sits 30 metres up: a tool that forgot to subtract the
	// entity's own Y would put the ground at 42 instead of 12.
	const Entity e = f.makeTerrain(glm::vec3(0.0f, 30.0f, 0.0f));

	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 0.0 }, { "z", 0.0 },
		{ "op", "set" }, { "height", 42.0 }, { "radius", 12.0 }, { "falloff", 0.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["heightAtCenter"].get<float>() == doctest::Approx(42.0f));
	CHECK(groundAt(f, e, 0.0f, 0.0f) == doctest::Approx(42.0f));
	// Stored terrain-LOCAL, which is what the mesh generator reads.
	const auto& tc = f.terrain(e);
	CHECK(tc.sculptHeights[8 * 17 + 8] == doctest::Approx(12.0f));

	// And 'set' without a height is refused rather than guessed at.
	const ToolResult bad = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 0.0 }, { "z", 0.0 }, { "op", "set" },
	});
	CHECK(codeOf(bad) == "invalid_payload");
}

TEST_CASE("terrain_sculpt keeps the fBm shape it found instead of flattening it")
{
	Fixture f;
	const Entity e = f.makeTerrain(glm::vec3(0.0f), /*res=*/33);
	{
		auto& tc = f.terrain(e);
		tc.seed = 1337;          // a noisy landscape that was never sculpted
		tc.heightScale = 20.0f;
	}
	// Exactly on a grid vertex (100 m over 32 cells = 3.125 m), so the value the
	// sampler interpolates and the value the field stores are the same number
	// and the comparison below is not measuring bilinear error.
	const float probeX = -40.625f, probeZ = 40.625f;
	const float farAway = groundAt(f, e, probeX, probeZ);

	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 0.0 }, { "z", 0.0 },
		{ "op", "raise" }, { "radius", 5.0 }, { "falloff", 0.0 }, { "amount", 1.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));

	// The corner the brush never reached still has the noise it had. Baking the
	// height field from a flat grid instead of from computeTerrainHeightField
	// would have levelled the whole landscape on the first dab.
	CHECK(groundAt(f, e, probeX, probeZ) == doctest::Approx(farAway));

	// …and "still has the noise" only says something if there was noise. Asserted
	// over the whole baked field rather than at the one probe, which could sit on
	// a zero crossing by luck.
	const auto& hs = f.terrain(e).sculptHeights;
	REQUIRE_FALSE(hs.empty());
	const float lo = *std::min_element(hs.begin(), hs.end());
	const float hi = *std::max_element(hs.begin(), hs.end());
	CHECK(hi - lo > 1.0f);
}

TEST_CASE("terrain_sculpt outside the landscape changes nothing and says so")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 9000.0 }, { "z", 9000.0 },
		{ "op", "raise" }, { "radius", 5.0 }, { "falloff", 0.0 }, { "amount", 5.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"] == 0);
	CHECK(r.content["regenerated"] == false);
	// No command, so no undo entry for a change that never happened.
	CHECK(f.regenCalls == 0);
}

TEST_CASE("terrain_sculpt refuses what a client can correct, under the code it branches on")
{
	Fixture f;
	const Entity e = f.makeTerrain();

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

// ── terrain_mountain ─────────────────────────────────────────────────────────
// 65 vertices over 100 m is a 1.5625 m grid, so every probe below sits exactly
// on a vertex and the numbers are the profile's, not the bilinear sampler's.

TEST_CASE("terrain_mountain rises inside the world area and falls off to nothing at its rim")
{
	Fixture f;
	// Five metres up as well as off to the side: maxHeight is an amount ADDED,
	// so a tool that treated it like 'set' and subtracted the entity's Y would
	// peak at 5 above the ground instead of 10.
	const Entity e = f.makeTerrain(glm::vec3(200.0f, 5.0f, -50.0f), /*res=*/65);

	const ToolResult r = f.call("terrain_mountain", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 }, { "radius", 30.0 },
		{ "maxHeight", 10.0 }, { "falloff", 10.0 }, { "roughness", 0.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"].get<int>() > 0);
	CHECK(r.content["peakAdded"].get<float>() == doctest::Approx(10.0f));
	CHECK(r.content["touchedMax"].get<float>() == doctest::Approx(15.0f));
	CHECK(r.content["regenerated"] == true);

	// Full height at the centre and wherever the rim is at least `falloff` away.
	CHECK(groundAt(f, e, 200.0f, -50.0f)            == doctest::Approx(15.0f));
	CHECK(groundAt(f, e, 200.0f + 18.75f, -50.0f)   == doctest::Approx(15.0f));
	// Halfway through the falloff band: smoothstep(0.5) = 0.5 of the height. On
	// both axes, so neither was swapped or left in local space.
	CHECK(groundAt(f, e, 200.0f + 25.0f, -50.0f)    == doctest::Approx(10.0f));
	CHECK(groundAt(f, e, 200.0f, -50.0f - 25.0f)    == doctest::Approx(10.0f));
	// 0.31 m inside the rim: all but gone.
	CHECK(groundAt(f, e, 200.0f + 29.6875f, -50.0f) == doctest::Approx(5.0f).epsilon(0.01));
	// On and past the rim, and far away: not a millimetre.
	CHECK(groundAt(f, e, 200.0f + 31.25f, -50.0f)   == doctest::Approx(5.0f));
	CHECK(groundAt(f, e, 160.0f, -90.0f)            == doctest::Approx(5.0f));

	// Through the gateway, so one undo takes the whole formation back.
	CHECK(f.regenCalls == 1);
	const std::string id = f.uuid(e);
	REQUIRE(f.snapshotUndo.undo());
	const Entity after = HE::Ed::entityByUuid(f.world, id);
	REQUIRE((after != entt::null));
	CHECK(groundAt(f, after, 200.0f, -50.0f) == doctest::Approx(5.0f));
}

TEST_CASE("terrain_mountain hands its paths back as world points, rim first, on the ground")
{
	Fixture f;
	const Entity e = f.makeTerrain(glm::vec3(200.0f, 5.0f, -50.0f), /*res=*/65);
	const ToolResult r = f.call("terrain_mountain", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 }, { "radius", 30.0 },
		{ "maxHeight", 20.0 }, { "falloff", 30.0 }, { "roughness", 0.0 },
		{ "terraces", 4 }, { "paths", 2 }, { "pathWidth", 3.0 }, { "pathMaxGrade", 0.3 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["peakAdded"].get<float>() == doctest::Approx(20.0f));
	REQUIRE(r.content["paths"].is_array());
	REQUIRE(r.content["paths"].size() == 2);
	for (const json& line : r.content["paths"])
	{
		REQUIRE(line.size() >= 2);
		const json& first = line.front();
		const json& last = line.back();
		// World coordinates: the rim is ~30 m from the centre; the summit is somewhere on the top terrace round it, 20 m above
		// the entity's ground at y = 5.
		CHECK(std::hypot(first[0].get<float>() - 200.0f, first[2].get<float>() + 50.0f) > 20.0f);
		CHECK(std::hypot(last[0].get<float>() - 200.0f, last[2].get<float>() + 50.0f) < 12.0f);
		CHECK(last[1].get<float>() == doctest::Approx(25.0f).epsilon(0.02));
		for (const json& pt : line)
			CHECK(pt[1].get<float>() == doctest::Approx(groundAt(f, e, pt[0].get<float>(), pt[2].get<float>())).epsilon(0.02));
	}
	// Without the argument there is no such key.
	const ToolResult plain = f.call("terrain_mountain", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 }, { "radius", 30.0 } });
	REQUIRE_MESSAGE(!plain.isError, codeOf(plain));
	CHECK_FALSE(plain.content.contains("paths"));
}

TEST_CASE("terrain_mountain stands on the ground that was sculpted before it")
{
	Fixture f;
	const Entity e = f.makeTerrain(glm::vec3(200.0f, 0.0f, -50.0f), /*res=*/65);

	// A 4 m plateau wider than the mountain will be.
	REQUIRE_FALSE(f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "op", "set" }, { "height", 4.0 }, { "radius", 40.0 }, { "falloff", 0.0 },
	}).isError);

	const ToolResult r = f.call("terrain_mountain", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 }, { "radius", 20.0 },
		{ "maxHeight", 10.0 }, { "falloff", 20.0 }, { "roughness", 0.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));

	// Added, not written over: the peak is plateau + mountain, and the plateau
	// outside the mountain's rim is still exactly the plateau.
	CHECK(groundAt(f, e, 200.0f, -50.0f)          == doctest::Approx(14.0f));
	CHECK(groundAt(f, e, 200.0f + 31.25f, -50.0f) == doctest::Approx(4.0f));
	CHECK(r.content["touchedMin"].get<float>() >= 4.0f);
}

TEST_CASE("terrain_mountain takes an ellipse, one radius per world axis")
{
	Fixture f;
	const Entity e = f.makeTerrain(glm::vec3(200.0f, 0.0f, -50.0f), /*res=*/65);

	// A ridge along X: 40 m long, 10 m short.
	const ToolResult r = f.call("terrain_mountain", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "radiusX", 40.0 }, { "radiusZ", 10.0 },
		{ "maxHeight", 10.0 }, { "falloff", 5.0 }, { "roughness", 0.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["radiusX"].get<float>() == doctest::Approx(40.0f));
	CHECK(r.content["radiusZ"].get<float>() == doctest::Approx(10.0f));

	// 31 m along the long axis is still on the crest…
	CHECK(groundAt(f, e, 200.0f + 31.25f, -50.0f) == doctest::Approx(10.0f));
	// …and 12.5 m along the short one is already outside.
	CHECK(groundAt(f, e, 200.0f, -50.0f + 12.5f)  == doctest::Approx(0.0f));
}

TEST_CASE("terrain_mountain gives the same mountain for the same seed, and another for another")
{
	auto grow = [](int seed) {
		Fixture f;
		const Entity e = f.makeTerrain(glm::vec3(200.0f, 0.0f, -50.0f), /*res=*/65);
		const ToolResult r = f.call("terrain_mountain", json{
			{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 }, { "radius", 35.0 },
			{ "maxHeight", 20.0 }, { "falloff", 15.0 }, { "roughness", 1.0 },
			{ "octaves", 6 }, { "frequency", 3.0 }, { "seed", seed },
		});
		REQUIRE_MESSAGE(!r.isError, codeOf(r));
		CHECK(r.content["seed"] == seed);
		CHECK(r.content["octaves"] == 6);
		return f.terrain(e).sculptHeights;
	};

	const std::vector<float> a = grow(7);
	REQUIRE_FALSE(a.empty());
	CHECK(a == grow(7));        // bit for bit
	CHECK_FALSE(a == grow(8));
}

TEST_CASE("terrain_mountain outside the landscape changes nothing and says so")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	const ToolResult r = f.call("terrain_mountain", json{
		{ "uuid", f.uuid(e) }, { "x", 9000.0 }, { "z", 9000.0 }, { "radius", 30.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"] == 0);
	CHECK(r.content["regenerated"] == false);
	CHECK_FALSE(r.content.contains("peakAdded"));
	// No command, so no undo entry — and the heights baked on the copy were
	// thrown away with it.
	CHECK(f.regenCalls == 0);
	CHECK(f.terrain(e).sculptHeights.empty());
}

TEST_CASE("terrain_mountain refuses what a client can correct, under the code it branches on")
{
	Fixture f;
	const Entity e = f.makeTerrain();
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
	CHECK(f.regenCalls == 0);

	f.playing = true;
	CHECK(with({}) == "play_mode");
}

TEST_CASE("terrain_heightmap reads back what terrain_sculpt wrote, as numbers")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "op", "set" }, { "height", 7.0 }, { "radius", 20.0 }, { "falloff", 0.0 },
	});

	const ToolResult r = f.call("terrain_heightmap", json{
		{ "uuid", f.uuid(e) },
		{ "minX", 190.0 }, { "maxX", 210.0 },
		{ "minZ", -60.0 }, { "maxZ", -40.0 },
		{ "samples", 5 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["samples"] == 5);
	REQUIRE(r.content["heights"].size() == 25);
	// The whole rectangle sits inside the 20 m disc, so every sample is on it.
	for (const auto& h : r.content["heights"])
		CHECK(h.get<float>() == doctest::Approx(7.0f));
	CHECK(r.content["origin"][0].get<float>() == doctest::Approx(190.0f));
	CHECK(r.content["step"][0].get<float>() == doctest::Approx(5.0f));
	CHECK(r.content["max"].get<float>() == doctest::Approx(7.0f));
}

TEST_CASE("terrain_heightmap is row-major with Z as the outer axis")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	// A plateau over the LOW-Z half only: that is what tells the two axes apart.
	// A tool that laid the rows out along X would read it the other way round.
	f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -90.0 },
		{ "op", "set" }, { "height", 20.0 }, { "radius", 30.0 }, { "falloff", 0.0 },
	});

	const ToolResult rows = f.call("terrain_heightmap", json{
		{ "uuid", f.uuid(e) },
		{ "minX", 199.0 }, { "maxX", 201.0 },
		{ "minZ", -90.0 }, { "maxZ", -10.0 },
		{ "samples", 2 },
	});
	REQUIRE_MESSAGE(!rows.isError, codeOf(rows));
	REQUIRE(rows.content["heights"].size() == 4);
	CHECK(rows.content["heights"][0].get<float>() == doctest::Approx(20.0f));  // row 0 = minZ
	CHECK(rows.content["heights"][1].get<float>() == doctest::Approx(20.0f));
	CHECK(rows.content["heights"][2].get<float>() == doctest::Approx(0.0f));   // row 1 = maxZ
	CHECK(rows.content["heights"][3].get<float>() == doctest::Approx(0.0f));
}

TEST_CASE("terrain_heightmap defaults to the whole landscape and clamps a rectangle that overhangs it")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	const ToolResult full = f.call("terrain_heightmap", json{ { "uuid", f.uuid(e) } });
	REQUIRE_MESSAGE(!full.isError, codeOf(full));
	CHECK(full.content["samples"] == 33);
	CHECK(full.content["heights"].size() == 33 * 33);
	CHECK(full.content["rect"]["minX"].get<float>() == doctest::Approx(150.0f));

	// Asking over the edge is a legal question near a border; the rect that was
	// actually read comes back rather than a refusal.
	const ToolResult over = f.call("terrain_heightmap", json{
		{ "uuid", f.uuid(e) },
		{ "minX", -9000.0 }, { "maxX", 9000.0 },
		{ "minZ", -9000.0 }, { "maxZ", 9000.0 },
		{ "samples", 4 },
	});
	REQUIRE_MESSAGE(!over.isError, codeOf(over));
	CHECK(over.content["rect"]["minX"].get<float>() == doctest::Approx(150.0f));
	CHECK(over.content["rect"]["maxZ"].get<float>() == doctest::Approx(0.0f));

	// And the grid is capped, so a client cannot ask for a megabyte of numbers.
	const ToolResult capped = f.call("terrain_heightmap", json{
		{ "uuid", f.uuid(e) }, { "samples", 10000 } });
	REQUIRE_MESSAGE(!capped.isError, codeOf(capped));
	CHECK(capped.content["samples"] == 128);
}

TEST_CASE("terrain_paint puts weight on the layer it was given, at the world position it was given")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	const ToolResult r = f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "layer", 2 }, { "radius", 12.0 }, { "falloff", 0.0 }, { "strength", 1.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"] == true);
	CHECK(r.content["mixAtCenter"][2].get<float>() == doctest::Approx(1.0f));
	CHECK(r.content["mixAtCenter"][0].get<float>() == doctest::Approx(0.0f));

	// The stored map agrees, and a corner far from the brush is still layer 0.
	const auto& tc = f.terrain(e);
	REQUIRE(tc.layerWeights.size() == static_cast<size_t>(tc.weightRes) * tc.weightRes * 4);
	const std::uint32_t wr = tc.weightRes;
	const std::uint8_t* mid = &tc.layerWeights[((wr / 2) * wr + wr / 2) * 4];
	CHECK(static_cast<int>(mid[2]) == 255);
	const std::uint8_t* corner = &tc.layerWeights[0];
	CHECK(static_cast<int>(corner[0]) == 255);

	CHECK(f.regenCalls == 1);
	const std::string id = f.uuid(e);
	REQUIRE(f.snapshotUndo.undo());
	const Entity after = HE::Ed::entityByUuid(f.world, id);
	REQUIRE((after != entt::null));
	CHECK(f.terrain(after).layerWeights.empty());
}

TEST_CASE("terrain_paint reaches layers 4..7 on the second weight page, and undo takes it back")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	// A first-page stroke, then one on layer index 5 elsewhere.
	ToolResult r = f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 190.0 }, { "z", -50.0 },
		{ "layer", 2 }, { "radius", 4.0 }, { "falloff", 0.0 }, { "strength", 1.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(f.terrain(e).layerWeights2.empty());
	REQUIRE(r.content["mixAtCenter"].size() == 12);

	r = f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 210.0 }, { "z", -50.0 },
		{ "layer", 5 }, { "radius", 4.0 }, { "falloff", 0.0 }, { "strength", 1.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"] == true);
	REQUIRE(r.content["mixAtCenter"].size() == 12);
	CHECK(r.content["mixAtCenter"][5].get<float>() == doctest::Approx(1.0f));
	CHECK(r.content["mixAtCenter"][0].get<float>() == doctest::Approx(0.0f));

	// Both pages landed in the component (they travel as one scene patch).
	const auto& tc = f.terrain(e);
	REQUIRE(tc.layerWeights2.size() == tc.layerWeights.size());
	CHECK(TerrainPaint::usesSecondPage(tc));
	std::uint8_t w[kTerrainMaxLayers] = {};
	const std::uint32_t wr = tc.weightRes;
	// x = 210 is +10 m from the terrain centre (200); map it like the tool does.
	const auto tx = static_cast<std::uint32_t>((10.0f + tc.sizeX * 0.5f) / tc.sizeX * wr);
	REQUIRE(TerrainPaint::texelWeights(tc, tx, wr / 2, w));
	CHECK(static_cast<int>(w[5]) == 255);

	// Undo restores the state before the layer-5 stroke: no second page.
	const std::string id = f.uuid(e);
	REQUIRE(f.snapshotUndo.undo());
	const Entity after = HE::Ed::entityByUuid(f.world, id);
	REQUIRE((after != entt::null));
	CHECK_FALSE(f.terrain(after).layerWeights.empty());
	CHECK(f.terrain(after).layerWeights2.empty());
}

TEST_CASE("terrain_paint reaches layers 8..11 on the third weight page, and undo takes it back")
{
	Fixture f;
	const Entity e = f.makeTerrain();

	// A second-page stroke first, so the third page is the new thing.
	ToolResult r = f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 190.0 }, { "z", -50.0 },
		{ "layer", 5 }, { "radius", 4.0 }, { "falloff", 0.0 }, { "strength", 1.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(f.terrain(e).layerWeights3.empty());

	r = f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 210.0 }, { "z", -50.0 },
		{ "layer", 10 }, { "radius", 4.0 }, { "falloff", 0.0 }, { "strength", 1.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["changed"] == true);
	REQUIRE(r.content["mixAtCenter"].size() == 12);
	CHECK(r.content["mixAtCenter"][10].get<float>() == doctest::Approx(1.0f));
	CHECK(r.content["mixAtCenter"][5].get<float>() == doctest::Approx(0.0f));

	// All three pages landed in the component (they travel as one scene patch).
	const auto& tc = f.terrain(e);
	REQUIRE(tc.layerWeights2.size() == tc.layerWeights.size());
	REQUIRE(tc.layerWeights3.size() == tc.layerWeights.size());
	CHECK(TerrainPaint::usesThirdPage(tc));
	std::uint8_t w[kTerrainMaxLayers] = {};
	const std::uint32_t wr = tc.weightRes;
	const auto tx = static_cast<std::uint32_t>((10.0f + tc.sizeX * 0.5f) / tc.sizeX * wr);
	REQUIRE(TerrainPaint::texelWeights(tc, tx, wr / 2, w));
	CHECK(static_cast<int>(w[10]) == 255);

	// Undo restores the state before the layer-10 stroke: two pages, no third.
	const std::string id = f.uuid(e);
	REQUIRE(f.snapshotUndo.undo());
	const Entity after = HE::Ed::entityByUuid(f.world, id);
	REQUIRE((after != entt::null));
	CHECK_FALSE(f.terrain(after).layerWeights2.empty());
	CHECK(f.terrain(after).layerWeights3.empty());
}

TEST_CASE("terrain_paint refuses a layer a landscape does not have")
{
	Fixture f;
	const Entity e = f.makeTerrain();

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

TEST_CASE("The runtime state the scene format cannot carry survives an edit")
{
	Fixture f;
	const Entity e = f.makeTerrain();
	{
		// What a landscape looks like after a tick of TerrainSystem: a registered
		// weightmap texture and a chunk grid that was built once.
		auto& tc = f.terrain(e);
		tc.weightmapTextureId = HE::UUID{ 0x1234u, 0x5678u };
		tc.builtRes            = 17;
		tc.builtChunksPerSide  = 4;
		tc.dirty               = false;
	}

	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "op", "raise" }, { "radius", 6.0 }, { "falloff", 0.0 }, { "amount", 3.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));

	// The component the gateway put back was rebuilt from the scene JSON, which
	// carries none of this. Losing the texture uuid would register a second
	// texture on the next tick and abandon the first, once per call; losing the
	// chunk grid would rebuild all of them for a six-metre dab.
	const auto& tc = f.terrain(e);
	CHECK(tc.weightmapTextureId == HE::UUID{ 0x1234u, 0x5678u });
	CHECK(tc.builtRes == 17);
	CHECK(tc.builtChunksPerSide == 4);
	CHECK_FALSE(tc.dirty);
	CHECK(tc.regionDirty);
	// The dirty rect is terrain-LOCAL and covers the brush: centre 0,0 ± 6.
	CHECK(tc.dirtyMinX == doctest::Approx(-6.0f));
	CHECK(tc.dirtyMaxZ == doctest::Approx(6.0f));

	// A paint marks the weightmap for re-upload but leaves the chunk meshes
	// alone — no height moved.
	const ToolResult p = f.call("terrain_paint", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 }, { "layer", 1 } });
	REQUIRE_MESSAGE(!p.isError, codeOf(p));
	const auto& tc2 = f.terrain(e);
	CHECK(tc2.weightsDirty);
	CHECK_FALSE(tc2.regionDirty);
	CHECK(tc2.weightmapTextureId == HE::UUID{ 0x1234u, 0x5678u });
	CHECK_FALSE(tc2.dirty);
	// And the heights the sculpt wrote are still there. Each tool re-serialises
	// the WHOLE component, so a paint that rebuilt the terrain object from
	// anything but the current state would quietly flatten the ground it was
	// painting on.
	CHECK(groundAt(f, e, 200.0f, -50.0f) == doctest::Approx(3.0f));
}

TEST_CASE("A landscape whose grid was never built is rebuilt whole, not by region")
{
	Fixture f;
	const Entity e = f.makeTerrain();
	CHECK(f.terrain(e).builtRes == 0);

	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 200.0 }, { "z", -50.0 },
		{ "op", "raise" }, { "radius", 6.0 }, { "falloff", 0.0 }, { "amount", 3.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	// There is nothing to skip yet: the chunk entities do not exist.
	CHECK(f.terrain(e).dirty);
}

TEST_CASE("Sculpting snaps the height grid before it writes, not after")
{
	Fixture f;
	const Entity e = f.makeTerrain(glm::vec3(0.0f), /*res=*/128);

	const ToolResult r = f.call("terrain_sculpt", json{
		{ "uuid", f.uuid(e) }, { "x", 0.0 }, { "z", 0.0 },
		{ "op", "set" }, { "height", 9.0 }, { "radius", 15.0 }, { "falloff", 0.0 },
	});
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	// The chunk builder would have snapped 128 → 129 and resampled the field on
	// its next pass, moving every height the client had just written. Taking the
	// snap first is what keeps the number it reads back the number it asked for.
	CHECK(r.content["resolution"] == 129);
	CHECK(f.terrain(e).resolution == 129);
	CHECK(f.terrain(e).sculptHeights.size() == 129u * 129u);
	CHECK(groundAt(f, e, 0.0f, 0.0f) == doctest::Approx(9.0f));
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

// ─── terrain_lake ─────────────────────────────────────────────────────────────
// The lake for a client that cannot press the editor's buttons: a closed spline
// entity, a landscape, one call. The model is tested in test_water_lake.cpp and
// the registry rows in test_water_lake_api.cpp; what is asked here is the gateway
// half — world coordinates in and out, ONE undo step that gives back the water
// and the ground together, the refusals a client branches on, and that a request
// which changes nothing leaves no undo step.

namespace {

// A closed spline of sixteen points on a circle (world XZ), standing at the world
// origin so local == world.
Entity makeLakeSpline(Fixture& f, float cx, float cz, float r, float y = 0.0f, bool closed = true)
{
	const Entity e = f.world.createEntity("Shore");
	f.world.registry().emplace<TransformComponent>(e);
	SplineComponent s;
	s.closed = closed;
	for (int i = 0; i < 16; ++i)
	{
		const float a = 6.2831853f * static_cast<float>(i) / 16.0f;
		s.controlPoints.emplace_back(cx + r * std::cos(a), y, cz + r * std::sin(a));
	}
	f.world.registry().emplace<SplineComponent>(e, std::move(s));
	return e;
}

// A landscape with 1 m water cells (100 m, 100 cells), ground at world y = 0.
Entity makeLakeTerrain(Fixture& f)
{
	const Entity e = f.makeTerrain();
	f.terrain(e).water.res = 100;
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

TEST_CASE("terrain_lake create makes water at a WORLD level, digs the bed, and one undo takes both back")
{
	Fixture f;
	const Entity e = makeLakeTerrain(f);
	const Entity sp = makeLakeSpline(f, 200.0f, -50.0f, 15.0f);
	const std::string id = f.uuid(e);
	const std::vector<float> groundBefore = [&]
	{
		auto& tc = f.terrain(e);
		TerrainSculpt::ensureHeights(tc);
		return tc.sculptHeights;
	}();
	f.snapshotUndo.clearHistory();

	// Surface at world y = 1.0 (ground 0), a 3 m bed below it, a 4 m bank.
	const ToolResult r = f.call("terrain_lake", json{
		{ "uuid", id }, { "spline", f.uuid(sp) },
		{ "level", 1.0 }, { "depth", 3.0 }, { "bank", 4.0 } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	CHECK(r.content["action"] == "create");
	CHECK(r.content["level"].get<float>() == doctest::Approx(1.0f));
	CHECK(r.content["body"].get<int>() > 0);
	CHECK(r.content["wetCells"].get<int>() > 500);
	CHECK(r.content["ground"].get<int>() > 0);
	CHECK(r.content["changed"] == true);

	const auto& tc = f.terrain(e);
	REQUIRE(tc.water.bodies.size() == 1);
	CHECK(tc.water.bodies[0].level == doctest::Approx(1.0f));                    // terrain at y 0, so local == world
	CHECK(tc.water.bodies[0].sourceSpline == f.world.entityId(sp));
	CHECK(groundAt(f, e, 200.0f, -50.0f) == doctest::Approx(-2.0f));             // surface 1 − bed 3
	CHECK(groundAt(f, e, 200.0f + 40.0f, -50.0f) == doctest::Approx(0.0f));      // beyond the bank

	// One gateway command: one undo gives the water and the ground back together.
	CHECK(f.snapshotUndo.undoDepth() == 1u);
	REQUIRE(f.snapshotUndo.undo());
	const Entity back = HE::Ed::entityByUuid(f.world, id);
	REQUIRE((back != entt::null));
	CHECK(f.terrain(back).water.bodies.empty());
	CHECK(f.terrain(back).sculptHeights == groundBefore);
}

TEST_CASE("terrain_lake create without a level takes the lowest ground, and 'dig' false leaves the ground alone")
{
	Fixture f;
	const Entity e = makeLakeTerrain(f);
	const Entity sp = makeLakeSpline(f, 200.0f, -50.0f, 15.0f);
	{
		auto& tc = f.terrain(e);
		TerrainSculpt::ensureHeights(tc);
		for (float& h : tc.sculptHeights) h = 5.0f;                              // flat at y 5
	}
	const std::vector<float> before = f.terrain(e).sculptHeights;

	const ToolResult r = f.call("terrain_lake", json{
		{ "uuid", f.uuid(e) }, { "spline", f.uuid(sp) }, { "above", 0.5 }, { "dig", false } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	CHECK(r.content["level"].get<float>() == doctest::Approx(5.5f));
	CHECK(r.content["ground"].get<int>() == 0);
	CHECK(f.terrain(e).sculptHeights == before);
}

// Thema 188 Schritt 2: a lake whose bed the tool dug keeps it — 'reshape' goes
// through lake::follow like the editor's own sync, so the bed comes along with the
// outline, and the edited copy the gateway applies carries the bed's record
// (digsBed, depth, bank, patch) through the scene serializer.
TEST_CASE("terrain_lake reshape of a lake it dug takes the bed along, in one undo step")
{
	Fixture f;
	const Entity e = makeLakeTerrain(f);
	const Entity sp = makeLakeSpline(f, 190.0f, -50.0f, 12.0f);
	REQUIRE(!f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) },
	                                      { "level", 1.0 }, { "depth", 3.0 }, { "bank", 2.0 } }).isError);
	{
		const HE::water::Body& b = f.terrain(e).water.bodies[0];
		CHECK(b.digsBed);
		CHECK(b.dugDepth == 3.0f);
		CHECK(b.dugBank == 2.0f);
		CHECK_FALSE(b.groundPatch.empty());
	}
	CHECK(groundAt(f, e, 190.0f, -50.0f) == doctest::Approx(-2.0f));             // surface 1 − bed 3
	const std::vector<float> dug = f.terrain(e).sculptHeights;
	const std::string id = f.uuid(e);

	f.world.registry().get<TransformComponent>(sp).position.x += 30.0f;
	const std::size_t depth = f.snapshotUndo.undoDepth();
	const ToolResult r = f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "action", "reshape" } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	CHECK(r.content["changed"] == true);
	CHECK(groundAt(f, e, 220.0f, -50.0f) == doctest::Approx(-2.0f));             // the bed under the new place
	CHECK(groundAt(f, e, 190.0f, -50.0f) == doctest::Approx(0.0f));              // the old one filled back in
	CHECK(f.snapshotUndo.undoDepth() == depth + 1);

	REQUIRE(f.snapshotUndo.undo());
	const Entity back = HE::Ed::entityByUuid(f.world, id);
	REQUIRE((back != entt::null));
	CHECK(f.terrain(back).sculptHeights == dug);
}

TEST_CASE("terrain_lake reshape follows the spline's points and does not dig a lake made without a bed; dig and level are their own actions")
{
	Fixture f;
	const Entity e = makeLakeTerrain(f);
	const Entity sp = makeLakeSpline(f, 190.0f, -50.0f, 12.0f);
	REQUIRE(!f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) },
	                                      { "level", 1.0 }, { "dig", false } }).isError);
	const std::uint16_t body = f.terrain(e).water.bodies[0].id;
	const std::vector<float> ground = f.terrain(e).sculptHeights;

	// The spline moves 20 m east (as entity_set_components would move it); the
	// water is brought along by 'reshape'.
	f.world.registry().get<TransformComponent>(sp).position.x += 20.0f;
	ToolResult r = f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) }, { "action", "reshape" } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	CHECK(r.content["cellsChanged"].get<int>() > 100);
	CHECK(HE::water::bodyAt(f.terrain(e), 10.0f + 0.0f, 0.0f) == body);          // x 210 world = 10 local
	CHECK(f.terrain(e).sculptHeights == ground);

	// 'dig' digs under the new outline: the surface is at 1, a 2 m bed is at −1.
	r = f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) },
	                                 { "action", "dig" }, { "depth", 2.0 }, { "bank", 2.0 } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	CHECK(r.content["ground"].get<int>() > 0);
	CHECK(groundAt(f, e, 210.0f, -50.0f) == doctest::Approx(-1.0f));
	// ... and the same again (same depth, same bank) changes nothing: a success,
	// and no undo step. A DIFFERENT bank would legitimately reach new ground —
	// the bank is now measured INWARD (Thema 174 Schritt 13) — so this is not
	// idempotent for just any bank, only for repeating the identical call.
	const std::size_t depth = f.snapshotUndo.undoDepth();
	r = f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) },
	                                 { "action", "dig" }, { "depth", 2.0 }, { "bank", 2.0 } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r));
	CHECK(r.content["ground"].get<int>() == 0);
	CHECK(r.content["changed"] == false);
	CHECK(f.snapshotUndo.undoDepth() == depth);

	// 'level' takes a WORLD height, and is one undo step.
	r = f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) },
	                                 { "action", "level" }, { "level", 1.5 } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	CHECK(r.content["level"].get<float>() == doctest::Approx(1.5f));
	CHECK(f.terrain(e).water.bodies[0].level == doctest::Approx(1.5f));
	CHECK(f.snapshotUndo.undoDepth() == depth + 1);

	// 'remove' takes the water, not the spline or the ground.
	const std::vector<float> dug = f.terrain(e).sculptHeights;
	r = f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) }, { "action", "remove" } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	CHECK(f.terrain(e).water.bodies.empty());
	CHECK(f.terrain(e).sculptHeights == dug);
	CHECK(f.world.registry().all_of<SplineComponent>(sp));
}

TEST_CASE("terrain_lake turns a painted pond into the spline's lake, keeping its level")
{
	Fixture f;
	const Entity e = makeLakeTerrain(f);
	const Entity sp = makeLakeSpline(f, 200.0f, -50.0f, 12.0f);
	{
		HE::water::brush::Params p;
		p.radius = 10.0f; p.falloff = 0.0f; p.amount = 1.0f; p.levelFromGround = true; p.levelOffset = 0.7f;
		HE::water::brush::Stroke s;
		HE::water::brush::begin(s, f.terrain(e), 0.0f, 0.0f, p);
		HE::water::brush::dab(s, f.terrain(e), 0.0f, 0.0f, p);
		HE::water::brush::end(s, f.terrain(e));
	}
	REQUIRE(f.terrain(e).water.bodies.size() == 1);
	const int pond = f.terrain(e).water.bodies[0].id;

	const ToolResult r = f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp) },
	                                                  { "body", pond }, { "dig", false } });
	REQUIRE_MESSAGE(!r.isError, codeOf(r) << " " << r.content.dump());
	REQUIRE(f.terrain(e).water.bodies.size() == 1);                              // the pond became the lake: no second body
	const auto& b = f.terrain(e).water.bodies[0];
	CHECK(b.id == pond);
	CHECK(b.fromSpline());
	CHECK(b.sourceSpline == f.world.entityId(sp));
	CHECK(b.level == doctest::Approx(0.7f));

	// A body that is not there, or already a lake, is refused.
	const Entity sp2 = makeLakeSpline(f, 230.0f, -80.0f, 8.0f);
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp2) }, { "body", 99 } })) == "invalid_payload");
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", f.uuid(e) }, { "spline", f.uuid(sp2) }, { "body", pond } })) == "invalid_payload");
}

TEST_CASE("terrain_lake refuses what a client can correct, under the code it branches on")
{
	Fixture f;
	const Entity e = makeLakeTerrain(f);
	const Entity sp = makeLakeSpline(f, 200.0f, -50.0f, 15.0f);
	const Entity open = makeLakeSpline(f, 200.0f, -50.0f, 15.0f, 0.0f, /*closed=*/false);
	const Entity off = makeLakeSpline(f, 900.0f, 900.0f, 10.0f);
	const std::string id = f.uuid(e);

	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id } })) == "invalid_payload");                         // no spline
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", "no-such-uuid" } })) == "not_found");
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", id } })) == "invalid_payload");       // a landscape is no spline
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(open) } })) == "invalid_payload");
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(off) } })) == "invalid_payload");
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "action", "flood" } })) == "invalid_payload");
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "depth", -1.0 } })) == "invalid_payload");
	// Reshaping what is not a lake yet says so.
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "action", "reshape" } })) == "invalid_payload");
	CHECK(f.terrain(e).water.bodies.empty());                                                                   // none of that left anything

	// Creating twice is refused, not doubled.
	REQUIRE(!f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "dig", false } }).isError);
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "dig", false } })) == "invalid_payload");
	CHECK(f.terrain(e).water.bodies.size() == 1);

	// Play mode: the gateway's refusal, as for every other terrain tool.
	f.playing = true;
	CHECK(codeOf(f.call("terrain_lake", json{ { "uuid", id }, { "spline", f.uuid(sp) }, { "action", "remove" } })) == "play_mode");
}
