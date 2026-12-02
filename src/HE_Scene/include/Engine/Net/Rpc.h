#pragma once
// Engine::Net::Rpc (docs/engine-api-inventory/Net.md "Rpc"): run a function of the
// class on an entity on another machine. Fire-and-forget: nothing comes back.
// The receiver is the first frontend on that entity that has the function: its
// class (HorizonCode, or a native class through EntityObject::onRemoteCall),
// then its Lua/Python script.
//
//   Engine::Net::Rpc::callServer(door, "Open", 5, "north");
//
// Offline, and on the host, callServer runs the function here: a single-player
// game is its own server. Only classes (HorizonCode or native) run a local call;
// a script calls its own method directly.
#include <Engine/EngineTypes.h>
#include <Engine/Net/Replication.h>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

// Forward declarations only: Entity.h includes this header for entity.net().
namespace Engine { class Entity; class Player; }

namespace Engine::Net {

// One argument of a remote call. The receiving function's signature decides; the
// numeric types count as one family there.
class RpcArg
{
public:
    enum class Kind { Bool, Int, Float, String, Vec3, Ref };
    RpcArg(bool v) : m_kind(Kind::Bool), m_i(v ? 1 : 0) {}
    RpcArg(int v) : m_kind(Kind::Int), m_i(v) {}
    RpcArg(uint32_t v) : m_kind(Kind::Int), m_i(static_cast<int>(v)) {}
    RpcArg(float v) : m_kind(Kind::Float), m_f(v) {}
    RpcArg(double v) : m_kind(Kind::Float), m_f(static_cast<float>(v)) {}
    RpcArg(const char* v) : m_kind(Kind::String), m_s(v ? v : "") {}
    RpcArg(std::string v) : m_kind(Kind::String), m_s(std::move(v)) {}
    RpcArg(Vec3 v) : m_kind(Kind::Vec3), m_v(v) {}
    RpcArg(const ::Engine::Entity& e);
    // A player (an object reference) arrives as one.
    RpcArg(const ::Engine::Player& p);

    Kind kind() const { return m_kind; }
    bool asBool() const { return m_i != 0; }
    int asInt() const { return m_i; }
    float asFloat() const { return m_f; }
    const std::string& asString() const { return m_s; }
    Vec3 asVec3() const { return m_v; }

private:
    Kind m_kind;
    int m_i = 0;
    float m_f = 0.0f;
    std::string m_s;
    Vec3 m_v{ 0.0f };
};

namespace Rpc {

// Run `function` on the host. True when it was sent (or, offline, ran here).
bool callServer(const ::Engine::Entity& entity, const std::string& function, const std::vector<RpcArg>& args = {});
// Host: run it on `player`'s machine (the host's own player: here).
bool callClient(const ::Engine::Player& player, const ::Engine::Entity& entity, const std::string& function,
                const std::vector<RpcArg>& args = {});
// Host: run it everywhere, here included. The answer is the local run's.
bool callAllClients(const ::Engine::Entity& entity, const std::string& function, const std::vector<RpcArg>& args = {});
// Let any client call `function` on the entity (a HorizonCode function says so in
// its header; this is the same flag for Lua, Python and C++ classes).
bool setAllowAnyClient(const ::Engine::Entity& entity, const std::string& function);
// Inside a delivered call: who sent it. Invalid outside one.
::Engine::Player sender();

template <typename A0, typename... A>
    requires (!std::is_same_v<std::decay_t<A0>, std::vector<RpcArg>>)
bool callServer(const ::Engine::Entity& entity, const std::string& function, A0&& a0, A&&... a)
{ return callServer(entity, function, std::vector<RpcArg>{ RpcArg(a0), RpcArg(a)... }); }
template <typename A0, typename... A>
    requires (!std::is_same_v<std::decay_t<A0>, std::vector<RpcArg>>)
bool callClient(const ::Engine::Player& player, const ::Engine::Entity& entity, const std::string& function, A0&& a0, A&&... a)
{ return callClient(player, entity, function, std::vector<RpcArg>{ RpcArg(a0), RpcArg(a)... }); }
template <typename A0, typename... A>
    requires (!std::is_same_v<std::decay_t<A0>, std::vector<RpcArg>>)
bool callAllClients(const ::Engine::Entity& entity, const std::string& function, A0&& a0, A&&... a)
{ return callAllClients(entity, function, std::vector<RpcArg>{ RpcArg(a0), RpcArg(a)... }); }

} // namespace Rpc

// The member form on the entity: entity.net().setVariable("hp", 90),
// entity.net().callServer("Open", 5).
class EntityNet
{
public:
    explicit EntityNet(const ::Engine::Entity& e);
    ::Engine::Player owner() const;
    bool isLocallyControlled() const;
    template <typename T> bool declareVariable(const std::string& name, T initial, bool notify = false) const
    { return Replication::declareVariable(entity(), name, initial, notify); }
    template <typename T> bool setVariable(const std::string& name, T value) const
    { return Replication::setVariable(entity(), name, value); }
    bool declareVariableBool(const std::string& n, bool v, bool notify) const;
    bool declareVariableInt(const std::string& n, int v, bool notify) const;
    bool declareVariableFloat(const std::string& n, float v, bool notify) const;
    bool declareVariableString(const std::string& n, const std::string& v, bool notify) const;
    bool declareVariableVec3(const std::string& n, Vec3 v, bool notify) const;
    bool setVariableBool(const std::string& n, bool v) const;
    bool setVariableInt(const std::string& n, int v) const;
    bool setVariableFloat(const std::string& n, float v) const;
    bool setVariableString(const std::string& n, const std::string& v) const;
    bool setVariableVec3(const std::string& n, Vec3 v) const;
    bool        variableBool(const std::string& name) const;
    int         variableInt(const std::string& name) const;
    float       variableFloat(const std::string& name) const;
    std::string variableString(const std::string& name) const;
    Vec3        variableVec3(const std::string& name) const;
    bool        hasVariable(const std::string& name) const;
    template <typename... A> bool callServer(const std::string& function, A&&... a) const
    { return Rpc::callServer(entity(), function, std::vector<RpcArg>{ RpcArg(a)... }); }
    template <typename... A> bool callClient(const ::Engine::Player& player, const std::string& function, A&&... a) const
    { return Rpc::callClient(player, entity(), function, std::vector<RpcArg>{ RpcArg(a)... }); }
    template <typename... A> bool callAllClients(const std::string& function, A&&... a) const
    { return Rpc::callAllClients(entity(), function, std::vector<RpcArg>{ RpcArg(a)... }); }
    bool setAllowAnyClient(const std::string& function) const;
    // Net::AntiCheat::expectDisplacement on this entity.
    void expectDisplacement(float maxDistance) const;

private:
    ::Engine::Entity entity() const;
    uint32_t m_entity;
};

} // namespace Engine::Net
