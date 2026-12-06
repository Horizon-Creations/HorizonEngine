#pragma once
#include <entt/entt.hpp>
#include "LandscapeProxyComponent.h"

namespace HE
{
    // Everything a landscape generates for itself: the proxies of a tile landscape
    // (LandscapeProxyComponent: far cells, water sheets). None of them is saved, listed,
    // replicated or picked on its own: the landscape is the source of truth and they are made
    // again from it. One predicate so that a new kind of generated child is added HERE and not
    // forgotten at the ten places that have to skip it (serializer, outliner, replication, ...).
    inline bool isTerrainGenerated(const entt::registry& reg, entt::entity e)
    {
        return reg.all_of<LandscapeProxyComponent>(e);
    }
}
