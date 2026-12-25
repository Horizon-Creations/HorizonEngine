#pragma once
// ── Native classes: registering a game's C++ classes (Thema 360) ─────────────
// In the game library:
//
//   class MyPlayer : public Engine::Gameplay::PlayerCharacter
//   {
//       void onCollisionEnter(Engine::Entity other, const Engine::Physics::Contact& c) override;
//   };
//   HE_ENGINE_CLASS(MyPlayer, "Content/Gameplay/MyPlayer.hasset")   // the class asset it is
//
//   // once, in one .cpp of the library:
//   HE_IMPLEMENT_NATIVE_CLASSES()
//
// The engine loads the library (GameLogicLoader), reads HE_NativeClasses and
// adds the rows to the compiled-class table every host creates classes from:
// an entity whose Script component names that asset gets a MyPlayer. The class
// runs as a HorizonCode::CompiledInstance through NativeInstance below, which
// turns the raw hooks into the typed events and opens the caller's context
// around each, so Engine:: functions inside an event act for this object.
#include <Engine/Gameplay/PlayerCharacter.h>
#include <Engine/Gameplay/Player.h>
#include <Engine/World/LevelScript.h>
#include <Engine/UI/Widget.h>
#include <Engine/Net/Session.h>
#include <Engine/Net/Http.h>
#include <Engine/Net/AntiCheat.h>
#include <Engine/Core/Timer.h>
#include <Engine/Platform/Window.h>
#include <Engine/Scripting/Object.h>
#include <Engine/World/EntityObject.h>
#include <HorizonEngine/HorizonEngineApi.h>   // Scripting::HorizonCode::Scope: opens the caller
#include <HorizonCode/HorizonCodeCompiled.h>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// Export decoration for HE_NativeClasses, the one symbol the loader looks for.
// extern "C" alone does not export from a Windows DLL, and a library built with
// -fvisibility=hidden would hide it elsewhere; spelled out, it means the same
// on every platform.
#ifndef HE_GAME_API
#  ifdef _WIN32
#    define HE_GAME_API __declspec(dllexport)
#  elif defined(__GNUC__) || defined(__clang__)
#    define HE_GAME_API __attribute__((visibility("default")))
#  else
#    define HE_GAME_API
#  endif
#endif

namespace Engine::detail {

// Every event below runs as its object: Engine:: calls inside act for it.
using Scope = ::Engine::Scripting::HorizonCode::Scope;

inline Physics::Contact contactOf(const HorizonCode::Value& v)
{
    Physics::Contact c;
    if (v.items.size() >= 3)
    {
        c.point            = v.items[0].v3;
        c.normal           = v.items[1].v3;
        c.relativeVelocity = v.items[2].v3;
    }
    if (v.items.size() >= 4) c.impulse = v.items[3].f;
    return c;
}

template <typename T>
class NativeInstance final : public HorizonCode::CompiledInstance
{
    static_assert(std::is_base_of_v<Scripting::Object, T>,
                  "a native class derives from an Engine class (Engine::Scripting::Object or below)");
    static constexpr bool kEntity = std::is_base_of_v<World::EntityObject, T>;
    static constexpr bool kGameInstance = std::is_base_of_v<Scripting::GameInstance, T>;
    static constexpr bool kWidget = std::is_base_of_v<UI::Widget, T>;
    static constexpr bool kLevel = std::is_base_of_v<World::LevelScript, T>;
    static constexpr bool kPlayer = std::is_base_of_v<Gameplay::Player, T>;

public:
    explicit NativeInstance(const char* key) : m_key(key) {}
    const char* classKey() const override { return m_key; }
    // A widget and a level script are no class of HorizonCode's taxonomy: they
    // report Object, as their graphs do.
    const char* baseClassKey() const override { return kWidget || kLevel ? "" : T::kEngineBase; }

    void onConstruct() override          { Scope s(m_ctx); m_obj.onConstruct(); }
    void onDestruct() override           { Scope s(m_ctx); m_obj.onDestruct(); }
    void onBeginPlay() override          { Scope s(m_ctx); m_obj.onBeginPlay(); }
    void onTick(float dt) override       { Scope s(m_ctx); m_obj.onTick(dt); }
    void onFixedTick(float dt) override  { Scope s(m_ctx); m_obj.onFixedTick(dt); }
    void onInit() override
    {
        if constexpr (kGameInstance) { Scope s(m_ctx); m_obj.onInit(); }
    }
    void onShutdown() override
    {
        if constexpr (kGameInstance) { Scope s(m_ctx); m_obj.onShutdown(); }
    }
    void onCollisionEnter(int other, const HorizonCode::Value& contact) override
    {
        if constexpr (kEntity)
        {
            Scope s(m_ctx);
            m_obj.onCollisionEnter(::Engine::Entity(static_cast<uint32_t>(other)), contactOf(contact));
        }
        else { (void)other; (void)contact; }
    }
    void onCollisionExit(int other) override
    {
        if constexpr (kEntity)
        {
            Scope s(m_ctx);
            m_obj.onCollisionExit(::Engine::Entity(static_cast<uint32_t>(other)));
        }
        else (void)other;
    }

#define HE_NATIVE_ENTITY_HOOK(hook, T, conv)                                                \
    void hook(T arg) override                                                              \
    { if constexpr (kEntity) { Scope s(m_ctx); m_obj.hook(conv); } else (void)arg; }
    HE_NATIVE_ENTITY_HOOK(onBeginOverlap, int, ::Engine::Entity(static_cast<uint32_t>(arg)))
    HE_NATIVE_ENTITY_HOOK(onEndOverlap, int, ::Engine::Entity(static_cast<uint32_t>(arg)))
    HE_NATIVE_ENTITY_HOOK(onAnimationNotify, const std::string&, arg)
    HE_NATIVE_ENTITY_HOOK(onAnimationNotifyBegin, const std::string&, arg)
    HE_NATIVE_ENTITY_HOOK(onAnimationNotifyEnd, const std::string&, arg)
#undef HE_NATIVE_ENTITY_HOOK

    // World.Water's and Physics.Joint's events reach every engine class the engine hands them to.
    void onEnterWater(int entity, float speed, const glm::vec3& position) override
    { Scope s(m_ctx); m_obj.onEnterWater(::Engine::Entity(static_cast<uint32_t>(entity)), speed, position); }
    void onLeaveWater(int entity, float speed, const glm::vec3& position) override
    { Scope s(m_ctx); m_obj.onLeaveWater(::Engine::Entity(static_cast<uint32_t>(entity)), speed, position); }
    void onJointBroken(int a, int b) override
    { Scope s(m_ctx); m_obj.onJointBroken(::Engine::Entity(static_cast<uint32_t>(a)), ::Engine::Entity(static_cast<uint32_t>(b))); }

    // Net.Session's and Net.Http's events (the Game Instance and the level script).
    void onPlayerJoined(int player) override
    { Scope s(m_ctx); m_obj.onPlayerJoined(::Engine::Player(static_cast<uint32_t>(player))); }
    void onPlayerLeft(int player) override
    { Scope s(m_ctx); m_obj.onPlayerLeft(::Engine::Player(static_cast<uint32_t>(player))); }
    void onConnected() override        { Scope s(m_ctx); m_obj.onConnected(); }
    void onDisconnected(int reason) override
    { Scope s(m_ctx); m_obj.onDisconnected(static_cast<Net::Session::DisconnectReason>(reason)); }
    void onSessionStarted() override   { Scope s(m_ctx); m_obj.onSessionStarted(); }
    void onSessionEnded() override     { Scope s(m_ctx); m_obj.onSessionEnded(); }
    void onLanSessionsChanged() override { Scope s(m_ctx); m_obj.onLanSessionsChanged(); }
    void onHttpResponse(int elem, int ticket) override
    {
        (void)elem;
        Scope s(m_ctx);
        m_obj.onHttpResponse(::Engine::HttpRequest(static_cast<uint32_t>(ticket)));
    }
    void onTimer(int elem, int timer) override
    {
        (void)elem;
        Scope s(m_ctx);
        m_obj.onTimer(::Engine::Timer(static_cast<uint32_t>(timer)));
    }
    // Net.AntiCheat's and Storage.FileSystem's events.
    void onCheatDetected(int reportId) override
    { Scope s(m_ctx); m_obj.onCheatDetected(::Engine::AntiCheatReport(static_cast<uint32_t>(reportId))); }
    void onFileChanged(int elem, const std::string& path) override
    {
        (void)elem;
        Scope s(m_ctx);
        m_obj.onFileChanged(path);
    }
    // Platform's events.
    void onTrayItem(int elem, const std::string& id) override
    { (void)elem; Scope s(m_ctx); m_obj.onTrayItem(id); }
    void onMenuItem(int elem, const std::string& id) override
    { (void)elem; Scope s(m_ctx); m_obj.onMenuItem(id); }
    void onWindowClosed(int elem, int window) override
    { (void)elem; Scope s(m_ctx); m_obj.onWindowClosed(::Engine::Window(static_cast<uint32_t>(window))); }
    void onWindowFocusChanged(bool focused) override
    { Scope s(m_ctx); m_obj.onWindowFocusChanged(focused); }
    void onLanguageChanged(const std::string& language) override
    { Scope s(m_ctx); m_obj.onLanguageChanged(language); }

    // Gameplay.Player's events, on a Player class.
#define HE_NATIVE_PLAYER_HOOK(hook)                                                         \
    void hook(int character) override                                                      \
    {                                                                                      \
        if constexpr (kPlayer)                                                             \
        { Scope s(m_ctx); m_obj.hook(::Engine::PlayerCharacter(static_cast<uint32_t>(character))); } \
        else (void)character;                                                              \
    }
    HE_NATIVE_PLAYER_HOOK(onPossessed)
    HE_NATIVE_PLAYER_HOOK(onCharacterDestroyed)
#undef HE_NATIVE_PLAYER_HOOK

    // ── Widgets ── (the sender is an element of this widget: UI::Widget's events)
#define HE_NATIVE_WIDGET_ELEM ::Engine::detail::widgetElementOfCaller(elem)
#define HE_NATIVE_WIDGET_HOOK(hook)                                                         \
    void hook(int elem) override                                                           \
    { if constexpr (kWidget) { Scope s(m_ctx); m_obj.hook(HE_NATIVE_WIDGET_ELEM); } else (void)elem; }
#define HE_NATIVE_WIDGET_HOOK1(hook, T, conv)                                               \
    void hook(int elem, T arg) override                                                    \
    {                                                                                      \
        if constexpr (kWidget) { Scope s(m_ctx); m_obj.hook(HE_NATIVE_WIDGET_ELEM, conv); } \
        else { (void)elem; (void)arg; }                                                    \
    }
    HE_NATIVE_WIDGET_HOOK(onClicked)
    HE_NATIVE_WIDGET_HOOK(onPressed)
    HE_NATIVE_WIDGET_HOOK(onReleased)
    HE_NATIVE_WIDGET_HOOK(onHoverEnter)
    HE_NATIVE_WIDGET_HOOK(onHoverExit)
    HE_NATIVE_WIDGET_HOOK(onFocused)
    HE_NATIVE_WIDGET_HOOK(onUnfocused)
    HE_NATIVE_WIDGET_HOOK(onRightClicked)
    HE_NATIVE_WIDGET_HOOK(onDragStarted)
    HE_NATIVE_WIDGET_HOOK(onDragLeave)
    HE_NATIVE_WIDGET_HOOK1(onTextChanged, const std::string&, arg)
    HE_NATIVE_WIDGET_HOOK1(onTextCommitted, const std::string&, arg)
    HE_NATIVE_WIDGET_HOOK1(onValueChanged, float, arg)
    HE_NATIVE_WIDGET_HOOK1(onCheckChanged, bool, arg)
    HE_NATIVE_WIDGET_HOOK1(onSelectionChanged, int, arg)
    HE_NATIVE_WIDGET_HOOK1(onDateChanged, const std::string&, arg)
    HE_NATIVE_WIDGET_HOOK1(onColorChanged, const glm::vec4&, arg)
    HE_NATIVE_WIDGET_HOOK1(onRowBind, int, arg)
    HE_NATIVE_WIDGET_HOOK1(onRowActivated, int, arg)
    HE_NATIVE_WIDGET_HOOK1(onHeaderClicked, int, arg)
    HE_NATIVE_WIDGET_HOOK1(onNodeToggled, int, arg)
    HE_NATIVE_WIDGET_HOOK1(onFileDropped, const std::string&, arg)
    HE_NATIVE_WIDGET_HOOK1(onLinkClicked, const std::string&, arg)
    HE_NATIVE_WIDGET_HOOK1(onDragMoved, const glm::vec2&, arg)
    HE_NATIVE_WIDGET_HOOK1(onDragEnded, bool, arg)
    HE_NATIVE_WIDGET_HOOK1(onDragEnter, const std::string&, arg)
    HE_NATIVE_WIDGET_HOOK1(onDrop, const std::string&, arg)
#undef HE_NATIVE_WIDGET_HOOK1
#undef HE_NATIVE_WIDGET_HOOK
    void onAnimationFinished(int elem, int property) override
    {
        if constexpr (kWidget)
        {
            Scope s(m_ctx);
            m_obj.onAnimationFinished(HE_NATIVE_WIDGET_ELEM, static_cast<UI::WidgetProperty>(property));
        }
        else { (void)elem; (void)property; }
    }
#undef HE_NATIVE_WIDGET_ELEM
    void onPreConstruct() override
    { if constexpr (kWidget) { Scope s(m_ctx); m_obj.onPreConstruct(); } }
    void onClipFinished(const std::string& clip) override
    { if constexpr (kWidget) { Scope s(m_ctx); m_obj.onClipFinished(clip); } else (void)clip; }
    void onDismissed() override
    { if constexpr (kWidget) { Scope s(m_ctx); m_obj.onDismissed(); } }

    // ── Levels ──
    void onLevelLoaded() override
    { if constexpr (kLevel) { Scope s(m_ctx); m_obj.onLevelLoaded(); } }
    void onLevelUnloaded() override
    { if constexpr (kLevel) { Scope s(m_ctx); m_obj.onLevelUnloaded(); } }

    // ── Input: the host sends Input.<Action>.<Kind> by name (PlayerHost) ──
    // The elem is the Player the input came from (PlayerHost::fireInputEvent).
    void fireEvent(const std::string& name, int elem, const HorizonCode::Value& arg) override
    {
        static constexpr std::string_view kPrefix = "Input.";
        if (name.rfind(kPrefix, 0) != 0) return;
        const auto dot = name.rfind('.');
        if (dot == std::string::npos || dot < kPrefix.size()) return;
        const std::string action = name.substr(kPrefix.size(), dot - kPrefix.size());
        const std::string_view kind = std::string_view(name).substr(dot + 1);
        Scope s(m_ctx);
        const ::Engine::Player player(static_cast<uint32_t>(elem));
        if (kind == "Pressed")       m_obj.onInputPressed(player, action);
        else if (kind == "Released") m_obj.onInputReleased(player, action);
        else if (kind == "Axis")     m_obj.onInputAxis(player, action, arg.f);
        else if (kind == "Axis2D")   m_obj.onInputAxis2D(player, action, arg.v2);
    }

    // Scripting.HorizonCode's watch with this object as the subscriber.
    void onVariableChanged(int source, const std::string& variable,
                           const HorizonCode::Value& oldValue, const HorizonCode::Value& newValue) override
    {
        Scope s(m_ctx);
        m_obj.onVariableChanged(::Engine::Entity(static_cast<uint32_t>(source)), variable,
                                Core::Value(oldValue), Core::Value(newValue));
    }
    // Net.Replication's notify (OnRep_<Var>) and a function called by name (a
    // remote call, Call Function) both arrive as callFunction.
    bool callFunction(const std::string& name, bool requirePublic, const std::vector<HorizonCode::Value>& args,
                      std::vector<HorizonCode::Value>* results) override
    {
        (void)requirePublic; (void)results;
        if constexpr (kEntity)
        {
            Scope s(m_ctx);
            static constexpr std::string_view kRep = "OnRep_";
            if (name.rfind(kRep, 0) == 0)
            {
                m_obj.onRep(name.substr(kRep.size()), args.empty() ? Core::Value() : Core::Value(args[0]));
                return true;
            }
            std::vector<Core::Value> values;
            values.reserve(args.size());
            for (const HorizonCode::Value& v : args) values.emplace_back(v);
            return m_obj.onRemoteCall(name, values);
        }
        else
        {
            (void)name; (void)args;
            return false;
        }
    }
    void* nativeObject() override { return static_cast<Scripting::Object*>(&m_obj); }

    T&       object()       { return m_obj; }
    const T& object() const { return m_obj; }

private:
    const char* m_key;
    T           m_obj;
};

// The game library's own list of native classes, defined by
// HE_IMPLEMENT_NATIVE_CLASSES in that library. Hidden, so two libraries never
// share one list.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("hidden")))
#endif
std::vector<HorizonCode::CompiledClassEntry>& nativeClassRows();

struct NativeClassRegistrar
{
    NativeClassRegistrar(const char* key, HorizonCode::CompiledInstance* (*create)(),
                         void (*destroy)(HorizonCode::CompiledInstance*))
    {
        nativeClassRows().push_back({ key, create, destroy });
    }
};

} // namespace Engine::detail

#define HE_ENGINE_CLASS(Class, AssetKey)                                                   \
    static ::Engine::detail::NativeClassRegistrar s_heNativeClass_##Class(                 \
        AssetKey,                                                                          \
        []() -> ::HorizonCode::CompiledInstance* {                                         \
            return new ::Engine::detail::NativeInstance<Class>(AssetKey);                  \
        },                                                                                 \
        [](::HorizonCode::CompiledInstance* p) { delete p; });

// The same class under a second key (the generated file registers a GameInstance
// class also as "__game_instance__", the key the hosts ask for). `Tag` keeps the
// registrar's name unique.
#define HE_ENGINE_CLASS_AS(Class, Tag, Key)                                                \
    static ::Engine::detail::NativeClassRegistrar s_heNativeClass_##Tag##Class(            \
        Key,                                                                               \
        []() -> ::HorizonCode::CompiledInstance* {                                         \
            return new ::Engine::detail::NativeInstance<Class>(Key);                       \
        },                                                                                 \
        [](::HorizonCode::CompiledInstance* p) { delete p; });

#define HE_IMPLEMENT_NATIVE_CLASSES()                                                      \
    std::vector<::HorizonCode::CompiledClassEntry>& ::Engine::detail::nativeClassRows()    \
    {                                                                                      \
        static std::vector<::HorizonCode::CompiledClassEntry> rows;                        \
        return rows;                                                                       \
    }                                                                                      \
    extern "C" HE_GAME_API const ::HorizonCode::CompiledClassEntry*                         \
    HE_NativeClasses(int* count, int* abi)                                                 \
    {                                                                                      \
        auto& rows = ::Engine::detail::nativeClassRows();                                  \
        if (count) *count = static_cast<int>(rows.size());                                 \
        if (abi) *abi = ::HorizonCode::kNativeClassAbi;                                    \
        return rows.data();                                                                \
    }
