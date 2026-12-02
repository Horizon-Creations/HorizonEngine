#pragma once
// Engine::World::EntityObject: a class on an entity (HorizonCode's "Entity" base).
// The handle class is ::Engine::Entity; this is the object a game writes for one.
#include <Engine/Scripting/Object.h>
#include <Engine/World/Entity.h>
#include <Engine/Physics/Contact.h>
#include <string>
#include <vector>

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

    // Net.Replication's notify, on a client: the replicated `variable` (declared
    // with notify) arrived from the authority; `oldValue` is the one it replaced.
    // The C++ form of Lua's and Python's onRep_<name> and HorizonCode's OnRep_<Var>.
    virtual void onRep(const std::string& variable, const Core::Value& oldValue)
    { (void)variable; (void)oldValue; }
    // A function of this class called by name: another machine's Net.Rpc call
    // (the sender is Net::Rpc::sender() during it) or a graph's Call Function on
    // this object. Answer true when the class has `function`; the first frontend
    // on the entity that has it takes the call (HorizonCode, then Lua/Python).
    virtual bool onRemoteCall(const std::string& function, const std::vector<Core::Value>& args)
    { (void)function; (void)args; return false; }

    // The entity this object is on (valid inside its events).
    ::Engine::Entity self() const;
    EntityTransform transform() const { return self().transform(); }
};

} // namespace Engine::World
