#pragma once

// ─── HorizonNet Layer 1 — authenticated, encrypted channel ───────────────────
// A decorator around any ITransport that adds a challenge-response handshake and
// AES-256-GCM frame encryption. Because it wraps the *interface* rather than
// extending TcpTransport, the same code path is exercised over LoopbackTransport
// in tests and over TCP in production.
//
// Threat model — unlike the hpak asset encryption (which only obfuscates shipped
// files against casual ripping), this IS a real security boundary: a collab
// session is reachable from the internet and carries the project's scene data.
// So:
//   • the join secret never travels over the wire — only an HMAC over nonces,
//   • replaying a captured handshake cannot establish a session (fresh nonces),
//   • every frame is authenticated (GCM tag), so tampering drops the link,
//   • a peer is never surfaced upward as Connected until it has authenticated.
//
// Handshake (host challenges, client responds) — protocol v2, with an ephemeral
// X25519 exchange so sessions have forward secrecy:
//   host → client   Challenge  [0x01][version][32 hostNonce][32 hostPub]
//   client → host   Response   [0x02][32 clientNonce][32 clientPub][32 mac]
//   host → client   Accept     [0x03]                        (or Reject [0x04])
//
//   transcript = hostNonce || clientNonce || hostPub || clientPub
//   mac        = HMAC(joinSecret, "HN-auth-v2" || transcript)
//   shared     = X25519(ourEphemeralPriv, peerPub)
//   prk        = HMAC(key = shared, "HN-key-v2" || transcript)
//   sessionKey = HMAC(key = prk,    joinSecret)
//
// Why this shape:
//   • The session key comes from the ephemeral exchange, and both private halves
//     are wiped once the handshake completes. Recording the traffic and learning
//     the join secret afterwards no longer decrypts it — the earlier v1 design,
//     where the key was a deterministic function of the secret and two public
//     nonces, did allow exactly that.
//   • The join secret is still mixed into the final key, so breaking the curve
//     alone is not enough either. Neither input suffices on its own.
//   • The mac authenticates the whole transcript *including both public keys*,
//     so a man in the middle cannot substitute its own ephemeral key: it cannot
//     produce a valid mac without the secret.
//   • Distinct domain-separation labels keep the wire-visible mac from revealing
//     anything about the session key.
//
// IMPORTANT: the join secret must be *high-entropy and machine-generated* (see
// generateJoinSecret). An observer can capture a challenge/response pair and
// brute-force a weak, human-chosen password offline.
//
// Data frames after the handshake: [8-byte counter BE][ciphertext || 16-byte tag]
// The 96-bit GCM nonce is (direction tag || counter), so it is unique per key —
// reuse would break GCM catastrophically. The receiver's invariant is "no
// counter is accepted twice". Over an ordered transport (TCP) that is enforced
// as "strictly increasing", which also rejects replayed frames and costs
// nothing. Over UDP, frames arrive out of order, and strictly-increasing would
// turn every swapped pair into a dropped connection — so Config::replayWindow
// switches the receiver to an anti-replay window (DTLS / IPsec style): the
// highest counter seen plus a bitmask of the recent ones. Replays and frames
// older than the window are dropped, silently, WITHOUT failing the peer.

#include "Net/ITransport.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace HE::Net {

enum class HandshakeState : std::uint8_t {
    AwaitingChallenge,   // client: waiting for the host's challenge
    AwaitingResponse,    // host: challenge sent, waiting for the mac
    AwaitingAccept,      // client: mac sent, waiting for the verdict
    Established,         // authenticated; data frames flow
    Failed,              // rejected or tampered — connection is being dropped
};

class HE_NET_API SecureTransport final : public ITransport {
public:
    struct Config {
        // Shared join secret. Use generateJoinSecret() rather than a passphrase.
        std::string joinSecret;
        // Host challenges, Client responds. Anything else is rejected.
        NetRole role = NetRole::Client;
        // Refuse to establish a session when no crypto backend is available,
        // rather than silently falling back to plaintext over the internet.
        bool requireEncryption = true;
        // Anti-replay window in frames. 0 = counters must strictly increase
        // (right over TCP and loopback: a reorder there IS corruption). Set to
        // kReplayWindowFrames over UdpTransport, where reorder is weather.
        // The caller decides, because an ITransport does not say whether it
        // reorders and a decorator should not guess.
        std::uint8_t replayWindow = 0;
    };

    // The one window size the bitmask supports (one bit per frame behind the
    // highest counter). Smaller values work too; larger ones are clamped.
    static constexpr std::uint8_t kReplayWindowFrames = 64;

    struct PeerStats {
        std::uint64_t framesAccepted = 0;
        std::uint64_t replaysDropped = 0;   // counter seen before, inside the window
        std::uint64_t staleDropped   = 0;   // counter older than the window
    };

    // Generate a high-entropy join secret (Crockford-style base32, ~128 bits).
    // This is the code a host shares out-of-band / via the session directory.
    static std::string generateJoinSecret();
    // May `secret` stand in for a generated one? Only the generator's alphabet
    // (0-9, A-Z without I, L, O, U) and at least kMinJoinSecret characters,
    // 100 bits when they are random: whoever recorded a handshake can try codes
    // offline, so a shorter one would be found. "000…" and "ABAB…" are refused
    // too, but no check can tell a made-up code from a random one: keep one that
    // generateJoinSecret made.
    static constexpr std::size_t kMinJoinSecret = 20;
    static bool isUsableJoinSecret(const std::string& secret);

    // Take ownership of `inner` and gate it behind authentication.
    static std::unique_ptr<SecureTransport> wrap(std::unique_ptr<ITransport> inner,
                                                 Config cfg);

    ~SecureTransport() override;

    SecureTransport(const SecureTransport&)            = delete;
    SecureTransport& operator=(const SecureTransport&) = delete;

    using ITransport::send;

    void        update() override;
    void        send(ConnectionId conn, const std::uint8_t* data,
                     std::size_t len, SendMode mode) override;
    bool        poll(NetEvent& out) override;
    void        disconnect(ConnectionId conn) override;
    std::size_t connectionCount() const override;

    // Underlying transport, for host-side queries such as boundPort().
    ITransport* inner() const { return m_inner.get(); }

    // True when frames are actually being encrypted (a crypto backend exists).
    bool encryptionActive() const { return m_cryptoAvailable; }

    // Client: why its link ended before the host accepted it ("the host could not
    // be reached", "the host did not accept the join code"); empty until that
    // happened. Such a link is never surfaced as an event, so this is how the
    // owner learns.
    const std::string& failure() const { return m_failure; }

    // Handshake state of a peer — useful for diagnostics and tests.
    HandshakeState stateOf(ConnectionId conn) const;

    // Replay-window counters for a peer (all zero when unknown).
    PeerStats statsOf(ConnectionId conn) const;

    // A short one-way digest of the negotiated session key (never the key
    // itself). Two peers on the same connection compute the same value, so it
    // can be shown in the UI to confirm out-of-band that two users really are in
    // the same session. Empty when the peer is not established.
    std::string sessionFingerprint(ConnectionId conn) const;

private:
    SecureTransport() = default;

    struct Peer {
        HandshakeState state = HandshakeState::AwaitingChallenge;
        std::uint8_t   hostNonce[32]{};
        std::uint8_t   clientNonce[32]{};
        std::uint8_t   hostPub[32]{};
        std::uint8_t   clientPub[32]{};
        // Ephemeral private scalar. Wiped as soon as the shared secret is
        // computed — keeping it would defeat the point of the exchange.
        std::uint8_t   ephemeralPriv[32]{};
        std::uint8_t   sessionKey[32]{};
        std::uint64_t  sendCounter = 0;
        std::uint64_t  lastRecvCounter = 0;   // highest accepted (strict and window mode)
        // Window mode: bit i set = counter (lastRecvCounter - i) was accepted.
        std::uint64_t  recvWindowBits  = 0;
        PeerStats      stats;
        // Rate limit for the "dropped a frame" warning (window mode).
        std::uint64_t  dropLogWindowStartMs = 0;
        std::uint32_t  dropsThisMinute      = 0;
    };

    void drainInner();
    void onInnerConnected(ConnectionId conn);
    void onInnerData(ConnectionId conn, const std::vector<std::uint8_t>& frame);
    void handleHandshake(ConnectionId conn, Peer& p,
                         const std::vector<std::uint8_t>& frame);
    void handleData(ConnectionId conn, Peer& p,
                    const std::vector<std::uint8_t>& frame);
    // Window mode only. `Admits` is the pre-decryption check (replay / too old
    // → false, counted, rate-limited log); `Record` advances the window and is
    // called only after the tag verified.
    bool replayWindowAdmits(ConnectionId conn, Peer& p, std::uint64_t counter,
                            std::uint8_t window);
    void replayWindowRecord(Peer& p, std::uint64_t counter, std::uint8_t window);
    // Computes the transcript mac and the session key from the exchanged nonces
    // and public keys. Returns false when the ECDH step fails.
    bool deriveSecrets(Peer& p, std::uint8_t outMac[32]);
    // `reason` is for the local log only and is never sent to the peer — the
    // wire rejection stays a bare code so a prober learns nothing about which
    // check it tripped. Every failure path here previously looked identical
    // from the outside AND from the log, which made "the client cannot join"
    // undiagnosable; the reason string is what distinguishes a wrong join code
    // from a version mismatch from a truncated frame.
    void failPeer(ConnectionId conn, Peer& p, const char* reason);

    std::unique_ptr<ITransport>                 m_inner;
    Config                                      m_cfg;
    bool                                        m_cryptoAvailable = false;
    std::unordered_map<ConnectionId, Peer>      m_peers;
    std::deque<NetEvent>                        m_events;   // poll() takes from the front
    std::string                                 m_failure;
};

} // namespace HE::Net
