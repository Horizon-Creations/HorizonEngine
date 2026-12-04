#include "TerrainSync.h"

#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <optional>
#include <utility>

namespace HE::Ed
{
namespace
{
using json = nlohmann::json;

// ── The grids, set aside while an entity is serialized ──────────────────────
// Swapped out and back (no copy), so the serializer writes everything else
// and none of the base64.
struct GridsAside
{
	TerrainComponent* t = nullptr;
	FoliageComponent* f = nullptr;
	std::vector<float>        heights;
	std::vector<std::uint8_t> w1, w2, w3;
	std::vector<std::vector<std::uint8_t>> masks;   // one per foliage layer

	GridsAside(entt::registry& reg, Entity e)
	{
		t = reg.try_get<TerrainComponent>(e);
		f = reg.try_get<FoliageComponent>(e);
		if (t)
		{
			heights.swap(t->sculptHeights);
			w1.swap(t->layerWeights);
			w2.swap(t->layerWeights2);
			w3.swap(t->layerWeights3);
		}
		if (f)
		{
			masks.resize(f->layers.size());
			for (std::size_t i = 0; i < masks.size(); ++i) masks[i].swap(f->layers[i].densityMask);
		}
	}
	~GridsAside()
	{
		if (t)
		{
			heights.swap(t->sculptHeights);
			w1.swap(t->layerWeights);
			w2.swap(t->layerWeights2);
			w3.swap(t->layerWeights3);
		}
		if (f)
			for (std::size_t i = 0; i < masks.size(); ++i) masks[i].swap(f->layers[i].densityMask);
	}
	GridsAside(const GridsAside&) = delete;
	GridsAside& operator=(const GridsAside&) = delete;
};

// Anything that changes what the chunks are built from. Not the grids (they
// say so themselves) and not the material (read per draw).
bool shapeDiffers(const TerrainComponent& a, const TerrainComponent& b)
{
	return a.sizeX != b.sizeX || a.sizeZ != b.sizeZ || a.resolution != b.resolution ||
	       a.heightScale != b.heightScale || a.seed != b.seed ||
	       a.lodDistanceScale != b.lodDistanceScale || a.octaves != b.octaves ||
	       a.frequency != b.frequency || a.lacunarity != b.lacunarity || a.gain != b.gain ||
	       a.uvTiling != b.uvTiling || a.tessellationFactor != b.tessellationFactor ||
	       a.tessellationDistance != b.tessellationDistance ||
	       a.displacementTexture != b.displacementTexture ||
	       a.displacementStrength != b.displacementStrength ||
	       a.displacementTiling != b.displacementTiling;
}

// `n` was just built from a blob, `o` is what the entity had before. The grids
// the blob did not carry come back from `o`, and so does the runtime state: a
// settings change must not rebuild and re-upload every chunk (the loader's fresh
// component says dirty, builtRes 0), unless it changed the shape.
void restoreTerrain(TerrainComponent& n, TerrainComponent&& o)
{
	const bool heightsCame = !n.sculptHeights.empty();
	const bool weightsCame = !n.layerWeights.empty();
	if (!heightsCame) n.sculptHeights = std::move(o.sculptHeights);
	if (!weightsCame)
	{
		n.layerWeights  = std::move(o.layerWeights);
		n.layerWeights2 = std::move(o.layerWeights2);
		n.layerWeights3 = std::move(o.layerWeights3);
		n.weightRes     = o.weightRes;   // not written without the weights
	}
	n.weightmapTextureId = o.weightmapTextureId;
	std::copy(std::begin(o.avgLayerWeights), std::end(o.avgLayerWeights),
	          std::begin(n.avgLayerWeights));
	n.weightsDirty       = o.weightsDirty || weightsCame;
	n.builtRes           = o.builtRes;
	n.builtChunksPerSide = o.builtChunksPerSide;
	n.regionDirty        = o.regionDirty;
	n.dirtyMinX = o.dirtyMinX; n.dirtyMaxX = o.dirtyMaxX;
	n.dirtyMinZ = o.dirtyMinZ; n.dirtyMaxZ = o.dirtyMaxZ;
	n.dirty              = o.dirty || heightsCame || shapeDiffers(n, o);
	// The loaded field is a new one; a cache keyed on the revision must see it.
	n.water.revision     = o.water.revision + 1;
}

// Same for the foliage. `n` keeps every setting the blob carried (a peer that
// switched off a layer's shadows must not see it switched back on here); what
// comes over from `o`, layer by layer and matched by index, is what the blob
// leaves out: the mask, and the scatter where nothing it is made from changed.
// A layer the blob added scatters fresh. FoliageSystem sees changed settings
// itself and bumps the revision a retained RenderWorld keys on.
void restoreFoliage(FoliageComponent& n, FoliageComponent&& o)
{
	for (std::size_t i = 0; i < n.layers.size() && i < o.layers.size(); ++i)
	{
		FoliageLayer& nl = n.layers[i];
		FoliageLayer& ol = o.layers[i];
		const bool maskCame = !nl.densityMask.empty();
		if (!maskCame && nl.maskRes == ol.maskRes) nl.densityMask = std::move(ol.densityMask);
		const bool sameScatter = !maskCame && nl.maskRes == ol.maskRes &&
		                         nl.meshAssetId == ol.meshAssetId && nl.density == ol.density &&
		                         nl.seed == ol.seed && nl.minScale == ol.minScale &&
		                         nl.maxScale == ol.maxScale && nl.bucketSize == ol.bucketSize &&
		                         // the placement rules decide which candidates stay (Thema 180)
		                         nl.slopeMin == ol.slopeMin && nl.slopeMax == ol.slopeMax &&
		                         nl.heightMin == ol.heightMin && nl.heightMax == ol.heightMax &&
		                         nl.weightLayer == ol.weightLayer;
		if (!sameScatter) continue;   // the loader left it dirty: it re-scatters
		nl.cachedInstances = std::move(ol.cachedInstances);
		nl.store           = std::move(ol.store);
		nl.dirty           = ol.dirty;
	}
	n.dirty       = o.dirty;   // a pending whole re-scatter (the ground moved) stays pending
	n.revision    = o.revision;
	n.settingsKey = o.settingsKey;
	n.activeLayer = o.activeLayer;
}

// Apply a component blob to `e` (replace or update) with the landscape's grids
// and runtime state carried over. The stash is taken only for the components the
// blob rebuilds: one it lacks is left alone (update) or removed (replace).
bool applyKeepingGrids(HorizonWorld& world, Entity e, const std::vector<std::uint8_t>& blob,
                       bool replace)
{
	auto& reg = world.registry();
	if (!reg.valid(e) || blob.empty()) return false;

	const json comps = json::from_cbor(blob, /*strict=*/true, /*allow_exceptions=*/false);
	if (comps.is_discarded() || !comps.is_object()) return false;

	std::optional<TerrainComponent> oldT;
	std::optional<FoliageComponent> oldF;
	if (comps.contains("terrain"))
		if (auto* t = reg.try_get<TerrainComponent>(e)) oldT.emplace(std::move(*t));
	if (comps.contains("foliage"))
		if (auto* f = reg.try_get<FoliageComponent>(e)) oldF.emplace(std::move(*f));

	SceneSerializer serializer;
	const bool ok = replace ? serializer.replaceEntityComponents(world, e, blob)
	                        : serializer.applyEntityComponents(world, e, blob);
	if (!ok)
	{
		// Nothing was applied: give back what was moved out.
		if (oldT) if (auto* t = reg.try_get<TerrainComponent>(e)) *t = std::move(*oldT);
		if (oldF) if (auto* f = reg.try_get<FoliageComponent>(e)) *f = std::move(*oldF);
		return false;
	}
	if (oldT) if (auto* t = reg.try_get<TerrainComponent>(e)) restoreTerrain(*t, std::move(*oldT));
	if (oldF) if (auto* f = reg.try_get<FoliageComponent>(e)) restoreFoliage(*f, std::move(*oldF));
	return true;
}
} // namespace

// ── Blob helpers ─────────────────────────────────────────────────────────────

std::vector<std::uint8_t> TerrainSync::serializeWithoutGrids(HorizonWorld& world, Entity e)
{
	auto& reg = world.registry();
	if (!reg.valid(e)) return {};
	GridsAside aside(reg, e);
	return SceneSerializer().serializeEntityComponents(world, e);
}

bool TerrainSync::replaceKeepingGrids(HorizonWorld& world, Entity e,
                                      const std::vector<std::uint8_t>& blob)
{
	return applyKeepingGrids(world, e, blob, /*replace=*/true);
}

} // namespace HE::Ed
