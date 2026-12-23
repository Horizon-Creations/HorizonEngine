// Engine::Gameplay::{Movement, Locomotion, Navigation, Player} (Thema 360,
// Gameplay.md). Each forwards to the HE::impl function that does the work, in the
// caller's context.
#include <Engine/Gameplay/Movement.h>
#include <Engine/Gameplay/Locomotion.h>
#include <Engine/Gameplay/Navigation.h>
#include <Engine/Gameplay/Player.h>
#include <Engine/Physics/Query.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/PhysicsWorld.h"
#include "HorizonScene/Components/CharacterControllerComponent.h"

namespace Engine::Gameplay {

namespace mo = HE::impl::movement;
namespace lo = HE::impl::locomotion;
namespace na = HE::impl::nav;
namespace pl = HE::impl::player;

namespace Movement {
float speed(const ::Engine::Entity& e)         { return mo::speed(detail::ctx(), e.id()); }
float verticalSpeed(const ::Engine::Entity& e) { return mo::verticalSpeed(detail::ctx(), e.id()); }
bool isGrounded(const ::Engine::Entity& e)     { return mo::isGrounded(detail::ctx(), e.id()); }
Vec3 velocity(const ::Engine::Entity& e)       { return mo::velocity(detail::ctx(), e.id()); }
Physics::Query::RaycastHit ground(const ::Engine::Entity& e)
{
    const PhysicsWorld* physics = detail::ctx().physics;
    if (!physics) return {};
    const PhysicsWorld::RaycastHit g = physics->characterGround(e.id());
    return { g.hit, ::Engine::Entity(g.entityId), g.point, g.normal, g.distance, static_cast<int>(g.layer),
             g.contact, g.depth, g.surface };
}
Vec3 groundVelocity(const ::Engine::Entity& e)
{
    HorizonWorld* world = detail::ctx().world;
    if (!world) return Vec3(0.0f);
    auto&      reg = world->registry();
    const auto id  = static_cast<entt::entity>(e.id());
    const auto* cc = reg.valid(id) ? reg.try_get<CharacterControllerComponent>(id) : nullptr;
    return cc ? cc->groundVelocity : Vec3(0.0f);
}
float forwardAmount(const ::Engine::Entity& e) { return mo::forwardAmount(detail::ctx(), e.id()); }
float rightAmount(const ::Engine::Entity& e)   { return mo::rightAmount(detail::ctx(), e.id()); }
} // namespace Movement

EntityMovement::EntityMovement(const ::Engine::Entity& e) : m_entity(e.id()) {}
float EntityMovement::speed() const         { return Movement::speed(m_entity); }
float EntityMovement::verticalSpeed() const { return Movement::verticalSpeed(m_entity); }
bool EntityMovement::isGrounded() const     { return Movement::isGrounded(m_entity); }
Vec3 EntityMovement::velocity() const       { return Movement::velocity(m_entity); }
Physics::Query::RaycastHit EntityMovement::ground() const { return Movement::ground(m_entity); }
Vec3 EntityMovement::groundVelocity() const { return Movement::groundVelocity(m_entity); }
float EntityMovement::forwardAmount() const { return Movement::forwardAmount(m_entity); }
float EntityMovement::rightAmount() const   { return Movement::rightAmount(m_entity); }

namespace Locomotion {
void move(const ::Engine::Entity& e, Vec3 d)  { lo::move(detail::ctx(), e.id(), d); }
void look(const ::Engine::Entity& e, float yaw, float pitch) { lo::look(detail::ctx(), e.id(), yaw, pitch); }
void setMaxSpeed(const ::Engine::Entity& e, float v) { lo::setMaxSpeed(detail::ctx(), e.id(), v); }
float maxSpeed(const ::Engine::Entity& e)     { return lo::maxSpeed(detail::ctx(), e.id()); }
void setOrientToMovement(const ::Engine::Entity& e, bool on) { lo::setOrientToMovement(detail::ctx(), e.id(), on); }
// An unwired pin and an omitted script argument are both 0, so 0 (and anything
// not above it) means the authored speed rather than PhysicsWorld's refusal.
bool jump(const ::Engine::Entity& e, float speed)
{
    return speed > 0.0f ? lo::jumpWith(detail::ctx(), e.id(), speed) : lo::jump(detail::ctx(), e.id());
}
// MoveSpace's order is MovementComponent::Space's (World 0, Camera 1).
void setMoveSpace(const ::Engine::Entity& e, MoveSpace s) { lo::setMoveSpace(detail::ctx(), e.id(), static_cast<int>(s)); }
MoveSpace moveSpace(const ::Engine::Entity& e) { return static_cast<MoveSpace>(lo::moveSpace(detail::ctx(), e.id())); }
} // namespace Locomotion

EntityLocomotion::EntityLocomotion(const ::Engine::Entity& e) : m_entity(e.id()) {}
void EntityLocomotion::move(Vec3 d) const                  { Locomotion::move(m_entity, d); }
void EntityLocomotion::look(float yaw, float pitch) const  { Locomotion::look(m_entity, yaw, pitch); }
void EntityLocomotion::setMaxSpeed(float v) const          { Locomotion::setMaxSpeed(m_entity, v); }
float EntityLocomotion::maxSpeed() const                   { return Locomotion::maxSpeed(m_entity); }
void EntityLocomotion::setOrientToMovement(bool on) const  { Locomotion::setOrientToMovement(m_entity, on); }
bool EntityLocomotion::jump(float speed) const             { return Locomotion::jump(m_entity, speed); }
void EntityLocomotion::setMoveSpace(Locomotion::MoveSpace s) const { Locomotion::setMoveSpace(m_entity, s); }
Locomotion::MoveSpace EntityLocomotion::moveSpace() const  { return Locomotion::moveSpace(m_entity); }

namespace Navigation {
bool moveTo(const ::Engine::Entity& e, Vec3 p)    { return na::moveTo(detail::ctx(), e.id(), p.x, p.y, p.z); }
void stop(const ::Engine::Entity& e)              { na::stop(detail::ctx(), e.id()); }
bool isMoving(const ::Engine::Entity& e)          { return na::isMoving(detail::ctx(), e.id()); }
bool hasPath(const ::Engine::Entity& e)           { return na::hasPath(detail::ctx(), e.id()); }
float remainingDistance(const ::Engine::Entity& e) { return na::remainingDistance(detail::ctx(), e.id()); }
void setSpeed(const ::Engine::Entity& e, float v) { na::setSpeed(detail::ctx(), e.id(), v); }
} // namespace Navigation

EntityNavigation::EntityNavigation(const ::Engine::Entity& e) : m_entity(e.id()) {}
bool EntityNavigation::moveTo(Vec3 p) const           { return Navigation::moveTo(m_entity, p); }
void EntityNavigation::stop() const                   { Navigation::stop(m_entity); }
bool EntityNavigation::isMoving() const               { return Navigation::isMoving(m_entity); }
bool EntityNavigation::hasPath() const                { return Navigation::hasPath(m_entity); }
float EntityNavigation::remainingDistance() const     { return Navigation::remainingDistance(m_entity); }
void EntityNavigation::setSpeed(float v) const        { Navigation::setSpeed(m_entity, v); }

// The possession table (HE::impl::player) is process-global and speaks in object
// references, which is what both handles are.
void Player::possess(::Engine::Player p, ::Engine::PlayerCharacter c) { pl::possess(p.id(), c.id()); }
void Player::unpossess(::Engine::Player p)                            { pl::unpossess(p.id()); }
::Engine::PlayerCharacter Player::possessed(::Engine::Player p)       { return pl::possessed(p.id()); }
::Engine::Player Player::controllerOf(::Engine::PlayerCharacter c)    { return pl::controllerOf(c.id()); }
::Engine::Player Player::localPlayer(int i)                                 { return pl::controllerAt(i); }
int Player::localCount()                                              { return pl::localPlayerCount(); }
::Engine::PlayerCharacter Player::localCharacter()                    { return pl::character(); }
bool Player::isLocal(::Engine::Player p)                              { return index(p) >= 0; }
int Player::index(::Engine::Player p)
{
    if (p.id() == 0) return -1;
    for (int i = 0, n = pl::localPlayerCount(); i < n; ++i)
        if (pl::controllerAt(i) == p.id()) return i;
    return -1;
}

::Engine::Player Player::self() const                       { return detail::ctx().self; }
void Player::possess(::Engine::PlayerCharacter c)           { possess(self(), c); }
void Player::unpossess()                                    { unpossess(self()); }
::Engine::PlayerCharacter Player::possessed() const         { return possessed(self()); }

} // namespace Engine::Gameplay

namespace Engine {
namespace GP = Gameplay;
void Player::possess(const PlayerCharacter& c) const  { GP::Player::possess(*this, c); }
void Player::unpossess() const                        { GP::Player::unpossess(*this); }
PlayerCharacter Player::possessed() const             { return GP::Player::possessed(*this); }
bool Player::isLocal() const                          { return GP::Player::isLocal(*this); }
int Player::index() const                             { return GP::Player::index(*this); }

::Engine::Entity PlayerCharacter::entity() const
{
    return m_id ? ::Engine::Entity(HE::impl::entity::owned(detail::ctx(), m_id)) : ::Engine::Entity();
}
Player PlayerCharacter::controllerOf() const          { return GP::Player::controllerOf(*this); }
} // namespace Engine
