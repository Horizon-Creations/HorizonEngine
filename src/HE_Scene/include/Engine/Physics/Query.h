#pragma once
// Engine::Physics::Query: asking the physics world what is where (Physics.md
// "Query"). Points and normals are WORLD space. Every query takes `layerMask`
// (bit N = collision channel N, CollisionMask::All by default; 0 sees nothing)
// and `excluded`, the entities it ignores (the caster itself, for a ground
// check). Without a physics world every query misses / answers empty.
#include <Engine/EngineTypes.h>
#include <Engine/World/Entity.h>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine::Physics {

// The channels a query may see: bit N = channel N (Project Settings > Collision
// Layers names them). A bitmask, not a closed set, so it stays a number.
struct CollisionMask
{
    static constexpr uint32_t None = 0;
    static constexpr uint32_t All  = 0xFFFFFFFFu;
};

} // namespace Engine::Physics

namespace Engine::Physics::Query {

// One hit. `hit` is false on a miss (and every other field is zero then).
struct RaycastHit
{
    bool             hit = false;
    ::Engine::Entity entity;
    Vec3             point    = Vec3(0.0f);
    Vec3             normal   = Vec3(0.0f);
    float            distance = 0.0f;
    int              layer    = 0;   // the collision channel of what was hit
    // Where the two touch, on the surface of what was hit. `point` for a ray; for
    // a sweep `point` is the shape's CENTRE at the hit and this is the spot.
    Vec3             contact  = Vec3(0.0f);
    // Metres the shape was inside already where the sweep began, 0 otherwise.
    float            depth    = 0.0f;
    std::string      surface;        // the hit Collider's Surface text, "" when it has none
};

// The first thing on the ray (triggers included). `direction` need not be normalised.
RaycastHit raycast(Vec3 origin, Vec3 direction, float maxDistance = 1000.0f,
                   uint32_t layerMask = CollisionMask::All, const ::Engine::EntityList& excluded = {});
// A sphere swept along the ray; it skips triggers (a sweep asks what would block it).
RaycastHit sphereCast(Vec3 origin, Vec3 direction, float radius, float maxDistance,
                      uint32_t layerMask = CollisionMask::All, const ::Engine::EntityList& excluded = {});
// Every entity overlapping the sphere, triggers included.
std::vector<::Engine::Entity> overlapSphere(Vec3 center, float radius, uint32_t layerMask = CollisionMask::All,
                                            const ::Engine::EntityList& excluded = {});
// `rotation` is Euler degrees, read like an entity's own; `distance` is where the
// box CENTRE stopped, not the touch point.
RaycastHit boxCast(Vec3 origin, Vec3 halfExtents, Vec3 rotation, Vec3 direction, float maxDistance,
                   uint32_t layerMask = CollisionMask::All, const ::Engine::EntityList& excluded = {});
// `height` is the FULL height including the caps (the Collider's own number).
RaycastHit capsuleCast(Vec3 origin, float radius, float height, Vec3 rotation, Vec3 direction,
                       float maxDistance, uint32_t layerMask = CollisionMask::All,
                       const ::Engine::EntityList& excluded = {});
std::vector<::Engine::Entity> overlapBox(Vec3 center, Vec3 halfExtents, Vec3 rotation,
                                         uint32_t layerMask = CollisionMask::All,
                                         const ::Engine::EntityList& excluded = {});
// An upright capsule of full `height`; `rotation` lays it down.
std::vector<::Engine::Entity> overlapCapsule(Vec3 center, float radius, float height, Vec3 rotation,
                                             uint32_t layerMask = CollisionMask::All,
                                             const ::Engine::EntityList& excluded = {});
// Every body on the ray, nearest first, one entry per entity.
std::vector<RaycastHit> raycastAll(Vec3 origin, Vec3 direction, float maxDistance,
                                   uint32_t layerMask = CollisionMask::All,
                                   const ::Engine::EntityList& excluded = {});

} // namespace Engine::Physics::Query
