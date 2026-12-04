#include "McpToolHooks.h"

#include "EditorCommands.h"
#include "McpToolCommon.h"

#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/TerrainGenerate.h>
#include <HorizonScene/TerrainMeshGenerator.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/TransformHierarchy.h>
#include <HorizonScene/WaterField.h>
#include <HorizonScene/WaterLake.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/SplineComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h>
#include <HorizonScene/LandscapeRuntime.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <vector>

// ─── Shaping the ground from outside the editor ──────────────────────────────
// See McpToolRegistry.h for why terrain gets five tools of its own instead of
// riding on entity_get / entity_set_components. In short: the component is two
// base64 blobs, and base64 is not an interface.
//
// ── One coordinate system on this whole interface: WORLD ─────────────────────
// Every x, z and height here is world space, including the numbers that come
// back out of terrain_heightmap. The component stores heights terrain-LOCAL
// (mesh vertices are local to the entity), and the brushes take terrain-local
// XZ — so the conversion happens exactly once per tool, at the edge, against
// HE::worldPositionOf. Never against `tc.worldMatrix`: that field is only as
// fresh as the last propagateTransforms, and a terrain created in this same
// frame answers with the identity. This repository has been bitten by that four
// times (see docs/ and TransformHierarchy.h).
//
// Handing a client local coordinates would have been less code and a worse
// interface: it already knows where things are in the world from
// entity_get.worldPosition and from physics raycasts, and a landscape that
// happens to sit at the origin — as most do — would make the bug invisible
// until the one project where it does not.

namespace HE::Ed
{

using nlohmann::json;

namespace
{

// ── Refusals ─────────────────────────────────────────────────────────────────
// The gateway's vocabulary, so a client branches on the same codes here as it
// does on the entity tools.
ToolResult failFor(CmdError e, const std::string& what)
{
	const std::string code = errorName(e);
	switch (e)
	{
	case CmdError::NoWorld:
		return ToolResult::fail(code, "No scene is open in the editor. Call scene_info "
		                              "first — until a project and a scene are loaded "
		                              "there is no landscape to shape.");
	case CmdError::NotFound:
		return ToolResult::fail(code, "No entity with uuid '" + what + "' in the open "
		                              "scene. Use terrain_info with no argument to see "
		                              "every landscape there is.");
	case CmdError::PlayMode:
		return ToolResult::fail(code, "Play-in-editor is running. Ground shaped now would "
		                              "be thrown away when it stops, so it is refused "
		                              "rather than lost. Ask the user to stop play mode.");
	case CmdError::InvalidPayload:
		return ToolResult::fail(code, what);
	case CmdError::LockedByOther:
		return ToolResult::fail(code, "Another participant in the collaboration session "
		                              "holds '" + what + "' right now. Wait until they "
		                              "let go, or work on something else.");
	case CmdError::LockPending:
		return ToolResult::fail(code, "The lock on '" + what + "' has been requested from "
		                              "the session host and the answer is still in "
		                              "flight. Retry next frame — this is a wait, not a "
		                              "refusal.");
	case CmdError::Builtin:
		return ToolResult::fail(code, "'" + what + "' is a built-in entity. The editor "
		                              "does not let a human edit it either.");
	case CmdError::Failed:
		return ToolResult::fail(code, "The editor refused the terrain edit on '" + what +
		                              "' — the patched component did not come back "
		                              "through the scene loader.");
	case CmdError::None:
		break;
	}
	return ToolResult::fail(code, what);
}

// ── The addressed landscape ──────────────────────────────────────────────────
// Three separate mistakes, three answers: no world, an unknown uuid, and an
// entity that exists but is not a landscape. The last one is the interesting
// one — a client that reached for the wrong entity has to read that rather than
// a "not found" it would answer by re-listing the same entity.
struct Terrain
{
	HorizonWorld*     world = nullptr;
	Entity            entity = entt::null;
	TerrainComponent* tc = nullptr;
	glm::vec3         worldPos{ 0.0f };
	// A tile landscape. `tc` is null until focusTile has put the edit session's region
	// under the edit; then `worldPos` is that region's centre in scene space, and
	// loY / hiY are the world Y a tile can store between.
	bool              tile = false;
	float             loY = std::numeric_limits<float>::lowest();
	float             hiY = std::numeric_limits<float>::max();
	bool              ok = false;
	ToolResult        failure = ToolResult::ok(json::object());
};

Terrain resolveTerrain(EditorCommands& cmds, const json& args, const McpTileGround& tiles, bool mutates = true)
{
	Terrain t;
	t.world = cmds.world();
	if (!t.world) { t.failure = failFor(CmdError::NoWorld, {}); return t; }

	const std::string uuid = strArg(args, "uuid");
	if (uuid.empty())
	{
		t.failure = failFor(CmdError::InvalidPayload,
		                    "'uuid' is required and must be the uuid of a landscape "
		                    "entity — terrain_info with no argument lists them.");
		return t;
	}
	t.entity = entityByUuid(*t.world, uuid);
	if (t.entity == entt::null) { t.failure = failFor(CmdError::NotFound, uuid); return t; }

	t.tc = t.world->registry().try_get<TerrainComponent>(t.entity);
	if (!t.tc && t.world->registry().all_of<LandscapeWorldComponent>(t.entity))
	{
		// The gateway never sees a tile edit, so what it would refuse is refused here.
		if (mutates && tiles.playing && tiles.playing()) { t.failure = failFor(CmdError::PlayMode, uuid); return t; }
		// Not "not a landscape": a client told that would go and create a second one.
		const std::string why = tiles.region && tiles.whyNot
			? tiles.whyNot()
			: std::string("Entity '" + uuid + "' is a tile landscape (a streamed pack), and nothing "
			              "here can reach its tiles. It is edited in the editor's Landscape mode.");
		if (!why.empty()) { t.failure = failFor(CmdError::InvalidPayload, why); return t; }
		t.tile = true;
		t.ok = true;
		return t;
	}
	if (!t.tc)
	{
		t.failure = failFor(CmdError::InvalidPayload,
		                    "Entity '" + uuid + "' has no terrain component, so it is not "
		                    "a landscape. Create one in the editor's Landscape mode, or "
		                    "with entity_create carrying a 'terrain' component.");
		return t;
	}
	// Composed by walking the parent chain, NOT read off worldMatrix — see the
	// file header.
	t.worldPos = HE::worldPositionOf(*t.world, t.entity);
	t.ok = true;
	return t;
}

// On a tile landscape: the edit session's region is put under `reach` metres around
// world (wx, wz) and becomes the terrain the handler works on, so the handlers below
// run the same brush on the same kind of copy for both landscapes. A no-op elsewhere.
// shortcut: single precision from here on, like the brushes themselves (millimetres
// at 100 km from the origin); compose in double if a tool ever needs better.
bool focusTile(Terrain& t, const McpTileGround& tiles, double wx, double wz, double reach)
{
	if (!t.tile) return true;
	const glm::dvec3 o = t.world->origin();
	glm::dvec3 centre(0.0);
	glm::dvec2 size(0.0);
	t.tc = tiles.region(*t.world, wx + o.x, wz + o.z, reach, centre);
	if (!t.tc || !tiles.extent(size, t.loY, t.hiY))
	{
		t.failure = failFor(CmdError::InvalidPayload,
		                    "That area does not fit one editing region of the tile landscape: it is "
		                    "off the world, or wider than about 1.9 tiles. Use a smaller area, or "
		                    "several calls side by side. terrain_info reports the bounds.");
		return false;
	}
	// The region's heights are absolute metres; only the floating origin is between them and the scene.
	t.worldPos = glm::vec3(static_cast<float>(centre.x - o.x), static_cast<float>(-o.y), static_cast<float>(centre.z - o.z));
	t.loY -= static_cast<float>(o.y);
	t.hiY -= static_cast<float>(o.y);
	return true;
}

// A height as the landscape will hold it: a tile stores heights inside its range and
// nothing beyond, so a result must not report a peak the tiles cut off.
float landed(const Terrain& t, float worldY) { return std::clamp(worldY, t.loY, t.hiY); }

// The edited copy of the region becomes the region, as one step of the editor's undo
// history; the tiles under it are written and everything built from them follows.
void tileStep(Terrain& t, const McpTileGround& tiles, const char* label, TerrainComponent&& work)
{
	tiles.step(label, [&] { *t.tc = std::move(work); });
}

std::string nameOf(HorizonWorld& world, Entity e)
{
	const auto* n = world.registry().try_get<NameComponent>(e);
	return n ? n->name : std::string();
}

// The component state of one entity as the scene format's own JSON. Read back
// through the ONE serializer rather than described a second time here: a field
// added to the terrain component appears in this patch the moment it appears in
// a saved scene, and never one release later.
json componentsOf(HorizonWorld& world, Entity e)
{
	SceneSerializer ser;
	const std::vector<std::uint8_t> cbor = ser.serializeEntityComponents(world, e);
	json j = json::from_cbor(cbor, /*strict=*/true, /*allow_exceptions=*/false);
	return j.is_object() ? j : json::object();
}

// The resolution the chunk builder will snap to (2ⁿ+1, so LOD0 vertices land on
// source grid points). Reported by terrain_info so a client is not surprised by
// a grid step that changes under it the first time it sculpts.
std::uint32_t snappedResolution(std::uint32_t res)
{
	const std::uint32_t r0 = std::clamp(res, 2u, kTerrainMaxResolution);
	std::uint32_t cells = r0 - 1, p = 1;
	while (p < cells) p <<= 1;
	return p + 1;
}

json vec3Json(const glm::vec3& v) { return json::array({ v.x, v.y, v.z }); }

// ── Writing the edited component back ────────────────────────────────────────
// The brush ran on a copy; this is what turns that copy into a change the editor
// made. `patch` is the terrain object the caller already read out of
// `componentsOf` and modified, so nothing here re-describes the component.
//
// The runtime carry-over afterwards is the one write outside the gateway, and
// the header says why. `heightmapTexture` is deliberately not in it: since the
// heightmap import gave the editor a way to set it, the scene writer emits it,
// so it rides through the serializer round-trip with the other authored fields.
struct CarryOver
{
	HE::UUID      weightmapTextureId{};
	std::uint32_t builtRes = 0;
	std::uint32_t builtChunksPerSide = 0;
	bool          fullRebuild = false;   // resolution snap, or no chunk grid yet
	bool          weightsDirty = false;
	bool          regionDirty = false;
	float         minX = 0, minZ = 0, maxX = 0, maxZ = 0;
};

ToolResult writeBack(EditorCommands& cmds, Terrain& t, json terrainPatch,
                     const CarryOver& carry, const McpTerrainHooks& hooks)
{
	const std::string uuid = uuidOf(*t.world, t.entity);
	json write = json::object();
	write["terrain"] = std::move(terrainPatch);

	const Result res = cmds.execute(
		Command::setComponents(t.entity, json::to_cbor(write)), Origin::External);
	if (!res.ok()) return failFor(res.error, uuid);

	// The component is a NEW one now — emplace_or_replace built it from the JSON —
	// so the pointer captured before the command is stale by construction.
	TerrainComponent* now = t.world->registry().try_get<TerrainComponent>(t.entity);
	if (!now) return failFor(CmdError::Failed, uuid);
	t.tc = now;

	now->weightmapTextureId  = carry.weightmapTextureId;
	now->builtRes            = carry.builtRes;
	now->builtChunksPerSide  = carry.builtChunksPerSide;
	now->weightsDirty        = carry.weightsDirty;
	now->dirty               = carry.fullRebuild;
	now->regionDirty         = carry.regionDirty;
	now->dirtyMinX = carry.minX; now->dirtyMaxX = carry.maxX;
	now->dirtyMinZ = carry.minZ; now->dirtyMaxZ = carry.maxZ;

	if (hooks.regenerate) hooks.regenerate();
	return ToolResult::ok(json::object());
}

// terrain_heightmap on a tile landscape. No copy of the ground exists to sample: the
// tiles of the editing region answer where the rectangle fits one (it is moved there
// for the read, which a brush call would do anyway), the coarse far heights elsewhere.
ToolResult tileHeightmap(const Terrain& r, const McpTileGround& tiles, const json& args)
{
	glm::dvec2 size(0.0);
	float lo = 0.0f, hi = 0.0f;
	if (!tiles.extent(size, lo, hi)) return failFor(CmdError::InvalidPayload, tiles.whyNot());
	const glm::dvec3 o = r.world->origin();
	const double bMinX = -o.x, bMaxX = size.x - o.x, bMinZ = -o.z, bMaxZ = size.y - o.z;
	double minX = numArg(args, "minX", bMinX), maxX = numArg(args, "maxX", bMaxX);
	double minZ = numArg(args, "minZ", bMinZ), maxZ = numArg(args, "maxZ", bMaxZ);
	if (minX > maxX) std::swap(minX, maxX);
	if (minZ > maxZ) std::swap(minZ, maxZ);
	// Clamped rather than refused, as on the single landscape.
	minX = std::clamp(minX, bMinX, bMaxX); maxX = std::clamp(maxX, bMinX, bMaxX);
	minZ = std::clamp(minZ, bMinZ, bMaxZ); maxZ = std::clamp(maxZ, bMinZ, bMaxZ);
	const int n = std::clamp(intArg(args, "samples", 33), 2, 128);
	const double stepX = (maxX - minX) / (n - 1), stepZ = (maxZ - minZ) / (n - 1);

	glm::dvec3 centre(0.0);
	tiles.region(*r.world, 0.5 * (minX + maxX) + o.x, 0.5 * (minZ + maxZ) + o.z,
	             0.5 * std::sqrt((maxX - minX) * (maxX - minX) + (maxZ - minZ) * (maxZ - minZ)), centre);

	json heights = json::array();
	float mn = std::numeric_limits<float>::max(), mx = std::numeric_limits<float>::lowest();
	int exactCount = 0, missing = 0;
	for (int zi = 0; zi < n; ++zi)
		for (int xi = 0; xi < n; ++xi)
		{
			float y = 0.0f;
			bool exact = false;
			if (!tiles.heightAt(minX + xi * stepX + o.x, minZ + zi * stepZ + o.z, y, exact))
			{
				heights.push_back(nullptr);
				++missing;
				continue;
			}
			y -= static_cast<float>(o.y);
			exactCount += exact ? 1 : 0;
			heights.push_back(y);
			mn = std::min(mn, y);
			mx = std::max(mx, y);
		}
	const int read = n * n - missing;
	return ToolResult::ok(json{
		{ "uuid",    uuidOf(*r.world, r.entity) },
		{ "samples", n },
		{ "rect", json{ { "minX", minX }, { "maxX", maxX }, { "minZ", minZ }, { "maxZ", maxZ } } },
		{ "step",    json::array({ stepX, stepZ }) },
		{ "origin",  json::array({ minX, minZ }) },
		{ "min",     read ? mn : 0.0f },
		{ "max",     read ? mx : 0.0f },
		{ "source",  read == 0 ? "none" : exactCount == read ? "tiles" : exactCount == 0 ? "coarse" : "mixed" },
		{ "unloaded", missing },
		{ "heights", std::move(heights) },
	});
}

// terrain_lake on a tile landscape. No copy to plan on: the lake layer's own entity
// actions (the ones the Spline tool's rows call) write the edit session's region, and
// the step around them is the undo entry. The spline's link was checked by the caller.
// shortcut: 'reshape' and 'dig' take their undo step before they know whether anything
// moves; a dry-run in the lake layer would spare the empty step.
ToolResult tileLake(Terrain& r, const McpTileGround& tiles, Entity sp, const std::string& splineUuid,
                    const std::string& action, const json& args)
{
	namespace L = HE::water::lake;
	HorizonWorld& world = *r.world;
	const float originY = static_cast<float>(world.origin().y);   // the tiles' levels are absolute metres
	json result{ { "uuid", uuidOf(world, r.entity) }, { "spline", splineUuid }, { "action", action } };
	std::uint32_t groundChanged = 0;
	bool changed = false;
	const std::uint16_t bodyBefore = L::linkOf(world, sp).body;   // 'remove' takes the link away

	if (action == "create")
	{
		if (hasArg(args, "body"))
			return failFor(CmdError::InvalidPayload,
			               "'body' (a painted pond takes the outline) is not available on a tile landscape. "
			               "Convert the pond in the editor's Water tab (To Lake) instead.");
		L::Params p;
		p.levelFromGround = !hasArg(args, "level");
		p.levelOffset     = static_cast<float>(numArg(args, "above", 0.0));
		p.level           = static_cast<float>(numArg(args, "level", 0.0)) + originY;
		p.dig             = boolArg(args, "dig", true);
		p.depth           = static_cast<float>(numArg(args, "depth", 2.0));
		p.bank            = static_cast<float>(numArg(args, "bank", 4.0));
		if (!std::isfinite(p.level) || !std::isfinite(p.levelOffset) ||
		    !std::isfinite(p.depth) || !std::isfinite(p.bank) || p.depth < 0.0f || p.bank < 0.0f)
			return failFor(CmdError::InvalidPayload,
			               "'level', 'above', 'depth' and 'bank' must be numbers; 'depth' and 'bank' must not be negative.");
		if (const std::string why = L::whyNot(world, r.entity, sp); !why.empty())
			return failFor(CmdError::InvalidPayload, why);
		L::Created made;
		tiles.step("Create Lake", [&] { made = L::create(world, r.entity, sp, p); });
		if (!made.ok) return failFor(CmdError::InvalidPayload, made.error);
		groundChanged = made.ground;
		changed = true;
		result["level"] = made.level - originY;
	}
	else if (action == "reshape")
	{
		HE::water::Result rs;
		tiles.step("Reshape Lake", [&] { rs = L::reshape(world, sp); });
		if (!rs.ok)
			return failFor(CmdError::InvalidPayload,
			               "The spline is not a closed shape of at least three points inside one editing region right now.");
		changed = rs.changed > 0;
		result["cellsChanged"] = static_cast<int>(rs.changed);
	}
	else if (action == "dig")
	{
		const float depth = static_cast<float>(numArg(args, "depth", 2.0));
		const float bank  = static_cast<float>(numArg(args, "bank", 4.0));
		if (!std::isfinite(depth) || !std::isfinite(bank) || depth < 0.0f || bank < 0.0f)
			return failFor(CmdError::InvalidPayload, "'depth' and 'bank' must be numbers and not negative.");
		TerrainSculpt::Result sr;
		tiles.step("Dig Lake", [&] { sr = L::dig(world, sp, depth, bank); });
		if (!sr.ok) return failFor(CmdError::InvalidPayload, "The lake has no outline to dig under.");
		groundChanged = sr.changed;
	}
	else if (action == "level")
	{
		if (!hasArg(args, "level"))
			return failFor(CmdError::InvalidPayload, "action 'level' needs 'level': the WORLD Y of the surface.");
		const float level = static_cast<float>(numArg(args, "level", 0.0));
		bool ok = false;
		tiles.step("Set Lake Level", [&] { ok = L::setLevel(world, sp, level + originY); });
		if (!ok) return failFor(CmdError::InvalidPayload, "'level' must be a number.");
		changed = true;
		result["level"] = level;
	}
	else   // remove
	{
		tiles.step("Remove Lake", [&] { changed = L::remove(world, sp); });
	}

	result["body"]    = static_cast<int>(action == "create" ? L::linkOf(world, sp).body : bodyBefore);
	result["ground"]  = static_cast<int>(groundChanged);
	result["changed"] = changed || groundChanged > 0;
	result["regenerated"] = changed || groundChanged > 0;
	return ToolResult::ok(std::move(result));
}

} // namespace

// ─── The tools ───────────────────────────────────────────────────────────────

void registerTerrainTools(McpToolRegistry& registry, EditorCommands& cmds,
                          McpTerrainHooks hooks)
{
	EditorCommands* c = &cmds;
	auto h = std::make_shared<McpTerrainHooks>(std::move(hooks));

	// ── terrain_info ─────────────────────────────────────────────────────────
	{
		McpTool t;
		t.name        = "terrain_info";
		t.description =
			"Describe the landscapes in the open scene: world footprint, height grid, "
			"noise parameters and whether the ground has been sculpted or painted. With "
			"no argument it lists every one of them, which is how a client learns the "
			"uuid the other terrain tools take. A streamed tile landscape is listed "
			"under 'tileLandscapes' and takes the same tools, one editing region (about "
			"1.9 tiles across) per call. Every coordinate and height on this interface "
			"is WORLD space.";
		t.inputSchema = objectSchema(json{
			{ "uuid", stringProp("Uuid of one landscape entity. Omit to describe all "
			                     "of them.") },
		}, {});
		t.handler = [c, h](const json& args) -> ToolResult {
			HorizonWorld* world = c->world();
			if (!world) return failFor(CmdError::NoWorld, {});

			std::vector<Entity> subjects, tileSubjects;
			if (hasArg(args, "uuid"))
			{
				const Terrain r = resolveTerrain(*c, args, h->tiles, /*mutates=*/false);
				if (!r.ok) return r.failure;
				if (r.tile) tileSubjects.push_back(r.entity);
				else        subjects.push_back(r.entity);
			}
			else
			{
				// Collected first, walked second — the same rule the entity tools
				// follow: reading components creates component storage, and adding
				// pools to the registry while iterating one of them is a crash.
				for (auto e : world->registry().view<TerrainComponent>())
					subjects.push_back(e);
			}

			json list = json::array();
			for (Entity e : subjects)
			{
				const auto& tc = world->registry().get<TerrainComponent>(e);
				const glm::vec3 wp = HE::worldPositionOf(*world, e);
				const std::uint32_t res = std::clamp(tc.resolution, 2u, kTerrainMaxResolution);

				// Over the WHOLE field, which is the master heightfield the chunks
				// are built from — sculpted heights when they exist, the fBm
				// otherwise, flat when the seed is 0.
				const std::vector<float> field = computeTerrainHeightField(tc);
				float mn = 0.0f, mx = 0.0f;
				if (!field.empty())
				{
					mn = *std::min_element(field.begin(), field.end());
					mx = *std::max_element(field.begin(), field.end());
				}

				json j{
					{ "uuid",          uuidOf(*world, e) },
					{ "name",          nameOf(*world, e) },
					{ "worldPosition", vec3Json(wp) },
					{ "sizeX",         tc.sizeX },
					{ "sizeZ",         tc.sizeZ },
					{ "resolution",    res },
					// World XZ rectangle the landscape covers. A brush position
					// outside it changes nothing, so this is the first thing to
					// check when a sculpt reports changed = 0.
					{ "bounds", json{
						{ "minX", wp.x - tc.sizeX * 0.5f },
						{ "maxX", wp.x + tc.sizeX * 0.5f },
						{ "minZ", wp.z - tc.sizeZ * 0.5f },
						{ "maxZ", wp.z + tc.sizeZ * 0.5f } } },
					{ "gridStep",   json::array({ tc.sizeX / static_cast<float>(res - 1),
					                              tc.sizeZ / static_cast<float>(res - 1) }) },
					{ "heightRange", json::array({ wp.y + mn, wp.y + mx }) },
					{ "sculpted",   tc.sculptHeights.size() ==
					                static_cast<size_t>(res) * res },
					{ "heightScale", tc.heightScale },
					{ "seed",        tc.seed },
					{ "octaves",     tc.octaves },
					{ "frequency",   tc.frequency },
					{ "lacunarity",  tc.lacunarity },
					{ "gain",        tc.gain },
					{ "uvTiling",    tc.uvTiling },
					{ "lodDistanceScale", tc.lodDistanceScale },
					// Visual only: the heights above (and collision) do not
					// include the displacement.
					{ "tessellationFactor",   tc.tessellationFactor },
					{ "displacementStrength", tc.displacementStrength },
					{ "painted",    !tc.layerWeights.empty() },
					{ "weightRes",   tc.weightRes },
					// The mean layer mix over the whole landscape, normalised,
					// one entry per layer (eight). Unpainted reads as
					// [1, 0, …], which is what the shader falls back to.
					{ "layerAverage", json(std::vector<float>(std::begin(tc.avgLayerWeights),
					                                          std::end(tc.avgLayerWeights))) },
				};
				// Only when it is a surprise. The chunk builder snaps the grid to
				// 2ⁿ+1 the first time it runs, resampling the heights — a client
				// that measured its grid step at 128 would find it moved.
				if (const std::uint32_t snap = snappedResolution(res); snap != res)
					j["resolutionSnapsTo"] = snap;
				list.push_back(std::move(j));
			}

			// The tile landscapes of the scene (a streamed pack, LandscapeWorldComponent): listed so a client sees that the
			// scene HAS ground, and does not create a second landscape because 'terrains' came back empty.
			json tiles = json::array();
			{
				if (!hasArg(args, "uuid"))
					for (auto e : world->registry().view<LandscapeWorldComponent>()) tileSubjects.push_back(e);
				// The size from the editor's own runtime where the tools have it (the world only knows a runtime it was drawn with).
				const HE::LandscapeRuntime* rt = world->landscapeRuntime();
				glm::dvec2 size = rt && rt->active() ? rt->worldSizeM() : glm::dvec2(0.0);
				float lo = 0.0f, hi = 0.0f;
				if (h->tiles.extent) h->tiles.extent(size, lo, hi);
				const glm::dvec3 o = world->origin();
				for (Entity e : tileSubjects)
				{
					const auto& lw = world->registry().get<LandscapeWorldComponent>(e);
					json j{
						{ "uuid",        uuidOf(*world, e) },
						{ "name",        nameOf(*world, e) },
						{ "pack",        lw.pack },
						{ "enabled",     lw.enabled },
						{ "heightRange", json::array({ lw.heightMinM, lw.heightMinM + lw.heightScaleM }) },
						// By these tools, right now: an open pack, no play mode, no pack job.
						{ "editable",    h->tiles.region && h->tiles.whyNot && h->tiles.whyNot().empty()
						                     && !(h->tiles.playing && h->tiles.playing()) },
					};
					// The world runs from (0, 0) to its size in absolute metres; the scene's floating origin is taken off.
					if (size.x > 0.0)
						j["bounds"] = json{ { "minX", -o.x }, { "maxX", size.x - o.x },
						                    { "minZ", -o.z }, { "maxZ", size.y - o.z } };
					// What a stored height is rounded to: a 'set' lands within half of it.
					j["heightStep"] = lw.heightScaleM / 65535.0f;
					tiles.push_back(std::move(j));
				}
			}

			return ToolResult::ok(json{
				{ "terrains", std::move(list) },
				{ "count",    static_cast<int>(subjects.size()) },   // of 'terrains'
				{ "tileLandscapes", std::move(tiles) },
			});
		};
		registry.add(std::move(t));
	}

	// ── terrain_heightmap ────────────────────────────────────────────────────
	{
		McpTool t;
		t.name        = "terrain_heightmap";
		t.description =
			"Read the ground height over a rectangle as plain numbers — the answer "
			"entity_get cannot give, because it carries the height field as one base64 "
			"blob. Heights are WORLD Y, sampled bilinearly on a regular grid, row-major "
			"with Z as the outer axis: heights[row * samples + column], row 0 at minZ, "
			"column 0 at minX. Feed a value straight back to terrain_sculpt with "
			"op 'set'. The grid is capped, so a full landscape comes back as a coarse "
			"survey; narrow the rectangle to look closely. On a tile landscape 'source' "
			"says where the numbers come from: 'tiles' (exact, a rectangle that fits one "
			"editing region), 'coarse' (the 32 m far heights around the editor camera) or "
			"'mixed'; a point outside what is loaded is null.";
		t.inputSchema = objectSchema(json{
			{ "uuid",    stringProp("Uuid of the landscape, from terrain_info.") },
			{ "minX",    numberProp("World X of the rectangle's low corner. Omit all "
			                        "four to survey the whole landscape.") },
			{ "minZ",    numberProp("World Z of the rectangle's low corner.") },
			{ "maxX",    numberProp("World X of the rectangle's high corner.") },
			{ "maxZ",    numberProp("World Z of the rectangle's high corner.") },
			{ "samples", json{ { "type", "integer" }, { "minimum", 2 }, { "maximum", 128 },
			                   { "description", "Grid points per side (default 33, at "
			                                    "most 128). The answer holds samples² "
			                                    "numbers." } } },
		}, { "uuid" });
		t.handler = [c, h](const json& args) -> ToolResult {
			const Terrain r = resolveTerrain(*c, args, h->tiles, /*mutates=*/false);
			if (!r.ok) return r.failure;
			if (r.tile) return tileHeightmap(r, h->tiles, args);
			const TerrainComponent& tc = *r.tc;

			const float bMinX = r.worldPos.x - tc.sizeX * 0.5f;
			const float bMaxX = r.worldPos.x + tc.sizeX * 0.5f;
			const float bMinZ = r.worldPos.z - tc.sizeZ * 0.5f;
			const float bMaxZ = r.worldPos.z + tc.sizeZ * 0.5f;

			float minX = static_cast<float>(numArg(args, "minX", bMinX));
			float maxX = static_cast<float>(numArg(args, "maxX", bMaxX));
			float minZ = static_cast<float>(numArg(args, "minZ", bMinZ));
			float maxZ = static_cast<float>(numArg(args, "maxZ", bMaxZ));
			if (minX > maxX) std::swap(minX, maxX);
			if (minZ > maxZ) std::swap(minZ, maxZ);
			// Clamped rather than refused: "give me the ground around the player"
			// legitimately reaches over the edge, and a refusal there would make the
			// tool unusable near a border. The rect that was actually read comes
			// back in the result, so nothing is hidden.
			minX = std::clamp(minX, bMinX, bMaxX); maxX = std::clamp(maxX, bMinX, bMaxX);
			minZ = std::clamp(minZ, bMinZ, bMaxZ); maxZ = std::clamp(maxZ, bMinZ, bMaxZ);

			const int n = std::clamp(intArg(args, "samples", 33), 2, 128);

			// A degenerate rect (a line, or a request entirely off the landscape
			// that clamped to zero width) still samples: every column then reads
			// the same X, which is a legal question about a cross-section.
			const float stepX = (n > 1) ? (maxX - minX) / static_cast<float>(n - 1) : 0.0f;
			const float stepZ = (n > 1) ? (maxZ - minZ) / static_cast<float>(n - 1) : 0.0f;

			json heights = json::array();
			float mn = std::numeric_limits<float>::max();
			float mx = std::numeric_limits<float>::lowest();
			for (int zi = 0; zi < n; ++zi)
			{
				const float wz = minZ + static_cast<float>(zi) * stepZ;
				for (int xi = 0; xi < n; ++xi)
				{
					const float wx = minX + static_cast<float>(xi) * stepX;
					// terrainHeightAt takes terrain-LOCAL XZ and returns a local Y.
					const float y = r.worldPos.y +
						terrainHeightAt(tc, wx - r.worldPos.x, wz - r.worldPos.z);
					heights.push_back(y);
					mn = std::min(mn, y);
					mx = std::max(mx, y);
				}
			}

			return ToolResult::ok(json{
				{ "uuid",    uuidOf(*r.world, r.entity) },
				{ "samples", n },
				{ "rect", json{ { "minX", minX }, { "maxX", maxX },
				                { "minZ", minZ }, { "maxZ", maxZ } } },
				{ "step",    json::array({ stepX, stepZ }) },
				// Where heights[0] was read, so a client can map an index back to a
				// world position without re-deriving the step.
				{ "origin",  json::array({ minX, minZ }) },
				{ "min",     heights.empty() ? 0.0f : mn },
				{ "max",     heights.empty() ? 0.0f : mx },
				{ "heights", std::move(heights) },
			});
		};
		registry.add(std::move(t));
	}

	// ── terrain_sculpt ───────────────────────────────────────────────────────
	{
		McpTool t;
		t.name        = "terrain_sculpt";
		t.description =
			"Shape the ground with one brush dab at a WORLD position: raise, lower, set "
			"to an exact height, flatten toward what is under the centre, smooth, or "
			"roughen. Full strength inside `radius`, fading linearly across `falloff`. "
			"Undoable in the editor like any other change. Read the result back with "
			"terrain_heightmap — a dab that landed outside the landscape reports "
			"changed 0 rather than failing (on a tile landscape, a dab off the world or "
			"wider than one editing region is refused with a sentence).";
		t.inputSchema = objectSchema(json{
			{ "uuid",   stringProp("Uuid of the landscape, from terrain_info.") },
			{ "x",      numberProp("World X of the brush centre.") },
			{ "z",      numberProp("World Z of the brush centre.") },
			{ "op",     json{ { "type", "string" },
			                  { "enum", json::array({ "raise", "lower", "set", "flatten",
			                                          "smooth", "roughen" }) },
			                  { "description", "What the brush does. Default 'raise'." } } },
			{ "radius", numberProp("Full-strength radius in world units. Default 10.") },
			{ "falloff",numberProp("Width of the linear fade outside `radius`, in world "
			                       "units. Default 5. Use 0 for a hard edge.") },
			{ "amount", numberProp("raise/lower: metres of height at full strength. "
			                       "roughen: bump amplitude in metres. smooth: blend "
			                       "toward the neighbourhood mean, 0..1. Ignored by "
			                       "'set' and 'flatten'. Default 1.") },
			{ "height", numberProp("op 'set' only, and required for it: the WORLD Y the "
			                       "ground lands on inside `radius`.") },
		}, { "uuid", "x", "z" });
		t.mutates = true;
		t.handler = [c, h](const json& args) -> ToolResult {
			Terrain r = resolveTerrain(*c, args, h->tiles);
			if (!r.ok) return r.failure;

			if (!hasArg(args, "x") || !hasArg(args, "z"))
				return failFor(CmdError::InvalidPayload,
				               "'x' and 'z' are required: the WORLD position of the brush "
				               "centre. terrain_info reports the landscape's bounds.");

			TerrainSculpt::Op op = TerrainSculpt::Op::Raise;
			if (const std::string opName = strArg(args, "op"); !opName.empty() &&
			    !TerrainSculpt::opFromName(opName.c_str(), op))
				return failFor(CmdError::InvalidPayload,
				               "'" + opName + "' is not a brush operation. Use one of "
				               "raise, lower, set, flatten, smooth, roughen.");

			if (op == TerrainSculpt::Op::Set && !hasArg(args, "height"))
				return failFor(CmdError::InvalidPayload,
				               "op 'set' needs 'height' — the world Y the ground should "
				               "land on. Without it the tool would have to guess a target "
				               "and would flatten the ground to zero.");

			const float wx      = static_cast<float>(numArg(args, "x", 0.0));
			const float wz      = static_cast<float>(numArg(args, "z", 0.0));
			const float radius  = static_cast<float>(numArg(args, "radius", 10.0));
			const float falloff = static_cast<float>(numArg(args, "falloff", 5.0));
			if (radius < 0.0 || falloff < 0.0 || radius + falloff <= 0.0f)
				return failFor(CmdError::InvalidPayload,
				               "'radius' and 'falloff' must not be negative and must not "
				               "both be zero — a brush with no extent touches nothing.");

			if (!focusTile(r, h->tiles, wx, wz, radius + falloff)) return r.failure;
			if (op == TerrainSculpt::Op::Set)
				if (const float y = static_cast<float>(numArg(args, "height", 0.0)); y < r.loY || y > r.hiY)
					return failFor(CmdError::InvalidPayload,
					               "'height' is outside what this tile landscape stores (" + std::to_string(r.loY) +
					               " to " + std::to_string(r.hiY) + "). terrain_info reports the range as 'heightRange'.");

			// Heights are stored terrain-local, so a world target loses the entity's
			// own Y. Deltas (raise/lower/roughen) and the smooth blend do not.
			const float amount = (op == TerrainSculpt::Op::Set)
				? static_cast<float>(numArg(args, "height", 0.0)) - r.worldPos.y
				: static_cast<float>(numArg(args, "amount", 1.0));

			// The brush runs on a COPY: the world is only written through the
			// gateway, and a refused command must leave nothing behind.
			TerrainComponent work = *r.tc;
			const HE::UUID      keepWeightmap = work.weightmapTextureId;
			const std::uint32_t keepBuiltRes  = work.builtRes;
			const std::uint32_t keepBuiltCps  = work.builtChunksPerSide;
			const bool          wasDirty      = work.dirty;
			work.dirty = false;   // ensureHeights sets it again if it snaps the grid

			const TerrainSculpt::Result sr = TerrainSculpt::apply(
				work, wx - r.worldPos.x, wz - r.worldPos.z, op, radius, falloff, amount);
			if (!sr.ok)
				return failFor(CmdError::InvalidPayload,
				               "The landscape has no extent (sizeX/sizeZ must be "
				               "positive), so there is nothing for a brush to touch.");

			const std::string uuid = uuidOf(*r.world, r.entity);
			json result{
				{ "uuid",       uuid },
				{ "op",         TerrainSculpt::opName(op) },
				{ "changed",    static_cast<int>(sr.changed) },
				{ "resolution", work.resolution },
				{ "center",     json::array({ wx, wz }) },
				{ "radius",     radius },
				{ "falloff",    falloff },
				// World Y under the brush centre afterwards — the cheapest way for a
				// client to see that a 'set' actually landed on what it asked for.
				{ "heightAtCenter", landed(r, r.worldPos.y + sr.centerHeight) },
			};
			if (sr.changed > 0)
			{
				result["touchedMin"] = landed(r, r.worldPos.y + sr.minHeight);
				result["touchedMax"] = landed(r, r.worldPos.y + sr.maxHeight);
			}

			// Nothing moved — off the landscape, or an amount of zero. Reported as a
			// success with changed 0 rather than pushed through the gateway: an undo
			// entry for a change that did not happen is an undo step that appears to
			// do nothing when a human presses it.
			if (sr.changed == 0)
			{
				result["regenerated"] = false;
				return ToolResult::ok(std::move(result));
			}
			if (r.tile)
			{
				tileStep(r, h->tiles, "Sculpt Landscape", std::move(work));
				result["regenerated"] = true;   // the tiles rebuild what is made from them
				return ToolResult::ok(std::move(result));
			}

			json terrain = componentsOf(*r.world, r.entity)["terrain"];
			if (!terrain.is_object())
				return failFor(CmdError::Failed, uuid);
			terrain["resolution"] = work.resolution;
			terrain["sculptHeightsB64"] = SceneSerializer::encodeBase64(
				reinterpret_cast<const std::uint8_t*>(work.sculptHeights.data()),
				work.sculptHeights.size() * sizeof(float));

			CarryOver carry;
			carry.weightmapTextureId = keepWeightmap;
			carry.builtRes           = keepBuiltRes;
			carry.builtChunksPerSide = keepBuiltCps;
			// A grid that was never built, or one whose resolution just snapped, has
			// to be rebuilt whole; anything else is the handful of chunks under the
			// brush.
			carry.fullRebuild  = wasDirty || work.dirty || keepBuiltRes == 0;
			carry.weightsDirty = false;
			carry.regionDirty  = work.regionDirty;
			carry.minX = work.dirtyMinX; carry.maxX = work.dirtyMaxX;
			carry.minZ = work.dirtyMinZ; carry.maxZ = work.dirtyMaxZ;

			const ToolResult wb = writeBack(*c, r, std::move(terrain), carry, *h);
			if (wb.isError) return wb;

			result["regenerated"] = static_cast<bool>(h->regenerate);
			return ToolResult::ok(std::move(result));
		};
		registry.add(std::move(t));
	}

	// ── terrain_mountain ─────────────────────────────────────────────────────
	// The Landscape mode's Mountain tool without the drag: one area, one call,
	// one undo step. TerrainGenerate does the maths, exactly as it does for the
	// editor's own tool.
	{
		McpTool t;
		t.name        = "terrain_mountain";
		t.description =
			"Grow a whole mountain inside an elliptical area in one call, instead of "
			"dabbing it with terrain_sculpt. The formation is ADDED to the ground that "
			"is there, so earlier sculpting stays underneath, and outside the area "
			"nothing moves. It reaches exactly `maxHeight` above the ground at its "
			"tallest point and blends back to nothing across `falloff` metres inside "
			"the rim. The same seed, area and settings give the same mountain again. "
			"Undoable in the editor like any other change; an area that misses the "
			"landscape reports changed 0 rather than failing.";
		t.inputSchema = objectSchema(json{
			{ "uuid",      stringProp("Uuid of the landscape, from terrain_info.") },
			{ "x",         numberProp("World X of the area's centre.") },
			{ "z",         numberProp("World Z of the area's centre.") },
			{ "radius",    numberProp("Radius of a round area in world units. Give this, "
			                          "or radiusX and radiusZ for an ellipse.") },
			{ "radiusX",   numberProp("Half-width of the area along world X. Overrides "
			                          "`radius` on that axis. A long thin ellipse makes a "
			                          "ridge.") },
			{ "radiusZ",   numberProp("Half-width of the area along world Z. Overrides "
			                          "`radius` on that axis.") },
			{ "maxHeight", numberProp("Metres the tallest point rises above the ground "
			                          "it stands on — a height ADDED, not a world Y. "
			                          "Negative digs a basin of the same shape. "
			                          "Default 30.") },
			{ "falloff",   numberProp("Width of the blend to zero at the rim, in world "
			                          "units, measured inwards. As wide as the radius "
			                          "gives one slope up to a summit; small gives steep "
			                          "flanks; 0 is a hard edge. Default 20.") },
			{ "roughness", numberProp("How much of the height is noisy relief rather than "
			                          "a smooth profile, 0..1. 0 is a clean dome. "
			                          "Default 0.5.") },
			{ "octaves",   json{ { "type", "integer" }, { "minimum", 1 }, { "maximum", 12 },
			                     { "description", "Layers of fBm noise in the relief, each "
			                                      "finer and half as high as the last. "
			                                      "Default 5." } } },
			{ "frequency", numberProp("Noise features across the area (per area, not per "
			                          "metre). Default 2.") },
			{ "seed",      json{ { "type", "integer" },
			                     { "description", "Which variation of the noise. Default 1." } } },
			{ "ridges",    numberProp("How much of the relief is ridged noise (sharp crests, "
			                          "V-shaped valleys) rather than round fBm, 0..1. Needs "
			                          "roughness above 0. Default 0.") },
			{ "erosion",   numberProp("Thermal erosion, 0..1: flanks steeper than a scree "
			                          "slope shed material downhill. Default 0.") },
			{ "terraces",  json{ { "type", "integer" }, { "minimum", 0 }, { "maximum", 256 },
			                     { "description", "Cut the height into this many level steps "
			                                      "from the ground to the peak. 0 is off. "
			                                      "Default 0." } } },
			{ "terraceSharpness", numberProp("How much of a step is level bench, 0..1: 0 leaves "
			                                 "the slope as it is, 1 is a staircase. Default 0.7.") },
			{ "paths",     json{ { "type", "integer" }, { "minimum", 0 }, { "maximum", 8 },
			                     { "description", "Trails from the rim up to the summit, spread "
			                                      "round the area and cut into the ground. Their "
			                                      "points come back as `paths` (world x, y, z), "
			                                      "ready for a spline. Default 0." } } },
			{ "pathWidth", numberProp("Width of a path's level bench in world units. Default 4.") },
			{ "pathMaxGrade", numberProp("Steepest a path should climb, rise over run. A "
			                             "steeper flank makes it traverse and turn back. "
			                             "Default 0.3.") },
		}, { "uuid", "x", "z" });
		t.mutates = true;
		t.handler = [c, h](const json& args) -> ToolResult {
			Terrain r = resolveTerrain(*c, args, h->tiles);
			if (!r.ok) return r.failure;

			if (!hasArg(args, "x") || !hasArg(args, "z"))
				return failFor(CmdError::InvalidPayload,
				               "'x' and 'z' are required: the WORLD position of the area's "
				               "centre. terrain_info reports the landscape's bounds.");

			const bool haveRadius = hasArg(args, "radius");
			if (!haveRadius && !(hasArg(args, "radiusX") && hasArg(args, "radiusZ")))
				return failFor(CmdError::InvalidPayload,
				               "The area needs a size: 'radius' for a round one, or both "
				               "'radiusX' and 'radiusZ' for an ellipse.");

			const double radius = numArg(args, "radius", 0.0);
			TerrainGenerate::Area area;
			area.radiusX = static_cast<float>(numArg(args, "radiusX", radius));
			area.radiusZ = static_cast<float>(numArg(args, "radiusZ", radius));
			if (!(area.radiusX > 0.0f) || !(area.radiusZ > 0.0f))
				return failFor(CmdError::InvalidPayload,
				               "'radius' / 'radiusX' / 'radiusZ' must be positive — an area "
				               "with no extent grows nothing.");

			// Refused rather than clamped, so the settings that come back in the
			// answer are the ones the mountain was actually made with.
			TerrainGenerate::Params p;
			p.maxHeight = static_cast<float>(numArg(args, "maxHeight", p.maxHeight));
			p.falloff   = static_cast<float>(numArg(args, "falloff",   p.falloff));
			p.roughness = static_cast<float>(numArg(args, "roughness", p.roughness));
			p.octaves   = intArg(args, "octaves", p.octaves);
			p.frequency = static_cast<float>(numArg(args, "frequency", p.frequency));
			p.seed      = intArg(args, "seed", p.seed);
			if (!(p.falloff >= 0.0f))
				return failFor(CmdError::InvalidPayload,
				               "'falloff' must not be negative. Use 0 for a hard edge.");
			if (!(p.roughness >= 0.0f && p.roughness <= 1.0f))
				return failFor(CmdError::InvalidPayload,
				               "'roughness' must be between 0 and 1.");
			if (p.octaves < 1 || p.octaves > 12)
				return failFor(CmdError::InvalidPayload,
				               "'octaves' must be between 1 and 12.");
			if (!(p.frequency > 0.0f))
				return failFor(CmdError::InvalidPayload,
				               "'frequency' must be positive.");
			p.ridges           = static_cast<float>(numArg(args, "ridges", p.ridges));
			p.erosion          = static_cast<float>(numArg(args, "erosion", p.erosion));
			p.terraces         = intArg(args, "terraces", p.terraces);
			p.terraceSharpness = static_cast<float>(numArg(args, "terraceSharpness", p.terraceSharpness));
			p.paths            = intArg(args, "paths", p.paths);
			p.pathWidth        = static_cast<float>(numArg(args, "pathWidth", p.pathWidth));
			p.pathMaxGrade     = static_cast<float>(numArg(args, "pathMaxGrade", p.pathMaxGrade));
			if (!(p.ridges >= 0.0f && p.ridges <= 1.0f) || !(p.erosion >= 0.0f && p.erosion <= 1.0f)
			    || !(p.terraceSharpness >= 0.0f && p.terraceSharpness <= 1.0f))
				return failFor(CmdError::InvalidPayload,
				               "'ridges', 'erosion' and 'terraceSharpness' must be between 0 and 1.");
			if (p.terraces < 0 || p.terraces > 256)
				return failFor(CmdError::InvalidPayload,
				               "'terraces' must be between 0 and 256. 0 is off.");
			if (p.paths < 0 || p.paths > 8)
				return failFor(CmdError::InvalidPayload,
				               "'paths' must be between 0 and 8. 0 is off.");
			if (!(p.pathWidth > 0.0f) || !(p.pathMaxGrade > 0.0f))
				return failFor(CmdError::InvalidPayload,
				               "'pathWidth' and 'pathMaxGrade' must be positive.");

			// Only the XZ centre crosses into terrain-local space. maxHeight is an
			// amount ADDED, like terrain_sculpt's raise — not a target like its
			// 'set' — so the entity's own Y has nothing to do with it.
			const float wx = static_cast<float>(numArg(args, "x", 0.0));
			const float wz = static_cast<float>(numArg(args, "z", 0.0));
			if (!focusTile(r, h->tiles, wx, wz, std::max(area.radiusX, area.radiusZ))) return r.failure;   // as the editor's Mountain drag
			area.centerX = wx - r.worldPos.x;
			area.centerZ = wz - r.worldPos.z;

			// On a COPY, for the same reason as terrain_sculpt.
			TerrainComponent work = *r.tc;
			const HE::UUID      keepWeightmap = work.weightmapTextureId;
			const std::uint32_t keepBuiltRes  = work.builtRes;
			const std::uint32_t keepBuiltCps  = work.builtChunksPerSide;
			const bool          wasDirty      = work.dirty;
			work.dirty = false;   // ensureHeights sets it again if it snaps the grid

			const TerrainGenerate::Result gr = TerrainGenerate::mountain(work, area, p);
			if (!gr.ok)
				return failFor(CmdError::InvalidPayload,
				               "The landscape has no extent (sizeX/sizeZ must be "
				               "positive), so there is no ground to grow a mountain on.");

			const std::string uuid = uuidOf(*r.world, r.entity);
			json result{
				{ "uuid",       uuid },
				{ "changed",    static_cast<int>(gr.changed) },
				{ "resolution", work.resolution },
				{ "center",     json::array({ wx, wz }) },
				{ "radiusX",    area.radiusX },
				{ "radiusZ",    area.radiusZ },
				{ "maxHeight",  p.maxHeight },
				{ "falloff",    p.falloff },
				{ "roughness",  p.roughness },
				{ "octaves",    p.octaves },
				{ "frequency",  p.frequency },
				{ "seed",       p.seed },
			};
			if (gr.changed > 0)
			{
				result["peakAdded"]  = gr.peakAdded;
				result["touchedMin"] = landed(r, r.worldPos.y + gr.minHeight);
				result["touchedMax"] = landed(r, r.worldPos.y + gr.maxHeight);
			}
			if (p.paths > 0)
			{
				// World points, rim first: what a client hands to a spline.
				json paths = json::array();
				for (const std::vector<TerrainGenerate::PathPoint>& line : gr.paths)
				{
					json pts = json::array();
					for (const TerrainGenerate::PathPoint& pt : line)
						pts.push_back(json::array({ r.worldPos.x + pt.x, r.worldPos.y + pt.y, r.worldPos.z + pt.z }));
					paths.push_back(std::move(pts));
				}
				result["paths"] = std::move(paths);
			}

			// Off the landscape, or a height of zero: no undo step for a change
			// that did not happen — see terrain_sculpt.
			if (gr.changed == 0)
			{
				result["regenerated"] = false;
				return ToolResult::ok(std::move(result));
			}
			if (r.tile)
			{
				tileStep(r, h->tiles, "Generate Mountain", std::move(work));
				result["regenerated"] = true;
				return ToolResult::ok(std::move(result));
			}

			json terrain = componentsOf(*r.world, r.entity)["terrain"];
			if (!terrain.is_object())
				return failFor(CmdError::Failed, uuid);
			terrain["resolution"] = work.resolution;
			terrain["sculptHeightsB64"] = SceneSerializer::encodeBase64(
				reinterpret_cast<const std::uint8_t*>(work.sculptHeights.data()),
				work.sculptHeights.size() * sizeof(float));

			CarryOver carry;
			carry.weightmapTextureId = keepWeightmap;
			carry.builtRes           = keepBuiltRes;
			carry.builtChunksPerSide = keepBuiltCps;
			// The region is the area's bounding box, which TerrainGenerate set.
			carry.fullRebuild  = wasDirty || work.dirty || keepBuiltRes == 0;
			carry.weightsDirty = false;
			carry.regionDirty  = work.regionDirty;
			carry.minX = work.dirtyMinX; carry.maxX = work.dirtyMaxX;
			carry.minZ = work.dirtyMinZ; carry.maxZ = work.dirtyMaxZ;

			const ToolResult wb = writeBack(*c, r, std::move(terrain), carry, *h);
			if (wb.isError) return wb;

			result["regenerated"] = static_cast<bool>(h->regenerate);
			return ToolResult::ok(std::move(result));
		};
		registry.add(std::move(t));
	}

	// ── terrain_paint ────────────────────────────────────────────────────────
	{
		McpTool t;
		t.name        = "terrain_paint";
		t.description =
			"Paint one of the landscape's twelve material layers at a WORLD position. The "
			"layers are named by the material's Landscape Layer Blend node; the weights "
			"under the brush stay normalised, so painting a different layer over a spot "
			"undoes the first. Undoable in the editor like any other change. The first "
			"paint on an unpainted landscape allocates the weightmap, which changes "
			"nothing visually on its own.";
		t.inputSchema = objectSchema(json{
			{ "uuid",  stringProp("Uuid of the landscape, from terrain_info.") },
			{ "x",     numberProp("World X of the brush centre.") },
			{ "z",     numberProp("World Z of the brush centre.") },
			{ "layer", json{ { "type", "integer" }, { "minimum", 0 },
			                 { "maximum", kTerrainMaxLayers - 1 },
			                 { "description", "Which of the twelve layers to paint, 0..11, in "
			                                  "the order the material's Landscape Layer Blend "
			                                  "names them. 0 is what an unpainted landscape "
			                                  "shows." } } },
			{ "radius",  numberProp("Full-strength radius in world units. Default 10.") },
			{ "falloff", numberProp("Width of the linear fade outside `radius`. "
			                        "Default 5.") },
			{ "strength",numberProp("How far the texels move toward the layer per call, "
			                        "0..1. Default 1, which paints it solid in one dab.") },
		}, { "uuid", "x", "z", "layer" });
		t.mutates = true;
		t.handler = [c, h](const json& args) -> ToolResult {
			Terrain r = resolveTerrain(*c, args, h->tiles);
			if (!r.ok) return r.failure;

			if (!hasArg(args, "x") || !hasArg(args, "z"))
				return failFor(CmdError::InvalidPayload,
				               "'x' and 'z' are required: the WORLD position of the brush "
				               "centre. terrain_info reports the landscape's bounds.");

			const int layer = intArg(args, "layer", -1);
			if (layer < 0 || layer >= kTerrainMaxLayers)
				return failFor(CmdError::InvalidPayload,
				               "'layer' must be 0..11 — a landscape blends at most twelve "
				               "material layers.");

			const float wx       = static_cast<float>(numArg(args, "x", 0.0));
			const float wz       = static_cast<float>(numArg(args, "z", 0.0));
			const float radius   = static_cast<float>(numArg(args, "radius", 10.0));
			const float falloff  = static_cast<float>(numArg(args, "falloff", 5.0));
			const float strength = static_cast<float>(numArg(args, "strength", 1.0));
			if (radius < 0.0f || falloff < 0.0f || radius + falloff <= 0.0f)
				return failFor(CmdError::InvalidPayload,
				               "'radius' and 'falloff' must not be negative and must not "
				               "both be zero — a brush with no extent touches nothing.");
			if (strength <= 0.0f || strength > 1.0f)
				return failFor(CmdError::InvalidPayload,
				               "'strength' must be greater than 0 and at most 1.");
			if (!focusTile(r, h->tiles, wx, wz, radius + falloff)) return r.failure;

			TerrainComponent work = *r.tc;
			const HE::UUID      keepWeightmap = work.weightmapTextureId;
			const std::uint32_t keepBuiltRes  = work.builtRes;
			const std::uint32_t keepBuiltCps  = work.builtChunksPerSide;
			const bool          wasDirty      = work.dirty;

			const std::vector<std::uint8_t> before  = work.layerWeights;
			const std::vector<std::uint8_t> before2 = work.layerWeights2;
			const std::vector<std::uint8_t> before3 = work.layerWeights3;
			// paint() answers false for two different things: a landscape with no
			// extent, and a dab that fell entirely off the weightmap. Only the first
			// is a mistake the client made — the second is the same "nothing
			// happened" that terrain_sculpt reports as changed 0, and refusing it
			// would make the two tools disagree about the same request.
			if (!TerrainPaint::paint(work, wx - r.worldPos.x, wz - r.worldPos.z,
			                         layer, radius, falloff, strength) &&
			    (work.sizeX <= 0.0f || work.sizeZ <= 0.0f))
				return failFor(CmdError::InvalidPayload,
				               "The landscape has no extent (sizeX/sizeZ must be "
				               "positive), so there is nothing for a brush to touch.");

			const std::string uuid = uuidOf(*r.world, r.entity);
			// The mix at the brush centre afterwards, normalised to 1 — what the
			// shader will blend by, and the only readable proof the dab landed.
			// One entry per layer, all twelve: layers 4..7 read 0 until a stroke
			// on one of them gives the landscape its second weight page, 8..11
			// until one gives it the third.
			json mix = json::array();
			for (int k = 0; k < kTerrainMaxLayers; ++k) mix.push_back(0.0f);
			{
				const std::uint32_t wr = work.weightRes;
				const float u = (wx - r.worldPos.x + work.sizeX * 0.5f) / work.sizeX;
				const float v = (wz - r.worldPos.z + work.sizeZ * 0.5f) / work.sizeZ;
				std::uint8_t px[kTerrainMaxLayers] = {};
				if (u >= 0.0f && u < 1.0f && v >= 0.0f && v < 1.0f &&
				    TerrainPaint::texelWeights(work,
				        static_cast<std::uint32_t>(u * static_cast<float>(wr)),
				        static_cast<std::uint32_t>(v * static_cast<float>(wr)), px))
				{
					float sum = 0.0f;
					for (int k = 0; k < kTerrainMaxLayers; ++k) sum += static_cast<float>(px[k]);
					for (int k = 0; k < kTerrainMaxLayers; ++k)
						mix[k] = sum > 0.0f ? static_cast<float>(px[k]) / sum : 0.0f;
				}
			}

			json result{
				{ "uuid",      uuid },
				{ "layer",     layer },
				{ "weightRes", work.weightRes },
				{ "center",    json::array({ wx, wz }) },
				{ "radius",    radius },
				{ "falloff",   falloff },
				{ "mixAtCenter", std::move(mix) },
			};

			// Allocating the weightmap IS a change even when no texel moved: the
			// landscape goes from "unpainted, shader falls back to layer 0" to a
			// real map, and that has to be written or the next call re-allocates it.
			if (work.layerWeights == before && work.layerWeights2 == before2
			    && work.layerWeights3 == before3)
			{
				result["changed"]     = false;
				result["regenerated"] = false;
				return ToolResult::ok(std::move(result));
			}
			result["changed"] = true;
			if (r.tile)
			{
				tileStep(r, h->tiles, "Paint Landscape", std::move(work));
				result["regenerated"] = true;
				return ToolResult::ok(std::move(result));
			}

			json terrain = componentsOf(*r.world, r.entity)["terrain"];
			if (!terrain.is_object())
				return failFor(CmdError::Failed, uuid);
			terrain["weightRes"] = work.weightRes;
			terrain["layerWeightsB64"] = SceneSerializer::encodeBase64(
				work.layerWeights.data(), work.layerWeights.size());
			if (work.layerWeights2.size() == work.layerWeights.size())
			{
				terrain["layerWeights2B64"] = SceneSerializer::encodeBase64(
					work.layerWeights2.data(), work.layerWeights2.size());
				if (work.layerWeights3.size() == work.layerWeights.size())
					terrain["layerWeights3B64"] = SceneSerializer::encodeBase64(
						work.layerWeights3.data(), work.layerWeights3.size());
			}

			CarryOver carry;
			// The texture is REPLACED in place when its uuid survives, and registered
			// afresh when it does not — carrying it over is what keeps a hundred
			// paint calls from leaving a hundred abandoned textures behind.
			carry.weightmapTextureId = keepWeightmap;
			carry.builtRes           = keepBuiltRes;
			carry.builtChunksPerSide = keepBuiltCps;
			carry.fullRebuild        = wasDirty || keepBuiltRes == 0;
			carry.weightsDirty       = true;
			// Paint changes no heights, so no chunk mesh has to be rebuilt at all.
			carry.regionDirty        = false;

			const ToolResult wb = writeBack(*c, r, std::move(terrain), carry, *h);
			if (wb.isError) return wb;

			result["regenerated"] = static_cast<bool>(h->regenerate);
			return ToolResult::ok(std::move(result));
		};
		registry.add(std::move(t));
	}

	// ── terrain_lake ─────────────────────────────────────────────────────────
	// The Spline panel's Lake section and the Water panel's To Lake button for a
	// client. The registry's water.* rows are exec rows and MCP does not call
	// those (they write the world without undo); this one runs on a COPY of the
	// landscape and goes back through the gateway, so it is one undo step like
	// terrain_sculpt. The lake is identified by its spline: draw a closed one with
	// entity_create (a 'spline' component with controlPoints and closed: true),
	// then call this with action 'create'.
	{
		McpTool t;
		t.name        = "terrain_lake";
		t.description =
			"Make and shape a lake on a landscape from a CLOSED spline entity: water at a "
			"level inside the spline's outline, optionally with a bed dug under it and a "
			"bank sloping on both sides of the outline — down to the bed inside it, back "
			"up to the old ground outside it — meeting at the water's own level right on "
			"the outline, so the ground outside it never sinks below the water. The lake "
			"is identified by its spline. "
			"Actions: 'create' (default) makes the lake — with 'level' (WORLD Y) the "
			"surface stands there, without it at the lowest ground under the outline "
			"plus 'above'; give 'body' to turn an existing painted pond into this "
			"spline's lake instead of making new water. 'reshape' lays the water along "
			"the spline's CURRENT points (the editor also does this by itself every "
			"frame; water painted with the brush stays, the ground is never touched). "
			"'dig' digs the bed again under the current outline. 'level' moves the "
			"surface to a WORLD height. 'remove' takes the water away, keeping the spline "
			"and the ground. All coordinates and heights are WORLD space. Undoable in the "
			"editor as one step. Read the result back with api_water_levelAt / "
			"api_water_bodyAt.";
		t.inputSchema = objectSchema(json{
			{ "uuid",   stringProp("Uuid of the landscape, from terrain_info.") },
			{ "spline", stringProp("Uuid of the closed spline entity that is (or will be) the lake's outline.") },
			{ "action", json{ { "type", "string" },
			                  { "enum", json::array({ "create", "reshape", "dig", "level", "remove" }) },
			                  { "description", "What to do. Default 'create'." } } },
			{ "level",  numberProp("create / level: the WORLD Y of the surface. 'create' without it takes "
			                       "the lowest ground under the outline plus 'above'.") },
			{ "above",  numberProp("create without 'level': metres above the lowest ground under the "
			                       "outline. Default 0.") },
			{ "dig",    json{ { "type", "boolean" },
			                  { "description", "create: also dig the bed. Default true." } } },
			{ "depth",  numberProp("create / dig: how far below the surface the bed lies, metres. Default 2.") },
			{ "bank",   numberProp("create / dig: width of the slope on either side of the outline, metres "
			                       "— inward down to the bed, outward back up to the old ground, both "
			                       "from the water's level right on the outline. Default 4. 0 is a hard "
			                       "edge (the full depth right up to the outline).") },
			{ "body",   json{ { "type", "integer" },
			                  { "description", "create: the number of a painted pond on this landscape to "
			                                   "turn into this spline's lake (its level is kept). Omit to "
			                                   "make new water." } } },
		}, { "uuid", "spline" });
		t.mutates = true;
		t.handler = [c, h](const json& args) -> ToolResult {
			namespace L = HE::water::lake;
			Terrain r = resolveTerrain(*c, args, h->tiles);
			if (!r.ok) return r.failure;

			const std::string splineUuid = strArg(args, "spline");
			Entity sp = entt::null;
			if (!splineUuid.empty()) sp = entityByUuid(*r.world, splineUuid);
			if (sp == entt::null)
				return failFor(splineUuid.empty() ? CmdError::InvalidPayload : CmdError::NotFound,
				               splineUuid.empty()
				                   ? std::string("'spline' is required: the uuid of the closed spline entity "
				                                 "that draws the lake. Make one with entity_create and a "
				                                 "'spline' component.")
				                   : splineUuid);
			if (!r.world->registry().all_of<SplineComponent>(sp))
				return failFor(CmdError::InvalidPayload,
				               "Entity '" + splineUuid + "' has no spline component, so it cannot be a lake's outline.");

			std::string action = strArg(args, "action");
			if (action.empty()) action = "create";
			if (action != "create" && action != "reshape" && action != "dig" &&
			    action != "level" && action != "remove")
				return failFor(CmdError::InvalidPayload,
				               "'" + action + "' is not a lake action. Use one of create, reshape, dig, level, remove.");

			const L::Link link = L::linkOf(*r.world, sp);
			const bool isLakeHere = link.body != HE::water::kNoBody && link.terrain == r.entity;
			if (link.body != HE::water::kNoBody && link.terrain != r.entity)
				return failFor(CmdError::InvalidPayload,
				               "That spline is already the lake of another landscape.");
			if (action != "create" && !isLakeHere)
				return failFor(CmdError::InvalidPayload,
				               "That spline is not a lake on this landscape yet. Call terrain_lake with action 'create' first.");
			if (action == "create" && isLakeHere)
				return failFor(CmdError::InvalidPayload,
				               "That spline already is a lake. Move its points to reshape it, or use action 'dig' / 'level'.");

			if (r.tile) return tileLake(r, h->tiles, sp, splineUuid, action, args);

			// Everything runs on a copy: the world is only written through the gateway.
			TerrainComponent work = *r.tc;
			const HE::UUID      keepWeightmap = work.weightmapTextureId;
			const std::uint32_t keepBuiltRes  = work.builtRes;
			const std::uint32_t keepBuiltCps  = work.builtChunksPerSide;
			const bool          wasDirty      = work.dirty;
			work.dirty = false;   // ensureHeights sets it again if it snaps the grid

			const std::string uuid = uuidOf(*r.world, r.entity);
			json result{ { "uuid", uuid }, { "spline", splineUuid }, { "action", action } };
			std::uint32_t groundChanged = 0;
			bool changed = false;
			std::uint16_t body = link.body;

			if (action == "create")
			{
				L::Params p;
				p.levelFromGround = !hasArg(args, "level");
				p.levelOffset     = static_cast<float>(numArg(args, "above", 0.0));
				p.level           = static_cast<float>(numArg(args, "level", 0.0)) - r.worldPos.y;
				p.dig             = boolArg(args, "dig", true);
				p.depth           = static_cast<float>(numArg(args, "depth", 2.0));
				p.bank            = static_cast<float>(numArg(args, "bank", 4.0));
				if (!std::isfinite(p.level) || !std::isfinite(p.levelOffset) ||
				    !std::isfinite(p.depth) || !std::isfinite(p.bank) || p.depth < 0.0f || p.bank < 0.0f)
					return failFor(CmdError::InvalidPayload,
					               "'level', 'above', 'depth' and 'bank' must be numbers; 'depth' and 'bank' must not be negative.");

				const L::Plan plan = L::plan(*r.world, r.entity, sp, p);
				if (!plan.error.empty()) return failFor(CmdError::InvalidPayload, plan.error);

				if (hasArg(args, "body"))
				{
					const int pond = intArg(args, "body", 0);
					if (pond <= 0 || pond > 65535 || !work.water.findBody(static_cast<std::uint16_t>(pond)))
						return failFor(CmdError::InvalidPayload,
						               "'body' is not a body of water on this landscape. api_water_bodyAt "
						               "tells which body a point is in.");
					body = static_cast<std::uint16_t>(pond);
					if (work.water.findBody(body)->fromSpline())
						return failFor(CmdError::InvalidPayload, "That body already is a lake.");
					if (!L::adopt(work, body, plan.spline, plan.polygon).ok)
						return failFor(CmdError::InvalidPayload, "The outline could not be given to that pond.");
					if (p.dig)
					{
						const TerrainSculpt::Result sr = L::dig(work, body, p.depth, p.bank);
						groundChanged = sr.changed;
					}
					result["level"] = r.worldPos.y + work.water.findBody(body)->level;
				}
				else
				{
					const L::Created made = L::apply(work, plan, p);
					if (!made.ok) return failFor(CmdError::InvalidPayload, made.error);
					body = made.body;
					groundChanged = made.ground;
					result["level"] = r.worldPos.y + made.level;
				}
				changed = true;
			}
			else if (action == "reshape")
			{
				std::vector<glm::vec2> poly;
				if (!L::polygonOf(*r.world, sp, r.entity, poly))
					return failFor(CmdError::InvalidPayload,
					               "The spline is not a closed shape of at least three points right now.");
				// follow, not the bare reshape: a lake that digs its own bed takes it
				// along, as the editor's own sync does (Thema 188 Schritt 2).
				const HE::water::Result rs = L::follow(work, body, poly);
				if (!rs.ok) return failFor(CmdError::InvalidPayload, "The outline lies outside the landscape.");
				changed = rs.changed > 0 || work.water.findBody(body)->polygon != r.tc->water.findBody(body)->polygon;
				result["cellsChanged"] = static_cast<int>(rs.changed);
			}
			else if (action == "dig")
			{
				const float depth = static_cast<float>(numArg(args, "depth", 2.0));
				const float bank  = static_cast<float>(numArg(args, "bank", 4.0));
				if (!std::isfinite(depth) || !std::isfinite(bank) || depth < 0.0f || bank < 0.0f)
					return failFor(CmdError::InvalidPayload, "'depth' and 'bank' must be numbers and not negative.");
				const TerrainSculpt::Result sr = L::dig(work, body, depth, bank);
				if (!sr.ok) return failFor(CmdError::InvalidPayload, "The lake has no outline to dig under.");
				groundChanged = sr.changed;
				changed = sr.changed > 0;
			}
			else if (action == "level")
			{
				if (!hasArg(args, "level"))
					return failFor(CmdError::InvalidPayload, "action 'level' needs 'level': the WORLD Y of the surface.");
				const float local = static_cast<float>(numArg(args, "level", 0.0)) - r.worldPos.y;
				if (!HE::water::setLevel(work, body, local))
					return failFor(CmdError::InvalidPayload, "'level' must be a number.");
				changed = work.water.findBody(body)->level != r.tc->water.findBody(body)->level;
			}
			else   // remove
			{
				HE::water::removeBody(work, body);
				changed = true;
			}

			result["body"]    = static_cast<int>(body);
			result["ground"]  = static_cast<int>(groundChanged);
			if (action != "remove")
				if (const HE::water::Body* b = work.water.findBody(body))
				{
					result["wetCells"] = static_cast<int>(work.water.wetCells(body));
					result["level"]    = r.worldPos.y + b->level;
				}
			result["changed"] = changed || groundChanged > 0;

			// Nothing moved: a success, and no undo step for it.
			if (!changed && groundChanged == 0)
			{
				result["regenerated"] = false;
				return ToolResult::ok(std::move(result));
			}

			// The edited copy as the scene format would write it: one serializer, so a
			// field added to the landscape or its water appears here with no change.
			json terrain;
			{
				HorizonWorld scratch;
				const Entity se = scratch.createEntity("Landscape");
				scratch.registry().emplace<TerrainComponent>(se, work);
				terrain = componentsOf(scratch, se)["terrain"];
			}
			if (!terrain.is_object())
				return failFor(CmdError::Failed, uuid);

			CarryOver carry;
			carry.weightmapTextureId = keepWeightmap;
			carry.builtRes           = keepBuiltRes;
			carry.builtChunksPerSide = keepBuiltCps;
			carry.fullRebuild  = wasDirty || work.dirty || keepBuiltRes == 0;
			carry.weightsDirty = false;
			carry.regionDirty  = work.regionDirty;
			carry.minX = work.dirtyMinX; carry.maxX = work.dirtyMaxX;
			carry.minZ = work.dirtyMinZ; carry.maxZ = work.dirtyMaxZ;

			const ToolResult wb = writeBack(*c, r, std::move(terrain), carry, *h);
			if (wb.isError) return wb;

			result["regenerated"] = static_cast<bool>(h->regenerate);
			return ToolResult::ok(std::move(result));
		};
		registry.add(std::move(t));
	}
}

} // namespace HE::Ed
