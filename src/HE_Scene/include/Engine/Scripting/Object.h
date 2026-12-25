#pragma once
// Engine::Scripting::Object and GameInstance: the base of every class a game
// writes, in C++ exactly as in HorizonCode, Lua and Python (Thema 360,
// Scripting.md "Classes"). A native class derives from one of the engine's
// classes, overrides the events it handles, and is registered with
// HE_ENGINE_CLASS (Engine/Class.h). Its events run with the caller's context
// open, so every Engine:: function inside them acts for this object. Below it,
// the ::Engine::Object handle every such object travels as.
#include <Engine/EngineTypes.h>
#include <Engine/Core/Json.h>
#include <Engine/Core/Value.h>
#include <Engine/World/Entity.h>
#include <cstdint>
#include <string>

namespace Engine { class Object; class Player; class PlayerCharacter; class Widget; class HttpRequest; class Timer; class AntiCheatReport; class Window; class Json; }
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
    // The project's fixed step (Project Settings > Game: fixed timestep, max
    // steps per frame), zero or more times a frame, on every object; deltaTime
    // is always that step.
    virtual void onFixedTick(float deltaTime) { (void)deltaTime; }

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
    // Localization's: the game's texts are in another language now ("de"). "loc:"
    // texts follow by themselves; this is for what was built with
    // Localization::text. Reaches the Game Instance.
    virtual void onLanguageChanged(const std::string& language) { (void)language; }
    // Scripting::HorizonCode's: a variable this object watches (watchVariable
    // with it as the subscriber) changed. `source` owns the variable (none for
    // the Game Instance); old and new as Core::Value. The C++ form of Lua's and
    // Python's onChanged_<Var>: one override for every watched variable.
    virtual void onVariableChanged(const ::Engine::Entity& source, const std::string& variable,
                                   const Core::Value& oldValue, const Core::Value& newValue)
    { (void)source; (void)variable; (void)oldValue; (void)newValue; }

    // The C++ form of Scripting.Object.as (the Lua/Python/HorizonCode row): an
    // object of the class `cls` is answered unchanged, any other as none.
    static ::Engine::Object as(const ::Engine::Object& object, const Content::ClassAsset& cls);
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

namespace Engine {

namespace detail {
// The native C++ object behind an object reference; null for a HorizonCode
// graph, a destroyed object or none.
Scripting::Object* nativeObjectOf(uint32_t ref);
}

// ::Engine::Object: any HorizonCode object (owner answer 100) as game code holds
// it — the class on an entity, the Game Instance, a widget, a player — whatever
// language the class is written in. A handle, like Entity: the object's
// reference (the number a graph's Ref pin carries). An Entity converts to it
// implicitly and stands for the class on it; it stays the entity until asked,
// so a text script on an entity without a class can still be a subscriber.
class Object
{
public:
    Object() = default;
    Object(uint32_t ref) : m_ref(ref) {}
    Object(const ::Engine::Entity& entity) : m_entity(entity.id()) {}
    Object(const ::Engine::Player& player);
    Object(const ::Engine::PlayerCharacter& character);
    Object(const ::Engine::Widget& widget);

    // The object reference (for an Entity: its class's, 0 when it has none).
    // Objects compare by it, as every handle compares by its id.
    uint32_t id() const;
    operator uint32_t() const { return id(); }
    // The entity this Object was made from (0 when it was made from a reference).
    uint32_t sourceEntity() const { return m_entity; }

    // The native C++ object of class T (a class registered with HE_ENGINE_CLASS),
    // or null: a HorizonCode graph, another class, none.
    template <class T> T* as() const { return dynamic_cast<T*>(detail::nativeObjectOf(id())); }
    // Scripting.Object.as: this object when it is of the class `cls`, else none.
    Object as(const Content::ClassAsset& cls) const { return Scripting::Object::as(*this, cls); }

    // Scripting::HorizonCode's functions on the handle (Scripting.md "Handles").
    Json variable(const std::string& name) const;
    bool watchVariable(const Object& target, const std::string& variable) const;
    void unwatchVariable(const Object& target, const std::string& variable) const;
    // The accessors that take an object (World.Entity.owner, UI.Widget.ofScript).
    ::Engine::Entity owner() const;
    ::Engine::Widget ofScript() const;

private:
    uint32_t m_ref = 0;
    uint32_t m_entity = 0;
};

} // namespace Engine
