#pragma once
// Engine::Scripting::Object and GameInstance: the base of every class a game
// writes, in C++ exactly as in HorizonCode, Lua and Python (Thema 360,
// Scripting.md "Classes"). A native class derives from one of the engine's
// classes, overrides the events it handles, and is registered with
// HE_ENGINE_CLASS (Engine/Class.h). Its events run with the caller's context
// open, so every Engine:: function inside them acts for this object.
#include <Engine/EngineTypes.h>
#include <string>

namespace Engine::Scripting {

class Object
{
public:
    // The engine class this one is (HorizonCode's engineClasses()): "" = Object.
    static constexpr const char* kEngineBase = "";

    virtual ~Object() = default;
    virtual void onConstruct() {}
    virtual void onDestruct() {}
    virtual void onBeginPlay() {}
    virtual void onTick(float deltaTime) { (void)deltaTime; }

    // Input.Actions' events (Input.md), for a class the input reaches: the Player,
    // the character it possesses, a text script's object. `action` is the
    // InputAction's name.
    virtual void onInputPressed(const std::string& action)  { (void)action; }
    virtual void onInputReleased(const std::string& action) { (void)action; }
    virtual void onInputAxis(const std::string& action, float value) { (void)action; (void)value; }
    virtual void onInputAxis2D(const std::string& action, Vec2 value) { (void)action; (void)value; }
};

// The one app-wide object: lives across levels.
class GameInstance : public Object
{
public:
    static constexpr const char* kEngineBase = "GameInstance";
    virtual void onInit() {}
    virtual void onShutdown() {}
};

} // namespace Engine::Scripting
