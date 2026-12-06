#pragma once
// Engine::Net::Replication (docs/engine-api-inventory/Net.md "Replication"): who
// owns an entity, and the replicated variables a Lua, Python or C++ class keeps
// on it. A HorizonCode class needs none of the variable functions: its
// Replicated checkbox is the declaration.
//
// Declare first (onBeginPlay): the declaration is what both machines count the
// property by. The host replicates a value it sets; a client may set one to
// predict, and the host's next value replaces it. `notify` asks for
// onRep_<name>(old) on the clients. Offline they are plain local storage, so a
// multiplayer class behaves the same in a single-player game.
#include <Engine/EngineTypes.h>
#include <string>

namespace Engine { class Entity; class Player; }

namespace Engine::Net::Replication {

// The player who owns it; invalid = the host, or nobody.
::Engine::Player owner(const ::Engine::Entity& entity);
// Does this machine drive it? True offline and for entities that do not replicate.
bool isLocallyControlled(const ::Engine::Entity& entity);

// One per type: bool, int, float, string, Vec3. False when the entity is gone,
// the name is empty, or its HorizonCode class declares the name already.
bool declareVariable(const ::Engine::Entity& entity, const std::string& name, bool initial, bool notify = false);
bool declareVariable(const ::Engine::Entity& entity, const std::string& name, int initial, bool notify = false);
bool declareVariable(const ::Engine::Entity& entity, const std::string& name, float initial, bool notify = false);
bool declareVariable(const ::Engine::Entity& entity, const std::string& name, const std::string& initial, bool notify = false);
bool declareVariable(const ::Engine::Entity& entity, const std::string& name, Vec3 initial, bool notify = false);
// A string literal is a string, not the bool it would otherwise convert to.
inline bool declareVariable(const ::Engine::Entity& entity, const std::string& name, const char* initial, bool notify = false)
{ return declareVariable(entity, name, std::string(initial), notify); }

// False when the name is not declared or holds another type.
bool setVariable(const ::Engine::Entity& entity, const std::string& name, bool value);
bool setVariable(const ::Engine::Entity& entity, const std::string& name, int value);
bool setVariable(const ::Engine::Entity& entity, const std::string& name, float value);
bool setVariable(const ::Engine::Entity& entity, const std::string& name, const std::string& value);
bool setVariable(const ::Engine::Entity& entity, const std::string& name, Vec3 value);
inline bool setVariable(const ::Engine::Entity& entity, const std::string& name, const char* value)
{ return setVariable(entity, name, std::string(value)); }

// The value; the type's zero when the name is not declared or holds another type.
bool        variableBool(const ::Engine::Entity& entity, const std::string& name);
int         variableInt(const ::Engine::Entity& entity, const std::string& name);
float       variableFloat(const ::Engine::Entity& entity, const std::string& name);
std::string variableString(const ::Engine::Entity& entity, const std::string& name);
Vec3        variableVec3(const ::Engine::Entity& entity, const std::string& name);
// The one way to tell "not declared" from "declared and zero".
bool hasVariable(const ::Engine::Entity& entity, const std::string& name);

// HorizonCode has one typed node per type, and a row has one C++ name: these are
// those nodes' names for the overloads above.
inline bool declareVariableBool(const ::Engine::Entity& e, const std::string& n, bool v, bool notify) { return declareVariable(e, n, v, notify); }
inline bool declareVariableInt(const ::Engine::Entity& e, const std::string& n, int v, bool notify) { return declareVariable(e, n, v, notify); }
inline bool declareVariableFloat(const ::Engine::Entity& e, const std::string& n, float v, bool notify) { return declareVariable(e, n, v, notify); }
inline bool declareVariableString(const ::Engine::Entity& e, const std::string& n, const std::string& v, bool notify) { return declareVariable(e, n, v, notify); }
inline bool declareVariableVec3(const ::Engine::Entity& e, const std::string& n, Vec3 v, bool notify) { return declareVariable(e, n, v, notify); }
inline bool setVariableBool(const ::Engine::Entity& e, const std::string& n, bool v) { return setVariable(e, n, v); }
inline bool setVariableInt(const ::Engine::Entity& e, const std::string& n, int v) { return setVariable(e, n, v); }
inline bool setVariableFloat(const ::Engine::Entity& e, const std::string& n, float v) { return setVariable(e, n, v); }
inline bool setVariableString(const ::Engine::Entity& e, const std::string& n, const std::string& v) { return setVariable(e, n, v); }
inline bool setVariableVec3(const ::Engine::Entity& e, const std::string& n, Vec3 v) { return setVariable(e, n, v); }

} // namespace Engine::Net::Replication
