// Engine::Net::{Session, Replication, Rpc, Http, AntiCheat} (Thema 360, Net.md).
// Each forwards to the HE::impl function that does the work, in the caller's
// context; players cross as the Gameplay handle (HE::impl::net::playerHandle / rosterOf).
#include <Engine/Net/Session.h>
#include <Engine/Net/Replication.h>
#include <Engine/Net/Rpc.h>
#include <Engine/Net/Http.h>
#include <Engine/Net/AntiCheat.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"

namespace Engine {

namespace ne = HE::impl::net;
namespace ht = HE::impl::http;

namespace {
::Engine::Player toPlayer(int roster) { return ne::playerHandle(detail::ctx(), roster); }
int roster(::Engine::Player p)       { return ne::rosterOf(detail::ctx(), p.id()); }
int id(const ::Engine::Entity& e)    { return static_cast<int>(e.id()); }
} // namespace

// ── Session ──────────────────────────────────────────────────────────────────
namespace Net::Session {
bool host(int port, const std::string& displayName, const std::string& joinCode)
{ return ne::host(detail::ctx(), port, displayName, joinCode); }
void setUseRelay(bool use)   { ne::setUseRelay(detail::ctx(), use); }
bool joinDirect(const std::string& address, int port, const std::string& code, const std::string& displayName)
{ return ne::joinDirect(detail::ctx(), address, port, code, displayName); }
bool joinLan(int index, const std::string& code, const std::string& displayName)
{ return ne::joinLan(detail::ctx(), index, code, displayName); }
void leave()                 { ne::leave(detail::ctx()); }
SessionStatus status()       { return static_cast<SessionStatus>(ne::status(detail::ctx())); }
std::string lastError()      { return ne::lastError(detail::ctx()); }
std::string sessionId()      { return ne::sessionId(detail::ctx()); }
std::string joinCode()       { return ne::joinCode(detail::ctx()); }
void refreshLan()            { ne::refreshLan(detail::ctx()); }
// A LanSession is its row + 1, so 0 stays "none".
std::vector<::Engine::LanSession> lanSessions()
{
    std::vector<::Engine::LanSession> out;
    for (int i = 0, n = lanSessionCount(); i < n; ++i) out.emplace_back(static_cast<uint32_t>(i + 1));
    return out;
}
int lanSessionCount()                { return ne::lanSessionCount(detail::ctx()); }
std::string lanSessionName(int i)    { return ne::lanSessionName(detail::ctx(), i); }
int lanSessionPlayers(int i)         { return ne::lanSessionPlayers(detail::ctx(), i); }
bool isAuthority()                   { return ne::isAuthority(detail::ctx()); }
bool isClient()                      { return ne::isClient(detail::ctx()); }
::Engine::Player localPlayer()       { return toPlayer(ne::localPlayer(detail::ctx())); }
int playerCount()                    { return ne::playerCount(detail::ctx()); }
::Engine::Player playerAt(int index) { return toPlayer(ne::playerAt(detail::ctx(), index)); }
std::string playerName(::Engine::Player p) { return ne::playerName(detail::ctx(), roster(p)); }
float ping(::Engine::Player p)             { return ne::ping(detail::ctx(), roster(p)); }
void kick(::Engine::Player p, int reasonCode) { ne::kick(detail::ctx(), roster(p), reasonCode); }

namespace LanSession {
std::string name(::Engine::LanSession s) { return s.isValid() ? lanSessionName(static_cast<int>(s.id()) - 1) : std::string(); }
int players(::Engine::LanSession s)      { return s.isValid() ? lanSessionPlayers(static_cast<int>(s.id()) - 1) : 0; }
} // namespace LanSession
} // namespace Net::Session

std::string LanSession::name() const { return Net::Session::LanSession::name(*this); }
int LanSession::players() const      { return Net::Session::LanSession::players(*this); }

std::string Player::name() const       { return Net::Session::playerName(*this); }
float Player::ping() const             { return Net::Session::ping(*this); }
void Player::kick(int reasonCode) const { Net::Session::kick(*this, reasonCode); }

// ── Replication ──────────────────────────────────────────────────────────────
namespace Net::Replication {
::Engine::Player owner(const ::Engine::Entity& e) { return toPlayer(ne::ownerOf(detail::ctx(), id(e))); }
bool isLocallyControlled(const ::Engine::Entity& e) { return ne::isLocallyControlled(detail::ctx(), id(e)); }
bool declareVariable(const ::Engine::Entity& e, const std::string& n, bool v, bool notify)
{ return ne::declareVarBool(detail::ctx(), id(e), n, v, notify); }
bool declareVariable(const ::Engine::Entity& e, const std::string& n, int v, bool notify)
{ return ne::declareVarInt(detail::ctx(), id(e), n, v, notify); }
bool declareVariable(const ::Engine::Entity& e, const std::string& n, float v, bool notify)
{ return ne::declareVarFloat(detail::ctx(), id(e), n, v, notify); }
bool declareVariable(const ::Engine::Entity& e, const std::string& n, const std::string& v, bool notify)
{ return ne::declareVarString(detail::ctx(), id(e), n, v, notify); }
bool declareVariable(const ::Engine::Entity& e, const std::string& n, Vec3 v, bool notify)
{ return ne::declareVarVec3(detail::ctx(), id(e), n, v, notify); }
bool setVariable(const ::Engine::Entity& e, const std::string& n, bool v)  { return ne::setVarBool(detail::ctx(), id(e), n, v); }
bool setVariable(const ::Engine::Entity& e, const std::string& n, int v)   { return ne::setVarInt(detail::ctx(), id(e), n, v); }
bool setVariable(const ::Engine::Entity& e, const std::string& n, float v) { return ne::setVarFloat(detail::ctx(), id(e), n, v); }
bool setVariable(const ::Engine::Entity& e, const std::string& n, const std::string& v)
{ return ne::setVarString(detail::ctx(), id(e), n, v); }
bool setVariable(const ::Engine::Entity& e, const std::string& n, Vec3 v)  { return ne::setVarVec3(detail::ctx(), id(e), n, v); }
bool variableBool(const ::Engine::Entity& e, const std::string& n)         { return ne::getVarBool(detail::ctx(), id(e), n); }
int variableInt(const ::Engine::Entity& e, const std::string& n)           { return ne::getVarInt(detail::ctx(), id(e), n); }
float variableFloat(const ::Engine::Entity& e, const std::string& n)       { return ne::getVarFloat(detail::ctx(), id(e), n); }
std::string variableString(const ::Engine::Entity& e, const std::string& n) { return ne::getVarString(detail::ctx(), id(e), n); }
Vec3 variableVec3(const ::Engine::Entity& e, const std::string& n)         { return ne::getVarVec3(detail::ctx(), id(e), n); }
bool hasVariable(const ::Engine::Entity& e, const std::string& n)          { return ne::hasVar(detail::ctx(), id(e), n); }
} // namespace Net::Replication

// ── Rpc ──────────────────────────────────────────────────────────────────────
namespace Net {

RpcArg::RpcArg(const ::Engine::Entity& e) : m_kind(Kind::Int), m_i(static_cast<int>(e.id())) {}
RpcArg::RpcArg(const ::Engine::Player& p) : m_kind(Kind::Ref), m_i(static_cast<int>(p.id())) {}

namespace {
std::vector<HorizonCode::Value> values(const std::vector<RpcArg>& args)
{
    using V = HorizonCode::Value;
    std::vector<V> out;
    out.reserve(args.size());
    for (const RpcArg& a : args)
        switch (a.kind())
        {
            case RpcArg::Kind::Bool:   out.push_back(V::ofBool(a.asBool())); break;
            case RpcArg::Kind::Int:    out.push_back(V::ofInt(a.asInt())); break;
            case RpcArg::Kind::Float:  out.push_back(V::ofFloat(a.asFloat())); break;
            case RpcArg::Kind::String: out.push_back(V::ofString(a.asString())); break;
            case RpcArg::Kind::Vec3:   out.push_back(V::ofVec3(a.asVec3())); break;
            case RpcArg::Kind::Ref:    out.push_back(V::ofRef(static_cast<uint32_t>(a.asInt()))); break;
        }
    return out;
}
} // namespace

namespace Rpc {
bool callServer(const ::Engine::Entity& e, const std::string& fn, const std::vector<RpcArg>& args)
{ return ne::callServer(detail::ctx(), id(e), fn, values(args)); }
bool callClient(const ::Engine::Player& p, const ::Engine::Entity& e, const std::string& fn, const std::vector<RpcArg>& args)
{ return ne::callClient(detail::ctx(), roster(p), id(e), fn, values(args)); }
bool callAllClients(const ::Engine::Entity& e, const std::string& fn, const std::vector<RpcArg>& args)
{ return ne::callAllClients(detail::ctx(), id(e), fn, values(args)); }
bool setAllowAnyClient(const ::Engine::Entity& e, const std::string& fn) { return ne::allowAnyClient(detail::ctx(), id(e), fn); }
::Engine::Player sender() { return toPlayer(ne::rpcSender(detail::ctx())); }
} // namespace Rpc

namespace R = Replication;
EntityNet::EntityNet(const ::Engine::Entity& e) : m_entity(e.id()) {}
::Engine::Entity EntityNet::entity() const { return ::Engine::Entity(m_entity); }
::Engine::Player EntityNet::owner() const { return R::owner(entity()); }
bool EntityNet::isLocallyControlled() const { return R::isLocallyControlled(entity()); }
bool EntityNet::declareVariableBool(const std::string& n, bool v, bool notify) const { return R::declareVariable(entity(), n, v, notify); }
bool EntityNet::declareVariableInt(const std::string& n, int v, bool notify) const { return R::declareVariable(entity(), n, v, notify); }
bool EntityNet::declareVariableFloat(const std::string& n, float v, bool notify) const { return R::declareVariable(entity(), n, v, notify); }
bool EntityNet::declareVariableString(const std::string& n, const std::string& v, bool notify) const
{ return R::declareVariable(entity(), n, v, notify); }
bool EntityNet::declareVariableVec3(const std::string& n, Vec3 v, bool notify) const { return R::declareVariable(entity(), n, v, notify); }
bool EntityNet::setVariableBool(const std::string& n, bool v) const { return R::setVariable(entity(), n, v); }
bool EntityNet::setVariableInt(const std::string& n, int v) const { return R::setVariable(entity(), n, v); }
bool EntityNet::setVariableFloat(const std::string& n, float v) const { return R::setVariable(entity(), n, v); }
bool EntityNet::setVariableString(const std::string& n, const std::string& v) const { return R::setVariable(entity(), n, v); }
bool EntityNet::setVariableVec3(const std::string& n, Vec3 v) const { return R::setVariable(entity(), n, v); }
bool EntityNet::variableBool(const std::string& n) const { return R::variableBool(entity(), n); }
int EntityNet::variableInt(const std::string& n) const { return R::variableInt(entity(), n); }
float EntityNet::variableFloat(const std::string& n) const { return R::variableFloat(entity(), n); }
std::string EntityNet::variableString(const std::string& n) const { return R::variableString(entity(), n); }
Vec3 EntityNet::variableVec3(const std::string& n) const { return R::variableVec3(entity(), n); }
bool EntityNet::hasVariable(const std::string& n) const { return R::hasVariable(entity(), n); }
bool EntityNet::setAllowAnyClient(const std::string& fn) const { return Rpc::setAllowAnyClient(entity(), fn); }
void EntityNet::expectDisplacement(float maxDistance) const { AntiCheat::expectDisplacement(entity(), maxDistance); }

} // namespace Net

// ── AntiCheat ────────────────────────────────────────────────────────────────
// The host knows connections and network ids; these turn them into players and
// entities (HE::impl::net::connectionOf / entityOfNetId).
namespace Net::AntiCheat {
namespace ac = HE::impl::anticheat;
namespace {
int conn(::Engine::Player p) { return ne::connectionOf(detail::ctx(), roster(p)); }
int ticket(::Engine::AntiCheatReport r) { return static_cast<int>(r.id()); }
} // namespace
void expectDisplacement(const ::Engine::Entity& e, float maxDistance)
{
    // Not replicated = nothing the anti-cheat watches; 0 would address no entity anyway.
    if (const int net = ne::netIdOf(detail::ctx(), id(e))) ac::expectDisplacement(detail::ctx(), net, maxDistance);
}
void report(::Engine::Player p, const std::string& rule, float weight, const std::string& text)
{ ac::report(detail::ctx(), conn(p), rule, weight, text); }
void setPlayerLabel(::Engine::Player p, const std::string& label) { ac::setPlayerLabel(detail::ctx(), conn(p), label); }
float playerScore(::Engine::Player p) { return ac::playerScore(detail::ctx(), conn(p)); }
bool isEnabled() { return ac::isEnabled(detail::ctx()); }

namespace AntiCheatReport {
AntiCheatLevel level(::Engine::AntiCheatReport r)
{ return static_cast<AntiCheatLevel>(ac::reportLevel(detail::ctx(), ticket(r))); }
std::string rule(::Engine::AntiCheatReport r) { return ac::reportRule(detail::ctx(), ticket(r)); }
::Engine::Player player(::Engine::AntiCheatReport r)
{ return toPlayer(ne::rosterOfConnection(detail::ctx(), ac::reportPlayer(detail::ctx(), ticket(r)))); }
::Engine::Entity entity(::Engine::AntiCheatReport r)
{
    const int e = ne::entityOfNetId(detail::ctx(), ac::reportEntity(detail::ctx(), ticket(r)));
    return ::Engine::Entity(static_cast<uint32_t>(e));
}
float score(::Engine::AntiCheatReport r)       { return ac::reportScore(detail::ctx(), ticket(r)); }
std::string detail(::Engine::AntiCheatReport r) { return ac::reportDetail(detail::ctx(), ticket(r)); }
int reason(::Engine::AntiCheatReport r)        { return ac::reportReason(detail::ctx(), ticket(r)); }
void respond(::Engine::AntiCheatReport r, AntiCheatResponse responses)
{ ac::respond(detail::ctx(), ticket(r), static_cast<int>(responses)); }
} // namespace AntiCheatReport
} // namespace Net::AntiCheat

namespace Acr = Net::AntiCheat::AntiCheatReport;
Net::AntiCheat::AntiCheatLevel AntiCheatReport::level() const { return Acr::level(*this); }
std::string AntiCheatReport::rule() const      { return Acr::rule(*this); }
::Engine::Player AntiCheatReport::player() const { return Acr::player(*this); }
::Engine::Entity AntiCheatReport::entity() const { return Acr::entity(*this); }
float AntiCheatReport::score() const           { return Acr::score(*this); }
std::string AntiCheatReport::detail() const    { return Acr::detail(*this); }
int AntiCheatReport::reason() const            { return Acr::reason(*this); }
void AntiCheatReport::respond(Net::AntiCheat::AntiCheatResponse responses) const { Acr::respond(*this, responses); }
void Player::report(const std::string& rule, float weight, const std::string& text) const
{ Net::AntiCheat::report(*this, rule, weight, text); }
void Player::setLabel(const std::string& label) const { Net::AntiCheat::setPlayerLabel(*this, label); }
float Player::score() const { return Net::AntiCheat::playerScore(*this); }

// ── Http ─────────────────────────────────────────────────────────────────────
namespace Net::Http {
namespace {
int ticket(::Engine::HttpRequest r) { return static_cast<int>(r.id()); }
} // namespace
::Engine::HttpRequest get(const std::string& url)
{ return static_cast<uint32_t>(ht::get(detail::ctx(), url)); }
::Engine::HttpRequest post(const std::string& url, const std::string& contentType, const std::string& body)
{ return static_cast<uint32_t>(ht::post(detail::ctx(), url, contentType, body)); }
bool isAvailable() { return ht::available(detail::ctx()); }

namespace HttpRequest {
bool isValid(::Engine::HttpRequest r)       { return r.isValid(); }
bool isDone(::Engine::HttpRequest r)        { return ht::done(detail::ctx(), ticket(r)); }
bool isOk(::Engine::HttpRequest r)          { return ht::ok(detail::ctx(), ticket(r)); }
int status(::Engine::HttpRequest r)         { return ht::status(detail::ctx(), ticket(r)); }
std::string body(::Engine::HttpRequest r)   { return ht::body(detail::ctx(), ticket(r)); }
std::string error(::Engine::HttpRequest r)  { return ht::error(detail::ctx(), ticket(r)); }
void forget(::Engine::HttpRequest r)        { ht::forget(detail::ctx(), ticket(r)); }
} // namespace HttpRequest
} // namespace Net::Http

bool HttpRequest::isDone() const        { return Net::Http::HttpRequest::isDone(*this); }
bool HttpRequest::isOk() const          { return Net::Http::HttpRequest::isOk(*this); }
int HttpRequest::status() const         { return Net::Http::HttpRequest::status(*this); }
std::string HttpRequest::body() const   { return Net::Http::HttpRequest::body(*this); }
std::string HttpRequest::error() const  { return Net::Http::HttpRequest::error(*this); }
void HttpRequest::forget() const        { Net::Http::HttpRequest::forget(*this); }

} // namespace Engine
