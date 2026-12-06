#pragma once
// Engine::Net::AntiCheat (docs/engine-api-inventory/Net.md "AntiCheat"): the game's
// side of the host's anti-cheat (docs/anti-cheat-plan.md §4.3). Declare what a
// move may be, report what the engine cannot see, and answer the report the
// engine made: it arrives as onCheatDetected(report) (Object::onCheatDetected, the
// On Cheat Detected node, onCheatDetected in Lua/Python), and the AntiCheatReport
// says the rest.
//
// Host-side by nature: on a client, and in a session with anti-cheat off, the
// writers do nothing and the readers answer 0 / empty. A kick is Net::Session::kick
// (one kick, owner answer 62); with anti-cheat on it takes this path, and its
// reason code reaches the report's reason().
#include <Engine/EngineTypes.h>
#include <Engine/Gameplay/Player.h>
#include <Engine/World/Entity.h>
#include <cstdint>
#include <string>

namespace Engine {

namespace Net::AntiCheat {

// How serious a report is. Mirrors HE::AntiCheat::Level.
HE_ENGINE_ENUM(AntiCheatLevel, "Net.AntiCheat", Info, Suspect, Confirmed, Hard)

// What the host does about a report, as bits (the project's policy uses the same
// numbers). Log is always kept, so 0 means "log only".
enum class AntiCheatResponse : int { Log = 1, Event = 2, Telemetry = 4, Flag = 8, Kick = 16, Ban = 32 };
inline const ::Engine::detail::EnumDesc& enumDesc(AntiCheatResponse)
{
    static const ::Engine::detail::EnumDesc d = []
    {
        ::Engine::detail::EnumDesc e("AntiCheatResponse", "Net.AntiCheat", "Log, Event, Telemetry, Flag, Kick, Ban");
        e.flags = true;
        return e;
    }();
    return d;
}
constexpr AntiCheatResponse operator|(AntiCheatResponse a, AntiCheatResponse b)
{ return static_cast<AntiCheatResponse>(static_cast<int>(a) | static_cast<int>(b)); }

} // namespace Net::AntiCheat

// One report, as onCheatDetected hands it over. It answers while the host keeps
// it; respond() only works inside onCheatDetected (the host executes the answer at
// the frame's end). 0 = none.
class AntiCheatReport
{
public:
    constexpr AntiCheatReport() = default;
    constexpr AntiCheatReport(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }

    Net::AntiCheat::AntiCheatLevel level() const;
    std::string      rule() const;
    ::Engine::Player player() const;
    ::Engine::Entity entity() const;
    float            score() const;
    std::string      detail() const;
    int              reason() const;
    void             respond(Net::AntiCheat::AntiCheatResponse responses) const;

private:
    uint32_t m_id = 0;
};

namespace Net::AntiCheat {

// A one-shot allowance: the next move of `entity` may be up to `maxDistance` long
// (a teleport, a launch pad) without counting as a speed violation.
void expectDisplacement(const ::Engine::Entity& entity, float maxDistance);
// Something the engine cannot see. `weight` adds to the player's score, which
// decays and is what the levels' thresholds read.
void report(::Engine::Player player, const std::string& rule, float weight, const std::string& detail = "");
// The name the player is known by in logs, telemetry and bans.
void setPlayerLabel(::Engine::Player player, const std::string& label);
float playerScore(::Engine::Player player);
// True only on a host with anti-cheat on.
bool isEnabled();

namespace AntiCheatReport {
AntiCheatLevel   level(::Engine::AntiCheatReport report);
// The rule that fired (the game's own string, or the engine's).
std::string      rule(::Engine::AntiCheatReport report);
// Whom it concerns; invalid on a client (a notice about this player).
::Engine::Player player(::Engine::AntiCheatReport report);
// The entity the flagged player drives; invalid when the report names none.
::Engine::Entity entity(::Engine::AntiCheatReport report);
float            score(::Engine::AntiCheatReport report);
std::string      detail(::Engine::AntiCheatReport report);
// The kick's reason code (Session::kick's), 0 for the host's own policy.
int              reason(::Engine::AntiCheatReport report);
// Replace what the policy would do for this report (inside onCheatDetected only).
void             respond(::Engine::AntiCheatReport report, AntiCheatResponse responses);
} // namespace AntiCheatReport

} // namespace Net::AntiCheat

} // namespace Engine
