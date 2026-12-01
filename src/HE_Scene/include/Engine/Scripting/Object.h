#pragma once
// Engine::Scripting::Object and GameInstance: the base of every class a game
// writes, in C++ exactly as in HorizonCode, Lua and Python (Thema 360,
// Scripting.md "Classes"). A native class derives from one of the engine's
// classes, overrides the events it handles, and is registered with
// HE_ENGINE_CLASS (Engine/Class.h). Its events run with the caller's context
// open, so every Engine:: function inside them acts for this object.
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
