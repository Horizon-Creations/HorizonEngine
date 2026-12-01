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
    // A trigger contact began / ended (one side is a trigger).
    virtual void onBeginOverlap(::Engine::Entity other) { (void)other; }
    virtual void onEndOverlap(::Engine::Entity other) { (void)other; }

    // Animation::Animator's events: a clip notify reached by the playhead, a
    // notify window opening / closing. The name is the artist's.
    virtual void onAnimationNotify(const std::string& name) { (void)name; }
    virtual void onAnimationNotifyBegin(const std::string& name) { (void)name; }
    virtual void onAnimationNotifyEnd(const std::string& name) { (void)name; }

    // The entity this object is on (valid inside its events).
    ::Engine::Entity self() const;
    EntityTransform transform() const { return self().transform(); }
};

} // namespace Engine::World
