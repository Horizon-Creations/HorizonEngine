#include "HorizonScene/LandscapeWorldProxies.h"
#include "HorizonScene/LandscapeRuntime.h"
#include "HorizonScene/LandscapeWater.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/Components/FoliageComponent.h"
#include "HorizonScene/Components/LandscapeProxyComponent.h"
#include "HorizonScene/Components/MaterialComponent.h"
#include "HorizonScene/Components/MeshComponent.h"
#include "HorizonScene/Components/TransformComponent.h"
#include <ContentManager/ContentManager.h>
#include <ContentManager/DefaultAssets.h>
#include <Renderer/IRenderer.h>
#include <Diagnostics/Log.h>

#include <algorithm>
#include <unordered_set>

namespace HE
{

namespace
{
	// The entity stands where the absolute position is, seen from the world's floating origin. Float is enough: the origin follows the camera, so
	// the difference is a few kilometres at most.
	glm::vec3 relativeTo(const glm::dvec3& absolute, const glm::dvec3& origin)
	{
		return glm::vec3(absolute - origin);
	}

	void place(entt::registry& reg, entt::entity e, const glm::dvec3& absolute, const glm::dvec3& origin)
	{
		const glm::vec3 p = relativeTo(absolute, origin);
		if (auto* tf = reg.try_get<TransformComponent>(e))
		{
			if (tf->position != p) { tf->position = p; tf->dirty = true; }
			return;
		}
		TransformComponent tf;
		tf.position = p;
		tf.dirty = true;
		reg.emplace<TransformComponent>(e, tf);
	}

	bool alive(const entt::registry& reg, entt::entity e)
	{
		return e != entt::null && reg.valid(e) && reg.all_of<LandscapeProxyComponent>(e);
	}

	void ensureWaterMaterial(ContentManager& cm)
	{
		cm.ensureResident(kEngineWaterMaterialId);   // by reference, so that it is loaded (Thema 232)
	}
}

void LandscapeWorldProxies::forget()
{
	m_foliage.clear();
	m_water.clear();
	m_farWater.clear();
	m_waterRevision = 0;
	m_farRevision = 0;
	m_farHole = {};
	m_foliageRevision = 0;
	m_stats.foliageEntities = 0;
	m_stats.waterEntities = 0;
	m_stats.farWaterEntities = 0;
}

void LandscapeWorldProxies::removeEntity(HorizonWorld& world, ContentManager& content, IRenderer* renderer, entt::entity e)
{
	auto& reg = world.registry();
	HE::UUID mesh{};
	if (const auto* p = reg.try_get<LandscapeProxyComponent>(e)) mesh = p->meshId;
	world.destroyEntity(e);
	++m_stats.destroyed;
	if (mesh != HE::UUID{})
	{
		if (renderer) renderer->InvalidateMesh(mesh);
		content.unloadAsset(mesh);
	}
}

void LandscapeWorldProxies::clear(HorizonWorld& world, ContentManager& content, IRenderer* renderer)
{
	if (m_world == &world)
	{
		auto& reg = world.registry();
		for (auto& kv : m_foliage) if (alive(reg, kv.second)) removeEntity(world, content, renderer, kv.second);
		for (entt::entity e : m_water) if (alive(reg, e)) removeEntity(world, content, renderer, e);
		for (auto& kv : m_farWater) if (alive(reg, kv.second)) removeEntity(world, content, renderer, kv.second);
	}
	forget();
	m_world = nullptr;
}

void LandscapeWorldProxies::sync(HorizonWorld& world, const LandscapeRuntime& landscape, ContentManager& content, IRenderer* renderer)
{
	auto& reg = world.registry();
	if (m_world != &world)
	{
		// Another world than the one the entities were made in: they are gone with it (or belong to it, not to us).
		forget();
		m_world = &world;
	}
	const glm::dvec3 origin = world.origin();

	// ── Foliage ─────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────
	std::vector<LandscapeFoliageDraw> draws;
	if (landscape.active()) landscape.foliageDraws(draws);
	const std::vector<FoliageLayer>& layers = landscape.foliage().layers();
	const uint32_t revision = landscape.foliage().revision();

	if (revision != m_foliageRevision)
	{
		// The layers changed (settings, a new list): the runtime threw its scatters away; so do we, and make them again from what it has now.
		for (auto& kv : m_foliage) if (alive(reg, kv.second)) removeEntity(world, content, renderer, kv.second);
		m_foliage.clear();
		m_foliageRevision = revision;
	}

	std::unordered_set<FoliageKey, FoliageKeyHash> wanted;
	wanted.reserve(draws.size());
	for (const LandscapeFoliageDraw& d : draws)
	{
		if (!d.store || d.layer >= layers.size()) continue;
		const FoliageKey key{ d.tile, d.layer };
		wanted.insert(key);

		entt::entity e = entt::null;
		if (auto it = m_foliage.find(key); it != m_foliage.end() && alive(reg, it->second)) e = it->second;

		if (e == entt::null)
		{
			e = world.createEntity("LandscapeFoliage");
			LandscapeProxyComponent proxy;
			proxy.kind = LandscapeProxyComponent::Kind::Foliage;
			proxy.centre = d.centre;
			reg.emplace<LandscapeProxyComponent>(e, proxy);

			FoliageComponent fc;
			fc.layers.assign(1, layers[d.layer]);
			FoliageLayer& l = fc.layers[0];
			l.cachedInstances.clear();
			l.cachedInstances.shrink_to_fit();
			l.densityMask.clear();                  // a mask over a landscape's 0..1 means nothing per tile (LandscapeFoliage.h)
			l.store = d.store;
			reg.emplace<FoliageComponent>(e, std::move(fc));
			m_foliage[key] = e;
			++m_stats.created;
		}
		else
		{
			FoliageComponent& fc = reg.get<FoliageComponent>(e);
			if (!fc.layers.empty() && fc.layers[0].store != d.store)
				fc.layers[0].store = d.store;
			reg.get<LandscapeProxyComponent>(e).centre = d.centre;
		}
		place(reg, e, d.centre, origin);
	}
	for (auto it = m_foliage.begin(); it != m_foliage.end();)
	{
		if (!wanted.count(it->first))
		{
			if (alive(reg, it->second)) removeEntity(world, content, renderer, it->second);
			it = m_foliage.erase(it);
		}
		else ++it;
	}
	m_stats.foliageEntities = m_foliage.size();

	// ── Water ───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────
	const std::shared_ptr<const LandscapeWaterRegion> region = landscape.active() ? landscape.waterRegion() : nullptr;
	const uint64_t waterRevision = region ? region->revision : 0;
	bool waterLost = false;   // an entity gone behind our back (a scene load into the same world): make the sheets again
	for (entt::entity e : m_water) waterLost = waterLost || !alive(reg, e);
	bool farLost = false;
	for (const auto& kv : m_farWater) farLost = farLost || !alive(reg, kv.second);
	const auto makeSheet = [&](const char* name, LandscapeProxyComponent::Kind kind, StaticMeshAsset mesh, const glm::dvec3& centre, uint64_t rev) {
		const HE::UUID meshId = content.registerStaticMesh(std::move(mesh));
		++m_stats.meshesRegistered;

		const entt::entity e = world.createEntity(name);
		LandscapeProxyComponent proxy;
		proxy.kind = kind;
		proxy.centre = centre;
		proxy.meshId = meshId;
		proxy.revision = rev;
		reg.emplace<LandscapeProxyComponent>(e, proxy);

		MaterialComponent mat;
		mat.materialAssetId = kEngineWaterMaterialId;
		reg.emplace_or_replace<MaterialComponent>(e, mat);

		MeshComponent mc;
		mc.meshAssetId = meshId;
		mc.castsShadow = false;     // a translucent sheet; its shadow would be a hard grey slab
		mc.dirty = true;
		reg.emplace_or_replace<MeshComponent>(e, mc);
		++m_stats.created;
		return e;
	};
	if (waterRevision != m_waterRevision || waterLost)
	{
		// A new region replaces the old as a whole (LandscapeWater.h): the sheets are new meshes.
		for (entt::entity e : m_water) if (alive(reg, e)) removeEntity(world, content, renderer, e);
		m_water.clear();
		m_waterRevision = waterRevision;
		if (region)
		{
			ensureWaterMaterial(content);
			for (const LandscapeWaterSheet& sheet : region->sheets)
			{
				if (sheet.surface.empty()) continue;
				// The region is shared and immutable: the entity owns its copy of the mesh.
				m_water.push_back(makeSheet("LandscapeWater", LandscapeProxyComponent::Kind::Water, sheet.surface.mesh,
				                            region->centre + glm::dvec3(sheet.surface.center.x, sheet.level, sheet.surface.center.y), waterRevision));
			}
		}
	}

	// The far water, in this same call: its hole is the region whose sheets were just placed, so no frame shows a gap or water twice.
	const LandscapeFarWater& far = landscape.farWater();
	const uint64_t farRevision = landscape.active() ? far.revision() : 0;
	LandscapeFarWaterHole hole;
	if (region) hole = { region->origin, region->n };
	const bool farAll = farRevision != m_farRevision || farLost;
	if (farAll || (farRevision && !(hole == m_farHole)))
	{
		// A hole that moved concerns the blocks within a tile of where it was and where it is (LandscapeFarWater::blockMesh).
		constexpr int B = LandscapeFarWater::kFarWaterBlockTiles;
		const auto near = [](const LandscapeFarWaterHole& h, int bx, int bz) {
			return h.n > 0 && h.origin.x - 1 < (bx + 1) * B && h.origin.x + h.n >= bx * B && h.origin.z - 1 < (bz + 1) * B && h.origin.z + h.n >= bz * B;
		};
		const auto stale = [&](int bx, int bz) { return farAll || near(m_farHole, bx, bz) || near(hole, bx, bz); };
		for (auto it = m_farWater.begin(); it != m_farWater.end();)
		{
			if (!stale(it->first.first, it->first.second)) { ++it; continue; }
			if (alive(reg, it->second)) removeEntity(world, content, renderer, it->second);
			it = m_farWater.erase(it);
		}
		if (farRevision)
		{
			ensureWaterMaterial(content);
			for (int bz = 0; bz < far.blocksZ(); ++bz)
				for (int bx = 0; bx < far.blocksX(); ++bx)
				{
					StaticMeshAsset mesh;
					glm::dvec3 centre;
					if (!stale(bx, bz) || !far.blockMesh(bx, bz, hole, mesh, centre)) continue;
					m_farWater[{ bx, bz }] = makeSheet("LandscapeFarWater", LandscapeProxyComponent::Kind::FarWater, std::move(mesh), centre, farRevision);
				}
		}
		m_farRevision = farRevision;
		m_farHole = hole;
	}
	for (entt::entity e : m_water)
		if (alive(reg, e)) place(reg, e, reg.get<LandscapeProxyComponent>(e).centre, origin);
	for (const auto& kv : m_farWater)
		if (alive(reg, kv.second)) place(reg, kv.second, reg.get<LandscapeProxyComponent>(kv.second).centre, origin);
	m_stats.waterEntities = m_water.size();
	m_stats.farWaterEntities = m_farWater.size();
}

} // namespace HE
