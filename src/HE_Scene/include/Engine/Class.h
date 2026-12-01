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
#include <Engine/Scripting/Object.h>
#include <Engine/World/EntityObject.h>
#include <HorizonEngine/HorizonEngineApi.h>   // HE::api::Scope: opens the caller's context
#include <HorizonCode/HorizonCodeCompiled.h>
#include <IGameLogic.h>                       // HE_GAME_API
#include <type_traits>
#include <vector>

namespace Engine::detail {

inline Physics::Contact contactOf(const HorizonCode::Value& v)
{
    Physics::Contact c;
    if (v.items.size() >= 3)
    {
        c.point            = v.items[0].v3;
        c.normal           = v.items[1].v3;
        c.relativeVelocity = v.items[2].v3;
    }
    return c;
}

template <typename T>
class NativeInstance final : public HorizonCode::CompiledInstance
{
    static_assert(std::is_base_of_v<Scripting::Object, T>,
                  "a native class derives from an Engine class (Engine::Scripting::Object or below)");
    static constexpr bool kEntity = std::is_base_of_v<World::EntityObject, T>;
    static constexpr bool kGameInstance = std::is_base_of_v<Scripting::GameInstance, T>;

public:
    explicit NativeInstance(const char* key) : m_key(key) {}
    const char* classKey() const override { return m_key; }
    const char* baseClassKey() const override { return T::kEngineBase; }

    void onConstruct() override          { HE::api::Scope s(m_ctx); m_obj.onConstruct(); }
    void onDestruct() override           { HE::api::Scope s(m_ctx); m_obj.onDestruct(); }
    void onBeginPlay() override          { HE::api::Scope s(m_ctx); m_obj.onBeginPlay(); }
    void onTick(float dt) override       { HE::api::Scope s(m_ctx); m_obj.onTick(dt); }
    void onInit() override
    {
        if constexpr (kGameInstance) { HE::api::Scope s(m_ctx); m_obj.onInit(); }
    }
    void onShutdown() override
    {
        if constexpr (kGameInstance) { HE::api::Scope s(m_ctx); m_obj.onShutdown(); }
    }
    void onCollisionEnter(int other, const HorizonCode::Value& contact) override
    {
        if constexpr (kEntity)
        {
            HE::api::Scope s(m_ctx);
            m_obj.onCollisionEnter(::Engine::Entity(static_cast<uint32_t>(other)), contactOf(contact));
        }
        else { (void)other; (void)contact; }
    }
    void onCollisionExit(int other) override
    {
        if constexpr (kEntity)
        {
            HE::api::Scope s(m_ctx);
            m_obj.onCollisionExit(::Engine::Entity(static_cast<uint32_t>(other)));
        }
        else (void)other;
    }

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
