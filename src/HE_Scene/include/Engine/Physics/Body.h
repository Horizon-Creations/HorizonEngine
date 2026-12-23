#pragma once
// Engine::Physics::Body: pushing an entity's rigid body or character around
// (Physics.md "Body"). Setters answer false when the entity has no body (or the
// body's motion type cannot take it). Velocities are world axes; the angular one
// is RADIANS per second. The contact events are onCollisionEnter/Exit and
// onBeginOverlap/onEndOverlap on World::EntityObject.
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine { class Entity; }

namespace Engine::Physics::Body {

// m/s, replacing the velocity; drives the character controller when there is
// one (then relative to the ground it stands on), the rigid body otherwise.
bool setVelocity(const ::Engine::Entity& entity, Vec3 velocity);
Vec3 velocity(const ::Engine::Entity& entity);
// Rigid bodies only.
bool setAngularVelocity(const ::Engine::Entity& entity, Vec3 angularVelocity);
Vec3 angularVelocity(const ::Engine::Entity& entity);
// Newtons, continuous (call every frame); dynamic bodies only.
bool addForce(const ::Engine::Entity& entity, Vec3 force);
// An instant velocity change (call once).
bool addImpulse(const ::Engine::Entity& entity, Vec3 impulse);
bool addTorque(const ::Engine::Entity& entity, Vec3 torque);
// The push lands at a WORLD point, so it turns the body too.
bool addForceAtPosition(const ::Engine::Entity& entity, Vec3 force, Vec3 worldPoint);
bool addImpulseAtPosition(const ::Engine::Entity& entity, Vec3 impulse, Vec3 worldPoint);
// Puts body and transform at a LOCAL position in one step, no sweep.
// resetVelocity zeroes the linear and angular velocity (a respawn).
// World::Transform::setPosition is the call for an entity without a body.
bool teleport(const ::Engine::Entity& entity, Vec3 localPosition, bool resetVelocity = false);
// A rigid body or a character controller.
bool hasBody(const ::Engine::Entity& entity);

} // namespace Engine::Physics::Body

namespace Engine::Physics {

// The member form on the entity: entity.body().addImpulse(i).
class EntityBody
{
public:
    explicit EntityBody(const ::Engine::Entity& e);
    bool setVelocity(Vec3 velocity) const;
    Vec3 velocity() const;
    bool setAngularVelocity(Vec3 angularVelocity) const;
    Vec3 angularVelocity() const;
    bool addForce(Vec3 force) const;
    bool addImpulse(Vec3 impulse) const;
    bool addTorque(Vec3 torque) const;
    bool addForceAtPosition(Vec3 force, Vec3 worldPoint) const;
    bool addImpulseAtPosition(Vec3 impulse, Vec3 worldPoint) const;
    bool teleport(Vec3 localPosition, bool resetVelocity = false) const;
    bool hasBody() const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Physics
