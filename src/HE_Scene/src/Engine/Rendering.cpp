// Engine::Rendering::{Camera, Material, Effects} (Thema 360, Rendering.md). Each
// forwards to the HE::impl function that does the work, in the caller's context.
#include <Engine/Rendering/Camera.h>
#include <Engine/Rendering/Material.h>
#include <Engine/Rendering/Effects.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"
#include <iterator>

namespace Engine::Rendering {

namespace cam = HE::impl::camera;

namespace Camera {

Vec3  position()                       { return cam::getPosition(detail::ctx()); }
void  setPosition(const Vec3& p)       { cam::setPosition(detail::ctx(), p); }
Vec3  rotation()                       { return cam::getRotation(detail::ctx()); }
void  setRotation(const Vec3& r)       { cam::setRotation(detail::ctx(), r); }
float fov()                            { return cam::getFov(detail::ctx()); }
void  setFov(float degrees)            { cam::setFov(detail::ctx(), degrees); }

bool  hasRig()                         { return cam::hasRig(detail::ctx()); }
// The enums' values are the old ints (Camera.h says why they stay so).
void  setRigMode(CameraRigMode m)      { cam::setRigMode(detail::ctx(), static_cast<int>(m)); }
CameraRigMode rigMode()                { return static_cast<CameraRigMode>(cam::getRigMode(detail::ctx())); }
void  setRigTarget(::Engine::Entity t) { cam::setRigTarget(detail::ctx(), static_cast<int>(t.id())); }
::Engine::Entity rigTarget()           { return ::Engine::Entity(cam::getRigTarget(detail::ctx())); }
void  setArmLength(float length)       { cam::setArmLength(detail::ctx(), length); }
float armLength()                      { return cam::getArmLength(detail::ctx()); }
void  setTargetYawMode(CameraTargetYawMode m) { cam::setTargetYawMode(detail::ctx(), static_cast<int>(m)); }
CameraTargetYawMode targetYawMode()
{
    return static_cast<CameraTargetYawMode>(cam::getTargetYawMode(detail::ctx()));
}
float rigYaw()                         { return cam::getRigYaw(detail::ctx()); }
float rigPitch()                       { return cam::getRigPitch(detail::ctx()); }
void  addYawPitch(float dYaw, float dPitch) { cam::addYawPitch(detail::ctx(), dYaw, dPitch); }

void  setLagEnabled(bool enabled)      { cam::setLagEnabled(detail::ctx(), enabled); }
bool  isLagEnabled()                   { return cam::getLagEnabled(detail::ctx()); }
void  setLagSpeeds(float p, float r)   { cam::setLagSpeeds(detail::ctx(), p, r); }
void  snapRig()                        { cam::snapRig(detail::ctx()); }

::Engine::CameraShake playShake(ShakePreset preset)
{
    // Position m, rotation deg, Hz, s. Each step roughly doubles the amplitude
    // (a shake reads by ratio, not by absolute size), lowers the frequency
    // (heavier events rumble, light ones buzz) and lasts longer. A designer who
    // wants a different shake authors a CameraShake asset (playShake(asset)).
    struct Raw { float pos, rot, hz, seconds; };
    static constexpr Raw kPresets[] = {
        // Small: under ShakeInstance's defaults, felt but never blurring aim (footstep, light hit).
        { 0.02f, 0.3f, 15.0f, 0.25f },
        // Medium: ShakeInstance's own default strength, the "something hit me" read (landing, punch).
        { 0.05f, 0.8f, 12.0f, 0.4f  },
        // Large: twice Medium, still short enough not to steal control (heavy impact, fall damage).
        { 0.10f, 1.5f, 10.0f, 0.6f  },
        // Explosion: the top of the scale, 3 deg roll stays below motion-sickness territory; one second of tail.
        { 0.25f, 3.0f,  8.0f, 1.0f  },
    };
    const auto i = static_cast<size_t>(preset);
    const Raw& r = kPresets[i < std::size(kPresets) ? i : 1];
    return ::Engine::CameraShake(static_cast<uint32_t>(
        cam::playShake(detail::ctx(), r.pos, r.rot, r.hz, r.seconds)));
}
::Engine::CameraShake playShakeAsset(const Content::CameraShakeAsset& shake)
{
    return ::Engine::CameraShake(static_cast<uint32_t>(cam::playShakeAsset(detail::ctx(), shake.path())));
}
::Engine::CameraShake playShake(const Content::CameraShakeAsset& shake) { return playShakeAsset(shake); }
void  stopAllShakes()                  { cam::stopAllShakes(detail::ctx()); }
void  kickFov(float degrees, float attack, float hold, float decay)
{
    cam::kickFov(detail::ctx(), degrees, attack, hold, decay);
}
void  blendTo(::Engine::Entity camera, float seconds, CameraBlendCurve curve)
{
    cam::blendTo(detail::ctx(), camera.id(), seconds, static_cast<int>(curve));
}
bool  isBlending()                     { return cam::isBlending(detail::ctx()); }

namespace CameraShake {
void stop(::Engine::CameraShake s)      { cam::stopShake(detail::ctx(), static_cast<int>(s.id())); }
bool isPlaying(::Engine::CameraShake s) { return cam::isShakePlaying(detail::ctx(), static_cast<int>(s.id())); }
} // namespace CameraShake

} // namespace Camera

namespace Material {
Color param(::Engine::Entity e, const std::string& name)
{
    return HE::impl::material::getParam(detail::ctx(), e.id(), name);
}
bool setParam(::Engine::Entity e, const std::string& name, const Color& value)
{
    return HE::impl::material::setParam(detail::ctx(), e.id(), name, value);
}
} // namespace Material

EntityMaterial::EntityMaterial(const ::Engine::Entity& e) : m_entity(e.id()) {}
Color EntityMaterial::param(const std::string& name) const { return Material::param(m_entity, name); }
bool  EntityMaterial::setParam(const std::string& name, const Color& value) const
{
    return Material::setParam(m_entity, name, value);
}

namespace Effects {
::Engine::ParticleEmitter particleEmitter(::Engine::Entity e) { return ::Engine::ParticleEmitter(e.id()); }

namespace ParticleEmitter {
void play(::Engine::ParticleEmitter p)       { HE::impl::particle::play(detail::ctx(), p.id()); }
void stop(::Engine::ParticleEmitter p)       { HE::impl::particle::stop(detail::ctx(), p.id()); }
int  burst(::Engine::ParticleEmitter p, int count)
{
    return HE::impl::particle::burst(detail::ctx(), p.id(), count);
}
bool isPlaying(::Engine::ParticleEmitter p)  { return HE::impl::particle::isPlaying(detail::ctx(), p.id()); }
} // namespace ParticleEmitter
} // namespace Effects

} // namespace Engine::Rendering
