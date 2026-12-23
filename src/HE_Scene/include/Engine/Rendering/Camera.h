#pragma once
// Engine::Rendering::Camera: the world's main camera and its rig
// (docs/engine-api-inventory/Rendering.md). Every function acts on the main
// camera (isMain, else the first camera); the rig functions are silent no-ops
// and zero getters while that camera has no CameraRigComponent (hasRig()).
#include <Engine/EngineTypes.h>
#include <Engine/World/Entity.h>
#include <Engine/Content/Asset.h>
#include <cstdint>

namespace Engine {

// One running camera shake, as Rendering::Camera::playShake hands it out. A
// handle: copying it copies the id; a shake that ran out or was stopped stays
// stopped, and stopping it again does nothing.
class CameraShake
{
public:
    constexpr CameraShake() = default;
    // The raw id the scripts and pins carry; 0 is "no shake" (there was no rig).
    constexpr CameraShake(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    void stop() const;
    bool isPlaying() const;

private:
    uint32_t m_id = 0;
};

namespace Rendering::Camera {

// The values match CameraRigComponent's (TargetYaw is saved as a uint8_t, so
// these stay in this order and only ever grow at the end).
HE_ENGINE_ENUM(CameraRigMode, "Rendering.Camera", FirstPerson, ThirdPerson)
HE_ENGINE_ENUM(CameraTargetYawMode, "Rendering.Camera", Free, Follow, FollowSmoothed)
HE_ENGINE_ENUM(CameraBlendCurve, "Rendering.Camera", Linear, SmoothStep, EaseOut)
// How hard playShake shakes; the strengths and why are in src/Engine/Rendering.cpp.
HE_ENGINE_ENUM(ShakePreset, "Rendering.Camera", Small, Medium, Large, Explosion)

// The camera's LOCAL pose (relative to its parent); rotation in Euler degrees.
// A rig overrides both every frame.
Vec3  position();
void  setPosition(const Vec3& position);
Vec3  rotation();
void  setRotation(const Vec3& rotation);
// Vertical field of view in degrees; 0 without a camera. kickFov never changes it.
float fov();
void  setFov(float degrees);

// Whether the main camera has a rig: rigMode() answers FirstPerson without one.
bool  hasRig();
void  setRigMode(CameraRigMode mode);
CameraRigMode rigMode();
// An invalid Entity makes the rig follow the possessed player again.
void  setRigTarget(::Engine::Entity target);
// The explicit target; invalid while the rig follows the possessed player.
::Engine::Entity rigTarget();
// Metres behind the pivot, third person only; not clamped.
void  setArmLength(float length);
float armLength();
// The shoulder: metres from the pivot in CAMERA space (x right, y up, z back),
// third person only.
void  setArmOffset(const Vec3& offset);
Vec3  armOffset();
// The pivot the rig turns about: metres from the target's origin in WORLD axes,
// not turned by the target.
void  setPivotOffset(const Vec3& offset);
Vec3  pivotOffset();
void  setTargetYawMode(CameraTargetYawMode mode);
CameraTargetYawMode targetYawMode();
// Where the rig looks, in degrees.
float rigYaw();
float rigPitch();
// Adds degrees: yaw unclamped, pitch clamped to the rig's limits.
void  addYawPitch(float deltaYaw, float deltaPitch);
// Degrees the view is tilted about its line of sight, for leaning into turns;
// positive tips the camera's top to its left. Changes neither where the rig looks
// nor what it does to the target.
void  setRigRoll(float degrees);
float rigRoll();

// Rig lag (runtime only, not saved; off by default). Speeds are clamped to >= 0,
// and 0 never catches up.
void  setLagEnabled(bool enabled);
bool  isLagEnabled();
void  setLagSpeeds(float position, float rotation);
// Place the camera exactly on the next frame: a teleport, a respawn, a cut.
void  snapRig();

// A shake of the given strength; an invalid CameraShake without a rig.
::Engine::CameraShake playShake(ShakePreset preset);
// The shake an authored CameraShake asset describes; an invalid CameraShake
// without a rig or when the asset is not a readable CameraShake.
::Engine::CameraShake playShake(const Content::CameraShakeAsset& shake);
// The same call under its own name: what the registry row and scripts use
// (Rendering.Camera.playShakeAsset), since a row names one distinct function.
::Engine::CameraShake playShakeAsset(const Content::CameraShakeAsset& shake);
void  stopAllShakes();
// An additive FOV offset (negative zooms in) with an attack/hold/decay envelope.
void  kickFov(float degrees, float attack, float hold, float decay);
// Hand the view to `camera` over `seconds`; <= 0, or a camera without its own
// rig, is a cut.
void  blendTo(::Engine::Entity camera, float seconds, CameraBlendCurve curve);
// Whether any blend runs in the world.
bool  isBlending();

// Where a world position is in the picture: 0..1 across it from its TOP LEFT.
// Outside the picture the numbers go on past 0 and 1; for a point behind the camera
// they are mirrored back to the side it is on, so an edge marker points the right way.
struct ScreenPoint
{
    Vec2 position   = Vec2(0.0f);
    bool isInFront  = false;   // of the camera
    bool isOnScreen = false;   // in front and inside the picture (something may still hide it)
};
// The line through a place in the picture; `direction` has length 1. Zero without a camera.
struct ScreenRay
{
    Vec3 origin    = Vec3(0.0f);
    Vec3 direction = Vec3(0.0f);
};
// Both through the camera in the picture (isMain, else the first that is switched
// on) as it stands at the call: a rig moves it after the scripts have run, so with
// one this is the picture last shown. The picture's shape is the last drawn one's.
ScreenPoint worldToScreen(const Vec3& position);
ScreenRay   screenToRay(const Vec2& position);

// The CameraShake handle's functions (shake.stop() is the same call).
namespace CameraShake {
void stop(::Engine::CameraShake shake);
bool isPlaying(::Engine::CameraShake shake);
} // namespace CameraShake

} // namespace Rendering::Camera

inline void CameraShake::stop() const { Rendering::Camera::CameraShake::stop(*this); }
inline bool CameraShake::isPlaying() const { return Rendering::Camera::CameraShake::isPlaying(*this); }

} // namespace Engine
