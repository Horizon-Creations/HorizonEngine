// Engine::Storage::{Prefs, FileSystem, Database, SaveGame} (Thema 360, Storage.md).
// Each forwards to the HE::impl function that does the work, in the caller's
// context; the handles carry the ids those functions hand out.
#include <Engine/Storage/Prefs.h>
#include <Engine/Storage/FileSystem.h>
#include <Engine/Storage/Database.h>
#include <Engine/Storage/SaveGame.h>
#include "EngineImpl.h"
#include <Diagnostics/Log.h>
#include <algorithm>

namespace Engine {

// ── Prefs ────────────────────────────────────────────────────────────────────
namespace Storage::Prefs {
namespace pr = HE::impl::prefs;
std::string string(const std::string& key, const std::string& fallback) { return pr::getString(detail::ctx(), key, fallback); }
float number(const std::string& key, float fallback)
{ return static_cast<float>(pr::getNumber(detail::ctx(), key, fallback)); }
bool boolean(const std::string& key, bool fallback) { return pr::getBool(detail::ctx(), key, fallback); }
void setString(const std::string& key, const std::string& value) { pr::setString(detail::ctx(), key, value); }
void setNumber(const std::string& key, float value) { pr::setNumber(detail::ctx(), key, value); }
void setBool(const std::string& key, bool value) { pr::setBool(detail::ctx(), key, value); }
bool has(const std::string& key)    { return pr::has(detail::ctx(), key); }
bool remove(const std::string& key) { return pr::remove(detail::ctx(), key); }
void clear()                        { pr::clear(detail::ctx()); }
bool save()                         { return pr::save(detail::ctx()); }
} // namespace Storage::Prefs

// ── FileSystem ───────────────────────────────────────────────────────────────
namespace Storage::FileSystem {
namespace fs = HE::impl::fs;
bool writeText(const std::string& path, const std::string& text) { return fs::writeText(path, text); }
std::string readText(const std::string& path) { return fs::readText(path); }
bool exists(const std::string& path)        { return fs::exists(path); }
bool remove(const std::string& path)        { return fs::remove(path); }
bool makeDirectory(const std::string& path) { return fs::makeDir(path); }
bool isDirectory(const std::string& path)   { return fs::isDir(path); }
double size(const std::string& path)         { return fs::size(path); }
double modifiedTime(const std::string& path) { return fs::modified(path); }
std::vector<std::string> list(const std::string& directory) { return fs::list(directory); }
bool rename(const std::string& from, const std::string& to) { return fs::rename(from, to); }
bool copy(const std::string& from, const std::string& to)   { return fs::copy(from, to); }
::Engine::FileWatch watch(const std::string& path)
{ return static_cast<uint32_t>(std::max(0, fs::watch(path))); }

namespace FileWatch {
bool isValid(::Engine::FileWatch w) { return w.isValid(); }
void stop(::Engine::FileWatch w)    { if (w.isValid()) fs::unwatch(static_cast<int>(w.id())); }
} // namespace FileWatch
} // namespace Storage::FileSystem

void FileWatch::stop() const { Storage::FileSystem::FileWatch::stop(*this); }

// ── Database ─────────────────────────────────────────────────────────────────
namespace Storage::Database {
namespace db = HE::impl::db;
namespace {
int handle(::Engine::Connection c) { return static_cast<int>(c.id()); }
} // namespace
::Engine::Connection open(const std::string& path)
{ return static_cast<uint32_t>(std::max(0, db::open(detail::ctx(), path))); }

namespace Connection {
bool isValid(::Engine::Connection c) { return c.isValid(); }
void close(::Engine::Connection c)   { db::close(detail::ctx(), handle(c)); }
bool execute(::Engine::Connection c, const std::string& sql, const std::string& params)
{ return db::exec(detail::ctx(), handle(c), sql, params); }
std::string query(::Engine::Connection c, const std::string& sql, const std::string& params)
{ return db::query(detail::ctx(), handle(c), sql, params); }
int changes(::Engine::Connection c)          { return db::changes(detail::ctx(), handle(c)); }
double lastInsertId(::Engine::Connection c)  { return db::lastInsertId(detail::ctx(), handle(c)); }
std::string lastError(::Engine::Connection c) { return db::lastError(detail::ctx(), handle(c)); }
} // namespace Connection
} // namespace Storage::Database

namespace Dbc = Storage::Database::Connection;
void Connection::close() const { Dbc::close(*this); }
bool Connection::execute(const std::string& sql, const std::string& params) const { return Dbc::execute(*this, sql, params); }
std::string Connection::query(const std::string& sql, const std::string& params) const { return Dbc::query(*this, sql, params); }
int Connection::changes() const          { return Dbc::changes(*this); }
double Connection::lastInsertId() const  { return Dbc::lastInsertId(*this); }
std::string Connection::lastError() const { return Dbc::lastError(*this); }

// ── SaveGame ─────────────────────────────────────────────────────────────────
namespace Storage::SaveGame {
namespace sv = HE::impl::save;
namespace {
// The document now active, as a handle (its generation); none when it failed.
::Engine::Save current(bool ok) { return ok ? static_cast<uint32_t>(sv::generation()) : 0u; }
} // namespace
::Engine::Save create(const std::string& id) { return current(sv::create(id, detail::ctx().content)); }
::Engine::Save load(const std::string& id)   { return current(sv::load(id, detail::ctx().content)); }
bool write()                       { return sv::write(); }
void close()                       { sv::close(); }
std::string activeId()             { return sv::activeId(); }
std::vector<std::string> list()    { return sv::list(); }
bool exists(const std::string& id) { return sv::exists(id); }
bool remove(const std::string& id) { return sv::remove(id); }
std::vector<std::string> fields()  { return sv::fields(); }
bool setNumber(const std::string& f, float v)  { return sv::setNumber(f, v); }
float number(const std::string& f, float fb)   { return sv::getNumber(f, fb); }
bool setString(const std::string& f, const std::string& v) { return sv::setString(f, v); }
std::string string(const std::string& f, const std::string& fb) { return sv::getString(f, fb); }
bool setBool(const std::string& f, bool v)     { return sv::setBool(f, v); }
bool boolean(const std::string& f, bool fb)    { return sv::getBool(f, fb); }
bool setVec3(const std::string& f, Vec3 v)     { return sv::setVec3(f, v); }
Vec3 vec3(const std::string& f, Vec3 fb)       { return sv::getVec3(f, fb); }
bool setEnum(const std::string& f, int v)      { return sv::setEnum(f, v); }
int enumValue(const std::string& f, int fb)    { return sv::getEnum(f, fb); }
bool setStruct(const std::string& f, const std::string& json) { return sv::setStructJson(f, json); }
std::string structValue(const std::string& f)  { return sv::getStructJson(f); }
bool saveEntityState(const ::Engine::Entity& e)  { return HE::impl::entity::saveState(detail::ctx(), e.id()); }
bool applyEntityState(const ::Engine::Entity& e) { return HE::impl::entity::applySavedState(detail::ctx(), e.id()); }
bool hasEntityState(const ::Engine::Entity& e)   { return HE::impl::entity::hasSavedState(detail::ctx(), e.id()); }

namespace Save {
// A handle from an older (or a closed) document acts on nothing: it would
// otherwise write into whatever document is active now.
bool isValid(::Engine::Save s)
{ return s.id() != 0 && static_cast<int>(s.id()) == sv::generation() && !sv::activeId().empty(); }
namespace {
bool usable(::Engine::Save s, const char* op)
{
    if (isValid(s)) return true;
    HE_LOG_THROTTLE(Script, Warning, 5.0,
                    "SaveGame.Save.%s: this Save is no longer the active document (closed, or another was "
                    "created or loaded since)", op);
    return false;
}
} // namespace
float number(::Engine::Save s, const std::string& f, float fb)
{ return usable(s, "number") ? SaveGame::number(f, fb) : fb; }
bool setNumber(::Engine::Save s, const std::string& f, float v)
{ return usable(s, "setNumber") && SaveGame::setNumber(f, v); }
std::string string(::Engine::Save s, const std::string& f, const std::string& fb)
{ return usable(s, "string") ? SaveGame::string(f, fb) : fb; }
bool setString(::Engine::Save s, const std::string& f, const std::string& v)
{ return usable(s, "setString") && SaveGame::setString(f, v); }
bool write(::Engine::Save s) { return usable(s, "write") && SaveGame::write(); }
void close(::Engine::Save s) { if (usable(s, "close")) SaveGame::close(); }
} // namespace Save
} // namespace Storage::SaveGame

namespace Sv = Storage::SaveGame::Save;
bool Save::isValid() const { return Sv::isValid(*this); }
float Save::number(const std::string& f, float fb) const { return Sv::number(*this, f, fb); }
bool Save::setNumber(const std::string& f, float v) const { return Sv::setNumber(*this, f, v); }
std::string Save::string(const std::string& f, const std::string& fb) const { return Sv::string(*this, f, fb); }
bool Save::setString(const std::string& f, const std::string& v) const { return Sv::setString(*this, f, v); }
bool Save::write() const { return Sv::write(*this); }
void Save::close() const { Sv::close(*this); }

// World::Entity's handle members that are the save's (Storage.md "Handles").
bool Entity::saveState() const       { return Storage::SaveGame::saveEntityState(*this); }
bool Entity::hasSavedState() const   { return Storage::SaveGame::hasEntityState(*this); }
bool Entity::applySavedState() const { return Storage::SaveGame::applyEntityState(*this); }

} // namespace Engine
