#pragma once

// The engine scatters foliage tile by tile (FoliageSystem::scatterLayer). The foliage tests build their instances on one entity that
// carries both a FoliageComponent and a TerrainComponent: every flagged layer is scattered over that terrain, at its position.

#include <HorizonScene/FoliageSystem.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <utility>

inline void scatterEntityFoliage(HorizonWorld& world)
{
	auto& reg = world.registry();
	for (auto [e, foliage, terrain] : reg.view<FoliageComponent, TerrainComponent>().each())
	{
		const auto* tf  = reg.try_get<TransformComponent>(e);
		const bool  all = std::exchange(foliage.dirty, false);
		for (FoliageLayer& layer : foliage.layers)
		{
			if (!all && !layer.dirty) continue;
			layer.dirty = false;
			FoliageSystem::scatterLayer(terrain, tf ? tf->position : glm::vec3(0.0f), layer);
			++foliage.revision;
		}
	}
}
