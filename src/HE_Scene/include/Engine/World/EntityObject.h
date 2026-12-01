#pragma once
// Engine::World::EntityObject: a class on an entity (HorizonCode's "Entity" base).
// The handle class is ::Engine::Entity; this is the object a game writes for one.
#include <Engine/Scripting/Object.h>
#include <Engine/World/Entity.h>
#include <Engine/Physics/Contact.h>

namespace Engine::World {

class EntityObject : public Scripting::Object
{
public:
    static constexpr const char* kEngineBase = "Entity";

    // Physics.Body's events: a blocking contact began (who, where, how) / ended.
    virtual void onCollisionEnter(::Engine::Entity other, const Physics::Contact& contact)
    { (void)other; (void)contact; }
    virtual void onCollisionExit(::Engine::Entity other) { (void)other; }

    // The entity this object is on (valid inside its events).
    ::Engine::Entity self() const;
    EntityTransform transform() const { return self().transform(); }
};

} // namespace Engine::World
