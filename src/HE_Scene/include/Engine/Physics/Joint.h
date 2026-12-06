#pragma once
// Engine::Physics::Joint: tying two rigid bodies together (Physics.md "Joint").
// A joint is addressed by the entity that owns it (entity A). Writes the
// entity's Joint component, so a runtime joint survives a save. A broken joint
// is gone for good and reported once by onJointBroken (Scripting::Object).
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine { class Entity; }

namespace Engine::Physics {

// Fixed reads no other field; Point and Hinge pivot on anchorA; Slider moves
// along axis; Distance keeps anchorA and anchorB apart.
HE_ENGINE_ENUM(JointType, "Physics", Fixed, Point, Hinge, Slider, Distance)

} // namespace Engine::Physics

namespace Engine::Physics::Joint {

// Replaces a joint the entity already has. Anchors are LOCAL to their own
// entity; limits are degrees (hinge) or metres (slider), min >= max = none.
// False when it cannot be built (most often: one side has no rigid body).
bool add(const ::Engine::Entity& entityA, const ::Engine::Entity& entityB, JointType type,
         Vec3 anchorA, Vec3 anchorB, Vec3 axis, float minLimit, float maxLimit);
// Removes the constraint and the component.
bool remove(const ::Engine::Entity& entity);
// Built in the simulation right now (an authored joint whose other end has not
// spawned reads false).
bool has(const ::Engine::Entity& entity);
// Hinge/slider: rad/s or m/s; maxForce <= 0 switches the motor off, a target of
// 0 with force brakes.
bool setMotor(const ::Engine::Entity& entity, float targetSpeed, float maxForce);
// Newtons; 0 never breaks.
bool setBreakForce(const ::Engine::Entity& entity, float breakForce);
// Whether the two jointed bodies collide with each other (off by default).
bool setCollideConnected(const ::Engine::Entity& entity, bool collide);

} // namespace Engine::Physics::Joint

namespace Engine::Physics {

// The member form on entity A: entity.joint().setMotor(2, 50).
class EntityJoint
{
public:
    explicit EntityJoint(const ::Engine::Entity& e);
    bool add(const ::Engine::Entity& other, JointType type, Vec3 anchorA, Vec3 anchorB, Vec3 axis,
             float minLimit, float maxLimit) const;
    bool remove() const;
    bool has() const;
    bool setMotor(float targetSpeed, float maxForce) const;
    bool setBreakForce(float breakForce) const;
    bool setCollideConnected(bool collide) const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Physics
