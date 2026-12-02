#pragma once
// Engine::Scripting::Object and GameInstance: the base of every class a game
// writes, in C++ exactly as in HorizonCode, Lua and Python (Thema 360,
// Scripting.md "Classes"). A native class derives from one of the engine's
// classes, overrides the events it handles, and is registered with
// HE_ENGINE_CLASS (Engine/Class.h). Its events run with the caller's context
// open, so every Engine:: function inside them acts for this object.
#include <Engine/EngineTypes.h>
#include <string>

namespace Engine { class Entity; class Player; class HttpRequest; class Timer; class AntiCheatReport; class Window; }
namespace Engine::Net::Session { enum class DisconnectReason : int; }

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
    // the character it possesses, a text script's object. `player` is the local
    // player the input came from, `action` the InputAction's name.
    virtual void onInputPressed(const ::Engine::Player& player, const std::string& action)
    { (void)player; (void)action; }
    virtual void onInputReleased(const ::Engine::Player& player, const std::string& action)
    { (void)player; (void)action; }
    virtual void onInputAxis(const ::Engine::Player& player, const std::string& action, float value)
    { (void)player; (void)action; (void)value; }
    virtual void onInputAxis2D(const ::Engine::Player& player, const std::string& action, Vec2 value)
    { (void)player; (void)action; (void)value; }

    // World::Water's events: a body went into the water / came out of it. They
    // reach the Game Instance, the level script and the class on that entity.
    // `speed` is m/s through the surface (0 for an exit over the shore),
    // `position` the body's centre of mass.
    virtual void onEnterWater(const ::Engine::Entity& entity, float speed, Vec3 position)
    { (void)entity; (void)speed; (void)position; }
    virtual void onLeaveWater(const ::Engine::Entity& entity, float speed, Vec3 position)
    { (void)entity; (void)speed; (void)position; }

    // Physics::Joint's event: the joint entity `a` owned (tied to `b`) broke and
    // is gone for good. Reaches the Game Instance, the level script and the
    // classes on both entities.
    virtual void onJointBroken(const ::Engine::Entity& a, const ::Engine::Entity& b) { (void)a; (void)b; }

    // Net::Session's events. They reach the Game Instance and the level script.
    // The player events fire on the host; a client hears onConnected /
    // onDisconnected about itself; onLanSessionsChanged after refreshLan().
    virtual void onPlayerJoined(const ::Engine::Player& player) { (void)player; }
    virtual void onPlayerLeft(const ::Engine::Player& player) { (void)player; }
    virtual void onConnected() {}
    virtual void onDisconnected(Net::Session::DisconnectReason reason) { (void)reason; }
    virtual void onSessionStarted() {}
    virtual void onSessionEnded() {}
    virtual void onLanSessionsChanged() {}
    // Net::Http's: a request this game started was answered (request.isDone()).
    // Reaches the Game Instance and the level script.
    virtual void onHttpResponse(const ::Engine::HttpRequest& request) { (void)request; }
    // Core::Timer's: a timer this game started came due (a one-shot is gone by
    // now). Reaches the Game Instance.
    virtual void onTimer(const ::Engine::Timer& timer) { (void)timer; }
    // Net::AntiCheat's: the host's anti-cheat made a report (on a client: the host
    // sent a notice about this player). Reaches the Game Instance, the level
    // script and the class on the entity the report names; respond() in here.
    virtual void onCheatDetected(const ::Engine::AntiCheatReport& report) { (void)report; }
    // Storage::FileSystem's: a watched path appeared, vanished or changed (spelled
    // as watch() was called). Reaches the Game Instance and the level script.
    virtual void onFileChanged(const std::string& path) { (void)path; }
    // Platform's: a tray or menu-bar entry was chosen (its id, never its label), a
    // second window closed (it still exists; its widgets are gone), the main
    // window gained or lost the system's focus. They reach the Game Instance.
    virtual void onTrayItem(const std::string& id) { (void)id; }
    virtual void onMenuItem(const std::string& id) { (void)id; }
    virtual void onWindowClosed(const ::Engine::Window& window) { (void)window; }
    virtual void onWindowFocusChanged(bool focused) { (void)focused; }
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
