// Engine::Physics::{Body, Query, Joint, Simulation} (Thema 360, Physics.md). Each
// forwards to the HE::impl function that does the work, in the caller's context.
#include <Engine/Physics/Body.h>
#include <Engine/Physics/Query.h>
#include <Engine/Physics/Joint.h>
#include <Engine/Physics/Simulation.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"

namespace Engine::Physics {

namespace ph = HE::impl::physics;

namespace Body {
bool setVelocity(const ::Engine::Entity& e, Vec3 v)
{
    // HE::impl's setVelocity answers nothing; "no body" is the same question hasBody asks.
    HE::impl::Ctx& c = detail::ctx();
    if (!ph::hasPhysics(c, e.id())) return false;
    ph::setVelocity(c, e.id(), v);
    return true;
}
Vec3 velocity(const ::Engine::Entity& e)                    { return ph::getVelocity(detail::ctx(), e.id()); }
bool setAngularVelocity(const ::Engine::Entity& e, Vec3 w)  { return ph::setAngularVelocity(detail::ctx(), e.id(), w); }
Vec3 angularVelocity(const ::Engine::Entity& e)             { return ph::getAngularVelocity(detail::ctx(), e.id()); }
bool addForce(const ::Engine::Entity& e, Vec3 f)            { return ph::addForce(detail::ctx(), e.id(), f); }
bool addImpulse(const ::Engine::Entity& e, Vec3 i)          { return ph::addImpulse(detail::ctx(), e.id(), i); }
bool addTorque(const ::Engine::Entity& e, Vec3 t)           { return ph::addTorque(detail::ctx(), e.id(), t); }
bool addForceAtPosition(const ::Engine::Entity& e, Vec3 f, Vec3 p)
{ return ph::addForceAtPosition(detail::ctx(), e.id(), f, p); }
bool addImpulseAtPosition(const ::Engine::Entity& e, Vec3 i, Vec3 p)
{ return ph::addImpulseAtPosition(detail::ctx(), e.id(), i, p); }
bool teleport(const ::Engine::Entity& e, Vec3 p, bool resetVelocity)
{
    return resetVelocity ? ph::setPositionAndReset(detail::ctx(), e.id(), p)
                         : ph::setPosition(detail::ctx(), e.id(), p);
}
bool hasBody(const ::Engine::Entity& e)                     { return ph::hasPhysics(detail::ctx(), e.id()); }
} // namespace Body

EntityBody::EntityBody(const ::Engine::Entity& e) : m_entity(e.id()) {}
bool EntityBody::setVelocity(Vec3 v) const                  { return Body::setVelocity(m_entity, v); }
Vec3 EntityBody::velocity() const                           { return Body::velocity(m_entity); }
bool EntityBody::setAngularVelocity(Vec3 w) const           { return Body::setAngularVelocity(m_entity, w); }
Vec3 EntityBody::angularVelocity() const                    { return Body::angularVelocity(m_entity); }
bool EntityBody::addForce(Vec3 f) const                     { return Body::addForce(m_entity, f); }
bool EntityBody::addImpulse(Vec3 i) const                   { return Body::addImpulse(m_entity, i); }
bool EntityBody::addTorque(Vec3 t) const                    { return Body::addTorque(m_entity, t); }
bool EntityBody::addForceAtPosition(Vec3 f, Vec3 p) const   { return Body::addForceAtPosition(m_entity, f, p); }
bool EntityBody::addImpulseAtPosition(Vec3 i, Vec3 p) const { return Body::addImpulseAtPosition(m_entity, i, p); }
bool EntityBody::teleport(Vec3 p, bool reset) const         { return Body::teleport(m_entity, p, reset); }
bool EntityBody::hasBody() const                            { return Body::hasBody(m_entity); }

namespace Query {
namespace {
std::vector<uint32_t> ids(const ::Engine::EntityList& l)
{
    std::vector<uint32_t> out;
    out.reserve(l.size());
    for (const ::Engine::Entity& e : l) out.push_back(e.id());
    return out;
}
RaycastHit hitOf(const ph::RaycastHit& r)
{
    return { r.hit, ::Engine::Entity(r.entity), r.point, r.normal, r.distance, r.layer,
             r.contact, r.depth, r.surface };
}
std::vector<::Engine::Entity> entities(const std::vector<HE::impl::Entity>& v)
{
    return { v.begin(), v.end() };
}
// HE::impl takes the mask as the int a pin carries; the bits are what count.
int maskOf(uint32_t m) { return static_cast<int>(m); }
} // namespace

RaycastHit raycast(Vec3 o, Vec3 d, float maxDistance, uint32_t mask, const ::Engine::EntityList& ex)
{ return hitOf(ph::raycastLayers(detail::ctx(), o, d, maxDistance, maskOf(mask), ids(ex))); }
RaycastHit sphereCast(Vec3 o, Vec3 d, float radius, float maxDistance, uint32_t mask, const ::Engine::EntityList& ex)
{ return hitOf(ph::sphereCastLayers(detail::ctx(), o, d, radius, maxDistance, maskOf(mask), ids(ex))); }
std::vector<::Engine::Entity> overlapSphere(Vec3 c, float radius, uint32_t mask, const ::Engine::EntityList& ex)
{ return entities(ph::overlapSphereLayers(detail::ctx(), c, radius, maskOf(mask), ids(ex))); }
RaycastHit boxCast(Vec3 o, Vec3 half, Vec3 rot, Vec3 d, float maxDistance, uint32_t mask,
                   const ::Engine::EntityList& ex)
{ return hitOf(ph::boxCast(detail::ctx(), o, half, rot, d, maxDistance, maskOf(mask), ids(ex))); }
RaycastHit capsuleCast(Vec3 o, float radius, float height, Vec3 rot, Vec3 d, float maxDistance,
                       uint32_t mask, const ::Engine::EntityList& ex)
{ return hitOf(ph::capsuleCast(detail::ctx(), o, radius, height, rot, d, maxDistance, maskOf(mask), ids(ex))); }
std::vector<::Engine::Entity> overlapBox(Vec3 c, Vec3 half, Vec3 rot, uint32_t mask, const ::Engine::EntityList& ex)
{ return entities(ph::overlapBox(detail::ctx(), c, half, rot, maskOf(mask), ids(ex))); }
std::vector<::Engine::Entity> overlapCapsule(Vec3 c, float radius, float height, Vec3 rot, uint32_t mask,
                                             const ::Engine::EntityList& ex)
{ return entities(ph::overlapCapsule(detail::ctx(), c, radius, height, rot, maskOf(mask), ids(ex))); }
std::vector<RaycastHit> raycastAll(Vec3 o, Vec3 d, float maxDistance, uint32_t mask, const ::Engine::EntityList& ex)
{
    std::vector<RaycastHit> out;
    for (const ph::RaycastHit& h : ph::raycastAll(detail::ctx(), o, d, maxDistance, maskOf(mask), ids(ex)))
        out.push_back(hitOf(h));
    return out;
}
} // namespace Query

namespace Joint {
bool add(const ::Engine::Entity& a, const ::Engine::Entity& b, JointType type, Vec3 anchorA, Vec3 anchorB,
         Vec3 axis, float minLimit, float maxLimit)
{
    // An unknown type is refused, not built as Fixed (HE::impl's fallback for old graphs).
    const int t = static_cast<int>(type);
    if (t < 0 || t > static_cast<int>(JointType::Distance)) return false;
    return ph::addJoint(detail::ctx(), a.id(), b.id(), t, anchorA, anchorB, axis, minLimit, maxLimit);
}
bool remove(const ::Engine::Entity& e)                      { return ph::removeJoint(detail::ctx(), e.id()); }
bool has(const ::Engine::Entity& e)                         { return ph::hasJoint(detail::ctx(), e.id()); }
bool setMotor(const ::Engine::Entity& e, float speed, float maxForce)
{ return ph::setJointMotor(detail::ctx(), e.id(), speed, maxForce); }
bool setBreakForce(const ::Engine::Entity& e, float f)      { return ph::setJointBreakForce(detail::ctx(), e.id(), f); }
bool setCollideConnected(const ::Engine::Entity& e, bool c) { return ph::setJointCollideConnected(detail::ctx(), e.id(), c); }
} // namespace Joint

EntityJoint::EntityJoint(const ::Engine::Entity& e) : m_entity(e.id()) {}
bool EntityJoint::add(const ::Engine::Entity& other, JointType type, Vec3 anchorA, Vec3 anchorB, Vec3 axis,
                      float minLimit, float maxLimit) const
{ return Joint::add(m_entity, other, type, anchorA, anchorB, axis, minLimit, maxLimit); }
bool EntityJoint::remove() const                            { return Joint::remove(m_entity); }
bool EntityJoint::has() const                               { return Joint::has(m_entity); }
bool EntityJoint::setMotor(float s, float f) const          { return Joint::setMotor(m_entity, s, f); }
bool EntityJoint::setBreakForce(float f) const              { return Joint::setBreakForce(m_entity, f); }
bool EntityJoint::setCollideConnected(bool c) const         { return Joint::setCollideConnected(m_entity, c); }

namespace Simulation {
void setGravity(Vec3 g) { ph::setGravity(detail::ctx(), g); }
Vec3 gravity()          { return ph::getGravity(detail::ctx()); }
} // namespace Simulation

} // namespace Engine::Physics
