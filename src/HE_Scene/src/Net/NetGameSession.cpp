#include "HorizonScene/Net/NetGameSession.h"

#include "HorizonScene/Components/NetworkComponent.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/Net/NetMessages.h"

#include <Diagnostics/Log.h>
#include <Net/RelayFanout.h>
#include <Net/RelayTransport.h>
#include <Net/SecureTransport.h>
#include <Net/UdpTransport.h>
#include <Project/ProjectSettings.h>

#include <algorithm>
#include <chrono>
#include <utility>

using namespace HE::Net;
using namespace HE::Net::Game;

namespace
{
	// A display name is a name. Longer than this did not come from our own
	// dialog, and the roster must not be made to hold a novel per player.
	constexpr std::size_t kMaxNameLength      = 64;
	constexpr std::size_t kMaxProjectIdLength = 128;

	// The Multiplayer page's replication half, as GameReplication spells it.
	// The quantisation bit counts and the snapshot budget are NOT here on
	// purpose: they are wire-format decisions both ends have to agree on
	// byte-for-byte, and a project that could nudge them would make two builds
	// of the same game incompatible in a way nothing would report.
	GameReplication::Config defaultReplicationConfig(const HE::ProjectMultiplayerSettings& mp)
	{
		GameReplication::Config c;
		c.tickHz                = mp.tickHz;
		c.worldExtent           = mp.worldExtent;
		c.interpolationDelaySec = mp.interpolationDelaySec;
		c.reconcileSnapDistance = mp.reconcileSnapDistance;
		c.reconcileSmoothing    = mp.reconcileSmoothing;
		c.maxPendingInputs      = static_cast<std::size_t>(mp.maxPendingInputs);
		return c;
	}

	// Seconds from the page into the transport's milliseconds, floored at one
	// so a hand-edited 0 cannot mean "time out immediately".
	UdpTransport::Config udpConfigFor(float timeoutSec)
	{
		UdpTransport::Config cfg;
		const double ms = static_cast<double>(timeoutSec) * 1000.0;
		cfg.timeoutMs = static_cast<std::uint32_t>(ms < 1.0 ? 1.0 : (ms > 4.0e9 ? 4.0e9 : ms));
		return cfg;
	}

	// How long a join through a relay may wait for its link to the host. Longer
	// than the 15 s the relay gives the host to accept, whose refusal says more.
	constexpr float kRelayJoinTimeoutSec = 20.0f;

	const char* reasonName(NetGameSession::RejectReason r)
	{
		switch (r)
		{
			case NetGameSession::RejectReason::VersionMismatch: return "protocol version";
			case NetGameSession::RejectReason::WrongProject:    return "different project";
			case NetGameSession::RejectReason::SessionFull:     return "session full";
			case NetGameSession::RejectReason::Banned:          return "banned label";
			case NetGameSession::RejectReason::Malformed:       return "malformed hello";
			default:                                            return "none";
		}
	}

	// Which OnDisconnected number a refusal turns into (plan §7.4). Version and
	// project get their own so the client can say WHAT to fix; everything else
	// is the generic "rejected".
	NetGameSession::DisconnectReason disconnectFor(NetGameSession::RejectReason r)
	{
		switch (r)
		{
			case NetGameSession::RejectReason::VersionMismatch:
				return NetGameSession::DisconnectReason::VersionMismatch;
			case NetGameSession::RejectReason::WrongProject:
				return NetGameSession::DisconnectReason::WrongProject;
			default:
				return NetGameSession::DisconnectReason::Rejected;
		}
	}
}

NetGameSession::NetGameSession()  = default;
NetGameSession::~NetGameSession() { leave(); }

// ── The project's numbers, turned into options ────────────────────────────────
// One place where the Multiplayer page meets the session, so a knob that is
// read here is read by everyone and a knob that is not is visibly not. The
// three that are NOT: discoverDirectory and portMapping (the directory is
// wired in step 5c) and rpcPerSecond (RPC is step 7). They are stored and
// saved; the settings page says on the row that nothing reads them yet.

NetGameSession::HostOptions NetGameSession::defaultHostOptions() const
{
	const HE::ProjectMultiplayerSettings& mp = m_projectDefaults;
	HostOptions o;
	// A 0 here is kept and means "let the OS pick" — see the field's comment in
	// ProjectSettings.h. clamp() guarantees the rest is in range.
	o.port        = static_cast<std::uint16_t>(mp.defaultPort & 0xFFFF);
	o.maxPlayers  = static_cast<std::uint32_t>(mp.maxPlayers);
	o.announceLan = mp.discoverLan;
	o.timeoutSec  = mp.timeoutSec;
	o.replication = defaultReplicationConfig(mp);
	o.relayAddress = mp.relayAddress;
	// The project's switch; hostOn reads `enabled`, so off stays off.
	o.antiCheat   = &m_projectAntiCheat;
	return o;
}

NetGameSession::JoinOptions NetGameSession::defaultJoinOptions() const
{
	JoinOptions o;
	o.timeoutSec  = m_projectDefaults.timeoutSec;
	o.replication = defaultReplicationConfig(m_projectDefaults);
	o.relayAddress = m_projectDefaults.relayAddress;
	return o;
}

NetGameSession::LinkStats NetGameSession::linkStats() const
{
	LinkStats out;
	if (!m_udp) return out;   // injected transport: nothing to measure, and 0 says so
	const UdpTransport::Stats s = m_udp->stats();
	out.pingMs      = s.srttMs > 0.0f ? s.srttMs : 0.0f;
	out.lossPercent = s.lossPercentWindow > 0.0f ? s.lossPercentWindow : 0.0f;
	return out;
}

// ── Lifecycle ────────────────────────────────────────────────────────────────

bool NetGameSession::host(const HostOptions& options)
{
	leave();

	// Machine-generated unless the host brings one of the same strength: an
	// observer who captured the handshake could brute-force a weak passphrase
	// offline.
	if (!options.joinCode.empty() && !SecureTransport::isUsableJoinSecret(options.joinCode))
	{
		m_error  = "The join code is too easy to guess: it needs at least " +
		           std::to_string(SecureTransport::kMinJoinSecret) +
		           " characters, only digits and capital letters, without I, L, O and U, "
		           "and not the same few again and again.";
		m_status = Status::Failed;
		HE_LOG_ERROR(Replication, "%s", m_error.c_str());
		return false;
	}
	m_joinCode = options.joinCode.empty() ? SecureTransport::generateJoinSecret() : options.joinCode;

	// ── Through a relay server ──
	// Checked first and returning on its own, so the direct path below is the
	// code it was before the relay existed.
	if (const std::string relayText = m_useRelay ? effectiveRelayAddress(options.relayAddress)
	                                             : std::string(); !relayText.empty())
	{
		RelayAddress relay;
		std::string  why;
		if (!parseRelayAddress(relayText, relay, &why))
		{
			m_error  = "The relay address \"" + relayText + "\" cannot be used (" + why + ").";
			m_status = Status::Failed;
			HE_LOG_ERROR(Replication, "%s", m_error.c_str());
			return false;
		}
		// The session's name on the relay comes from the join code, so a
		// joiner who has the code has everything it needs to find us.
		auto link = RelayTransport::host(relay, RelayTransport::sessionIdForJoinCode(m_joinCode));
		if (!link)
		{
			m_error  = "Could not reach the relay server at " + relayText + ".";
			m_status = Status::Failed;
			HE_LOG_ERROR(Replication, "%s", m_error.c_str());
			return false;
		}
		RelayTransport* const relayLink = link.get();   // for the fan-out below
		SecureTransport::Config sec;
		sec.joinSecret        = m_joinCode;
		sec.role              = NetRole::Host;
		sec.requireEncryption = true;   // replayWindow stays 0: one TCP stream, nothing reorders
		auto secure = SecureTransport::wrap(std::move(link), sec);
		if (!secure)
		{
			m_error  = "No crypto backend available — a session cannot be secured.";
			m_status = Status::Failed;
			HE_LOG_ERROR(Replication, "%s", m_error.c_str());
			return false;
		}
		// Messages for every client go to the relay once, which makes the
		// copies (property deltas, despawns); per-client snapshots stay per link.
		RelayFanout::Config fan;
		fan.role = NetRole::Host;
		if (!hostOn(RelayFanout::wrap(std::move(secure), relayLink, fan), options)) return false;
		m_viaRelay  = true;
		m_relayLink = relayLink;
		noteRelayState();
		// No port of our own and no LAN announcement: an address nobody listens
		// on would only send people into a wall. The join code is the invitation.
		HE_LOG_INFO(Replication, "Hosting through the relay server at %s:%u",
		            relay.host.c_str(), static_cast<unsigned>(relay.port));
		return true;
	}

	auto listener = UdpTransport::listen(options.port, udpConfigFor(options.timeoutSec));
	if (!listener)
	{
		m_error  = "Could not open a UDP port for the session.";
		m_status = Status::Failed;
		HE_LOG_ERROR(Replication, "%s", m_error.c_str());
		return false;
	}
	// Read before the transport disappears into the chain below: it is what the
	// announcement has to carry, and with port 0 it is the only way to learn
	// which port the OS actually gave us.
	const std::uint16_t boundPort = listener->boundPort();
	// Kept for pingMs alone: once wrapped, the chain is an ITransport and the
	// round-trip estimate lives one layer below that. Non-owning — the crypto
	// layer owns it from the next line on.
	UdpTransport* const udp = listener.get();

	SecureTransport::Config sec;
	sec.joinSecret        = m_joinCode;
	sec.role              = NetRole::Host;
	sec.requireEncryption = true;
	// Reorder over UDP is weather, not corruption — the one difference from the
	// collaboration stack, which runs this at 0 over TCP.
	sec.replayWindow      = SecureTransport::kReplayWindowFrames;

	auto secure = SecureTransport::wrap(std::move(listener), sec);
	if (!secure)
	{
		m_error  = "No crypto backend available — a session cannot be secured.";
		m_status = Status::Failed;
		HE_LOG_ERROR(Replication, "%s", m_error.c_str());
		return false;
	}

	if (!hostOn(std::move(secure), options)) return false;
	m_boundPort = boundPort;   // after hostOn: it resets the session's state
	m_udp       = udp;

	if (options.announceLan)
	{
		LanBeacon::Announcement a;
		a.protocol     = kGameProtocolVersion;
		a.instance     = m_instanceId;
		a.sessionId    = m_sessionId;
		a.port         = boundPort;
		a.hostName     = options.displayName;
		a.projectLabel = options.projectLabel;
		a.projectKey   = options.projectId;
		a.participants = static_cast<std::uint8_t>(std::min<std::size_t>(m_roster.size(), 255));
		// The whole point of the field: an editor browsing for collaborators
		// must not be offered this, and a lobby browsing for games must be.
		a.kind         = LanBeacon::Announcement::Kind::Game;
		// Not fatal. On macOS this is usually a missing Local Network
		// permission; the session runs, it just cannot be found this way.
		if (!m_announcer.start(a))
			HE_LOG_WARN(Replication, "%s",
			               "The session is up but cannot announce itself on the local network.");
	}
	return true;
}

bool NetGameSession::joinDirect(const std::string& address, std::uint16_t port,
                                const JoinOptions& options)
{
	leave();

	// ── Through a relay server ── (see host())
	if (const std::string relayText = m_useRelay ? effectiveRelayAddress(options.relayAddress)
	                                             : std::string(); !relayText.empty())
	{
		RelayAddress relay;
		std::string  why;
		if (!parseRelayAddress(relayText, relay, &why))
		{
			m_error  = "The relay address \"" + relayText + "\" cannot be used (" + why + ").";
			m_status = Status::Failed;
			HE_LOG_ERROR(Replication, "%s", m_error.c_str());
			return false;
		}
		if (options.joinCode.empty())
		{
			m_error  = "A join code is required: it is how the relay finds the session.";
			m_status = Status::Failed;
			HE_LOG_ERROR(Replication, "%s", m_error.c_str());
			return false;
		}
		auto link = RelayTransport::connect(relay, RelayTransport::sessionIdForJoinCode(options.joinCode));
		if (!link)
		{
			m_error  = "Could not reach the relay server at " + relayText + ".";
			m_status = Status::Failed;
			HE_LOG_ERROR(Replication, "%s", m_error.c_str());
			return false;
		}
		RelayTransport* const relayLink = link.get();   // see m_relayLink
		SecureTransport::Config sec;
		sec.joinSecret        = options.joinCode;
		sec.role              = NetRole::Client;
		sec.requireEncryption = true;
		auto secure = SecureTransport::wrap(std::move(link), sec);
		if (!secure)
		{
			m_error  = "No crypto backend available — a session cannot be secured.";
			m_status = Status::Failed;
			HE_LOG_ERROR(Replication, "%s", m_error.c_str());
			return false;
		}
		SecureTransport* const secureLink = secure.get();   // see m_secureLink
		RelayFanout::Config fan;
		fan.role = NetRole::Client;
		if (!joinOn(RelayFanout::wrap(std::move(secure), relayLink, fan), options)) return false;
		m_viaRelay   = true;
		m_relayLink  = relayLink;
		m_secureLink = secureLink;
		// Said, because a typed address that is silently not dialled looks
		// like a bug to whoever typed it.
		HE_LOG_INFO(Replication, "Joining through the relay server at %s:%u (the address "
		                         "%s:%u is not dialled; the join code finds the host)",
		            relay.host.c_str(), static_cast<unsigned>(relay.port),
		            address.c_str(), static_cast<unsigned>(port));
		return true;
	}

	auto link = UdpTransport::connect(address, port, udpConfigFor(options.timeoutSec));
	if (!link)
	{
		m_error  = "Could not reach " + address + ":" + std::to_string(port) + ".";
		m_status = Status::Failed;
		HE_LOG_ERROR(Replication, "%s", m_error.c_str());
		return false;
	}
	UdpTransport* const udp = link.get();   // see host(): for pingMs alone

	SecureTransport::Config sec;
	sec.joinSecret        = options.joinCode;
	sec.role              = NetRole::Client;
	sec.requireEncryption = true;
	sec.replayWindow      = SecureTransport::kReplayWindowFrames;

	auto secure = SecureTransport::wrap(std::move(link), sec);
	if (!secure)
	{
		m_error  = "No crypto backend available — a session cannot be secured.";
		m_status = Status::Failed;
		HE_LOG_ERROR(Replication, "%s", m_error.c_str());
		return false;
	}

	SecureTransport* const secureLink = secure.get();   // see m_secureLink
	if (!joinOn(std::move(secure), options)) return false;
	m_udp        = udp;   // after joinOn: it resets the session's state
	m_secureLink = secureLink;
	return true;
}

bool NetGameSession::refuseClientSpawn(const std::string& classPath)
{
	if (!isActive() || !isClient()) return false;

	if (std::find(m_refusedSpawnClasses.begin(), m_refusedSpawnClasses.end(), classPath) ==
	    m_refusedSpawnClasses.end())
	{
		m_refusedSpawnClasses.push_back(classPath);
		HE_LOG_INFO(Replication,
		            "Create Object of '%s' does nothing here: only the host makes replicated "
		            "objects, and it sends you the one it made. Guard the spawn with "
		            "Is Authority to say so in the graph.",
		            classPath.c_str());
	}
	return true;
}

void NetGameSession::setSpawnFunction(SpawnReplicator::SpawnFn fn)
{
	m_spawnFn = std::move(fn);
	// Also to the live one, so binding mid-session is not a silent no-op.
	if (m_spawns) m_spawns->setSpawnFunction(m_spawnFn);
}

void NetGameSession::setDespawnFunction(SpawnReplicator::DespawnFn fn)
{
	m_despawnFn = std::move(fn);
	if (m_spawns) m_spawns->setDespawnFunction(m_despawnFn);
}

void NetGameSession::setVariableSource(HorizonCode::Runtime* runtime,
                                       PropertyReplicator::InstanceOfFn instanceOf)
{
	m_varRuntime    = runtime;
	m_varInstanceOf = std::move(instanceOf);
	if (m_properties) m_properties->setRuntime(m_varRuntime, m_varInstanceOf);
	if (m_rpc)        m_rpc->setRuntime(m_varRuntime, m_varInstanceOf);
	installRpcHook();
}

void NetGameSession::installRpcHook()
{
	if (!m_varRuntime) return;
	// The instance says which ENTITY it sits on; Runtime::ownedEntity is that
	// answer for both backends, so nothing here needs the EntityHost.
	m_varRuntime->setRpcRoute([this](HorizonCode::InstanceId self, const std::string& fn,
	                                 const std::vector<HorizonCode::Value>& args,
	                                 std::uint8_t runOn, bool anyClient) -> bool
	{
		if (!m_rpc || !m_varRuntime) return false;
		const auto owned = m_varRuntime->ownedEntity(self);
		// Not on an entity — the Game Instance, a widget, a level script. There
		// is nothing for the other machine to address, so it runs here, which
		// is what it did before Run On existed.
		if (owned == 0) return false;
		return m_rpc->route(static_cast<Entity>(owned), fn, args, runOn, anyClient);
	});
}

void NetGameSession::removeRpcHook()
{
	if (m_varRuntime) m_varRuntime->setRpcRoute(nullptr);
}

// ── Finding a session on the LAN (plan §5.3) ────────────────────────────────

bool NetGameSession::refreshLan()
{
	// Game announcements only. An editor collaboration session broadcasts on
	// the same port and the same wire format, and offering one as a game to
	// join would hand the player a refusal they cannot act on.
	m_browser.setKind(LanBeacon::Announcement::Kind::Game);
	m_browser.setSelfInstance(m_instanceId);
	if (m_browser.running()) { m_browser.stop(); }
	return m_browser.start();
}

void NetGameSession::stopLanBrowse() { m_browser.stop(); }

std::string NetGameSession::lanListSignature(const std::vector<LanBeacon::Browser::Session>& sessions)
{
	std::string sig;
	for (const auto& s : sessions)
		sig += s.sessionId + '\n' + s.hostName + '\n' + std::to_string(s.participants) + '\n';
	return sig;
}

bool NetGameSession::joinLan(std::size_t index, const JoinOptions& options)
{
	const auto& found = m_browser.sessions();
	if (index >= found.size()) return false;
	const auto& s = found[index];
	// The address comes from the PACKET's source, never its payload
	// (LanBeacon::Browser::Session), which is the same rule the host follows for
	// a joiner's identity.
	return joinDirect(s.address, s.port, options);
}

float NetGameSession::pingMs(PlayerId player) const
{
	if (!m_udp) return 0.0f;                         // injected transport: no socket to time
	const PlayerInfo* info = m_roster.find(player);
	if (!info || info->local) return 0.0f;           // ourselves: zero, and honestly so
	if (info->conn == kInvalidConnection) return 0.0f;
	const float srtt = m_udp->peerStats(info->conn).srttMs;
	return srtt > 0.0f ? srtt : 0.0f;                // <0 = no sample yet
}

bool NetGameSession::startCommon(std::unique_ptr<ITransport> transport, NetRole role,
                                 const GameReplication::Config& repCfg)
{
	if (!transport) return false;

	// Ids and owners are a session's own. What an earlier one in this process
	// (hosted or joined) left on the components would hide an entity from the
	// registry walk, or stand for another one in this session.
	if (m_world)
		for (auto [e, nc] : m_world->registry().view<NetworkComponent>().each())
		{
			nc.netId = 0;
			nc.owner = 0;
		}

	m_transport = std::move(transport);
	m_role      = role;
	m_net       = std::make_unique<NetSession>(m_transport.get(), role);

	m_replication = std::make_unique<GameReplication>(m_net.get(), role, repCfg);
	m_replication->setWorld(m_world);

	m_spawns = std::make_unique<SpawnReplicator>(m_net.get(), role, m_replication.get());
	m_spawns->setWorld(m_world);
	// Only welcomed peers hear about binds and spawns. The roster IS the answer
	// to "is this one in the session": a connection gets an entry in it at
	// exactly the moment the host accepts its Hello.
	m_spawns->setJoinedFilter([this](ConnectionId conn) {
		return m_roster.findByConnection(conn) != nullptr;
	});
	// The application's spawn services, bound once at startup and re-applied to
	// every replicator this session builds (see the setters).
	if (m_spawnFn)   m_spawns->setSpawnFunction(m_spawnFn);
	if (m_despawnFn) m_spawns->setDespawnFunction(m_despawnFn);

	// Replicated variables (plan §6). Same joined filter as the spawns, and for
	// the same reason: a peer that is through the crypto handshake but has not
	// been welcomed is not in the session, and a property table addressed to it
	// names net ids it has never been told about.
	m_properties = std::make_unique<PropertyReplicator>(m_net.get(), role, m_replication.get());
	m_properties->setWorld(m_world);
	m_properties->setJoinedFilter([this](ConnectionId conn) {
		return m_roster.findByConnection(conn) != nullptr;
	});
	if (m_varRuntime) m_properties->setRuntime(m_varRuntime, m_varInstanceOf);

	// Remote calls (plan §7). Same joined filter again: a CallAllClients must
	// not go to a peer that has not been welcomed, for the same reason a
	// property table must not.
	m_rpc = std::make_unique<RpcRouter>(m_net.get(), role, m_replication.get());
	m_rpc->setWorld(m_world);
	m_rpc->setRoster(&m_roster);
	m_rpc->setJoinedFilter([this](ConnectionId conn) {
		return m_roster.findByConnection(conn) != nullptr;
	});
	if (m_varRuntime) m_rpc->setRuntime(m_varRuntime, m_varInstanceOf);
	m_rpc->setMaxCallsPerSecond(static_cast<float>(m_projectDefaults.rpcPerSecond));
	installRpcHook();

	// The host is always present, even before anything else is: a session with
	// nobody in it is a listening socket, not a session.
	// The application's when it handed one over (setAntiCheatHost), so the rows,
	// the event sink and the frame calls all reach the host the service is on.
	if (m_externalAcHost) m_acHost = m_externalAcHost;
	else
	{
		m_ownedAcHost = std::make_unique<HE::AntiCheat::AntiCheatHost>();
		m_acHost      = m_ownedAcHost.get();
	}

	installHandlers();
	return true;
}

bool NetGameSession::hostOn(std::unique_ptr<ITransport> transport, const HostOptions& options)
{
	if (!transport) { m_error = "No transport."; m_status = Status::Failed; return false; }

	m_hostOptions = options;
	m_projectId   = options.projectId;
	m_scenePath   = options.scenePath;
	if (m_sessionId.empty())
		m_sessionId = SecureTransport::generateJoinSecret().substr(0, 8);
	// Identifies THIS run of the session on the LAN, so our own beacon coming
	// straight back off the segment is not listed as somebody else's.
	m_instanceId = std::chrono::steady_clock::now().time_since_epoch().count() ^
	               (static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)) << 16);

	if (!startCommon(std::move(transport), NetRole::Host, options.replication))
		return false;

	// Anti-cheat is per session and OFF unless the project asked for it. With no
	// service attached every reader answers its neutral default and every
	// response is a logged no-op — the behaviour that existed before the service
	// did (AntiCheatHost.h).
	if (options.antiCheat && options.antiCheat->enabled)
	{
		m_acService = std::make_unique<HE::AntiCheat::AntiCheatService>(
			HE::AntiCheat::AntiCheatHost::configFrom(*options.antiCheat));
		m_acHost->setPolicy(HE::AntiCheat::AntiCheatHost::policyFrom(*options.antiCheat));
		m_replication->setAntiCheat(m_acService.get());
		// The router scores its own refusals against the same service, so a
		// player who fakes inputs and a player who fakes calls land on one score
		// rather than two that each stay under the threshold.
		if (m_rpc) m_rpc->setAntiCheat(m_acService.get());
	}
	// Never cleared here: the editor marks its adopted host preview for the
	// whole run, and a script's Host Session must not make the author's own
	// window a place where players are kicked.
	if (options.preview) m_acHost->setPreview(true);
	m_acHost->attach(m_acService.get(), m_replication.get());

	// The host is player 1, always, and has no connection of its own.
	m_roster.clear();
	m_localPlayer = m_roster.add(kInvalidConnection, options.displayName, /*local*/ true);
	// Decides whether an OwningClient call is already home (RpcRouter::route).
	if (m_rpc) m_rpc->setLocalPlayer(m_localPlayer);

	// The registry walk (plan §5.5). THIS is what the inspector switch buys:
	// nobody calls registerEntity by hand any more.
	const int bound = m_spawns->bindSceneEntities();

	m_status = Status::Hosting;
	m_error.clear();
	push(Event::Kind::SessionStarted, m_localPlayer, 0, options.displayName);

	HE_LOG_INFO(Replication,
	            "Hosting session '%s' as '%s': %d replicated entities, anti-cheat %s%s",
	            m_sessionId.c_str(), options.displayName.c_str(), bound,
	            m_acService ? "on" : "off", options.preview ? " (preview)" : "");
	return true;
}

bool NetGameSession::joinOn(std::unique_ptr<ITransport> transport, const JoinOptions& options)
{
	if (!transport) { m_error = "No transport."; m_status = Status::Failed; return false; }

	m_joinOptions = options;
	m_projectId   = options.projectId;
	m_joinCode    = options.joinCode;

	if (!startCommon(std::move(transport), NetRole::Client, options.replication))
		return false;

	// A client has no service — it makes no reports — but it DOES get a host,
	// so a notice from the host becomes a local ticket with the same readers
	// and fires the same OnCheatDetected (AntiCheatHost.h).
	m_acHost->attach(nullptr, m_replication.get());

	m_roster.clear();
	m_localPlayer = kNoPlayer;   // the host assigns it in the Welcome
	m_disconnectExplained = false;
	m_joinWaitSec = 0.0f;

	m_status = Status::Connecting;
	m_error.clear();
	HE_LOG_INFO(Replication, "Joining a session as '%s'", options.displayName.c_str());
	return true;
}

void NetGameSession::leave()
{
	if (!m_net)
	{
		// Even an idle session resets cleanly: a Failed status must not survive
		// into the next attempt.
		m_status   = Status::Idle;
		m_role     = NetRole::None;
		m_viaRelay = false;
		return;
	}

	if (isClient() && m_status != Status::Failed)
	{
		// Say so rather than vanishing: the host would otherwise wait out the
		// transport timeout before anyone learns the seat is free.
		m_net->broadcast(kMsgBye, SendMode::ReliableOrdered);
		if (m_transport) m_transport->update();
	}
	else if (isAuthority())
	{
		for (const ConnectionId conn : m_net->connections())
			m_net->disconnect(conn);
	}

	push(Event::Kind::SessionEnded, m_localPlayer);

	// Sends the goodbye before closing, so browsers drop the row now instead of
	// waiting out the expiry.
	m_announcer.stop();

	if (m_acHost)     m_acHost->detach();
	if (m_spawns)     m_spawns->clear();
	if (m_properties) m_properties->clear();
	if (m_rpc)        m_rpc->clear();
	// Back to running every function locally: a runtime outlives its session
	// (the application owns it), and a stale hook would ask a destroyed router.
	removeRpcHook();

	// Reverse of construction: the session points at the transport, the
	// replicators point at the session.
	m_rpc.reset();
	m_properties.reset();
	m_spawns.reset();
	m_replication.reset();
	m_acHost = nullptr;
	m_ownedAcHost.reset();
	m_acService.reset();
	m_net.reset();
	m_transport.reset();
	m_udp = nullptr;   // it lived inside the chain that just went away
	if (m_relayLink && m_status == Status::Hosting) m_error.clear();   // noteRelayState's: no failure
	m_viaRelay  = false;
	m_relayLink = nullptr;   // so did this
	m_secureLink = nullptr;  // and this

	m_roster.clear();
	m_pending.clear();
	m_localPlayer = kNoPlayer;
	m_localCharacter      = entt::null;
	m_pendingControlNetId = 0;
	m_refusedSpawnClasses.clear();
	m_role        = NetRole::None;
	m_status      = Status::Idle;
	m_sessionId.clear();
	m_joinCode.clear();
	m_boundPort = 0;

	HE_LOG_INFO(Replication, "Session ended");
}

// ── Handlers ─────────────────────────────────────────────────────────────────

void NetGameSession::installHandlers()
{
	if (isAuthority())
	{
		m_net->onConnect([this](ConnectionId conn) {
			// Through the crypto handshake, but it has not said who it is yet.
			// A peer without a Hello is NOT a player and must not be counted as
			// one — otherwise maxPlayers could be filled by connecting alone.
			m_pending.push_back(conn);
			HE_LOG_DEBUG(Replication, "Connection %u is up, awaiting its hello", conn);
		});
		m_net->onDisconnect([this](ConnectionId conn) {
			onPeerGone(conn, DisconnectReason::Timeout);
		});
		m_net->on(kMsgHello, [this](ConnectionId conn, BitReader& r) { handleHello(conn, r); });
		m_net->on(kMsgBye,   [this](ConnectionId conn, BitReader&)   { handleBye(conn); });
	}
	else
	{
		m_net->onConnect([this](ConnectionId conn) {
			// Too late: this join was given up (update()), and without a Hello the
			// host seats nobody.
			if (m_status != Status::Connecting) { m_net->disconnect(conn); return; }
			sendHello();
		});
		m_net->onDisconnect([this](ConnectionId) {
			if (m_disconnectExplained) return;
			m_disconnectExplained = true;
			// NOT pushed here. The notice that explains a kick arrives in the
			// same pump() as the disconnect that follows it, and the anti-cheat
			// host turns it into the local ticket that fires OnCheatDetected —
			// which the plan (§7.4) puts BEFORE OnDisconnected(2). Parking it
			// until after acHost->pump() is what makes that order hold instead
			// of depending on which message the socket handed over first.
			m_pendingDisconnect = true;
			m_status = Status::Failed;
		});
		m_net->on(kMsgWelcome,      [this](ConnectionId, BitReader& r) { handleWelcome(r); });
		m_net->on(kMsgReject,       [this](ConnectionId, BitReader& r) { handleReject(r); });
		m_net->on(kMsgJoinComplete, [this](ConnectionId, BitReader&)   { handleJoinComplete(); });
		m_net->on(kMsgControl,      [this](ConnectionId, BitReader& r) { handleControl(r); });
	}
}

// ── Host ─────────────────────────────────────────────────────────────────────

void NetGameSession::handleHello(ConnectionId conn, BitReader& r)
{
	std::uint16_t version = 0;
	std::string   name;
	std::string   projectId;
	if (!r.readUInt16(version) || !r.readString(name) || !r.readString(projectId))
	{
		++m_stats.helloMalformed;
		reject(conn, RejectReason::Malformed);
		return;
	}
	if (name.size() > kMaxNameLength || projectId.size() > kMaxProjectIdLength)
	{
		++m_stats.helloMalformed;
		reject(conn, RejectReason::Malformed);
		return;
	}

	// A second Hello on the same connection is either a confused client or
	// somebody trying for a second seat. One per connection.
	if (m_roster.findByConnection(conn) != nullptr) return;

	if (version != kGameProtocolVersion) { reject(conn, RejectReason::VersionMismatch); return; }

	// Everything a session sends is addressed by uuids that only mean something
	// inside ONE project (the lesson CollabController learned the hard way:
	// the scene arrived and every asset reference in it dangled).
	if (!m_projectId.empty() && projectId != m_projectId)
	{
		reject(conn, RejectReason::WrongProject);
		return;
	}

	if (m_roster.size() >= m_hostOptions.maxPlayers) { reject(conn, RejectReason::SessionFull); return; }

	// A ban has no identity to hold on to but the label (anti-cheat plan §6.1).
	if (m_acHost && m_acHost->isBanned(name)) { reject(conn, RejectReason::Banned); return; }

	const PlayerId player = m_roster.add(conn, name);
	m_pending.erase(std::remove(m_pending.begin(), m_pending.end(), conn), m_pending.end());
	if (m_acHost) m_acHost->setPlayerLabel(conn, name);

	completeJoin(conn, player);
}

void NetGameSession::completeJoin(ConnectionId conn, PlayerId player)
{
	// Everything below is ReliableOrdered, which is what makes this a SEQUENCE:
	// Welcome, then what exists, then where it stands, then "you are in".
	BitWriter w;
	w.writeUInt32(player);
	w.writeString(m_scenePath);
	w.writeFloat(m_hostOptions.replication.tickHz);
	w.writeUInt32(m_hostOptions.maxPlayers);
	m_net->send(conn, kMsgWelcome, w, SendMode::ReliableOrdered);

	// Binds and spawns first — the baseline's samples need somewhere to land.
	m_spawns->sendWorldTo(conn);
	// The property tables, for the same reason and in the same place: a table
	// addresses a net id, so the entity behind it must already have arrived.
	// The table carries the current values, which makes it the property
	// baseline as well (PropertyReplicator.h) — a late joiner sees the door
	// that was opened before it got here.
	if (m_properties) m_properties->sendTablesTo(conn);
	m_replication->sendBaseline(conn);

	m_net->send(conn, kMsgJoinComplete, SendMode::ReliableOrdered);

	++m_stats.joinsAccepted;
	const PlayerInfo* info = m_roster.find(player);
	push(Event::Kind::PlayerJoined, player, 0, info ? info->name : std::string{});

	HE_LOG_INFO(Replication, "Player %u ('%s') joined on connection %u (%zu in session)",
	            player, info ? info->name.c_str() : "?", conn, m_roster.size());
}

bool NetGameSession::assignControl(PlayerId player, Entity character)
{
	if (!isAuthority() || !m_replication || !m_world) return false;
	if (character == entt::null || !m_world->registry().valid(character)) return false;

	PlayerInfo* info = m_roster.find(player);
	if (!info) return false;

	const auto* nc = m_world->registry().try_get<NetworkComponent>(character);
	if (!nc || nc->netId == 0)
	{
		HE_LOG_WARN(Replication,
		            "assignControl: entity is not replicated, so player %u cannot be given it. "
		            "Turn Replicates on, or spawn it through the session.",
		            player);
		return false;
	}
	const std::uint32_t netId = nc->netId;

	// The order the whole function exists for (GameReplication::setAntiCheat):
	// own it, accept its input, THEN say so. A kMsgControl that overtook the
	// assignment would make the owner's first input look like input for an
	// entity they do not drive, which is a Hard observation.
	m_replication->registerEntity(character, player);
	info->characterNetId = netId;

	if (info->local)
	{
		// The host's own player. Nothing travels; it simply is ours.
		m_localCharacter = character;
		if (m_control) m_control(character, netId);
	}
	else
	{
		m_replication->assignControl(info->conn, netId);
		BitWriter w;
		w.writeUInt32(netId);
		m_net->send(info->conn, kMsgControl, w, SendMode::ReliableOrdered);
	}

	HE_LOG_INFO(Replication, "Player %u drives net id %u", player, netId);
	return true;
}

void NetGameSession::handleControl(BitReader& r)
{
	std::uint32_t netId = 0;
	if (!r.readUInt32(netId) || netId == 0) return;
	m_pendingControlNetId = netId;
	tryTakeControl();
}

void NetGameSession::tryTakeControl()
{
	if (m_pendingControlNetId == 0 || !m_replication) return;

	const Entity e = m_replication->entityOf(m_pendingControlNetId);
	if (e == entt::null) return;   // the spawn has not landed yet; update() retries

	const std::uint32_t netId = m_pendingControlNetId;
	m_pendingControlNetId = 0;
	m_localCharacter = e;

	// The network half first: from here the entity is driven by local input and
	// corrected against the host, rather than interpolated towards it.
	m_replication->setLocallyControlled(e, netId);
	if (m_control) m_control(e, netId);

	HE_LOG_INFO(Replication, "We drive net id %u", netId);
}

void NetGameSession::reject(ConnectionId conn, RejectReason reason)
{
	BitWriter w;
	w.writeByte(static_cast<std::uint8_t>(reason));
	w.writeString(m_hostOptions.projectLabel);
	m_net->send(conn, kMsgReject, w, SendMode::ReliableOrdered);

	++m_stats.joinsRejected;
	HE_LOG_WARN(Replication, "Refused connection %u: %s", conn, reasonName(reason));

	// The link is dropped on the NEXT update, not here: the refusal has to leave
	// the socket first, and a disconnect in the middle of draining it would take
	// the explanation with it. Same rule the anti-cheat kick follows.
	m_pending.erase(std::remove(m_pending.begin(), m_pending.end(), conn), m_pending.end());
	m_rejected.push_back(conn);
}

void NetGameSession::handleBye(ConnectionId conn)
{
	onPeerGone(conn, DisconnectReason::Leave);
	// They said goodbye; nothing more will come. Dropping the link now frees
	// the slot without waiting out the transport's timeout.
	m_net->disconnect(conn);
}

void NetGameSession::onPeerGone(ConnectionId conn, DisconnectReason reason)
{
	const PlayerInfo* info = m_roster.findByConnection(conn);
	const std::string name = info ? info->name : std::string{};
	const std::uint32_t character = info ? info->characterNetId : 0u;

	const PlayerId left = m_roster.removeByConnection(conn);
	m_pending.erase(std::remove(m_pending.begin(), m_pending.end(), conn), m_pending.end());

	// Their character goes with them. Keeping it for a rejoin is a game rule,
	// not an engine one, and is outside v1 (plan §5.4).
	if (character != 0 && m_spawns) m_spawns->notifyDespawnedById(character);

	// NetSession fires no onDisconnect for a link WE severed, so the per-client
	// input tracking, the control assignment and the anti-cheat state would
	// otherwise outlive the peer — and a connection id the transport reuses
	// would inherit them.
	if (m_replication) m_replication->dropConnection(conn);
	// A connection id the transport reuses must inherit no rate history.
	if (m_rpc) m_rpc->dropConnection(conn);

	if (left == kNoPlayer) return;   // never got past the hello

	++m_stats.playersLeft;
	push(Event::Kind::PlayerLeft, left, static_cast<int>(reason), name);
	HE_LOG_INFO(Replication, "Player %u ('%s') left (%d)", left, name.c_str(),
	            static_cast<int>(reason));
}

void NetGameSession::reapSeveredLinks()
{
	if (!m_net) return;

	// One mechanism for all three ways a link ends — a kick at the anti-cheat's
	// frame end, a refusal, our own leave — because none of them fire
	// onDisconnect and all three leave the same debris behind.
	const auto& live = m_net->connections();
	const auto isLive = [&live](ConnectionId c) {
		return std::find(live.begin(), live.end(), c) != live.end();
	};

	std::vector<ConnectionId> gone;
	for (const auto& p : m_roster.players())
		if (p.conn != kInvalidConnection && !isLive(p.conn)) gone.push_back(p.conn);
	for (const ConnectionId conn : gone)
		onPeerGone(conn, DisconnectReason::Kicked);

	m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(),
	                               [&](ConnectionId c) { return !isLive(c); }),
	                m_pending.end());
}

bool NetGameSession::kick(PlayerId player, int reasonCode)
{
	if (!isAuthority() || !m_net) return false;
	const PlayerInfo* info = m_roster.find(player);
	if (!info || info->conn == kInvalidConnection) return false;

	// Through the anti-cheat host when there is one, so the player gets the
	// notice their client turns into a local ticket, and the disconnect lands a
	// frame later — the rule that gives the notice time to leave the socket.
	if (m_acHost && m_acHost->isEnabled())
	{
		m_acHost->kick(info->conn, reasonCode);
		return true;
	}

	const ConnectionId conn = info->conn;
	onPeerGone(conn, DisconnectReason::Kicked);
	m_net->disconnect(conn);
	return true;
}

// ── Client ───────────────────────────────────────────────────────────────────

void NetGameSession::sendHello()
{
	if (!m_net || m_net->connections().empty()) return;
	BitWriter w;
	w.writeUInt16(kGameProtocolVersion);
	w.writeString(m_joinOptions.displayName);
	w.writeString(m_joinOptions.projectId);
	m_net->send(m_net->connections().front(), kMsgHello, w, SendMode::ReliableOrdered);
	HE_LOG_DEBUG(Replication, "Hello sent (protocol %u)", kGameProtocolVersion);
}

void NetGameSession::handleWelcome(BitReader& r)
{
	std::uint32_t player = 0;
	std::string   scene;
	float         tickHz = 0.0f;
	std::uint32_t maxPlayers = 0;
	if (!r.readUInt32(player) || !r.readString(scene) || !r.readFloat(tickHz) ||
	    !r.readUInt32(maxPlayers))
		return;

	m_localPlayer = player;
	if (m_rpc) m_rpc->setLocalPlayer(m_localPlayer);
	m_scenePath   = scene;
	// The roster on a client holds ITSELF ALONE, and under the id the HOST
	// minted — not one of its own, which is what add() would give it (1, the
	// host's own number). That mismatch made net.playerName(net.localPlayer())
	// answer empty on every client.
	//
	// The other players are still missing: nothing sends a client the list, and
	// no message id is reserved for one. Until there is (the natural place is
	// the late-join baseline), net.playerCount and net.playerAt see one player
	// on a client, and the docs for those rows say so.
	m_roster.clear();
	m_roster.addWithId(m_localPlayer, kInvalidConnection, m_joinOptions.displayName,
	                   /*local*/ true);

	HE_LOG_INFO(Replication, "Welcome: player %u, scene '%s', %.1f Hz",
	            player, scene.c_str(), static_cast<double>(tickHz));
}

void NetGameSession::handleReject(BitReader& r)
{
	std::uint8_t reason = 0;
	std::string  projectLabel;
	if (!r.readByte(reason)) return;
	(void)r.readString(projectLabel);

	const auto rr = static_cast<RejectReason>(reason);
	switch (rr)
	{
		case RejectReason::VersionMismatch:
			m_error = "The host runs a different version of the game."; break;
		case RejectReason::WrongProject:
			m_error = projectLabel.empty()
				? std::string("The host has a different project open.")
				: "The host has '" + projectLabel + "' open.";
			break;
		case RejectReason::SessionFull: m_error = "The session is full."; break;
		case RejectReason::Banned:      m_error = "This name is banned from the session."; break;
		default:                        m_error = "The host refused the join."; break;
	}

	m_status              = Status::Failed;
	m_disconnectExplained = true;
	push(Event::Kind::Disconnected, m_localPlayer, static_cast<int>(disconnectFor(rr)));
	HE_LOG_WARN(Replication, "Join refused: %s", m_error.c_str());
}

void NetGameSession::handleJoinComplete()
{
	// Everything before this was ReliableOrdered, so "the baseline is over" is
	// a fact and not a guess.
	m_status = Status::Joined;
	push(Event::Kind::Connected, m_localPlayer);
	HE_LOG_INFO(Replication, "Joined as player %u", m_localPlayer);
}

// ── Frame ────────────────────────────────────────────────────────────────────

void NetGameSession::noteRelayState()
{
	if (!m_relayLink || m_status != Status::Hosting) return;
	m_error.clear();
	if (m_relayLink->listening()) return;

	// The link keeps trying on its own (RelayTransport::host), so this is a
	// state and not a failure: Hosting stays, and players in the session play on.
	const std::string& why = m_relayLink->lastError();
	m_error = "Nobody can join yet: the relay server has not taken the session" +
	          (why.empty() ? std::string(".") : " (" + why + ").");
	if (why.rfind("id-taken", 0) == 0)
		m_error += " A session with this join code is still open there, perhaps from a "
		           "game that crashed. Trying again.";
}

void NetGameSession::update(float dt)
{
	// BEFORE the guard below, not after: browsing is what a main menu does while
	// there is no session at all, and behind the guard it would only ever run
	// once somebody had already joined one.
	if (m_browser.running())
	{
		const std::string before = lanListSignature(m_browser.sessions());
		m_browser.update(static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count()));
		// The lobby hears about a change instead of re-reading the list each frame.
		if (lanListSignature(m_browser.sessions()) != before)
			push(Event::Kind::LanSessionsChanged, kNoPlayer);
	}

	if (!m_net || !m_transport) return;

	m_transport->update();

	noteRelayState();

	// A join the relay refused (nobody hosts that join code there, or the host
	// did not take it in time), one nobody answered, or one with a wrong code.
	// The link died inside the secure layer before it was a connection, so
	// nothing below would ever notice.
	std::string joinFailed;
	if (m_status == Status::Connecting)
	{
		if (m_relayLink && m_relayLink->connectionCount() == 0 && !m_relayLink->lastError().empty())
		{
			const std::string& why = m_relayLink->lastError();
			joinFailed = "The relay server could not connect you (" + why + ")." +
			             (why.rfind("no-such-peer", 0) == 0
			                  ? std::string(" Nobody hosts a session with that join code on this "
			                                "relay: check the code, and that the host uses the "
			                                "same relay server.")
			                  : std::string());
		}
		else if (m_secureLink && !m_secureLink->failure().empty())
			joinFailed = "Could not join the session: " + m_secureLink->failure() + ".";
		// TCP says nothing about a relay that took the connection and hangs, or a
		// host that does after the pairing. Direct, the UDP timeout covers both.
		// A frame counts as a second at most: a level load is not waiting.
		else if (m_relayLink && m_net->connections().empty() &&
		         (m_joinWaitSec += std::min(dt, 1.0f)) > kRelayJoinTimeoutSec)
			joinFailed = "Could not join the session: no answer through the relay server.";
	}
	if (!joinFailed.empty())
	{
		m_error               = std::move(joinFailed);
		m_status              = Status::Failed;
		m_disconnectExplained = true;
		push(Event::Kind::Disconnected, m_localPlayer,
		     static_cast<int>(DisconnectReason::Timeout));
		HE_LOG_WARN(Replication, "%s", m_error.c_str());
		return;
	}

	// BEFORE pump, not after: a refusal decided during THIS pump has not been
	// written to the socket yet, and cutting the link in the same frame takes
	// the explanation with it — the joiner then sees a dead connection instead
	// of "you have the wrong project open". The transport update above is what
	// has just flushed the previous frame's refusals, so by here they are gone.
	if (!m_rejected.empty())
	{
		for (const ConnectionId conn : m_rejected)
		{
			m_net->disconnect(conn);
			if (m_replication) m_replication->dropConnection(conn);
			// A connection id the transport reuses must inherit no rate history.
			if (m_rpc) m_rpc->dropConnection(conn);
		}
		m_rejected.clear();
	}

	m_net->pump();          // handlers: hello, welcome, bind, spawn, snapshot, input

	// A kMsgControl that arrived before the entity it names existed (an unbound
	// authored entity, plan §5.5). Retried every frame until it resolves; free
	// when there is nothing pending, which is every frame but one per session.
	if (m_pendingControlNetId != 0) tryTakeControl();

	// ── Remote calls, straight after pump (plan §7.3) ──
	// On a HOST this is BEFORE the simulation, which is where a CallServer
	// belongs: it is an input, and an input decided after the frame it was
	// meant for arrives a frame late. On a CLIENT it is after pump and before
	// the script tick, which is the same sentence read from the other side.
	// One place rather than two, so the two cannot drift.
	//
	// The calls are only QUEUED here; the application drains them through
	// NetEvents::dispatchRpc, for the reason every other queue in this file
	// exists — a graph must not run inside a message handler.
	if (m_rpc) m_rpc->update(dt);

	m_replication->update(dt);
	// AFTER the transform replication, which is where the frame's simulation
	// ends: a property is compared against what was last sent, so it has to be
	// read once everything that could have written it this frame has run.
	if (m_properties) m_properties->update();

	// Frame end, in the order AntiCheatHost documents: pump fires the events
	// while a handler can still overrule the policy, flush executes what is
	// left — the kick among it, which is why it is here and not where the
	// observation was made.
	// An adopted host is the application's to drive (pump at its frame start,
	// flush at its frame end); flushing it here as well would send a kick's
	// disconnect in the same frame as its notice.
	if (m_ownedAcHost)
	{
		m_ownedAcHost->pump();
		m_ownedAcHost->flush();
	}

	// After the flush: a kick just severed a link, and nothing fires
	// onDisconnect for a link this side severed.
	if (isAuthority()) reapSeveredLinks();

	if (m_pendingDisconnect)
	{
		m_pendingDisconnect = false;
		// The host does not say "you were kicked" on the wire — it sends the
		// anti-cheat notice first and drops the link a frame later (plan §5.5).
		// A notice received is therefore what distinguishes a kick from a link
		// that simply died, and by now the notice has become a ticket.
		const bool kicked = m_replication && m_replication->stats().noticesReceived > 0;
		if (m_error.empty())
			m_error = kicked ? "Removed from the session." : "Lost the connection to the host.";
		push(Event::Kind::Disconnected, m_localPlayer,
		     static_cast<int>(kicked ? DisconnectReason::Kicked : DisconnectReason::Timeout));
	}

	if (m_announcer.running())
	{
		m_announcer.setParticipants(
			static_cast<std::uint8_t>(std::min<std::size_t>(m_roster.size(), 255)));
		m_announcer.update(static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count()));
	}
}

// ── Events ───────────────────────────────────────────────────────────────────

void NetGameSession::push(Event::Kind kind, PlayerId player, int reason, std::string name)
{
	Event e;
	e.kind   = kind;
	e.player = player;
	e.reason = reason;
	e.name   = std::move(name);
	m_events.push_back(std::move(e));

	// A queue nobody drains is a leak. Step 5 drains it every frame; until then
	// a headless host running for an hour must not grow through it.
	constexpr std::size_t kMaxEvents = 256;
	while (m_events.size() > kMaxEvents) m_events.pop_front();
}

bool NetGameSession::takeEvent(Event& out)
{
	if (m_events.empty()) return false;
	out = std::move(m_events.front());
	m_events.pop_front();
	return true;
}
