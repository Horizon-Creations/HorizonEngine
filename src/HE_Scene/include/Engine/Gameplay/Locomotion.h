#pragma once
// Engine::Gameplay::Locomotion: telling a character what to do (Gameplay.md
// "Locomotion"). The write half of Movement; not offered to sync graphs. A silent
// no-op on an entity without a Movement component.
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine { class Entity; }

namespace Engine::Gameplay::Locomotion {

// The space move() reads its direction in (the Movement component's "Move
// Direction Is"): World axes, or the camera's facing flattened onto the ground.
HE_ENGINE_ENUM(MoveSpace, "Gameplay.Locomotion", World, Camera)

// Length is the throttle 0..1 (clamped), Y ignored, in the component's "Move
// Direction Is" space. Accumulates; call every frame, the intent clears at frame end.
void move(const ::Engine::Entity& entity, Vec3 direction);
// Degrees this frame, accumulated. Yaw turns the character; pitch tilts the camera
// rig that follows it (within the rig's pitch limits).
void look(const ::Engine::Entity& entity, float yawDegrees, float pitchDegrees);
// Top speed in m/s at full input; maxSpeed is 0 without a Movement component.
void setMaxSpeed(const ::Engine::Entity& entity, float speed);
float maxSpeed(const ::Engine::Entity& entity);
// Turn to face the direction of travel. Off when something else owns the facing.
void setOrientToMovement(const ::Engine::Entity& entity, bool enabled);
// Leave the ground at `speed` m/s; 0 (or less) = the character's authored Jump
// Speed. True when it left the ground; refused mid-air except ~0.1 s coyote time.
bool jump(const ::Engine::Entity& entity, float speed = 0.0f);
// Which space move() reads; World without a Movement component.
void setMoveSpace(const ::Engine::Entity& entity, MoveSpace space);
MoveSpace moveSpace(const ::Engine::Entity& entity);

} // namespace Engine::Gameplay::Locomotion

namespace Engine::Gameplay {

// The member form on the entity: entity.locomotion().jump().
class EntityLocomotion
{
public:
    explicit EntityLocomotion(const ::Engine::Entity& e);
    void move(Vec3 direction) const;
    void look(float yawDegrees, float pitchDegrees) const;
    void setMaxSpeed(float speed) const;
    float maxSpeed() const;
    void setOrientToMovement(bool enabled) const;
    bool jump(float speed = 0.0f) const;
    void setMoveSpace(Locomotion::MoveSpace space) const;
    Locomotion::MoveSpace moveSpace() const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Gameplay
