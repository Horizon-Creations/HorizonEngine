// Engine::Rendering::{Camera, Material, Effects} (Thema 360, Rendering.md). Each
// forwards to the HE::impl function that does the work, in the caller's context.
#include <Engine/Rendering/Camera.h>
#include <Engine/Rendering/Material.h>
#include <Engine/Rendering/Effects.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"
#include "HorizonScene/EntityActive.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/ParticleSystem.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/Components/CameraComponent.h"
#include "HorizonScene/Components/CameraRigComponent.h"
#include "HorizonScene/Components/ParticleSystemComponent.h"
#include "HorizonScene/Components/TransformComponent.h"
#include <Diagnostics/Log.h>
#include <algorithm>
#include <cmath>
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

namespace {
// The main camera (isMain, else the first). `shown`: by the extractor's rule for the
// picture, which also passes over a switched-off camera; without it, the one every
// other function here acts on (mainCameraEntity in EngineApi.cpp).
entt::entity mainCamera(bool shown)
{
    HorizonWorld* w = detail::ctx().world;
    if (!w) return entt::null;
    entt::registry& reg = w->registry();
    const HE::ActiveFilter active(reg);
    entt::entity first = entt::null;
    for (auto [e, c] : reg.view<CameraComponent>().each())
    {
        if (shown && (active.off(e) || !reg.all_of<TransformComponent>(e))) continue;
        if (c.isMain) return e;
        if (first == entt::null) first = e;
    }
    return first;
}
CameraRigComponent* rig()
{
    const entt::entity e = mainCamera(false);
    return e == entt::null ? nullptr : detail::ctx().world->registry().try_get<CameraRigComponent>(e);
}

// The projection of RenderExtractor::extractCamera (which this module cannot link),
// as the half height and width of the picture: at depth 1, or in metres for an
// orthographic camera. test_camera_rig.cpp holds the two against each other.
struct View { glm::mat4 world; glm::vec2 half; bool ortho; };
bool shownView(View& v)
{
    const entt::entity e = mainCamera(true);
    if (e == entt::null) return false;
    HorizonWorld& w = *detail::ctx().world;
    const auto&   c = w.registry().get<CameraComponent>(e);
    v.world = HE::worldMatrixOf(w, e);
    v.ortho = c.orthographic;
    const float h = c.orthographic ? 5.0f : std::tan(glm::radians(c.fovDegrees + c.fovOffset) * 0.5f);
    v.half = glm::vec2(h * w.widgets().viewportAspect(), h);
    return true;
}
} // namespace

void  setArmOffset(const Vec3& o)      { if (auto* r = rig()) r->armOffset = o; }
Vec3  armOffset()                      { const auto* r = rig(); return r ? r->armOffset : Vec3(0.0f); }
void  setPivotOffset(const Vec3& o)    { if (auto* r = rig()) r->pivotOffset = o; }
Vec3  pivotOffset()                    { const auto* r = rig(); return r ? r->pivotOffset : Vec3(0.0f); }
void  setRigRoll(float degrees)        { if (auto* r = rig()) r->roll = degrees; }
float rigRoll()                        { const auto* r = rig(); return r ? r->roll : 0.0f; }

ScreenPoint worldToScreen(const Vec3& position)
{
    ScreenPoint s;
    View v;
    if (!shownView(v)) return s;
    const Vec3  p     = Vec3(glm::inverse(v.world) * glm::vec4(position, 1.0f));
    const float depth = -p.z;   // the camera looks along its -Z
    // By the distance, not the depth: behind the camera the sign would swap the sides.
    const Vec2 ndc = Vec2(p) / (v.half * (v.ortho ? 1.0f : std::max(std::abs(depth), 1e-6f)));
    s.position   = Vec2(0.5f + 0.5f * ndc.x, 0.5f - 0.5f * ndc.y);
    s.isInFront  = depth > 0.0f;
    s.isOnScreen = s.isInFront && std::abs(ndc.x) <= 1.0f && std::abs(ndc.y) <= 1.0f;
    return s;
}
ScreenRay screenToRay(const Vec2& position)
{
    ScreenRay r;
    View v;
    if (!shownView(v)) return r;
    const Vec2 at = Vec2(position.x * 2.0f - 1.0f, 1.0f - position.y * 2.0f) * v.half;
    r.origin    = Vec3(v.world * (v.ortho ? glm::vec4(at, 0.0f, 1.0f) : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)));
    r.direction = glm::normalize(glm::mat3(v.world) * (v.ortho ? Vec3(0.0f, 0.0f, -1.0f) : Vec3(at, -1.0f)));
    return r;
}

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

namespace {
// One factor of the emitter's modifiers, by the member it is.
template <typename Set> void modify(::Engine::ParticleEmitter p, const char* who, float scale, Set set)
{
    HE::impl::Ctx& c = detail::ctx();
    if (!c.world) return;
    entt::registry& reg = c.world->registry();
    const auto e = static_cast<entt::entity>(p.id());
    auto* ps = reg.valid(e) ? reg.try_get<ParticleSystemComponent>(e) : nullptr;
    if (!ps)
    {
        HE_LOG_THROTTLE(Script, Warning, 5.0, "Rendering.Effects.ParticleEmitter.%s: entity %u has no "
                        "Particle System component", who, p.id());
        return;
    }
    ParticleEmitterModifiers m = ps->modifiers;
    // A script's division by zero is no size; the pool is sized by these.
    set(m, std::isfinite(scale) ? std::max(0.0f, scale) : 0.0f);
    ParticleSystem::setModifiers(*ps, m);
}
} // namespace
void setRateScale(::Engine::ParticleEmitter p, float s)
{
    modify(p, "setRateScale", s, [](ParticleEmitterModifiers& m, float v) { m.rateScale = v; });
}
void setSpeedScale(::Engine::ParticleEmitter p, float s)
{
    modify(p, "setSpeedScale", s, [](ParticleEmitterModifiers& m, float v) { m.velocityScale = Vec3(v); });
}
void setSizeScale(::Engine::ParticleEmitter p, float s)
{
    modify(p, "setSizeScale", s, [](ParticleEmitterModifiers& m, float v) { m.sizeScale = v; });
}
void setLifetimeScale(::Engine::ParticleEmitter p, float s)
{
    modify(p, "setLifetimeScale", s, [](ParticleEmitterModifiers& m, float v) { m.lifetimeScale = v; });
}
} // namespace ParticleEmitter
} // namespace Effects

} // namespace Engine::Rendering
