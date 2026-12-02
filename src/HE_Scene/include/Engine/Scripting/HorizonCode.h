#pragma once
// Engine::Scripting (docs/engine-api-inventory/Scripting.md): the bridge between
// game code and HorizonCode objects. gameInstance() is the app-wide object;
// HorizonCode:: watches and reads an object's PUBLIC variables from outside its
// graph. Every object is an ::Engine::Object (Engine/Scripting/Object.h); an
// Entity converts to one and stands for the class on it.
//
// Inside Engine::Scripting, `HorizonCode` is this submodule; the HorizonCode
// runtime's own namespace is ::HorizonCode.
#include <Engine/Scripting/Object.h>
#include <Engine/Core/Json.h>
#include <string>

namespace Engine::Scripting {

// The Game Instance (none while the game has none), e.g. the target of
// watchVariable, or gameInstance().as<MyGameInstance>().
::Engine::Object gameInstance();

namespace HorizonCode {

// `subscriber` hears every change of `target`'s PUBLIC `variable` at the end of
// the frame it happened in: a Lua/Python script as onChanged_<variable>(self,
// source, old, new), a native class as Object::onVariableChanged. An Entity as
// subscriber names the text script on it; an object names itself when it is a
// native class, else the script on its entity. A none subscriber is the caller
// (a graph's own object). False when there is no subscriber, no such object or
// no public variable of that name; watching twice is one subscription.
bool watchVariable(const ::Engine::Object& subscriber, const ::Engine::Object& target,
                   const std::string& variable);
// The native module's own subscription (one per game library): the change
// arrives as IGameLogic::onHcVariableChanged.
bool watchVariable(const ::Engine::Object& target, const std::string& variable);
// Ends a subscription; nothing when there is none.
void unwatchVariable(const ::Engine::Object& subscriber, const ::Engine::Object& target,
                     const std::string& variable);
void unwatchVariable(const ::Engine::Object& target, const std::string& variable);
// The variable's current value as a JSON document (the save file's shape:
// numbers, strings, arrays, structs as objects); null when it cannot be read
// for any of watchVariable's reasons.
::Engine::Json variable(const ::Engine::Object& target, const std::string& name);

} // namespace HorizonCode

} // namespace Engine::Scripting
