#include "HorizonScene/SceneSerializer.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/CookAnalysis.h"
#include "HorizonScene/CookedStatic.h"
#include "HorizonScene/Components/NameComponent.h"
#include "HorizonScene/Components/HierarchyComponent.h"
#include "HorizonScene/Components/TransformComponent.h"
#include "HorizonScene/Components/Transform2DComponent.h"
#include "HorizonScene/Components/MeshComponent.h"
#include "HorizonScene/Components/MaterialComponent.h"
#include "HorizonScene/Components/CameraComponent.h"
#include "HorizonScene/Components/CameraRigComponent.h"
#include "HorizonScene/Components/MovementComponent.h"
#include "HorizonScene/Components/NetworkComponent.h"
#include "HorizonScene/Components/LightComponent.h"
#include "HorizonScene/Components/DecalComponent.h"
#include "HorizonScene/Components/RopeComponent.h"
#include "HorizonScene/Components/SplineComponent.h"
#include "HorizonScene/Components/TrailComponent.h"
#include "HorizonScene/Components/WaterObstacleComponent.h"
#include "HorizonScene/Components/RigidBodyComponent.h"
#include "HorizonScene/Components/ColliderComponent.h"
#include "HorizonScene/Components/JointComponent.h"
#include "HorizonScene/Components/CharacterControllerComponent.h"
#include "HorizonScene/Components/ScriptComponent.h"
#include "HorizonScene/Components/LandscapeWorldComponent.h"
#include "HorizonScene/Components/LandscapeStampComponent.h"
#include "HorizonScene/Components/SaveStateComponent.h"
#include "HorizonScene/Components/StreamingComponent.h"
#include "HorizonScene/Components/EditorLockComponent.h"   // the Outliner's lock, an entity-level field
#include "HorizonScene/Components/TagComponent.h"
#include "HorizonScene/Components/InactiveComponent.h"     // the "Active" switch, a component like any other
#include "HorizonScene/Components/MobilityComponent.h"    // the author's Static/Movable choice (entity cooking)
#include "HorizonScene/Components/PrefabInstanceComponent.h"
#include "HorizonScene/Components/EnvironmentComponent.h"
#include "HorizonScene/Components/EnvironmentLightComponent.h"
#include "HorizonScene/Components/LandscapeGenerated.h"
#include <ContentManager/DefaultAssets.h>   // kLegacyEngineWaterMaterialId
#include "HorizonScene/Components/WeatherComponent.h"
#include "HorizonScene/Components/TerrainComponent.h"
#include "HorizonScene/Components/AudioSourceComponent.h"
#include "HorizonScene/Components/AudioListenerComponent.h"
#include "HorizonScene/Components/ParticleSystemComponent.h"
#include "HorizonScene/Components/LODComponent.h"
#include "HorizonScene/Components/FoliageComponent.h"
#include "HorizonScene/Components/UICanvasComponent.h"
#include "HorizonScene/Components/UIElementComponent.h"
#include "HorizonScene/Components/UITextComponent.h"
#include "HorizonScene/Components/UIImageComponent.h"
#include "HorizonScene/Components/UIButtonComponent.h"
#include "HorizonScene/Components/WorldWidgetComponent.h"
#include "HorizonScene/Components/AnimatorStateMachineComponent.h"
#include "HorizonScene/Components/AnimatorComponent.h"
#include "HorizonScene/Components/AnimatorBlendComponent.h"
#include "HorizonScene/Components/RootMotionComponent.h"
#include "HorizonScene/Components/AnimationLayerComponent.h"
#include "HorizonScene/Components/IkComponent.h"
#include "HorizonScene/Components/SkeletalMeshComponent.h"
#include "HorizonScene/Components/PropertyAnimatorComponent.h"
#include "HorizonScene/Components/SequencePlayerComponent.h"
#include "HorizonScene/Components/NavMeshComponent.h"
#include "HorizonScene/Components/NavAgentComponent.h"
#include "HorizonScene/NavigationSystem.h"
#include "HorizonScene/EngineApi.h"   // HE_ENV_FIELDS_* — the EnvironmentComponent field list
#include <ContentManager/ContentManager.h> // syncPrefabInstances: the asset blobs
#include <ContentManager/Assets.h>
#include <Diagnostics/Log.h>
#include <JobSystem/JobSystem.h>   // releaseOnWorker
#include <UIWidget/UIWidgetTree.h> // UICanvasScaleMode
#include "HorizonScene/SceneJsonParse.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <functional>
#include <cstring>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

using json = nlohmann::json;

// ── (De)serialisation helpers ────────────────────────────────────────────────
namespace
{
	json vec3ToJson(const glm::vec3& v)  { return json::array({ v.x, v.y, v.z }); }
	json vec2ToJson(const glm::vec2& v)  { return json::array({ v.x, v.y }); }
	json vec4ToJson(const glm::vec4& v)  { return json::array({ v.x, v.y, v.z, v.w }); }

	glm::vec4 jsonToVec4(const json& j, const glm::vec4& fallback)
	{
		if (!j.is_array() || j.size() != 4) return fallback;
		return { j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>() };
	}

	// Base64 (RFC 4648) for embedding a large binary array (terrain sculptHeights)
	// as ONE string node instead of a JSON array of N floats — the array form builds
	// N nlohmann json nodes (N≈260k for a 513² terrain), which dominated the editor
	// undo snapshot (saveToMemory → CBOR). The string is host-endian raw float bytes;
	// fine for the in-memory undo and for same-arch scene files (all targets little-endian).
	constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string base64Encode(const uint8_t* data, size_t len)
	{
		std::string out;
		out.reserve(((len + 2) / 3) * 4);
		for (size_t i = 0; i < len; i += 3)
		{
			uint32_t n = static_cast<uint32_t>(data[i]) << 16;
			if (i + 1 < len) n |= static_cast<uint32_t>(data[i + 1]) << 8;
			if (i + 2 < len) n |= static_cast<uint32_t>(data[i + 2]);
			out.push_back(kB64[(n >> 18) & 63]);
			out.push_back(kB64[(n >> 12) & 63]);
			out.push_back((i + 1 < len) ? kB64[(n >> 6) & 63] : '=');
			out.push_back((i + 2 < len) ? kB64[n & 63]        : '=');
		}
		return out;
	}
	std::vector<uint8_t> base64Decode(const std::string& s)
	{
		auto val = [](char c) -> int {
			if (c >= 'A' && c <= 'Z') return c - 'A';
			if (c >= 'a' && c <= 'z') return c - 'a' + 26;
			if (c >= '0' && c <= '9') return c - '0' + 52;
			if (c == '+') return 62;
			if (c == '/') return 63;
			return -1;
		};
		std::vector<uint8_t> out;
		out.reserve(s.size() / 4 * 3);
		int buf = 0, bits = 0;
		for (char c : s)
		{
			if (c == '=') break;
			const int v = val(c);
			if (v < 0) continue;
			buf = (buf << 6) | v; bits += 6;
			if (bits >= 8) { bits -= 8; out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF)); }
		}
		return out;
	}

	glm::vec3 jsonToVec3(const json& j, const glm::vec3& fallback)
	{
		if (!j.is_array() || j.size() != 3) return fallback;
		return { j[0].get<float>(), j[1].get<float>(), j[2].get<float>() };
	}
	glm::vec2 jsonToVec2(const json& j, const glm::vec2& fallback)
	{
		if (!j.is_array() || j.size() != 2) return fallback;
		return { j[0].get<float>(), j[1].get<float>() };
	}

	json uuidToJson(const HE::UUID& id)  { return json::array({ id.hi, id.lo }); }

	HE::UUID jsonToUuid(const json& j)
	{
		if (!j.is_array() || j.size() != 2) return {};
		HE::UUID id;
		id.hi = j[0].get<uint64_t>();
		id.lo = j[1].get<uint64_t>();
		return id;
	}

	// A MATERIAL reference. The engine water material used to be {0x400, 1}, the
	// UUID of T_Landscape_Grass_Albedo; scenes saved then still name it so, and
	// nothing but the water material can be meant in a material slot.
	HE::UUID jsonToMaterialUuid(const json& j)
	{
		const HE::UUID id = jsonToUuid(j);
		return id == HE::kLegacyEngineWaterMaterialId ? HE::kEngineWaterMaterialId : id;
	}

	// ── Foliage layers ───────────────────────────────────────────────────────
	// One layer's fields. A component with ONE layer writes them flat into the
	// "foliage" object, exactly the keys a scene had before layers existed, so an
	// old scene saves byte for byte as it was; only two or more layers go into a
	// "layers" array. Everything the old format did not have is written only when
	// it differs from its default, which keeps that promise for every untouched
	// layer. `visibleKey` names the layer's own switch: "visible" inside the
	// array, "layerVisible" in the flat form, where "visible" has always been
	// the component's (zone hiding).
	json foliageLayerToJson(const FoliageLayer& l, const char* visibleKey)
	{
		const FoliageLayer def;
		json j = {
			{ "mesh",         uuidToJson(l.meshAssetId) },
			{ "material",     uuidToJson(l.materialAssetId) },
			{ "density",      l.density },
			{ "seed",         l.seed },
			{ "minScale",     l.minScale },
			{ "maxScale",     l.maxScale },
			{ "drawDistance", l.drawDistance },
			{ "maskRes",      l.maskRes },
		};
		if (!l.name.empty())                        j["name"]           = l.name;
		if (l.maskId != 0)                          j["maskId"]         = l.maskId;
		if (l.visible != def.visible)               j[visibleKey]       = l.visible;
		if (l.bucketSize != def.bucketSize)         j["bucketSize"]     = l.bucketSize;
		if (l.castsShadow != def.castsShadow)       j["castsShadow"]    = l.castsShadow;
		if (l.contributesAO != def.contributesAO)   j["contributesAO"]  = l.contributesAO;
		if (l.shadowDistance != def.shadowDistance) j["shadowDistance"] = l.shadowDistance;
		if (l.lodHysteresis != def.lodHysteresis)   j["lodHysteresis"]  = l.lodHysteresis;
		// Placement rules (slope, height, paint weight): a layer without any writes none.
		if (l.slopeMin != def.slopeMin)             j["slopeMin"]       = l.slopeMin;
		if (l.slopeMax != def.slopeMax)             j["slopeMax"]       = l.slopeMax;
		if (l.heightMin != def.heightMin)           j["heightMin"]      = l.heightMin;
		if (l.heightMax != def.heightMax)           j["heightMax"]      = l.heightMax;
		if (l.weightLayer != def.weightLayer)       j["weightLayer"]    = l.weightLayer;
		// Apply-tag (Thema 327): absent for a hand-added layer, exactly like today.
		if (l.sourceAssetId != def.sourceAssetId)
		{
			j["sourceAsset"] = uuidToJson(l.sourceAssetId);
			j["sourceEntry"] = l.sourceEntry;
		}
		// Farther detail levels; a layer without any writes no key at all.
		if (!l.lods.empty())
		{
			json lods = json::array();
			for (const FoliageLod& d : l.lods)
				lods.push_back({ { "mesh",     uuidToJson(d.meshAssetId) },
				                 { "material", uuidToJson(d.materialAssetId) },
				                 { "distance", d.distance },
				                 { "density",  d.density } });
			j["lods"] = std::move(lods);
		}
		// Painted density mask, the same base64 treatment as the terrain's
		// layer weights: one byte per texel, absent when the layer is uniform.
		if (!l.densityMask.empty())
			j["densityMaskB64"] = base64Encode(l.densityMask.data(), l.densityMask.size());
		return j;
	}

	FoliageLayer foliageLayerFromJson(const json& c, const char* visibleKey)
	{
		FoliageLayer l;
		l.name            = c.value("name",           l.name);
		l.visible         = c.value(visibleKey,       l.visible);
		l.meshAssetId     = jsonToUuid(c.value("mesh",     json()));
		l.materialAssetId = jsonToMaterialUuid(c.value("material", json()));
		l.density         = c.value("density",        l.density);
		l.seed            = c.value("seed",           l.seed);
		l.minScale        = c.value("minScale",       l.minScale);
		l.maxScale        = c.value("maxScale",       l.maxScale);
		l.drawDistance    = c.value("drawDistance",   l.drawDistance);
		l.maskRes         = c.value("maskRes",        l.maskRes);
		l.maskId          = static_cast<uint8_t>(std::clamp(c.value("maskId", 0), 0, 255));
		l.bucketSize      = c.value("bucketSize",     l.bucketSize);
		l.castsShadow     = c.value("castsShadow",    l.castsShadow);
		l.contributesAO   = c.value("contributesAO",  l.contributesAO);
		l.shadowDistance  = c.value("shadowDistance", l.shadowDistance);
		l.lodHysteresis   = std::max(0.0f, c.value("lodHysteresis", l.lodHysteresis));
		l.slopeMin        = std::clamp(c.value("slopeMin", l.slopeMin), 0.0f, 1.0f);
		l.slopeMax        = std::clamp(c.value("slopeMax", l.slopeMax), 0.0f, 1.0f);
		l.heightMin       = std::clamp(c.value("heightMin", l.heightMin), -FoliageLayer::kNoHeightLimit, FoliageLayer::kNoHeightLimit);
		l.heightMax       = std::clamp(c.value("heightMax", l.heightMax), -FoliageLayer::kNoHeightLimit, FoliageLayer::kNoHeightLimit);
		// Out of range = no paint rule (a hand-edited file, or a peer with more layers).
		l.weightLayer     = c.value("weightLayer", l.weightLayer);
		if (l.weightLayer < 0 || l.weightLayer >= kTerrainMaxLayers) l.weightLayer = -1;
		if (c.contains("sourceAsset"))
		{
			l.sourceAssetId = jsonToUuid(c["sourceAsset"]);
			l.sourceEntry   = c.value("sourceEntry", l.sourceEntry);
		}
		if (c.contains("lods") && c["lods"].is_array())
		{
			for (const json& d : c["lods"])
			{
				if (!d.is_object() || l.lods.size() >= FoliageLayer::kMaxLods) continue;
				FoliageLod lod;
				lod.meshAssetId     = jsonToUuid(d.value("mesh",     json()));
				lod.materialAssetId = jsonToMaterialUuid(d.value("material", json()));
				lod.distance        = std::max(0.0f, d.value("distance", lod.distance));
				lod.density         = std::clamp(d.value("density", lod.density), 0.0f, 1.0f);
				l.lods.push_back(lod);
			}
			// The extraction walks the levels outwards; a hand-edited file may not.
			std::stable_sort(l.lods.begin(), l.lods.end(),
			                 [](const FoliageLod& a, const FoliageLod& b) { return a.distance < b.distance; });
		}
		if (c.contains("densityMaskB64") && c["densityMaskB64"].is_string())
		{
			l.densityMask = base64Decode(c["densityMaskB64"].get<std::string>());
			// A truncated/mismatched blob would index out of bounds when
			// sampled or painted — drop it (uniform scatter) rather than
			// carry a half-sized mask.
			if (l.densityMask.size() != static_cast<size_t>(l.maskRes) * l.maskRes)
				l.densityMask.clear();
		}
		return l;
	}

	// An entity's stable identity. Every entity gets one in
	// HorizonWorld::createEntity, so the fallback only fires for an entity built
	// by some path that bypassed it — minting one on the spot keeps the file
	// valid rather than writing a zero id that would later collide with every
	// other zero id.
	HE::UUID entityUuid(entt::registry& registry, Entity entity)
	{
		if (auto* c = registry.try_get<EntityIdComponent>(entity)) return c->id;
		const HE::UUID fresh = HE::UUID::generate();
		registry.emplace<EntityIdComponent>(entity, EntityIdComponent{ fresh });
		return fresh;
	}

	json propValueToJson(const ScriptPropValue& v)
	{
		switch (v.type)
		{
		case ScriptPropType::Float:  return { {"type","float"},  {"value", v.f} };
		case ScriptPropType::Int:    return { {"type","int"},    {"value", v.i} };
		case ScriptPropType::Bool:   return { {"type","bool"},   {"value", v.b} };
		case ScriptPropType::String: return { {"type","string"}, {"value", v.s} };
		}
		return {};
	}

	ScriptPropValue jsonToPropValue(const json& j)
	{
		ScriptPropValue v;
		std::string type = j.value("type", "float");
		if (type == "int")    { v.type = ScriptPropType::Int;    v.i = j.value("value", 0);    }
		else if (type == "bool")   { v.type = ScriptPropType::Bool;   v.b = j.value("value", false); }
		else if (type == "string") { v.type = ScriptPropType::String; v.s = j.value("value", std::string{}); }
		else                       { v.type = ScriptPropType::Float;  v.f = j.value("value", 0.0f); }
		return v;
	}

	// ── Field lists shared by both sides of the round-trip ───────────────────
	// A component whose two halves are mechanical (write field → read field back)
	// is described ONCE and both halves are generated from that list, so a new
	// field can no longer be added to the writer and forgotten in the reader.
	//
	// EnvironmentComponent reuses HE_ENV_FIELDS_* from EngineApi.h — the same list
	// that generates its scripting API — with exactly one exception: `flash` is the
	// WeatherSystem's lightning strobe, rewritten every frame during a storm. It
	// has never been in the scene file and must stay out, or a reloaded scene would
	// start frozen mid-strike (test: "Lightning flash is deliberately runtime-only
	// and is not persisted").
	constexpr bool envFieldPersisted(std::string_view field) { return field != "flash"; }

	// NavMeshComponent::config — a flat block of bake parameters, 1:1 on both sides.
#define HE_NAVCFG_FIELDS(X) \
	X(cellSize) X(cellHeight) X(walkableHeight) X(walkableClimb) \
	X(walkableRadius) X(maxSlope) X(maxEdgeLen) X(maxSimplification) \
	X(minRegionArea) X(mergeRegionArea) X(detailSampleDist) X(detailMaxError)

	// ── Per-entity component → JSON ──────────────────────────────────────────
	json serializeComponents(entt::registry& registry, Entity entity)
	{
		json comps;
		if (auto* t = registry.try_get<TransformComponent>(entity))
		{
			comps["transform"] = {
				{ "position", vec3ToJson(t->position) },
				{ "rotation", vec3ToJson(t->rotation) },
				{ "scale",    vec3ToJson(t->scale) },
			};
		}
		if (auto* t = registry.try_get<Transform2DComponent>(entity))
		{
			comps["transform2d"] = {
				{ "position", vec2ToJson(t->position) },
				{ "rotation", t->rotation },
				{ "scale",    vec2ToJson(t->scale) },
			};
		}
		// Skip MeshComponent for terrain entities — it is regenerated from
		// TerrainComponent parameters at load time, so it must not be
		// serialised (stale meshAssetIds break cross-session UUID stability).
		if (auto* m = registry.try_get<MeshComponent>(entity);
		    m != nullptr && !registry.all_of<TerrainComponent>(entity))
		{
			// The mesh the entity HAS, not the level LODSystem swapped in this frame:
			// when the id is one of the entity's levels, LOD0 is levels[0] (navigation
			// and physics read it there too).
			HE::UUID asset = m->meshAssetId;
			if (const auto* lod = registry.try_get<LODComponent>(entity); lod && !lod->levels.empty()
			    && !(lod->levels[0].meshId == HE::UUID{}))
				for (size_t i = 1; i < lod->levels.size(); ++i)
					if (lod->levels[i].meshId == asset) { asset = lod->levels[0].meshId; break; }
			comps["mesh"] = {
				{ "asset",          uuidToJson(asset) },
				{ "lodBias",        m->lodBias },
				{ "visible",        m->visible },
				{ "castsShadow",    m->castsShadow },
				{ "receivesShadow", m->receivesShadow },
			};
		}
		if (auto* m = registry.try_get<MaterialComponent>(entity))
		{
			comps["material"] = {
				{ "asset", uuidToJson(m->materialAssetId) },
			};
			// Per-entity node-graph param overrides (name → [x,y,z,w]).
			if (!m->paramOverrides.empty())
			{
				json ovs = json::array();
				for (const auto& ov : m->paramOverrides)
					ovs.push_back({ { "name", ov.name },
					                { "value", { ov.value[0], ov.value[1], ov.value[2], ov.value[3] } } });
				comps["material"]["paramOverrides"] = std::move(ovs);
			}
			// Per-slot overrides, index = LOD0 material slot. Written only when
			// one is actually set, so a scene that never used them is unchanged
			// on disk; trailing nulls are trimmed for the same reason.
			if (m->hasSlotOverride())
			{
				size_t n = m->slotOverrides.size();
				while (n > 0 && m->slotOverrides[n - 1] == HE::UUID{}) --n;
				json slots = json::array();
				for (size_t i = 0; i < n; ++i)
					slots.push_back(uuidToJson(m->slotOverrides[i]));
				comps["material"]["slotOverrides"] = std::move(slots);
			}
		}
		if (auto* c = registry.try_get<CameraComponent>(entity))
		{
			comps["camera"] = {
				{ "fovDegrees",   c->fovDegrees },
				{ "nearPlane",    c->nearPlane },
				{ "farPlane",     c->farPlane },
				{ "isMain",       c->isMain },
				{ "orthographic", c->orthographic },
			};
		}
		if (auto* mv = registry.try_get<MovementComponent>(entity))
		{
			// Config only. moveInput/lookYaw/lookPitch are this frame's intent
			// and are cleared at the end of it — saving them would restore a
			// character mid-step.
			comps["movement"] = {
				{ "maxSpeed",         mv->maxSpeed },
				{ "turnRate",         mv->turnRate },
				{ "orientToMovement", mv->orientToMovement },
				{ "moveSpace",        static_cast<uint8_t>(mv->moveSpace) },
			};
		}
		if (auto* nc = registry.try_get<NetworkComponent>(entity))
		{
			// Config only. netId and owner are handed out by the server when the
			// entity is registered for a session (GameReplication::registerEntity)
			// and mean nothing outside it — a saved id would come back as a stale
			// claim on a slot the next session gives to someone else.
			comps["network"] = {
				{ "replicates",         nc->replicates },
				{ "relevanceRadius",    nc->relevanceRadius },
				{ "replicateTransform", nc->replicateTransform },
				{ "maxSpeed",           nc->maxSpeed },
				{ "maxVerticalSpeed",   nc->maxVerticalSpeed },
			};
		}
		if (auto* rig = registry.try_get<CameraRigComponent>(entity))
		{
			// yaw/pitch are runtime state, but they are also the camera's
			// starting direction on load — dropping them would snap every
			// reloaded scene back to due north. meshHiddenByRig is NOT saved:
			// it says what the rig did to a mesh this session, and a fresh
			// session has done nothing yet.
			comps["cameraRig"] = {
				{ "mode",           static_cast<uint8_t>(rig->mode) },
				{ "target",         uuidToJson(rig->target) },
				{ "pivotOffset",    vec3ToJson(rig->pivotOffset) },
				{ "armOffset",      vec3ToJson(rig->armOffset) },
				{ "armLength",      rig->armLength },
				{ "yaw",            rig->yaw },
				{ "pitch",          rig->pitch },
				{ "roll",           rig->roll },
				{ "sensitivity",    rig->sensitivity },
				{ "stickSensitivity", rig->stickSensitivity },
				{ "stickInvertY",     rig->stickInvertY },
				{ "pitchMin",       rig->pitchMin },
				{ "pitchMax",       rig->pitchMax },
				{ "targetYaw",       static_cast<uint8_t>(rig->targetYaw) },
				{ "targetTurnRate",  rig->targetTurnRate },
				{ "hideTargetMesh",  rig->hideTargetMesh },
				{ "collision",       rig->collision },
				{ "collisionRadius", rig->collisionRadius },
				// The lag KNOBS are scene data. The smoothed pose behind them
				// (pivotLagged, armYaw, armPitch) is not, for the same reason
				// meshHiddenEntity is not: PIE writes a stop snapshot, and a
				// saved lag pose would become authored content from then on.
				{ "lagEnabled",       rig->lag.enabled },
				{ "lagPositionSpeed", rig->lag.positionSpeed },
				{ "lagRotationSpeed", rig->lag.rotationSpeed },
				{ "lagMaxDistance",   rig->lag.maxDistance },
				{ "lagSnapDistance",  rig->lag.snapDistance },
			};
		}
		if (auto* l = registry.try_get<LightComponent>(entity))
		{
			comps["light"] = {
				{ "type",         static_cast<uint8_t>(l->type) },
				{ "color",        vec3ToJson(l->color) },
				{ "intensity",    l->intensity },
				{ "range",        l->range },
				{ "spotAngle",    l->spotAngle },
				{ "cullDistance", l->cullDistance },
				{ "visible",      l->visible },
				{ "castsShadow",  l->castsShadow },
			};
		}
		if (auto* d = registry.try_get<DecalComponent>(entity))
		{
			comps["decal"] = {
				{ "color",     { d->color.r, d->color.g, d->color.b, d->color.a } },
				{ "roughness", d->roughness },
				{ "texture",   uuidToJson(d->textureId) },
			};
		}
		if (auto* rope = registry.try_get<RopeComponent>(entity))
		{
			// runtimeMeshId and builtHash are deliberately absent: the mesh is
			// generated at runtime and its UUID means nothing in another session.
			json pts = json::array();
			for (const glm::vec3& p : rope->controlPoints) pts.push_back(vec3ToJson(p));
			comps["rope"] = {
				{ "visible",        rope->visible },
				{ "points",         std::move(pts) },
				{ "attachStart",    uuidToJson(rope->attachStart) },
				{ "attachEnd",      uuidToJson(rope->attachEnd) },
				{ "sag",            rope->sag },
				{ "shape",          static_cast<uint8_t>(rope->shape) },
				{ "radius",         rope->radius },
				{ "radialSegments", rope->radialSegments },
				{ "samplesPerSpan", rope->samplesPerSpan },
				{ "uvTileLength",   rope->uvTileLength },
				{ "twoSided",       rope->twoSidedGeometry },
				{ "castsShadow",    rope->castsShadow },
				{ "material",       uuidToJson(rope->materialAssetId) },
			};
		}
		if (auto* spline = registry.try_get<SplineComponent>(entity))
		{
			// The whole component is authored data, so the whole component is
			// written. "closed" is the flag as authored, not Curve::closed(): a
			// two-point spline saved as closed must come back closed, so that
			// adding the third point after a reload closes it.
			json pts = json::array();
			for (const glm::vec3& p : spline->controlPoints) pts.push_back(vec3ToJson(p));
			comps["spline"] = {
				{ "points", std::move(pts) },
				{ "closed", spline->closed },
			};
		}
		if (auto* tr = registry.try_get<TrailComponent>(entity))
		{
			// The point ring buffer stays out for the same reason a particle pool
			// does: it is one moment of a running effect, and restoring it would
			// hang a stale band in the air the instant the scene loads.
			comps["trail"] = {
				{ "visible",           tr->visible },
				{ "emitting",          tr->emitting },
				{ "lifetime",          tr->lifetime },
				{ "minVertexDistance", tr->minVertexDistance },
				{ "maxPoints",         tr->maxPoints },
				{ "startWidth",        tr->startWidth },
				{ "endWidth",          tr->endWidth },
				{ "alignment",         static_cast<uint8_t>(tr->alignment) },
				{ "material",          uuidToJson(tr->materialAssetId) },
			};
		}
		if (auto* wo = registry.try_get<WaterObstacleComponent>(entity))
		{
			comps["waterObstacle"] = {
				{ "enabled", wo->enabled },
				{ "foam",    wo->foam },
				{ "margin",  wo->margin },
				{ "wake",    wo->wake },
				// Written even at its default: the reference is what the packer and the
				// preload follow, an omitted one would ship the scene without its foam.
				{ "foamMaterial", uuidToJson(wo->foamMaterial) },
			};
		}
		if (auto* r = registry.try_get<RigidBodyComponent>(entity))
		{
			comps["rigidbody"] = {
				{ "type",        static_cast<uint8_t>(r->type) },
				{ "mass",        r->mass },
				{ "friction",    r->friction },
				{ "restitution", r->restitution },
				{ "is2D",        r->is2D },
				{ "layer",       r->collisionLayer },
			};
			// Water (Thema 179): written only off their defaults, so a scene without
			// any saves byte for byte as it did before the fields existed.
			if (!r->affectedByWater) comps["rigidbody"]["affectedByWater"] = false;
			if (r->density > 0.0f)   comps["rigidbody"]["density"] = r->density;
		}
		if (auto* col = registry.try_get<ColliderComponent>(entity))
		{
			comps["collider"] = {
				{ "shape",     static_cast<uint8_t>(col->shape) },
				{ "halfEx",    { col->halfExtents.x, col->halfExtents.y, col->halfExtents.z } },
				{ "radius",    col->radius },
				{ "height",    col->height },
				{ "isTrigger", col->isTrigger },
			};
			// Only when set, like the water fields above.
			if (!col->surface.empty()) comps["collider"]["surface"] = col->surface;
		}
		if (auto* j = registry.try_get<JointComponent>(entity))
		{
			// `target` is an ENTITY reference, written like RopeComponent's
			// attachments — the same [hi, lo] pair, so a joint survives a merge
			// of two branches that each added entities.
			comps["joint"] = {
				{ "type",     static_cast<uint8_t>(j->type) },
				{ "target",   uuidToJson(j->target) },
				{ "anchorA",  { j->anchorA.x, j->anchorA.y, j->anchorA.z } },
				{ "anchorB",  { j->anchorB.x, j->anchorB.y, j->anchorB.z } },
				{ "axis",     { j->axis.x, j->axis.y, j->axis.z } },
				{ "minLimit", j->minLimit },
				{ "maxLimit", j->maxLimit },
				{ "motorTarget",      j->motorTarget },
				{ "motorMaxForce",    j->motorMaxForce },
				{ "breakForce",       j->breakForce },
				{ "collideConnected", j->collideConnected },
			};
		}
		if (auto* cc = registry.try_get<CharacterControllerComponent>(entity))
		{
			// Authored fields only. velocity/isGrounded/airTime are runtime state
			// written by the physics step and are meaningless in a scene file.
			// `jumpSpeed` belongs here with gravity: it is the other half of the
			// jump the author tuned, and without it every packaged game would
			// jump at the 5 m/s default no matter what the Details panel showed.
			comps["characterController"] = {
				{ "slopeLimit", cc->slopeLimit },
				{ "stepHeight", cc->stepHeight },
				{ "skinWidth",  cc->skinWidth  },
				{ "mass",       cc->mass       },
				{ "gravity",    cc->gravity    },
				{ "jumpSpeed",  cc->jumpSpeed  },
				{ "layer",      cc->collisionLayer },
			};
		}
		if (auto* s = registry.try_get<ScriptComponent>(entity))
		{
			json props = json::object();
			for (const auto& [k, v] : s->properties)
				props[k] = propValueToJson(v);
			comps["script"] = {
				{ "asset",      uuidToJson(s->scriptAssetId) },
				{ "moduleName", s->moduleName },
				{ "enabled",    s->enabled },
				{ "properties", std::move(props) },
			};
		}
		if (auto* ss = registry.try_get<SaveStateComponent>(entity))
		{
			comps["saveState"] = {
				{ "enabled",        ss->enabled },
				{ "saveTransform",  ss->saveTransform },
				{ "saveVisibility", ss->saveVisibility },
				{ "saveScriptVars", ss->saveScriptVars },
			};
		}
		// The world-scale tile landscape (Thema 326): a pack and how far to stream it.
		if (auto* lw = registry.try_get<LandscapeWorldComponent>(entity))
		{
			comps["landscapeWorld"] = {
				{ "enabled",      lw->enabled },
				{ "pack",         lw->pack },
				{ "streaming",    lw->streaming },
				{ "loadRadius",   lw->loadRadius },
				{ "budgetMB",     lw->budgetMB },
				{ "heightMinM",   lw->heightMinM },
				{ "heightScaleM", lw->heightScaleM },
				{ "textureGroup", lw->textureGroup },
				{ "textureMeters", lw->textureMeters },
			};
			if (lw->groupMix()) comps["landscapeWorld"]["mixBaseGroup"] = lw->mixBaseGroup;
		}
		// A heightmap stamped onto the tile landscape (LandscapeStamps.h); its place is the entity's transform.
		if (auto* ls = registry.try_get<LandscapeStampComponent>(entity))
		{
			comps["landscapeStamp"] = {
				{ "enabled", ls->enabled },
				{ "texture", uuidToJson(ls->textureId) },
				{ "heightmapFile", ls->heightmapFile },
				{ "channel", ls->channel },
				{ "sizeM",   ls->sizeM },
				{ "heightM", ls->heightM },
				{ "falloff", ls->falloff },
			};
		}
		// Where the entity lives in a split scene (the splitter reads it, CellSplit.cpp).
		if (auto* st = registry.try_get<StreamingComponent>(entity))
			comps["streaming"] = { { "mode", static_cast<int>(st->mode) } };
		if (auto* pl = registry.try_get<PrefabInstanceComponent>(entity))
		{
			// Written like every other asset reference — [hi, lo] inside the
			// components block — which is also what makes AssetRefScan find an
			// instance when someone deletes the prefab it came from.
			//
			// Bindings and overrides are written only when there are any: a scene
			// that never used them stays byte-for-byte what it was, and the loader
			// treats a missing list as empty either way. Order is preserved on
			// both — the Inspector lists overrides in the order they were made.
			json prefab = { { "asset", uuidToJson(pl->asset) } };
			if (!pl->bindings.empty())
			{
				json bindings = json::array();
				for (const auto& b : pl->bindings)
					bindings.push_back({ { "template", uuidToJson(b.templateEntity) },
					                     { "entity",   uuidToJson(b.instanceEntity) } });
				prefab["bindings"] = std::move(bindings);
			}
			if (!pl->overrides.empty())
			{
				json overrides = json::array();
				for (const auto& o : pl->overrides)
				{
					json ov = { { "entity",    uuidToJson(o.templateEntity) },
					            { "component", o.component } };
					if (!o.property.empty()) ov["property"] = o.property;
					overrides.push_back(std::move(ov));
				}
				prefab["overrides"] = std::move(overrides);
			}
			comps["prefab"] = std::move(prefab);
		}
		if (auto* e = registry.try_get<EnvironmentComponent>(entity))
		{
			// One key per HE_ENV_FIELDS_* row (see envFieldPersisted above). Key
			// names are the member names, exactly as the hand-written block wrote
			// them — the on-disk format is unchanged.
			json env = json::object();
#define HE_ENV_SER_PLAIN(m, Name, disp, ...) if (envFieldPersisted(#m)) env[#m] = e->m;
#define HE_ENV_SER_COLOR(m, Name, disp) if (envFieldPersisted(#m)) env[#m] = vec3ToJson(e->m);
			HE_ENV_FIELDS_FLOAT(HE_ENV_SER_PLAIN)
			HE_ENV_FIELDS_BOOL (HE_ENV_SER_PLAIN)
			HE_ENV_FIELDS_INT  (HE_ENV_SER_PLAIN)
			HE_ENV_FIELDS_COLOR(HE_ENV_SER_COLOR)
#undef HE_ENV_SER_PLAIN
#undef HE_ENV_SER_COLOR
			// The four seasons' skies, spring first. Not in the field lists: those hold
			// single values, this is a table. The fade fields are runtime only.
			json seasons = json::array();
			for (const SeasonSky& s : e->seasonSky)
				seasons.push_back({ { "sunTilt", s.sunTilt }, { "daylight", s.daylight },
				                    { "lightColor", vec3ToJson(s.lightColor) }, { "skyTint", vec3ToJson(s.skyTint) },
				                    { "cloudOffset", s.cloudOffset } });
			env["seasonSky"] = std::move(seasons);
			comps["environment"] = std::move(env);
		}
		if (auto* w = registry.try_get<WeatherComponent>(entity))
		{
			comps["weather"] = {
				{ "currentKind",        static_cast<int>(w->currentKind) },
				{ "targetKind",         static_cast<int>(w->targetKind) },
				{ "intensity",          w->intensity },
				{ "puddleAmount",       w->puddleAmount },
				{ "puddleSize",         w->puddleSize },
				{ "snowCover",          w->snowCover },
				{ "thunder",            w->thunder },
				{ "transitionDuration", w->transitionDuration },
				{ "autoCycle",          w->autoCycle },
				{ "cycleSeconds",       w->cycleSeconds },
				{ "thunderSound",       uuidToJson(w->thunderSound) },
				{ "rainSound",          uuidToJson(w->rainSound) },
				{ "windSound",          uuidToJson(w->windSound) },
				{ "snowSound",          uuidToJson(w->snowSound) },
				{ "stormSound",         uuidToJson(w->stormSound) },
				{ "soundEnabled",       w->soundEnabled },
				{ "soundVolume",        w->soundVolume },
				{ "soundBus",           w->soundBus },
				{ "maxRainParticles",   w->maxRainParticles },
				{ "maxSnowParticles",   w->maxSnowParticles },
				{ "groundLevel",        w->groundLevel },
			};
		}
		if (auto* t = registry.try_get<TerrainComponent>(entity))
		{
			json tc = {
				{ "sizeX",      t->sizeX },
				{ "sizeZ",      t->sizeZ },
				{ "resolution", t->resolution },
				{ "heightScale",t->heightScale },
				{ "seed",       t->seed },
				{ "octaves",    t->octaves },
				{ "frequency",  t->frequency },
				{ "lacunarity", t->lacunarity },
				{ "gain",       t->gain },
				{ "uvTiling",   t->uvTiling },
				// Authored LOD aggressiveness — was editable but never persisted,
				// so it silently reverted to 1 on every reload.
				{ "lodDistanceScale", t->lodDistanceScale },
			};
			// The heightmap source the landscape was imported from (Details /
			// Landscape "Heightmap" slot). Only written when set, so a scene
			// that never used one does not grow a null key.
			if (t->heightmapTexture != HE::UUID{})
				tc["heightmapTexture"] = uuidToJson(t->heightmapTexture);
			// Tessellation / displacement: written as a group, and only once
			// any of it is used, so a scene without it saves exactly as before.
			if (t->tessellationFactor != 1 || t->displacementStrength != 0.0f ||
			    t->displacementTexture != HE::UUID{} || t->tessellationDistance != 50.0f ||
			    t->displacementTiling != 0.0f)
			{
				tc["tessellationFactor"]   = t->tessellationFactor;
				tc["tessellationDistance"] = t->tessellationDistance;
				tc["displacementStrength"] = t->displacementStrength;
				tc["displacementTiling"]   = t->displacementTiling;
				if (t->displacementTexture != HE::UUID{})
					tc["displacementTexture"] = uuidToJson(t->displacementTexture);
			}
			// Painted layer weights (RGBA8). Same base64 treatment as the
			// heights: a JSON array of N bytes dominates the undo snapshot.
			if (!t->layerWeights.empty())
			{
				tc["weightRes"]     = t->weightRes;
				tc["layerWeightsB64"] = base64Encode(t->layerWeights.data(),
				                                     t->layerWeights.size());
				// Layers 4..7 under their own key, so layerWeightsB64 keeps
				// its weightRes² × 4 meaning and older builds still read the
				// first four layers of a scene written by this one.
				if (t->layerWeights2.size() == t->layerWeights.size())
				{
					tc["layerWeights2B64"] = base64Encode(t->layerWeights2.data(),
					                                      t->layerWeights2.size());
					// Layers 8..11 the same way, only beside a second page and only
					// once there is one: a scene with no third page is written exactly
					// as before there were twelve layers, and an older build reads
					// the first eight layers of one that has it.
					if (t->layerWeights3.size() == t->layerWeights.size())
						tc["layerWeights3B64"] = base64Encode(t->layerWeights3.data(),
						                                      t->layerWeights3.size());
				}
			}
			// Mixed texture groups (Thema 233): layers 8..11 are the four groups' shares.
			// Written only when on, so a one-group terrain (every scene before this field)
			// saves byte for byte as before. The first build kept two shares in layers 6/7
			// under "mixGroups"; that was never rendered and is not read any more.
			if (t->groupMix) { tc["groupMix"] = true; tc["baseGroup"] = t->baseGroup; }
			if (!t->sculptHeights.empty())
			{
				// As a base64 blob, NOT a JSON array of N floats — the array form
				// builds N json nodes and dominated the undo snapshot cost.
				tc["sculptHeightsB64"] = base64Encode(
					reinterpret_cast<const uint8_t*>(t->sculptHeights.data()),
					t->sculptHeights.size() * sizeof(float));
			}
			// Water (WaterField.h). Written once there is anything to save, so a
			// landscape without water saves byte for byte as before. The cells go
			// out run-length encoded: a dry grid with one lake is a few hundred
			// bytes where the raw rasters would be a few hundred KB per snapshot.
			if (!t->water.pristine())
			{
				const HE::water::Field& w = t->water;
				tc["waterRes"]    = w.res;
				tc["waterNextId"] = w.nextBodyId;
				json bodies = json::array();
				for (const HE::water::Body& b : w.bodies)
				{
					json bj = { { "id", b.id }, { "level", b.level } };
					if (b.fromSpline()) bj["sourceSpline"] = uuidToJson(b.sourceSpline);
					// The outline the lake was last laid from, as raw float pairs
					// (x, z): the baseline the brush share is measured against when
					// the lake is reshaped. Same encoding as sculptHeights.
					if (b.fromSpline() && !b.polygon.empty())
						bj["polygonB64"] = base64Encode(reinterpret_cast<const uint8_t*>(b.polygon.data()),
						                                b.polygon.size() * sizeof(glm::vec2));
					// The lake's own bed (Thema 188 Schritt 2): it digs, with what, and
					// the ground its digs moved, so the bed keeps following the outline
					// after an undo, a reload or the end of Play. Only for a lake that
					// digs: every other body saves byte for byte as before.
					if (b.fromSpline() && b.digsBed)
					{
						json lj = { { "depth", b.dugDepth }, { "bank", b.dugBank } };
						const HE::water::GroundPatch& gp = b.groundPatch;
						if (!gp.empty())
						{
							lj["res"] = gp.res;
							lj["rect"] = { gp.x0, gp.z0, gp.w, gp.h };
							lj["deltaB64"] = base64Encode(reinterpret_cast<const uint8_t*>(gp.delta.data()),
							                              gp.delta.size() * sizeof(float));
						}
						bj["lakeBed"] = std::move(lj);
					}
					// What the water does to a body in it (Thema 179): only the settings
					// that are not the default, and nothing at all while none is, so a
					// body of water from before them saves byte for byte as it did.
					if (b.physics != HE::water::BodyPhysics{})
					{
						const HE::water::BodyPhysics d;
						json pj = json::object();
						if (b.physics.enabled     != d.enabled)     pj["enabled"]     = b.physics.enabled;
						if (b.physics.density     != d.density)     pj["density"]     = b.physics.density;
						if (b.physics.linearDrag  != d.linearDrag)  pj["linearDrag"]  = b.physics.linearDrag;
						if (b.physics.angularDrag != d.angularDrag) pj["angularDrag"] = b.physics.angularDrag;
						if (b.physics.flow        != d.flow)        pj["flow"]        = { b.physics.flow.x, b.physics.flow.y };
						if (b.physics.splash      != d.splash)      pj["splash"]      = b.physics.splash;
						bj["physics"] = std::move(pj);
					}
					// Whether the brush derives physics.flow from the ground (Thema 232):
					// written only when on, so a body that never asked saves as before.
					if (b.flowAuto) bj["flowAuto"] = true;
					// A stream (Thema 232): the surface follows the ground by streamDepth metres.
					if (b.stream) { bj["stream"] = true; bj["streamDepth"] = b.streamDepth; }
					// What this body looks like from below its surface (Thema 185 Schritt
					// 2): same "only the non-default settings" rule as physics above.
					if (b.underwaterFog != HE::water::UnderwaterFogParams{})
					{
						const HE::water::UnderwaterFogParams d;
						json fj = json::object();
						if (b.underwaterFog.shallowColor != d.shallowColor)
							fj["shallowColor"] = { b.underwaterFog.shallowColor.x, b.underwaterFog.shallowColor.y,
							                       b.underwaterFog.shallowColor.z };
						if (b.underwaterFog.deepColor != d.deepColor)
							fj["deepColor"] = { b.underwaterFog.deepColor.x, b.underwaterFog.deepColor.y,
							                    b.underwaterFog.deepColor.z };
						if (b.underwaterFog.density != d.density) fj["density"] = b.underwaterFog.density;
						if (b.underwaterFog.falloff != d.falloff) fj["falloff"] = b.underwaterFog.falloff;
						bj["underwaterFog"] = std::move(fj);
					}
					// The refracted-light net from below (Thema 185 Schritt 3): same rule.
					if (b.underwaterCaustics != HE::water::UnderwaterCausticsParams{})
					{
						const HE::water::UnderwaterCausticsParams d;
						json cj = json::object();
						if (b.underwaterCaustics.intensity != d.intensity) cj["intensity"] = b.underwaterCaustics.intensity;
						if (b.underwaterCaustics.scale     != d.scale)     cj["scale"]     = b.underwaterCaustics.scale;
						if (b.underwaterCaustics.speed     != d.speed)     cj["speed"]     = b.underwaterCaustics.speed;
						if (b.underwaterCaustics.depth     != d.depth)     cj["depth"]     = b.underwaterCaustics.depth;
						bj["underwaterCaustics"] = std::move(cj);
					}
					// How the tessellated surface behaves: only when it differs from the defaults.
					if (b.tessellation != HE::water::TessellationParams{})
					{
						const HE::water::TessellationParams d;
						json tj = json::object();
						if (b.tessellation.height     != d.height)     tj["height"]     = b.tessellation.height;
						if (b.tessellation.shoreWidth != d.shoreWidth) tj["shoreWidth"] = b.tessellation.shoreWidth;
						bj["tessellation"] = std::move(tj);
					}
					// The brush's bed (Thema 206 Schritt 9): only for a body it dug.
					if (b.brushBed != HE::water::BrushBedParams{} || !b.brushPatch.empty())
					{
						json dj = { { "enabled", b.brushBed.enabled }, { "maxDepth", b.brushBed.maxDepth },
						            { "slope", b.brushBed.slope }, { "roughness", b.brushBed.roughness } };
						const HE::water::GroundPatch& bp = b.brushPatch;
						if (!bp.empty())
						{
							dj["res"] = bp.res;
							dj["rect"] = { bp.x0, bp.z0, bp.w, bp.h };
							dj["deltaB64"] = base64Encode(reinterpret_cast<const uint8_t*>(bp.delta.data()),
							                              bp.delta.size() * sizeof(float));
						}
						bj["brushBed"] = std::move(dj);
					}
					bodies.push_back(std::move(bj));
				}
				tc["waterBodies"] = std::move(bodies);
				// The shore clipping settings, only when they are not the default
				// (a scene with water from before them reads back as clipped).
				if (!w.clipToGround) tc["waterClip"] = false;
				if (w.tessellation) tc["waterTess"] = true;
				if (w.shoreOvershoot != HE::water::kDefaultShoreOvershoot) tc["waterShoreOvershoot"] = w.shoreOvershoot;
				// Written even at their defaults: they are the references the packer and the preload follow.
				tc["waterMaterial"]    = uuidToJson(w.material);
				tc["waterFallCurtain"] = uuidToJson(w.fallCurtain);
				tc["waterFallDrops"]   = uuidToJson(w.fallDrops);
				tc["waterFallMist"]    = uuidToJson(w.fallMist);
				const std::vector<uint8_t> cells = HE::water::encodeCells(w);
				if (!cells.empty())
					tc["waterCellsB64"] = base64Encode(cells.data(), cells.size());
			}
			comps["terrain"] = std::move(tc);
		}
		if (auto* a = registry.try_get<AudioSourceComponent>(entity))
		{
			comps["audiosource"] = {
				{ "asset",        uuidToJson(a->assetId) },
				{ "busName",      a->busName },
				{ "volume",       a->volume },
				{ "pitch",        a->pitch },
				{ "range",        a->range },
				{ "innerRange",   a->innerRange },
				{ "rolloffFactor",a->rolloffFactor },
				{ "attenuation",  audioAttenuationName(a->attenuation) },
				{ "loop",         a->loop },
				{ "playOnStart",  a->playOnStart },
				{ "spatial",      a->spatial },
			};
		}
		if (auto* l = registry.try_get<AudioListenerComponent>(entity))
		{
			comps["audiolistener"] = {
				{ "masterVolume", l->masterVolume },
			};
		}
		if (auto* ps = registry.try_get<ParticleSystemComponent>(entity))
		{
			comps["particlesystem"] = {
				{ "particleAsset",       uuidToJson(ps->particleAssetId) },
				{ "visible",             ps->visible },
				{ "playing",             ps->playing },
				{ "destroyWhenFinished", ps->destroyWhenFinished },
				{ "followRotation",      ps->followRotation },
			};
		}
		if (auto* sk = registry.try_get<SkeletalMeshComponent>(entity))
		{
			comps["skeletalmesh"] = {
				{ "mesh",           uuidToJson(sk->meshAssetId) },
				{ "visible",        sk->visible },
				{ "castsShadow",    sk->castsShadow },
				{ "receivesShadow", sk->receivesShadow },
			};
		}
		if (auto* an = registry.try_get<AnimatorComponent>(entity))
		{
			comps["animator"] = {
				{ "clip",          uuidToJson(an->clipAssetId) },
				{ "playbackTime",  an->playbackTime },
				{ "playbackSpeed", an->playbackSpeed },
				{ "looping",       an->looping },
				{ "playing",       an->playing },
			};
		}
		if (auto* ab = registry.try_get<AnimatorBlendComponent>(entity))
		{
			comps["animatorblend"] = {
				{ "clipA",         uuidToJson(ab->clipAId) },
				{ "clipB",         uuidToJson(ab->clipBId) },
				{ "blendAlpha",    ab->blendAlpha },
				{ "playbackTime",  ab->playbackTime },
				{ "playbackSpeed", ab->playbackSpeed },
				{ "looping",       ab->looping },
				{ "playing",       ab->playing },
			};
		}
		if (auto* al = registry.try_get<AnimationLayerComponent>(entity))
		{
			json layers = json::array();
			for (const auto& l : al->layers)
			{
				// notifiesPrimed and the mask resolution cache are deliberately
				// absent: the first is a per-playhead flag that has to start
				// fresh on the next tick, the second is derived from the mask
				// asset and the skeleton and would go stale the moment either
				// changed under a saved scene.
				layers.push_back({
					{ "name",              l.name },
					{ "source",            static_cast<int>(l.source) },
					{ "mode",              static_cast<int>(l.mode) },
					{ "clip",              uuidToJson(l.clipId) },
					{ "blendSpace",        uuidToJson(l.blendSpaceId) },
					{ "mask",              uuidToJson(l.maskId) },
					{ "weight",            l.weight },
					{ "additiveRefClip",   uuidToJson(l.additiveRefClipId) },
					{ "additiveRefTime",   l.additiveRefTime },
					{ "playbackTime",      l.playbackTime },
					{ "playbackSpeed",     l.playbackSpeed },
					{ "looping",           l.looping },
					{ "playing",           l.playing },
				});
			}
			comps["animationlayers"] = { { "layers", std::move(layers) } };
		}
		if (auto* rm = registry.try_get<RootMotionComponent>(entity))
		{
			// Runtime fields (appliedThisFrame, wroteVelocity, lastDelta) are
			// deliberately absent: they are one frame old by definition and are
			// re-established on the next tick.
			comps["rootmotion"] = {
				{ "mode",            static_cast<int>(rm->mode) },
				{ "rootJoint",       rm->options.rootJointName },
				{ "translationXZ",   rm->options.extractTranslationXZ },
				{ "translationY",    rm->options.extractTranslationY },
				{ "yaw",             rm->options.extractYaw },
				{ "lock",            static_cast<int>(rm->options.lock) },
			};
		}
		if (auto* ik = registry.try_get<IkComponent>(entity))
		{
			// Runtime fields are deliberately absent, and it is a longer list than
			// usual: the smoothed offsets and angles describe a ground that was
			// under the character in one frame of one session, the primed flags
			// have to start false so the first frame after a load SNAPS rather
			// than easing in from zero, and the resolved joint indices are
			// derived from a skeleton that can be re-imported under a saved scene.
			json feet = json::array();
			for (const auto& f : ik->feet)
			{
				feet.push_back({
					{ "foot",             f.footJoint },
					{ "knee",             f.kneeJoint },
					{ "hip",              f.hipJoint },
					{ "weight",           f.weight },
					{ "traceUp",          f.traceUp },
					{ "traceDown",        f.traceDown },
					{ "footHeightOffset", f.footHeightOffset },
					{ "alignToNormal",    f.alignToNormal },
					{ "maxPitch",         f.maxPitchDegrees },
					{ "maxRoll",          f.maxRollDegrees },
					{ "interpSpeed",      f.interpSpeed },
				});
			}
			const auto& la = ik->lookAt;
			comps["ik"] = {
				{ "feet",         std::move(feet) },
				{ "adjustPelvis", ik->adjustPelvis },
				{ "pelvisJoint",  ik->pelvisJoint },
				{ "lookAt", {
					{ "enabled",      la.enabled },
					{ "chain",        la.chain },
					{ "chainWeights", la.chainWeights },
					{ "targetEntity", uuidToJson(la.targetEntityId) },
					{ "targetWorld",  { la.targetWorld.x, la.targetWorld.y, la.targetWorld.z } },
					{ "forwardLocal", { la.forwardLocal.x, la.forwardLocal.y, la.forwardLocal.z } },
					{ "weight",       la.weight },
					{ "maxYaw",       la.maxYawDegrees },
					{ "maxPitch",     la.maxPitchDegrees },
					{ "interpSpeed",  la.interpSpeed },
				} },
			};
		}
		if (auto* pa = registry.try_get<PropertyAnimatorComponent>(entity))
		{
			comps["propertyanimator"] = {
				{ "clip",          uuidToJson(pa->clipId) },
				{ "playbackTime",  pa->playbackTime },
				{ "playbackSpeed", pa->playbackSpeed },
				{ "looping",       pa->looping },
				{ "playing",       pa->playing },
			};
		}
		// The authored half only. The playhead, the bindings and the sounds are
		// session state, and a scene that saved them would start its cutscene
		// half-way through on the next load.
		if (auto* sp = registry.try_get<SequencePlayerComponent>(entity))
		{
			comps["sequenceplayer"] = {
				{ "sequence", uuidToJson(sp->sequenceId) },
				{ "autoplay", sp->autoplay },
				{ "loop",     sp->loop },
				{ "playRate", sp->playRate },
				{ "blendOut", sp->blendOutSeconds },
				// The curve as its index — the same numbers camera.blendTo and
				// the sequence asset's cuts use.
				{ "blendOutCurve",   static_cast<int>(sp->blendOutCurve) },
				{ "lockPlayerInput", sp->lockPlayerInput },
			};
		}
		if (auto* nm = registry.try_get<NavMeshComponent>(entity))
		{
			json cfg = json::object();
#define HE_NAVCFG_SER(m) cfg[#m] = nm->config.m;
			HE_NAVCFG_FIELDS(HE_NAVCFG_SER)
#undef HE_NAVCFG_SER
			json nmJson;
			nmJson["config"] = std::move(cfg);
			// Baked navMesh/navQuery are runtime-only (re-baked on load, see
			// applyComponents) — only the source geometry needs to survive the
			// round-trip, as base64 blobs like terrain's sculptHeights (a JSON
			// array of thousands of floats/ints would otherwise dominate the file).
			if (!nm->geometry.verts.empty())
				nmJson["geometry"]["vertsB64"] = base64Encode(
					reinterpret_cast<const uint8_t*>(nm->geometry.verts.data()),
					nm->geometry.verts.size() * sizeof(float));
			if (!nm->geometry.tris.empty())
				nmJson["geometry"]["trisB64"] = base64Encode(
					reinterpret_cast<const uint8_t*>(nm->geometry.tris.data()),
					nm->geometry.tris.size() * sizeof(int));
			comps["navmesh"] = std::move(nmJson);
		}
		if (auto* na = registry.try_get<NavAgentComponent>(entity))
		{
			// Authored fields only. path/pathIdx/hasPath/moving are runtime state
			// and are rebuilt every session — writing `moving` out would freeze
			// whatever the agent happened to be doing when the scene was saved
			// into the scene file. `autoStart` is the authored half of it, and
			// the reason an agent moves at all in a packaged game: the "Go"
			// button that used to be the only writer of `moving` is an editor
			// control and does not exist there.
			comps["navagent"] = {
				{ "targetPos",    vec3ToJson(na->targetPos) },
				{ "speed",        na->speed },
				{ "stoppingDist", na->stoppingDist },
				{ "autoStart",    na->autoStart },
			};
		}
		if (auto* sm = registry.try_get<AnimatorStateMachineComponent>(entity))
		{
			// The graph itself (states/transitions/default params) lives in the
			// referenced AnimatorStateMachineAsset — only per-entity runtime state
			// is written here (two entities sharing one asset can be in different
			// states with different live param values), same shape as
			// ParticleSystemComponent's {particleAsset, visible, playing}.
			json params = json::object();
			for (const auto& [k, v] : sm->params) params[k] = v;
			comps["animstatemachine"] = {
				{ "stateMachineAsset", uuidToJson(sm->stateMachineAssetId) },
				{ "currentStateName",  sm->currentStateName },
				{ "params",            std::move(params) },
			};
		}
		// Levels mirrored from the mesh asset's own (LODSystem::bindAssetLevels) are not
		// the scene's: they come back from the asset on load, and follow it when it changes.
		if (auto* lod = registry.try_get<LODComponent>(entity); lod && !lod->fromAsset)
		{
			json levels = json::array();
			for (const auto& lvl : lod->levels)
			{
				levels.push_back({ { "meshId", uuidToJson(lvl.meshId) },
				                   { "maxDistance", lvl.maxDistance } });
				if (!(lvl.shadowMeshId == HE::UUID{})) levels.back()["shadowMeshId"] = uuidToJson(lvl.shadowMeshId);
			}
			comps["lod"] = { { "levels", std::move(levels) } };
		}
		if (auto* fol = registry.try_get<FoliageComponent>(entity))
		{
			json fj;
			if (fol->layers.size() == 1)
			{
				fj = foliageLayerToJson(fol->layers[0], "layerVisible");
			}
			else
			{
				json arr = json::array();
				for (const FoliageLayer& l : fol->layers)
					arr.push_back(foliageLayerToJson(l, "visible"));
				fj["layers"] = std::move(arr);
			}
			fj["visible"] = fol->visible;
			if (fol->nextMaskId > 1) fj["nextMaskId"] = fol->nextMaskId;
			comps["foliage"] = std::move(fj);
		}
		if (auto* c = registry.try_get<UICanvasComponent>(entity))
		{
			comps["uicanvas"] = {
				{ "width",      c->width },
				{ "height",     c->height },
				{ "renderMode", static_cast<int>(c->renderMode) },
				{ "active",     c->active },
			};
			// Like uitext.font below: only when set, so an untouched scene saves as it was.
			if (c->scaleMode != HE::UICanvasScaleMode::Stretch)
				comps["uicanvas"]["scaleMode"] = static_cast<int>(c->scaleMode);
		}
		if (auto* e2 = registry.try_get<UIElementComponent>(entity))
		{
			comps["uielement"] = {
				{ "position", vec2ToJson(e2->position) },
				{ "size",     vec2ToJson(e2->size) },
				{ "pivot",    vec2ToJson(e2->pivot) },
				{ "rotation", e2->rotation },
				{ "anchor",   static_cast<int>(e2->anchor) },
				{ "layer",    e2->layer },
				{ "active",   e2->active },
			};
		}
		if (auto* t2 = registry.try_get<UITextComponent>(entity))
		{
			comps["uitext"] = {
				{ "text",     t2->text },
				{ "fontSize", t2->fontSize },
				{ "color",    vec4ToJson(t2->color) },
			};
			// Same key as UIElement in UIWidgetTree.cpp. Empty = default UI font,
			// so older readers and scenes without the key stay identical. The baked
			// fontAtlasKey is transient and re-resolved at extract.
			if (!t2->font.empty()) comps["uitext"]["font"] = t2->font;
			const UITextComponent d;
			if (t2->alignH       != d.alignH)       comps["uitext"]["alignH"]       = t2->alignH;
			if (t2->alignV       != d.alignV)       comps["uitext"]["alignV"]       = t2->alignV;
			if (t2->wrap         != d.wrap)         comps["uitext"]["wrap"]         = t2->wrap;
			if (t2->shrinkToFit  != d.shrinkToFit)  comps["uitext"]["shrinkToFit"]  = t2->shrinkToFit;
			if (t2->shadow       != d.shadow)       comps["uitext"]["shadow"]       = t2->shadow;
			if (t2->shadowOffset != d.shadowOffset) comps["uitext"]["shadowOffset"] = vec2ToJson(t2->shadowOffset);
			if (t2->shadowColor  != d.shadowColor)  comps["uitext"]["shadowColor"]  = vec4ToJson(t2->shadowColor);
			if (t2->outlineWidth != d.outlineWidth) comps["uitext"]["outlineWidth"] = t2->outlineWidth;
			if (t2->outlineColor != d.outlineColor) comps["uitext"]["outlineColor"] = vec4ToJson(t2->outlineColor);
		}
		if (auto* img = registry.try_get<UIImageComponent>(entity))
		{
			comps["uiimage"] = {
				{ "material", uuidToJson(img->materialAssetId) },
				{ "tint",     vec4ToJson(img->tint) },
			};
			const UIImageComponent d;
			if (img->textureAssetId != d.textureAssetId) comps["uiimage"]["texture"]   = uuidToJson(img->textureAssetId);
			if (img->uvMin          != d.uvMin)          comps["uiimage"]["uvMin"]     = vec2ToJson(img->uvMin);
			if (img->uvMax          != d.uvMax)          comps["uiimage"]["uvMax"]     = vec2ToJson(img->uvMax);
			if (img->slice          != d.slice)          comps["uiimage"]["slice"]     = vec4ToJson(img->slice);
			if (img->pixelated      != d.pixelated)      comps["uiimage"]["pixelated"] = img->pixelated;
		}
		if (auto* btn = registry.try_get<UIButtonComponent>(entity))
		{
			comps["uibutton"] = {
				{ "normalColor",   vec4ToJson(btn->normalColor) },
				{ "hoveredColor",  vec4ToJson(btn->hoveredColor) },
				{ "pressedColor",  vec4ToJson(btn->pressedColor) },
				{ "onClickFunction", btn->onClickFunction },
			};
		}
		if (auto* ww = registry.try_get<WorldWidgetComponent>(entity))
		{
			// The live instance and its plate are runtime: nothing of them is a scene.
			comps["worldwidget"] = {
				{ "widget",      ww->widgetAsset },
				{ "offset",      vec3ToJson(ww->offset) },
				{ "pixelsPerMetre", ww->pixelsPerMetre },
				{ "faceCamera",  ww->faceCamera },
				{ "lit",         ww->lit },
				{ "maxDistance", ww->maxDistance },
				{ "visible",     ww->visible },
			};
		}
		// The "Active" switch, off. An empty object rather than a flag on the
		// entity record (where the Outliner's lock sits): being switched off is
		// gameplay state — off in the editor is off in the packaged game — so it
		// belongs to what prefabs diff and the clipboard carries. Written only
		// when set; see InactiveComponent.h.
		if (registry.all_of<InactiveComponent>(entity))
			comps["inactive"] = json::object();
		// The entity's tags (World.Entity.hasTag), sorted; absent in every scene
		// saved before tags existed, which loads as "no tags".
		if (const auto* tg = registry.try_get<TagComponent>(entity); tg && !tg->tags.empty())
			comps["tags"] = tg->tags;
		// Static/Movable, only when the author decided; no component means "derived
		// by CookAnalysis", which is what every older scene loads as.
		if (const auto* mob = registry.try_get<MobilityComponent>(entity))
			comps["mobility"] = mob->mode == MobilityComponent::Mode::Static ? "static" : "movable";
		return comps;
	}

	bool isEngineGenerated(entt::registry& registry, Entity e);

	// ── Scene → JSON ─────────────────────────────────────────────────────────
	json buildSceneJson(HorizonWorld& world)
	{
		auto& registry = world.registry();

		json scene;
		scene["version"] = "1.1";

		json entities = json::array();
		auto view = registry.view<NameComponent>();
		for (auto entity : view)
		{
			// The built-in environment sun/moon lights and what a landscape generates
			// for itself (terrain chunks, water surfaces) are never serialised — all
			// are recreated on load (ensureEnvironmentLights; the landscape's own
			// runtime), so the scene file stays clean.
			if (isEngineGenerated(registry, entity))
				continue;

			json eJson;
			// Identity is the entity's UUID, not its entt handle, and the hierarchy
			// links reference UUIDs too. Writing the handle would make the file
			// merge-hostile: handles are dense allocator indices, so two people who
			// each add an entity on their own branch both get the same number, the
			// added JSON blocks do not overlap textually, and git merges them into
			// one file with two entities claiming one identity — silently
			// re-parenting anything that referenced it. See EntityIdComponent.h.
			eJson["uuid"] = uuidToJson(entityUuid(registry, entity));
			eJson["name"] = registry.get<NameComponent>(entity).name;
			// The Outliner's lock, beside the name and NOT in the components
			// block: that block is what the prefab machinery diffs, and a lock
			// is where the user parked the mouse, not a change to the prefab.
			// Written only when set, so an unlocked scene is byte-for-byte what
			// it was. See EditorLockComponent.h.
			if (registry.all_of<EditorLockComponent>(entity))
				eJson["locked"] = true;

			if (auto* hier = registry.try_get<HierarchyComponent>(entity))
			{
				// JSON null for "no parent" — that is how the loader finds the root,
				// and it is unambiguous in a way a sentinel number is not.
				eJson["parent"] = (hier->parent == entt::null)
					? json(nullptr)
					: uuidToJson(entityUuid(registry, hier->parent));
				json children = json::array();
				for (auto child : hier->children)
					if (!registry.all_of<EnvironmentLightComponent>(child) &&    // omit built-ins
					    !HE::isTerrainGenerated(registry, child))                // + chunks, water
						children.push_back(uuidToJson(entityUuid(registry, child)));
				eJson["children"] = std::move(children);
			}

			json comps = serializeComponents(registry, entity);
			if (!comps.is_null())
				eJson["components"] = std::move(comps);

			entities.push_back(std::move(eJson));
		}
		scene["entities"] = std::move(entities);

		// Level script (HorizonCode graph, one per scene). Stored as a nested
		// object so the scene file stays readable; omitted when empty.
		const std::string ls = world.levelScriptJson();
		if (!ls.empty())
			scene["levelScript"] = json::parse(ls, nullptr, /*allow_exceptions=*/false);
		// Cell manifest of a split scene (HE::CellStreamer), verbatim.
		if (const std::string& cells = world.cellManifestJson(); !cells.empty())
			scene["cells"] = json::parse(cells, nullptr, /*allow_exceptions=*/false);
		// And the head of a scene that is itself a streaming cell, for the same
		// reason: the export loads every project scene into a world and saves it
		// again, and what the world does not carry does not reach the pak.
		if (const std::string& head = world.cellHeadJson(); !head.empty())
			scene["streaming"] = json::parse(head, nullptr, /*allow_exceptions=*/false);

		return scene;
	}

	// ── JSON → components of one entity ──────────────────────────────────────
	// Every component key applyComponents below knows how to restore. A scene
	// carrying anything else is silently losing data — usually a component that
	// was added to the save path but not the load path, or a scene written by a
	// newer build. Reported once per unknown key rather than per entity.
	void warnUnknownComponents(const json& comps)
	{
		if (!comps.is_object()) return;
		static std::mutex                   s_mutex;
		static std::unordered_set<std::string> s_reported;
		for (auto it = comps.begin(); it != comps.end(); ++it)
		{
			if (SceneSerializer::isKnownComponentKey(it.key())) continue;
			std::lock_guard<std::mutex> lk(s_mutex);
			if (!s_reported.insert(it.key()).second) continue;
			HE_LOG_WARN(Serialize, "Scene contains unknown component '%s' — it is being "
			                       "dropped on load (scene written by a newer build, or a "
			                       "save/load mismatch)", it.key().c_str());
		}
	}

	// The same courtesy for the collider shape, which is a raw uint8 in the file.
	// The APPEND-ONLY rule in Types/Enums.h protects the BACKWARDS direction (an
	// old scene keeps meaning what it meant); it says nothing about the forwards
	// one, which is the direction that bites here. An old build reading a scene
	// that uses a shape added later (3..5, the runtime-shapes work) cast the value
	// straight through, so every one of them landed as
	// Box == 0: the imported house collided as a crate again, with nothing in the
	// log to point at. Box is still the only answer — there is no other shape to
	// fall back to — but it is now said out loud, and it matches what physics does
	// with a shape it does not know (buildColliderShape's default branch logs and
	// builds a box). Reported once per unknown value, not once per entity.
	ColliderShape jsonToColliderShape(uint8_t raw, ColliderShape fallback)
	{
		// The retired value counts as known: rewriting it would change the file on save.
		if (raw <= static_cast<uint8_t>(ColliderShape::RetiredHeightField))
			return static_cast<ColliderShape>(raw);

		static std::mutex                s_mutex;
		static std::unordered_set<uint8_t> s_reported;
		{
			std::lock_guard<std::mutex> lk(s_mutex);
			if (!s_reported.insert(raw).second) return fallback;
		}
		HE_LOG_WARN(Serialize, "Scene contains unknown collider shape %u — loading it as a Box "
		                       "(scene written by a newer build; SAVING IT BACK MAKES THAT "
		                       "PERMANENT)", static_cast<unsigned>(raw));
		return fallback;
	}

	void applyComponents(entt::registry& registry, Entity entity, const json& comps)
	{
		warnUnknownComponents(comps);
		if (comps.contains("transform"))
		{
			const json& c = comps["transform"];
			TransformComponent t;
			t.position = jsonToVec3(c.value("position", json()), t.position);
			t.rotation = jsonToVec3(c.value("rotation", json()), t.rotation);
			t.scale    = jsonToVec3(c.value("scale",    json()), t.scale);
			registry.emplace_or_replace<TransformComponent>(entity, t);
		}
		if (comps.contains("transform2d"))
		{
			const json& c = comps["transform2d"];
			Transform2DComponent t;
			t.position = jsonToVec2(c.value("position", json()), t.position);
			t.rotation = c.value("rotation", t.rotation);
			t.scale    = jsonToVec2(c.value("scale", json()), t.scale);
			registry.emplace_or_replace<Transform2DComponent>(entity, t);
		}
		if (comps.contains("mesh"))
		{
			const json& c = comps["mesh"];
			MeshComponent m;
			m.meshAssetId    = jsonToUuid(c.value("asset", json()));
			m.lodBias        = c.value("lodBias", m.lodBias);
			m.visible        = c.value("visible", m.visible);
			m.castsShadow    = c.value("castsShadow", m.castsShadow);
			m.receivesShadow = c.value("receivesShadow", m.receivesShadow);
			registry.emplace_or_replace<MeshComponent>(entity, m);
		}
		if (comps.contains("material"))
		{
			MaterialComponent m;
			m.materialAssetId = jsonToMaterialUuid(comps["material"].value("asset", json()));
			if (auto it = comps["material"].find("paramOverrides");
			    it != comps["material"].end() && it->is_array())
				for (const auto& jo : *it)
				{
					MaterialParamOverride ov;
					ov.name = jo.value("name", std::string());
					if (auto v = jo.find("value"); v != jo.end() && v->is_array())
						for (size_t k = 0; k < 4 && k < v->size(); ++k) ov.value[k] = (*v)[k].get<float>();
					if (!ov.name.empty()) m.paramOverrides.push_back(std::move(ov));
				}
			if (auto it = comps["material"].find("slotOverrides");
			    it != comps["material"].end() && it->is_array())
				for (const auto& js : *it)
					m.slotOverrides.push_back(jsonToMaterialUuid(js));
			registry.emplace_or_replace<MaterialComponent>(entity, m);
		}
		if (comps.contains("camera"))
		{
			const json& c = comps["camera"];
			CameraComponent cam;
			cam.fovDegrees   = c.value("fovDegrees",   cam.fovDegrees);
			cam.nearPlane    = c.value("nearPlane",    cam.nearPlane);
			cam.farPlane     = c.value("farPlane",     cam.farPlane);
			cam.isMain       = c.value("isMain",       cam.isMain);
			cam.orthographic = c.value("orthographic", cam.orthographic);
			registry.emplace_or_replace<CameraComponent>(entity, cam);
		}
		if (comps.contains("movement"))
		{
			const json& c = comps["movement"];
			MovementComponent mv;
			mv.maxSpeed         = c.value("maxSpeed",         mv.maxSpeed);
			mv.turnRate         = c.value("turnRate",         mv.turnRate);
			mv.orientToMovement = c.value("orientToMovement", mv.orientToMovement);
			// Absent in every scene saved before camera-relative movement
			// existed, and World is what those scenes meant.
			mv.moveSpace = static_cast<MovementComponent::Space>(
				c.value("moveSpace", static_cast<uint8_t>(mv.moveSpace)));
			registry.emplace_or_replace<MovementComponent>(entity, mv);
		}
		if (comps.contains("network"))
		{
			const json& c = comps["network"];
			NetworkComponent nc;
			// Absent in every scene saved before the switch existed. The default
			// is true, so those scenes keep replicating what they replicated.
			nc.replicates         = c.value("replicates",         nc.replicates);
			nc.relevanceRadius    = c.value("relevanceRadius",    nc.relevanceRadius);
			nc.replicateTransform = c.value("replicateTransform", nc.replicateTransform);
			// Absent in every scene saved before the anti-cheat fields existed;
			// 0 is "unchecked", which is what those scenes meant.
			nc.maxSpeed           = c.value("maxSpeed",           nc.maxSpeed);
			nc.maxVerticalSpeed   = c.value("maxVerticalSpeed",   nc.maxVerticalSpeed);
			registry.emplace_or_replace<NetworkComponent>(entity, nc);
		}
		if (comps.contains("cameraRig"))
		{
			const json& c = comps["cameraRig"];
			CameraRigComponent rig;
			rig.mode           = static_cast<CameraRigComponent::Mode>(
			                         c.value("mode", static_cast<uint8_t>(rig.mode)));
			rig.target         = jsonToUuid(c.value("target", json()));
			rig.pivotOffset    = jsonToVec3(c.value("pivotOffset", json()), rig.pivotOffset);
			rig.armOffset      = jsonToVec3(c.value("armOffset",   json()), rig.armOffset);
			rig.armLength      = c.value("armLength",      rig.armLength);
			rig.yaw            = c.value("yaw",            rig.yaw);
			rig.pitch          = c.value("pitch",          rig.pitch);
			rig.roll           = c.value("roll",           rig.roll);
			rig.sensitivity    = c.value("sensitivity",    rig.sensitivity);
			rig.stickSensitivity = c.value("stickSensitivity", rig.stickSensitivity);
			rig.stickInvertY     = c.value("stickInvertY",     rig.stickInvertY);
			rig.pitchMin       = c.value("pitchMin",       rig.pitchMin);
			rig.pitchMax       = c.value("pitchMax",       rig.pitchMax);
			rig.targetYaw      = static_cast<CameraRigComponent::TargetYaw>(
			                         c.value("targetYaw", static_cast<uint8_t>(rig.targetYaw)));
			rig.targetTurnRate = c.value("targetTurnRate", rig.targetTurnRate);
			rig.hideTargetMesh  = c.value("hideTargetMesh",  rig.hideTargetMesh);
			rig.collision       = c.value("collision",       rig.collision);
			rig.collisionRadius = c.value("collisionRadius", rig.collisionRadius);
			// Absent in every scene saved before lag existed, and the defaults
			// are what those scenes meant: lag off, so they load as the camera
			// their author saw.
			rig.lag.enabled       = c.value("lagEnabled",       rig.lag.enabled);
			rig.lag.positionSpeed = c.value("lagPositionSpeed", rig.lag.positionSpeed);
			rig.lag.rotationSpeed = c.value("lagRotationSpeed", rig.lag.rotationSpeed);
			rig.lag.maxDistance   = c.value("lagMaxDistance",   rig.lag.maxDistance);
			rig.lag.snapDistance  = c.value("lagSnapDistance",  rig.lag.snapDistance);
			registry.emplace_or_replace<CameraRigComponent>(entity, rig);
		}
		if (comps.contains("light"))
		{
			const json& c = comps["light"];
			LightComponent l;
			l.type         = static_cast<LightType>(c.value("type", static_cast<uint8_t>(l.type)));
			l.color        = jsonToVec3(c.value("color", json()), l.color);
			l.intensity    = c.value("intensity",    l.intensity);
			l.range        = c.value("range",        l.range);
			l.spotAngle    = c.value("spotAngle",    l.spotAngle);
			l.cullDistance = c.value("cullDistance", l.cullDistance);
			l.visible      = c.value("visible",      l.visible);
			l.castsShadow  = c.value("castsShadow",  l.castsShadow);
			registry.emplace_or_replace<LightComponent>(entity, l);
		}
		if (comps.contains("decal"))
		{
			const json& c = comps["decal"];
			DecalComponent d;
			if (auto col = c.find("color"); col != c.end() && col->is_array() && col->size() >= 4)
				d.color = glm::vec4((*col)[0].get<float>(), (*col)[1].get<float>(),
				                    (*col)[2].get<float>(), (*col)[3].get<float>());
			d.roughness = c.value("roughness", d.roughness);
			d.textureId = jsonToUuid(c.value("texture", json()));
			registry.emplace_or_replace<DecalComponent>(entity, d);
		}
		if (comps.contains("rope"))
		{
			const json& c = comps["rope"];
			RopeComponent rope;
			if (auto pts = c.find("points"); pts != c.end() && pts->is_array())
			{
				rope.controlPoints.clear();
				for (const json& p : *pts)
					rope.controlPoints.push_back(jsonToVec3(p, glm::vec3(0.0f)));
			}
			rope.visible          = c.value("visible",        rope.visible);
			rope.attachStart      = jsonToUuid(c.value("attachStart", json()));
			rope.attachEnd        = jsonToUuid(c.value("attachEnd",   json()));
			rope.sag              = c.value("sag",            rope.sag);
			rope.shape            = static_cast<RopeShape>(
			                            c.value("shape", static_cast<uint8_t>(rope.shape)));
			rope.radius           = c.value("radius",         rope.radius);
			rope.radialSegments   = c.value("radialSegments", rope.radialSegments);
			rope.samplesPerSpan   = c.value("samplesPerSpan", rope.samplesPerSpan);
			rope.uvTileLength     = c.value("uvTileLength",   rope.uvTileLength);
			rope.twoSidedGeometry = c.value("twoSided",       rope.twoSidedGeometry);
			rope.castsShadow      = c.value("castsShadow",    rope.castsShadow);
			rope.materialAssetId  = jsonToMaterialUuid(c.value("material", json()));
			registry.emplace_or_replace<RopeComponent>(entity, rope);
		}
		if (comps.contains("spline"))
		{
			const json& c = comps["spline"];
			SplineComponent spline;
			if (auto pts = c.find("points"); pts != c.end() && pts->is_array())
				for (const json& p : *pts)
					spline.controlPoints.push_back(jsonToVec3(p, glm::vec3(0.0f)));
			spline.closed = c.value("closed", spline.closed);
			registry.emplace_or_replace<SplineComponent>(entity, spline);
		}
		if (comps.contains("trail"))
		{
			const json& c = comps["trail"];
			TrailComponent tr;
			tr.visible           = c.value("visible",           tr.visible);
			tr.emitting          = c.value("emitting",          tr.emitting);
			tr.lifetime          = c.value("lifetime",          tr.lifetime);
			tr.minVertexDistance = c.value("minVertexDistance", tr.minVertexDistance);
			tr.maxPoints         = c.value("maxPoints",         tr.maxPoints);
			tr.startWidth        = c.value("startWidth",        tr.startWidth);
			tr.endWidth          = c.value("endWidth",          tr.endWidth);
			tr.alignment         = static_cast<TrailAlignment>(
			                           c.value("alignment", static_cast<uint8_t>(tr.alignment)));
			tr.materialAssetId   = jsonToMaterialUuid(c.value("material", json()));
			registry.emplace_or_replace<TrailComponent>(entity, tr);
		}
		if (comps.contains("waterObstacle"))
		{
			const json& c = comps["waterObstacle"];
			WaterObstacleComponent wo;
			// Clamped to what the inspector offers: a hand-edited scene cannot ask for a negative collar.
			wo.enabled = c.value("enabled", wo.enabled);
			wo.foam    = std::clamp(c.value("foam",   wo.foam),   0.0f, 4.0f);
			wo.margin  = std::clamp(c.value("margin", wo.margin), 0.0f, 10.0f);
			wo.wake    = std::clamp(c.value("wake",   wo.wake),   0.0f, 50.0f);
			if (c.contains("foamMaterial")) wo.foamMaterial = jsonToMaterialUuid(c["foamMaterial"]);
			registry.emplace_or_replace<WaterObstacleComponent>(entity, wo);
		}
		if (comps.contains("rigidbody"))
		{
			const json& c = comps["rigidbody"];
			RigidBodyComponent r;
			r.type        = static_cast<RigidBodyType>(c.value("type", static_cast<uint8_t>(r.type)));
			r.mass        = c.value("mass",        r.mass);
			r.friction    = c.value("friction",    r.friction);
			r.restitution = c.value("restitution", r.restitution);
			r.is2D        = c.value("is2D",        r.is2D);
			// Defaulted from the fresh component, so a scene written before
			// collision layers existed loads every body into Default (0) — which
			// is the channel it effectively had.
			r.collisionLayer = c.value("layer", r.collisionLayer);
			// Water (Thema 179). Absent in every scene written before it: the defaults
			// stand. A density that is not a number or is negative is "from the mass".
			if (c.contains("affectedByWater") && c["affectedByWater"].is_boolean())
				r.affectedByWater = c["affectedByWater"].get<bool>();
			if (c.contains("density") && c["density"].is_number())
			{
				r.density = c["density"].get<float>();
				if (!std::isfinite(r.density) || r.density < 0.0f) r.density = 0.0f;
			}
			registry.emplace_or_replace<RigidBodyComponent>(entity, r);
		}
		if (comps.contains("collider"))
		{
			const json& c = comps["collider"];
			ColliderComponent col;
			col.shape     = jsonToColliderShape(c.value("shape", static_cast<uint8_t>(col.shape)),
			                                    col.shape);
			col.radius    = c.value("radius",    col.radius);
			col.height    = c.value("height",    col.height);
			col.isTrigger = c.value("isTrigger", col.isTrigger);
			col.surface   = c.value("surface",   col.surface);
			if (c.contains("halfEx") && c["halfEx"].is_array() && c["halfEx"].size() == 3)
				col.halfExtents = { c["halfEx"][0], c["halfEx"][1], c["halfEx"][2] };
			registry.emplace_or_replace<ColliderComponent>(entity, col);
		}
		if (comps.contains("joint"))
		{
			const json& c = comps["joint"];
			JointComponent j;
			// An unknown type is loaded as Fixed rather than cast straight
			// through — the same lesson jsonToColliderShape learned, where a
			// value from a newer build silently became shape 0 and nothing said
			// so. Fixed is the type that needs no other field to make sense.
			const auto rawType = c.value("type", static_cast<uint8_t>(j.type));
			if (rawType <= static_cast<uint8_t>(JointType::Distance))
				j.type = static_cast<JointType>(rawType);
			else
				HE_LOG_WARN(Serialize, "Scene contains unknown joint type %u — loading it as "
				                       "Fixed (scene written by a newer build; SAVING IT BACK "
				                       "MAKES THAT PERMANENT)", static_cast<unsigned>(rawType));
			j.target   = jsonToUuid(c.value("target", json()));
			j.anchorA  = jsonToVec3(c.value("anchorA", json()), j.anchorA);
			j.anchorB  = jsonToVec3(c.value("anchorB", json()), j.anchorB);
			j.axis     = jsonToVec3(c.value("axis",    json()), j.axis);
			j.minLimit = c.value("minLimit", j.minLimit);
			j.maxLimit = c.value("maxLimit", j.maxLimit);
			// Absent in every scene written before the motor existed, and the
			// defaults are exactly what those scenes meant: no motor, never
			// breaks, and the two bodies do not collide.
			j.motorTarget      = c.value("motorTarget",      j.motorTarget);
			j.motorMaxForce    = c.value("motorMaxForce",    j.motorMaxForce);
			j.breakForce       = c.value("breakForce",       j.breakForce);
			j.collideConnected = c.value("collideConnected", j.collideConnected);
			registry.emplace_or_replace<JointComponent>(entity, j);
		}
		if (comps.contains("characterController"))
		{
			const json& c = comps["characterController"];
			CharacterControllerComponent cc;
			cc.slopeLimit = c.value("slopeLimit", cc.slopeLimit);
			cc.stepHeight = c.value("stepHeight", cc.stepHeight);
			cc.skinWidth  = c.value("skinWidth",  cc.skinWidth);
			cc.mass       = c.value("mass",       cc.mass);
			cc.gravity    = c.value("gravity",    cc.gravity);
			// Defaulted from the fresh component, so a scene written before this
			// field existed loads with the 5 m/s default rather than a zero that
			// would silently refuse every jump.
			cc.jumpSpeed  = c.value("jumpSpeed",  cc.jumpSpeed);
			// Same rule: an older scene loads into the Character channel, which
			// under the default all-true matrix is the walk it always had.
			cc.collisionLayer = c.value("layer", cc.collisionLayer);
			registry.emplace_or_replace<CharacterControllerComponent>(entity, cc);
		}
		if (comps.contains("saveState"))
		{
			const json& c = comps["saveState"];
			SaveStateComponent ss;
			ss.enabled        = c.value("enabled",        ss.enabled);
			ss.saveTransform  = c.value("saveTransform",  ss.saveTransform);
			ss.saveVisibility = c.value("saveVisibility", ss.saveVisibility);
			ss.saveScriptVars = c.value("saveScriptVars", ss.saveScriptVars);
			registry.emplace_or_replace<SaveStateComponent>(entity, ss);
		}
		if (comps.contains("landscapeWorld"))
		{
			const json& c = comps["landscapeWorld"];
			LandscapeWorldComponent lw;
			lw.enabled      = c.value("enabled",      lw.enabled);
			lw.pack         = c.value("pack",         lw.pack);
			lw.streaming    = c.value("streaming",    lw.streaming);   // absent in a scene from before the switch: streamed, as it was
			lw.loadRadius   = c.value("loadRadius",   lw.loadRadius);
			lw.budgetMB     = c.value("budgetMB",     lw.budgetMB);
			lw.heightMinM   = c.value("heightMinM",   lw.heightMinM);
			lw.heightScaleM = c.value("heightScaleM", lw.heightScaleM);
			lw.textureGroup = c.value("textureGroup", lw.textureGroup);
			lw.textureMeters = c.value("textureMeters", lw.textureMeters);
			lw.mixBaseGroup = std::clamp(c.value("mixBaseGroup", -1), -1, 3);
			registry.emplace_or_replace<LandscapeWorldComponent>(entity, lw);
		}
		if (comps.contains("landscapeStamp"))
		{
			const json& c = comps["landscapeStamp"];
			LandscapeStampComponent ls;
			ls.enabled   = c.value("enabled", ls.enabled);
			ls.textureId = jsonToUuid(c.value("texture", json()));
			ls.heightmapFile = c.value("heightmapFile", ls.heightmapFile);   // absent in a scene from before the file field
			ls.channel   = c.value("channel", ls.channel);   // absent: red, what a stamp read before the choice existed
			ls.sizeM     = c.value("sizeM",   ls.sizeM);
			ls.heightM   = c.value("heightM", ls.heightM);
			ls.falloff   = c.value("falloff", ls.falloff);
			registry.emplace_or_replace<LandscapeStampComponent>(entity, ls);
		}
		if (comps.contains("streaming"))
		{
			const json& c = comps["streaming"];
			StreamingComponent st;
			// An unknown mode (a newer editor's) is Resident: the safe side, the one that
			// keeps the entity loaded.
			const int mode = c.is_object() ? c.value("mode", static_cast<int>(st.mode)) : static_cast<int>(st.mode);
			st.mode = mode == static_cast<int>(StreamingComponent::Mode::Auto) ? StreamingComponent::Mode::Auto
			                                                                   : StreamingComponent::Mode::Resident;
			registry.emplace_or_replace<StreamingComponent>(entity, st);
		}
		if (comps.contains("prefab"))
		{
			const json& c = comps["prefab"];
			PrefabInstanceComponent pl;
			pl.asset = jsonToUuid(c.value("asset", json()));
			// Both lists optional: a scene written before instances carried them
			// loads as a plain link. A binding without a template entity names
			// no record and is dropped; one with a NULL instance entity is kept —
			// it says "no counterpart in this placement" (see the component
			// header), and dropping it would make propagation read the record as
			// new in the asset and create it on the next open. An override
			// without a template entity or a component key names nothing.
			if (auto it = c.find("bindings"); it != c.end() && it->is_array())
				for (const json& b : *it)
				{
					if (!b.is_object()) continue;
					PrefabInstanceComponent::Binding bind;
					bind.templateEntity = jsonToUuid(b.value("template", json()));
					bind.instanceEntity = jsonToUuid(b.value("entity",   json()));
					if (bind.templateEntity == HE::UUID{}) continue;
					pl.bindings.push_back(bind);
				}
			if (auto it = c.find("overrides"); it != c.end() && it->is_array())
				for (const json& o : *it)
				{
					if (!o.is_object()) continue;
					PrefabInstanceComponent::Override ov;
					ov.templateEntity = jsonToUuid(o.value("entity", json()));
					ov.component      = o.value("component", std::string());
					ov.property       = o.value("property",  std::string());
					if (ov.templateEntity == HE::UUID{} || ov.component.empty())
						continue;
					pl.setOverride(ov.templateEntity, ov.component, ov.property);
				}
			// A link to nothing is not a link. An asset id that failed to parse
			// would otherwise leave the entity claiming to be an instance of the
			// null prefab, which is a claim every reader has to special-case.
			if (!(pl.asset == HE::UUID{}))
				registry.emplace_or_replace<PrefabInstanceComponent>(entity, pl);
		}
		if (comps.contains("script"))
		{
			const json& c = comps["script"];
			ScriptComponent s;
			s.scriptAssetId = jsonToUuid(c.value("asset", json()));
			s.moduleName    = c.value("moduleName", s.moduleName);
			s.enabled       = c.value("enabled",    s.enabled);
			if (c.contains("properties") && c["properties"].is_object())
			{
				for (const auto& [k, v] : c["properties"].items())
					s.properties[k] = jsonToPropValue(v);
			}
			registry.emplace_or_replace<ScriptComponent>(entity, s);
		}
		if (comps.contains("environment"))
		{
			const json& c = comps["environment"];
			EnvironmentComponent e;
			// Same field list as the writer (see envFieldPersisted): a missing key
			// keeps the component default, exactly as the hand-written block did.
#define HE_ENV_APPLY_PLAIN(m, Name, disp, ...) if (envFieldPersisted(#m)) e.m = c.value(#m, e.m);
#define HE_ENV_APPLY_COLOR(m, Name, disp) if (envFieldPersisted(#m)) e.m = jsonToVec3(c.value(#m, json()), e.m);
			HE_ENV_FIELDS_FLOAT(HE_ENV_APPLY_PLAIN)
			HE_ENV_FIELDS_BOOL (HE_ENV_APPLY_PLAIN)
			HE_ENV_FIELDS_INT  (HE_ENV_APPLY_PLAIN)
			HE_ENV_FIELDS_COLOR(HE_ENV_APPLY_COLOR)
#undef HE_ENV_APPLY_PLAIN
#undef HE_ENV_APPLY_COLOR
			// nebulaQuality (0/1/2) replaced the old nebulaHighFidelity bool — fall back to it
			// for scenes saved before the change (true → High=1, false → Performance=0).
			if (!c.contains("nebulaQuality") && c.contains("nebulaHighFidelity"))
				e.nebulaQuality = c.value("nebulaHighFidelity", true) ? 1 : 0;
			// Seasons: a scene saved before them has neither key and loads as summer with
			// the suggested table; a short or broken table keeps the default of what is missing.
			e.season = e.seasonTarget = e.seasonLast = wrapSeason(e.season);
			if (c.contains("seasonSky") && c["seasonSky"].is_array())
			{
				const json& table = c["seasonSky"];
				for (size_t i = 0; i < table.size() && i < static_cast<size_t>(kSeasonCount); ++i)
				{
					if (!table[i].is_object()) continue;
					SeasonSky& s = e.seasonSky[i];
					s.sunTilt     = std::clamp(table[i].value("sunTilt", s.sunTilt), kSeasonSunTiltMin, kSeasonSunTiltMax);
					s.daylight    = std::clamp(table[i].value("daylight", s.daylight), kSeasonDaylightMin, kSeasonDaylightMax);
					s.lightColor  = jsonToVec3(table[i].value("lightColor", json()), s.lightColor);
					s.skyTint     = jsonToVec3(table[i].value("skyTint", json()), s.skyTint);
					s.cloudOffset = std::clamp(table[i].value("cloudOffset", s.cloudOffset), -1.0f, 1.0f);
				}
			}
			registry.emplace_or_replace<EnvironmentComponent>(entity, e);
		}
		if (comps.contains("weather"))
		{
			const json& c = comps["weather"];
			WeatherComponent w;
			w.currentKind        = static_cast<WeatherKind>(c.value("currentKind", static_cast<int>(w.currentKind)));
			w.targetKind         = static_cast<WeatherKind>(c.value("targetKind",  static_cast<int>(w.targetKind)));
			w.prevTarget         = w.targetKind; // no spurious reclaim on load → authored env is respected
			w.intensity          = c.value("intensity",          w.intensity);
			w.puddleAmount       = std::clamp(c.value("puddleAmount", w.puddleAmount), 0.0f, 1.0f);
			w.puddleSize         = std::clamp(c.value("puddleSize",   w.puddleSize),   0.5f, 100.0f);
			w.snowCover          = std::clamp(c.value("snowCover",    w.snowCover),    0.0f, 1.0f);
			// A scene saved before thunder was a value of its own has none: its lightning came from
			// the preset ("Storm"), so a stored Storm keeps striking after the load.
			w.thunder            = c.contains("thunder")
				? std::clamp(c.value("thunder", w.thunder), 0.0f, 1.0f)
				: (weatherPreset(w.targetKind).lightning ? std::clamp(w.intensity, 0.0f, 1.0f) : 0.0f);
			w.transitionDuration = c.value("transitionDuration", w.transitionDuration);
			w.autoCycle          = c.value("autoCycle",          w.autoCycle);
			w.cycleSeconds       = c.value("cycleSeconds",       w.cycleSeconds);
			if (c.contains("thunderSound")) w.thunderSound = jsonToUuid(c["thunderSound"]);
			if (c.contains("rainSound"))    w.rainSound    = jsonToUuid(c["rainSound"]);
			if (c.contains("windSound"))    w.windSound    = jsonToUuid(c["windSound"]);
			if (c.contains("snowSound"))    w.snowSound    = jsonToUuid(c["snowSound"]);
			if (c.contains("stormSound"))   w.stormSound   = jsonToUuid(c["stormSound"]);
			w.soundEnabled = c.value("soundEnabled", w.soundEnabled);
			w.soundVolume  = c.value("soundVolume",  w.soundVolume);
			w.soundBus     = c.value("soundBus",     w.soundBus);
			w.maxRainParticles = c.value("maxRainParticles", w.maxRainParticles);
			w.maxSnowParticles = c.value("maxSnowParticles", w.maxSnowParticles);
			w.groundLevel      = c.value("groundLevel",      w.groundLevel);
			registry.emplace_or_replace<WeatherComponent>(entity, w);
		}
		if (comps.contains("terrain"))
		{
			const json& c = comps["terrain"];
			TerrainComponent t;
			t.sizeX       = c.value("sizeX",       t.sizeX);
			t.sizeZ       = c.value("sizeZ",        t.sizeZ);
			t.resolution  = c.value("resolution",   t.resolution);
			t.heightScale = c.value("heightScale",  t.heightScale);
			t.seed        = c.value("seed",         t.seed);
			t.octaves     = c.value("octaves",      t.octaves);
			t.frequency   = c.value("frequency",    t.frequency);
			t.lacunarity  = c.value("lacunarity",   t.lacunarity);
			t.gain        = c.value("gain",         t.gain);
			t.uvTiling    = c.value("uvTiling",     t.uvTiling);
			t.lodDistanceScale = c.value("lodDistanceScale", t.lodDistanceScale);
			if (c.contains("heightmapTexture"))
				t.heightmapTexture = jsonToUuid(c["heightmapTexture"]);
			t.tessellationFactor   = c.value("tessellationFactor",   t.tessellationFactor);
			t.tessellationDistance = c.value("tessellationDistance", t.tessellationDistance);
			t.displacementStrength = c.value("displacementStrength", t.displacementStrength);
			t.displacementTiling   = c.value("displacementTiling",   t.displacementTiling);
			if (c.contains("displacementTexture"))
				t.displacementTexture = jsonToUuid(c["displacementTexture"]);
			t.weightRes  = c.value("weightRes",    t.weightRes);
			if (c.contains("layerWeightsB64") && c["layerWeightsB64"].is_string())
			{
				t.layerWeights = base64Decode(c["layerWeightsB64"].get<std::string>());
				// A truncated/mismatched blob would index out of bounds when painted
				// or uploaded — drop it rather than carry a half-sized weightmap.
				if (t.layerWeights.size() != static_cast<size_t>(t.weightRes) * t.weightRes * 4)
					t.layerWeights.clear();
				t.weightsDirty = !t.layerWeights.empty();
			}
			// Absent in every scene written before there were eight layers →
			// empty = layers 4..7 all zero, the look those scenes always had.
			if (!t.layerWeights.empty() && c.contains("layerWeights2B64")
			    && c["layerWeights2B64"].is_string())
			{
				t.layerWeights2 = base64Decode(c["layerWeights2B64"].get<std::string>());
				if (t.layerWeights2.size() != t.layerWeights.size())
					t.layerWeights2.clear();
			}
			// Absent in every scene written before there were twelve layers → empty =
			// layers 8..11 all zero. Needs a second page beside it (the writer only
			// emits it then); a mismatched blob is dropped like the others.
			if (!t.layerWeights2.empty() && c.contains("layerWeights3B64")
			    && c["layerWeights3B64"].is_string())
			{
				t.layerWeights3 = base64Decode(c["layerWeights3B64"].get<std::string>());
				if (t.layerWeights3.size() != t.layerWeights.size())
					t.layerWeights3.clear();
			}
			// Mixed texture groups. Absent in every scene written before this field, and in
			// every one-group terrain written by this build → both slots stay -1, which is
			// the legacy, single-group look. Out-of-range or duplicate entries are dropped
			// rather than carried, same as a truncated weightmap above.
			t.groupMix = c.value("groupMix", false)
			             && !t.layerWeights.empty() && t.layerWeights3.size() == t.layerWeights.size();
			t.baseGroup = t.groupMix ? std::clamp(c.value("baseGroup", 0), 0, 3) : -1;
			if (c.contains("sculptHeightsB64") && c["sculptHeightsB64"].is_string())
			{
				const std::vector<uint8_t> bytes =
					base64Decode(c["sculptHeightsB64"].get<std::string>());
				t.sculptHeights.resize(bytes.size() / sizeof(float));
				if (!t.sculptHeights.empty())
					std::memcpy(t.sculptHeights.data(), bytes.data(),
					            t.sculptHeights.size() * sizeof(float));
			}
			else if (c.contains("sculptHeights") && c["sculptHeights"].is_array())
				t.sculptHeights = c["sculptHeights"].get<std::vector<float>>(); // legacy scenes
			// Water. Every key is optional and every value is checked: a scene
			// written before water existed has none of them, and one edited or
			// merged by hand must not leave a grid the surface can index out of.
			{
				HE::water::Field& w = t.water;
				w.res = c.value("waterRes", w.res);
				w.nextBodyId = c.value("waterNextId", w.nextBodyId);
				if (c.contains("waterClip") && c["waterClip"].is_boolean())
					w.clipToGround = c["waterClip"].get<bool>();
				if (c.contains("waterTess") && c["waterTess"].is_boolean())
					w.tessellation = c["waterTess"].get<bool>();
				if (c.contains("waterShoreOvershoot") && c["waterShoreOvershoot"].is_number())
					w.shoreOvershoot = c["waterShoreOvershoot"].get<float>();   // sanitize() clamps it
				// A scene from before the reference: the engine water, which is what it drew with.
				if (c.contains("waterMaterial")) w.material = jsonToMaterialUuid(c["waterMaterial"]);
				if (c.contains("waterFallCurtain")) w.fallCurtain = jsonToUuid(c["waterFallCurtain"]);
				if (c.contains("waterFallDrops"))   w.fallDrops   = jsonToUuid(c["waterFallDrops"]);
				if (c.contains("waterFallMist"))    w.fallMist    = jsonToUuid(c["waterFallMist"]);
				if (c.contains("waterBodies") && c["waterBodies"].is_array())
					for (const json& bj : c["waterBodies"])
					{
						if (!bj.is_object()) continue;
						HE::water::Body b;
						if (bj.contains("id") && bj["id"].is_number_integer())
						{
							const long long id = bj["id"].get<long long>();
							b.id = (id > 0 && id <= 65535) ? static_cast<uint16_t>(id) : HE::water::kNoBody;
						}
						if (bj.contains("level") && bj["level"].is_number())
							b.level = bj["level"].get<float>();
						if (bj.contains("sourceSpline"))
							b.sourceSpline = jsonToUuid(bj["sourceSpline"]);
						if (bj.contains("polygonB64") && bj["polygonB64"].is_string())
						{
							// A length that is not whole float pairs, or too many of
							// them, is a damaged field: no outline (sanitize does the
							// same for non-finite points).
							const std::vector<uint8_t> raw = base64Decode(bj["polygonB64"].get<std::string>());
							if (raw.size() % sizeof(glm::vec2) == 0 &&
							    raw.size() / sizeof(glm::vec2) <= HE::water::kMaxPolygonPoints)
							{
								b.polygon.resize(raw.size() / sizeof(glm::vec2));
								if (!raw.empty()) std::memcpy(b.polygon.data(), raw.data(), raw.size());
							}
						}
						// The lake's own bed. Every key is checked here for its type,
						// sanitize() below for whether the patch fits the height grid.
						if (bj.contains("lakeBed") && bj["lakeBed"].is_object())
						{
							const json& lj = bj["lakeBed"];
							if (lj.contains("depth") && lj["depth"].is_number() &&
							    lj.contains("bank") && lj["bank"].is_number())
							{
								b.digsBed  = true;
								b.dugDepth = lj["depth"].get<float>();
								b.dugBank  = lj["bank"].get<float>();
							}
							if (b.digsBed && lj.contains("res") && lj["res"].is_number_unsigned() &&
							    lj.contains("rect") && lj["rect"].is_array() && lj["rect"].size() == 4 &&
							    lj.contains("deltaB64") && lj["deltaB64"].is_string())
							{
								const json& r = lj["rect"];
								bool ints = true;
								for (const json& v : r) ints = ints && v.is_number_integer();
								const std::vector<uint8_t> raw = base64Decode(lj["deltaB64"].get<std::string>());
								if (ints && raw.size() % sizeof(float) == 0)
								{
									HE::water::GroundPatch& gp = b.groundPatch;
									const auto clampInt = [](const json& v)
									{
										const long long x = v.get<long long>();
										return static_cast<int>(std::clamp<long long>(x, -1, 1 << 20));
									};
									gp.res = static_cast<uint32_t>(std::min<uint64_t>(lj["res"].get<uint64_t>(), 1u << 20));
									gp.x0 = clampInt(r[0]); gp.z0 = clampInt(r[1]);
									gp.w  = clampInt(r[2]); gp.h  = clampInt(r[3]);
									gp.delta.resize(raw.size() / sizeof(float));
									if (!raw.empty()) std::memcpy(gp.delta.data(), raw.data(), raw.size());
								}
							}
						}
						// The physics of the water (Thema 179). Every key is optional and
						// checked; sanitize() below holds the numbers to their bounds.
						if (bj.contains("physics") && bj["physics"].is_object())
						{
							const json& pj = bj["physics"];
							const auto number = [&pj](const char* key, float& into)
							{
								if (pj.contains(key) && pj[key].is_number()) into = pj[key].get<float>();
							};
							if (pj.contains("enabled") && pj["enabled"].is_boolean())
								b.physics.enabled = pj["enabled"].get<bool>();
							number("density",     b.physics.density);
							number("linearDrag",  b.physics.linearDrag);
							number("angularDrag", b.physics.angularDrag);
							number("splash",      b.physics.splash);
							if (pj.contains("flow") && pj["flow"].is_array() && pj["flow"].size() == 2 &&
							    pj["flow"][0].is_number() && pj["flow"][1].is_number())
								b.physics.flow = { pj["flow"][0].get<float>(), pj["flow"][1].get<float>() };
						}
						// An older file has no "flowAuto": the default (false) stands.
						if (bj.contains("flowAuto") && bj["flowAuto"].is_boolean())
							b.flowAuto = bj["flowAuto"].get<bool>();
						// An older file has no "stream": an ordinary flat body.
						if (bj.contains("stream") && bj["stream"].is_boolean())
							b.stream = bj["stream"].get<bool>();
						if (b.stream && bj.contains("streamDepth") && bj["streamDepth"].is_number())
							b.streamDepth = bj["streamDepth"].get<float>();
						// What this body looks like from below its surface (Thema 185
						// Schritt 2). Every key is optional; sanitize() below clamps it.
						if (bj.contains("underwaterFog") && bj["underwaterFog"].is_object())
						{
							const json& fj = bj["underwaterFog"];
							const auto color3 = [&fj](const char* key, glm::vec3& into)
							{
								if (fj.contains(key) && fj[key].is_array() && fj[key].size() == 3 &&
								    fj[key][0].is_number() && fj[key][1].is_number() && fj[key][2].is_number())
									into = { fj[key][0].get<float>(), fj[key][1].get<float>(), fj[key][2].get<float>() };
							};
							color3("shallowColor", b.underwaterFog.shallowColor);
							color3("deepColor",    b.underwaterFog.deepColor);
							if (fj.contains("density") && fj["density"].is_number())
								b.underwaterFog.density = fj["density"].get<float>();
							if (fj.contains("falloff") && fj["falloff"].is_number())
								b.underwaterFog.falloff = fj["falloff"].get<float>();
						}
						// The refracted-light net from below (Thema 185 Schritt 3).
						if (bj.contains("underwaterCaustics") && bj["underwaterCaustics"].is_object())
						{
							const json& cj = bj["underwaterCaustics"];
							const auto num = [&cj](const char* key, float& into)
							{
								if (cj.contains(key) && cj[key].is_number()) into = cj[key].get<float>();
							};
							num("intensity", b.underwaterCaustics.intensity);
							num("scale",     b.underwaterCaustics.scale);
							num("speed",     b.underwaterCaustics.speed);
							num("depth",     b.underwaterCaustics.depth);
						}
						if (bj.contains("tessellation") && bj["tessellation"].is_object())
						{
							const json& tj = bj["tessellation"];
							const auto num = [&tj](const char* key, float& into)
							{
								if (tj.contains(key) && tj[key].is_number()) into = tj[key].get<float>();
							};
							num("height",     b.tessellation.height);
							num("shoreWidth", b.tessellation.shoreWidth);
						}
						if (bj.contains("brushBed") && bj["brushBed"].is_object())
						{
							const json& dj = bj["brushBed"];
							if (dj.contains("enabled") && dj["enabled"].is_boolean()) b.brushBed.enabled = dj["enabled"].get<bool>();
							const auto num = [&dj](const char* key, float& into)
							{
								if (dj.contains(key) && dj[key].is_number()) into = dj[key].get<float>();
							};
							num("maxDepth",  b.brushBed.maxDepth);
							num("slope",     b.brushBed.slope);
							num("roughness", b.brushBed.roughness);
							if (dj.contains("res") && dj["res"].is_number_unsigned() &&
							    dj.contains("rect") && dj["rect"].is_array() && dj["rect"].size() == 4 &&
							    dj.contains("deltaB64") && dj["deltaB64"].is_string())
							{
								const json& r = dj["rect"];
								bool ints = true;
								for (const json& v : r) ints = ints && v.is_number_integer();
								const std::vector<uint8_t> raw = base64Decode(dj["deltaB64"].get<std::string>());
								if (ints && raw.size() % sizeof(float) == 0)
								{
									HE::water::GroundPatch& gp = b.brushPatch;
									const auto clampInt = [](const json& v)
									{
										return static_cast<int>(std::clamp<long long>(v.get<long long>(), -1, 1 << 20));
									};
									gp.res = static_cast<uint32_t>(std::min<uint64_t>(dj["res"].get<uint64_t>(), 1u << 20));
									gp.x0 = clampInt(r[0]); gp.z0 = clampInt(r[1]);
									gp.w  = clampInt(r[2]); gp.h  = clampInt(r[3]);
									gp.delta.resize(raw.size() / sizeof(float));
									if (!raw.empty()) std::memcpy(gp.delta.data(), raw.data(), raw.size());
								}
							}
						}
						w.bodies.push_back(b);
					}
				if (c.contains("waterCellsB64") && c["waterCellsB64"].is_string())
				{
					const std::vector<uint8_t> bytes = base64Decode(c["waterCellsB64"].get<std::string>());
					HE::water::decodeCells(w, bytes.data(), bytes.size());   // a bad stream drops the cells, keeps the bodies
				}
				HE::water::sanitize(t);
			}
			t.dirty       = true; // always regenerate after load
			registry.emplace_or_replace<TerrainComponent>(entity, t);
		}
		if (comps.contains("audiosource"))
		{
			const json& c = comps["audiosource"];
			AudioSourceComponent a;
			a.assetId       = jsonToUuid(c.value("asset", json()));
			a.busName       = c.value("busName",       a.busName);
			a.volume        = c.value("volume",        a.volume);
			a.pitch         = c.value("pitch",         a.pitch);
			a.range         = c.value("range",         a.range);
			a.innerRange    = c.value("innerRange",    a.innerRange);
			a.rolloffFactor = c.value("rolloffFactor", a.rolloffFactor);
			// Absent (every scene written before the key) reads as linear.
			a.attenuation   = audioAttenuationFromName(
			                      c.value("attenuation", std::string("linear")).c_str());
			a.loop          = c.value("loop",          a.loop);
			a.playOnStart   = c.value("playOnStart",   a.playOnStart);
			a.spatial       = c.value("spatial",       a.spatial);
			registry.emplace_or_replace<AudioSourceComponent>(entity, a);
		}
		if (comps.contains("audiolistener"))
		{
			const json& c = comps["audiolistener"];
			AudioListenerComponent l;
			l.masterVolume = c.value("masterVolume", l.masterVolume);
			registry.emplace_or_replace<AudioListenerComponent>(entity, l);
		}
		if (comps.contains("particlesystem"))
		{
			const json& c = comps["particlesystem"];
			ParticleSystemComponent ps;
			ps.visible = c.value("visible", ps.visible);
			ps.playing = c.value("playing", ps.playing);
			// Absent in every scene saved before one-shot effects existed, and
			// the default (false) is what those scenes meant: an emitter that has
			// always been scenery must not start deleting itself.
			ps.destroyWhenFinished = c.value("destroyWhenFinished", ps.destroyWhenFinished);
			// Absent = false: those scenes' particles leave along the world's axes.
			ps.followRotation      = c.value("followRotation", ps.followRotation);
			if (c.contains("particleAsset"))
			{
				// Current format: the emitter config lives in a ParticleGraphAsset.
				ps.particleAssetId = jsonToUuid(c.value("particleAsset", json()));
			}
			else
			{
				// Pre-asset format: config was inline on the component. Stage it for
				// ParticleSystem::update to migrate into a real asset on first tick
				// (the serializer has no ContentManager to register one itself).
				auto& lg = ps.legacy;
				lg.hasData         = true;
				lg.meshAssetId     = jsonToUuid(c.value("mesh",     json()));
				lg.materialAssetId = jsonToMaterialUuid(c.value("material", json()));
				lg.emitRate        = c.value("emitRate",        lg.emitRate);
				lg.lifetimeMin     = c.value("lifetimeMin",     lg.lifetimeMin);
				lg.lifetimeMax     = c.value("lifetimeMax",     lg.lifetimeMax);
				lg.startSize       = c.value("startSize",       lg.startSize);
				lg.endSize         = c.value("endSize",         lg.endSize);
				lg.startColor      = jsonToVec3(c.value("startColor",      json()), lg.startColor);
				lg.endColor        = jsonToVec3(c.value("endColor",        json()), lg.endColor);
				lg.startAlpha      = c.value("startAlpha",      lg.startAlpha);
				lg.endAlpha        = c.value("endAlpha",        lg.endAlpha);
				lg.initialVelocity = jsonToVec3(c.value("initialVelocity", json()), lg.initialVelocity);
				lg.velocitySpread  = c.value("velocitySpread",  lg.velocitySpread);
				lg.gravity         = jsonToVec3(c.value("gravity",         json()), lg.gravity);
				lg.maxParticles    = c.value("maxParticles",    lg.maxParticles);
				lg.looping         = c.value("looping",         lg.looping);
			}
			registry.emplace_or_replace<ParticleSystemComponent>(entity, std::move(ps));
		}
		if (comps.contains("skeletalmesh"))
		{
			const json& c = comps["skeletalmesh"];
			SkeletalMeshComponent sk;
			sk.meshAssetId    = jsonToUuid(c.value("mesh", json()));
			sk.visible        = c.value("visible",        sk.visible);
			sk.castsShadow    = c.value("castsShadow",    sk.castsShadow);
			sk.receivesShadow = c.value("receivesShadow", sk.receivesShadow);
			registry.emplace_or_replace<SkeletalMeshComponent>(entity, std::move(sk));
		}
		if (comps.contains("animator"))
		{
			const json& c = comps["animator"];
			AnimatorComponent an;
			an.clipAssetId   = jsonToUuid(c.value("clip", json()));
			an.playbackTime  = c.value("playbackTime",  an.playbackTime);
			an.playbackSpeed = c.value("playbackSpeed", an.playbackSpeed);
			an.looping       = c.value("looping",       an.looping);
			an.playing       = c.value("playing",       an.playing);
			registry.emplace_or_replace<AnimatorComponent>(entity, an);
		}
		if (comps.contains("animatorblend"))
		{
			const json& c = comps["animatorblend"];
			AnimatorBlendComponent ab;
			ab.clipAId       = jsonToUuid(c.value("clipA", json()));
			ab.clipBId       = jsonToUuid(c.value("clipB", json()));
			ab.blendAlpha    = c.value("blendAlpha",    ab.blendAlpha);
			ab.playbackTime  = c.value("playbackTime",  ab.playbackTime);
			ab.playbackSpeed = c.value("playbackSpeed", ab.playbackSpeed);
			ab.looping       = c.value("looping",       ab.looping);
			ab.playing       = c.value("playing",       ab.playing);
			registry.emplace_or_replace<AnimatorBlendComponent>(entity, ab);
		}
		if (comps.contains("animationlayers"))
		{
			const json& c = comps["animationlayers"];
			AnimationLayerComponent al;
			for (const auto& lj : c.value("layers", json::array()))
			{
				AnimationLayerComponent::Layer l;
				l.name   = lj.value("name", std::string());
				// Guarded, not blind casts — see the two fromInt helpers. A file
				// from a newer editor can name a source or a mode this build does
				// not have, and an enum with no enumerator would fall through
				// every branch that reads it.
				l.source = AnimationLayerComponent::Layer::sourceFromInt(
					lj.value("source", static_cast<int>(l.source)));
				l.mode   = HE::layerBlendModeFromInt(
					lj.value("mode", static_cast<int>(l.mode)));
				l.clipId            = jsonToUuid(lj.value("clip",            json()));
				l.blendSpaceId      = jsonToUuid(lj.value("blendSpace",      json()));
				l.maskId            = jsonToUuid(lj.value("mask",            json()));
				l.additiveRefClipId = jsonToUuid(lj.value("additiveRefClip", json()));
				l.weight          = lj.value("weight",          l.weight);
				l.additiveRefTime = lj.value("additiveRefTime", l.additiveRefTime);
				l.playbackTime    = lj.value("playbackTime",    l.playbackTime);
				l.playbackSpeed   = lj.value("playbackSpeed",   l.playbackSpeed);
				l.looping         = lj.value("looping",         l.looping);
				l.playing         = lj.value("playing",         l.playing);
				al.layers.push_back(std::move(l));
			}
			registry.emplace_or_replace<AnimationLayerComponent>(entity, std::move(al));
		}
		if (comps.contains("rootmotion"))
		{
			const json& c = comps["rootmotion"];
			RootMotionComponent rm;
			rm.mode = RootMotionComponent::modeFromInt(c.value("mode", static_cast<int>(rm.mode)));
			rm.options.rootJointName        = c.value("rootJoint",     rm.options.rootJointName);
			rm.options.extractTranslationXZ = c.value("translationXZ", rm.options.extractTranslationXZ);
			rm.options.extractTranslationY  = c.value("translationY",  rm.options.extractTranslationY);
			rm.options.extractYaw           = c.value("yaw",           rm.options.extractYaw);
			rm.options.lock = HE::rootMotionLockFromInt(
				c.value("lock", static_cast<int>(rm.options.lock)));
			registry.emplace_or_replace<RootMotionComponent>(entity, rm);
		}
		if (comps.contains("ik"))
		{
			const json& c = comps["ik"];
			IkComponent ik;
			for (const auto& fj : c.value("feet", json::array()))
			{
				IkComponent::FootIk f;
				f.footJoint        = fj.value("foot", std::string());
				f.kneeJoint        = fj.value("knee", std::string());
				f.hipJoint         = fj.value("hip",  std::string());
				f.weight           = fj.value("weight",           f.weight);
				f.traceUp          = fj.value("traceUp",          f.traceUp);
				f.traceDown        = fj.value("traceDown",        f.traceDown);
				f.footHeightOffset = fj.value("footHeightOffset", f.footHeightOffset);
				f.alignToNormal    = fj.value("alignToNormal",    f.alignToNormal);
				f.maxPitchDegrees  = fj.value("maxPitch",         f.maxPitchDegrees);
				f.maxRollDegrees   = fj.value("maxRoll",          f.maxRollDegrees);
				f.interpSpeed      = fj.value("interpSpeed",      f.interpSpeed);
				ik.feet.push_back(std::move(f));
			}
			ik.adjustPelvis = c.value("adjustPelvis", ik.adjustPelvis);
			ik.pelvisJoint  = c.value("pelvisJoint",  ik.pelvisJoint);
			if (c.contains("lookAt"))
			{
				const json& lj = c["lookAt"];
				auto& la = ik.lookAt;
				la.enabled        = lj.value("enabled",      la.enabled);
				la.chain          = lj.value("chain",        std::vector<std::string>{});
				la.chainWeights   = lj.value("chainWeights", std::vector<float>{});
				la.targetEntityId = jsonToUuid(lj.value("targetEntity", json()));
				const auto tw = lj.value("targetWorld",  std::vector<float>{});
				if (tw.size() == 3) la.targetWorld  = { tw[0], tw[1], tw[2] };
				const auto fl = lj.value("forwardLocal", std::vector<float>{});
				// A zero forward would divide by zero in the solver, and a hand-
				// edited scene is exactly where one comes from. Keep the default.
				if (fl.size() == 3 && (fl[0] != 0.0f || fl[1] != 0.0f || fl[2] != 0.0f))
					la.forwardLocal = { fl[0], fl[1], fl[2] };
				la.weight          = lj.value("weight",      la.weight);
				la.maxYawDegrees   = lj.value("maxYaw",      la.maxYawDegrees);
				la.maxPitchDegrees = lj.value("maxPitch",    la.maxPitchDegrees);
				la.interpSpeed     = lj.value("interpSpeed", la.interpSpeed);
			}
			registry.emplace_or_replace<IkComponent>(entity, std::move(ik));
		}
		if (comps.contains("propertyanimator"))
		{
			const json& c = comps["propertyanimator"];
			PropertyAnimatorComponent pa;
			pa.clipId        = jsonToUuid(c.value("clip", json()));
			pa.playbackTime  = c.value("playbackTime",  pa.playbackTime);
			pa.playbackSpeed = c.value("playbackSpeed", pa.playbackSpeed);
			pa.looping       = c.value("looping",       pa.looping);
			pa.playing       = c.value("playing",       pa.playing);
			registry.emplace_or_replace<PropertyAnimatorComponent>(entity, pa);
		}
		if (comps.contains("sequenceplayer"))
		{
			const json& c = comps["sequenceplayer"];
			SequencePlayerComponent sp;
			sp.sequenceId = jsonToUuid(c.value("sequence", json()));
			sp.autoplay   = c.value("autoplay", sp.autoplay);
			sp.loop       = c.value("loop",     sp.loop);
			sp.playRate   = c.value("playRate", sp.playRate);
			sp.blendOutSeconds = c.value("blendOut", sp.blendOutSeconds);
			// An unknown curve index reads as the default rather than as an enum
			// value nothing handles.
			switch (c.value("blendOutCurve", static_cast<int>(sp.blendOutCurve)))
			{
				case static_cast<int>(HE::BlendCurve::Linear):  sp.blendOutCurve = HE::BlendCurve::Linear;     break;
				case static_cast<int>(HE::BlendCurve::EaseOut): sp.blendOutCurve = HE::BlendCurve::EaseOut;    break;
				default:                                        sp.blendOutCurve = HE::BlendCurve::SmoothStep; break;
			}
			sp.lockPlayerInput = c.value("lockPlayerInput", sp.lockPlayerInput);
			registry.emplace_or_replace<SequencePlayerComponent>(entity, std::move(sp));
		}
		if (comps.contains("navmesh"))
		{
			const json& c = comps["navmesh"];
			NavMeshComponent nm;
			if (c.contains("config"))
			{
				const json& cc = c["config"];
#define HE_NAVCFG_APPLY(m) nm.config.m = cc.value(#m, nm.config.m);
				HE_NAVCFG_FIELDS(HE_NAVCFG_APPLY)
#undef HE_NAVCFG_APPLY
			}
			if (c.contains("geometry"))
			{
				const json& gj = c["geometry"];
				if (gj.contains("vertsB64") && gj["vertsB64"].is_string())
				{
					const std::vector<uint8_t> bytes = base64Decode(gj["vertsB64"].get<std::string>());
					nm.geometry.verts.resize(bytes.size() / sizeof(float));
					if (!nm.geometry.verts.empty())
						std::memcpy(nm.geometry.verts.data(), bytes.data(),
						            nm.geometry.verts.size() * sizeof(float));
				}
				if (gj.contains("trisB64") && gj["trisB64"].is_string())
				{
					const std::vector<uint8_t> bytes = base64Decode(gj["trisB64"].get<std::string>());
					nm.geometry.tris.resize(bytes.size() / sizeof(int));
					if (!nm.geometry.tris.empty())
						std::memcpy(nm.geometry.tris.data(), bytes.data(),
						            nm.geometry.tris.size() * sizeof(int));
				}
			}
			// navMesh/navQuery weren't persisted (see serializeComponents) — re-bake
			// immediately from the restored geometry so a loaded scene has a working
			// NavMesh without requiring a manual re-bake in the editor.
			if (!nm.geometry.verts.empty() && !nm.geometry.tris.empty())
				NavigationSystem::bake(nm);
			registry.emplace_or_replace<NavMeshComponent>(entity, std::move(nm));
		}
		if (comps.contains("navagent"))
		{
			const json& c = comps["navagent"];
			NavAgentComponent na;
			na.targetPos    = jsonToVec3(c.value("targetPos", json()), na.targetPos);
			na.speed        = c.value("speed",        na.speed);
			na.stoppingDist = c.value("stoppingDist", na.stoppingDist);
			na.autoStart    = c.value("autoStart",    na.autoStart);
			// `moving` deliberately stays false here. Loading a scene is not
			// starting one — the editor loads for editing, and an agent that
			// began walking on load would rewrite its authored position before
			// anyone pressed Play. NavigationSystem turns autoStart into moving
			// once the simulation is running, in both applications.
			registry.emplace_or_replace<NavAgentComponent>(entity, na);
		}
		if (comps.contains("foliage"))
		{
			const json& c = comps["foliage"];
			FoliageComponent fol;
			fol.visible = c.value("visible", fol.visible);
			fol.nextMaskId = static_cast<uint16_t>(std::clamp(c.value("nextMaskId", 1), 1, 256));
			if (c.contains("layers") && c["layers"].is_array())
			{
				fol.layers.clear();
				for (const json& lj : c["layers"])
				{
					if (!lj.is_object()) continue;
					if (fol.layers.size() >= FoliageComponent::kMaxLayers)
					{
						HE_LOG_WARN(Serialize, "Foliage: more than %zu layers on one landscape, "
						                       "the rest are dropped", FoliageComponent::kMaxLayers);
						break;
					}
					fol.layers.push_back(foliageLayerFromJson(lj, "visible"));
				}
				// Never empty (FoliageComponent's promise): a hand-edited empty
				// list is one default layer, what "Add Component" gives.
				if (fol.layers.empty()) fol.layers.emplace_back();
			}
			else
			{
				// The flat form: a scene from before layers, or one layer now.
				fol.layers.assign(1, foliageLayerFromJson(c, "layerVisible"));
			}
			registry.emplace_or_replace<FoliageComponent>(entity, std::move(fol));
		}
		if (comps.contains("animstatemachine"))
		{
			const json& c = comps["animstatemachine"];
			AnimatorStateMachineComponent sm;
			if (c.contains("stateMachineAsset"))
			{
				// Current format: the graph lives in an AnimatorStateMachineAsset.
				sm.stateMachineAssetId = jsonToUuid(c.value("stateMachineAsset", json()));
				if (c.contains("params") && c["params"].is_object())
					for (auto it = c["params"].begin(); it != c["params"].end(); ++it)
						sm.params[it.key()] = it.value().get<float>();
				sm.currentStateName = c.value("currentStateName", std::string());
			}
			else
			{
				// Pre-asset format (Forts. 70, e82137f): states/transitions/params
				// were inline on the component. Stage it for AnimationStateMachine-
				// System to migrate into a real asset on first tick (the serializer
				// has no ContentManager to register one itself). A state entirely
				// missing "id" means the WHOLE array predates id/x/y (the GraphEditor
				// tab didn't exist yet) — auto-assign sequential ids + a simple grid
				// layout so the new editor still gets stable nodes.
				auto& lg = sm.legacy;
				lg.hasData = true;
				bool anyMissingId = false;
				if (c.contains("states") && c["states"].is_array())
				{
					for (const auto& sj : c["states"])
					{
						HE::AnimationState s;
						s.id      = sj.value("id", 0);
						s.name    = sj.value("name", std::string());
						s.clipId  = jsonToUuid(sj.value("clipId", json()));
						s.looping = sj.value("looping", true);
						s.x       = sj.value("x", 0.0f);
						s.y       = sj.value("y", 0.0f);
						if (s.id == 0) anyMissingId = true;
						lg.states.push_back(std::move(s));
					}
				}
				if (anyMissingId)
				{
					int col = 0, row = 0, nextId = 1;
					for (auto& s : lg.states)
					{
						s.id = nextId++;
						s.x  = static_cast<float>(col) * 200.0f;
						s.y  = static_cast<float>(row) * 150.0f;
						if (++col >= 4) { col = 0; ++row; }
					}
				}
				if (c.contains("transitions") && c["transitions"].is_array())
				{
					for (const auto& tj : c["transitions"])
					{
						HE::AnimationTransition t;
						t.fromState = tj.value("fromState", std::string());
						t.toState   = tj.value("toState",   std::string());
						t.paramName = tj.value("paramName", std::string());
						// Same guard the asset reader uses (see the comment on
						// HE::transitionOpFromInt): this is user JSON, so an op
						// this build has no enumerator for must not reach the
						// system's switch().
						t.op        = HE::transitionOpFromInt(tj.value("op", 0));
						t.threshold = tj.value("threshold", 0.5f);
						t.duration  = tj.value("duration",  0.2f);
						lg.transitions.push_back(std::move(t));
					}
				}
				if (c.contains("params") && c["params"].is_object())
					for (auto it = c["params"].begin(); it != c["params"].end(); ++it)
						lg.params[it.key()] = it.value().get<float>();
				lg.currentStateName = c.value("currentStateName", std::string());
			}
			registry.emplace_or_replace<AnimatorStateMachineComponent>(entity, std::move(sm));
		}
		if (comps.contains("lod"))
		{
			const json& c = comps["lod"];
			LODComponent lod;
			if (c.contains("levels") && c["levels"].is_array())
			{
				for (const auto& lj : c["levels"])
				{
					LODLevel lvl;
					lvl.meshId      = jsonToUuid(lj.value("meshId", json()));
					lvl.maxDistance = lj.value("maxDistance", lvl.maxDistance);
					if (lj.contains("shadowMeshId")) lvl.shadowMeshId = jsonToUuid(lj["shadowMeshId"]);
					lod.levels.push_back(lvl);
				}
			}
			registry.emplace_or_replace<LODComponent>(entity, std::move(lod));
		}
		if (comps.contains("uicanvas"))
		{
			const json& c = comps["uicanvas"];
			UICanvasComponent cv;
			cv.width      = c.value("width",      cv.width);
			cv.height     = c.value("height",     cv.height);
			cv.renderMode = static_cast<UIRenderMode>(c.value("renderMode", 0));
			cv.active     = c.value("active",     cv.active);
			const int sm  = c.value("scaleMode",  0);   // as UIWidgetTree.cpp reads it
			if (sm >= 0 && sm <= static_cast<int>(HE::UICanvasScaleMode::ConstantPixel))
				cv.scaleMode = static_cast<HE::UICanvasScaleMode>(sm);
			registry.emplace_or_replace<UICanvasComponent>(entity, cv);
		}
		if (comps.contains("uielement"))
		{
			const json& c = comps["uielement"];
			UIElementComponent el;
			el.position = jsonToVec2(c.value("position", json()), el.position);
			el.size     = jsonToVec2(c.value("size",     json()), el.size);
			el.pivot    = jsonToVec2(c.value("pivot",    json()), el.pivot);
			el.rotation = c.value("rotation", el.rotation);
			el.anchor   = static_cast<UIAnchor>(c.value("anchor", 0));
			el.layer    = c.value("layer",    el.layer);
			el.active   = c.value("active",   el.active);
			registry.emplace_or_replace<UIElementComponent>(entity, el);
		}
		if (comps.contains("uitext"))
		{
			const json& c = comps["uitext"];
			UITextComponent t2;
			t2.text     = c.value("text",     t2.text);
			t2.fontSize = c.value("fontSize", t2.fontSize);
			t2.color    = jsonToVec4(c.value("color", json()), t2.color);
			t2.font     = c.value("font",     std::string());
			t2.alignH       = std::clamp(c.value("alignH", t2.alignH), -1, 2);
			t2.alignV       = std::clamp(c.value("alignV", t2.alignV), 0, 2);
			t2.wrap         = c.value("wrap", t2.wrap);
			t2.shrinkToFit  = c.value("shrinkToFit", t2.shrinkToFit);
			t2.shadow       = c.value("shadow", t2.shadow);
			t2.shadowOffset = jsonToVec2(c.value("shadowOffset", json()), t2.shadowOffset);
			t2.shadowColor  = jsonToVec4(c.value("shadowColor",  json()), t2.shadowColor);
			t2.outlineWidth = c.value("outlineWidth", t2.outlineWidth);
			t2.outlineColor = jsonToVec4(c.value("outlineColor", json()), t2.outlineColor);
			registry.emplace_or_replace<UITextComponent>(entity, std::move(t2));
		}
		if (comps.contains("uiimage"))
		{
			const json& c = comps["uiimage"];
			UIImageComponent img;
			img.materialAssetId = jsonToMaterialUuid(c.value("material", json()));
			img.tint            = jsonToVec4(c.value("tint", json()), img.tint);
			img.textureAssetId  = jsonToUuid(c.value("texture", json()));
			img.uvMin           = jsonToVec2(c.value("uvMin", json()), img.uvMin);
			img.uvMax           = jsonToVec2(c.value("uvMax", json()), img.uvMax);
			img.slice           = jsonToVec4(c.value("slice", json()), img.slice);
			img.pixelated       = c.value("pixelated", img.pixelated);
			registry.emplace_or_replace<UIImageComponent>(entity, img);
		}
		if (comps.contains("uibutton"))
		{
			const json& c = comps["uibutton"];
			UIButtonComponent btn;
			btn.normalColor      = jsonToVec4(c.value("normalColor",  json()), btn.normalColor);
			btn.hoveredColor     = jsonToVec4(c.value("hoveredColor", json()), btn.hoveredColor);
			btn.pressedColor     = jsonToVec4(c.value("pressedColor", json()), btn.pressedColor);
			btn.onClickFunction  = c.value("onClickFunction", btn.onClickFunction);
			registry.emplace_or_replace<UIButtonComponent>(entity, std::move(btn));
		}
		if (comps.contains("worldwidget"))
		{
			const json& c = comps["worldwidget"];
			WorldWidgetComponent ww;
			ww.widgetAsset = c.value("widget", ww.widgetAsset);
			ww.offset      = jsonToVec3(c.value("offset", json()), ww.offset);
			ww.pixelsPerMetre = c.value("pixelsPerMetre", ww.pixelsPerMetre);
			ww.faceCamera  = c.value("faceCamera", ww.faceCamera);
			ww.lit         = c.value("lit", ww.lit);
			ww.maxDistance = c.value("maxDistance", ww.maxDistance);
			ww.visible     = c.value("visible", ww.visible);
			registry.emplace_or_replace<WorldWidgetComponent>(entity, ww);
		}
		if (comps.contains("inactive"))
			registry.emplace_or_replace<InactiveComponent>(entity);
		if (comps.contains("tags") && comps["tags"].is_array())
		{
			TagComponent tg;
			for (const json& t : comps["tags"])
				if (t.is_string() && !t.get<std::string>().empty()) tg.tags.push_back(t.get<std::string>());
			// Sorted and unique whatever the file says (a hand-edited scene).
			std::sort(tg.tags.begin(), tg.tags.end());
			tg.tags.erase(std::unique(tg.tags.begin(), tg.tags.end()), tg.tags.end());
			if (!tg.tags.empty()) registry.emplace_or_replace<TagComponent>(entity, std::move(tg));
		}
		if (comps.contains("mobility"))
		{
			MobilityComponent mob;
			if (comps["mobility"].is_string() && comps["mobility"].get<std::string>() == "static")
				mob.mode = MobilityComponent::Mode::Static;
			registry.emplace_or_replace<MobilityComponent>(entity, mob);
		}
	}
#undef HE_NAVCFG_FIELDS

	// ── Entity addressing, old format and new ────────────────────────────────
	// Scenes written before stable ids address entities by their uint32 entt
	// handle; scenes written since address them by UUID, and prefab blobs still
	// use handles (a prefab is a self-contained template whose ids are already
	// normalised to 0..n-1 by buildSubtreeJson, and it is never git-merged).
	//
	// Rather than duplicating all three load paths once per format, both are
	// folded into one key: a legacy handle becomes {hi = 0, lo = handle}.
	// HE::UUID::generate() always sets the RFC 4122 version bit in `hi`, so a
	// real UUID can never have hi == 0 and the two spaces cannot collide.
	HE::UUID legacyKey(uint32_t handle) { return HE::UUID{ 0, handle }; }

	// The key this record is addressed by, in whichever format the file uses.
	HE::UUID entityKeyOf(const json& eJson)
	{
		if (auto it = eJson.find("uuid"); it != eJson.end())
			return jsonToUuid(*it);
		return legacyKey(eJson.value("id", 0u));
	}

	// A reference to another entity — the "parent" field or one "children" entry.
	// False means "no reference": JSON null in the new format, or the 0xFFFFFFFF
	// sentinel in the old one.
	bool entityRefOf(const json& v, HE::UUID& out)
	{
		constexpr uint32_t kNullHandle = 0xFFFFFFFFu; // static_cast<uint32_t>(entt::null)
		if (v.is_null()) return false;
		if (v.is_array())
		{
			out = jsonToUuid(v);
			return out != HE::UUID{};
		}
		if (v.is_number_unsigned())
		{
			const uint32_t h = v.get<uint32_t>();
			if (h == kNullHandle) return false;
			out = legacyKey(h);
			return true;
		}
		return false;
	}

	// Only the new format carries an identity worth restoring. Legacy records
	// have none, so those entities keep the id minted at creation.
	bool hasStoredUuid(const json& eJson) { return eJson.contains("uuid"); }

	// ── Pass 2 of every load path: rebuild parent/child links ────────────────
	// Shared verbatim by the full-scene, additive and prefab loads — they differ
	// only in how pass 1 created the entities, not in how the links are restored.
	// Entities missing from idMap (or from the registry's hierarchy) are skipped,
	// so a partial/hand-edited scene still loads.
	void rebuildHierarchy(entt::registry& registry, const json& scene,
	                      const std::unordered_map<HE::UUID, Entity>& idMap)
	{
		for (const auto& eJson : scene["entities"])
		{
			if (!eJson.contains("children")) continue;

			auto it = idMap.find(entityKeyOf(eJson));
			if (it == idMap.end()) continue;

			Entity parent = it->second;
			auto*  pHier  = registry.try_get<HierarchyComponent>(parent);
			if (!pHier) continue;

			// Clear the children list rebuilt during createEntity — restore exact order
			pHier->children.clear();

			for (const auto& childRef : eJson["children"])
			{
				HE::UUID cid;
				if (!entityRefOf(childRef, cid)) continue;
				auto cit = idMap.find(cid);
				if (cit == idMap.end()) continue;
				Entity child = cit->second;
				pHier->children.push_back(child);
				if (auto* cHier = registry.try_get<HierarchyComponent>(child))
					cHier->parent = parent;
			}
		}
	}

	// ── JSON → Scene ─────────────────────────────────────────────────────────
	// ── The packed cook verdict (project setting "Cook static entities") ─────────
	// An OPTIONAL top-level key, the way levelScript and cells are: a reader that does not know it
	// walks past it, and a scene without it is analysed at its first extract as ever, so no format
	// version moves. What it holds is the VERDICT only: the entities analyzeCookability() cleared,
	// as the 16 bytes of their UUIDs, base64 in one string (the entity ids are what the file keys
	// everything by; entt handles are not stable across a load). Not a matrix, not a bound: the
	// first walk after the load produces those, from a mesh that is resident by then.
	constexpr const char* kCookedStaticKey = "cookedStatic";
	static_assert(sizeof(HE::UUID) == 2 * sizeof(uint64_t), "the packed verdict is the UUIDs' raw bytes");

	// `outSummary`, when given, gets the same population `ids` is drawn from, broken down
	// by blocker reason (HE::summarizeCookability) — the export log's per-scene line
	// (ExportDialogPanel.cpp). Built from this one analyzeCookability() pass, not a second walk.
	void addCookedSeed(HorizonWorld& world, json& scene, HE::CookSummary* outSummary = nullptr)
	{
		auto& registry = world.registry();
		const std::vector<HE::CookEntry> entries = HE::analyzeCookability(registry);
		std::vector<HE::UUID> ids;
		std::vector<HE::CookEntry> candidates;
		if (outSummary) candidates.reserve(entries.size());
		for (const HE::CookEntry& ce : entries)
		{
			// What buildSceneJson wrote is all the load can find again.
			if (!registry.all_of<MeshComponent, NameComponent>(ce.entity) || isEngineGenerated(registry, ce.entity))
				continue;
			if (outSummary) candidates.push_back(ce);
			if (ce.verdict.cookable())
				ids.push_back(entityUuid(registry, ce.entity));
		}
		scene[kCookedStaticKey] = {
			{ "version",  1 },
			{ "cookable", base64Encode(reinterpret_cast<const uint8_t*>(ids.data()), ids.size() * sizeof(HE::UUID)) } };
		if (outSummary) *outSummary = HE::summarizeCookability(candidates, registry);
	}

	// Hands the block the verdict the scene carried. One UUID that does not name an entity of this load,
	// or one without a transform and a mesh, and the whole verdict is dropped: the scene was edited
	// by something that did not know it, and the analysis at the first extract is the safe answer.
	void applyCookedSeed(HorizonWorld& world, const json& packed,
	                     const std::unordered_map<HE::UUID, Entity>& idMap)
	{
		if (!packed.is_object() || packed.value("version", 0) != 1) return;
		const auto it = packed.find("cookable");
		if (it == packed.end() || !it->is_string()) return;
		const std::vector<uint8_t> bytes = base64Decode(it->get_ref<const std::string&>());
		if (bytes.empty() || bytes.size() % sizeof(HE::UUID) != 0) return;

		auto& registry = world.registry();
		std::vector<Entity> cookable;
		cookable.reserve(bytes.size() / sizeof(HE::UUID));
		for (size_t off = 0; off < bytes.size(); off += sizeof(HE::UUID))
		{
			HE::UUID id;
			std::memcpy(&id, bytes.data() + off, sizeof(HE::UUID));
			const auto found = idMap.find(id);
			if (found == idMap.end() || !registry.all_of<TransformComponent, MeshComponent>(found->second))
			{
				HE_LOG_WARN(Serialize, "Scene load: the packed cook verdict does not match the scene; it is ignored");
				return;
			}
			cookable.push_back(found->second);
		}
		HE::seedCookedStatic(registry, std::move(cookable), world.structureEpoch());
	}

	bool applySceneJson(HorizonWorld& world, const json& scene)
	{
		// Level script (scene-wide HorizonCode graph). Load it before the early
		// return so an entity-less scene still restores its script.
		if (scene.contains("levelScript"))
			world.setLevelScriptJson(scene["levelScript"].dump());
		if (const auto cells = scene.find("cells"); cells != scene.end() && cells->is_object())
			world.setCellManifestJson(cells->dump());
		if (const auto head = scene.find("streaming"); head != scene.end() && head->is_object())
			world.setCellHeadJson(head->dump());

		if (!scene.contains("entities")) return true; // empty scene — valid

		// Serialised key (UUID, or a folded legacy handle) → newly created entity.
		std::unordered_map<HE::UUID, Entity> idMap;
		auto& registry = world.registry();

		// ── Pass 1: create entities, set names, apply components ─────────────
		// The root is the entity with no parent, NOT necessarily the first entry:
		// entt's view iterates in reverse-creation order, so the root (created
		// first) is usually serialised LAST. Map that one to the existing root
		// instead of creating a duplicate; mapping by position renamed the root to
		// whatever happened to be first and shredded the hierarchy on every
		// save/load and undo. (#root-by-parent)
		bool rootMapped = false;
		for (auto& eJson : scene["entities"])
		{
			const HE::UUID key  = entityKeyOf(eJson);
			std::string    name = eJson.value("name", "Entity");
			HE::UUID       parentKey;
			const bool     hasParent =
				eJson.contains("parent") && entityRefOf(eJson["parent"], parentKey);

			// Two records claiming one identity is what a bad merge produces. It
			// cannot be repaired here — we do not know which one the references
			// meant — but it must not pass silently, because the symptom otherwise
			// shows up much later as an object parented to the wrong thing.
			if (idMap.find(key) != idMap.end())
			{
				HE_LOG_ERROR(Serialize,
				             "Scene load: two entities share one id (near '%s') — the file is "
				             "damaged, most likely by a merge. The later one is skipped; "
				             "hierarchy around it may be wrong.",
				             name.c_str());
				continue;
			}

			Entity e;
			if (!rootMapped && !hasParent)
			{
				e = world.rootEntity();
				world.renameEntity(e, name);
				rootMapped = true;
			}
			else
				e = world.createEntity(name);

			// Restore the stored identity. Legacy records have none, so those
			// entities keep the id minted at creation and gain a stable one from
			// the next save onward.
			if (hasStoredUuid(eJson)) world.setEntityId(e, key);

			idMap[key] = e;

			if (eJson.contains("components"))
				applyComponents(registry, e, eJson["components"]);
			if (eJson.value("locked", false))
				registry.emplace_or_replace<EditorLockComponent>(e);
		}

		// ── Pass 2: rebuild parent/child links ────────────────────────────────
		rebuildHierarchy(registry, scene, idMap);
		world.noteStructureChanged();

		// Legacy scenes stored Environment/Weather on the World root; move them onto
		// dedicated Sky/Weather entities so the whole engine sees one uniform model.
		world.migrateLegacyRootEnvironment();
		// Scenes written before collectSubtree skipped engine-generated entities can
		// carry frozen terrain chunks that nothing owns any more — drop them.
		world.purgeOrphanedGeneratedEntities();
		// Built-in sun/moon lights aren't serialised — recreate / re-attach them under
		// the Sky entity (or tear down strays when the scene has no sky). Also adopts
		// the ordinary "Sun"/"Moon" copies such a scene file carries.
		world.ensureEnvironmentLights();
		world.markHierarchyDirty();
		// Last, so the epoch it is valid for is the one the world is left at, and the block's
		// listeners only hear what happens after the load.
		if (const auto packed = scene.find(kCookedStaticKey); packed != scene.end())
			applyCookedSeed(world, *packed, idMap);
		return true;
	}

	// Additive variant: creates ALL entities fresh (including the loaded scene's
	// root, which is parented to world.rootEntity() by createEntity). The loaded
	// scene's children are grafted under the existing world root without clearing it.
	bool applyAdditiveJson(HorizonWorld& world, const json& scene,
	                       std::vector<Entity>* outCreated = nullptr,
	                       const SceneSerializer::AdditiveOptions& options = {})
	{
		if (!scene.contains("entities")) return true;

		std::unordered_map<HE::UUID, Entity> idMap;
		auto& registry = world.registry();

		// Pass 1: create all entities fresh (no root remapping).
		//
		// The stored UUIDs are deliberately NOT restored here, for the same reason
		// prefab instantiation does not restore them: an additive load grafts a
		// copy of the scene into a world that may already contain one, and
		// restoring would give both copies the same identities. Each graft keeps
		// the ids minted at creation, so it is a distinct instance.
		//
		// options.preserveIds is the exception, for a load that happens once per
		// file — a streamed cell (HE::CellStreamer). Its entities are destroyed
		// again when the camera moves on, and what refers to them by id (a prefab
		// placement's bindings, a joint, a rig's target) has to find them again
		// when it comes back. The double graft the default exists to prevent is
		// still caught, by asking the world: an id it holds already is not taken
		// over. That entity keeps the fresh id it was created with, which only
		// costs the references to it. The records stay addressed by their stored
		// key below either way, so the hierarchy is rebuilt as the file says.
		size_t      collisions = 0;
		std::string firstCollision;
		// createEntity() lists every new entity at the END of the world root's
		// children. Noted here so the stale entries can be taken out again below
		// without searching the whole list: it can hold a hundred thousand.
		const size_t rootChildrenBefore = registry.get<HierarchyComponent>(world.rootEntity()).children.size();
		for (auto& eJson : scene["entities"])
		{
			const HE::UUID key  = entityKeyOf(eJson);
			std::string    name = eJson.value("name", "Entity");

			// createEntity() parents to world.rootEntity() automatically, which is
			// exactly what the source scene's own root needs too.
			Entity e = world.createEntity(name);

			if (options.preserveIds && hasStoredUuid(eJson) && key != HE::UUID{})
			{
				if (world.findByEntityId(key) == entt::null)
					world.setEntityId(e, key);
				else
				{
					if (collisions == 0) firstCollision = name;
					++collisions;
				}
			}

			idMap[key] = e;
			if (outCreated) outCreated->push_back(e);

			if (eJson.contains("components"))
				applyComponents(registry, e, eJson["components"]);
			// A lock rides along with an additive load — the entity arrives as
			// it was in its own scene — but never with a prefab or the
			// clipboard (serializeSubtree does not write it).
			if (eJson.value("locked", false))
				registry.emplace_or_replace<EditorLockComponent>(e);
		}

		// One line for the whole load, not one per entity: a copied cell file
		// collides on every record it has.
		if (collisions > 0)
		{
			HE_LOG_WARN(Serialize,
			            "Additive load: %zu of %zu entities (the first is '%s') already had their stored "
			            "id in the world and got fresh ones — a second copy of the same scene or cell "
			            "file. What refers to them by id will not find them.",
			            collisions, scene["entities"].size(), firstCollision.c_str());
			if (options.idCollisions) *options.idCollisions += collisions;
		}

		// Pass 2: rebuild hierarchy (only within the newly loaded entities)
		rebuildHierarchy(registry, scene, idMap);

		// createEntity() wrote BOTH sides of the root link for every record, and
		// rebuildHierarchy re-points only `parent`: the world root is not one of the
		// records, so it never cleans up its own children. Left alone, every entity of
		// the load stayed listed under the root as well as under its real parent —
		// walked twice by propagateTransforms (the later visit wins, and which one is
		// later depends on the order of the records), and for a streamed cell, whose
		// entities are destroyed again, a list of dead handles that grew with every
		// load. applyPrefabJson drops them the same way (below, "stale"). The new
		// entities are exactly the tail of the root's list, in the order they were
		// made, so only the tail is looked at.
		//
		// What is left in the tail are the load's tops: entities whose record named
		// no parent that is in the load. They stay under the root, or move under
		// options.attachTo (a cell's later slices go under the cell's root).
		auto& rootChildren = registry.get<HierarchyComponent>(world.rootEntity()).children;
		const Entity attachTo = options.attachTo != entt::null && registry.valid(options.attachTo)
		                        && registry.all_of<HierarchyComponent>(options.attachTo)
		                        && options.attachTo != world.rootEntity()
		                        ? options.attachTo : entt::null;
		size_t kept = std::min(rootChildrenBefore, rootChildren.size());
		for (size_t i = kept; i < rootChildren.size(); ++i)
		{
			const Entity e = rootChildren[i];
			auto& h = registry.get<HierarchyComponent>(e);
			if (h.parent != world.rootEntity()) continue;   // stale: re-parented by rebuildHierarchy
			if (attachTo != entt::null)
			{
				h.parent = attachTo;
				registry.get<HierarchyComponent>(attachTo).children.push_back(e);
			}
			else
				rootChildren[kept++] = e;
		}
		rootChildren.resize(kept);
		world.noteStructureChanged();

		world.purgeOrphanedGeneratedEntities();
		world.ensureEnvironmentLights();
		world.markHierarchyDirty();
		return true;
	}

	// ── Prefab helpers (placed after applyComponents so they can call it) ────
	// Engine-generated children are skipped for the same reason buildSceneJson
	// skips them: they are recreated from their owner (ensureEnvironmentLights, the
	// landscape runtime) on every machine and every load. Writing them into a blob is
	// actively destructive — neither marker component is serialised, so the copy
	// comes back as an ORDINARY entity that its owner no longer manages: a full-
	// intensity "Sun" the day-night pass never dims (which then outshines the real
	// one and steals the shadow-casting slot), or a frozen duplicate of the
	// landscape. And since that copy IS serialisable, it lands in the scene file
	// and multiplies on every further round-trip.
	bool isEngineGenerated(entt::registry& registry, Entity e)
	{
		return registry.all_of<EnvironmentLightComponent>(e) ||
		       HE::isTerrainGenerated(registry, e);
	}

	void collectSubtree(entt::registry& registry, Entity root,
	                    std::vector<Entity>& out)
	{
		if (isEngineGenerated(registry, root)) return;
		out.push_back(root);
		if (auto* hier = registry.try_get<HierarchyComponent>(root))
			for (Entity child : hier->children)
				collectSubtree(registry, child, out);
	}

	json buildSubtreeJson(HorizonWorld& world, Entity root)
	{
		auto& registry = world.registry();

		std::vector<Entity> entities;
		collectSubtree(registry, root, entities);

		std::unordered_map<uint32_t, uint32_t> idMap;
		for (size_t i = 0; i < entities.size(); ++i)
			idMap[static_cast<uint32_t>(entities[i])] = static_cast<uint32_t>(i);

		json scene;
		scene["version"] = "1.1";

		json entArray = json::array();
		for (Entity entity : entities)
		{
			uint32_t seqId = idMap.at(static_cast<uint32_t>(entity));
			std::string name = "Entity";
			if (auto* n = registry.try_get<NameComponent>(entity))
				name = n->name;

			json eJson;
			// The sequential index stays, because it is what makes a prefab file
			// readable and it costs nothing. The UUID next to it is what makes the
			// blob usable for anything but a template.
			//
			// It was missing, and the omission was invisible for as long as this
			// blob was only ever a prefab: instantiating a template deliberately
			// mints fresh identities, so nothing ever read the field. Then
			// collaboration started sending the same blob over the wire with
			// preserveIds=true — "a peer instantiating another peer's new subtree
			// must end up with the SAME identities, because every later edit
			// travels addressed by them" — and there was nothing to preserve.
			// entityKeyOf fell back to legacyKey(seqId), so the receiver stamped
			// {hi:0, lo:1}, {hi:0, lo:2} … onto the children. Wire ids are taken
			// from uuid.lo, so those children answered to ids 1 and 2 on one
			// machine and to their real uuids on the other: moving an arm of a
			// replicated prefab moved nothing on the far side, deleting it deleted
			// nothing, and two received prefabs gave one editor two entities both
			// claiming id 1 — which then went into its scene file.
			eJson["uuid"] = uuidToJson(entityUuid(registry, entity));
			eJson["id"]   = seqId;
			eJson["name"] = name;

			if (auto* hier = registry.try_get<HierarchyComponent>(entity))
			{
				// Links by UUID for the same reason, since entityKeyOf now answers
				// with one: a map keyed by UUID cannot be searched with an ordinal,
				// so leaving these as seqIds would have restored no hierarchy at all.
				//
				// The parent is still written ONLY when it is inside this subtree,
				// which is the one place this must not copy the whole-scene path.
				// There the parentless record IS the root and maps onto the world
				// root; here the root's real parent lives outside the blob, and
				// naming it would make applyPrefabJson see every record as having a
				// parent, find no root, and return null — every prefab in the
				// project silently refusing to instantiate.
				if (hier->parent != entt::null &&
				    idMap.find(static_cast<uint32_t>(hier->parent)) != idMap.end())
				{
					eJson["parent"] = uuidToJson(entityUuid(registry, hier->parent));
				}
				json children = json::array();
				for (Entity child : hier->children)
				{
					if (idMap.find(static_cast<uint32_t>(child)) == idMap.end())
						continue;   // engine-generated, or otherwise not in this blob
					children.push_back(uuidToJson(entityUuid(registry, child)));
				}
				if (!children.empty())
					eJson["children"] = std::move(children);
			}

			json comps = serializeComponents(registry, entity);
			if (!comps.is_null())
				eJson["components"] = std::move(comps);

			entArray.push_back(std::move(eJson));
		}
		scene["entities"] = std::move(entArray);
		return scene;
	}

	Entity applyPrefabJson(HorizonWorld& world, const json& scene, Entity prefabParent,
	                       bool preserveIds = false,
	                       std::vector<PrefabInstanceComponent::Binding>* outBindings = nullptr)
	{
		if (!scene.contains("entities")) return entt::null;

		std::unordered_map<HE::UUID, Entity> idMap;
		auto& registry = world.registry();
		Entity prefabRoot = entt::null;

		// A prefab is a template, so the ids minted by createEntity are kept and
		// nothing is restored from the blob. That is what makes the same prefab
		// inserted twice produce two entities with two identities rather than one
		// identity claimed twice.
		//
		// `preserveIds` is the one sanctioned exception, for collaboration: a
		// peer instantiating another peer's newly created subtree must end up
		// with the SAME identities, because every later edit to those entities
		// travels addressed by them. It cannot collide the way a double prefab
		// drop would — the subtree exists on the wire exactly once.
		for (auto& eJson : scene["entities"])
		{
			const HE::UUID key  = entityKeyOf(eJson);
			std::string    name = eJson.value("name", "Entity");
			HE::UUID       parentKey;
			const bool     hasParent =
				eJson.contains("parent") && entityRefOf(eJson["parent"], parentKey);

			Entity e = world.createEntity(name);
			if (preserveIds && (key.hi != 0 || key.lo != 0))
				registry.emplace_or_replace<EntityIdComponent>(e, EntityIdComponent{ key });
			idMap[key] = e;

			if (!hasParent)
				prefabRoot = e;

			if (eJson.contains("components"))
				applyComponents(registry, e, eJson["components"]);
		}

		if (prefabRoot == entt::null) return entt::null;

		rebuildHierarchy(registry, scene, idMap);

		// ── Prefab instances inside the blob ─────────────────────────────────
		// A record that carries a PrefabInstanceComponent was itself a placement
		// when it was captured — this blob is a duplicate, a paste, an undo
		// entry's redo, a peer's copy, or a template the tool patched a link
		// into. Its bindings name the entities of the placement it was captured
		// FROM, i.e. this blob's record keys, and those were just re-minted (or
		// kept, under preserveIds, in which case this is the identity). Pointed
		// at the entities this call made, so a duplicate binds to ITS children.
		// A binding whose instance is not in the blob is kept as it is: it
		// records a child deleted from the placement, and the deletion is part of
		// what was copied. Every record is checked, not just the root — a nested
		// placement is an instance of its own.
		for (const auto& entry : idMap)
		{
			Entity e = entry.second;
			auto* inst = registry.try_get<PrefabInstanceComponent>(e);
			if (!inst) continue;
			for (auto& b : inst->bindings)
			{
				auto hit = idMap.find(b.instanceEntity);
				if (hit != idMap.end())
					b.instanceEntity = entityUuid(registry, hit->second);
			}
		}

		// For a caller that is placing a template (viewport drop): which record
		// became which entity, in record order, so it can write the bindings of
		// the instance it is about to stamp on the root. Template side = the
		// record's uuid, which is what the asset will still call it tomorrow. A
		// legacy blob whose records carry no uuid has nothing stable to bind to
		// — its keys are ordinals that the next re-save renumbers — so those
		// records are left unbound rather than bound to a number.
		if (outBindings)
		{
			outBindings->clear();
			for (auto& eJson : scene["entities"])
			{
				if (!eJson.contains("uuid")) continue;
				const HE::UUID key = entityKeyOf(eJson);
				auto hit = idMap.find(key);
				if (hit == idMap.end()) continue;
				outBindings->push_back({ key, entityUuid(registry, hit->second) });
			}
		}

		// createEntity() writes BOTH sides of the root link — the new entity's
		// `parent` and the root's `children` entry. rebuildHierarchy then re-points
		// `parent` at the authored parent, but it never touches the root's list,
		// because the World root is not one of the blob's records and so never turns
		// up in idMap. A full scene load has no such gap: there the parentless record
		// maps ONTO world.rootEntity(), whose child list is cleared and restored like
		// any other parent's.
		//
		// Left alone, every non-root prefab entity stays listed under the root as well
		// as under its real parent: it shows up twice in the Outliner, the renderer
		// walks it through a transform chain the author never built, and the double
		// link is written into the .hescene on the next save. So drop the stale
		// entries — the ones this call created that no longer call the root their
		// parent. Anything that kept the root as its parent (the prefab root itself, a
		// child whose authored link a damaged blob failed to restore) stays put, so
		// nothing is ever orphaned into a list-less limbo.
		std::vector<Entity> stale;
		for (const auto& [key, e] : idMap)
		{
			(void)key;
			const auto* h = registry.try_get<HierarchyComponent>(e);
			if (h && h->parent != world.rootEntity())
				stale.push_back(e);
		}
		if (!stale.empty())
			if (auto* rootHier = registry.try_get<HierarchyComponent>(world.rootEntity()))
			{
				auto& rc = rootHier->children;
				rc.erase(std::remove_if(rc.begin(), rc.end(), [&stale](Entity e)
				         {
				             return std::find(stale.begin(), stale.end(), e) != stale.end();
				         }),
				         rc.end());
			}

		Entity targetParent = (prefabParent != entt::null) ? prefabParent : world.rootEntity();
		world.reparentEntity(prefabRoot, targetParent);
		world.noteStructureChanged();   // rebuildHierarchy and the stale cleanup above rewired links
		world.markHierarchyDirty();
		return prefabRoot;
	}

	// ── Scene key → component type, ONE list for the two inverses of an
	// applyComponents block ─────────────────────────────────────────────────
	// Hand-maintained like isKnownComponentKey, and for the same reason there is
	// no compiler tying it to the load path. tests/test_scene_serializer walks a
	// world carrying every component and asserts that removing each key the save
	// path writes really takes the component away, and that resetting it puts
	// the defaults back — a key missing here fails those tests, not a user's
	// propagation silently. An X-macro rather than two tables so that the remove
	// path and the reset path can never know different keys. The last entry is
	// the "Active" switch: in the list so a prefab sync can take it away (the
	// template switched the entity back on); resetComponentForKey skips it,
	// because a tag has no values to put back.
#define HE_SCENE_COMPONENT_KEYS(X) \
	X("transform",           TransformComponent) \
	X("transform2d",         Transform2DComponent) \
	X("mesh",                MeshComponent) \
	X("material",            MaterialComponent) \
	X("camera",              CameraComponent) \
	X("movement",            MovementComponent) \
	X("network",             NetworkComponent) \
	X("cameraRig",           CameraRigComponent) \
	X("light",               LightComponent) \
	X("decal",               DecalComponent) \
	X("rope",                RopeComponent) \
	X("spline",              SplineComponent) \
	X("trail",               TrailComponent) 	X("waterObstacle",       WaterObstacleComponent) \
	X("rigidbody",           RigidBodyComponent) \
	X("collider",            ColliderComponent) \
	X("joint",               JointComponent) \
	X("characterController", CharacterControllerComponent) \
	X("saveState",           SaveStateComponent) 	X("streaming",           StreamingComponent) \
	X("landscapeWorld",      LandscapeWorldComponent) \
	X("landscapeStamp",      LandscapeStampComponent) \
	X("prefab",              PrefabInstanceComponent) \
	X("script",              ScriptComponent) \
	X("environment",         EnvironmentComponent) \
	X("weather",             WeatherComponent) \
	X("terrain",             TerrainComponent) \
	X("audiosource",         AudioSourceComponent) \
	X("audiolistener",       AudioListenerComponent) \
	X("particlesystem",      ParticleSystemComponent) \
	X("skeletalmesh",        SkeletalMeshComponent) \
	X("animator",            AnimatorComponent) \
	X("animatorblend",       AnimatorBlendComponent) \
	X("animationlayers",     AnimationLayerComponent) \
	X("rootmotion",          RootMotionComponent) \
	X("ik",                  IkComponent) \
	X("propertyanimator",    PropertyAnimatorComponent) \
	X("sequenceplayer",      SequencePlayerComponent) \
	X("navmesh",            NavMeshComponent) \
	X("navagent",            NavAgentComponent) \
	X("foliage",             FoliageComponent) \
	X("animstatemachine",    AnimatorStateMachineComponent) \
	X("lod",                 LODComponent) \
	X("uicanvas",            UICanvasComponent) \
	X("uielement",           UIElementComponent) \
	X("uitext",              UITextComponent) \
	X("uiimage",             UIImageComponent) \
	X("uibutton",            UIButtonComponent) \
	X("worldwidget",         WorldWidgetComponent) \
	X("inactive",            InactiveComponent) \
	X("tags",                TagComponent) \
	X("mobility",            MobilityComponent)

	bool removeComponentForKey(entt::registry& registry, Entity entity, const std::string& key)
	{
#define HE_REMOVE_FOR_KEY(k, T) \
		if (key == k) return registry.remove<T>(entity) > 0;
		HE_SCENE_COMPONENT_KEYS(HE_REMOVE_FOR_KEY)
#undef HE_REMOVE_FOR_KEY
		return false;
	}

	// Put a component the entity ALREADY carries back to a freshly constructed
	// one — the Details panel's "Reset to Default". Not an add: an entity
	// without the component is left alone (false), so a reset can never turn
	// into an unasked-for Add Component. "prefab" is refused: the instance link
	// and its bindings are identity, not values, and a default-constructed one
	// would cut the placement off from its asset. A tag ("inactive") has no
	// values and reports false as well.
	bool resetComponentForKey(entt::registry& registry, Entity entity, const std::string& key)
	{
		if (key == "prefab" || key == "inactive") return false;
#define HE_RESET_FOR_KEY(k, T) \
		if (key == k) \
		{ \
			if (!registry.all_of<T>(entity)) return false; \
			registry.replace<T>(entity, T{}); \
			return true; \
		}
		HE_SCENE_COMPONENT_KEYS(HE_RESET_FOR_KEY)
#undef HE_RESET_FOR_KEY
		return false;
	}

	// Take away every component the entity carries whose key `comps` lacks —
	// the half of a whole-state write that applyComponents (an update) never
	// does. The one key the save path leaves out on purpose is honoured here
	// too: a terrain's MeshComponent is generated, serializeComponents skips it,
	// and its absence from a terrain's state means nothing.
	void removeComponentsAbsentFrom(entt::registry& registry, Entity entity, const json& comps)
	{
		const bool terrain = registry.all_of<TerrainComponent>(entity);
#define HE_REMOVE_ABSENT(k, T) \
		if (registry.all_of<T>(entity) && !comps.contains(k) && \
		    !(terrain && std::string_view(k) == "mesh")) \
			registry.remove<T>(entity);
		HE_SCENE_COMPONENT_KEYS(HE_REMOVE_ABSENT)
#undef HE_REMOVE_ABSENT
	}
#undef HE_SCENE_COMPONENT_KEYS

	// ── Prefab propagation ───────────────────────────────────────────────────
	// The keys propagation never writes. "prefab" is the instance's own link
	// (or, on a child, a nested instance's — either way its bindings name
	// entities of THIS placement and the template's would not), and the root's
	// "transform" is where the placement stands, by the convention the
	// component header states.
	bool isPropagatedKey(const std::string& key, bool isRoot)
	{
		if (key == "prefab") return false;
		if (isRoot && key == "transform") return false;
		return true;
	}

	// The display name, addressed the way the single-entity path already
	// spells it, so an override can protect a rename like any component.
	constexpr const char* kNameKey = "__name";

	// Any override on this component of this record — whole or per-property.
	// A property override on a component the template DROPPED still means a
	// human authored something in it, so the component stays.
	bool anyOverrideOn(const PrefabInstanceComponent& inst, const HE::UUID& templateEntity,
	                   const std::string& component)
	{
		for (const auto& o : inst.overrides)
			if (o.templateEntity == templateEntity && o.component == component) return true;
		return false;
	}
	// Any override at all on this record — what decides whether an entity whose
	// record the asset lost is the asset's to take or was made this placement's.
	bool anyOverrideOnRecord(const PrefabInstanceComponent& inst, const HE::UUID& templateEntity)
	{
		for (const auto& o : inst.overrides)
			if (o.templateEntity == templateEntity) return true;
		return false;
	}

	// The components block of a record, or an empty object for a record without.
	const json& componentsOf(const json& record)
	{
		static const json kEmpty = json::object();
		auto it = record.find("components");
		return (it != record.end() && it->is_object()) ? *it : kEmpty;
	}

	// ── Legacy adoption: an instance that has no bindings ────────────────────
	// Every placement made before the table existed. Bound by structure — the
	// parentless record is the root; a child record is matched to a child of
	// its parent's counterpart by name when that name is unique on both sides —
	// and every difference between the adopted entity and its record is
	// recorded as a whole-component override, so the first sync changes
	// nothing a human can see. A record with no unambiguous counterpart is bound
	// to the NULL uuid, which reads as "no counterpart in this placement"
	// (same as deleted here): it is neither created nor looked for again. That
	// is the conservative reading — a child added to the asset after such a
	// placement does not reach it, and the instance can be re-placed if it
	// should — chosen over creating it, which would duplicate every child the
	// name match could not settle.
	void adoptLegacyInstance(HorizonWorld& world, Entity root, PrefabInstanceComponent& work,
	                         const std::vector<const json*>& records, const HE::UUID& templateRoot,
	                         SceneSerializer::PrefabSyncReport& rep)
	{
		auto& registry = world.registry();
		auto isBoundEntity = [&](const HE::UUID& id) { return work.templateOf(id) != HE::UUID{}; };

		for (const json* r : records)
		{
			const HE::UUID key    = entityKeyOf(*r);
			const bool     isRoot = (key == templateRoot);
			Entity e = entt::null;
			if (isRoot)
				e = root;
			else
			{
				HE::UUID parentKey;
				auto pit = r->find("parent");
				if (pit == r->end() || !entityRefOf(*pit, parentKey)) { work.bindings.push_back({ key, {} }); continue; }
				const Entity parentE = world.findByEntityId(work.instanceOf(parentKey));
				const std::string name = r->value("name", "Entity");
				// Unique among the record's siblings: a second record of the same
				// name under the same parent makes the match a guess.
				size_t sameNameRecords = 0;
				for (const json* s : records)
				{
					HE::UUID sp;
					auto spit = s->find("parent");
					if (spit != s->end() && entityRefOf(*spit, sp) && sp == parentKey &&
					    s->value("name", "Entity") == name)
						++sameNameRecords;
				}
				Entity match = entt::null;
				size_t sameNameChildren = 0;
				if (parentE != entt::null && sameNameRecords == 1)
					if (auto* h = registry.try_get<HierarchyComponent>(parentE))
						for (Entity c : h->children)
						{
							auto* n = registry.try_get<NameComponent>(c);
							if (!n || n->name != name) continue;
							if (isBoundEntity(entityUuid(registry, c))) continue;
							++sameNameChildren;
							match = c;
						}
				if (sameNameChildren == 1) e = match;
			}

			if (e == entt::null)
			{
				work.bindings.push_back({ key, {} });
				continue;
			}
			work.bindings.push_back({ key, entityUuid(registry, e) });

			// What differs is what the human (or an older asset) authored here.
			const json& tComps = componentsOf(*r);
			const json  iComps = serializeComponents(registry, e);
			auto adopt = [&](const std::string& k)
			{
				if (work.setOverride(key, k)) ++rep.overridesAdopted;
			};
			for (const auto& [k, block] : tComps.items())
			{
				if (!isPropagatedKey(k, isRoot)) continue;
				auto cur = iComps.find(k);
				if (cur == iComps.end() || *cur != block) adopt(k);
			}
			for (const auto& item : iComps.items())
			{
				const std::string& k = item.key();
				if (!isPropagatedKey(k, isRoot)) continue;
				if (!tComps.contains(k)) adopt(k);
			}
			const auto* n = registry.try_get<NameComponent>(e);
			if (n && n->name != r->value("name", "Entity")) adopt(kNameKey);
		}
	}
} // namespace

// Serialisation failures used to be a bare `return false` — the caller (editor
// save, PIE snapshot, packaged startup) then reported a generic "failed" with no
// idea whether the file was missing, unreadable, or simply malformed. Every exit
// path below says which one it was and for which file.
namespace
{
    size_t sceneEntityCount(const json& scene)
    {
        auto it = scene.find("entities");
        return (it != scene.end() && it->is_array()) ? it->size() : 0u;
    }
}

// Every key applyComponents restores, plus the entity-level extras that ride
// inside the same object on the single-entity (collaboration) path.
//
// This list is written out by hand and there is no compiler check tying it to
// the save or load path — a component wired into BOTH still shows up as
// "unknown" until someone remembers this. The failure is quiet in the worst
// way: the load works fine, but the log claims data was dropped, and a warning
// that cries wolf is a warning people stop reading. tests/test_scene_serializer
// walks a world carrying every component and asserts this covers each key.
// The scene format's own base64, handed out rather than copied — see the header.
// Thin forwards on purpose: the implementation stays the one above that the
// writer and the loader both call, so an outside caller cannot end up encoding
// with a second one.
std::string SceneSerializer::encodeBase64(const uint8_t* data, size_t len)
{
	return base64Encode(data, len);
}

std::vector<uint8_t> SceneSerializer::decodeBase64(const std::string& s)
{
	return base64Decode(s);
}

bool SceneSerializer::isKnownComponentKey(const std::string& key)
{
	static const std::unordered_set<std::string> kKnown = {
		"animationlayers", "animator", "animatorblend", "animstatemachine",
		// "rootmotion" was written and read for a while without ever being listed
		// here, so every scene carrying it logged "unknown component — it is being
		// dropped on load" while loading it perfectly well. Exactly the noise the
		// comment on this function warns about, found while adding the line above.
		"rootmotion",
		// Same story as rootmotion: "ik" was written and read without being
		// listed, found while wiring removeComponentByKey to the same table.
		"ik",
		"audiolistener",
		"audiosource", "camera", "cameraRig", "characterController", "collider",
		"movement",
		// Gameplay replication (NetworkComponent): the entity's interest radius
		// and anti-cheat speed limits, not its session-assigned net id.
		"network",
		"decal", "environment", "foliage", "joint", "light", "lod", "material", "mesh",
		"navagent", "navmesh", "particlesystem",
		// The world-scale tile landscape (LandscapeWorldComponent, Thema 326).
		"landscapeWorld", "landscapeStamp",
		// Which prefab an entity was instantiated from (PrefabInstanceComponent).
		"prefab",
		"propertyanimator",
		"rigidbody", "rope", "saveState", "script", "sequenceplayer", "skeletalmesh", "spline",
		// Where the entity lives in a split scene (StreamingComponent).
		"streaming",
		"terrain",
		"trail",
		// Foam where the water runs past the entity (WaterObstacleComponent).
		"waterObstacle",
		"transform", "transform2d", "uibutton", "uicanvas", "uielement",
		"uiimage", "uitext", "weather", "worldwidget",
		// The "Active" switch, off (InactiveComponent) — an empty object.
		"inactive",
		// Static/Movable (MobilityComponent) — "static" or "movable".
		"mobility",
		// The entity's tags (TagComponent) — a sorted list of strings.
		"tags",
		// Not a component: serializeEntityComponents carries the display name
		// in the same object, because a rename would otherwise be the one edit
		// the component-sync path drops.
		"__name",
	};
	return kKnown.count(key) > 0;
}

bool SceneSerializer::save(const HorizonWorld& world,
                            const std::filesystem::path& path,
                            SerializeFormat format) {
    if (format == SerializeFormat::JSON)   return saveJSON(world, path);
    if (format == SerializeFormat::Binary) return saveBinary(world, path);
    HE_LOG_ERROR(Serialize, "Scene save to '%s': unknown format %d",
                 path.string().c_str(), static_cast<int>(format));
    return false;
}

namespace {

// The whole file in one sized read. nlohmann parses an std::istream one
// character at a time through the streambuf, and an istreambuf_iterator range
// grows its vector by doubling; parsing from one contiguous buffer is what took
// the scene load down in Thema 153 (docs/world-streaming-baseline-2026-10-06.md).
template<typename Buffer>
bool readWholeFile(const std::filesystem::path& path, Buffer& out)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) return false;
    const std::streamoff end = in.tellg();
    if (end < 0) return false;
    out.resize(static_cast<size_t>(end));
    in.seekg(0, std::ios::beg);
    if (end > 0 && !in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(end)))
        return false;
    return true;
}

// A parsed 200k-entity scene is millions of json nodes, and freeing them at the
// end of the load cost the main thread ~11 % of it. A worker frees them instead;
// nothing else refers to the tree once the world is built.
void releaseOnWorker(json&& tree)
{
    auto holder = std::make_shared<json>(std::move(tree));
    globalPool().post([holder]() mutable { holder.reset(); }, "SceneJsonRelease", 1,
                      HE::JobPriority::Low);
}

} // namespace

bool SceneSerializer::load(HorizonWorld& world,
                            const std::filesystem::path& path,
                            SerializeFormat format) {
    if (format == SerializeFormat::JSON)   return loadJSON(world, path);
    if (format == SerializeFormat::Binary) return loadBinary(world, path);
    HE_LOG_ERROR(Serialize, "Scene load from '%s': unknown format %d",
                 path.string().c_str(), static_cast<int>(format));
    return false;
}

bool SceneSerializer::loadAdditive(HorizonWorld& world,
                                    const std::filesystem::path& path,
                                    SerializeFormat format,
                                    std::vector<Entity>* outCreated)
{
    HE_LOG_SLOW_SCOPE(Serialize, 100.0, "SceneSerializer::loadAdditive");
    if (format == SerializeFormat::Binary)
    {
        std::vector<uint8_t> bytes;
        if (!readWholeFile(path, bytes))
        {
            HE_LOG_ERROR(Serialize, "Additive scene load: cannot open '%s'", path.string().c_str());
            return false;
        }
        json scene = HE::parseSceneCbor(bytes);
        if (scene.is_discarded())
        {
            HE_LOG_ERROR(Serialize, "Additive scene load: '%s' is not valid CBOR (%zu bytes)",
                         path.string().c_str(), bytes.size());
            return false;
        }
        std::vector<uint8_t>().swap(bytes);
        HE_LOG_INFO(Serialize, "Additive scene load (binary): '%s', %zu entity/-ies",
                    path.string().c_str(), sceneEntityCount(scene));
        const bool ok = applyAdditiveJson(world, scene, outCreated);
        releaseOnWorker(std::move(scene));
        return ok;
    }
    // Default: JSON
    std::string text;
    if (!readWholeFile(path, text))
    {
        HE_LOG_ERROR(Serialize, "Additive scene load: cannot open '%s'", path.string().c_str());
        return false;
    }
    json scene = HE::parseSceneText(text);
    if (scene.is_discarded())
    {
        HE_LOG_ERROR(Serialize, "Additive scene load: '%s' is not valid JSON", path.string().c_str());
        return false;
    }
    std::string().swap(text);
    HE_LOG_INFO(Serialize, "Additive scene load (JSON): '%s', %zu entity/-ies",
                path.string().c_str(), sceneEntityCount(scene));
    const bool ok = applyAdditiveJson(world, scene, outCreated);
    releaseOnWorker(std::move(scene));
    return ok;
}

bool SceneSerializer::loadAdditiveFromMemory(HorizonWorld& world,
                                             const std::vector<uint8_t>& data,
                                             std::vector<Entity>* outCreated)
{
    json scene = HE::parseSceneCbor(data);
    if (scene.is_discarded())
    {
        HE_LOG_ERROR(Serialize, "Additive scene load from memory: not valid CBOR (%zu bytes)",
                     data.size());
        return false;
    }
    const bool ok = applyAdditiveJson(world, scene, outCreated);
    releaseOnWorker(std::move(scene));
    return ok;
}

bool SceneSerializer::loadAdditiveFromJson(HorizonWorld& world, const json& scene,
                                           std::vector<Entity>* outCreated)
{
    if (!scene.is_object()) return false;
    return applyAdditiveJson(world, scene, outCreated);
}

bool SceneSerializer::loadAdditiveFromJson(HorizonWorld& world, const json& scene,
                                           std::vector<Entity>* outCreated,
                                           const AdditiveOptions& options)
{
    if (!scene.is_object()) return false;
    return applyAdditiveJson(world, scene, outCreated, options);
}

std::vector<json> SceneSerializer::sliceForAdditiveLoad(json&& scene, size_t maxEntities)
{
    const auto whole = [&scene]()
    {
        std::vector<json> one;
        one.push_back(std::move(scene));
        return one;
    };
    const auto found = scene.is_object() ? scene.find("entities") : json::iterator{};
    if (maxEntities == 0 || !scene.is_object() || found == scene.end() || !found->is_array()
        || found->size() <= maxEntities)
        return whole();
    json&        records = *found;
    const size_t n       = records.size();

    // Every record by its key, and the one record without a parent: the cell's root.
    // "Parent" is read the way the loader reads it (entityRefOf), so a record the
    // loader would treat as parentless is the one found here.
    std::unordered_map<HE::UUID, size_t> at;
    at.reserve(n);
    size_t rootAt = n;
    for (size_t i = 0; i < n; ++i)
    {
        const json& r = records[i];
        if (!r.is_object()) return whole();
        if (!at.emplace(entityKeyOf(r), i).second) return whole();   // two records, one identity: the loader reports it
        HE::UUID parentKey;
        const auto p = r.find("parent");
        if (p != r.end() && entityRefOf(*p, parentKey)) continue;
        if (rootAt != n) return whole();                             // two roots
        rootAt = i;
    }
    if (rootAt == n) return whole();

    // The subtrees under the root, in the order of its `children`, each in pre-order
    // (a record before its descendants; the order among a record's own children is
    // their `children` array, which the loader restores whatever order they are made
    // in). Walked through `children` like rebuildHierarchy does, not through `parent`:
    // what the loader would link is what is cut here.
    std::vector<uint8_t> seen(n, 0);
    seen[rootAt] = 1;
    size_t reached = 1;
    std::vector<std::vector<size_t>> tops;
    const auto rootKids = records[rootAt].find("children");
    if (rootKids == records[rootAt].end() || !rootKids->is_array()) return whole();
    std::vector<size_t> stack;
    for (const json& ref : *rootKids)
    {
        HE::UUID key;
        if (!entityRefOf(ref, key)) continue;
        const auto top = at.find(key);
        if (top == at.end()) continue;                               // a link into nowhere: the loader skips it too
        if (seen[top->second]) return whole();                       // listed twice
        std::vector<size_t> subtree;
        stack.assign(1, top->second);
        while (!stack.empty())
        {
            const size_t i = stack.back();
            stack.pop_back();
            if (seen[i]) return whole();                             // a record with two parents, or a cycle
            seen[i] = 1;
            ++reached;
            subtree.push_back(i);
            const auto kids = records[i].find("children");
            if (kids == records[i].end() || !kids->is_array()) continue;
            // Pushed back to front, so the first child is popped first.
            for (auto k = kids->end(); k != kids->begin();)
            {
                --k;
                HE::UUID childKey;
                if (!entityRefOf(*k, childKey)) continue;
                const auto child = at.find(childKey);
                if (child != at.end()) stack.push_back(child->second);
            }
        }
        tops.push_back(std::move(subtree));
    }
    // A record the root does not reach would be left under the world root by the
    // whole load; it cannot be reproduced in slices, so the cell is not cut.
    if (reached != n) return whole();

    // What is cut whole is a subtree, or a run of subtrees that refer to one another
    // (the ref hull, Thema 164 step 3a): the splitter names those in the cell's
    // "streaming" head ("clusters", lists of the ids of the subtrees' tops) and writes
    // them side by side, so a cluster is a run of tops in `tops`. Cut in two slices it
    // would have a frame in which a joint's partner, or the other half of a rope, is not
    // in the world yet. A run is only ever formed from tops that stand next to each
    // other, which keeps the order of the whole load. No head, no clusters: as before.
    std::unordered_map<HE::UUID, size_t> clusterOf;
    if (const auto head = scene.find("streaming"); head != scene.end() && head->is_object())
        if (const auto lists = head->find("clusters"); lists != head->end() && lists->is_array())
            for (size_t c = 0; c < lists->size(); ++c)
            {
                if (!(*lists)[c].is_array()) continue;
                for (const json& ref : (*lists)[c])
                {
                    HE::UUID key;
                    if (entityRefOf(ref, key)) clusterOf[key] = c;
                }
            }
    if (!clusterOf.empty())
    {
        std::vector<std::vector<size_t>> together;
        together.reserve(tops.size());
        size_t previous = SIZE_MAX;
        for (std::vector<size_t>& subtree : tops)
        {
            const auto in      = clusterOf.find(entityKeyOf(records[subtree.front()]));
            const size_t group = in != clusterOf.end() ? in->second : SIZE_MAX;
            if (group != SIZE_MAX && group == previous)
                together.back().insert(together.back().end(), subtree.begin(), subtree.end());
            else
                together.push_back(std::move(subtree));
            previous = group;
        }
        tops = std::move(together);
    }

    std::vector<json> slices;
    slices.reserve(2 + n / maxEntities);
    {
        json first;
        first["entities"] = json::array({ std::move(records[rootAt]) });
        slices.push_back(std::move(first));
    }
    json   packed = json::array();
    size_t inPack = 0;
    const auto flush = [&]()
    {
        if (inPack == 0) return;
        json slice;
        slice["entities"] = std::move(packed);
        slices.push_back(std::move(slice));
        packed = json::array();
        inPack = 0;
    };
    for (const std::vector<size_t>& subtree : tops)
    {
        // A subtree that does not fit what is packed so far starts the next slice;
        // one that is larger than a slice by itself gets one to itself.
        if (inPack > 0 && inPack + subtree.size() > maxEntities) flush();
        for (const size_t i : subtree) packed.push_back(std::move(records[i]));
        inPack += subtree.size();
    }
    flush();
    return slices;
}

// ── JSON ──────────────────────────────────────────────────────────────────────
bool SceneSerializer::saveJSON(const HorizonWorld& world, const std::filesystem::path& path)
{
    HE_LOG_SLOW_SCOPE(Serialize, 100.0, "SceneSerializer::saveJSON");
    // Mutable access needed for registry views — safe during serialisation
    json scene = buildSceneJson(const_cast<HorizonWorld&>(world));

    std::ofstream out(path);
    if (!out.is_open())
    {
        HE_LOG_ERROR(Serialize, "Scene save: cannot open '%s' for writing", path.string().c_str());
        return false;
    }
    out << scene.dump(4);
    if (!out.good())
    {
        HE_LOG_ERROR(Serialize, "Scene save: write to '%s' failed (disk full or read-only?)",
                     path.string().c_str());
        return false;
    }
    HE_LOG_INFO(Serialize, "Scene saved (JSON): '%s', %zu entity/-ies",
                path.string().c_str(), sceneEntityCount(scene));
    return true;
}

namespace
{
std::mutex                  g_lastLoadMutex;
SceneSerializer::LoadTiming g_lastLoad;

void recordLoadTiming(size_t entities, double parseMs, double buildMs, bool binary,
                      const std::filesystem::path& path)
{
    std::lock_guard<std::mutex> lock(g_lastLoadMutex);
    g_lastLoad = { entities, parseMs, buildMs, binary, path.string() };
}
} // namespace

SceneSerializer::LoadTiming SceneSerializer::lastLoadTiming()
{
    std::lock_guard<std::mutex> lock(g_lastLoadMutex);
    return g_lastLoad;
}

bool SceneSerializer::loadJSON(HorizonWorld& world, const std::filesystem::path& path)
{
    HE_LOG_SLOW_SCOPE(Serialize, 100.0, "SceneSerializer::loadJSON");

    // Parse and build are timed apart because they scale differently with the
    // entity count, and the world-streaming baseline (Thema 153) needs to know
    // which of the two a large scene actually waits on. parseMs includes the read.
    using Clock = std::chrono::steady_clock;
    const Clock::time_point t0 = Clock::now();
    std::string text;
    if (!readWholeFile(path, text))
    {
        HE_LOG_ERROR(Serialize, "Scene load: cannot open '%s'", path.string().c_str());
        return false;
    }
    json scene = HE::parseSceneText(text);
    if (scene.is_discarded())
    {
        HE_LOG_ERROR(Serialize, "Scene load: '%s' is not valid JSON", path.string().c_str());
        return false;
    }
    std::string().swap(text);
    const Clock::time_point t1 = Clock::now();

    const size_t entityCount = sceneEntityCount(scene);
    HE_LOG_INFO(Serialize, "Scene loaded (JSON): '%s', %zu entity/-ies",
                path.string().c_str(), entityCount);
    const bool ok = applySceneJson(world, scene);
    const Clock::time_point t2 = Clock::now();
    releaseOnWorker(std::move(scene));
    const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
    HE_LOG_INFO(Serialize, "SceneLoadTiming: entities=%zu parseMs=%.2f buildMs=%.2f",
                entityCount, ms(t1 - t0), ms(t2 - t1));
    recordLoadTiming(entityCount, ms(t1 - t0), ms(t2 - t1), false, path);
    return ok;
}

// ── In-memory snapshots (CBOR) ────────────────────────────────────────────────
bool SceneSerializer::saveToMemory(const HorizonWorld& world, std::vector<uint8_t>& out, bool packCookVerdict,
                                    HE::CookSummary* outCookSummary)
{
    json scene = buildSceneJson(const_cast<HorizonWorld&>(world));
    if (packCookVerdict) addCookedSeed(const_cast<HorizonWorld&>(world), scene, outCookSummary);
    out = json::to_cbor(scene);
    HE_LOG_DEBUG(Serialize, "Scene snapshot to memory: %zu entity/-ies, %zu byte(s)",
                 sceneEntityCount(scene), out.size());
    return true;
}

bool SceneSerializer::loadFromMemory(HorizonWorld& world, const std::vector<uint8_t>& data)
{
    json scene = HE::parseSceneCbor(data);
    if (scene.is_discarded())
    {
        HE_LOG_ERROR(Serialize, "Scene restore from memory: not valid CBOR (%zu bytes)", data.size());
        return false;
    }
    HE_LOG_DEBUG(Serialize, "Scene restored from memory: %zu entity/-ies", sceneEntityCount(scene));
    const bool ok = applySceneJson(world, scene);
    releaseOnWorker(std::move(scene));
    return ok;
}

// ── Binary (CBOR encoding of the identical JSON structure) ───────────────────
bool SceneSerializer::saveBinary(const HorizonWorld& world, const std::filesystem::path& path)
{
    HE_LOG_SLOW_SCOPE(Serialize, 100.0, "SceneSerializer::saveBinary");
    json scene = buildSceneJson(const_cast<HorizonWorld&>(world));
    const std::vector<uint8_t> cbor = json::to_cbor(scene);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
    {
        HE_LOG_ERROR(Serialize, "Scene save: cannot open '%s' for writing", path.string().c_str());
        return false;
    }
    out.write(reinterpret_cast<const char*>(cbor.data()),
              static_cast<std::streamsize>(cbor.size()));
    if (!out.good())
    {
        HE_LOG_ERROR(Serialize, "Scene save: write to '%s' failed after %zu byte(s)",
                     path.string().c_str(), cbor.size());
        return false;
    }
    HE_LOG_INFO(Serialize, "Scene saved (binary): '%s', %zu entity/-ies, %zu byte(s)",
                path.string().c_str(), sceneEntityCount(scene), cbor.size());
    return true;
}

bool SceneSerializer::loadBinary(HorizonWorld& world, const std::filesystem::path& path)
{
    HE_LOG_SLOW_SCOPE(Serialize, 100.0, "SceneSerializer::loadBinary");
    using Clock = std::chrono::steady_clock;
    const Clock::time_point t0 = Clock::now();
    std::vector<uint8_t> bytes;
    if (!readWholeFile(path, bytes))
    {
        HE_LOG_ERROR(Serialize, "Scene load: cannot open '%s'", path.string().c_str());
        return false;
    }

    json scene = HE::parseSceneCbor(bytes);
    if (scene.is_discarded())
    {
        HE_LOG_ERROR(Serialize, "Scene load: '%s' is not valid CBOR (%zu bytes)",
                     path.string().c_str(), bytes.size());
        return false;
    }
    std::vector<uint8_t>().swap(bytes);
    const Clock::time_point t1 = Clock::now();

    const size_t entityCount = sceneEntityCount(scene);
    HE_LOG_INFO(Serialize, "Scene loaded (binary): '%s', %zu entity/-ies",
                path.string().c_str(), entityCount);
    const bool ok = applySceneJson(world, scene);
    const Clock::time_point t2 = Clock::now();
    releaseOnWorker(std::move(scene));
    const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
    HE_LOG_INFO(Serialize, "SceneLoadTiming: entities=%zu parseMs=%.2f buildMs=%.2f (binary)",
                entityCount, ms(t1 - t0), ms(t2 - t1));
    recordLoadTiming(entityCount, ms(t1 - t0), ms(t2 - t1), true, path);
    return ok;
}

// ── Prefab API ────────────────────────────────────────────────────────────────
std::vector<uint8_t> SceneSerializer::serializeSubtree(const HorizonWorld& world, Entity root)
{
    json scene = buildSubtreeJson(const_cast<HorizonWorld&>(world), root);
    std::vector<uint8_t> cbor = json::to_cbor(scene);
    HE_LOG_DEBUG(Serialize, "Serialised prefab subtree: %zu entity/-ies, %zu byte(s)",
                 sceneEntityCount(scene), cbor.size());
    return cbor;
}

std::vector<uint8_t> SceneSerializer::serializeEntityComponents(const HorizonWorld& world,
                                                               Entity entity)
{
    auto& registry = const_cast<HorizonWorld&>(world).registry();
    if (!registry.valid(entity)) return {};
    json comps = serializeComponents(registry, entity);
    // The display name lives OUTSIDE the components block in the scene format
    // (it sits at entity level), so without carrying it here a rename would be
    // the one edit the component-sync path silently drops.
    if (auto* name = registry.try_get<NameComponent>(entity))
        comps["__name"] = name->name;
    return json::to_cbor(comps);
}

bool SceneSerializer::applyEntityComponents(HorizonWorld& world, Entity entity,
                                            const std::vector<uint8_t>& data)
{
    auto& registry = world.registry();
    if (!registry.valid(entity) || data.empty()) return false;

    const json comps = json::from_cbor(data, /*strict=*/true, /*allow_exceptions=*/false);
    if (comps.is_discarded() || !comps.is_object()) return false;

    // Reuses the same restore path as scene loading, so every component type is
    // covered by construction — a new component that loads from a scene file
    // replicates without any extra work here.
    applyComponents(registry, entity, comps);
    if (auto it = comps.find("__name"); it != comps.end() && it->is_string())
        registry.emplace_or_replace<NameComponent>(entity, NameComponent{ *it });
    return true;
}

bool SceneSerializer::replaceEntityComponents(HorizonWorld& world, Entity entity,
                                              const std::vector<uint8_t>& data)
{
    auto& registry = world.registry();
    if (!registry.valid(entity) || data.empty()) return false;

    const json comps = json::from_cbor(data, /*strict=*/true, /*allow_exceptions=*/false);
    if (comps.is_discarded() || !comps.is_object()) return false;

    // Which foliage layer the editor works on is not in the blob: a peer's update or an undo must not move that selection.
    const auto* foliage = registry.try_get<FoliageComponent>(entity);
    const int activeLayer = foliage ? foliage->activeLayer : 0;

    // Removal first, so a key that is both gone and re-added cannot be undone
    // by the order of the two halves.
    removeComponentsAbsentFrom(registry, entity, comps);
    applyComponents(registry, entity, comps);
    if (auto it = comps.find("__name"); it != comps.end() && it->is_string())
        registry.emplace_or_replace<NameComponent>(entity, NameComponent{ *it });
    if (auto* f = registry.try_get<FoliageComponent>(entity)) f->activeLayer = activeLayer;
    return true;
}

Entity SceneSerializer::instantiatePrefab(HorizonWorld& world,
                                          const std::vector<uint8_t>& data,
                                          Entity parent,
                                          bool preserveIds,
                                          std::vector<PrefabInstanceComponent::Binding>* outBindings)
{
    json scene = HE::parseSceneCbor(data);
    if (scene.is_discarded())
    {
        HE_LOG_ERROR(Serialize, "Prefab instantiation failed: payload is not valid CBOR "
                                "(%zu bytes)", data.size());
        return entt::null;
    }
    return applyPrefabJson(world, scene, parent, preserveIds, outBindings);
}

// ── Prefab propagation ────────────────────────────────────────────────────────
bool SceneSerializer::removeComponentByKey(HorizonWorld& world, Entity entity, const std::string& key)
{
    auto& registry = world.registry();
    if (!registry.valid(entity)) return false;
    return removeComponentForKey(registry, entity, key);
}

bool SceneSerializer::resetComponentByKey(HorizonWorld& world, Entity entity, const std::string& key)
{
    auto& registry = world.registry();
    if (!registry.valid(entity)) return false;
    return resetComponentForKey(registry, entity, key);
}

// ── One component as clipboard text ──────────────────────────────────────────
namespace
{
    constexpr const char* kComponentEnvelopeKey    = "horizonComponent";
    constexpr const char* kComponentEnvelopeValues = "values";

    bool isClipboardComponentKey(const std::string& key)
    {
        return key != "__name" && key != "prefab" && SceneSerializer::isKnownComponentKey(key);
    }
}

std::string SceneSerializer::exportComponentText(const HorizonWorld& world, Entity entity,
                                                 const std::string& key)
{
    if (!isClipboardComponentKey(key)) return {};
    auto& registry = const_cast<HorizonWorld&>(world).registry();
    if (!registry.valid(entity)) return {};
    const json comps = serializeComponents(registry, entity);
    const auto it = comps.find(key);
    if (it == comps.end()) return {};
    const json envelope = {
        { kComponentEnvelopeKey,    key },
        { kComponentEnvelopeValues, *it },
    };
    return envelope.dump(2);
}

std::string SceneSerializer::componentKeyOfText(const std::string& text)
{
    // Cheap rejection first: the clipboard usually holds prose or a path, and
    // parsing every frame a menu is open should not start with an exception.
    if (text.size() < 2 || text.find(kComponentEnvelopeKey) == std::string::npos) return {};
    const json envelope = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (envelope.is_discarded() || !envelope.is_object()) return {};
    const auto keyIt = envelope.find(kComponentEnvelopeKey);
    const auto valIt = envelope.find(kComponentEnvelopeValues);
    if (keyIt == envelope.end() || !keyIt->is_string()) return {};
    if (valIt == envelope.end() || !valIt->is_object()) return {};
    const std::string key = keyIt->get<std::string>();
    return isClipboardComponentKey(key) ? key : std::string{};
}

bool SceneSerializer::importComponentText(HorizonWorld& world, Entity entity, const std::string& text)
{
    // Inlined componentKeyOfText's validation so the envelope is parsed once,
    // not once to find the key and once more to read its values.
    if (text.size() < 2 || text.find(kComponentEnvelopeKey) == std::string::npos) return false;
    const json envelope = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (envelope.is_discarded() || !envelope.is_object()) return false;
    const auto keyIt = envelope.find(kComponentEnvelopeKey);
    const auto valIt = envelope.find(kComponentEnvelopeValues);
    if (keyIt == envelope.end() || !keyIt->is_string()) return false;
    if (valIt == envelope.end() || !valIt->is_object()) return false;
    const std::string key = keyIt->get<std::string>();
    if (!isClipboardComponentKey(key)) return false;

    auto& registry = world.registry();
    if (!registry.valid(entity)) return false;
    // One block, restored the way a scene load restores it — so a pasted
    // component is exactly what a saved-and-reloaded one would be.
    applyComponents(registry, entity, json{ { key, *valIt } });
    return true;
}

// The sync proper, on a blob already parsed. syncPrefabInstances parses each
// asset ONCE and hands the same tree to every placement of it: a thousand
// placements of one prefab were a thousand identical CBOR parses (SCN-702).
// `blobBytes` is only for the log line.
static bool syncPrefabInstanceParsed(HorizonWorld& world, Entity root, const json& scene,
                                     size_t blobBytes, SceneSerializer::PrefabSyncReport& rep)
{
    auto& registry = world.registry();
    if (!registry.valid(root) || !registry.all_of<PrefabInstanceComponent>(root)) return false;

    auto entities = scene.is_object() ? scene.find("entities") : scene.end();
    if (scene.is_discarded() || entities == scene.end() || !entities->is_array())
    {
        HE_LOG_ERROR(Serialize, "Prefab sync: the asset payload is not a readable subtree "
                                "(%zu bytes) — instance left as it is", blobBytes);
        return false;
    }

    // The records worth binding, in blob order (parents before children —
    // buildSubtreeJson walks depth-first from the root). A record without a
    // uuid is from a blob older than uuids; it can be neither bound nor told
    // apart from "new in the asset", so it is skipped rather than created on
    // every pass. The root is the record without a parent; two of those is a
    // blob the loader would place wrongly too, and it is refused here.
    std::vector<const json*> records;
    HE::UUID templateRoot;
    bool     haveRoot = false;
    for (const auto& r : *entities)
    {
        if (!r.is_object() || !r.contains("uuid")) continue;
        HE::UUID parentKey;
        auto pit = r.find("parent");
        const bool hasParent = (pit != r.end()) && entityRefOf(*pit, parentKey);
        if (!hasParent)
        {
            if (haveRoot)
            {
                HE_LOG_ERROR(Serialize, "Prefab sync: the asset has two parentless records — "
                                        "instance left as it is");
                return false;
            }
            templateRoot = entityKeyOf(r);
            haveRoot     = true;
        }
        records.push_back(&r);
    }
    if (!haveRoot) return false;
    ++rep.instances;

    // Worked on a copy and written back at the end: the pass emplaces
    // components and creates entities, either of which may move the pool a
    // pointer into the registry would be looking at.
    PrefabInstanceComponent work = registry.get<PrefabInstanceComponent>(root);
    const HE::UUID rootId = entityUuid(registry, root);

    if (work.bindings.empty())
        adoptLegacyInstance(world, root, work, records, templateRoot, rep);
    else if (work.instanceOf(templateRoot) == HE::UUID{})
        // A table without its root (hand-edited scene): the root is the one
        // record that is never ambiguous, so bind it rather than treat the
        // root's own components as unreachable.
        work.bindings.push_back({ templateRoot, rootId });

    // Records that had no binding and were created in this pass — their
    // children (later records) parent under them through this map, and a
    // nested instance among them has its bindings re-pointed the way
    // applyPrefabJson does for a blob carrying one.
    std::unordered_map<HE::UUID, Entity> created;
    auto counterpartOf = [&](const HE::UUID& templateKey) -> Entity
    {
        const HE::UUID bound = work.instanceOf(templateKey);
        if (bound != HE::UUID{}) return world.findByEntityId(bound);
        auto it = created.find(templateKey);
        return it != created.end() ? it->second : entt::null;
    };

    const std::string rootName = registry.try_get<NameComponent>(root)
        ? registry.get<NameComponent>(root).name : std::string("Entity");
    bool structureChanged = false;

    // ── Records the asset lost ───────────────────────────────────────────────
    // A binding to a living entity whose record is no longer in the asset: the
    // asset's author deleted that child, or another placement pushed without
    // it, and the placement follows — unless something in that entity or
    // under it was authored here, in which case it stays and merely stops
    // being the record's counterpart (see the header). Decided over the table
    // as it stands, then applied: a destroyed subtree takes its descendants'
    // bindings with it, and a descendant that was to be judged on its own is
    // simply not there any more by then. A binding to nothing, or to an entity
    // already gone, is a deletion made here and not this pass's business; the
    // root's own record can be "lost" only when the asset was rebuilt under a
    // new root id, and the root is the placement — it is never destroyed.
    {
        // Asked per binding and per entity under it: a set, not a walk over
        // the records that looks each one's uuid up again (SCN-702).
        std::unordered_set<HE::UUID> recordKeys;
        recordKeys.reserve(records.size());
        for (const json* r : records) recordKeys.insert(entityKeyOf(*r));
        auto recordPresent = [&](const HE::UUID& key) { return recordKeys.count(key) != 0; };
        // Bound by a placement other than this one and other than itself —
        // i.e. a record of a nested placement, not that placement's root.
        auto insideNestedPlacement = [&](Entity s)
        {
            for (Entity r : SceneSerializer::prefabInstancesBinding(world, s))
                if (r != root && r != s) return true;
            return false;
        };
        std::vector<Entity>   destroy;
        std::vector<HE::UUID> unbind;   // template keys whose binding goes either way
        for (const auto& b : work.bindings)
        {
            if (b.instanceEntity == HE::UUID{} || recordPresent(b.templateEntity)) continue;
            const Entity e = world.findByEntityId(b.instanceEntity);
            if (e == entt::null) continue;
            unbind.push_back(b.templateEntity);
            if (e == root) continue;
            // A record of a NESTED placement (bound by that placement's own
            // table, and not its root): the nested asset says whether it
            // exists, and the nested placement's own sync is what acts on
            // that. The outer table merely stops naming it; whether it goes is
            // decided with its nested root, below or in another iteration.
            if (insideNestedPlacement(e)) continue;

            // Anything authored here, on it or under it?
            std::vector<Entity> subtree;
            collectSubtree(registry, e, subtree);
            bool authored = false;
            for (Entity s : subtree)
            {
                // A nested placement's own records are its business (above);
                // the nested ROOT is judged like any entity, plus by its own
                // list: changes in there were made here too.
                if (insideNestedPlacement(s)) continue;
                if (const auto* nested = registry.try_get<PrefabInstanceComponent>(s);
                    nested && !nested->overrides.empty()) { authored = true; break; }
                const HE::UUID key = work.templateOf(entityUuid(registry, s));
                if (key == HE::UUID{}) { authored = true; break; }         // added here
                if (recordPresent(key)) { authored = true; break; }        // the asset still wants it
                if (anyOverrideOnRecord(work, key)) { authored = true; break; }
            }
            if (authored)
            {
                ++rep.unboundEntities;
                HE_LOG_INFO(Serialize, "Prefab sync: '%s': the asset lost the record of '%s', which "
                                       "stays as a child added here (something in it was changed here)",
                            rootName.c_str(), registry.try_get<NameComponent>(e)
                                ? registry.get<NameComponent>(e).name.c_str() : "Entity");
            }
            else
                destroy.push_back(e);
        }
        for (Entity e : destroy)
        {
            if (!registry.valid(e)) continue;   // went with a destroyed ancestor
            std::vector<Entity> subtree;
            collectSubtree(registry, e, subtree);
            for (Entity s : subtree)
            {
                const HE::UUID key = work.templateOf(entityUuid(registry, s));
                if (key != HE::UUID{}) unbind.push_back(key);
            }
            HE_LOG_INFO(Serialize, "Prefab sync: '%s': the asset lost the record of '%s' — removed "
                                   "(%zu entity/-ies)",
                        rootName.c_str(), registry.try_get<NameComponent>(e)
                            ? registry.get<NameComponent>(e).name.c_str() : "Entity", subtree.size());
            world.destroyEntity(e);
            ++rep.entitiesRemoved;
            structureChanged = true;
        }
        for (const HE::UUID& key : unbind)
        {
            work.bindings.erase(std::remove_if(work.bindings.begin(), work.bindings.end(),
                [&](const PrefabInstanceComponent::Binding& b) { return b.templateEntity == key; }),
                work.bindings.end());
            work.overrides.erase(std::remove_if(work.overrides.begin(), work.overrides.end(),
                [&](const PrefabInstanceComponent::Override& o) { return o.templateEntity == key; }),
                work.overrides.end());
        }
    }

    // ── Records of a nested placement ────────────────────────────────────────
    // A placement of prefab I inside this asset brings I's records along, as
    // they were when this asset was last pushed. The nested placement in the
    // scene has a table of its own and is synced against I itself, so those
    // frozen copies must not be written over what I says now — whichever sync
    // ran last would win, and that is the order of a registry view. What IS
    // this asset's is what its author changed on the nested placement: the
    // override list of the nested block in this blob. So, per component of a
    // nested record: applied whole when that list overrides it whole (or the
    // nested sync never writes it — the nested root's transform), applied for
    // the listed properties only, or left to the nested sync entirely. The
    // list itself is handed to the scene's nested placement, whose own copy
    // dates from when it was placed; without that, the nested sync would take
    // a value this pass just applied straight back. A nested record whose
    // placement is not in the scene any more (unlinked, relinked to another
    // asset) has nobody else to sync it and is applied like any other.
    struct NestedOwner
    {
        HE::UUID                recordKey;   // this asset's record carrying the block
        PrefabInstanceComponent table;       // the block: asset, bindings, overrides
    };
    std::vector<NestedOwner> owners;
    std::unordered_map<HE::UUID, std::vector<std::pair<size_t, HE::UUID>>> nestedOf;   // key → (owner, inner key)
    for (const json* r : records)
    {
        const HE::UUID key = entityKeyOf(*r);
        if (key == templateRoot) continue;   // the placement's own link, never a nested one
        const json& comps = componentsOf(*r);
        auto pc = comps.find("prefab");
        if (pc == comps.end() || !pc->is_object()) continue;
        NestedOwner owner;
        owner.recordKey   = key;
        owner.table.asset = jsonToUuid(pc->value("asset", json()));
        if (auto it = pc->find("bindings"); it != pc->end() && it->is_array())
            for (const json& b : *it)
            {
                if (!b.is_object()) continue;
                const HE::UUID inner = jsonToUuid(b.value("template", json()));
                const HE::UUID outer = jsonToUuid(b.value("entity",   json()));
                if (inner == HE::UUID{} || outer == HE::UUID{}) continue;
                owner.table.bindings.push_back({ inner, outer });
                nestedOf[outer].push_back({ owners.size(), inner });
            }
        if (auto it = pc->find("overrides"); it != pc->end() && it->is_array())
            for (const json& o : *it)
            {
                if (!o.is_object()) continue;
                const HE::UUID    t    = jsonToUuid(o.value("entity", json()));
                const std::string comp = o.value("component", std::string());
                if (t == HE::UUID{} || comp.empty()) continue;
                owner.table.setOverride(t, comp, o.value("property", std::string()));
            }
        owners.push_back(std::move(owner));
    }
    // The scene's placement for an owner, when it is still that placement. One
    // this pass is creating is not: its table still names this asset's
    // records (re-pointed at the end), and everything under it is made here.
    auto liveOwner = [&](const NestedOwner& owner) -> Entity
    {
        if (created.count(owner.recordKey)) return entt::null;
        const Entity live = counterpartOf(owner.recordKey);
        if (live == entt::null || live == root) return entt::null;
        const auto* pic = registry.try_get<PrefabInstanceComponent>(live);
        if (!pic || (owner.table.asset != HE::UUID{} && pic->asset != owner.table.asset)) return entt::null;
        return live;
    };
    for (const NestedOwner& owner : owners)
    {
        const Entity live = liveOwner(owner);
        if (live == entt::null) continue;
        auto& pic = registry.get<PrefabInstanceComponent>(live);
        for (const auto& o : owner.table.overrides)
            pic.setOverride(o.templateEntity, o.component, o.property);
    }
    // What this pass may write of component `k` on the bound entity `e`.
    enum class NestedWrite { Full, Props, None };
    auto nestedWrite = [&](const HE::UUID& key, Entity e, const std::string& k,
                           std::vector<std::string>* props) -> NestedWrite
    {
        auto it = nestedOf.find(key);
        if (it == nestedOf.end()) return NestedWrite::Full;
        const HE::UUID eId = entityUuid(registry, e);
        bool anyLive = false;
        for (const auto& [idx, inner] : it->second)
        {
            const NestedOwner& owner = owners[idx];
            const Entity live = liveOwner(owner);
            if (live == entt::null) continue;
            const bool isNestedRoot = (live == e);
            if (!isNestedRoot && registry.get<PrefabInstanceComponent>(live).instanceOf(inner) != eId) continue;
            anyLive = true;
            if (k != kNameKey && !isPropagatedKey(k, isNestedRoot)) return NestedWrite::Full;
            for (const auto& o : owner.table.overrides)
            {
                if (o.templateEntity != inner || o.component != k) continue;
                if (o.property.empty()) return NestedWrite::Full;
                if (props && std::find(props->begin(), props->end(), o.property) == props->end())
                    props->push_back(o.property);
            }
        }
        if (!anyLive) return NestedWrite::Full;
        return (props && !props->empty()) ? NestedWrite::Props : NestedWrite::None;
    };

    for (const json* r : records)
    {
        const HE::UUID key    = entityKeyOf(*r);
        const bool     isRoot = (key == templateRoot);
        const json&    tComps = componentsOf(*r);
        const bool     hasBinding = std::any_of(work.bindings.begin(), work.bindings.end(),
            [&](const PrefabInstanceComponent::Binding& b) { return b.templateEntity == key; });

        Entity e = entt::null;
        bool   fresh = false;
        if (hasBinding)
        {
            // Bound to nothing, or to an entity that is gone: deleted here.
            // An authored change, so the record is neither re-created nor
            // repaired — see the component header.
            e = counterpartOf(key);
            if (e == entt::null) continue;
        }
        else
        {
            // New in this asset, but a record of a nested placement: that
            // placement's own sync may have made it already (its asset gained
            // it first), or its table says it was deleted there. Either way it
            // is not made a second time — bound to what is there, or to
            // nothing.
            bool nestedHasIt = false;
            if (auto nit = nestedOf.find(key); nit != nestedOf.end())
                for (const auto& [idx, inner] : nit->second)
                {
                    const Entity live = liveOwner(owners[idx]);
                    if (live == entt::null) continue;
                    const auto& nb = registry.get<PrefabInstanceComponent>(live).bindings;
                    auto bit = std::find_if(nb.begin(), nb.end(),
                        [&](const PrefabInstanceComponent::Binding& b) { return b.templateEntity == inner; });
                    if (bit == nb.end()) continue;
                    nestedHasIt = true;
                    e = world.findByEntityId(bit->instanceEntity);
                    work.bindings.push_back({ key, e != entt::null ? bit->instanceEntity : HE::UUID{} });
                    break;
                }
            if (nestedHasIt && e == entt::null) continue;
        }
        if (!hasBinding && e == entt::null)
        {
            // New in the asset. Placed under the counterpart of its parent
            // record; when that one was deleted here (or never bound), the
            // child of a thing that is not there is not there either.
            HE::UUID parentKey;
            auto pit = r->find("parent");
            if (pit == r->end() || !entityRefOf(*pit, parentKey)) continue;
            const Entity parentE = counterpartOf(parentKey);
            if (parentE == entt::null) continue;

            e = world.createEntity(r->value("name", "Entity"));
            world.reparentEntity(e, parentE);
            created[key] = e;
            work.bindings.push_back({ key, entityUuid(registry, e) });
            ++rep.entitiesCreated;
            structureChanged = true;
            fresh = true;
            // A nested placement's record made here is that placement's too,
            // or its own sync would make it again.
            if (auto nit = nestedOf.find(key); nit != nestedOf.end())
                for (const auto& [idx, inner] : nit->second)
                {
                    const Entity live = liveOwner(owners[idx]);
                    if (live == entt::null) continue;
                    registry.get<PrefabInstanceComponent>(live).bindings.push_back(
                        { inner, entityUuid(registry, e) });
                }

            // A record that is itself a placement becomes a nested instance
            // here, with its bindings pointed at the entities of THIS pass
            // (its children follow as later records and land in `created`).
            // Applied now, before the components below, which skip the key.
            if (auto pc = tComps.find("prefab"); pc != tComps.end())
                applyComponents(registry, e, json{ { "prefab", *pc } });
        }

        // An entity this pass just made has nothing the nested sync wrote yet,
        // so it gets this asset's copy whole — the nested sync follows up.
        auto writeOf = [&](const std::string& k, std::vector<std::string>* props)
        {
            return fresh ? NestedWrite::Full : nestedWrite(key, e, k, props);
        };

        // The display name, unless authored here (or the nested asset's).
        if (work.hasOverride(key, kNameKey))
            ++rep.overridesKept;
        else if (writeOf(kNameKey, nullptr) != NestedWrite::None)
        {
            const std::string want = r->value("name", "Entity");
            auto* n = registry.try_get<NameComponent>(e);
            if (n && n->name != want)
            {
                n->name = want;
                structureChanged = true;
                ++rep.componentsApplied;
            }
        }

        // Components: the template's block, with every property the override
        // list names taken from the instance instead — then applied only when
        // the result differs from what the entity already has, so a sync that
        // changes nothing also touches nothing.
        const json iComps = fresh ? json::object() : serializeComponents(registry, e);
        json toApply = json::object();
        for (const auto& [k, block] : tComps.items())
        {
            if (!isPropagatedKey(k, isRoot)) continue;
            if (work.hasOverride(key, k)) { ++rep.overridesKept; continue; }

            std::vector<std::string> nestedProps;
            const NestedWrite mode = writeOf(k, &nestedProps);
            if (mode == NestedWrite::None) continue;
            // The usual case — the template's block whole, no property kept
            // from the instance — is compared as it stands; the deep copy below
            // is only for a block that gets merged (or written).
            const bool propOverride = std::any_of(work.overrides.begin(), work.overrides.end(),
                [&](const PrefabInstanceComponent::Override& o)
                { return o.templateEntity == key && o.component == k && !o.property.empty(); });
            if (mode == NestedWrite::Full && !propOverride)
            {
                auto cur = iComps.find(k);
                if (cur != iComps.end() && *cur == block) continue;
                toApply[k] = block;
                continue;
            }
            json merged = block;
            if (mode == NestedWrite::Props)
            {
                // Only what this asset's author changed on the nested
                // placement; the rest of the block is the nested asset's.
                auto cur = iComps.find(k);
                if (cur == iComps.end()) continue;
                merged = *cur;
                for (const std::string& p : nestedProps)
                {
                    if (block.contains(p)) merged[p] = block[p];
                    else                   merged.erase(p);
                }
            }
            for (const auto& o : work.overrides)
            {
                if (o.templateEntity != key || o.component != k || o.property.empty()) continue;
                auto cur = iComps.find(k);
                if (cur != iComps.end() && cur->contains(o.property))
                    merged[o.property] = (*cur)[o.property];
                else
                    merged.erase(o.property);
                ++rep.overridesKept;
            }
            auto cur = iComps.find(k);
            if (cur != iComps.end() && *cur == merged) continue;
            toApply[k] = std::move(merged);
        }
        if (!toApply.empty())
        {
            std::string keys;
            for (const auto& item : toApply.items()) { keys += (keys.empty() ? "" : ", ") + item.key(); }
            HE_LOG_INFO(Serialize, "Prefab sync: '%s' ← %s: %s", rootName.c_str(),
                        r->value("name", "Entity").c_str(), keys.c_str());
            applyComponents(registry, e, toApply);
            rep.componentsApplied += toApply.size();
        }

        // Components the asset no longer has, unless something in them was
        // authored here.
        for (const auto& item : iComps.items())
        {
            const std::string& k = item.key();
            if (!isPropagatedKey(k, isRoot) || tComps.contains(k)) continue;
            if (anyOverrideOn(work, key, k)) { ++rep.overridesKept; continue; }
            // A component a nested record lacks here is the nested asset's to
            // keep or drop, unless this asset's author dropped it on purpose.
            if (writeOf(k, nullptr) != NestedWrite::Full) continue;
            if (removeComponentForKey(registry, e, k))
            {
                HE_LOG_INFO(Serialize, "Prefab sync: '%s' ← %s: removed %s", rootName.c_str(),
                            r->value("name", "Entity").c_str(), k.c_str());
                ++rep.componentsRemoved;
            }
        }
    }

    // Nested instances created above: their bindings still name the
    // template's entities. Point them at what this pass made of those.
    for (const auto& entry : created)
    {
        Entity e = entry.second;
        auto* nested = registry.try_get<PrefabInstanceComponent>(e);
        if (!nested) continue;
        for (auto& b : nested->bindings)
        {
            const Entity hit = counterpartOf(b.instanceEntity);
            if (hit != entt::null) b.instanceEntity = entityUuid(registry, hit);
        }
    }

    registry.get<PrefabInstanceComponent>(root) = std::move(work);
    if (structureChanged) world.markHierarchyDirty();
    return true;
}

bool SceneSerializer::syncPrefabInstance(HorizonWorld& world, Entity root,
                                         const std::vector<uint8_t>& assetBlob,
                                         PrefabSyncReport* report)
{
    PrefabSyncReport  local;
    PrefabSyncReport& rep = report ? *report : local;
    auto& registry = world.registry();
    if (!registry.valid(root) || !registry.all_of<PrefabInstanceComponent>(root)) return false;

    const json scene = json::from_cbor(assetBlob, /*strict=*/true, /*allow_exceptions=*/false);
    return syncPrefabInstanceParsed(world, root, scene, assetBlob.size(), rep);
}

size_t SceneSerializer::syncPrefabInstances(HorizonWorld& world, ContentManager& content,
                                            PrefabSyncReport* report)
{
    PrefabSyncReport  local;
    PrefabSyncReport& rep = report ? *report : local;
    auto& registry = world.registry();

    // Roots first, then blobs, then the sync: the pass creates entities, and
    // walking a view while creating would be walking a moving list. The blob
    // is PARSED out of the content manager at once — getPrefab hands out a
    // pointer into a dense vector that the next loadAsset (which ensureResident
    // for the next asset may well be) invalidates together with the bytes —
    // and once per asset, not once per placement of it. An empty blob stays
    // "not in the content manager"; one that does not parse is refused by
    // each placement's sync, with its log line, as before.
    std::vector<Entity> roots;
    for (auto e : registry.view<PrefabInstanceComponent>()) roots.push_back(e);

    struct ParsedBlob
    {
        size_t bytes = 0;
        json   scene;
    };
    std::unordered_map<HE::UUID, ParsedBlob> blobs;
    for (Entity e : roots)
    {
        const HE::UUID id = registry.get<PrefabInstanceComponent>(e).asset;
        if (id == HE::UUID{} || blobs.count(id)) continue;
        content.ensureResident(id);
        ParsedBlob& b = blobs[id];
        if (const PrefabAsset* p = content.getPrefab(id); p && !p->data.empty())
        {
            b.bytes = p->data.size();
            b.scene = json::from_cbor(p->data, /*strict=*/true, /*allow_exceptions=*/false);
        }
    }

    size_t synced = 0;
    for (Entity e : roots)
    {
        if (!registry.valid(e)) continue;
        const HE::UUID id = registry.get<PrefabInstanceComponent>(e).asset;
        auto it = blobs.find(id);
        if (it == blobs.end() || it->second.bytes == 0)
        {
            const auto* n = registry.try_get<NameComponent>(e);
            HE_LOG_WARN(Serialize, "Prefab sync: '%s' points at prefab {%016llx-%016llx}, which is "
                                   "not in the content manager — left as it is",
                        n ? n->name.c_str() : "Entity",
                        static_cast<unsigned long long>(id.hi), static_cast<unsigned long long>(id.lo));
            ++rep.unresolvedAssets;
            continue;
        }
        if (syncPrefabInstanceParsed(world, e, it->second.scene, it->second.bytes, rep)) ++synced;
    }
    if (synced)
        HE_LOG_INFO(Serialize, "Prefab sync: %zu instance(s) — %zu component(s) applied, %zu removed, "
                               "%zu entity/-ies created, %zu removed, %zu override(s) kept, %zu adopted, "
                               "%zu kept as added here, %zu asset(s) unresolved",
                    synced, rep.componentsApplied, rep.componentsRemoved, rep.entitiesCreated,
                    rep.entitiesRemoved, rep.overridesKept, rep.overridesAdopted, rep.unboundEntities,
                    rep.unresolvedAssets);
    return synced;
}

// ── Override recording ───────────────────────────────────────────────────────
namespace
{
    // The record of a parsed prefab blob a template key names, or null.
    const json* recordFor(const json& scene, const HE::UUID& key)
    {
        auto entities = scene.is_object() ? scene.find("entities") : scene.end();
        if (scene.is_discarded() || entities == scene.end() || !entities->is_array()) return nullptr;
        for (const auto& r : *entities)
            if (r.is_object() && r.contains("uuid") && entityKeyOf(r) == key) return &r;
        return nullptr;
    }
}

size_t SceneSerializer::recordPrefabOverrides(HorizonWorld& world, Entity root, Entity entity,
                                              const std::vector<uint8_t>& assetBlob)
{
    auto& registry = world.registry();
    if (!registry.valid(root) || !registry.valid(entity)) return 0;
    auto* instPtr = registry.try_get<PrefabInstanceComponent>(root);
    if (!instPtr) return 0;
    const HE::UUID key = instPtr->templateOf(entityUuid(registry, entity));
    if (key == HE::UUID{}) return 0;

    const json  scene = json::from_cbor(assetBlob, /*strict=*/true, /*allow_exceptions=*/false);
    const json* r     = recordFor(scene, key);
    if (!r) return 0; // the asset lost the record: unbound, nothing the sync would write

    // Copied and written back like the sync does — serializeComponents only
    // reads, but the habit is cheaper than the bug it prevents.
    PrefabInstanceComponent work = *instPtr;
    const bool isRoot = (entity == root);
    size_t added = 0;
    auto mark = [&](const std::string& component, const std::string& property = {})
    {
        if (work.setOverride(key, component, property)) ++added;
    };

    const json& tComps = componentsOf(*r);
    const json  iComps = serializeComponents(registry, entity);
    for (const auto& [k, block] : tComps.items())
    {
        if (!isPropagatedKey(k, isRoot)) continue;
        if (work.hasOverride(key, k)) continue;   // the whole component is already covered
        auto cur = iComps.find(k);
        if (cur == iComps.end()) { mark(k); continue; }  // removed here
        if (!block.is_object() || !cur->is_object())
        {
            if (*cur != block) mark(k);
            continue;
        }
        // Property by property, at the granularity the sync re-applies: a key
        // only one side has counts as a difference too.
        for (const auto& [p, v] : block.items())
            if (!cur->contains(p) || (*cur)[p] != v) mark(k, p);
        for (const auto& item : cur->items())
        {
            const std::string& p = item.key();
            if (!block.contains(p)) mark(k, p);
        }
    }
    for (const auto& item : iComps.items())
    {
        const std::string& k = item.key();
        if (!isPropagatedKey(k, isRoot) || tComps.contains(k)) continue;
        mark(k);   // added here
    }
    const auto* n = registry.try_get<NameComponent>(entity);
    if (n && n->name != r->value("name", "Entity") && !work.hasOverride(key, kNameKey))
        mark(kNameKey);

    if (added)
    {
        const auto* rn = registry.try_get<NameComponent>(root);
        HE_LOG_DEBUG(Serialize, "Prefab override: '%s' ← %s: %zu entry/-ies recorded",
                     rn ? rn->name.c_str() : "Entity", n ? n->name.c_str() : "Entity", added);
        registry.get<PrefabInstanceComponent>(root) = std::move(work);
    }
    return added;
}

std::vector<Entity> SceneSerializer::prefabInstancesBinding(HorizonWorld& world, Entity entity)
{
    std::vector<Entity> out;
    auto& registry = world.registry();
    if (!registry.valid(entity)) return out;
    const auto* idc = registry.try_get<EntityIdComponent>(entity);
    if (!idc) return out;
    for (auto e : registry.view<PrefabInstanceComponent>())
        if (registry.get<PrefabInstanceComponent>(e).templateOf(idc->id) != HE::UUID{})
            out.push_back(e);
    return out;
}

bool SceneSerializer::revertPrefabOverride(HorizonWorld& world, Entity root,
                                           const std::vector<uint8_t>& assetBlob,
                                           const PrefabInstanceComponent::Override& entry)
{
    auto& registry = world.registry();
    if (!registry.valid(root)) return false;
    auto* inst = registry.try_get<PrefabInstanceComponent>(root);
    if (!inst) return false;
    // Exactly the entry named — clearOverride with an empty property would take
    // every entry of the component with it, and a whole-component entry IS the
    // one with the empty property, so the erase is spelled out here.
    auto it = std::find(inst->overrides.begin(), inst->overrides.end(), entry);
    if (it == inst->overrides.end()) return false;
    inst->overrides.erase(it);
    return syncPrefabInstance(world, root, assetBlob);
}

// ── Structure ────────────────────────────────────────────────────────────────
SceneSerializer::PrefabRecordIndex SceneSerializer::indexPrefabRecords(const std::vector<uint8_t>& assetBlob)
{
    PrefabRecordIndex index;
    const json scene = json::from_cbor(assetBlob, /*strict=*/true, /*allow_exceptions=*/false);
    auto entities = scene.is_object() ? scene.find("entities") : scene.end();
    if (scene.is_discarded() || entities == scene.end() || !entities->is_array()) return index;
    for (const auto& r : *entities)
    {
        if (!r.is_object() || !r.contains("uuid")) continue;
        PrefabRecordIndex::Record rec;
        rec.uuid = entityKeyOf(r);
        rec.name = r.value("name", "Entity");
        if (auto pit = r.find("parent"); pit != r.end()) entityRefOf(*pit, rec.parent);
        index.records.push_back(std::move(rec));
    }
    index.valid = true;
    return index;
}

namespace
{
    // A binding's counterpart is "there" when the entity it names exists. The
    // null uuid names nothing on purpose (see the component header).
    bool counterpartAlive(HorizonWorld& world, const PrefabInstanceComponent& inst,
                          const HE::UUID& templateEntity)
    {
        const HE::UUID id = inst.instanceOf(templateEntity);
        return id != HE::UUID{} && world.findByEntityId(id) != entt::null;
    }
    bool bindingExists(const PrefabInstanceComponent& inst, const HE::UUID& templateEntity)
    {
        for (const auto& b : inst.bindings)
            if (b.templateEntity == templateEntity) return true;
        return false;
    }

    // The entities under `root` (root excluded, engine-generated ones skipped)
    // no placement binds, whose parent some placement does bind — the topmost
    // of every subtree added here. Walked from the hierarchy, which is where
    // "under" is defined; a bound child dragged outside the subtree is still
    // the record's counterpart, and one dragged in from elsewhere is still
    // bound to whatever it was.
    void addedHereUnder(HorizonWorld& world, Entity root, std::vector<Entity>& out)
    {
        auto& registry = world.registry();
        std::function<void(Entity)> walk = [&](Entity parent)
        {
            auto* h = registry.try_get<HierarchyComponent>(parent);
            if (!h) return;
            for (Entity c : h->children)
            {
                if (!registry.valid(c) || isEngineGenerated(registry, c)) continue;
                if (SceneSerializer::prefabInstancesBinding(world, c).empty())
                    out.push_back(c);   // topmost: its own subtree is part of it
                else
                    walk(c);
            }
        };
        walk(root);
    }
}

SceneSerializer::PrefabStructure SceneSerializer::prefabStructureOf(HorizonWorld& world, Entity root,
                                                                    const PrefabRecordIndex& index)
{
    PrefabStructure out;
    auto& registry = world.registry();
    if (!registry.valid(root)) return out;
    const auto* inst = registry.try_get<PrefabInstanceComponent>(root);
    if (!inst) return out;

    if (index.valid)
        for (const auto& rec : index.records)
        {
            if (rec.parent == HE::UUID{}) continue;                    // the root
            if (!bindingExists(*inst, rec.uuid)) continue;                // new in the asset, not deleted here
            if (counterpartAlive(world, *inst, rec.uuid)) continue;
            // Topmost: the parent record's counterpart is there. A parent record
            // without a binding would be created by the sync together with
            // this one, so it is not a deletion either way.
            if (bindingExists(*inst, rec.parent) && !counterpartAlive(world, *inst, rec.parent)) continue;
            out.removedHere.push_back({ rec.uuid, rec.name });
        }
    addedHereUnder(world, root, out.addedHere);
    return out;
}

size_t SceneSerializer::prefabRemovedHereCount(HorizonWorld& world, Entity root)
{
    auto& registry = world.registry();
    if (!registry.valid(root)) return 0;
    const auto* inst = registry.try_get<PrefabInstanceComponent>(root);
    if (!inst) return 0;
    size_t n = 0;
    for (const auto& b : inst->bindings)
        if (b.instanceEntity == HE::UUID{} || world.findByEntityId(b.instanceEntity) == entt::null) ++n;
    return n;
}

size_t SceneSerializer::prefabAddedHereCount(HorizonWorld& world, Entity root)
{
    auto& registry = world.registry();
    if (!registry.valid(root) || !registry.all_of<PrefabInstanceComponent>(root)) return 0;
    std::vector<Entity> added;
    addedHereUnder(world, root, added);
    return added.size();
}

bool SceneSerializer::revertPrefabRemoval(HorizonWorld& world, Entity root,
                                          const std::vector<uint8_t>& assetBlob,
                                          const HE::UUID& templateEntity)
{
    auto& registry = world.registry();
    if (!registry.valid(root)) return false;
    auto* inst = registry.try_get<PrefabInstanceComponent>(root);
    if (!inst) return false;
    const PrefabRecordIndex index = indexPrefabRecords(assetBlob);
    if (!index.valid || !index.find(templateEntity)) return false;
    if (!bindingExists(*inst, templateEntity) || counterpartAlive(world, *inst, templateEntity)) return false;

    // The record and, below it, every record without a living counterpart:
    // their bindings go, so the sync sees them as new in the asset and creates
    // them — a dead binding left on a child would keep that child gone. Parents
    // come before children in the index, so one pass finds the whole subtree.
    std::vector<HE::UUID> gone{ templateEntity };
    for (const auto& rec : index.records)
    {
        if (std::find(gone.begin(), gone.end(), rec.parent) == gone.end()) continue;
        if (bindingExists(*inst, rec.uuid) && !counterpartAlive(world, *inst, rec.uuid))
            gone.push_back(rec.uuid);
    }
    inst->bindings.erase(std::remove_if(inst->bindings.begin(), inst->bindings.end(),
        [&](const PrefabInstanceComponent::Binding& b)
        { return std::find(gone.begin(), gone.end(), b.templateEntity) != gone.end(); }),
        inst->bindings.end());
    const auto* n = registry.try_get<NameComponent>(root);
    HE_LOG_INFO(Serialize, "Prefab revert: '%s': bringing back '%s' (%zu record(s)) from the asset",
                n ? n->name.c_str() : "Entity", index.find(templateEntity)->name.c_str(), gone.size());
    return syncPrefabInstance(world, root, assetBlob);
}

bool SceneSerializer::revertPrefabAddition(HorizonWorld& world, Entity root, Entity entity)
{
    auto& registry = world.registry();
    if (!registry.valid(root) || !registry.valid(entity) || entity == root) return false;
    if (!registry.all_of<PrefabInstanceComponent>(root)) return false;
    if (!world.isAncestorOf(root, entity)) return false;
    if (!prefabInstancesBinding(world, entity).empty()) return false;
    const auto* rn = registry.try_get<NameComponent>(root);
    const auto* n  = registry.try_get<NameComponent>(entity);
    HE_LOG_INFO(Serialize, "Prefab revert: '%s': removing '%s', which was added here",
                rn ? rn->name.c_str() : "Entity", n ? n->name.c_str() : "Entity");
    world.destroyEntity(entity);
    return true;
}

// ── Push to prefab ───────────────────────────────────────────────────────────
bool SceneSerializer::pushPrefabInstance(HorizonWorld& world, Entity root,
                                         const std::vector<uint8_t>& currentAssetBlob,
                                         std::vector<uint8_t>& outBlob)
{
    auto& registry = world.registry();
    if (!registry.valid(root) || !registry.all_of<PrefabInstanceComponent>(root)) return false;
    PrefabInstanceComponent work = registry.get<PrefabInstanceComponent>(root);
    const HE::UUID rootId = entityUuid(registry, root);

    // What the asset says about its root's placement, kept as it is.
    json assetRootTransform;
    if (!currentAssetBlob.empty())
    {
        const json asset = json::from_cbor(currentAssetBlob, /*strict=*/true, /*allow_exceptions=*/false);
        auto entities = asset.is_object() ? asset.find("entities") : asset.end();
        if (!asset.is_discarded() && entities != asset.end() && entities->is_array())
            for (const auto& r : *entities)
            {
                HE::UUID parentKey;
                auto pit = r.is_object() ? r.find("parent") : r.end();
                if (pit != r.end() && entityRefOf(*pit, parentKey)) continue;
                const json& comps = componentsOf(r);
                if (auto t = comps.find("transform"); t != comps.end()) assetRootTransform = *t;
                break;
            }
    }

    // Instance id → template id where a binding says so, the id itself where
    // none does (a child added here: its record is new, and its own uuid is
    // as good a name as any). A null uuid never resolves — the table holds
    // "no counterpart" entries whose instance side is null, and those must
    // not answer for a real one.
    auto translate = [&](const HE::UUID& inst) -> HE::UUID
    {
        if (inst == HE::UUID{}) return inst;
        const HE::UUID t = work.templateOf(inst);
        return t != HE::UUID{} ? t : inst;
    };
    auto translateRef = [&](json& ref)
    {
        HE::UUID id;
        if (entityRefOf(ref, id)) ref = uuidToJson(translate(id));
    };

    json scene = buildSubtreeJson(world, root);
    std::vector<PrefabInstanceComponent::Binding> bindings;
    for (auto& r : scene["entities"])
    {
        const HE::UUID instId = entityKeyOf(r);
        const HE::UUID tId    = translate(instId);
        r["uuid"] = uuidToJson(tId);
        if (auto pit = r.find("parent"); pit != r.end()) translateRef(*pit);
        if (auto cit = r.find("children"); cit != r.end() && cit->is_array())
            for (auto& c : *cit) translateRef(c);
        bindings.push_back({ tId, instId });

        auto cit = r.find("components");
        if (cit == r.end() || !cit->is_object()) continue;
        json& comps = *cit;
        if (instId == rootId)
        {
            comps.erase("prefab");
            if (!assetRootTransform.is_null()) comps["transform"] = assetRootTransform;
        }
        else if (auto pc = comps.find("prefab"); pc != comps.end())
        {
            // A nested instance: its bindings name entities of THIS placement,
            // which the records above were just renamed from. Its overrides
            // are keyed by ITS template and stay as they are.
            if (auto bit = pc->find("bindings"); bit != pc->end() && bit->is_array())
                for (auto& b : *bit)
                    if (auto eit = b.find("entity"); eit != b.end()) translateRef(*eit);
        }
        // Entity references inside component blocks (a joint's target, a rig's
        // follow entity) are left verbatim — the sync copies them the same way,
        // and instantiatePrefab never resolved them either.
    }
    outBlob = json::to_cbor(scene);

    work.bindings = std::move(bindings);
    work.overrides.clear();
    const auto* n = registry.try_get<NameComponent>(root);
    HE_LOG_INFO(Serialize, "Prefab push: '%s' → asset, %zu record(s), %zu byte(s)",
                n ? n->name.c_str() : "Entity", scene["entities"].size(), outBlob.size());
    registry.get<PrefabInstanceComponent>(root) = std::move(work);
    return true;
}

bool SceneSerializer::linkPrefabSource(HorizonWorld& world, Entity root, const HE::UUID& asset,
                                       const std::vector<uint8_t>& blob)
{
    auto& registry = world.registry();
    if (!registry.valid(root) || asset == HE::UUID{}) return false;
    const json scene = json::from_cbor(blob, /*strict=*/true, /*allow_exceptions=*/false);
    auto entities = scene.is_object() ? scene.find("entities") : scene.end();
    if (scene.is_discarded() || entities == scene.end() || !entities->is_array()) return false;

    const HE::UUID rootId = entityUuid(registry, root);
    PrefabInstanceComponent inst;
    inst.asset = asset;
    bool rootSeen = false;
    for (const auto& r : *entities)
    {
        if (!r.is_object() || !r.contains("uuid")) continue;
        const HE::UUID key = entityKeyOf(r);
        HE::UUID parentKey;
        auto pit = r.find("parent");
        const bool hasParent = (pit != r.end()) && entityRefOf(*pit, parentKey);
        if (!hasParent)
        {
            if (key != rootId) return false;   // captured from something else
            rootSeen = true;
        }
        // A record whose entity is not here names nothing to bind; the sync
        // would read the gap as a child deleted here and never bring it back,
        // so it is left unbound (new in the asset) instead.
        if (world.findByEntityId(key) == entt::null) continue;
        inst.bindings.push_back({ key, key });
    }
    if (!rootSeen) return false;
    registry.emplace_or_replace<PrefabInstanceComponent>(root, std::move(inst));
    return true;
}
