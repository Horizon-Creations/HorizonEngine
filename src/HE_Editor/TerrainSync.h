#pragma once
#include <HorizonScene/HorizonWorld.h>   // Entity

#include <cstdint>
#include <vector>

// ── An entity's component blob over a collab session, without the big grids ──
// The blob is the whole entity, serialized and hashed every frame for the entity the user holds. The grids a
// TerrainComponent or a FoliageComponent may carry inline (heights, paint, a mask per foliage layer) are megabytes of
// base64 and stay out of it; the receiver keeps its own, and a foliage layer keeps what it had scattered when the blob
// does not change how it scatters.
//
// (The patches that carried the single landscape's grids between peers went with that landscape, topic 355 step 11: a
// tile world's ground is its pack and its edits file, and nothing sends those between two editors yet.)
namespace HE::Ed
{
class TerrainSync
{
public:
	// serializeEntityComponents with the grids left out.
	static std::vector<std::uint8_t> serializeWithoutGrids(HorizonWorld& world, Entity e);
	// replaceEntityComponents, but the entity keeps the grids the blob does not carry and its scattered foliage.
	static bool replaceKeepingGrids(HorizonWorld& world, Entity e, const std::vector<std::uint8_t>& blob);
};
} // namespace HE::Ed
