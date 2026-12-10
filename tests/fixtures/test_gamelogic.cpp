// A game library as a game builds one (Engine/Class.h): native classes deriving
// from the engine's classes, linked against the engine, calling Engine::
// directly. test_gamelogic_loader.cpp loads it through GameLogicLoader.
#include <Engine/Engine.h>
#include <Engine/Class.h>

namespace {

// One call into each area the removed C ABI served (save, entity, physics,
// input, content, anti-cheat, net, HorizonCode): the library only loads if
// every one resolves against the engine library, which is the point.
class TestGame final : public Engine::Scripting::GameInstance
{
public:
    void onBeginPlay() override
    {
        (void)Engine::Storage::SaveGame::exists("slot");
        (void)Engine::World::Entity::findByName("Marker");
        (void)Engine::Physics::Query::raycast(Engine::Vec3(0.0f), Engine::Vec3(0.0f, -1.0f, 0.0f));
        (void)Engine::Gameplay::Movement::isGrounded(Engine::Entity());
        (void)Engine::Input::Keyboard::isDown(Engine::Input::Key::Space);
        (void)Engine::Content::Assets::type("Content/Missing.hasset");
        (void)Engine::Net::AntiCheat::isEnabled();
        (void)Engine::Net::Rpc::sender();
        (void)Engine::Scripting::HorizonCode::variable(Engine::Scripting::gameInstance(), "Score");
    }
};

// Net.Replication's notify and a function called by name reach a native class
// through EntityObject::onRep / onRemoteCall. "LastRep" answers whether the
// last notify carried the number 3, so the test can see what arrived.
class Mover final : public Engine::World::EntityObject
{
public:
    void onRep(const std::string& variable, const Engine::Core::Value& oldValue) override
    {
        m_lastRep = variable == "Health" && oldValue.number() == 3.0f;
    }
    bool onRemoteCall(const std::string& function, const std::vector<Engine::Core::Value>& args) override
    {
        if (function == "LastRep") return m_lastRep;
        return function == "Open" && args.size() == 1 && args[0].string() == "north";
    }

private:
    bool m_lastRep = false;
};

} // namespace

HE_ENGINE_CLASS_AS(TestGame, GameInstance, "__game_instance__")
HE_ENGINE_CLASS(Mover, "Mover.hasset")
HE_IMPLEMENT_NATIVE_CLASSES()
