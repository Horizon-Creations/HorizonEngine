#include "HorizonRendering/RenderExtractor.h"
#include <cstdint>
#include <MaterialGraph/MaterialParamLimits.h> // kMatParamFloats
#include <cstdlib>
#include "HorizonRendering/RenderWorld.h"
#include "HorizonRendering/RenderConstants.h"   // kShadowMapResolution
#include "FoliageExtract.h"                        // foliage → clusters (its own file, Thema 163)
#include <Diagnostics/Profiler.h>
#include <SDL3/SDL_timer.h>
#include <Renderer/IRenderer.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/RvtLandscape.h>            // tileGroundKey / tileGroundGraph
#include <HorizonScene/EnvironmentPush.h>   // the ONE EnvironmentComponent → settings map
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/TransformHierarchy.h>
#include <HorizonScene/Components/WorldWidgetComponent.h>
#include <HorizonScene/WorldWidgetSystem.h>
#include <HorizonScene/CookedStatic.h>           // flat rows of the static meshes (entity cooking)
#include <HorizonScene/EntityActive.h>            // the "Active" switch, inherited down the tree
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/LODComponent.h>            // LOD0 → the entity's slot table
#include <HorizonScene/Components/SkeletalMeshComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/LightComponent.h>
#include <HorizonScene/Components/AudioSourceComponent.h>  // editor icon billboards
#include <HorizonScene/Components/DecalComponent.h>
#include <HorizonScene/Components/EnvironmentLightComponent.h>
#include <HorizonScene/Components/ParticleSystemComponent.h>
#include <HorizonScene/Components/WeatherComponent.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>       // landscape layer weightmap
#include <HorizonScene/Components/LandscapeWorldComponent.h> // the tile landscape's GI entry
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/RvtSplit.h>
#include <MaterialGraph/SeasonMaterialFunctions.h>
#include "HorizonRendering/LightPacking.h"   // SetLandscapeSeasonGroundTint
#include <HorizonScene/LandscapeRuntime.h>                  // GI height clipmap of a tile landscape
#include <HorizonScene/WaterQuery.h>                         // queryUnderwaterCamera's WaterIndex
#include <HorizonScene/WaterObstacle.h>                      // foam bands around water obstacles
#include <HorizonScene/Components/WaterObstacleComponent.h>
#include <HorizonScene/Components/RopeComponent.h>
#include <HorizonScene/Components/TrailComponent.h>
#include <HorizonScene/RopeTrailSystem.h>                   // buildTrailGeometry
#include <HorizonScene/SplineGeometry.h>                    // interleave
#include <HorizonScene/UISystem.h>
#include <ContentManager/DefaultAssets.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <JobSystem/JobSystem.h>
#include <Diagnostics/Log.h>
#include <atomic>
#include <bit>
#include <cstring>
#include <glm/gtc/quaternion.hpp>
#include <glm/common.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace HE
{
	// The foam band of each water obstacle as last built (extractWaterObstacles). A band is a pure function of the
	// obstacle's place and bounds, its settings and the water around it — level, current, wet or dry, none of which
	// moves with the waves — so it is kept until one of those changed. The water is one stamp over every landscape
	// with water: its Field::revision (bumped by every edit of the cells, the bodies' settings and the ground under
	// them, WaterField.h) with the grid it counts, and its world matrix; the same key the WaterIndex's own bounds
	// cache trusts. What the stamp leaves out: where two landscapes' water overlaps, the higher swell wins a query,
	// so there the band keeps the landscape it found when it was built.
	struct WaterFoamMemory
	{
		struct Key
		{
			glm::mat4 world{ 1.0f };
			float     bmin[3] = {}, bmax[3] = {};
			HE::UUID  mesh{};
			float     foam = 0.0f, margin = 0.0f, wake = 0.0f;
			uint64_t  water = 0;
			bool operator==(const Key&) const = default;
		};
		struct Band
		{
			Key                   key;
			bool                  built = false;   // key holds what the band was built from
			bool                  has   = false;   // false: no foam there (dry, still, under or above the water)
			std::vector<float>    vertices;
			std::vector<uint32_t> indices;
			HE::AABB              bounds;
			uint64_t              seen = 0;        // the last extract that met the obstacle
		};
		const void* world = nullptr;   // another world (play-in-editor) or content manager: entity ids mean other things
		const void* cm    = nullptr;
		uint64_t    frame = 0;
		std::unordered_map<uint32_t, Band> bands;   // by entity (id with version)
	};

	// ── What the incremental mesh walk remembers (RenderWorld::meshMemo) ──────────
	// Per drawn entity, in slot order, every input extractMeshes reads from the registry
	// to build its object. The assets the object depends on are covered by the content
	// manager's meshMaterialRevision as a whole. A slot whose inputs are all equal keeps
	// its object; any difference rebuilds it. Compared, not signalled: components are
	// written by reference all over the engine and fire nothing.
	struct MeshSnap
	{
		glm::mat4 world{ 1.0f };
		HE::UUID  mesh, mat, lod0Mesh, levelMat;
		std::vector<MaterialParamOverride> params;
		std::vector<HE::UUID>              slots;
		uint32_t  lodLevels  = 0;
		uint8_t   lodBias    = 0;
		uint8_t   lodCurrent = 0;
		bool      casts = true, receives = true, hasMat = false, hasLod = false;
		bool      always = false;   // rebuilt every walk: its object follows the scene wind (windWaterParams)
	};

	struct MeshExtractMemo
	{
		// Valid only for the RenderWorld it was written for and the object storage it saw last.
		const RenderWorld*    owner    = nullptr;
		const RenderObject*   objects  = nullptr;
		size_t                count    = 0;
		const ContentManager* cm       = nullptr;
		uint64_t              revision = ~0ull;
		uint64_t              epoch    = ~0ull;
		bool                      kept = false;   // this walk starts from the objects of the last one
		std::vector<entt::entity> drawn;
		std::vector<MeshSnap>     snap;
	};

	namespace
	{
		bool sameParams(const std::vector<MaterialParamOverride>& a, const std::vector<MaterialParamOverride>& b)
		{
			if (a.size() != b.size()) return false;
			for (size_t i = 0; i < a.size(); ++i)
				if (a[i].name != b[i].name || std::memcmp(a[i].value, b[i].value, sizeof a[i].value) != 0) return false;
			return true;
		}

		HE::UUID lod0MeshOf(const LODComponent* lc) { return lc && !lc->levels.empty() ? lc->levels[0].meshId : HE::UUID{}; }
		// The chosen level's own material: lodLevelMaterial below, for a pointer that may be null.
		HE::UUID levelMaterialOf(const LODComponent* lc)
		{
			if (!lc || lc->current == LODComponent::kRefined || lc->current == 0 || lc->current >= lc->levels.size()) return {};
			return lc->levels[lc->current].materialId;
		}

		bool snapMatches(const MeshSnap& s, const TransformComponent& t, const MeshComponent& m,
		                 const MaterialComponent* mc, const LODComponent* lc)
		{
			if (s.always || std::memcmp(&s.world, &t.worldMatrix, sizeof s.world) != 0) return false;
			if (s.mesh != m.meshAssetId || s.lodBias != static_cast<uint8_t>(m.lodBias)
			    || s.casts != m.castsShadow || s.receives != m.receivesShadow) return false;
			if (s.hasMat != (mc != nullptr) || s.hasLod != (lc != nullptr)) return false;
			if (mc && (s.mat != mc->materialAssetId || s.slots != mc->slotOverrides || !sameParams(s.params, mc->paramOverrides)))
				return false;
			if (lc && (s.lodCurrent != lc->current || s.lodLevels != lc->levels.size() || s.lod0Mesh != lod0MeshOf(lc)
		           || s.levelMat != levelMaterialOf(lc)))
				return false;
			return true;
		}

		void snapRecord(MeshSnap& s, const TransformComponent& t, const MeshComponent& m,
		                const MaterialComponent* mc, const LODComponent* lc)
		{
			s.world    = t.worldMatrix;
			s.mesh     = m.meshAssetId;
			s.lodBias  = static_cast<uint8_t>(m.lodBias);
			s.casts    = m.castsShadow;
			s.receives = m.receivesShadow;
			s.hasMat   = mc != nullptr;
			s.hasLod   = lc != nullptr;
			s.always   = false;
			s.mat      = mc ? mc->materialAssetId : HE::UUID{};
			if (mc) { s.params = mc->paramOverrides; s.slots = mc->slotOverrides; }
			else    { s.params.clear(); s.slots.clear(); }
			s.lodCurrent = lc ? lc->current : 0;
			s.lodLevels  = lc ? static_cast<uint32_t>(lc->levels.size()) : 0;
			s.lod0Mesh   = lod0MeshOf(lc);
			s.levelMat   = levelMaterialOf(lc);
		}
	}
}

// extract() is split into one free function per phase (the banners this file used
// to carry inline). The phases run in the order extract() calls them and each one
// reads what the earlier ones wrote — the camera before anything culling-related,
// every renderable before the shadow fit, the lights before the day-night pass.
namespace
{
// The seconds the water material's Time input runs on: what every backend uploads as the
// engine clock (SDL ticks; HE_SKY_TIME pins it for deterministic captures).
double renderWaveClock()
{
	static const char* s_timeOv = std::getenv("HE_SKY_TIME");
	return s_timeOv && *s_timeOv ? std::atof(s_timeOv) : static_cast<double>(SDL_GetTicks()) / 1000.0;
}

// The Environment's wind, when the scene has an Environment (a scene without one keeps the
// water material's own sea).
bool sceneWind(entt::registry& reg, float& direction, float& speed)
{
	for (auto [e, env] : reg.view<EnvironmentComponent>().each())
	{
		direction = env.windDirection;
		speed     = env.windSpeed;
		return true;
	}
	return false;
}

// The wind's contract with a material (any material, the engine's Water among them): it exposes
// WaveA, WaveB and WaveC, the three wave trains, and has no displacement body.
bool windDrivesWaves(const MaterialAsset& ma)
{
	if (!ma.customShaderDispGlsl.empty()) return false;
	int found = 0;
	for (const std::string& n : ma.graphParamNames)
		found += (n == "WaveA" || n == "WaveB" || n == "WaveC") ? 1 : 0;
	return found == 3;
}

// A water material's wave knobs under the wind: WaveA/B/C of the material, each turned
// and scaled by HE::water::windTrain. A knob the entity overrides itself is left as the
// author set it. `block` is the merged HeParams block (empty = start from the material's).
void windWaterParams(const MaterialAsset& ma, const MaterialComponent* mc,
                            float windDirection, float windSpeed, std::vector<float>& block)
{
	if (block.empty())
	{
		block.assign(HE::kMatParamFloats, 0.0f);
		const size_t n = std::min(ma.shaderParamData.size(), size_t(HE::kMatParamFloats));
		std::copy(ma.shaderParamData.begin(), ma.shaderParamData.begin() + n, block.begin());
	}
	static const char* const kKnobs[3] = { "WaveA", "WaveB", "WaveC" };
	for (const char* knob : kKnobs)
		for (size_t k = 0; k < ma.graphParamNames.size() && k < size_t(HE::kMatMaxParams); ++k)
		{
			if (ma.graphParamNames[k] != knob) continue;
			bool authored = false;
			if (mc)
				for (const auto& ov : mc->paramOverrides)
					if (ov.name == knob) { authored = true; break; }
			if (!authored)
			{
				const HE::water::WaveTrain base{ block[k * 4], block[k * 4 + 1], block[k * 4 + 2], block[k * 4 + 3] };
				const HE::water::WaveTrain t = HE::water::windTrain(base, windDirection, windSpeed);
				block[k * 4] = t.directionDeg;  block[k * 4 + 1] = t.speed;
				block[k * 4 + 2] = t.length;    block[k * 4 + 3] = t.steepness;
			}
			break;
		}
}


	using HE::localMatrix;

	const HE::AABB kUnitCube = []{
		HE::AABB b;
		b.expand({ -0.5f, -0.5f, -0.5f });
		b.expand({  0.5f,  0.5f,  0.5f });
		return b;
	}();

	// ── Transforms ──────────────────────────────────────────────────────────
	// Idempotent, so extracting still works when a caller (the camera rig, which
	// needs world positions mid-frame) already propagated this frame.
	void extractTransforms(HorizonWorld& world, entt::registry&)
	{
		HE::propagateTransforms(world);
	}

	// ── Camera ──────────────────────────────────────────────────────────────
	// Editor scene view wins when active. Otherwise prefer the camera marked
	// isMain, fall back to the first one found, then to a fixed editor default
	// so an empty scene still renders sanely.
	void extractCamera(entt::registry& reg, RenderWorld& out, float aspectRatio,
	                   const EditorCameraOverride* editorCam)
	{
		if (editorCam && editorCam->active)
		{
			out.camera.position   = editorCam->position;
			out.camera.view       = editorCam->view;
			// An orthographic editor view has no natural near plane: where the
			// camera SITS is only a convention (the orbit pivot distance), and a
			// Top view must not lose the tower that happens to be taller than
			// the camera is high. So the near plane goes a whole far-distance
			// BEHIND the camera. That also puts everything in front of it at
			// GL-ndc z ∈ [0,1] — the half Metal's scene raster keeps (it feeds
			// the unfixed GL projection to a [0,w] clip; with 0.1..far the
			// nearer 2500 m of an ortho view fell out of the picture entirely).
			const float oh = editorCam->orthoHalfHeight;
			out.camera.projection = editorCam->orthographic
				? glm::ortho(-aspectRatio * oh, aspectRatio * oh, -oh, oh,
				             -editorCam->farPlane, editorCam->farPlane)
				: glm::perspective(glm::radians(editorCam->fovDegrees), aspectRatio,
				                   editorCam->nearPlane, editorCam->farPlane);
		}
		else
		{
			bool cameraFound = false;
			const HE::ActiveFilter active(reg);
			for (auto [e, t, cam] : reg.view<TransformComponent, CameraComponent>().each())
			{
				if (active.off(e)) continue;   // a switched-off camera is not the picture
				if (cameraFound && !cam.isMain) continue;

				out.camera.position   = glm::vec3(t.worldMatrix[3]);
				out.camera.view       = glm::inverse(t.worldMatrix);
				out.camera.projection = cam.orthographic
					? glm::ortho(-aspectRatio * 5.0f, aspectRatio * 5.0f, -5.0f, 5.0f,
					             cam.nearPlane, cam.farPlane)
					// fovOffset is the rig's FOV kick and the FOV part of a camera
					// blend — runtime only, zero on every camera no rig drives.
					: glm::perspective(glm::radians(cam.fovDegrees + cam.fovOffset), aspectRatio,
					                   cam.nearPlane, cam.farPlane);
				cameraFound = true;
				if (cam.isMain) break;
			}
			if (!cameraFound)
			{
				const glm::vec3 eye(4.0f, 3.0f, 4.0f);
				out.camera.position   = eye;
				out.camera.view       = glm::lookAt(eye, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
				out.camera.projection = glm::perspective(glm::radians(60.0f), aspectRatio, 0.1f, 1000.0f);
			}
		}
	}

	// ── Material slots ──────────────────────────────────────────────────────
	// The material slots of a multi-section mesh, ready for the draw: each
	// MeshSection's reference turned into a UUID. A baked UUID (packed build) is
	// taken as is — made resident, the streaming closure usually already did
	// that. A loose path is answered by the ContentManager itself while the
	// material is resident (idForPath, a pure lookup); only an unknown path goes
	// through loadAsset, and one that FAILED is remembered in `missing` (see
	// RenderExtractor::m_sectionMaterialMissing) so it is not retried — and
	// logged — every frame. An empty reference stays null = the mesh's own
	// material, which is what the backends resolve for a null materialAssetId
	// anyway.
	//
	// Takes the sections BY VALUE on purpose: resolveMaterialRef → loadAsset can
	// grow the dense asset vectors, and with them every StaticMeshAsset pointer
	// (and the materialPath strings it owns) dies mid-loop — the trap
	// documented on ContentManager's getters.
	HE::UUID resolveSectionMaterial(const MeshSection& sec, ContentManager& cm,
	                                std::unordered_set<std::string>& missing)
	{
		if (sec.materialId != HE::UUID{})
		{
			cm.ensureResident(sec.materialId);
			return sec.materialId;
		}
		if (sec.materialPath.empty()) return {};
		HE::UUID id = cm.idForPath(sec.materialPath);
		if (id == HE::UUID{} && !missing.contains(sec.materialPath))
		{
			const MaterialAsset* ma = cm.resolveMaterialRef({}, sec.materialPath);
			if (ma) id = ma->id;
			else    missing.insert(sec.materialPath);
		}
		return id;
	}

	std::vector<RenderSection> resolveSections(std::vector<MeshSection> sections,
	                                           ContentManager& cm,
	                                           std::unordered_set<std::string>& missing)
	{
		std::vector<RenderSection> out;
		out.reserve(sections.size());
		for (const MeshSection& sec : sections)
		{
			RenderSection rs;
			rs.indexOffset     = sec.indexOffset;
			rs.indexCount      = sec.indexCount;
			rs.materialAssetId = resolveSectionMaterial(sec, cm, missing);
			out.push_back(rs);
		}
		return out;
	}

	// ── The slots an ENTITY draws with ──────────────────────────────────────
	// One place for the precedence, shared by the static and the skinned path:
	// per slot, MaterialComponent::slotOverrides wins, then the whole-mesh
	// materialAssetId, then the slot's own material from the asset. `sections`
	// is the DRAWN mesh's table (a LOD level's, when one is active) and
	// `lod0Sections` the LOD0 mesh's when that is a different asset — empty
	// otherwise — so that slot overrides, which index LOD0's slots, reach the
	// level through HE::lodSlotMap.
	//
	// Answers the per-slot list for the draw, or EMPTY when the mesh draws
	// whole: a one-section mesh (every legacy asset, every primitive), and a
	// multi-section one under a whole-mesh override with no slot override on
	// top — exactly the pre-section single draw, batching included. `whole`
	// then receives the material that whole draw uses (null = the mesh's own).
	//
	// Both tables BY VALUE on purpose: resolving can loadAsset, which moves the
	// dense asset vectors and with them every mesh pointer (ContentManager.h).
	std::vector<RenderSection> resolveEntitySlots(std::vector<MeshSection> sections,
	                                              std::vector<MeshSection> lod0Sections,
	                                              const MaterialComponent* mc,
	                                              ContentManager& cm,
	                                              std::unordered_set<std::string>& missing,
	                                              HE::UUID& whole)
	{
		const HE::UUID matId       = mc ? mc->materialAssetId : HE::UUID{};
		const bool     slotOverrid = mc && mc->hasSlotOverride();
		whole = matId;

		// Section i of the drawn mesh → the entity's (LOD0's) slot. Identity
		// when the drawn mesh IS LOD0 (or there is no LOD at all).
		std::vector<int32_t> slotOf;
		if (!lod0Sections.empty()) slotOf = HE::lodSlotMap(sections, lod0Sections);
		auto slotFor = [&](size_t i) -> int32_t {
			if (slotOf.empty()) return static_cast<int32_t>(i);
			return slotOf[i];
		};
		// The LOD0 slot's material, for a section that resolves to none at all.
		auto lod0Material = [&](int32_t slot) -> HE::UUID {
			if (slot < 0 || static_cast<size_t>(slot) >= lod0Sections.size()) return {};
			return resolveSectionMaterial(lod0Sections[static_cast<size_t>(slot)], cm, missing);
		};

		if (sections.size() <= 1)
		{
			// Whole-mesh draw. The one slot may still be overridden by name —
			// through LOD0's table for a level — and the whole draw is then
			// that material instead of the mesh's own.
			const int32_t  slot = sections.empty() ? 0 : slotFor(0);
			const HE::UUID ov   = mc ? mc->slotOverride(slot) : HE::UUID{};
			if (ov != HE::UUID{}) whole = ov;
			else if (whole == HE::UUID{} && !sections.empty() &&
			         sections[0].materialId == HE::UUID{} && sections[0].materialPath.empty())
				whole = lod0Material(slot);
			return {};
		}
		// A whole-mesh override with nothing more specific on top replaces every
		// slot — the mesh draws whole with it, as it did before slots existed.
		if (matId != HE::UUID{} && !slotOverrid) return {};

		std::vector<RenderSection> out = resolveSections(std::move(sections), cm, missing);
		for (size_t i = 0; i < out.size(); ++i)
		{
			const int32_t  slot = slotFor(i);
			const HE::UUID ov   = mc ? mc->slotOverride(slot) : HE::UUID{};
			if (ov != HE::UUID{})            out[i].materialAssetId = ov;
			else if (matId != HE::UUID{})    out[i].materialAssetId = matId;
			else if (out[i].materialAssetId == HE::UUID{} && !lod0Sections.empty())
				out[i].materialAssetId = lod0Material(slot);
		}
		return out;
	}

	// The material the chosen LOD level carries of its own (the baked far landscape, LODLevel::materialId), or none.
	HE::UUID lodLevelMaterial(const LODComponent& lc)
	{
		if (lc.current == LODComponent::kRefined || lc.current == 0 || lc.current >= lc.levels.size()) return {};
		return lc.levels[lc.current].materialId;
	}

	// The LOD0 mesh's section table when the entity's LOD picked ANOTHER asset
	// to draw this frame — empty when the drawn mesh is LOD0 itself, there is
	// no LODComponent, or LOD0 is not resident. A copy, for the pointer reason
	// resolveEntitySlots gives.
	std::vector<MeshSection> lod0SectionsOf(entt::registry& reg, entt::entity e,
	                                        HE::UUID drawnMeshId, ContentManager& cm)
	{
		const auto* lod = reg.try_get<LODComponent>(e);
		if (!lod || lod->levels.empty()) return {};
		const HE::UUID lod0 = lod->levels[0].meshId;
		if (lod0 == HE::UUID{} || lod0 == drawnMeshId) return {};
		const StaticMeshAsset* m0 = cm.getStaticMesh(lod0);
		if (!m0) return {};
		return HE::meshSectionsOf(*m0);
	}

	// The mesh's object-space box, INVALID (= never culled) for a mesh registered without one. Require a
	// real, non-degenerate box: a mesh registered without a computed AABB leaves boundsMin==boundsMax=={0,0,0}
	// — "valid" but a zero-volume point, and culling against it drops the object the moment its pivot exits
	// the view.
	HE::AABB localBoundsOf(const StaticMeshAsset& m)
	{
		HE::AABB b;
		b.min = { m.boundsMin[0], m.boundsMin[1], m.boundsMin[2] };
		b.max = { m.boundsMax[0], m.boundsMax[1], m.boundsMax[2] };
		return (b.isValid() && b.max != b.min) ? b : HE::AABB{};
	}

	// Settles a LOD row of the cooked block (CookedStatic::lodFirst): what the walk builds for EACH level,
	// resolved once, so the fast path indexes the table by LODSystem's live choice. Serial: resolving a
	// slot may load an asset, which moves every mesh pointer, so each level is looked up fresh.
	//   Ready   every resident level is a one-section mesh that draws whole (the walk gives each an empty
	//           section list), the table holds the level's mesh, whole-draw material and world bounds. A level that
	//           is not resident (LODSystem streams it) keeps a null mesh id there: once it is drawn the fast path
	//           misses, and the walk settles the row again with it.
	//   Pending the drawn level or LOD0 (whose slots name every level's) is not resident yet: the walk draws it as
	//           it is and the next frame tries again.
	//   Walk    never fast: a level with several sections or no mesh id, a refined / stitched copy hooked in.
	// The caller has ruled out per-entity params, terrain chunks and the engine water.
	HE::CookedStatic::State settleLodRow(entt::registry& reg, HE::CookedStatic& c, int32_t row, entt::entity e,
	                                     const LODComponent& lod, HE::UUID drawn, const MaterialComponent* matComp,
	                                     const glm::mat4& world, ContentManager& cm,
	                                     std::unordered_set<std::string>& missing)
	{
		using State = HE::CookedStatic::State;
		const size_t n = lod.levels.size();
		if (n > 255 || lod.refinedMeshId != HE::UUID{} || lod.stitchedMeshId != HE::UUID{}) return State::Walk;
		// The level table slot, once per row: a retry (a level not resident yet) or a content change
		// rewrites it in place.
		if (c.lodFirst[row] < 0 || c.lodCount[row] != n)
		{
			c.lodFirst[row] = static_cast<int32_t>(c.levelMeshId.size());
			c.lodCount[row] = static_cast<uint8_t>(n);
			c.levelMeshId.resize(c.levelMeshId.size() + n);
			c.levelMaterialId.resize(c.levelMaterialId.size() + n);
			c.levelBounds.resize(c.levelBounds.size() + n);
		}
		const size_t first = static_cast<size_t>(c.lodFirst[row]);
		bool drawnIsLevel = false;
		for (size_t i = 0; i < n; ++i)
		{
			const HE::UUID id = lod.levels[i].meshId;
			if (id == HE::UUID{}) return State::Walk;
			const StaticMeshAsset* m = cm.getStaticMesh(id);
			if (!m)
			{
				if (i == 0 || id == drawn) return State::Pending;
				c.levelMeshId[first + i] = {};
				continue;
			}
			if (m->sections.size() > 1) return State::Walk;
			const HE::AABB local = localBoundsOf(*m);
			std::vector<MeshSection> table = m->sections;   // `m` is dead once the slots resolve
			HE::UUID whole;
			if (!resolveEntitySlots(std::move(table), lod0SectionsOf(reg, e, id, cm), matComp, cm, missing, whole).empty())
				return State::Walk;
			c.levelMeshId[first + i]     = id;
			c.levelMaterialId[first + i] = whole;
			c.levelBounds[first + i]     = local.isValid() ? local.transformed(world) : HE::AABB{};
			drawnIsLevel |= id == drawn;
		}
		// The entity draws a mesh that is none of its levels (LODSystem has not picked one yet, or something else
		// owns the mesh id): the fast path would never match it, so the row is walked rather than re-settled each frame.
		return drawnIsLevel ? State::Ready : State::Walk;
	}

	// ── Renderables ─────────────────────────────────────────────────────────
	// Two-phase build: sequential ECS read (no EnTT concurrency guarantees), then
	// parallel AABB/transform computation (pure math, no registry access).
	// KEEP THE PHASES APART: every registry / ContentManager read belongs in the
	// gather loop, the parallel_for must stay pure maths over `items`.
	// `cooked` (null = off) is the static-mesh block (HorizonScene/CookedStatic.h): its settled rows
	// are copied in phase 2, in the same slot the walk would give them, instead of being rebuilt.
	// The material the TILE landscape's ground is drawn with (RenderWorld::tileLandscapeMaterial). The landscape's own material
	// cannot be it in two cases, and then a derived asset is made (once, and again when what it is made from changes):
	//   * its graph reads a Runtime Virtual Texture. The ground's own draw reads no pages here (the RVT driver swaps in its consumer), and a
	//     read without a page is a flat grey, not the material: the derived graph is the one RVT OFF draws (matInlineRvt).
	//   * the landscape entity overrides parameters. A mesh draw carries the merged block per draw; the ground's draw has no such
	//     thing, so the values go into the derived graph's parameter nodes (the asset's own current values first, then the entity's).
	// Needs the graph: a packaged material (graph stripped) is returned as it is.
	HE::UUID tileGroundMaterial(ContentManager& cm, const HE::UUID& source, const MaterialComponent* mc)
	{
		static struct { HE::UUID source; uint64_t key = 0; HE::UUID derived; } cache;   // a scene has one tile landscape
		const MaterialAsset* ma = cm.getMaterial(source);
		if (!ma) return source;
		const bool rvt = ma->customShaderFragGlsl.find("heRvtSample(") != std::string::npos;
		const bool overridden = mc && !mc->paramOverrides.empty();
		// A material instance has no graph of its own: its parent's (groundGraphSource), else the RVT shader it copied draws the
		// ground without pages (flat white).
		if ((!rvt && !overridden) || !HE::landscape::groundGraphSource(cm, source)) return source;
		const uint64_t key = HE::landscape::tileGroundKey(cm, source, mc);
		if (cache.source == source && cache.key == key && cm.getMaterial(cache.derived)) return cache.derived;

		HE::MaterialGraph g;
		if (!HE::landscape::tileGroundGraph(cm, source, mc, g)) return source;
		g = HE::matInlineRvt(g);
		MaterialAsset a;
		a.type = HE::AssetType::Material;
		a.name = "TileLandscapeGround";
		a.nodeGraphJson = HE::materialGraphToJson(g);
		if (cache.derived != HE::UUID{} && cm.getMaterial(cache.derived)) cm.replaceMaterial(cache.derived, std::move(a));
		else cache.derived = cm.registerMaterial(std::move(a));
		cm.regenerateMaterialFromGraph(cache.derived);
		cache.source = source;
		cache.key = key;
		return cache.derived;
	}

	// `memo` null: build every object (the verify walk, HE_EXTRACT_INCREMENTAL=0). Else the objects
	// RenderExtractor::extract kept in out.objects are patched: see HE::MeshExtractMemo.
	void extractMeshes(entt::registry& reg, RenderWorld& out, ContentManager* contentManager,
	                   std::unordered_set<std::string>& sectionMaterialMissing, HE::CookedStatic* cooked,
	                   HE::MeshExtractMemo* memo)
	{

		// ── Landscape table (GI reflection paint sampling) ───────────────────
		// The tile landscape's entry, see below and GiLandscape.h.
		// The scene's Puddles slider, for the auto landscapes' GI entries (the default is the
		// component's own, so a scene with no Sky entity keeps the old puddle share).
		float puddleScale = EnvironmentComponent{}.puddleAmount;
		float season = 1.0f;   // Thema 330: an auto landscape that follows the season bounces its season's colours
		for (auto [ee, ec] : reg.view<EnvironmentComponent>().each()) { puddleScale = ec.puddleAmount; season = wrapSeason(ec.season); break; }
		// The group's season layout when the material is the one that reads it (it calls MF_Season), else null. A material
		// instance has no graph: its parent's (groundGraphSource), which also names the group. May load the parent.
		auto seasonLayoutOf = [](ContentManager& cm, const HE::UUID& mid, HE::AutoLandscapeSeasonLayout& lay) -> const HE::AutoLandscapeSeasonLayout* {
			const MaterialAsset* gs = HE::landscape::groundGraphSource(cm, mid);
			const int g = gs ? HE::autoLandscapeGroupOfMaterial(gs->id) : -1;
			if (g < 0 || gs->nodeGraphJson.find(HE::kSeasonFunctionPath) == std::string::npos) return nullptr;
			lay = HE::autoLandscapeSeasonLayout(static_cast<HE::AutoLandscapeGroupId>(g));
			return HE::autoLandscapeHasSeasons(lay) ? &lay : nullptr;
		};
		// The wind the engine water's wave knobs follow (windWaterParams).
		float windDir = 0.0f, windSpd = 1.0f;
		const bool windOn = sceneWind(reg, windDir, windSpd);
		// The TILE landscape's entry (LandscapeWorldComponent): its ground is no mesh entity, the GI kernels reach it through the
		// height clipmap a backend puts into its ray structure. With an Auto Landscape material (its own, else its texture group's)
		// a hit on it is coloured by the auto landscape's rule: grass, dirt, rock and snow by slope and height,
		// from the means of the material's own albedo array. Another material: no entry, the backend's flat ground colour.
		glm::vec3 groundTint(1.0f);   // SetLandscapeSeasonGroundTint, white unless a season tile landscape says otherwise
		glm::vec2 rockRule(0.0f);     // and its Rock Slope / Blend
		out.tileLandscapeIndex = -1;
		out.tileLandscapeMaterial = HE::UUID{};
		if (contentManager)
			for (auto [le, lw] : reg.view<LandscapeWorldComponent>().each())
			{
				if (!lw.enabled || lw.pack.empty()) continue;
				const auto* lmat = reg.try_get<MaterialComponent>(le);
				HE::UUID mid = lmat ? lmat->materialAssetId : HE::UUID{};
				if (mid == HE::UUID{} && lw.textureGroup >= 0 && lw.textureGroup < HE::kAutoLandscapeGroupCount)
					mid = HE::autoLandscapeGroup(static_cast<HE::AutoLandscapeGroupId>(lw.textureGroup)).materialId;
				const MaterialAsset* ma = mid != HE::UUID{} ? contentManager->getMaterial(mid) : nullptr;
				if (!ma) break;   // not loaded yet (the renderer loads the group's on its first frame)
				// What the ground is DRAWN with (may register an asset, which moves `ma`: fetched again below).
				out.tileLandscapeMaterial = tileGroundMaterial(*contentManager, mid, lmat);
				ma = contentManager->getMaterial(mid);
				if (!ma) break;
				HE::GiLandscape ls;
				auto ov = [lmat](const std::string& name, float& v) {
					if (lmat)
						for (const auto& o : lmat->paramOverrides)
							if (o.name == name) { v = o.value[0]; return true; }
					return false;
				};
				HE::AutoLandscapeSeasonLayout tileSeasonLayout{};
				const HE::AutoLandscapeSeasonLayout* tileSeasons = seasonLayoutOf(*contentManager, mid, tileSeasonLayout);
				ma = contentManager->getMaterial(mid);   // the parent's load moved it
				if (!ma) break;
				const int slot = HE::giAutoLandscapeParams(*ma, ov, ls, puddleScale);
				if (slot < 0 || ls.layerCount != HE::kGiLandAuto) break;
				// Copied out: resolving may loadAsset, which moves `ma`.
				const HE::UUID texId = static_cast<size_t>(slot) < ma->graphTextureIds.size() ? ma->graphTextureIds[slot] : HE::UUID{};
				const std::string texPath = static_cast<size_t>(slot) < ma->graphTexturePaths.size() ? ma->graphTexturePaths[slot] : std::string{};
				const TextureAsset* arr = contentManager->resolveTextureRef(texId, texPath);
				if (!arr || !HE::giAutoLandscapeSliceMeans(*arr, ls, tileSeasons, season)) break;
				// The far image is baked in summer; its shader recolours the ground by this season's ground against summer's.
				if (tileSeasons)
				{
					HE::GiLandscape summer;
					if (HE::giAutoLandscapeSliceMeans(*arr, summer, tileSeasons, 1.0f))
						groundTint = glm::vec3(ls.layerColor[0]) / glm::max(glm::vec3(summer.layerColor[0]), glm::vec3(1e-4f));
					rockRule = glm::vec2(ls.autoSlope.x, ls.autoSlope.y);
				}
				out.tileLandscapeIndex = static_cast<int32_t>(out.landscapes.size());
				out.landscapes.push_back(ls);
				break;
			}
		HE::SetLandscapeSeasonGroundTint(groundTint, rockRule.x, rockRule.y);

		auto meshView = reg.view<TransformComponent, MeshComponent>();
		// The entities in pool order, which is the order of out.objects: a view hands them out newest first, so a
		// spawn would move every slot; in pool order it appends, and a destroy refills only the hole (the
		// incremental walk keeps the rest in place, see below).
		std::vector<entt::entity> ents;
		ents.reserve(meshView.size_hint());
		for (const entt::entity e : meshView) ents.push_back(e);
		std::reverse(ents.begin(), ents.end());
		// Switched off (the Details panel's Active box, or an ancestor's) is a
		// second reason not to draw, beside the per-component visible flag;
		// the filter decides once per extract whether anything is off at all.
		const HE::ActiveFilter active(reg);
		// The component pools the walk asks about, fetched once and CONST: reg.try_get<T> finds its
		// pool by type on every call and, on a non-const registry, creates it when it is missing, which
		// two workers must not do at once. A pool that is empty answers no without looking at the entity at all.
		const entt::registry& creg        = reg;
		const auto*           matPool     = creg.storage<MaterialComponent>();
		const auto*           lodPool     = creg.storage<LODComponent>();

		// The walk runs wide in three phases over blocks of kBlock entities: (1) which entities draw,
		// (2) every drawing entity built straight into its slot of out.objects (the slots are the
		// prefix sums of phase 1, so the order is the serial walk's), (3) the multi-section meshes
		// serially, because resolving their slots may load an asset and writes the missing-material
		// set. Phases 1 and 2 only READ the registry and the ContentManager: its typed getters are
		// two hash probes and a slot read, and the maps are written by the thread that pumps the
		// loaders, which is this one and is waiting in parallel_for. A load in phase 3 can make a mesh
		// resident that phase 2 saw as missing: its objects then carry invalid bounds, which the
		// backend's refine fills in (the same fail-safe a mesh that streams in later has).
		constexpr size_t kBlock = 2048;
		const size_t     nBlocks = (ents.size() + kBlock - 1) / kBlock;
		struct Block
		{
			std::vector<uint32_t> keep;          // indices into `ents` of the entities that draw
			std::vector<uint32_t> needSections;  // out.objects slots of the multi-section / foreign-LOD0 ones
			std::vector<uint32_t> settleLod;     // out.objects slots of the cooked LOD rows to settle (serial)
			std::vector<uint32_t> dirty;         // kept walk: the slots rebuilt because an input changed
			size_t                first = 0;     // slot of keep[0]
		};
		std::vector<Block> blocks(nBlocks);
		const bool loadsInFlight = contentManager && contentManager->asyncInFlightCount() > 0;
		parallel_for(nBlocks, [&](size_t bi) {
			Block& blk = blocks[bi];
			const size_t from = bi * kBlock, to = std::min(ents.size(), from + kBlock);
			blk.keep.reserve(to - from);
			for (size_t i = from; i < to; ++i)
			{
				const entt::entity e = ents[i];
				if (!meshView.get<MeshComponent>(e).visible) continue; // hidden (e.g. a preloaded zone)
				if (active.off(e)) continue;
				// A mesh still loading (a streamed cell's) draws nothing until it is resident: the placeholder cube is
				// for a mesh that is not coming. Asked only while some load is in flight (free when nothing streams).
				if (loadsInFlight)
					if (const HE::UUID id = meshView.get<MeshComponent>(e).meshAssetId;
					    id != HE::UUID{} && !contentManager->isLoaded(id) && contentManager->isLoadPending(id)) continue;
				blk.keep.push_back(static_cast<uint32_t>(i));
			}
		}, "ExtractFilter", 1);
		size_t total = 0;
		for (Block& blk : blocks) { blk.first = total; total += blk.keep.size(); }
		// A kept object stays in its slot if the same entity draws there as in the walk that built it and its
		// inputs are the same. A spawn appends, a destroy moves the pool's last entity into the hole: both leave
		// every other slot where it was.
		std::vector<entt::entity> drawn;
		if (memo)
		{
			drawn.reserve(total);
			for (const Block& blk : blocks)
				for (const uint32_t i : blk.keep) drawn.push_back(ents[i]);
		}
		const bool   keepObjects = memo && memo->kept && out.objects.size() == memo->drawn.size();
		if (memo && !keepObjects) { HE_PROFILE_SCOPE_N("Extract::allDirty"); }   // its count = how often the kept objects were lost
		const size_t keptCount   = keepObjects ? out.objects.size() : 0;
		if (!keepObjects) out.objects.clear();
		out.objects.resize(total);
		if (memo)
		{
			memo->snap.resize(total);
			if (!keepObjects) memo->drawn.clear();
			memo->drawn.resize(keptCount);   // what was built; compared below, replaced after the walk
		}
		out.meshObjectCount = static_cast<uint32_t>(total);
		out.objectsAllDirty = !keepObjects;
		out.dirtyObjects.clear();

		// What one block learned about a one-section mesh: its validated bounds. 50k entities stand
		// on a few hundred meshes, and each lookup in the content manager is two hash probes; a
		// direct-mapped memo answers the repeats from cache. Misses and multi-section meshes take the
		// full path, as before.
		struct MeshMemo { HE::UUID id; HE::AABB bounds; bool valid = false; };
		parallel_for(nBlocks, [&](size_t bi) {
			Block& blk = blocks[bi];
			MeshMemo boundsMemo[256];
			for (size_t j = 0; j < blk.keep.size(); ++j)
			{
				const entt::entity e    = ents[blk.keep[j]];
				const size_t       slot = blk.first + j;
				RenderObject&      obj  = out.objects[slot];
				if (memo)
				{
					const TransformComponent& tc  = meshView.get<TransformComponent>(e);
					const MeshComponent&      mcm = meshView.get<MeshComponent>(e);
					const MaterialComponent*  mcp = (matPool && matPool->contains(e)) ? &matPool->get(e) : nullptr;
					const LODComponent*       lcp = (lodPool && lodPool->contains(e)) ? &lodPool->get(e) : nullptr;
					HE::MeshSnap&             sn  = memo->snap[slot];
					if (keepObjects)
					{
						if (slot < keptCount && memo->drawn[slot] == e && HE::snapMatches(sn, tc, mcm, mcp, lcp)) continue;
						obj = RenderObject{};
						blk.dirty.push_back(static_cast<uint32_t>(slot));
					}
					HE::snapRecord(sn, tc, mcm, mcp, lcp);
				}
				// A settled row of the cooked block: its object is what the full path below wrote
				// the first time, so it is copied, not rebuilt. (visible / Active were decided in phase 1.)
				const int32_t row = cooked ? cooked->rowOf(e) : -1;
				if (row >= 0 && cooked->state[row] == HE::CookedStatic::State::Ready)
				{
					const HE::UUID* meshId = &cooked->meshId[row];
					const HE::UUID* matId  = &cooked->materialId[row];
					const HE::AABB* bounds = &cooked->worldBounds[row];
					bool            hit    = true;
					if (const int32_t first = cooked->lodFirst[row]; first >= 0)
					{
						// A LOD row: LODSystem already picked the level (lod.current, with its hysteresis) and
						// wrote that mesh into the entity, so the row only looks up what that level builds.
						// A different mesh than the level's (a swap nothing reported) is walked and re-settled.
						hit = false;
						if (lodPool && lodPool->contains(e))
						{
							const uint8_t cur = lodPool->get(e).current;
							const size_t  at  = static_cast<size_t>(first) + cur;
							if (cur < cooked->lodCount[row] && meshView.get<MeshComponent>(e).meshAssetId == cooked->levelMeshId[at])
							{
								meshId = &cooked->levelMeshId[at];
								matId  = &cooked->levelMaterialId[at];
								bounds = &cooked->levelBounds[at];
								hit    = true;
							}
						}
					}
					if (hit)
					{
						obj.meshAssetId     = *meshId;
						obj.materialAssetId = *matId;
						obj.transform       = cooked->world[row];
						obj.worldBounds     = *bounds;
						obj.entityId        = static_cast<uint32_t>(e);
						obj.lod             = cooked->lod[row];
						obj.castsShadow     = cooked->castsShadow[row] != 0;
						obj.receivesShadow  = cooked->receivesShadow[row] != 0;
						continue;
					}
				}
				auto [t, mesh] = meshView.get<TransformComponent, MeshComponent>(e);
				obj.meshAssetId    = mesh.meshAssetId;
				obj.transform      = t.worldMatrix;
				obj.entityId       = static_cast<uint32_t>(e);
				obj.lod            = static_cast<uint8_t>(mesh.lodBias);
				obj.castsShadow    = mesh.castsShadow;
				obj.receivesShadow = mesh.receivesShadow;
				HE::UUID matId{};
				const MaterialComponent* matComp = (matPool && matPool->contains(e)) ? &matPool->get(e) : nullptr;
				if (matComp)
				{
					matId = matComp->materialAssetId;
					// Per-entity param overrides → merge into a full HeParams block now. Empty when
					// the entity has no overrides / no material.
					if (!matComp->paramOverrides.empty() && contentManager)
						if (const MaterialAsset* ma = contentManager->getMaterial(matId))
						{
							std::vector<float> block(HE::kMatParamFloats, 0.0f); // kMatMaxParams vec4 slots
							const size_t n = std::min(ma->shaderParamData.size(), size_t(HE::kMatParamFloats));
							std::copy(ma->shaderParamData.begin(), ma->shaderParamData.begin() + n, block.begin());
							for (const auto& ov : matComp->paramOverrides)
								for (size_t k = 0; k < ma->graphParamNames.size() && k < size_t(HE::kMatMaxParams); ++k)
									if (ma->graphParamNames[k] == ov.name)
									{
										for (int c = 0; c < 4; ++c) block[k * 4 + c] = ov.value[c];
										break;
									}
							obj.paramOverride = std::move(block);
						}
					// Water waves under the scene's wind, by contract rather than by asset: a material that
					// exposes the three wave-train knobs WaveA, WaveB and WaveC has them turned and scaled by
					// the wind (an entity's own override of one is kept) — unless it tessellates, whose swell is
					// geometry the CPU (water physics, underwater camera) evaluates from the unwound knobs.
					if (contentManager)
						if (const MaterialAsset* ma = contentManager->getMaterial(matId); ma && windDrivesWaves(*ma))
						{
							if (memo) memo->snap[slot].always = true;   // the wind is no input the memo holds
							if (windOn) windWaterParams(*ma, matComp, windDir, windSpd, obj.paramOverride);
						}
				}
				// A far LOD level that carries a material of its own (the baked far landscape) is drawn with it,
				// whatever the entity's material is, while that level is the chosen one.
				if (lodPool && lodPool->contains(e))
				{
					const HE::UUID levelMat = lodLevelMaterial(lodPool->get(e));
					if (levelMat != HE::UUID{})
					{
						matId = levelMat;
						obj.paramOverride.clear();
					}
				}
				const LODComponent* lodComp = (lodPool && lodPool->contains(e)) ? &lodPool->get(e) : nullptr;
				const bool ownLod0 = !lodComp || lodComp->levels.empty()
				                  || lodComp->levels[0].meshId == HE::UUID{}
				                  || lodComp->levels[0].meshId == mesh.meshAssetId;
				// Look up the real object-space bounds (a read; the culler fills them in at the end).
				HE::AABB local;   // invalid -> world bounds stay invalid (never culled)
				enum class Kind { Unresolved, OneSection, Sections } kind = Kind::Unresolved;
				MeshMemo& memoSlot = boundsMemo[std::hash<HE::UUID>{}(mesh.meshAssetId) & 255u];
				if (contentManager && memoSlot.valid && memoSlot.id == mesh.meshAssetId && ownLod0)
				{
					local = memoSlot.bounds;   // a one-section mesh already seen by this block
					kind  = Kind::OneSection;
				}
				else if (contentManager)
					if (const StaticMeshAsset* m = contentManager->getStaticMesh(mesh.meshAssetId))
					{
						local = localBoundsOf(*m);
						if (m->sections.size() <= 1) { memoSlot.id = mesh.meshAssetId; memoSlot.bounds = local; memoSlot.valid = true; }
						// A one-section mesh with no other LOD0 to map its slot through needs no table:
						// resolveEntitySlots answers it with an empty list and the whole draw's material
						// (docs/perf-audit/frame-parallelism-audit-2026-10-26.md, lever 3). Everything
						// else resolves its slots serially below.
						kind = (m->sections.size() <= 1 && ownLod0) ? Kind::OneSection : Kind::Sections;
					}
				if (kind == Kind::OneSection)
				{
					const HE::UUID ov = matComp ? matComp->slotOverride(0) : HE::UUID{};
					if (ov != HE::UUID{}) matId = ov;
					if (matComp && matId != matComp->materialAssetId) obj.paramOverride.clear();
				}
				else if (kind == Kind::Sections) blk.needSections.push_back(static_cast<uint32_t>(slot));
				obj.materialAssetId = matId;
				obj.worldBounds     = local.isValid() ? local.transformed(t.worldMatrix) : HE::AABB{};
				// Settle the entity's row (each entity is in one block, so a row has one writer).
				// Not resolved yet (mesh not resident) stays Pending and is walked again next frame. A final
				// one-section result with nothing that varies per frame is kept; the rest is walked for good:
				// own params and the engine water's wind-driven ones.
				// A LOD row is settled for all its levels at once in phase 3, whatever level this frame drew.
				const bool lodRow = lodComp && lodComp->levels.size() > 1;
				if (row >= 0 && (kind != Kind::Unresolved || lodRow))
				{
					const bool steady = !(matComp && !matComp->paramOverrides.empty())
					                 && matId != HE::kEngineWaterMaterialId;
					const bool fixed = kind == Kind::OneSection && steady && !lodRow;
					if (lodRow && steady && contentManager)
					{
						// Walk is settleLodRow's final verdict: not settled again (each settle copies the sections) until
						// an un-cook, a rebuild or a content change sends the row back to Pending.
						if (cooked->state[row] != HE::CookedStatic::State::Walk)
						{
							cooked->state[row] = HE::CookedStatic::State::Pending;
							blk.settleLod.push_back(static_cast<uint32_t>(slot));
						}
					}
					else cooked->state[row] = fixed ? HE::CookedStatic::State::Ready : HE::CookedStatic::State::Walk;
					if (fixed)
					{
						cooked->meshId[row]         = obj.meshAssetId;
						cooked->materialId[row]     = obj.materialAssetId;
						cooked->world[row]          = obj.transform;
						cooked->worldBounds[row]    = obj.worldBounds;
						cooked->lod[row]            = obj.lod;
						cooked->castsShadow[row]    = obj.castsShadow ? 1 : 0;
						cooked->receivesShadow[row] = obj.receivesShadow ? 1 : 0;
					}
				}
			}
		}, "ExtractMeshes", 1);
		if (keepObjects)
			for (const Block& blk : blocks) out.dirtyObjects.insert(out.dirtyObjects.end(), blk.dirty.begin(), blk.dirty.end());
		if (memo) memo->drawn = std::move(drawn);

		// Phase 3: material slots of the multi-section meshes, serial and in slot order. After the
		// entity's overrides (see resolveEntitySlots for the precedence and for when the list stays
		// empty = the unchanged whole-mesh draw). `m` is dead after this (resolving may load), which is
		// why the table is copied out.
		for (const Block& blk : blocks)
			for (const uint32_t slot : blk.needSections)
			{
				RenderObject& obj = out.objects[slot];
				const entt::entity e = static_cast<entt::entity>(obj.entityId);
				const StaticMeshAsset* m = contentManager ? contentManager->getStaticMesh(obj.meshAssetId) : nullptr;
				if (!m) continue;
				const MaterialComponent* matComp = (matPool && matPool->contains(e)) ? &matPool->get(e) : nullptr;
				std::vector<MeshSection> table = m->sections;
				obj.sections = resolveEntitySlots(std::move(table),
				                                  lod0SectionsOf(reg, e, obj.meshAssetId, *contentManager),
				                                  matComp, *contentManager,
				                                  sectionMaterialMissing, obj.materialAssetId);
				// The param block was merged for the whole-mesh material; a whole draw that a slot
				// override redirected elsewhere draws that material plain.
				if (matComp && obj.materialAssetId != matComp->materialAssetId) obj.paramOverride.clear();
				// resolveEntitySlots answers with the ENTITY's material, which drops the level's own one the gather
				// loop chose: a far level (a mesh that is not LOD0) always comes through here. A level material is a
				// whole-mesh draw.
				if (const auto* lodc = reg.try_get<LODComponent>(e))
					if (const HE::UUID levelMat = lodLevelMaterial(*lodc); levelMat != HE::UUID{})
					{
						obj.materialAssetId = levelMat;
						obj.sections.clear();
						obj.paramOverride.clear();
					}
			}

		// The cooked LOD rows, after their objects are final: every level's object is resolved and kept, the
		// row goes Ready (or Walk / stays Pending, see settleLodRow). Serial, in slot order.
		for (const Block& blk : blocks)
			for (const uint32_t slot : blk.settleLod)
			{
				const RenderObject&      obj     = out.objects[slot];
				const entt::entity       e       = static_cast<entt::entity>(obj.entityId);
				const int32_t            row     = cooked->rowOf(e);
				const MaterialComponent* matComp = (matPool && matPool->contains(e)) ? &matPool->get(e) : nullptr;
				const auto state = settleLodRow(reg, *cooked, row, e, lodPool->get(e), obj.meshAssetId, matComp, obj.transform,
				                                *contentManager, sectionMaterialMissing);
				cooked->state[row] = state;
				if (state == HE::CookedStatic::State::Ready)
				{
					cooked->world[row]          = obj.transform;
					cooked->lod[row]            = obj.lod;
					cooked->castsShadow[row]    = obj.castsShadow ? 1 : 0;
					cooked->receivesShadow[row] = obj.receivesShadow ? 1 : 0;
				}
			}
	}

	// HE_EXTRACT_VERIFY=1: the full walk into a scratch world, compared object by object with the
	// kept prefix of `out`. Only what the walk writes: the PBR scalars are the backends' (resolved
	// again on every frame), and a box the walk left invalid is one a backend may have refined since.
	size_t verifyMeshObjects(entt::registry& reg, const RenderWorld& out, ContentManager* cm,
	                         std::unordered_set<std::string>& sectionMaterialMissing)
	{
		RenderWorld ref;
		extractMeshes(reg, ref, cm, sectionMaterialMissing, nullptr, nullptr);
		if (ref.objects.size() != out.meshObjectCount)
		{
			HE_LOG_ERROR(RHI, "Extract verify: %zu mesh objects in the full walk, %u kept", ref.objects.size(), out.meshObjectCount);
			return 1;
		}
		size_t bad = 0;
		for (size_t i = 0; i < ref.objects.size(); ++i)
		{
			const RenderObject& a = out.objects[i];
			const RenderObject& b = ref.objects[i];
			const char* field = nullptr;
			if (a.entityId != b.entityId) field = "entity";
			else if (a.meshAssetId != b.meshAssetId) field = "mesh";
			else if (a.materialAssetId != b.materialAssetId) field = "material";
			else if (std::memcmp(&a.transform, &b.transform, sizeof a.transform) != 0) field = "transform";
			else if (b.worldBounds.isValid() && (a.worldBounds.min != b.worldBounds.min || a.worldBounds.max != b.worldBounds.max)) field = "bounds";
			else if (a.lod != b.lod || a.castsShadow != b.castsShadow || a.receivesShadow != b.receivesShadow
			         || a.contributesAO != b.contributesAO) field = "flags";
			else if (a.paramOverride != b.paramOverride) field = "params";
			else if (a.instanceTint != b.instanceTint || a.weightmapTextureId != b.weightmapTextureId
			         || a.landscapeLayerWeights != b.landscapeLayerWeights || a.landscapeIndex != b.landscapeIndex
			         || a.instanceBlock != b.instanceBlock) field = "landscape/tint";
			else if (a.sections.size() != b.sections.size()) field = "sections";
			else
				for (size_t k = 0; k < a.sections.size() && !field; ++k)
					if (a.sections[k].indexOffset != b.sections[k].indexOffset || a.sections[k].indexCount != b.sections[k].indexCount
					    || a.sections[k].materialAssetId != b.sections[k].materialAssetId) field = "sections";
			if (!field) continue;
			if (++bad <= 8) HE_LOG_ERROR(RHI, "Extract verify: object %zu (entity %u) differs in %s", i, b.entityId, field);
		}
		return bad;
	}

	// ── GI height clipmap of a tile landscape (Thema 326, step 4) ─────────────
	// The one GI height field of a world: every GI-heightfield
	// backend (GL, Vulkan, D3D11) turns its whole shadow-heightfield path off the moment
	// RenderWorld::heightfields holds more than one, so this never adds a second.
	// kLandscapeGiHeightfieldKey itself lives in RenderWorld.h, next to GiHeightfield: the GI
	// reflection kernels' CPU-side binding code (OpenGLRenderer.cpp) needs the same sentinel to
	// gate their tile-landscape-only ray-march branch.
	void extractLandscapeGiHeightfield(HorizonWorld& world, RenderWorld& out)
	{
		// Also called for a frame that reuses its walk (extract(), the reuse branch), which keeps the list: the entry is
		// brought up to date instead of outliving the runtime, the switch and a new version of the clipmap. Nothing is copied
		// while it is current.
		const HE::LandscapeRuntime* lr = world.landscapeRuntime();
		// HE_LANDSCAPE_PASSES=0, the A/B switch of landscape_gpu_check: the ground in the scene pass alone.
		const bool want = HE::landscapePassesOn() && lr && lr->giHeightfield().active();
		out.tileLandscapeBounds = HE::AABB{};
		if (want)
		{
			const glm::dvec2 size = lr->worldSizeM();
			const glm::dvec3 o = world.origin();
			const float y0 = lr->config().heightMinM - static_cast<float>(o.y);
			out.tileLandscapeBounds.min = glm::vec3(static_cast<float>(-o.x), y0, static_cast<float>(-o.z));
			out.tileLandscapeBounds.max = glm::vec3(static_cast<float>(size.x - o.x), y0 + lr->config().heightScaleM, static_cast<float>(size.y - o.z));
		}
		// The far ground (RenderWorld::tileLandscapeFar): the same translation as the clipmap's below, moved with the origin.
		// HE_LANDSCAPE_GI_FAR=0 leaves it out, for a picture with and without it.
		static const bool farOn = [] { const char* e = std::getenv("HE_LANDSCAPE_GI_FAR"); return !(e && *e == '0'); }();
		const HE::LandscapeGiHeightfield* fg = want && farOn && lr->giFarHeightfield().active() ? &lr->giFarHeightfield() : nullptr;
		if (!fg) out.tileLandscapeFar = GiHeightfield{};
		else
		{
			GiHeightfield& f = out.tileLandscapeFar;
			if (f.version != fg->version) { f.data = fg->data; f.res = fg->res; f.version = fg->version; f.key = kLandscapeGiHeightfieldKey; f.size = { fg->sizeX, fg->sizeZ }; }
			glm::mat4 m(1.0f);
			m[3] = glm::vec4(static_cast<float>(fg->centreAbsolute.x - world.origin().x), static_cast<float>(-world.origin().y),
			                 static_cast<float>(fg->centreAbsolute.z - world.origin().z), 1.0f);
			f.worldToLocal = glm::inverse(m);
		}
		const auto old = std::find_if(out.heightfields.begin(), out.heightfields.end(),
		                              [](const GiHeightfield& h) { return h.key == kLandscapeGiHeightfieldKey; });
		if (old != out.heightfields.end())
		{
			if (want && old->version == lr->giHeightfield().version) return;
			out.heightfields.erase(old);
		}
		if (!want || !out.heightfields.empty()) return;
		const HE::LandscapeGiHeightfield& g = lr->giHeightfield();
		GiHeightfield hf;
		hf.data    = g.data;
		hf.res     = g.res;
		hf.version = g.version;
		hf.key     = kLandscapeGiHeightfieldKey;
		// The clipmap's local space is centred on its window, same as a TerrainComponent's (see
		// LandscapeTileTerrain.h): a pure translation to the window's centre, origin-relative.
		// y: the clipmap's heights are ABSOLUTE metres, so local y = relative y + origin.y (a floating origin that is not at
		// height 0 would otherwise put the whole field origin.y too high).
		const glm::vec3 centreRel(static_cast<float>(g.centreAbsolute.x - world.origin().x), static_cast<float>(-world.origin().y),
		                          static_cast<float>(g.centreAbsolute.z - world.origin().z));
		glm::mat4 worldMatrix(1.0f);
		worldMatrix[3] = glm::vec4(centreRel, 1.0f);
		hf.worldToLocal = glm::inverse(worldMatrix);
		hf.size = { g.sizeX, g.sizeZ };
		out.heightfields.push_back(std::move(hf));
	}

	// ── ParticleGraph particles ────────────────────────────────────────────────
	// Three ways out, by ParticleEmitterConfig::billboard and the backend:
	//
	//  * Sprite on a backend with the instanced sprite pass (GL, Metal, Vulkan): one
	//    ParticleBatch per emitter, raw position/size/t01 per particle, GPU-instanced
	//    (HorizonRendering::ParticleShaderTemplates) with a shader baked from `config`'s
	//    color/alpha-over-life endpoints. Size stays CPU-lerped (one scalar).
	//
	//  * Streak / Puff, on every backend: one RibbonBatch per emitter, a quad per
	//    particle in WORLD space, drawn with the emitter's material through the trails'
	//    path — the ordinary mesh vertex layout, the graph pipelines, the blended pass,
	//    ONE draw per emitter on all five backends. A per-particle RenderObject cannot
	//    carry a spray: the blended pass draws a translucent graph material once per
	//    instance (D3D12 has 1024 such draws a frame), and the distance sort breaks any
	//    run of equal tints. The quads are written back to front. What the material gets
	//    (particleBandUv): the quad's own UV in fract(uv), the particle's alpha over life
	//    as floor(uv.y) / kParticleBandLevels, a fixed per-particle seed as
	//    floor(uv.x) / kParticleBandLevels. The colour is the material's.
	//
	//  * Sprite on a backend without the sprite pass (D3D11, D3D12, Software):
	//    one camera-facing RenderObject per particle with the emitter's material, its
	//    colour/alpha over life in instanceTint (rgb colour, a alpha), as the engine drew
	//    particles before the sprite pass existed.
	//
	// Neither billboards nor bands cast shadows, shade AO, occlude or enter a GI/RT
	// scene (castsShadow/contributesAO false, the precipitation rule).
	struct BillboardInput {
		glm::vec3 position;
		glm::vec3 velocity;
		float     size;
		float     seed;       // 0..1, fixed for the particle's life
		float     alpha;      // 0..1 at its point of life
		glm::vec3 color;
	};
	struct BillboardEmitter {
		HE::UUID  meshId;
		HE::UUID  materialId;
		uint32_t  entityId;
		size_t    end;        // one-past-last index into the inputs
	};

	// A particle's fixed 0..1 seed. Its lifetime was drawn at random and never changes,
	// so its bits are one: no field on Particle, the same value every frame.
	float particleSeed(float maxLifetime)
	{
		uint32_t h;
		std::memcpy(&h, &maxLifetime, sizeof h);
		h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
		return static_cast<float>(h & 0xFFFFFFu) / 16777216.0f;
	}

	// The billboard's two in-plane axes, each scaled to its full extent across the
	// unit quad: `right` the width, `up` the height. `look` points from the particle
	// to the camera (unit). Sprite and Puff are square and face the camera; a Puff is
	// turned by its seed. A Streak lies along the velocity as the camera sees it, size
	// + seen speed * stretch long: a drop falling past is a long streak, one falling
	// straight at the camera a short one.
	void billboardAxes(uint8_t kind, const glm::vec3& look, const glm::vec3& velocity, float size,
	                   float stretch, float seed, glm::vec3& right, glm::vec3& up)
	{
		if (kind == static_cast<uint8_t>(HE::ParticleBillboard::Streak))
		{
			const glm::vec3 v  = velocity - look * glm::dot(velocity, look);
			const float     vl = glm::length(v);
			glm::vec3 u = vl > 1e-4f ? v / vl : glm::vec3(0, 1, 0) - look * look.y;
			if (glm::length(u) < 1e-4f) u = glm::vec3(1, 0, 0);
			u = glm::normalize(u);
			right = glm::normalize(glm::cross(u, look)) * size;
			up    = u * (size + vl * stretch);
			return;
		}
		glm::vec3 r = glm::cross(glm::vec3(0, 1, 0), look);
		if (glm::length(r) < 1e-4f) r = glm::vec3(1, 0, 0);
		r = glm::normalize(r);
		glm::vec3 u = glm::cross(look, r);
		if (kind == static_cast<uint8_t>(HE::ParticleBillboard::Puff))
		{
			// Turned by the particle's own angle: a cloud of puffs is not one shape repeated.
			const float a = seed * 6.2831853f, c = std::cos(a), s = std::sin(a);
			const glm::vec3 rr = r * c + u * s;
			u = u * c - r * s;
			r = rr;
		}
		right = r * size;
		up    = u * size;
	}

	// The memory of the bands (particles, foam, trails), handed from one frame's RenderWorld to the next frame's
	// bands. A waterfall's band is ~1 MB of vertices a frame, a hundred obstacles' foam as much in 12 KB pieces;
	// freed and allocated anew every frame, the heap gives the pages back and every one of them faults in again
	// (0.1 ms for 6000 drops, 0.3 ms for 100 foam bands, measured). Per thread: a view is extracted on the thread
	// that renders it, into the RenderWorld it keeps. Kept by size class (capacity in [2^c, 2^(c+1))), so a band the
	// size of last frame's finds its buffer at once; never more than kBandRecycleBytes in all.
	constexpr size_t kBandRecycleBytes = 32u << 20;
	struct BandMemory
	{
		static constexpr int kClasses = 48;
		std::vector<std::vector<float>>    floats[kClasses];
		std::vector<std::vector<uint32_t>> indices[kClasses];
		size_t bytes = 0;   // held in all
	};
	BandMemory& bandMemory()
	{
		thread_local BandMemory m;
		return m;
	}
	template<typename T>
	void recycleBand(std::vector<std::vector<T>>* pool, size_t& bytes, std::vector<T>& v)
	{
		const size_t cap = v.capacity();
		if (cap == 0 || bytes + cap * sizeof(T) > kBandRecycleBytes) return;
		const int c = static_cast<int>(std::bit_width(cap)) - 1;
		if (c >= BandMemory::kClasses) return;
		bytes += cap * sizeof(T);
		pool[c].push_back(std::move(v));
	}
	// Before `out` is cleared for a new walk: its band buffers go to the pool. What is still in the pool was not
	// asked for during a whole walk, and goes: the pool holds one walk's bands, never a growing heap of them.
	void recycleBands(RenderWorld& out)
	{
		BandMemory& m = bandMemory();
		for (auto& list : m.floats)  list.clear();
		for (auto& list : m.indices) list.clear();
		m.bytes = 0;
		for (RibbonBatch& rb : out.ribbonBatches)
		{
			recycleBand(m.floats, m.bytes, rb.vertices);
			recycleBand(m.indices, m.bytes, rb.indices);
		}
	}
	// An empty buffer that holds n elements without growing: from the pool (its own size class first, then any
	// bigger one), else a new one.
	template<typename T>
	std::vector<T> takeBand(std::vector<std::vector<T>>* pool, size_t& bytes, size_t n)
	{
		std::vector<T> v;
		if (n == 0) return v;
		for (int c = static_cast<int>(std::bit_width(n)) - 1; c < BandMemory::kClasses; ++c)
		{
			std::vector<std::vector<T>>& list = pool[c];
			for (size_t i = list.size(); i-- > 0;)
			{
				if (list[i].capacity() < n) continue;   // only in n's own class can one be too small
				v = std::move(list[i]);
				if (i + 1 != list.size()) list[i] = std::move(list.back());
				list.pop_back();
				bytes -= v.capacity() * sizeof(T);
				v.clear();
				return v;
			}
		}
		v.reserve(n);
		return v;
	}

	// Ascending on the keys: an LSD radix sort of their bits (a non-negative float orders as its bits do), three
	// passes of 11 bits, stable. A comparison sort of a waterfall's 6000 distances was 0.2 ms a frame (measured).
	void sortByKey(std::vector<std::pair<float, uint32_t>>& v, std::vector<std::pair<float, uint32_t>>& tmp)
	{
		constexpr int kBits = 11, kBuckets = 1 << kBits;
		const size_t n = v.size();
		tmp.resize(n);
		auto digit = [](float f, int shift) {
			uint32_t u;
			std::memcpy(&u, &f, sizeof u);
			return (u >> shift) & static_cast<uint32_t>(kBuckets - 1);
		};
		std::pair<float, uint32_t>* src = v.data();
		std::pair<float, uint32_t>* dst = tmp.data();
		for (int pass = 0; pass < 3; ++pass)
		{
			const int shift = pass * kBits;
			uint32_t at[kBuckets] = {};
			for (size_t i = 0; i < n; ++i) ++at[digit(src[i].first, shift)];
			uint32_t sum = 0;
			for (uint32_t& c : at) { const uint32_t k = c; c = sum; sum += k; }
			for (size_t i = 0; i < n; ++i) dst[at[digit(src[i].first, shift)]++] = src[i];
			std::swap(src, dst);
		}
		v.swap(tmp);   // an odd number of passes: the sorted keys are in tmp's buffer
	}

	// One Streak/Puff emitter's particles as a band of world-space quads. Gathered (with each particle's distance
	// key and the largest extent a quad can reach), sorted on that key (the keys with their indices, radix), then
	// every quad written back to front into its own fixed place in parallel: the band of a waterfall is thousands
	// of quads every frame.
	void particleBand(const HE::ParticleEmitterConfig& config, const std::vector<Particle>& particles,
	                  uint32_t entityId, const glm::vec3& camPos, std::vector<BillboardInput>& scratch,
	                  std::vector<std::pair<float, uint32_t>>& order, std::vector<std::pair<float, uint32_t>>& sortTmp,
	                  RenderWorld& out)
	{
		scratch.clear();
		scratch.reserve(particles.size());
		order.clear();
		order.reserve(particles.size());
		const float stretch = std::max(config.stretch, 0.0f);
		float reach = 0.0f;   // the half diagonal of the largest quad: the bounds' margin around the positions
		for (const Particle& p : particles)
		{
			if (p.lifetime <= 0.0f || p.maxLifetime <= 0.0f) continue;
			const float t01  = std::clamp(1.0f - p.lifetime / p.maxLifetime, 0.0f, 1.0f);
			const float size = config.startSize + (config.endSize - config.startSize) * t01;
			if (!(size > 0.0f)) continue;
			float alpha = std::clamp(config.startAlpha + (config.endAlpha - config.startAlpha) * t01, 0.0f, 1.0f);
			if (config.fadeIn > 0.0f && t01 < config.fadeIn)
			{
				const float k = t01 / config.fadeIn;
				alpha *= k * k * (3.0f - 2.0f * k);        // smoothstep in: a soft edge where the sheet is born
			}
			if (particleBandLevel(alpha) == 0) continue;   // faded out: nothing to draw
			const glm::vec3 d = p.position - camPos;
			order.emplace_back(glm::dot(d, d), static_cast<uint32_t>(scratch.size()));
			scratch.push_back({ p.position, p.velocity, size, particleSeed(p.maxLifetime), alpha, glm::vec3(1.0f) });
			reach = std::max(reach, 0.5f * (size + size + glm::length(p.velocity) * stretch));
		}
		if (scratch.empty()) return;
		// Near to far here; written far to near below: the far drops blend first, as the blended pass does with
		// whole draws.
		sortByKey(order, sortTmp);

		RibbonBatch rb;
		rb.materialAssetId = config.materialAssetId;
		rb.entityId        = entityId;
		const size_t n = scratch.size();
		BandMemory& memory = bandMemory();
		rb.vertices = takeBand(memory.floats, memory.bytes, n * 4 * 8);
		rb.indices  = takeBand(memory.indices, memory.bytes, n * 6);
		rb.vertices.resize(n * 4 * 8);
		rb.indices.resize(n * 6);
		for (const BillboardInput& in : scratch) rb.worldBounds.expand(in.position);
		rb.worldBounds.expand(rb.worldBounds.min - glm::vec3(reach));
		rb.worldBounds.expand(rb.worldBounds.max + glm::vec3(reach));
		const uint8_t kind = config.billboard;
		float*    vtx = rb.vertices.data();
		uint32_t* idx = rb.indices.data();
		parallel_for(n, [&](size_t i) {
			const BillboardInput& in = scratch[order[n - 1 - i].second];
			glm::vec3 look = camPos - in.position;
			const float d  = glm::length(look);
			glm::vec3 right(0.0f), up(0.0f);   // a particle on the camera: a quad of no area
			if (d > 1e-4f)
			{
				look /= d;
				billboardAxes(kind, look, in.velocity, in.size, stretch, in.seed, right, up);
			}
			else
				look = glm::vec3(0, 1, 0);
			const glm::vec2 uv0 = particleBandUv(in.seed, in.alpha, 0.0f, 0.0f);
			const glm::vec2 uv1 = particleBandUv(in.seed, in.alpha, 1.0f, 1.0f);
			const glm::vec3 corner[4] = { in.position - 0.5f * right - 0.5f * up, in.position + 0.5f * right - 0.5f * up,
			                              in.position + 0.5f * right + 0.5f * up, in.position - 0.5f * right + 0.5f * up };
			const glm::vec2 uv[4] = { { uv0.x, uv0.y }, { uv1.x, uv0.y }, { uv1.x, uv1.y }, { uv0.x, uv1.y } };
			float* v = vtx + i * 32;
			for (int k = 0; k < 4; ++k, v += 8)
			{
				v[0] = corner[k].x; v[1] = corner[k].y; v[2] = corner[k].z;
				v[3] = look.x;      v[4] = look.y;      v[5] = look.z;
				v[6] = uv[k].x;     v[7] = uv[k].y;
			}
			const uint32_t base = static_cast<uint32_t>(i * 4);
			uint32_t* q = idx + i * 6;
			q[0] = base; q[1] = base + 1; q[2] = base + 2; q[3] = base; q[4] = base + 2; q[5] = base + 3;
		}, "ExtractParticleBand");
		out.ribbonBatches.push_back(std::move(rb));
	}

	void extractParticleBatches(entt::registry& reg, RenderWorld& out, bool nativeSprites)
	{
		std::vector<BillboardInput>   bin;
		std::vector<BillboardEmitter> bem;
		// The bands' working memory, kept by the thread from walk to walk (it grows to the largest emitter once).
		thread_local std::vector<BillboardInput>              scratch;
		thread_local std::vector<std::pair<float, uint32_t>> order, sortTmp;
		size_t bandEmitters = 0, bandParticles = 0;
		const glm::vec3 camPos = out.camera.position;
		const HE::ActiveFilter active(reg);
		for (auto [e, tc, ps] : reg.view<TransformComponent, ParticleSystemComponent>().each())
		{
			if (!ps.visible) continue; // hidden (e.g. a preloaded zone)
			if (active.off(e)) continue;
			if (ps.particles.empty()) continue;
			const HE::ParticleEmitterConfig& config = ps.resolvedConfig; // (re)resolved by ParticleSystem::update

			if (config.billboard == static_cast<uint8_t>(HE::ParticleBillboard::Streak) ||
			    config.billboard == static_cast<uint8_t>(HE::ParticleBillboard::Puff))
			{
				const size_t before = out.ribbonBatches.size();
				particleBand(config, ps.particles, static_cast<uint32_t>(e), camPos, scratch, order, sortTmp, out);
				if (out.ribbonBatches.size() > before)
				{
					++bandEmitters;
					bandParticles += out.ribbonBatches.back().indices.size() / 6;
				}
				continue;
			}

			if (!nativeSprites)
			{
				BillboardEmitter em;
				em.meshId     = (config.meshAssetId == HE::UUID{}) ? HE::kDefaultQuadMeshId : config.meshAssetId;
				em.materialId = config.materialAssetId;
				em.entityId   = static_cast<uint32_t>(e);
				const glm::vec3 c0(config.startColor[0], config.startColor[1], config.startColor[2]);
				const glm::vec3 c1(config.endColor[0], config.endColor[1], config.endColor[2]);
				for (const Particle& p : ps.particles)
				{
					if (p.lifetime <= 0.0f || p.maxLifetime <= 0.0f) continue;
					const float t01  = std::clamp(1.0f - p.lifetime / p.maxLifetime, 0.0f, 1.0f);
					const float size = config.startSize + (config.endSize - config.startSize) * t01;
					if (!(size > 0.0f)) continue;
					const float a = std::clamp(config.startAlpha + (config.endAlpha - config.startAlpha) * t01, 0.0f, 1.0f);
					if (!(a > 0.002f)) continue;
					bin.push_back({ p.position, p.velocity, size, 0.0f, a, c0 + (c1 - c0) * t01 });
				}
				em.end = bin.size();
				if (bem.empty() ? em.end > 0 : em.end > bem.back().end) bem.push_back(em);
				continue;
			}

			ParticleBatch batch;
			batch.particleAssetId = ps.particleAssetId;
			batch.meshAssetId     = (config.meshAssetId == HE::UUID{}) ? HE::kDefaultQuadMeshId : config.meshAssetId;
			batch.materialAssetId = config.materialAssetId;
			batch.config          = config;
			batch.entityId        = static_cast<uint32_t>(e);
			batch.instances.reserve(ps.particles.size());
			for (const Particle& p : ps.particles)
			{
				if (p.lifetime <= 0.0f) continue;
				const float t01  = 1.0f - p.lifetime / p.maxLifetime;  // 0=born, 1=dead
				const float size = config.startSize + (config.endSize - config.startSize) * t01;
				if (size <= 0.0f) continue;
				batch.instances.push_back({ p.position, size, t01 });
			}
			if (!batch.instances.empty()) out.particleBatches.push_back(std::move(batch));
		}

		// Said when the count first doubles past the last one said: a dump's log shows
		// that the particles got there and how many, without a line per frame.
		if (bandParticles + bin.size() > 0)
		{
			static std::atomic<size_t> s_said{ 0 };
			const size_t n = bandParticles + bin.size();
			if (n >= 2 * s_said.load(std::memory_order_relaxed))
			{
				s_said.store(n, std::memory_order_relaxed);
				HE_LOG_INFO(RHI, "RenderExtractor: %zu particle(s) in %zu band(s), %zu as sprite billboard(s)",
				            bandParticles, bandEmitters, bin.size());
			}
		}
		if (bin.empty()) return;

		const size_t base = out.objects.size();
		out.objects.resize(base + bin.size());
		parallel_for(bin.size(), [&](size_t i) {
			const BillboardInput&   in = bin[i];
			const BillboardEmitter& em = *std::upper_bound(
				bem.begin(), bem.end(), i,
				[](size_t idx, const BillboardEmitter& b) { return idx < b.end; });
			RenderObject& obj = out.objects[base + i];
			obj.meshAssetId     = em.meshId;
			obj.materialAssetId = em.materialId;
			obj.entityId        = em.entityId;
			obj.lod             = 0;
			obj.castsShadow     = false;
			obj.contributesAO   = false;
			obj.instanceTint    = glm::vec4(in.color, in.alpha);

			glm::vec3   look = camPos - in.position;
			const float d    = glm::length(look);
			glm::mat4   world(0.0f);   // a particle on the camera: degenerate, invisible
			if (d > 1e-4f)
			{
				look /= d;
				glm::vec3 right, up;
				billboardAxes(static_cast<uint8_t>(HE::ParticleBillboard::Sprite), look, in.velocity, in.size,
				              0.0f, 0.0f, right, up);
				world[0] = glm::vec4(right, 0.0f);
				world[1] = glm::vec4(up, 0.0f);
				world[2] = glm::vec4(look, 0.0f);
			}
			world[3] = glm::vec4(in.position, 1.0f);
			obj.transform   = world;
			obj.worldBounds = kUnitCube.transformed(world);
		}, "ExtractParticleBillboards");
	}

	// ── Foam around water obstacles ─────────────────────────────────────────────
	// Every entity with a WaterObstacleComponent and a resident mesh: its footprint (the mesh bounds under its world
	// transform) and, where the water runs past it, a foam band (HE::water::obstacleFoam) — a RibbonBatch drawn with
	// the component's foam material (when that lies on water, its own sort priority puts it after the water). Every
	// frame each obstacle's live transform, mesh bounds and settings are read and compared, with the water's stamp,
	// against what its band was built from (HE::WaterFoamMemory): a dragged or simulated obstacle, a changed setting
	// or an edit of the water builds its band again, a resting one reuses it. The bands to build are built in
	// parallel; the water index is built only when there is one. A still lake, a dry obstacle or one that does not
	// reach through the surface gets none.
	uint64_t waterFoamStamp(HorizonWorld& world, entt::registry& reg)
	{
		uint64_t h = 1469598103934665603ull;   // FNV-1a over what a WaterIndex is built from
		auto mix = [&](const void* p, size_t n) {
			const auto* b = static_cast<const unsigned char*>(p);
			for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
		};
		for (auto [e, tc] : reg.view<TerrainComponent>().each())
		{
			const auto& f = tc.water;
			if (f.bodies.empty() || !f.allocated()) continue;
			const uint32_t  id    = static_cast<uint32_t>(e);
			const size_t    nb    = f.bodies.size();
			const void*     grid  = f.coverage.data();
			const glm::mat4 m     = HE::worldMatrixOf(world, e);
			mix(&id, sizeof id); mix(&f.revision, sizeof f.revision); mix(&f.res, sizeof f.res);
			mix(&nb, sizeof nb); mix(&grid, sizeof grid); mix(&m, sizeof m);
		}
		return h;
	}

	void extractWaterObstacles(HorizonWorld& world, entt::registry& reg, RenderWorld& out, ContentManager* cm, double t,
	                           HE::WaterFoamMemory& memory)
	{
		using Memory = HE::WaterFoamMemory;
		if (!cm) return;
		auto view = reg.view<TransformComponent, WaterObstacleComponent>();
		if (view.begin() == view.end()) { memory.bands.clear(); return; }
		if (memory.world != &world || memory.cm != cm)
		{
			memory.bands.clear();
			memory.world = &world;
			memory.cm    = cm;
		}
		const uint64_t frame = ++memory.frame;
		const uint64_t water = waterFoamStamp(world, reg);
		const HE::ActiveFilter active(reg);
		struct Build { Memory::Band* band; HE::water::ObstacleFootprint fp; const WaterObstacleComponent* wo; };
		struct Draw  { Memory::Band* band; entt::entity e; HE::UUID material; };
		std::vector<Build> builds;
		std::vector<Draw>  draws;
		for (auto [e, tc, wo] : view.each())
		{
			if (!wo.enabled || active.off(e)) continue;
			const auto* mc = reg.try_get<MeshComponent>(e);
			if (!mc || mc->meshAssetId == HE::UUID{}) continue;
			const StaticMeshAsset* mesh = cm->getStaticMesh(mc->meshAssetId);
			if (!mesh) continue;   // not resident yet: no bounds, no foam until it is
			// The bounds a cooked mesh carries; a mesh built in memory (the engine primitives) may have none stored,
			// then they are the vertices'.
			Memory::Key key;
			for (int i = 0; i < 3; ++i) { key.bmin[i] = mesh->boundsMin[i]; key.bmax[i] = mesh->boundsMax[i]; }
			if (!(key.bmax[0] > key.bmin[0] || key.bmax[1] > key.bmin[1] || key.bmax[2] > key.bmin[2]) && mesh->vertices.size() >= 3)
			{
				const HE::AABB box = HE::AABB::fromPositions(mesh->vertices.data(), mesh->vertices.size() / 3);
				for (int i = 0; i < 3; ++i) { key.bmin[i] = box.min[i]; key.bmax[i] = box.max[i]; }
			}
			key.world  = tc.worldMatrix;
			key.mesh   = mc->meshAssetId;
			key.foam   = wo.foam;
			key.margin = wo.margin;
			key.wake   = wo.wake;
			key.water  = water;
			Memory::Band& band = memory.bands[static_cast<uint32_t>(e)];   // a node: the reference outlives inserts
			band.seen = frame;
			if (!band.built || !(band.key == key))
			{
				band.key   = key;
				band.built = true;
				builds.push_back({ &band, HE::water::obstacleFootprint(tc.worldMatrix, key.bmin, key.bmax), &wo });
			}
			draws.push_back({ &band, e, wo.foamMaterial });
		}
		if (!builds.empty())
		{
			// Only reads from here on: the index, the footprints, the settings; each band is written by its own index.
			const HE::water::WaterIndex index = HE::water::WaterIndex::build(world);
			parallel_for(builds.size(), [&](size_t i) {
				const Build& b = builds[i];
				HE::water::FoamBand fb;
				b.band->has = HE::water::obstacleFoam(index, b.fp, *b.wo, t, fb);
				b.band->vertices = std::move(fb.vertices);
				b.band->indices  = std::move(fb.indices);
				b.band->bounds   = fb.bounds;
			}, "ExtractWaterFoam", 2);   // ~25 us an obstacle: worth a worker from two on
		}
		std::unordered_set<HE::UUID> asked;   // each referenced material made resident once a frame
		BandMemory& pool = bandMemory();
		for (const Draw& d : draws)
		{
			if (!d.band->has) continue;
			if (d.material != HE::UUID{} && asked.insert(d.material).second) cm->ensureResident(d.material);
			RibbonBatch rb;
			rb.materialAssetId = d.material;
			rb.vertices        = takeBand(pool.floats, pool.bytes, d.band->vertices.size());
			rb.indices         = takeBand(pool.indices, pool.bytes, d.band->indices.size());
			rb.vertices.assign(d.band->vertices.begin(), d.band->vertices.end());
			rb.indices.assign(d.band->indices.begin(), d.band->indices.end());
			rb.entityId        = static_cast<uint32_t>(d.e);
			rb.worldBounds     = d.band->bounds;
			out.ribbonBatches.push_back(std::move(rb));
		}
		// Obstacles gone (deleted, switched off, inactive, no mesh): their bands go with them.
		std::erase_if(memory.bands, [frame](const auto& kv) { return kv.second.seen != frame; });
	}

	// ── Weather precipitation ──────────────────────────────────────────────────
	// Turns each live precip drop into a camera-facing billboard. The per-particle
	// cost is the billboard basis (cross products + normalises), so we first gather
	// lightweight inputs (cheap, serial) and then build the matrices across all
	// cores — the same gather→parallel_for pattern as the mesh path. At high
	// precipitation caps this turns a serial tens-of-thousands stall into a
	// parallel sweep. Same-emitter particles keep one mesh+material so the geometry
	// pass still instances them.
	enum class BillboardKind : uint8_t { Snow, RainStreak };

	// Per-particle payload — deliberately only what actually varies per drop.
	// Everything an emitter shares (mesh, entity id, billboard kind) lives once in
	// PrecipEmitter below: at tens of thousands of drops per frame, copying the
	// emitter constants into every element was the bulk of this vector.
	struct ParticleInput {
		glm::vec3 position;
		glm::vec3 velocity;   // RainStreak only
	};
	// One weather emitter plus the half-open range [begin, end) of `pin` it filled.
	struct PrecipEmitter {
		HE::UUID      meshId;
		uint32_t      entityId;
		BillboardKind kind;
		size_t        end;    // one-past-last index into `pin`
	};

	void extractPrecipitation(entt::registry& reg, RenderWorld& out)
	{
		std::vector<ParticleInput> pin;
		std::vector<PrecipEmitter> emitters;

		for (auto [e, wx] : reg.view<WeatherComponent>().each())
		{
			if (wx.precip.empty()) continue;
			const bool isSnow = (wx.curPrecipType == PrecipType::Snow);
			// Snow uses the star flake mesh; rain uses the quad stretched into a streak.
			const HE::UUID      precipMesh = isSnow ? HE::kDefaultSnowflakeMeshId : HE::kDefaultQuadMeshId;
			const BillboardKind kind       = isSnow ? BillboardKind::Snow : BillboardKind::RainStreak;
			pin.reserve(pin.size() + wx.precip.size());
			for (const Particle& p : wx.precip)
				pin.push_back({ p.position, p.velocity });
			emitters.push_back({ precipMesh, static_cast<uint32_t>(e), kind, pin.size() });
		}

		if (!pin.empty())
		{
			const size_t   base   = out.objects.size();
			const glm::vec3 camPos = out.camera.position;
			out.objects.resize(base + pin.size());
			parallel_for(pin.size(), [&](size_t i) {
				const ParticleInput& in  = pin[i];
				// Emitters are stored with their one-past-last index and are strictly
				// increasing, so this maps a particle back to its emitter without
				// storing the emitter constants per particle. There is normally one.
				const PrecipEmitter& em = *std::upper_bound(
					emitters.begin(), emitters.end(), i,
					[](size_t idx, const PrecipEmitter& e) { return idx < e.end; });
				RenderObject&        obj = out.objects[base + i];
				obj.meshAssetId     = em.meshId;
				obj.entityId        = em.entityId;
				obj.lod             = 0;
				obj.castsShadow     = false;  // billboards: no shadow / AO contribution
				obj.contributesAO   = false;

				glm::vec3   look = camPos - in.position;
				const float d    = glm::length(look);
				glm::mat4   world(1.0f);
				if (d <= 1e-5f)
				{
					world = glm::mat4(0.0f);  // particle sitting on the camera → degenerate/invisible
				}
				else if (em.kind == BillboardKind::RainStreak)
				{
					look /= d;
					glm::vec3 vdir = in.velocity;
					const float vl = glm::length(vdir);
					vdir = (vl > 1e-4f) ? vdir / vl : glm::vec3(0, -1, 0);
					glm::vec3 up = vdir - look * glm::dot(vdir, look);  // project onto camera plane
					if (glm::length(up) < 1e-4f) up = glm::vec3(0, 1, 0);
					up = glm::normalize(up);
					const glm::vec3 right = glm::normalize(glm::cross(up, look));
					const float len = 0.6f, thin = 0.02f;
					world[0] = glm::vec4(right * thin, 0.0f);
					world[1] = glm::vec4(up    * len,  0.0f);
					world[2] = glm::vec4(look,         0.0f);
				}
				else  // Snow flake (the only remaining kind reaching this branch)
				{
					look /= d;
					const float s = 0.16f;
					glm::vec3 right = glm::cross(glm::vec3(0, 1, 0), look);
					if (glm::length(right) < 1e-4f) right = glm::vec3(1, 0, 0);
					right = glm::normalize(right);
					const glm::vec3 up = glm::cross(look, right);
					world[0] = glm::vec4(right * s, 0.0f);
					world[1] = glm::vec4(up    * s, 0.0f);
					world[2] = glm::vec4(look  * s, 0.0f);
				}
				world[3] = glm::vec4(in.position, 1.0f);
				obj.transform   = world;
				obj.worldBounds = kUnitCube.transformed(world);
			}, "ExtractParticles");
		}
	}

	// ── Skinned renderables ─────────────────────────────────────────────────
	// Same slot rules as the static path (resolveEntitySlots): a skinned glTF
	// with several materials draws one section per slot, the entity's
	// overrides apply per slot. A skeletal mesh has no LOD levels, so its own
	// table is the entity's.
	void extractSkinnedMeshes(entt::registry& reg, RenderWorld& out, ContentManager* contentManager,
	                          std::unordered_set<std::string>& sectionMaterialMissing)
	{
		out.skinnedObjects.clear();
		const HE::ActiveFilter active(reg);
		for (auto [e, t, smc] : reg.view<TransformComponent, SkeletalMeshComponent>().each())
		{
			if (!smc.visible) continue; // hidden (e.g. a preloaded zone)
			if (active.off(e)) continue;
			SkinnedRenderObject obj;
			obj.meshAssetId     = smc.meshAssetId;
			obj.transform       = t.worldMatrix;
			obj.worldBounds     = kUnitCube.transformed(t.worldMatrix);
			obj.entityId        = static_cast<uint32_t>(e);
			obj.receivesShadow  = smc.receivesShadow;
			obj.boneMatrices    = smc.boneMatrices.empty()
			                    ? std::vector<glm::mat4>{ glm::mat4(1.0f) }
			                    : smc.boneMatrices;
			const auto* matComp = reg.try_get<MaterialComponent>(e);
			if (matComp) obj.materialAssetId = matComp->materialAssetId;
			if (contentManager)
				if (const SkeletalMeshAsset* m = contentManager->getSkeletalMesh(smc.meshAssetId))
				{
					std::vector<MeshSection> table = m->sections; // `m` dies in the call
					obj.sections = resolveEntitySlots(std::move(table), {}, matComp, *contentManager,
					                                  sectionMaterialMissing, obj.materialAssetId);
				}
			out.skinnedObjects.push_back(std::move(obj));
		}
	}

	// ── Decals ──────────────────────────────────────────────────────────────
	// The entity's world matrix IS the projector box (unit cube scaled by the
	// transform); the deferred path blends the colour into the G-buffer.
	void extractDecals(entt::registry& reg, RenderWorld& out)
	{
		const HE::ActiveFilter active(reg);
		for (auto [e, t, d] : reg.view<TransformComponent, DecalComponent>().each())
		{
			if (active.off(e)) continue;
			DecalData dd;
			dd.transform = t.worldMatrix;
			dd.color     = d.color;
			dd.textureId = d.textureId;
			out.decals.push_back(dd);
		}
	}

	// ── Ropes ───────────────────────────────────────────────────────────────
	// A rope is an ordinary mesh draw. RopeTrailSystem already built the tube or
	// the band into a runtime StaticMeshAsset during the world tick and put its
	// UUID in `runtimeMeshId`; all that is left is to push one RenderObject that
	// points at it, so the rope goes through the whole normal path — PBR, the
	// material graph, shadows, SSAO, GI — without a line of backend code.
	//
	// Deliberately NOT a MeshComponent on the same entity (docs/rope-trail-plan.md
	// §6.1): that would put this extractor, the LOD swaps and the inspector's
	// mesh slot in a fight over one entity's geometry.
	void extractRopes(entt::registry& reg, RenderWorld& out)
	{
		const HE::ActiveFilter active(reg);
		for (auto [e, t, rope] : reg.view<TransformComponent, RopeComponent>().each())
		{
			if (!rope.visible) continue;
			if (active.off(e)) continue;
			// Empty until the first RopeTrailSystem::update — and permanently so
			// for a rope with fewer than two control points, which has no geometry.
			if (rope.runtimeMeshId == HE::UUID{}) continue;

			RenderObject obj;
			obj.meshAssetId     = rope.runtimeMeshId;
			obj.materialAssetId = rope.materialAssetId;
			obj.transform       = t.worldMatrix;
			// Left invalid on purpose, exactly as for foliage: the backends refine
			// bounds from the resolved mesh, and culling a not-yet-resident rope
			// against a proxy box would make it blink out while plainly in view.
			obj.worldBounds     = HE::AABB{};
			obj.entityId        = static_cast<uint32_t>(e);
			obj.castsShadow     = rope.castsShadow;
			out.objects.push_back(obj);
		}
	}

	// ── World widgets ───────────────────────────────────────────────────────
	// A widget hanging at an entity (WorldWidgetComponent): one quad showing the
	// texture updateWorldWidgetPlates drew it into, bottom centre on the entity's
	// position + offset. An object of the scene like the editor's icons —
	// depth-tested, so a wall covers it — and like them it casts no shadow and
	// darkens no AO.
	void extractWorldWidgets(HorizonWorld& world, RenderWorld& out)
	{
		const glm::mat4 camWorld = glm::inverse(out.camera.view);
		for (auto [e, c] : world.registry().view<WorldWidgetComponent>().each())
		{
			// Where and whether: the pointer asks the same two functions (WorldWidgetSystem.h).
			if (!HE::worldWidgetPlateShown(world, e, c, out.camera.position)) continue;
			const glm::mat4 m = HE::worldWidgetPlateTransform(world, e, c, camWorld);

			RenderObject obj;
			obj.meshAssetId     = HE::kDefaultQuadMeshId;
			obj.materialAssetId = c.plateMaterial;
			obj.transform       = m;
			obj.worldBounds     = kUnitCube.transformed(m);
			obj.entityId        = static_cast<uint32_t>(e);
			// A lit plate is a board in the scene and throws its shadow; an unlit
			// one is a label and throws none.
			obj.castsShadow     = c.lit;
			obj.contributesAO   = false;
			out.objects.push_back(obj);
		}
	}

	// ── Trails ──────────────────────────────────────────────────────────────
	// The opposite choice, for the opposite data rate. RopeTrailSystem only ages
	// and emits the points; the band itself is retriangulated HERE, every frame,
	// because it depends on the camera (a camera-aligned trail turns to face the
	// viewer) and because it must never become an asset — see RibbonBatch.
	//
	// The points are already world-space, so there is no transform to apply and
	// the entity needs no TransformComponent for this to work.
	void extractTrails(entt::registry& reg, RenderWorld& out)
	{
		const HE::ActiveFilter active(reg);
		for (auto [e, trail] : reg.view<TrailComponent>().each())
		{
			if (!trail.visible) continue;
			if (active.off(e)) continue;
			const HE::spline::MeshData band =
				RopeTrailSystem::buildTrailGeometry(trail, out.camera.position);
			if (band.empty()) continue;   // fewer than two live points

			RibbonBatch rb;
			rb.materialAssetId = trail.materialAssetId;
			rb.vertices        = HE::spline::interleave(band);
			rb.indices         = band.indices;
			rb.entityId        = static_cast<uint32_t>(e);
			rb.worldBounds     = band.bounds;
			out.ribbonBatches.push_back(std::move(rb));
		}
	}

	// ── Editor icons ────────────────────────────────────────────────────────
	// A light, a camera or an audio source draws nothing of its own, so in the
	// scene view it could be neither seen nor clicked: the picker and the marquee
	// only walk out.objects. Under an ACTIVE editor camera — and only then: play
	// mode and the packaged game hand the backend a cleared override, while an
	// asset preview passes its own active one, so a prefab's lamp shows its bulb
	// there as well — every such entity gets one camera-facing quad in
	// out.objects, carrying the entity id the picker already reads and textured
	// with the icon material of its kind (ContentManager::initDefaultAssets).
	//
	// Constant SCREEN size, the way Unreal's sprites behave: the quad is scaled
	// by its view depth and the projection's vertical extent, so a far light is
	// as easy to hit as a near one and the icon never swells into a wall when
	// the camera comes close. The quads face the view PLANE, not the eye point,
	// so a row of lights stays a row instead of fanning out at the edges.
	//
	// castsShadow / contributesAO are off, the same opt-outs the precipitation
	// billboards use: an icon casts no shadow, darkens no AO and never enters
	// the GI acceleration structure or the shadow fit below.
	HE::UUID editorIconMaterialFor(HE::LightType type)
	{
		switch (type)
		{
		case HE::LightType::Directional: return HE::kEditorIconDirectionalLightMaterialId;
		case HE::LightType::Spot:        return HE::kEditorIconSpotLightMaterialId;
		default:                         return HE::kEditorIconPointLightMaterialId;
		}
	}

	void extractEditorIcons(entt::registry& reg, RenderWorld& out,
	                        const EditorCameraOverride* editorCam)
	{
		if (!(editorCam && editorCam->active && editorCam->editorIcons)) return;

		// Half the viewport height: per unit of depth (perspective), or as is (ortho).
		const glm::mat4& P = out.camera.projection;
		const bool  ortho      = (P[3][3] == 1.0f);
		const float halfExtent = (P[1][1] != 0.0f) ? 1.0f / P[1][1] : 1.0f;
		const glm::vec3 camPos   = out.camera.position;
		const glm::mat4 camWorld = glm::inverse(out.camera.view);
		const glm::vec3 camRight = glm::normalize(glm::vec3(camWorld[0]));
		const glm::vec3 camUp    = glm::normalize(glm::vec3(camWorld[1]));
		const glm::vec3 camBack  = glm::normalize(glm::vec3(camWorld[2])); // toward the viewer

		auto pushIcon = [&](entt::entity e, const glm::mat4& world, const HE::UUID& material,
		                    const glm::vec3& tint)
		{
			const glm::vec3 pos = glm::vec3(world[3]);
			// On-screen size follows the view DEPTH, not the straight-line distance:
			// two icons on one depth plane must come out the same size.
			const float depth = ortho ? 1.0f : std::max(glm::dot(pos - camPos, -camBack), 1e-3f);
			const float size  = 2.0f * halfExtent * depth * HE::kEditorIconScreenFraction;
			glm::mat4 m(1.0f);
			m[0] = glm::vec4(camRight * size, 0.0f);
			m[1] = glm::vec4(camUp    * size, 0.0f);
			m[2] = glm::vec4(camBack  * size, 0.0f);
			m[3] = glm::vec4(pos, 1.0f);

			RenderObject obj;
			obj.meshAssetId     = HE::kDefaultQuadMeshId;
			obj.materialAssetId = material;
			obj.transform       = m;
			obj.worldBounds     = kUnitCube.transformed(m);
			obj.entityId        = static_cast<uint32_t>(e);
			obj.castsShadow     = false;
			obj.contributesAO   = false;
			// The glyph is white; the icon material multiplies it by the
			// per-instance colour (its graph's Vertex Color), so this is the
			// colour the icon is drawn in. Alpha stays 1: the texture's own
			// alpha is the icon's shape.
			obj.instanceTint    = glm::vec4(tint, 1.0f);
			out.objects.push_back(obj);
		};

		const HE::ActiveFilter active(reg);
		for (auto [e, t, light] : reg.view<TransformComponent, LightComponent>().each())
		{
			if (!light.visible) continue; // hidden (e.g. a preloaded zone), like its light
			if (active.off(e)) continue;
			// The built-in environment Sun and Moon (HorizonWorld's ensure) sit on a
			// default transform under the Sky entity: the environment drives their
			// direction, the transform says nothing. Two sun icons stacked on the
			// world origin of every scene would only invite a click that selects
			// the wrong thing; those two are the Sky panel's, not the viewport's.
			if (reg.all_of<EnvironmentLightComponent>(e)) continue;
			// In the light's own hue (brightest channel lifted to 1, the colour
			// the editor draws its range in too): a red lamp reads as a red
			// lamp before anyone opens its Details.
			pushIcon(e, t.worldMatrix, editorIconMaterialFor(light.type),
			         HE::lightDisplayColor(light.color));
		}
		for (auto [e, t, cam] : reg.view<TransformComponent, CameraComponent>().each())
		{
			(void)cam;
			pushIcon(e, t.worldMatrix, HE::kEditorIconCameraMaterialId, glm::vec3(1.0f));
		}
		for (auto [e, t, audio] : reg.view<TransformComponent, AudioSourceComponent>().each())
		{
			(void)audio;
			pushIcon(e, t.worldMatrix, HE::kEditorIconAudioSourceMaterialId, glm::vec3(1.0f));
		}
	}

	// ── Lights ──────────────────────────────────────────────────────────────
	void extractLights(entt::registry& reg, RenderWorld& out)
	{
		out.lights.reserve(reg.view<LightComponent>().size() + 1); // +1 for the day-night moon
		const HE::ActiveFilter active(reg);
		for (auto [e, t, light] : reg.view<TransformComponent, LightComponent>().each())
		{
			if (!light.visible) continue; // hidden (e.g. a preloaded zone)
			if (active.off(e)) continue;
			// Per-light distance culling (point/spot only): beyond cullDistance from
			// the camera the light is dropped from the extracted set entirely, so
			// direct shading AND the GI probe bounce ignore it consistently on every
			// backend. 0 = never cull. Directional lights are global by nature.
			if (light.type != HE::LightType::Directional && light.cullDistance > 0.0f
			    && glm::distance(glm::vec3(t.worldMatrix[3]), out.camera.position) > light.cullDistance)
				continue;
			LightData l;
			l.entityId     = static_cast<uint32_t>(e); // owner → shadow-map self-exclusion
			l.position     = glm::vec3(t.worldMatrix[3]);
			// Lights shine along their local -Z (third column of the world matrix)
			l.direction    = -glm::normalize(glm::vec3(t.worldMatrix[2]));
			l.color        = light.color;
			l.intensity    = light.intensity;
			l.range        = light.range;
			l.spotAngleCos = std::cos(glm::radians(light.spotAngle * 0.5f));
			l.type         = static_cast<uint8_t>(light.type);
			l.castsShadow  = light.castsShadow;
			if (const auto* env = reg.try_get<EnvironmentLightComponent>(e))
				l.envRole = (env->role == EnvironmentLightComponent::Role::Sun) ? 1 : 2;
			out.lights.push_back(l);
		}
	}

	// ── Light window order ────────────────────────────────────────────────────
	// Every forward consumer (built-in scene shaders, heLitP, GI bounce, shadow
	// masks) shades only the FIRST kMaxLightWindow lights of out.lights. The ECS
	// order put the sun/moon wherever its entity happened to sit, and the
	// day-night pass appends a synthesised one at the END — so eight point
	// lights pushed the sun out of the window and a forward frame lost its whole
	// directional term (Thema 125: the MANYLIGHTS floor at a third of the
	// deferred brightness, which keeps directionals in its window). Stable
	// three-way split: shining directionals first, then point/spot, then
	// directionals at zero intensity (the moon by day, the sun by night), which
	// shade nothing and must not cost a local light its slot. Runs after
	// applyDayNight (it sets those intensities) and before the shadow phases
	// (assignLocalShadowLayers indexes the window).
	void orderLightWindow(RenderWorld& out)
	{
		auto rank = [](const LightData& l) {
			if (l.type != 0) return 1;
			return l.intensity > 0.0f ? 0 : 2;
		};
		std::stable_sort(out.lights.begin(), out.lights.end(),
		                 [&](const LightData& a, const LightData& b) { return rank(a) < rank(b); });
	}

	// ── Directional-light shadow view-projection ─────────────────────────────
	// The brightest directional light casts shadows (so the single shadow map
	// follows the sun by day and the moon by night). The ortho frustum is fitted
	// around the union of the (seeded) object bounds — backends refine bounds
	// elsewhere, but this rough fit is enough for a single full-scene shadow map.
	// The fit parameters (shadowDistance, cascadeCount, splitLambda, mapRes)
	// are the extractor's setShadowSettings() state: the project's word, or
	// the historical constants for a backend that never pushed any.
	//
	// `sceneBox` is the one input that does not depend on the aspect: the union
	// of the object bounds below. The first call of a walk fills it
	// (`sceneBoxKnown` false → true); the aspect tail of a reused extract passes
	// it back in, because by then the backends have refined the bounds in place
	// and a refit from them would no longer be the fit the shadow pass drew with.
	void fitDirectionalShadow(RenderWorld& out, float shadowDistance, int cascadeCount,
	                          float splitLambda, int mapRes, HE::AABB& sceneBox, bool& sceneBoxKnown)
	{
		out.shadow.enabled = false;
		const LightData* shadowLight = nullptr;
		for (const LightData& l : out.lights)
		{
			if (l.type != 0) continue; // 0 = directional
			if (!shadowLight || l.intensity > shadowLight->intensity)
				shadowLight = &l;
		}
		if (!(shadowLight && shadowLight->intensity > 0.1f)) return;

		// Billboards (precipitation, editor icons — the ones that opted out of
		// BOTH shadow and AO) stay out of the fit: an icon hovering at a sun
		// light's authored height would otherwise stretch the whole frustum.
		// Authored non-casting meshes stay IN, as receivers the map must cover.
		// A foliage cluster's box stays out too: foliage never counted here (its bounds were
		// invalid at this point) and the cascade fit — the light's depth range included — must
		// not move because the same plants now arrive as buckets with real boxes.
		if (!sceneBoxKnown)
		{
			sceneBox = HE::AABB{};
			// A min/max union, so blocks on the workers joined at the end give the serial result.
			constexpr size_t kBlock = 4096;
			const size_t     n = out.objects.size();
			const size_t     nBlocks = (n + kBlock - 1) / kBlock;
			std::vector<HE::AABB> parts(nBlocks);
			parallel_for(nBlocks, [&](size_t b) {
				const size_t from = b * kBlock, to = std::min(n, from + kBlock);
				for (size_t i = from; i < to; ++i)
				{
					const RenderObject& o = out.objects[i];
					if ((o.castsShadow || o.contributesAO) && !o.isCluster()) parts[b].expand(o.worldBounds);
				}
			}, "ShadowSceneBox", 1);
			for (const HE::AABB& p : parts) if (p.isValid()) sceneBox.expand(p);
			sceneBoxKnown = true;
		}
		glm::vec3 center = sceneBox.isValid() ? sceneBox.center() : glm::vec3(0.0f);
		float radius = sceneBox.isValid() ? glm::length(sceneBox.extents()) : 10.0f;
		radius = std::max(radius, 1.0f);

		const glm::vec3 dir = glm::normalize(shadowLight->direction);
		const glm::vec3 up  = std::abs(dir.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);

		// Texel-snap the frustum centre so the shadow-map samples stay on stable
		// world positions as the day-night light rotates — without this the shadow
		// edges crawl/flicker frame to frame. Snap the centre along the light's
		// right/up axes in whole-texel steps (mapRes must match the backend's
		// shadow map resolution).
		const float kShadowMapRes = static_cast<float>(mapRes);
		const float worldPerTexel = (2.0f * radius) / kShadowMapRes;
		const glm::vec3 right = glm::normalize(glm::cross(dir, up)); // glm::lookAt side axis
		const glm::vec3 upL   = glm::cross(right, dir);              // glm::lookAt up axis
		const float sx = std::floor(glm::dot(center, right) / worldPerTexel) * worldPerTexel;
		const float sy = std::floor(glm::dot(center, upL)   / worldPerTexel) * worldPerTexel;
		const float sz = glm::dot(center, dir);
		center = right * sx + upL * sy + dir * sz;

		const glm::vec3 eye = center - dir * (radius * 2.0f);
		const glm::mat4 view = glm::lookAt(eye, center, up);
		const glm::mat4 proj = glm::ortho(-radius, radius, -radius, radius, 0.05f, radius * 4.0f);
		out.shadow.viewProj  = proj * view;   // legacy single map (GL / D3D / Vulkan)
		out.shadow.direction = dir;
		out.shadow.enabled   = true;

		// ── Cascaded Shadow Maps (Metal / OpenGL / D3D11 / D3D12 / Vulkan) ─
		// Fit `cascadeCount` tight light frusta to successive slices of the camera
		// frustum, but only out to a BOUNDED shadowDistance (not the 5000-unit far
		// plane) — that bound is what makes the near cascade hug the camera and give
		// sharp shadows. Each cascade is fit to the bounding SPHERE of its sub-frustum
		// (rotation-invariant → stable texel size) and texel-snapped in its own light
		// space (no crawl). The light-direction (Z) range is kept generous so casters
		// between the light and the slice are not clipped.
		// Count / distance / lambda are the project's (ProjectShadowSettings via
		// IRenderer::SetShadowSettings); their defaults are what used to be the
		// constants here (3 / 250 m / 0.5).
		const int   kCascadeCount   = std::clamp(cascadeCount, 1, ShadowData::kMaxCascades);
		const float kShadowDistance = shadowDistance; // metres of shadow coverage
		const float kLambda         = splitLambda;    // uniform↔logarithmic split blend
		const float kCascadeRes     = static_cast<float>(mapRes);

		// Camera near/far from the (glm, z∈[-1,1]) projection matrix. The
		// perspective terms read garbage off an orthographic matrix (near ≈ 1,
		// far < 0 → a 2 m shadow range), so an ortho view — the editor's
		// Top/Front/Side, or an ortho CameraComponent — reads its own linear
		// terms: z_ndc = P[2][2]·(−d) + P[3][2]. Its near plane sits behind the
		// camera (see extractCamera); shadows start at the camera itself, the
		// splits are uniform because a logarithmic series has no meaning
		// without perspective, and every slice is the ortho box rather than a
		// frustum wedge.
		const glm::mat4& P = out.camera.projection;
		const bool  ortho = (P[3][3] == 1.0f);
		const float camN = ortho ? 0.05f : P[3][2] / (P[2][2] - 1.0f);   // > 0: the log series divides by it
		const float camF = ortho ? (P[3][2] - 1.0f) / P[2][2] : P[3][2] / (P[2][2] + 1.0f);
		const float shadowFar = std::min(std::max(camF, camN + 1.0f), kShadowDistance);

		float splitD[ShadowData::kMaxCascades + 1];
		HE::computeCascadeSplits(camN, shadowFar, kCascadeCount, ortho ? 0.0f : kLambda, splitD);

		// Stable per-cascade sphere fit (jitter-free → no shadow swim): the bounding
		// sphere of a frustum slice depends ONLY on fov/aspect/splits, not the camera
		// pose, so its radius is constant frame-to-frame → constant texel size. The
		// centre rides the camera forward axis. Texel-snapping is done in shadow-clip
		// space (round the projected world origin to a whole texel) — the robust form
		// that keeps shadows locked to the world as the cascade centre moves.
		// (Both are HE::fitCascadeSphere / HE::cascadeTexelSnapOffset — free functions
		// so the maths has direct test coverage; see tests/test_culling.cpp.)
		const float thfX = (P[0][0] != 0.0f) ? 1.0f / P[0][0] : 1.0f; // tan(halfFovX)
		const float thfY = (P[1][1] != 0.0f) ? 1.0f / P[1][1] : 1.0f; // tan(halfFovY)
		const glm::mat4 camWorld = glm::inverse(out.camera.view);
		const glm::vec3 camPos   = glm::vec3(camWorld[3]);
		const glm::vec3 camFwd   = -glm::normalize(glm::vec3(camWorld[2]));

		out.shadow.cascadeCount = kCascadeCount;
		for (int c = 0; c < kCascadeCount; ++c)
		{
			const float nC = splitD[c];
			const float fC = splitD[c + 1];
			// Ortho: the slice is a box with the view's own half extents
			// (1/P[0][0], 1/P[1][1] are those, not tangents), so its sphere is
			// the box's half diagonal about its middle.
			const HE::CascadeSphere sphere = ortho
				? HE::CascadeSphere{ (nC + fC) * 0.5f,
				                     std::ceil(std::sqrt(thfX * thfX + thfY * thfY
				                                         + (fC - nC) * (fC - nC) * 0.25f) * 16.0f) / 16.0f }
				: HE::fitCascadeSphere(nC, fC, thfX, thfY);
			const float     crad    = sphere.radius;
			const glm::vec3 ccenter = camPos + camFwd * sphere.centerDistance;

			// Pull the light eye back BEYOND the whole scene toward the light so casters
			// that sit above/behind this cascade slice (off-screen, but casting INTO the
			// visible region) are still rasterized — otherwise their shadows vanish the
			// moment the caster leaves the camera frustum (the reported "shadows
			// disappear at certain angles"). The Z range is generous; D32 depth keeps
			// sub-mm precision over these distances, and the XY snap (crad) is unaffected.
			// The depth basis is anchored, so a kept cascade map (ShadowPageCache, step 15) stays valid while the camera
			// moves: the eye's distance along the light snaps to half cascade radii, the scene radius (radius = whole-scene
			// bounding radius) to the same steps, and the view is built from the light's own axes (glm::lookAt of eye and
			// centre re-normalises their difference, a little differently every frame). The depth range grows by at most
			// two steps: the biases are fractions of it, so it stays close to what they were tuned with.
			const float     step    = 0.5f * crad;
			const float     radiusQ = std::ceil(radius / step) * step;
			// Snapped in ABSOLUTE coordinates (+ the floating origin, in double): a shift leaves the anchor where it was on the
			// ground, so the kept maps stay valid across it (ShadowPageCache::begin rebases them).
			const double    along   = double(glm::dot(ccenter, dir)) + glm::dot(out.worldOrigin, glm::dvec3(dir));
			const glm::vec3 anchor  = ccenter + dir * float(std::round(along / step) * step - along);
			const float     backZ   = crad + radiusQ + 0.5f * step;
			const glm::vec3 cEye    = anchor - dir * backZ;
			glm::mat4 cView(1.0f);
			cView[0][0] = right.x; cView[1][0] = right.y; cView[2][0] = right.z;
			cView[0][1] = upL.x;   cView[1][1] = upL.y;   cView[2][1] = upL.z;
			cView[0][2] = -dir.x;  cView[1][2] = -dir.y;  cView[2][2] = -dir.z;
			cView[3][0] = -glm::dot(right, cEye); cView[3][1] = -glm::dot(upL, cEye); cView[3][2] = glm::dot(dir, cEye);
			glm::mat4 cProj = glm::ortho(-crad, crad, -crad, crad, 0.05f, backZ + crad + 0.5f * step);

			// Texel snap in clip space: shift the projection so the (fixed) world origin
			// lands on a whole shadow texel → the texel grid is world-anchored.
			// The texel grid on the ABSOLUTE origin: the local origin sits at the fraction of a texel the absolute one is off it.
			const double    texelM  = 2.0 * double(crad) / double(kCascadeRes);
			const double    gx = glm::dot(out.worldOrigin, glm::dvec3(right)) / texelM, gy = glm::dot(out.worldOrigin, glm::dvec3(upL)) / texelM;
			const glm::vec2 off = HE::cascadeTexelSnapOffset(cProj * cView, kCascadeRes,
			                                                 glm::vec2(float(gx - std::floor(gx)), float(gy - std::floor(gy))));
			cProj[3][0] += off.x;
			cProj[3][1] += off.y;

			out.shadow.cascadeViewProj[c] = cProj * cView;
			out.shadow.cascadeSplit[c]    = fC;   // view-space far distance
		}
	}

	// ── Local-light (point/spot) shadow views ────────────────────────────────
	// Independent of the directional CSM (runs even at night / without a sun).
	// Shadow-casting point/spot lights are packed camera-nearest-first into the
	// 16-layer local shadow atlas: spot = 1 perspective layer, point = 6 cube-face
	// layers. Only the first 8 lights ever reach the shaders (LightGPU cap), so
	// lights beyond that never get layers.
	void assignLocalShadowLayers(RenderWorld& out)
	{
		out.shadow.localLayerCount = 0;
		for (LightData& l : out.lights) l.shadowLayer = -1;
		for (uint32_t& owner : out.shadow.localOwnerEntity) owner = kNoOwnerEntity;

		constexpr int kMaxShaderLights = 8;
		const int lightWindow = std::min<int>(static_cast<int>(out.lights.size()), kMaxShaderLights);
		std::vector<int> shadowed;
		for (int i = 0; i < lightWindow; ++i)
		{
			const LightData& l = out.lights[i];
			if (l.castsShadow && l.type != 0 && l.intensity > 0.0f && l.range > 0.0f)
				shadowed.push_back(i);
		}
		auto dist2 = [&](int i) {
			const glm::vec3 d = out.lights[i].position - out.camera.position;
			return glm::dot(d, d);
		};
		std::sort(shadowed.begin(), shadowed.end(),
		          [&](int a, int b) { return dist2(a) < dist2(b); });

		int layer = 0;
		for (int idx : shadowed)
		{
			LightData& l = out.lights[idx];
			// Range-scaled near plane: a tiny fixed near (0.05) with far = range
			// crushes all useful depth into z≈1 (perspective depth is hyperbolic
			// in the near value) — caster and receiver then differ by less than
			// the PCF bias and the shadow vanishes. 1% of range keeps millimetre
			// separation at typical light ranges.
			const float farP  = std::max(l.range, 0.2f);
			const float nearP = std::max(0.1f, farP * 0.01f);
			if (l.type == 2) // spot: one perspective map down the cone
			{
				if (layer + 1 > ShadowData::kMaxLocalShadowLayers) continue;
				// Full cone angle, slightly widened so the PCF kernel + smoothstep
				// cone falloff never sample outside the rendered frustum.
				const float halfAngle = std::acos(glm::clamp(l.spotAngleCos, -1.0f, 0.999f));
				const float fovy = glm::clamp(2.0f * halfAngle * 1.15f,
				                              glm::radians(5.0f), glm::radians(170.0f));
				const glm::vec3 dir = glm::normalize(l.direction);
				const glm::vec3 up  = std::abs(dir.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
				const glm::mat4 view = glm::lookAt(l.position, l.position + dir, up);
				const glm::mat4 proj = glm::perspective(fovy, 1.0f, nearP, farP);
				out.shadow.localViewProj[layer]     = proj * view;
				out.shadow.localOwnerEntity[layer] = l.entityId;
				l.shadowLayer = static_cast<int16_t>(layer);
				layer += 1;
			}
			else if (l.type == 1) // point: 6 cube faces as consecutive array layers
			{
				if (layer + 6 > ShadowData::kMaxLocalShadowLayers) continue;
				static const glm::vec3 kFaceDir[6] = {
					{ 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
				static const glm::vec3 kFaceUp[6] = {
					{ 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, 1, 0 }, { 0, 1, 0 } };
				// > 90° fov so adjacent faces overlap slightly — hides the face seam
				// that the shader's hard major-axis pick would otherwise show under PCF.
				const glm::mat4 proj = glm::perspective(glm::radians(92.0f), 1.0f, nearP, farP);
				for (int f = 0; f < 6; ++f)
				{
					const glm::mat4 view = glm::lookAt(l.position, l.position + kFaceDir[f], kFaceUp[f]);
					out.shadow.localViewProj[layer + f]     = proj * view;
					out.shadow.localOwnerEntity[layer + f] = l.entityId;
				}
				l.shadowLayer = static_cast<int16_t>(layer);
				layer += 6;
			}
		}
		out.shadow.localLayerCount = layer;
	}
}

namespace HE
{

CascadeSphere fitCascadeSphere(float nearD, float farD, float tanHalfFovX, float tanHalfFovY)
{
	// Sphere through the slice's near + far corner rings, centre on view axis.
	const float xn = nearD * tanHalfFovX, yn = nearD * tanHalfFovY;
	const float xf = farD  * tanHalfFovX, yf = farD  * tanHalfFovY;
	const float aa = xn * xn + yn * yn;
	const float bb = xf * xf + yf * yf;
	float zc = (bb - aa + farD * farD - nearD * nearD) / (2.0f * (farD - nearD));
	zc = glm::clamp(zc, nearD, farD);
	float crad = std::sqrt(std::max(aa + (nearD - zc) * (nearD - zc),
	                                bb + (farD  - zc) * (farD  - zc)));
	crad = std::max(crad, 0.01f);
	crad = std::ceil(crad * 16.0f) / 16.0f;   // quantise → texel quantum stays
	                                          // stable across small fov/aspect drift
	return { zc, crad };
}

void computeCascadeSplits(float camNear, float shadowFar, int cascadeCount,
                          float lambda, float* outSplits)
{
	outSplits[0] = camNear;
	for (int i = 1; i <= cascadeCount; ++i)
	{
		const float pf   = static_cast<float>(i) / static_cast<float>(cascadeCount);
		const float logS = camNear * std::pow(shadowFar / camNear, pf);
		const float uniS = camNear + (shadowFar - camNear) * pf;
		outSplits[i] = lambda * logS + (1.0f - lambda) * uniS;
	}
}

glm::vec2 cascadeTexelSnapOffset(const glm::mat4& lightViewProj, float shadowMapRes, glm::vec2 fraction)
{
	const glm::vec4 o  = lightViewProj * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // ortho → w = 1
	const float halfRes = shadowMapRes * 0.5f;
	const glm::vec2 so  = glm::vec2(o.x, o.y) * halfRes;        // origin in texels
	return (glm::round(so - fraction) + fraction - so) / halfRes;   // sub-texel NDC fix
}

IRenderer::EnvironmentSettings makeWorldPreviewEnvironment(float timeOfDay, float cloudCoverage)
{
	EnvironmentComponent ec{};
	ec.dayNightCycle = true;
	ec.timeOfDay     = timeOfDay;
	ec.cloudCoverage = cloudCoverage;
	// dt = 0: nothing may ADVANCE in a preview. makeEnvironmentSettings is a
	// per-frame tick that moves timeOfDay along when autoAdvance is set, and a
	// preview that drifted away from its own slider would be a puzzle.
	return makeEnvironmentSettings(ec, 0.0f);
}

bool isEditorIconMaterial(const UUID& materialId)
{
	return materialId == kEditorIconPointLightMaterialId
	    || materialId == kEditorIconSpotLightMaterialId
	    || materialId == kEditorIconDirectionalLightMaterialId
	    || materialId == kEditorIconCameraMaterialId
	    || materialId == kEditorIconAudioSourceMaterialId;
}

UnderwaterCameraData queryUnderwaterCamera(HorizonWorld& world, const glm::vec3& cameraPos, double waveClock)
{
	UnderwaterCameraData out{};
	if (!std::isfinite(cameraPos.x) || !std::isfinite(cameraPos.y) || !std::isfinite(cameraPos.z))
		return out;

	// A fresh snapshot, like the `water.surfaceAt` script binding (EngineApi.cpp) —
	// the one-off-question use WaterIndex::build documents itself for. `t` plays no
	// part here (the comment above explains why), so 0.0 is as good as any value.
	water::Surface surf;
	const water::WaterIndex index = water::WaterIndex::build(world);
	if (!index.surfaceAt(cameraPos.x, cameraPos.z, 0.0, surf))
		return out;   // dry at this XZ — WaterIndex already clips the shore itself

	// The surface the camera meets: the flat level, or with tessellation the level plus the wave the
	// geometry stands at under the camera (the same formula the material displaces by). The passes get
	// the whole description (surfaceHeight and friends) and evaluate the surface per pixel.
	float surfaceLevel = surf.level;
	out.surfaceLevel = surf.level;
	if (waveClock >= 0.0 && waterTessellationAvailable())
		if (const auto* tc = world.registry().try_get<TerrainComponent>(surf.terrain); tc && tc->water.tessellation)
		{
			float windDir = 0.0f, windSpd = 1.0f;
			water::WaveTrain trains[3] = { water::kWaveA, water::kWaveB, water::kWaveC };
			if (sceneWind(world.registry(), windDir, windSpd))
			{
				for (water::WaveTrain& t : trains) t = water::windTrain(t, windDir, windSpd);
				const water::WindWaveFactors f = water::windWaveFactors(windSpd);
				out.waveLengthFactor = f.length;
				out.waveSpeedFactor  = f.speed;
				out.waveSteepFactor  = f.steepness;
				out.waveTurn         = glm::radians(water::windTurnDeg(windDir));
			}
			out.surfaceHeight     = surf.tessellation.height;
			out.surfaceShoreWidth = surf.tessellation.shoreWidth;
			surfaceLevel += water::tessellatedHeight(trains, cameraPos.x, cameraPos.z, waveClock, surf.depth,
			                                         surf.tessellation.height, surf.tessellation.shoreWidth);
		}

	const float signedDepth = surfaceLevel - cameraPos.y;
	if (signedDepth > surf.depth)
		return out;   // under the water's own bed — not underwater, just underground

	// surfaceY/signedDepth are reported whenever the camera is above the bed,
	// even when it reads dry below (the next check) — a camera a hair above the
	// surface still gets its real (small negative) signedDepth, not a reset-to-
	// zero default, which is what "Underwater camera: exactly on the waterline
	// reads a continuous ~0, not a special case" (test_underwater_camera.cpp)
	// pins: justOver (2.001, 1 mm above a level-2 surface) must still read a
	// small NEGATIVE signedDepth, not 0 — only `wet` has a hard edge here.
	out.surfaceY    = surfaceLevel;
	out.signedDepth = signedDepth;
	// At or below the surface, not above it (flying, a dock, a boat on top of
	// the body). The CI regression this fixed (Thema 185 Schritt 1, commit
	// 71df88e3): a camera far above a lake's XZ read as wet because only the
	// lower (bed) bound above was ever checked, which among other things made
	// the Schritt 2 post pass fog the view of a plane flying over a distant lake.
	out.wet = signedDepth >= 0.0f;

	// The post pass's tint (Thema 185 Schritt 2): a Beer-Lambert ramp of the CAMERA's
	// own depth, reshaped by the body's falloff curve — 0 at the surface (shallowColor),
	// asymptotic toward 1 (deepColor) the longer the camera has been submerged. Never a
	// per-pixel scene distance, so hovering at a fixed depth gives a fixed tint. density
	// carries through unchanged; the per-pixel view-ray fog still needs the depth buffer,
	// which stays the shader's job. A dry camera within kFogDryBandEnd of the surface
	// (Thema 185 Schritt 5, fogWaterlineBand) keeps shallowColor and a faded density, so
	// the pass also fogs the floor the near plane bares where it slices the water sheet
	// off just above the line — the waterline pop came from that floor being unfogged on
	// one side of the line and fogged on the other (the shaders decide per pixel, see
	// RenderExtractor.h). Further up, density stays 0 and the pass is skipped as before.
	const water::UnderwaterFogParams& fog = surf.underwaterFog;
	const float ramp = 1.0f - std::exp(-fog.density * std::max(signedDepth, 0.0f));
	const float depthT = std::pow(std::clamp(ramp, 0.0f, 1.0f), fog.falloff);
	out.tintColor = glm::mix(fog.shallowColor, fog.deepColor, depthT);
	const float shallow = underwaterShallowFactor(surf.depth);
	out.density   = fog.density * fogWaterlineBand(signedDepth) * shallow;
	if (!out.wet)
		return out;   // above the surface: no net (causticsFadeIn is 0 there anyway)

	// The caustic pass's knobs (Thema 185 Schritt 3). The net is faded IN over the
	// first kCausticsFadeInDepth metres of the dive (smoothstep of the camera's own
	// depth): exactly 0 with the camera on the waterline, the body's full value from
	// half a metre down. A function of this frame's depth alone, like everything above
	// — no state, no hysteresis — and zero on both sides of the line, so crossing it
	// can never pop the net on or off; the pass is simply not run at 0.
	const water::UnderwaterCausticsParams& cau = surf.underwaterCaustics;
	out.causticsIntensity = cau.intensity * causticsFadeIn(signedDepth) * shallow;
	out.causticsScale     = cau.scale;
	out.causticsSpeed     = cau.speed;
	// The sea under the scene's wind (water::windTrain): a stronger wind makes a coarser
	// net (longer waves) that runs faster, and the whole net turns with the heading.
	{
		float windDir = 0.0f, windSpd = 1.0f;
		if (sceneWind(world.registry(), windDir, windSpd))
		{
			const water::WindWaveFactors f = water::windWaveFactors(windSpd);
			out.causticsScale /= f.length;
			out.causticsSpeed *= f.speed;
			out.causticsWindTurn = glm::radians(water::windTurnDeg(windDir));
		}
	}
	out.causticsDepth     = cau.depth;
	return out;
}

static bool s_waterTessellationAvailable = false;
void setWaterTessellationAvailable(bool available) { s_waterTessellationAvailable = available; }
bool waterTessellationAvailable() { return s_waterTessellationAvailable; }

float underwaterShallowFactor(float waterDepthAtCamera)
{
	if (!std::isfinite(waterDepthAtCamera)) return 0.0f;
	const float t = std::clamp(waterDepthAtCamera / kUnderwaterShallowFull, 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

float causticsFadeIn(float signedDepth)
{
	if (!std::isfinite(signedDepth)) return 0.0f;   // no depth to speak of: no net
	const float t = std::clamp(signedDepth / kCausticsFadeInDepth, 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

float fogWaterlineBand(float signedDepth)
{
	if (!std::isfinite(signedDepth)) return 0.0f;
	const float height = -signedDepth;                     // metres above the surface
	const float t = std::clamp((height - kFogDryBandFull) / (kFogDryBandEnd - kFogDryBandFull),
	                           0.0f, 1.0f);
	return 1.0f - t * t * (3.0f - 2.0f * t);
}

FogVolumeData ExtractFogVolumeData(HorizonWorld& world, bool backendSupportsVolumetricFog,
                                   bool cameraUnderwater, float aspectWidthOverHeight,
                                   float shadowDistance)
{
	// First Sky entity wins, like the puddleAmount walk above; a world with none
	// keeps the default (disabled) component, so MakeFogVolumeData sees fogMode 0.
	EnvironmentComponent ec{};
	for (auto [ee, e] : world.registry().view<EnvironmentComponent>().each()) { ec = e; break; }
	// dt = 0: this is a read of the current state, not a tick — must not advance
	// timeOfDay (see makeWorldPreviewEnvironment's identical reasoning above).
	const IRenderer::EnvironmentSettings settings = makeEnvironmentSettings(ec, 0.0f);
	return MakeFogVolumeData(settings, backendSupportsVolumetricFog, cameraUnderwater,
	                         aspectWidthOverHeight, shadowDistance);
}

} // namespace HE

// Out-of-line on purpose (see the header): the one definition the DLL exports.
RenderExtractor::RenderExtractor()
{
	// HE_COOK_STATIC=1: the same-binary A/B switch for the cooked block (off by default until a write to
	// a cooked entity un-cooks it; today such a write would render stale).
	const char* v = std::getenv("HE_COOK_STATIC");
	m_cookStatic  = v && v[0] == '1';
	const char* inc = std::getenv("HE_EXTRACT_INCREMENTAL");
	m_incremental   = !(inc && inc[0] == '0');
	const char* ver = std::getenv("HE_EXTRACT_VERIFY");
	m_verify        = ver && ver[0] == '1';
}
RenderExtractor::~RenderExtractor() = default;

void RenderExtractor::setContentManager(ContentManager* cm)
{
	const uint64_t epoch = cm ? cm->contentEpoch() : 0;
	if (cm != m_contentManager || epoch != m_sectionMaterialEpoch)
		m_sectionMaterialMissing.clear();
	m_sectionMaterialEpoch = epoch;
	m_contentManager       = cm;
}

void RenderExtractor::beginFrame()
{
	m_frameArmed  = true;
	m_frameCached = false;
	m_frameOut    = nullptr;
}

void RenderExtractor::endFrame()
{
	m_frameArmed  = false;
	m_frameCached = false;
	// The walk lives in the caller's RenderWorld: nothing here to give back or
	// clear, and the pointer must not outlive the frame it was valid for.
	m_frameOut    = nullptr;
}

RenderExtractor::FrameKey RenderExtractor::makeFrameKey(const HorizonWorld& world,
                                                        const EditorCameraOverride* editorCam) const
{
	FrameKey k;
	k.world          = &world;
	k.structureEpoch = world.structureEpoch();
	k.hasEditorCam   = editorCam != nullptr;
	if (editorCam) k.editorCam = *editorCam;
	k.contentManager = m_contentManager;
	k.materialEpoch  = m_sectionMaterialEpoch;
	k.shadowDistance = m_shadowDistance;
	k.cascadeCount   = m_cascadeCount;
	k.splitLambda    = m_splitLambda;
	k.shadowMapRes   = m_shadowMapRes;
	k.dayNight       = m_dayNight;
	k.timeOfDay      = m_timeOfDay;
	k.sunColor       = m_sunColor;
	k.sunIntensity   = m_sunIntensity;
	k.moonColor      = m_moonColor;
	k.moonIntensity  = m_moonIntensity;
	k.cloudCoverage  = m_cloudCoverage;
	k.sunTilt        = m_sunTilt;
	k.seasonLight    = m_seasonLight;
	k.windOn        = sceneWind(const_cast<HorizonWorld&>(world).registry(), k.windDirection, k.windSpeed);
	return k;
}

bool RenderExtractor::sameFrameKey(const FrameKey& a, const FrameKey& b)
{
	if (a.hasEditorCam != b.hasEditorCam) return false;
	if (a.hasEditorCam)
	{
		const EditorCameraOverride& x = a.editorCam;
		const EditorCameraOverride& y = b.editorCam;
		if (x.active != y.active || x.view != y.view || x.position != y.position
		    || x.fovDegrees != y.fovDegrees || x.nearPlane != y.nearPlane
		    || x.farPlane != y.farPlane || x.orthographic != y.orthographic
		    || x.orthoHalfHeight != y.orthoHalfHeight || x.editorIcons != y.editorIcons)
			return false;
	}
	return a.world == b.world && a.structureEpoch == b.structureEpoch
	    && a.contentManager == b.contentManager
	    && a.materialEpoch == b.materialEpoch
	    && a.shadowDistance == b.shadowDistance && a.cascadeCount == b.cascadeCount
	    && a.splitLambda == b.splitLambda && a.shadowMapRes == b.shadowMapRes
	    && a.dayNight == b.dayNight && a.timeOfDay == b.timeOfDay
	    && a.sunColor == b.sunColor && a.sunIntensity == b.sunIntensity
	    && a.moonColor == b.moonColor && a.moonIntensity == b.moonIntensity
	    && a.cloudCoverage == b.cloudCoverage
	    && a.sunTilt == b.sunTilt && a.seasonLight == b.seasonLight
	    && a.windOn == b.windOn && a.windDirection == b.windDirection && a.windSpeed == b.windSpeed;
}

RenderExtractor::FrameShape RenderExtractor::frameShapeOf(const RenderWorld& w)
{
	FrameShape s;
	s.objects        = w.objects.data();
	s.objectCount    = w.objects.size();
	s.skinnedCount   = w.skinnedObjects.size();
	s.blockCount     = w.instanceBlocks.size();
	s.lightCount     = w.lights.size();
	s.decalCount     = w.decals.size();
	s.particleCount  = w.particleBatches.size();
	s.ribbonCount    = w.ribbonBatches.size();
	s.landscapeCount = w.landscapes.size();
	return s;
}

bool RenderExtractor::sameFrameShape(const FrameShape& a, const FrameShape& b)
{
	return a.objects == b.objects && a.objectCount == b.objectCount
	    && a.skinnedCount == b.skinnedCount && a.blockCount == b.blockCount
	    && a.lightCount == b.lightCount && a.decalCount == b.decalCount
	    && a.particleCount == b.particleCount && a.ribbonCount == b.ribbonCount
	    && a.landscapeCount == b.landscapeCount;
}

void RenderExtractor::extract(HorizonWorld& world, RenderWorld& out, float aspectRatio,
                              const EditorCameraOverride* editorCam)
{
	HE_PROFILE_SCOPE_N("RenderExtractor::extract");
	auto& reg = world.registry();

	// Second and later call of a frame with the same inputs, into the RenderWorld
	// that still holds the first walk: nothing to copy, see beginFrame() in the header.
	if (m_frameArmed && m_frameCached && m_frameOut == &out
	    && sameFrameKey(m_frameKey, makeFrameKey(world, editorCam))
	    && sameFrameShape(m_frameShape, frameShapeOf(out)))
	{
		HE_PROFILE_SCOPE_N("RenderExtractor::reuse");
		if (aspectRatio != m_frameAspect)
		{
			// The aspect-dependent tail of the walk, in the walk's order: the
			// projection, then the cascade fit around it and the local layers,
			// on a shadow block reset the way clear() resets it. The fit gets the
			// scene box the walk's own fit took: the bounds in `out` may have been
			// refined since, and a fit from those would not be the one the shadow
			// pass drew its cascades with.
			extractCamera(reg, out, aspectRatio, editorCam);
			out.shadow = ShadowData{};
			fitDirectionalShadow(out, m_shadowDistance, m_cascadeCount, m_splitLambda, m_shadowMapRes,
			                     m_frameShadowBox, m_frameShadowBoxKnown);
			assignLocalShadowLayers(out);
			m_frameAspect = aspectRatio;
		}
		extractLandscapeGiHeightfield(world, out);   // not part of the frame key: the runtime's clipmap arrives from a job
		++m_reusedExtracts;
		return;
	}

	++m_fullExtracts;
	m_frameCached         = false;   // `out` is about to be rewritten: it holds no walk until this one ends
	m_frameShadowBox      = HE::AABB{};
	m_frameShadowBoxKnown = false;
	// The static mesh objects of the last walk survive the clear when nothing they were built from at the
	// world level moved (the content manager, its asset revision and epoch, the storage they sit in);
	// extractMeshes then rebuilds only the entities whose own inputs changed.
	HE::MeshExtractMemo* memo = nullptr;
	const uint64_t revision = m_contentManager ? m_contentManager->meshMaterialRevision() : 0;
	std::vector<RenderObject> kept;
	bool keptPrefix = false;
	if (m_incremental)
	{
		if (!out.meshMemo || out.meshMemo->owner != &out)
		{
			out.meshMemo        = std::make_shared<HE::MeshExtractMemo>();
			out.meshMemo->owner = &out;
		}
		memo = out.meshMemo.get();
		const bool same = memo->objects == out.objects.data() && memo->count == out.meshObjectCount
		               && memo->count <= out.objects.size() && memo->cm == m_contentManager
		               && memo->epoch == m_sectionMaterialEpoch && memo->revision == revision;
		if (same) { kept.swap(out.objects); kept.resize(memo->count); keptPrefix = true; }
		memo->kept = same;
	}
	else out.meshMemo.reset();
	recycleBands(out);
	out.clear();
	if (keptPrefix) out.objects.swap(kept);

	{ HE_PROFILE_SCOPE_N("Extract::transforms"); extractTransforms(world, reg); }
	extractCamera(reg, out, aspectRatio, editorCam);
	out.underwaterCamera = HE::queryUnderwaterCamera(world, out.camera.position, renderWaveClock());
	// Volumetric fog: the Sky entity's settings gated on the backend's capability and the
	// camera being dry (the underwater pass owns the view under water). Read once per walk.
	out.fogVolume = HE::ExtractFogVolumeData(world, m_fogCapable, out.underwaterCamera.wet,
	                                         aspectRatio, m_shadowDistance);
	// Renderables. Everything that ends up in out.objects must run before the
	// shadow fit below, which fits its frustum around their union.
	// The cooked block follows the structure epoch (the same number the frame key holds, so a reused
	// walk and the block can never disagree about which entities exist) and the content epoch.
	HE::CookedStatic* cooked = nullptr;
	// HE_COOK_STATIC=1, or a world loaded from a scene exported with the project's cooking setting on.
	// The block stays built (TransformHierarchy's frozen transforms live in it), but the incremental walk does not
	// read its rows: it keeps every object it built too, and it sees the raw writes the block cannot.
	// HE_EXTRACT_INCREMENTAL=0 brings the rows back.
	const HE::CookedStatic* packedCook = reg.ctx().find<HE::CookedStatic>();
	if (m_cookStatic || (packedCook && packedCook->enabled))
	{
		HE::refreshCookedStatic(reg, world.structureEpoch());
		cooked = &HE::cookedStaticOf(reg);
		cooked->syncContent(m_contentManager, m_sectionMaterialEpoch);
	}
	{ HE_PROFILE_SCOPE_N("Extract::meshes"); extractMeshes(reg, out, m_contentManager, m_sectionMaterialMissing, memo ? nullptr : cooked, memo); }
	if (m_verify) m_verifyMismatches += verifyMeshObjects(reg, out, m_contentManager, m_sectionMaterialMissing);
	if (m_verify && out.objectsAllDirty)
		HE_LOG_INFO(RHI, "Extract verify: full rebuild of %zu objects (walk %llu)", out.objects.size(), static_cast<unsigned long long>(out.walkSerial));
	extractLandscapeGiHeightfield(world, out);
	out.worldOrigin = world.origin();
	extractParticleBatches(reg, out, m_particleSpritesCapable);
	extractPrecipitation(reg, out);
	if (!m_foliageLod) m_foliageLod = std::make_unique<HE::FoliageLodMemory>();
	{ HE_PROFILE_SCOPE_N("Extract::foliage"); HE::extractFoliage(reg, out, m_contentManager, m_foliageLod.get()); }
	extractSkinnedMeshes(reg, out, m_contentManager, m_sectionMaterialMissing);
	extractDecals(reg, out);
	// Ropes are ordinary mesh objects and must land in out.objects before the
	// shadow fit below; trails are their own per-frame band list and need the
	// camera position extractCamera resolved above.
	extractRopes(reg, out);
	extractTrails(reg, out);
	extractWorldWidgets(world, out);
	{
		HE_PROFILE_SCOPE_N("Extract::waterObstacles");
		if (!m_waterFoam) m_waterFoam = std::make_unique<HE::WaterFoamMemory>();
		extractWaterObstacles(world, reg, out, m_contentManager, renderWaveClock(), *m_waterFoam);
	}
	// Editor-only billboards for the entities that draw nothing themselves;
	// they need the resolved camera and go into out.objects for the picker.
	extractEditorIcons(reg, out, editorCam);
	// Lights, then the day-night pass that overrides the sun/moon among them.
	{ HE_PROFILE_SCOPE_N("Extract::lights"); extractLights(reg, out); applyDayNight(out); orderLightWindow(out); }
	// Shadows last: both phases read the finished object + light sets.
	{
		HE_PROFILE_SCOPE_N("Extract::shadowFit");
		fitDirectionalShadow(out, m_shadowDistance, m_cascadeCount, m_splitLambda, m_shadowMapRes,
		                     m_frameShadowBox, m_frameShadowBoxKnown);
		assignLocalShadowLayers(out);
	}
	++out.walkSerial;
	if (memo)
	{
		// Where the kept prefix now sits, after everything appended behind it may have moved the storage.
		memo->objects  = out.objects.data();
		memo->count    = out.meshObjectCount;
		memo->cm       = m_contentManager;
		memo->epoch    = m_sectionMaterialEpoch;
		memo->revision = revision;   // the walk's start: an asset that arrived during it moved the counter past this
	}

	if (m_frameArmed)
	{
		// The walk stays where it is: the caller's RenderWorld IS the frame's state.
		m_frameOut    = &out;
		m_frameKey    = makeFrameKey(world, editorCam);
		m_frameShape  = frameShapeOf(out);
		m_frameAspect = aspectRatio;
		m_frameCached = true;
	}
}

void RenderExtractor::extractCameraOnly(HorizonWorld& world, RenderWorld& out, float aspectRatio,
                                        const EditorCameraOverride* editorCam)
{
	HE_PROFILE_SCOPE_N("RenderExtractor::extractCameraOnly");
	auto& reg = world.registry();
	// Rewrites the camera of a RenderWorld that may hold the frame's walk: the walk no longer
	// matches the aspect it was cached at.
	if (m_frameOut == &out) m_frameCached = false;
	if (!(editorCam && editorCam->active)) extractTransforms(world, reg);
	extractCamera(reg, out, aspectRatio, editorCam);
}

// ── Environment sun + moon (day-night) ────────────────────────────────────
// The sun and moon are the two built-in directional lights tagged by the
// EnvironmentComponent (envRole 1/2). The environment drives their colour,
// intensity and (day-night) arc direction — render-time only, the authored ECS
// transforms are untouched. A legacy fallback uses the first directional light
// as the sun (and synthesises the moon) for worlds without the built-ins.
void RenderExtractor::applyDayNight(RenderWorld& out) const
{
	LightData* sunLight  = nullptr;
	LightData* moonLight = nullptr;
	for (LightData& l : out.lights)
	{
		if      (l.envRole == 1) sunLight  = &l;
		else if (l.envRole == 2) moonLight = &l;
	}
	if (!sunLight)
		for (LightData& l : out.lights)
			if (l.type == 0) { sunLight = &l; break; } // legacy: first directional

	glm::vec3 sunToward(0.45f, 0.80f, 0.55f); // default high sun
	// Weak ambient floor — always added so the scene is never fully black. Under
	// heavy cloud cover it grows to replace the (switched-off) sun/moon light.
	glm::vec3 ambient(0.08f, 0.09f, 0.13f);
	// The season's light colour as a pure hue: m_sunColor already carries its brightness (and
	// the sky and clouds its colour), the geometry light below is that brightness times this.
	// Summer is exactly white, so nothing changes without seasons.
	glm::vec3 sunHue(1.0f);
	if (m_seasonLight != glm::vec3(1.0f))
		sunHue = m_seasonLight / std::max(0.299f * m_seasonLight.r + 0.587f * m_seasonLight.g + 0.114f * m_seasonLight.b, 1e-3f);

	if (m_dayNight)
	{
		// 0.25 sunrise (+X horizon) → 0.5 noon (up) → 0.75 sunset (-X) → 0/1 night.
		// The arc leans by the season's tilt (0.45 = summer): noon stands atan(1 / tilt) high.
		const float a = (m_timeOfDay - 0.25f) * 6.28318530718f;
		sunToward = glm::normalize(glm::vec3(std::cos(a), std::sin(a), m_sunTilt));
		// The moon rides the opposite arc (same hemisphere z). The sun lights the
		// scene by day, the moon by night; each fades out as its own luminary dips
		// below the horizon, both keeping their own colour (no blend to one hue).
		const glm::vec3 moonToward =
			glm::normalize(glm::vec3(-sunToward.x, -sunToward.y, sunToward.z));
		const float sunUp  = std::clamp((sunToward.y  + 0.10f) / 0.25f, 0.0f, 1.0f);
		const float moonUp = std::clamp((moonToward.y + 0.10f) / 0.25f, 0.0f, 1.0f);

		// Cloud-cover optimisation: above a coverage threshold the direct sun/moon
		// light fades to zero (skipping its contribution + shadow lookup) and its
		// energy feeds a soft scattered ambient fill, tinted by whichever is up.
		const float cov      = std::clamp(m_cloudCoverage, 0.0f, 1.0f);
		const float overcast = glm::smoothstep(0.5f, 1.0f, cov);
		const float direct   = 1.0f - overcast;
		ambient += (m_sunColor  * (m_sunIntensity  * sunUp)
		          + m_moonColor * (m_moonIntensity * moonUp)) * (overcast * 0.22f);

		// Scene geometry gets neutral (luminance-only) direct light so the sun's
		// warm hue scatters only into the sky/clouds, not the terrain.
		const float lum = 0.299f * m_sunColor.r + 0.587f * m_sunColor.g + 0.114f * m_sunColor.b;
		if (sunLight)
		{
			sunLight->color     = glm::vec3(lum) * sunHue;
			sunLight->direction = -sunToward; // light travels away from the sun
			sunLight->intensity = m_sunIntensity * sunUp * direct;
		}
		else
		{
			// No directional light in the world at all — synthesise the sun, the
			// same way the moon below always has. It used to be only the moon,
			// which left such a world lit by moonlight in broad daylight: a
			// day-night cycle whose SUN is the one thing it does not add. A world
			// with no lights is not exotic, it is what a preview hands over.
			// (push_back may reallocate out.lights, so the pointers above go stale
			// — moonLight is re-resolved below by the same push_back path.)
			LightData sun{};
			sun.type         = 0; // directional
			sun.direction    = -sunToward;
			sun.color        = glm::vec3(lum) * sunHue;
			sun.intensity    = m_sunIntensity * sunUp * direct;
			sun.envRole      = 1;
			sun.spotAngleCos = 1.0f;
			out.lights.push_back(sun);
			moonLight = nullptr;   // the push may have moved the array
			for (LightData& l : out.lights)
				if (l.envRole == 2) { moonLight = &l; break; }
		}
		if (moonLight)
		{
			moonLight->color     = m_moonColor;
			moonLight->direction = -moonToward;
			moonLight->intensity = m_moonIntensity * moonUp * direct;
		}
		else
		{
			// Legacy fallback: no built-in moon → synthesise one. (push_back may
			// reallocate out.lights, so the light pointers above are now stale.)
			LightData moon{};
			moon.type         = 0; // directional
			moon.direction    = -moonToward;
			moon.color        = m_moonColor;
			moon.intensity    = m_moonIntensity * moonUp * direct;
			moon.envRole      = 2;
			moon.spotAngleCos = 1.0f;
			out.lights.push_back(moon);
		}
	}
	else
	{
		// Day-night cycle off: the sun shines from a fixed default direction with
		// the environment's sun colour/intensity; the moon is off.
		if (sunLight)
		{
			const float lum = 0.299f * m_sunColor.r + 0.587f * m_sunColor.g + 0.114f * m_sunColor.b;
			sunLight->color     = glm::vec3(lum) * sunHue;
			sunLight->direction = -sunToward;
			sunLight->intensity = m_sunIntensity;
		}
		if (moonLight)
			moonLight->intensity = 0.0f;
	}
	out.sunDirection = glm::normalize(sunToward);
	out.ambient      = ambient;
}

void RenderExtractor::extractUI(HorizonWorld& world, float vpWidth, float vpHeight,
                                RenderWorld& out, uint32_t windowId)
{
	out.uiObjects.clear();
	if (windowId == 0)
		UISystem::extract(world, vpWidth, vpHeight, out.uiObjects, m_contentManager);
	// Live widgets (WidgetManager) append after the sorted entity UI, so they
	// always draw on top of it; internally sorted by (zOrder, layer, depth).
	world.widgets().extract(windowId, vpWidth, vpHeight, out.uiObjects);
}
