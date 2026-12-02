# Engine::Storage — API inventory (Thema 360)

Storage owns everything that outlives a frame or a session: small key/value preferences (`Prefs`), template-shaped game progress (`SaveGame`), the sandboxed file API (`FileSystem`) and SQLite (`Database`). C++ `Engine::Storage::<Submodule>::fn`, header `<Engine/Storage/<Submodule>.h>`, Lua/Python `horizon.storage.<submodule>.fn`.

Conventions applied here: getters are plain nouns (`string`, `number`, `boolean`, `activeId`), setters `setX`; the fallback parameter is always called `fallback` (never `default`/`def`/`defaultValue`); `Ctx&`, `ContentManager*`, `void* host` and two-call string buffers disappear; int handles become object handles (`FileWatch`, `Connection`); host-only plumbing (sandbox root, grants, polling, play-mode flag, default template) stays in `HE::` and is marked "internal". `SaveGame` stays a static singleton API (exactly one active document), not a handle. Old C ABI rows (`cabi:*`) are removed and merged into the survivor of the same name.

## Prefs

Global JSON file `Prefs.json` in the fs sandbox, kept in memory; a `set` does no disk write (owner answer 80). The file is written at most once per interval (2 s) when something changed, on quit, and on an explicit `Prefs::save()`. Same key is shared across types. Not for game progress (that is SaveGame).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| prefs.getString | getString(key: String, fallback: String) -> String | Engine::Storage::Prefs::string | string(key: String, fallback: String) -> String | Get Pref String | rename (done, step 10) | Drop get prefix. Fallback when missing or other type. |
| prefs.getNumber | getNumber(key: String, fallback: Float) -> Float | Engine::Storage::Prefs::number | number(key: String, fallback: float) -> float | Get Pref Number | rename (done, step 10) | Impl stores double, narrowed to float. |
| prefs.getBool | getBool(key: String, fallback: Bool) -> Bool | Engine::Storage::Prefs::boolean | boolean(key: String, fallback: bool) -> bool | Get Pref Bool | rename (done, step 10) | `boolean` matches SaveGame::boolean and Core::Json::boolean (`bool` is a keyword in Python/C++). |
| prefs.setString | setString(key, value: String) -> void | Engine::Storage::Prefs::setString | setString(key: String, value: String) -> void | Set Pref String | keep (done, step 10) | Memory only; flushed by the 2 s interval, on quit or by `save()`. |
| prefs.setNumber | setNumber(key, value: Float) -> void | Engine::Storage::Prefs::setNumber | setNumber(key: String, value: float) -> void | Set Pref Number | keep (done, step 10) | |
| prefs.setBool | setBool(key, value: Bool) -> void | Engine::Storage::Prefs::setBool | setBool(key: String, value: bool) -> void | Set Pref Bool | keep (done, step 10) | |
| prefs.has | has(key: String) -> Bool | Engine::Storage::Prefs::has | has(key: String) -> bool | Has Pref | keep (done, step 10) | |
| prefs.remove | remove(key: String) -> Bool | Engine::Storage::Prefs::remove | remove(key: String) -> bool | Remove Pref | keep (done, step 10) | False if absent. |
| prefs.clear | clear() -> void | Engine::Storage::Prefs::clear | clear() -> void | Clear Prefs | keep (done, step 10) | Also wipes the saved player-settings blob (stored under a prefs key); written on the next flush. |
| new:Engine::Storage::Prefs::save | (none) | Engine::Storage::Prefs::save | save() -> void | Save Prefs | new (owner) (done, step 10) | Writes pending changes to `Prefs.json` now (owner answer 80). Without it the file is written by the 2 s interval and on quit. |

## FileSystem

Sandboxed through the project file permission and `resolved()`. No Ctx. Watches are polled internally (1 s, max 32); scripts never poll, they receive `onFileChanged`.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| fs.writeText | writeText(path, text: String) -> Bool | Engine::Storage::FileSystem::writeText | writeText(path: String, text: String) -> bool | Write Text File | keep (done, step 10) | Creates parents, overwrites. Use SaveGame for savegames. |
| fs.readText | readText(path: String) -> String | Engine::Storage::FileSystem::readText | readText(path: String) -> String | Read Text File | keep (done, step 10) | Empty on failure (indistinguishable from empty file; check exists). |
| fs.exists | exists(path: String) -> Bool | Engine::Storage::FileSystem::exists | exists(path: String) -> bool | File Exists | keep (done, step 10) | True for files and directories. |
| fs.remove | remove(path: String) -> Bool | Engine::Storage::FileSystem::remove | remove(path: String) -> bool | Delete File | keep (done, step 10) | Regular files only. |
| fs.makeDir | makeDir(path: String) -> Bool | Engine::Storage::FileSystem::makeDirectory | makeDirectory(path: String) -> bool | Make Directory | rename (done, step 10) | Pairs with isDirectory. True if it already existed. |
| fs.isDir | isDir(path: String) -> Bool | Engine::Storage::FileSystem::isDirectory | isDirectory(path: String) -> bool | Is Directory | rename (done, step 10) | |
| fs.size | size(path: String) -> Double | Engine::Storage::FileSystem::size | size(path: String) -> double | File Size | keep (done, step 10) | double on purpose (float exact only to 16 MiB). -1 on failure/directory. |
| fs.modified | modified(path: String) -> Double | Engine::Storage::FileSystem::modifiedTime | modifiedTime(path: String) -> double | File Modified Time | rename (done, step 10) | Seconds since Unix epoch, same clock as Core::DateTime::now; -1 on failure. |
| fs.list | list(dir: String) -> String[] | Engine::Storage::FileSystem::list | list(directory: String) -> String[] | List Directory | keep (done, step 10) | Sorted child names, one level. Empty string = sandbox root. Param renamed dir -> directory. |
| fs.rename | rename(from, to: String) -> Bool | Engine::Storage::FileSystem::rename | rename(from: String, to: String) -> bool | Rename File | keep (done, step 10) | Also moves; works for directories. |
| fs.copy | copy(from, to: String) -> Bool | Engine::Storage::FileSystem::copy | copy(from: String, to: String) -> bool | Copy File | keep (done, step 10) | Files only, never overwrites. |
| fs.watch | watch(path: String) -> Int | Engine::Storage::FileSystem::watch | watch(path: String) -> FileWatch | Watch File | rename (done, step 10) | Int handle (0 = failed) becomes handle `FileWatch` with `isValid()` and `stop()`. File or one-level directory. Fires onFileChanged. |
| fs.unwatch | unwatch(handle: Int) -> void | Engine::Storage::FileSystem::FileWatch::stop | FileWatch.stop() -> void | Stop Watching File | merge (done, step 10) | merge into Engine::Storage::FileSystem::FileWatch::stop. |
| cpp:HE::api::fs::setSandboxRoot | setSandboxRoot(absDir: String) -> void | (internal) | stays HE::fs::setSandboxRoot | - | remove | App hook. Not script API. |
| cpp:HE::api::fs::grantPath (EngineApi.h 1306-1740) | grantPath(absPath: String) -> void | (internal) | stays HE::fs::grantPath | - | remove | Dialog pickers only; a script-callable version would defeat the permission model. |
| cpp:HE::api::fs::grantPath (EngineApi.h 1741-2175) | grantPath(absPath: String) -> void | (internal) | stays HE::fs::grantPath | - | remove | Duplicate of the row above (same function proposed by two readers). |
| cpp:HE::api::fs::grantedPaths | grantedPaths() -> String[] | (internal) | stays HE::fs::grantedPaths | - | remove | Host-only. |
| cpp:HE::api::fs::clearGrants | clearGrants() -> void | (internal) | stays HE::fs::clearGrants | - | remove | Host-only. |
| cpp:HE::api::fs::pollWatches | pollWatches(dtSeconds: double) -> void | Engine::Storage::FileSystem::onFileChanged | onFileChanged(path: String) -> void | - | replaced by event (done, step 10) | Polling is never public; the frame loop keeps HE::fs::pollWatches internally and fires the event. |
| cpp:HE::api::fs::takeChange | takeChange(path: String&) -> bool | Engine::Storage::FileSystem::onFileChanged | onFileChanged(path: String) -> void | - | replaced by event (done, step 10) | Drain-once function; the frame loop drains it internally (HE::fs::takeChange) to fire the event. |
| cpp:HE::api::fs::clearWatches | clearWatches() -> void | (internal) | stays HE::fs::clearWatches | - | remove | Host-only. |
| event:OnFileChanged | onFileChanged(element: int, path: String) | Engine::Storage::FileSystem::onFileChanged | onFileChanged(path: String) -> void | On File Changed | keep (done, step 10) | Path in the spelling passed to watch. `element` is HC hook plumbing (always 0), dropped from the public signature. Kind of change (created/removed/modified) not carried. Event may instead live in Scripting::Events (open question). |

## Database

SQLite, gated by file permission, one statement per call, `?` placeholders bound from a JSON array. Max 16 connections, 10000 rows per query.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| db.open | open(path: String) -> Int | Engine::Storage::Database::open | open(path: String) -> Connection | Open Database | rename (done, step 10) | Int handle (0 on failure) becomes handle `Connection` with `isValid()`. Creates file if missing. |
| db.close | close(handle: Int) -> void | Engine::Storage::Database::Connection::close | Connection.close() -> void | Close Database | merge (done, step 10) | merge into Engine::Storage::Database::Connection::close. |
| db.exec | exec(handle: Int, sql, params: String) -> Bool | Engine::Storage::Database::Connection::execute | Connection.execute(sql: String, params: Json = "[]") -> bool | Run SQL | rename (done, step 10) | Spelled out. Params JSON array, never concatenate values. Reason via lastError(). |
| db.query | query(handle: Int, sql, params: String) -> String | Engine::Storage::Database::Connection::query | Connection.query(sql: String, params: Json = "[]") -> Json | Query SQL | rename (done, step 10) | Receiver is now the handle. Array of row objects; BLOB -> null; cut at 10000 rows with lastError set. Lua/Python return a native table/list (and `execute` params take one); C++ and HC use Json. |
| db.changes | changes(handle: Int) -> Int | Engine::Storage::Database::Connection::changes | Connection.changes() -> int | Rows Changed | rename (done, step 10) | |
| db.lastInsertId | lastInsertId(handle: Int) -> Int | Engine::Storage::Database::Connection::lastInsertId | Connection.lastInsertId() -> double | Last Insert Id | rename (done, step 10) | Script API returns double (exact to 2^53), so ids above 2^31 no longer truncate; HC pin converts. `size`/`modifiedTime` stay double. |
| db.lastError | lastError(handle: Int) -> String | Engine::Storage::Database::Connection::lastError | Connection.lastError() -> String | Database Error | rename (done, step 10) | Empty if none. Reset at the start of each execute/query. |
| cpp:HE::api::db::closeAll | closeAll() -> void | (internal) | stays HE::db::closeAll | - | remove | Shutdown / permission clear hook. |

## SaveGame

One active, template-shaped document (`SaveGameTemplate` asset), saved as `Saves/<id>.json` atomically. Ids are `[A-Za-z0-9_-]+`. All failures warn and return false/fallback. Static API, no handle. The template for `create` comes from the project default (`setDefaultTemplate`, internal).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| save.create | create(id: String) -> Bool | Engine::Storage::SaveGame::create | create(id: String) -> bool | Create Save | keep (done, step 10) | Replaces the active save without writing. Memory only until write(). |
| save.load | load(id: String) -> Bool | Engine::Storage::SaveGame::load | load(id: String) -> bool | Load Save | keep (done, step 10) | |
| save.write | write() -> Bool | Engine::Storage::SaveGame::write | write() -> bool | Write Save | keep (done, step 10) | Atomic. Does not close. |
| save.close | close() -> void | Engine::Storage::SaveGame::close | close() -> void | Close Save | keep (done, step 10) | Drops unwritten. |
| save.activeId | activeId() -> String | Engine::Storage::SaveGame::activeId | activeId() -> String | Active Save Id | keep (done, step 10) | Empty when none. |
| save.list | list() -> String[] | Engine::Storage::SaveGame::list | list() -> String[] | List Saves | keep (done, step 10) | Sorted ids on disk. |
| save.exists | exists(id: String) -> Bool | Engine::Storage::SaveGame::exists | exists(id: String) -> bool | Save Exists | keep (done, step 10) | |
| save.delete | delete(id: String) -> Bool | Engine::Storage::SaveGame::remove | remove(id: String) -> bool | Delete Save | rename (done, step 10) | `delete` is a C++ keyword; cppCall already used remove. Does not touch the active save. |
| save.fields | fields() -> String[] | Engine::Storage::SaveGame::fields | fields() -> String[] | Save Fields | keep (done, step 10) | Template field names, schema order. |
| save.setNumber | setNumber(field: String, value: Float) -> Bool | Engine::Storage::SaveGame::setNumber | setNumber(field: String, value: float) -> bool | Set Saved Number | keep (done, step 10) | Covers Float and Int fields (int truncated); Enum fields use `setEnum`. |
| new:Engine::Storage::SaveGame::vec3 | (none) | Engine::Storage::SaveGame::vec3 | vec3(field: String, fallback: Vec3) -> Vec3 | Get Saved Vec3 | new (owner) (done, step 10) | Typed accessor for a Vec3 field (the codec already persists it). Fallback on unknown field / no active save. |
| new:Engine::Storage::SaveGame::setVec3 | (none) | Engine::Storage::SaveGame::setVec3 | setVec3(field: String, value: Vec3) -> bool | Set Saved Vec3 | new (owner) (done, step 10) | |
| new:Engine::Storage::SaveGame::enumValue | (none) | Engine::Storage::SaveGame::enumValue | template <class T> enumValue(field: String, fallback: T) -> T | Get Saved Enum | new (owner) (done, step 10) | Typed enum accessor; enum fields no longer go through `number`. Lua/Python return the enum member. |
| new:Engine::Storage::SaveGame::setEnum | (none) | Engine::Storage::SaveGame::setEnum | template <class T> setEnum(field: String, value: T) -> bool | Set Saved Enum | new (owner) (done, step 10) | Writes the enum field by value. Vec2, Color, Transform, arrays, maps and sets stay under `structValue`. |
| save.getNumber | getNumber(field: String, default: Float) -> Float | Engine::Storage::SaveGame::number | number(field: String, fallback: float) -> float | Get Saved Number | rename (done, step 10) | Fallback on unknown field / no active save. |
| save.setString | setString(field, value: String) -> Bool | Engine::Storage::SaveGame::setString | setString(field: String, value: String) -> bool | Set Saved String | keep (done, step 10) | |
| save.getString | getString(field, default: String) -> String | Engine::Storage::SaveGame::string | string(field: String, fallback: String) -> String | Get Saved String | rename (done, step 10) | Same noun as Prefs::string. |
| save.setBool | setBool(field: String, value: Bool) -> Bool | Engine::Storage::SaveGame::setBool | setBool(field: String, value: bool) -> bool | Set Saved Bool | keep (done, step 10) | |
| save.getBool | getBool(field: String, default: Bool) -> Bool | Engine::Storage::SaveGame::boolean | boolean(field: String, fallback: bool) -> bool | Get Saved Bool | rename (done, step 10) | Consistent with Prefs::boolean. |
| save.setStruct | setStruct(field: String, value: Struct) -> Bool | Engine::Storage::SaveGame::setStruct | setStruct(field: String, value: Json) -> bool | Set Saved Struct | keep (done, step 10) | Single survivor; also takes over the setStructJson variants. Value must match the template struct (`__type`). Invalid/non-object JSON warns, returns false. |
| save.getStruct | getStruct(field: String) -> Struct | Engine::Storage::SaveGame::structValue | structValue(field: String) -> Json | Get Saved Struct | rename (done, step 10) | `struct` is a keyword. Empty value if missing. |
| cpp:HE::api::entity::stateOf | stateOf(Ctx&, Entity) -> String | (internal) | stays HE::entity::stateOf | - | remove | Not a script row; cell-streaming state (CellState.h). No play-mode / active-save gate. Would clash with SaveGame::entityState. |
| cpp:HE::api::entity::applyState | applyState(Ctx&, Entity, text: String, parts: uint8) -> Bool | (internal) | stays HE::entity::applyState(entity, json, EntityStateParts) | - | remove | Internal; the anonymous kStateWorld/Script/All becomes the HE-internal bit-flag enum EntityStateParts. |
| cpp:HE::api::save::setDefaultTemplate (EngineApi.cpp 5041-5460) | setDefaultTemplate(String) -> void | (internal) | stays HE::save::setDefaultTemplate(Asset<SaveGameTemplate>) | - | remove | Host-called only (game/editor start-up, tests). |
| cpp:HE::api::save::defaultTemplate (EngineApi.cpp 5041-5460) | defaultTemplate() -> String | (internal) | stays HE::save::defaultTemplate() | - | remove | Editor pin population. |
| cpp:HE::api::save::setPlayMode (EngineApi.cpp 5041-5460) | setPlayMode(bool) -> void | (internal) | stays HE::save::setPlayMode | - | remove | Host flag gating cell state. |
| cpp:HE::api::save::inPlayMode (EngineApi.cpp 5041-5460) | inPlayMode() -> bool | (internal) | stays HE::save::inPlayMode | - | remove | Counterpart. |
| cpp:HE::api::save::setStructJson (EngineApi.cpp 5461-5880) | setStructJson(field, json: String) -> bool | Engine::Storage::SaveGame::setStruct | setStruct(field: String, value: Json) -> bool | - | merge (done, step 10) | merge into Engine::Storage::SaveGame::setStruct (JSON-text variant existed only for the C ABI). |
| cpp:HE::api::save::getStructJson (EngineApi.cpp 5461-5880) | getStructJson(field: String) -> String | Engine::Storage::SaveGame::structValue | structValue(field: String) -> Json | - | merge (done, step 10) | merge into Engine::Storage::SaveGame::structValue. |
| cpp:HE::api::save::setEntityState (EngineApi.cpp 5461-5880) | setEntityState(uuid, json: String) -> bool | (internal) | stays HE::SaveGame internal (entity UUID key) | - | remove | Module-file recommendation applied: the Entity-keyed raw state blob is not public (users are the `__trails__` slot and cell streaming, both internal). Public entity state goes through `saveEntityState` / `applyEntityState` / `hasEntityState`. |
| cpp:HE::api::save::entityState (EngineApi.cpp 5461-5880) | entityState(uuid: String) -> String | (internal) | stays HE::SaveGame internal (entity UUID key) | - | remove | Module-file recommendation applied: the Entity-keyed raw state blob is not public (users are the `__trails__` slot and cell streaming, both internal). Public entity state goes through `saveEntityState` / `applyEntityState` / `hasEntityState`. |
| cpp:HE::api::save::hasEntityState (EngineApi.cpp 5461-5880) | hasEntityState(uuid: String) -> bool | Engine::Storage::SaveGame::hasEntityState | hasEntityState(entity: Entity) -> bool | Has Saved State | keep (done, step 10) | False without active save. |
| cpp:HE::api::save::setStructJson (EngineApi.h 2611-3045) | setStructJson(field, json: String) -> bool | Engine::Storage::SaveGame::setStruct | setStruct(field: String, value: Json) -> bool | - | merge (done, step 10) | Duplicate of the setStructJson row above; merge into setStruct. |
| cpp:HE::api::save::getStructJson (EngineApi.h 2611-3045) | getStructJson(field: String) -> String | Engine::Storage::SaveGame::structValue | structValue(field: String) -> Json | - | merge (done, step 10) | Duplicate; merge into structValue. |
| cpp:HE::api::save::setEntityState (EngineApi.h 2611-3045) | setEntityState(uuid, json: String) -> bool | (internal) | stays HE::SaveGame internal (entity UUID key) | - | remove | Module-file recommendation applied: the Entity-keyed raw state blob is not public (users are the `__trails__` slot and cell streaming, both internal). Public entity state goes through `saveEntityState` / `applyEntityState` / `hasEntityState`. |
| cpp:HE::api::save::entityState (EngineApi.h 2611-3045) | entityState(uuid: String) -> String | (internal) | stays HE::SaveGame internal (entity UUID key) | - | remove | Module-file recommendation applied: the Entity-keyed raw state blob is not public (users are the `__trails__` slot and cell streaming, both internal). Public entity state goes through `saveEntityState` / `applyEntityState` / `hasEntityState`. |
| cpp:HE::api::save::hasEntityState (EngineApi.h 2611-3045) | hasEntityState(uuid: String) -> bool | Engine::Storage::SaveGame::hasEntityState | hasEntityState(entity: Entity) -> bool | Has Saved State | merge (done, step 10) | Duplicate; merge into the same function. |
| cpp:HE::api::save::setDefaultTemplate (EngineApi.h 2611-3045) | setDefaultTemplate(String) -> void | (internal) | stays HE::save::setDefaultTemplate | - | remove | Duplicate of the internal row above. |
| cpp:HE::api::save::defaultTemplate (EngineApi.h 2611-3045) | defaultTemplate() -> String | (internal) | stays HE::save::defaultTemplate | - | remove | Duplicate. |
| cpp:HE::api::save::setPlayMode (EngineApi.h 2611-3045) | setPlayMode(bool) -> void | (internal) | stays HE::save::setPlayMode | - | remove | Duplicate. |
| cpp:HE::api::save::inPlayMode (EngineApi.h 2611-3045) | inPlayMode() -> bool | (internal) | stays HE::save::inPlayMode | - | remove | Duplicate. |
| cabi:HeSaveServices.create | create(host, id) -> bool | Engine::Storage::SaveGame::create | create(id: String) -> bool | - | merge (done, item 13) | C ABI removed; merge into create. |
| cabi:HeSaveServices.load | load(host, id) -> bool | Engine::Storage::SaveGame::load | load(id: String) -> bool | - | merge (done, item 13) | merge into load. |
| cabi:HeSaveServices.write | write(host) -> bool | Engine::Storage::SaveGame::write | write() -> bool | - | merge (done, item 13) | merge into write. |
| cabi:HeSaveServices.close | close(host) -> void | Engine::Storage::SaveGame::close | close() -> void | - | merge (done, item 13) | merge into close. |
| cabi:HeSaveServices.exists | exists(host, id) -> bool | Engine::Storage::SaveGame::exists | exists(id: String) -> bool | - | merge (done, item 13) | merge into exists. |
| cabi:HeSaveServices.removeSave | removeSave(host, id) -> bool | Engine::Storage::SaveGame::remove | remove(id: String) -> bool | - | merge (done, item 13) | merge into remove. |
| cabi:HeSaveServices.activeId | activeId(host, buf, cap) -> int | Engine::Storage::SaveGame::activeId | activeId() -> String | - | merge (done, item 13) | Buffer protocol gone. merge into activeId. |
| cabi:HeSaveServices.listIds | listIds(host, buf, cap) -> int | Engine::Storage::SaveGame::list | list() -> String[] | - | merge (done, item 13) | merge into list (name `list`, not `listIds`). |
| cabi:HeSaveServices.fields | fields(host, buf, cap) -> int | Engine::Storage::SaveGame::fields | fields() -> String[] | - | merge (done, item 13) | merge into fields. |
| cabi:HeSaveServices.setNumber | setNumber(host, field, v: float) -> bool | Engine::Storage::SaveGame::setNumber | setNumber(field: String, value: float) -> bool | - | merge (done, item 13) | merge into setNumber. |
| cabi:HeSaveServices.getNumber | getNumber(host, field, def: float) -> float | Engine::Storage::SaveGame::number | number(field: String, fallback: float) -> float | - | merge (done, item 13) | merge into number. |
| cabi:HeSaveServices.setString | setString(host, field, v) -> bool | Engine::Storage::SaveGame::setString | setString(field: String, value: String) -> bool | - | merge (done, item 13) | merge into setString. |
| cabi:HeSaveServices.getString | getString(host, field, buf, cap) -> int | Engine::Storage::SaveGame::string | string(field: String, fallback: String) -> String | - | merge (done, item 13) | C ABI had no default; fallback is the registry behavior. merge into string. |
| cabi:HeSaveServices.setBool | setBool(host, field, v) -> bool | Engine::Storage::SaveGame::setBool | setBool(field: String, value: bool) -> bool | - | merge (done, item 13) | merge into setBool. |
| cabi:HeSaveServices.getBool | getBool(host, field, def) -> bool | Engine::Storage::SaveGame::boolean | boolean(field: String, fallback: bool) -> bool | - | merge (done, item 13) | merge into boolean. |
| cabi:HeSaveServices.setStructJson | setStructJson(host, field, json) -> bool | Engine::Storage::SaveGame::setStruct | setStruct(field: String, value: Json) -> bool | - | merge (done, item 13) | merge into setStruct. |
| cabi:HeSaveServices.getStructJson | getStructJson(host, field, buf, cap) -> int | Engine::Storage::SaveGame::structValue | structValue(field: String) -> Json | - | merge (done, item 13) | merge into structValue. |
| cabi:HeSaveServices.entitySaveState | entitySaveState(host, entity: u32) -> bool | Engine::Storage::SaveGame::saveEntityState | saveEntityState(entity: Entity) -> bool | Save Entity State | keep (done, item 13) | Survivor of the registry `entity.saveState` family (SaveStateComponent). Play-mode and active-save gated. Owner of the registry row `entity.saveState` should point here (or keep it in World::Entity delegating to this). |
| cabi:HeSaveServices.entityHasSavedState | entityHasSavedState(host, entity: u32) -> bool | Engine::Storage::SaveGame::hasEntityState | hasEntityState(entity: Entity) -> bool | Has Saved State | merge (done, item 13) | merge into hasEntityState (same function as the cpp rows). |
| cabi:HeSaveServices.entityApplySavedState | entityApplySavedState(host, entity: u32) -> bool | Engine::Storage::SaveGame::applyEntityState | applyEntityState(entity: Entity) -> bool | Apply Saved State | keep (done, item 13) | Survivor of `entity.applySavedState`. Not the internal HE::entity::applyState. |
| cabi:he::save::available | available() -> bool | (removed) | - | - | remove (done, item 13) | No injected table any more; same for every he::<ns>::available(). |
| cabi:he::save::create | create(id) -> bool | Engine::Storage::SaveGame::create | create(id: String) -> bool | - | merge (done, item 13) | C++ wrapper over the removed C ABI; merge into create. |
| cabi:he::save::load | load(id) -> bool | Engine::Storage::SaveGame::load | load(id: String) -> bool | - | merge (done, item 13) | merge into load. |
| cabi:he::save::write | write() -> bool | Engine::Storage::SaveGame::write | write() -> bool | - | merge (done, item 13) | merge into write. |
| cabi:he::save::close | close() -> void | Engine::Storage::SaveGame::close | close() -> void | - | merge (done, item 13) | merge into close. |
| cabi:he::save::exists | exists(id) -> bool | Engine::Storage::SaveGame::exists | exists(id: String) -> bool | - | merge (done, item 13) | merge into exists. |
| cabi:he::save::remove | remove(id) -> bool | Engine::Storage::SaveGame::remove | remove(id: String) -> bool | - | merge (done, item 13) | merge into remove. |
| cabi:he::save::activeId | activeId() -> String | Engine::Storage::SaveGame::activeId | activeId() -> String | - | merge (done, item 13) | merge into activeId. |
| cabi:he::save::list | list() -> List<String> | Engine::Storage::SaveGame::list | list() -> String[] | - | merge (done, item 13) | merge into list. |
| cabi:he::save::fields | fields() -> List<String> | Engine::Storage::SaveGame::fields | fields() -> String[] | - | merge (done, item 13) | merge into fields. |
| cabi:he::save::setNumber | setNumber(field, v: float) -> bool | Engine::Storage::SaveGame::setNumber | setNumber(field: String, value: float) -> bool | - | merge (done, item 13) | merge into setNumber. |
| cabi:he::save::getNumber | getNumber(field, def = 0) -> float | Engine::Storage::SaveGame::number | number(field: String, fallback: float) -> float | - | merge (done, item 13) | merge into number. |
| cabi:he::save::setString | setString(field, v) -> bool | Engine::Storage::SaveGame::setString | setString(field: String, value: String) -> bool | - | merge (done, item 13) | merge into setString. |
| cabi:he::save::getString | getString(field) -> String | Engine::Storage::SaveGame::string | string(field: String, fallback: String) -> String | - | merge (done, item 13) | merge into string. |
| cabi:he::save::setBool | setBool(field, v) -> bool | Engine::Storage::SaveGame::setBool | setBool(field: String, value: bool) -> bool | - | merge (done, item 13) | merge into setBool. |
| cabi:he::save::getBool | getBool(field, def = false) -> bool | Engine::Storage::SaveGame::boolean | boolean(field: String, fallback: bool) -> bool | - | merge (done, item 13) | merge into boolean. |
| cabi:he::save::setStructJson | setStructJson(field, json) -> bool | Engine::Storage::SaveGame::setStruct | setStruct(field: String, value: Json) -> bool | - | merge (done, item 13) | merge into setStruct. |
| cabi:he::save::getStructJson | getStructJson(field) -> String | Engine::Storage::SaveGame::structValue | structValue(field: String) -> Json | - | merge (done, item 13) | merge into structValue. |

### Handle over the active document (owner: add it)

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| new:Engine::Storage::SaveGame::Save | - | Engine::Storage::SaveGame::Save | SaveGame::create(id) / load(id) -> Save   (handle; invalid on failure) | Create Save / Load Save | new (owner) (done, step 10) | The examples read `auto save = SaveGame::load("main"); save.number("highScore")`. The handle refers to the one active document (there is still exactly one at a time, so a handle from an older `create`/`load` goes invalid). Today `create`/`load` return bool: keep `isValid()` for the old bool meaning. Wraps `HE::api::save::*` (the same functions the static rows wrap). |
| new:Engine::Storage::SaveGame::Save::number | - | Engine::Storage::SaveGame::Save::number | Save.number(field: String, fallback: float = 0) -> float | (as the static row) | new (owner) (done, step 10) | Method form of the static `SaveGame::number`; same behaviour, receiver instead of the implicit active document. |
| new:Engine::Storage::SaveGame::Save::setNumber | - | Engine::Storage::SaveGame::Save::setNumber | Save.setNumber(field: String, value: float) -> bool | (as the static row) | new (owner) (done, step 10) | Method form of the static `SaveGame::setNumber`; same behaviour, receiver instead of the implicit active document. |
| new:Engine::Storage::SaveGame::Save::write | - | Engine::Storage::SaveGame::Save::write | Save.write() -> bool | (as the static row) | new (owner) (done, step 10) | Method form of the static `SaveGame::write`; same behaviour, receiver instead of the implicit active document. |
| new:Engine::Storage::SaveGame::Save::string | - | Engine::Storage::SaveGame::Save::string | Save.string(field: String, fallback: String = "") -> String | (as the static row) | new (owner) (done, step 10) | Method form of the static `SaveGame::string`; same behaviour, receiver instead of the implicit active document. |
| new:Engine::Storage::SaveGame::Save::setString | - | Engine::Storage::SaveGame::Save::setString | Save.setString(field: String, value: String) -> bool | (as the static row) | new (owner) (done, step 10) | Method form of the static `SaveGame::setString`; same behaviour, receiver instead of the implicit active document. |
| new:Engine::Storage::SaveGame::Save::close | - | Engine::Storage::SaveGame::Save::close | Save.close() -> void | (as the static row) | new (owner) (done, step 10) | Method form of the static `SaveGame::close`; same behaviour, receiver instead of the implicit active document. |

## Moved to other modules

| Old id | Current signature | Target | Notes |
|---|---|---|---|
| cpp:HE::api::settings::load | load() -> bool (reads prefs key "settings", sanitizes, applies) | (removed) | loadSettings is removed: Engine::Settings loads automatically at start. `save` / `reset` become Engine::Settings::save() / reset() (moved to Settings). Persistence uses Storage::Prefs internally; Prefs is not the owner, it only provides the storage. |

## New enums

- EntityStateParts (HE-internal bit flags, replaces anonymous kStateWorld=1 / kStateScript=2 / kStateAll=3): World, Script, All.
- No public enums in Storage: no closed string/int sets exist. Candidate only: FileChange {Created, Removed, Modified} for onFileChanged if the watcher can tell (not verified).

New handle types: `FileSystem::FileWatch` (`isValid()`, `stop()`), `Database::Connection` (`isValid()`, `close()`, `execute()`, `query()`, `changes()`, `lastInsertId()`, `lastError()`).

## Handles (member functions)

Free functions stay; methods are the second door in.

- **FileWatch**: `watch.isValid()`, `watch.stop()` ⇐ `FileSystem::FileWatch::stop(handle)`; returned by `FileSystem::watch(path)`.
- **Connection**: `db.isValid()`, `db.close()`, `db.execute(sql, params)`, `db.query(sql, params)`, `db.changes()`, `db.lastInsertId()`, `db.lastError()` ⇐ `Database::Connection::*(handle, ...)`; returned by `Database::open(path)`.
- **Entity**: `entity.saveState()` ⇐ `SaveGame::saveEntityState(entity)`; `entity.applySavedState()` ⇐ `SaveGame::applyEntityState(entity)`; `entity.hasSavedState()` ⇐ `SaveGame::hasEntityState(entity)`.
- **Save** (owner: add): `SaveGame::create/load` return a `Save` handle with `number`, `setNumber`, `string`, `setString`, `write`, `close`; the static functions stay as the shortcut for the active document (`SaveGame::setNumber(field, v)`).

## Open questions for the owner

None. Former questions 1-8 are decided as recommended (`Connection` stays, `lastInsertId` is double, getter names `string`/`boolean`/`structValue`, `onFileChanged` stays under FileSystem, Entity methods delegate to SaveGame, Entity-keyed raw state is internal, native tables in Lua/Python, `vec3`/enum accessors added). Question 9 was answered by the owner (80): `Prefs::save()` plus a 2 s interval flush.
