#pragma once
// Engine::Gameplay::Player: a player (Gameplay.md "Player", owner answer 32). The
// engine creates one per local player at the start of play: an instance of the
// project's Player class when it has one, a bare engine Player when not. It owns
// the input slot and possession; its input events arrive whether or not it drives
// a character, and a possessed character hears them too.
//
// Two handles travel through the API: ::Engine::Player (a player) and
// ::Engine::PlayerCharacter (the character a player possesses). Both are the raw
// reference of the object behind them (a HorizonCode instance, the same number a
// graph's Ref pin carries); 0 is none. Gameplay::Player's statics are the
// Gameplay.Player functions; a project class derives from Gameplay::Player.
#include <Engine/Scripting/Object.h>
#include <Engine/World/Entity.h>
#include <cstdint>
#include <string>

namespace Engine {

class PlayerCharacter;

class Player
{
public:
    constexpr Player() = default;
    constexpr Player(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    // Gameplay::Player's functions on the handle (Gameplay.md "Handles").
    void possess(const PlayerCharacter& character) const;
    void unpossess() const;
    PlayerCharacter possessed() const;
    bool isLocal() const;
    int index() const;

    // Net::Session's roster functions on the handle (Net.md "Handles").
    std::string name() const;
    float ping() const;
    void kick(int reasonCode = 0) const;

    // Net::AntiCheat's functions on the handle (Net.md "Handles").
    void report(const std::string& rule, float weight, const std::string& detail = "") const;
    void setLabel(const std::string& label) const;
    float score() const;

private:
    uint32_t m_id = 0;
};

class PlayerCharacter
{
public:
    constexpr PlayerCharacter() = default;
    constexpr PlayerCharacter(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    // The entity the character is on (invalid for none).
    ::Engine::Entity entity() const;
    // The player driving it; invalid when nobody possesses it.
    Player controllerOf() const;

private:
    uint32_t m_id = 0;
};

} // namespace Engine

namespace Engine::Gameplay {

class Player : public Scripting::Object
{
public:
    // The engine's class name in HorizonCode and on disk (an asset saved as
    // "PlayerController" before the rename loads as this, ContentManager).
    static constexpr const char* kEngineBase = "Player";

    // ── Gameplay.Player's functions ──────────────────────────────────────────
    // `player`'s input drives `character` and the camera rig follows it; the
    // character is taken from any other player. A none player does nothing.
    static void possess(::Engine::Player player, ::Engine::PlayerCharacter character);
    // Releases the character; it stays in the world uncontrolled.
    static void unpossess(::Engine::Player player);
    static ::Engine::PlayerCharacter possessed(::Engine::Player player);
    // Who drives `character`; invalid when nobody does.
    static ::Engine::Player controllerOf(::Engine::PlayerCharacter character);
    // Local player `index` (0 = player 1); invalid when out of range. With two or
    // more, player N listens only to the pad whose light shows N+1; player 1 also
    // has keyboard and mouse.
    static ::Engine::Player localPlayer(int index);
    // How many local players this session has (1 for single player).
    static int localCount();
    // What local player 1 drives; invalid when nothing.
    static ::Engine::PlayerCharacter localCharacter();
    // True for a player on this machine.
    static bool isLocal(::Engine::Player player);
    // Its local index (the argument of localPlayer()); -1 when not local.
    static int index(::Engine::Player player);

    // ── On this object (valid inside its events) ─────────────────────────────
    ::Engine::Player self() const;
    // Take over `character`; the previous one is released.
    void possess(::Engine::PlayerCharacter character);
    void unpossess();
    ::Engine::PlayerCharacter possessed() const;

    // ── Events ───────────────────────────────────────────────────────────────
    // This player took `character` over (possess, from anywhere).
    virtual void onPossessed(::Engine::PlayerCharacter character) { (void)character; }
    // The character it drove was destroyed (death, despawn); the player is no
    // longer possessing it. Where a project class respawns.
    virtual void onCharacterDestroyed(::Engine::PlayerCharacter character) { (void)character; }
};

} // namespace Engine::Gameplay
