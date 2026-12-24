#pragma once
// Engine::Net::Session (docs/engine-api-inventory/Net.md "Session"): hosting,
// joining and leaving a multiplayer session, and who is in it. Offline (no
// session, or one that is idle) a game is its own host: isAuthority() is true,
// isClient() false, there is one player and it is localPlayer().
//
// Players are ::Engine::Player, the Gameplay handle: the local player is the
// engine's Player object, a remote one is a Player too (isLocal() false). The
// session's events (onPlayerJoined …) are Scripting::Object's.
#include <Engine/EngineTypes.h>
#include <Engine/Gameplay/Player.h>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

// One session the LAN browser heard (refreshLan()). It is a row of the current
// list: valid until onLanSessionsChanged says the list changed.
class LanSession
{
public:
    constexpr LanSession() = default;
    constexpr LanSession(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }

    std::string name() const;
    int         players() const;

private:
    uint32_t m_id = 0;
};

namespace Net::Session {

// Mirrors NetGameSession::Status. Joined = the whole world has arrived.
HE_ENGINE_ENUM(SessionStatus, "Net.Session", Idle, Hosting, Connecting, Joined, Failed)
// Why this client left (onDisconnected). A kick arrives as onCheatDetected first.
HE_ENGINE_ENUM(DisconnectReason, "Net.Session", Leave, Timeout, Kicked, Rejected, VersionMismatch, WrongProject)

// Open a session on `port` (0 = the project's default, which may let the OS
// choose); `displayName` is what the others see. Hosting again ends the running one.
// `joinCode` is a code the players keep, so that they enter it once: at least 20
// of the characters 0-9 and A-Z without I, L, O, U, and not the same few again
// and again, or it is refused (false, lastError()). Best one that joinCode() gave
// once. Empty: a new one each time.
bool host(int port, const std::string& displayName, const std::string& joinCode = {});
// false: the next host() and join calls go direct although the project has a relay
// server, so the session is announced on the local network and has an address.
// true (the start value): over the relay. No effect in a project without one.
void setUseRelay(bool use);
// Join by address; `code` is the host's join code (a secret). Port 1..65535.
// true = the attempt has started. It ends in Joined, or in Failed with lastError().
bool joinDirect(const std::string& address, int port, const std::string& code, const std::string& displayName);
// Join the index'th session of the LAN list (lanSessions()).
bool joinLan(int index, const std::string& code, const std::string& displayName);
void leave();
SessionStatus status();
// Why hosting or joining failed. While hosting over a relay: why nobody can join
// right now (the relay does not answer, or has not taken the session yet).
std::string lastError();
// The host's session id; empty on a client.
std::string sessionId();
// The code a joiner needs. Empty on a client, on purpose: it is the host's secret.
std::string joinCode();

// Start (or restart) the LAN browser. The list fills in the background;
// onLanSessionsChanged fires whenever it gained, lost or updated an entry.
void refreshLan();
std::vector<::Engine::LanSession> lanSessions();
// The same list by index, for HorizonCode's loop nodes.
int lanSessionCount();
std::string lanSessionName(int index);
int lanSessionPlayers(int index);

bool isAuthority();
bool isClient();
// This machine's player (Gameplay::Player::localPlayer(0) when the engine made one).
::Engine::Player localPlayer();
// Players in the session (a client sees 1).
int playerCount();
// The index'th; invalid past the end.
::Engine::Player playerAt(int index);
std::string playerName(::Engine::Player player);
// Round trip in ms; 0 = no sample yet, or yourself.
float ping(::Engine::Player player);
// Host only (silent no-op otherwise). `reasonCode` is the game's own number;
// with anti-cheat on it reaches the anti-cheat report's reason.
void kick(::Engine::Player player, int reasonCode = 0);

namespace LanSession {
std::string name(::Engine::LanSession session);
int         players(::Engine::LanSession session);
} // namespace LanSession

} // namespace Net::Session

} // namespace Engine
