# Engine::World — API inventory (Thema 360)

Module `World`: levels and zones, entities, transforms, cell streaming, water, weather, plus two submodules proposed below (`Environment`, `Trails`). C++ is `Engine::World::<Submodule>::fn`, header `<Engine/World/<Submodule>.h>`, Lua/Python `horizon.world.<submodule>.fn`.

Conventions applied across this module: entities are `Entity`, never `int`; getters are plain nouns or `is`/`has` (no `get`); horizontal world positions are `Vec2` (x = world X, y = world Z); rotation is local Euler degrees `Vec3`; positions paired with an entity are LOCAL unless named `world…`; closed int/string sets are enums; handles are small value types (`Zone`, `StreamingPin`, `WaterBody`, `Object`) with `isValid()`, and each handle also gets member functions (see "Handles (member functions)"). Lua/Python flat shims (`horizon.getPosition` etc.), the C ABI and the `ScriptApi` layer are merged into the registry survivors; `HE::` helpers stay internal. HorizonCode display names may keep "Get X"/"Set X"; the flat HC menu keeps its disambiguating names.

## Level

Level loading and additive zones. `Zone` (`Engine::World::Level::Zone`) is a handle wrapping the old int zone id: `isValid()`, `setVisible(bool)`, `unload()`, `position()`, `setPosition(Vec3)`, `level()`. All load/zone calls are deferred requests executed by the app at end of frame (ordering inside one exec chain is preserved; getters right after a setter still see the old value).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| scene.load | load(scene: String, hidden: Bool) -> void; exec | Engine::World::Level::load | load(level: Asset<Level>, hidden: bool = false) -> void | Load Level | keep | Deferred. hidden=true preloads invisibly; present with activatePending(). |
| scene.loadAdditive | loadAdditive(scene: String, hidden: Bool, position: Color[sic, read with aV3]) -> zone: Int; exec | Engine::World::Level::loadAdditive | loadAdditive(level: Asset<Level>, hidden: bool = false, position: Vec3 = 0) -> Zone | Load Level Additive | keep | Registry bug: position was declared P::Color but read with aV3; Vec3 is correct. Zone ids come from a never-reused counter starting at 1. |
| scene.unloadZone | unloadZone(zone: Int) -> void; exec | Engine::World::Level::Zone::unload | unload() -> void (Zone method) | Unload Zone | rename | Free-function form unloadZone(zone) not kept. |
| scene.activate | activate() -> void; exec | Engine::World::Level::activatePending | activatePending() -> void | Activate Loaded Level | rename | Pairs with hasPendingLevel (the old id scene.hasPendingLevel is kept as it is). |
| scene.hasPendingLevel | hasPendingLevel() -> pending: Bool; pure | Engine::World::Level::hasPendingLevel | hasPendingLevel() -> bool | Has Pending Level | keep | Already has-style. HC label now says "Level" too (R3). |
| scene.showZone | showZone(zone: Int) -> void; exec | Engine::World::Level::Zone::setVisible | setVisible(visible: bool) -> void (Zone method) | Show Zone | merge | merge into Engine::World::Level::Zone::setVisible (visible=true). HC may keep Show Zone / Hide Zone nodes backed by setVisible. |
| scene.hideZone | hideZone(zone: Int) -> void; exec | Engine::World::Level::Zone::setVisible | setVisible(visible: bool) -> void (Zone method) | Hide Zone | merge | merge into Engine::World::Level::Zone::setVisible (visible=false). |
| scene.zonePosition | zonePosition(zone: Int) -> position: Vec3; pure | Engine::World::Level::Zone::position | position() -> Vec3 (Zone method) | Get Zone Position | rename | Zone root local position. Reads current state, so right after setPosition in the same chain it returns the old value. |
| scene.setZonePosition | setZonePosition(zone: Int, position: Vec3) -> void; exec (cppCall requestZonePosition) | Engine::World::Level::Zone::setPosition | setPosition(position: Vec3) -> void (Zone method) | Set Zone Position | rename | Queued. Name mismatch with requestZonePosition disappears. Rebuilds physics for zone entities (dynamic velocity dropped). |
| scene.zoneScene | zoneScene(zone: Int) -> scene: String; pure | Engine::World::Level::Zone::level | level() -> Asset<Level> (Zone method) | Get Zone Level | rename | Level the zone was loaded from. |
| scene.loadedZones | loadedZones() -> zones: Int[]; pure | Engine::World::Level::loadedZones | loadedZones() -> Zone[] | Loaded Zones | keep | |
| scene.available | available() -> scenes: String[]; pure (cppCall availableScenes) | Engine::World::Level::available | available() -> Asset<Level>[] | Available Levels | rename | Shipped builds read the packed index; dev builds scan *.hescene (the file extension is not a name and stays). Empty without content manager. |
| cpp:HE::api::scene::setZoneVisible | setZoneVisible(c: Ctx&, zone: int, visible: bool) -> void (immediate) | Engine::World::Level::Zone::setVisible | setVisible(visible: bool) -> void (Zone method) | - | merge | merge into Engine::World::Level::Zone::setVisible; the immediate variant becomes the app-side executor (HE:: internal). |
| cpp:HE::api::scene::requestZoneVisible | requestZoneVisible(zone: int, visible: bool) -> void (queued) | Engine::World::Level::Zone::setVisible | setVisible(visible: bool) -> void (Zone method) | - | merge | merge into Engine::World::Level::Zone::setVisible; the public call is always queued. |
| cpp:HE::api::scene::takeRequests | takeRequests() -> std::vector<Request> | (internal) | HE:: internal | - | remove | App plumbing. Request, RequestKind {Switch, Additive, UnloadZone, Activate, ZoneVisible, ZonePosition}, noteZoneLoaded/Unloaded, clearZones, zoneInfo, notePendingLevel, kSceneIndexEntry (internal, name unchanged) move to HE:: internal. |
| cpp:HE::api::scene::setZoneVisible | setZoneVisible(Ctx&, zone: int, visible: bool) -> void (direct, flips meshes) | Engine::World::Level::Zone::setVisible | setVisible(visible: bool) -> void (Zone method) | Show Zone / Hide Zone | rename | SURVIVOR of the show/hide/setZoneVisible/requestZoneVisible family. Queued so it orders after a same-frame loadAdditive. |
| cpp:HE::api::scene::requestZoneVisible | requestZoneVisible(zone: int, visible: bool) -> void | Engine::World::Level::Zone::setVisible | setVisible(visible: bool) -> void (Zone method) | - | merge | merge into Engine::World::Level::Zone::setVisible (duplicate of the row above; Zone is a Level handle, not Streaming). |
| cpp:HE::api::scene::requestZonePosition | requestZonePosition(zone: int, p: const vec3&) -> void | Engine::World::Level::Zone::setPosition | setPosition(position: Vec3) -> void (Zone method) | - | merge | merge into Engine::World::Level::Zone::setPosition; the direct variant is the HE:: internal executor. |
| cpp:HE::api::scene::showZone | showZone(zone: int) -> void | Engine::World::Level::Zone::setVisible | setVisible(visible: bool) -> void (Zone method) | Show Zone | merge | merge into Engine::World::Level::Zone::setVisible(true). |
| cpp:HE::api::scene::takeRequests | takeRequests() -> std::vector<Request> | (internal) | HE:: internal | - | remove | Same as above. |
| cpp:HE::api::scene::zoneInfo | zoneInfo(zone: int) -> const ZoneInfo* | (internal) | HE:: internal | - | remove | Raw pointer, not scriptable. Zone::entities() / Zone::root() could be added later if wanted (not proposed). |

## Entity

Entity lifecycle, lookup, visibility, object (HorizonCode class instance) mapping and per-entity save state. `Entity` is a uint32 handle, 0/null = none. `Object` is a distinct handle for HorizonCode instances (an object ref read as Int comes through as 0, so it must not alias Entity). Free functions take `entity` first; the `Entity` handle also exposes them as methods (R5).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| entity.getName | getName(entity: Int) -> name: String; pure | Engine::World::Entity::name | name(entity: Entity) -> String | Get Name | rename | Empty string for an invalid entity or no world. |
| entity.spawn | spawn(parent: Int, name: String) -> entity: Int; exec | Engine::World::Entity::spawn | spawn(parent: Entity, name: String = "Entity") -> Entity | Spawn Entity | keep | Bare entity (name + transform). Null parent = root; empty name becomes "Entity" (default from the Lua/Python shims). Returns null Entity on failure. |
| entity.destroy | destroy(entity: Int) -> void; exec | Engine::World::Entity::destroy | destroy(entity: Entity) -> void | Destroy Entity | keep | Removes entity and children; held ids become invalid. |
| entity.spawnClass | spawnClass(class: String, x, y, z: Float) -> entity: Int; exec | Engine::World::Entity::spawnClass | spawnClass(cls: Asset<Class>, position: Vec3) -> Entity | Spawn Class | keep | World-space position; the class keeps its authored rotation. `class` is a keyword in C++/Python, hence `cls`. Returns null Entity (and logs) for unknown class or non-Entity class. |
| entity.spawnClassRotated | spawnClassRotated(class: String, x, y, z, rx, ry, rz: Float) -> entity: Int; exec | Engine::World::Entity::spawnClass | spawnClass(cls: Asset<Class>, position: Vec3, rotation: Vec3) -> Entity | Spawn Class Rotated | merge | merge into Engine::World::Entity::spawnClass as the overload with `rotation` (Euler degrees). The no-rotation overload means "as authored", not (0,0,0), so it stays an overload, not a default argument. HC keeps both nodes. |
| entity.destroyObject | destroyObject(object: Ref) -> void; exec | Engine::World::Entity::destroy | destroy(object: Object) -> void | Destroy Object (Ref) | merge | merge into Engine::World::Entity::destroy as the Object overload (destroys instance + entity + physics bodies). |
| entity.self | self() -> entity: Int; pure | Engine::World::Entity::self | self() -> Entity | Self Entity | keep | Null in graphs with no entity (Game Instance, unattached widget). |
| entity.selfObject | selfObject() -> object: Ref; pure | Engine::World::Entity::selfObject | selfObject() -> Object | Self Object | keep | = object(self()), NOT the caller's own instance (animator sync graph: the character it animates). |
| entity.instance | instance(entity: Int) -> object: Ref; pure | Engine::World::Entity::object | object(entity: Entity) -> Object | Get Object Of Entity | rename | Inverse of owner. Null Object if the entity has no class. |
| entity.owned | owned(object: Ref) -> entity: Int; pure | Engine::World::Entity::owner | owner(object: Object) -> Entity | Get Owning Entity | rename | "owned" was misleading. |
| entity.findByName | findByName(name: String) -> entity: Int; pure | Engine::World::Entity::findByName | findByName(name: String) -> Entity | Find By Name | keep | Exact, case-sensitive, first match, linear scan (not per frame). Null Entity on miss (was 0). SURVIVOR for the C ABI duplicates. |
| entity.exists | exists(entity: Int) -> exists: Bool; pure | Engine::World::Entity::isValid | isValid(entity: Entity) -> bool | Entity Exists | rename | is-style. Null returns false; stale ids answered by version. |
| entity.setVisible | setVisible(entity: Int, visible: Bool) -> void; exec | Engine::World::Entity::setVisible | setVisible(entity: Entity, visible: bool) -> void | Set Entity Visible | keep | Flips every renderable component; same function as the Outliner eye. |
| entity.saveState | saveState(entity: Int) -> ok: Bool; exec | Engine::World::Entity::saveState | saveState(entity: Entity) -> bool | Save Entity State | keep | Needs play mode, active save and an enabled SaveStateComponent; fails loud. Log text must drop the old save.create/load names. Candidate for Storage::SaveGame (open question). |
| entity.hasSavedState | hasSavedState(entity: Int) -> has: Bool; pure | Engine::World::Entity::hasSavedState | hasSavedState(entity: Entity) -> bool | Has Saved State | keep | Only needs the entity UUID and an active save. |
| entity.applySavedState | applySavedState(entity: Int) -> ok: Bool; exec | Engine::World::Entity::applySavedState | applySavedState(entity: Entity) -> bool | Apply Saved State | keep | Partial apply, physics velocity reset. False if no saved state. |
| entity.getVisible | getVisible(entity: Int) -> visible: Bool; pure | Engine::World::Entity::isVisible | isVisible(entity: Entity) -> bool | Get Entity Visible | rename | True for an invalid entity or one with nothing to draw; mixed state counts as visible. |
| cpp:HE::api::entity::stateOf | std::string stateOf(Ctx&, Entity) -> JSON; no row | (internal) | HE:: internal | - | remove | Only used by HE::CellRuntime/CellState. Not script-facing, so no Engine:: path; moves to an HE:: internal helper. |
| cpp:HE::api::entity::applyState | bool applyState(Ctx&, Entity, text: String, parts: uint8_t = kStateAll); no row | (internal) | HE:: internal | - | remove | Same. The anonymous enum kStateWorld=1/kStateScript=2/kStateAll=3 becomes an internal flag enum EntityStateParts {World, Script, All}. |
| lua:getName | horizon.getName(id: int) -> string | Engine::World::Entity::name | name(entity: Entity) -> String | - | merge | merge into Engine::World::Entity::name. |
| lua:spawn | horizon.spawn(parentId: int, name: string='Entity') -> int | Engine::World::Entity::spawn | spawn(parent: Entity, name: String = "Entity") -> Entity | - | merge | merge into Engine::World::Entity::spawn; keeps the default name. |
| lua:destroy | horizon.destroy(id: int) -> void | Engine::World::Entity::destroy | destroy(entity: Entity) -> void | - | merge | merge into Engine::World::Entity::destroy. |
| lua:getName | horizon.getName(entityId: int) -> string | Engine::World::Entity::name | name(entity: Entity) -> String | - | merge | merge into Engine::World::Entity::name (duplicate of the Lua flat shim above, other slice). |
| lua:spawn | horizon.spawn(parentId: int, name?: string='Entity') -> int | Engine::World::Entity::spawn | spawn(parent: Entity, name: String = "Entity") -> Entity | - | merge | merge into Engine::World::Entity::spawn. |
| lua:destroy | horizon.destroy(entityId: int) -> void | Engine::World::Entity::destroy | destroy(entity: Entity) -> void | - | merge | merge into Engine::World::Entity::destroy. |
| python:getName | getName(entity: long) -> str | Engine::World::Entity::name | name(entity: Entity) -> String | - | merge | merge into Engine::World::Entity::name. |
| python:spawn | spawn(parent: long, name: str = "Entity") -> long | Engine::World::Entity::spawn | spawn(parent: Entity, name: String = "Entity") -> Entity | - | merge | merge into Engine::World::Entity::spawn. |
| python:destroy | destroy(entity: long) -> None | Engine::World::Entity::destroy | destroy(entity: Entity) -> void | - | merge | merge into Engine::World::Entity::destroy. |
| python:getName | getName(entity: int) -> str | Engine::World::Entity::name | name(entity: Entity) -> String | - | merge | merge into Engine::World::Entity::name. |
| python:spawn | spawn(parent: int, name: str = "Entity") -> int | Engine::World::Entity::spawn | spawn(parent: Entity, name: String = "Entity") -> Entity | - | merge | merge into Engine::World::Entity::spawn. |
| python:destroy | destroy(entity: int) -> None | Engine::World::Entity::destroy | destroy(entity: Entity) -> void | - | merge | merge into Engine::World::Entity::destroy. |
| cabi:HeSaveServices.findEntityByName | findEntityByName(host, name) -> uint32_t (0 = none) | Engine::World::Entity::findByName | findByName(name: String) -> Entity | - | merge | merge into Engine::World::Entity::findByName. C ABI removed. |
| cabi:he::entity::findByName | findByName(name) -> uint32_t | Engine::World::Entity::findByName | findByName(name: String) -> Entity | - | merge | merge into Engine::World::Entity::findByName. |
| cabi:he::entity::saveState | saveState(entity: uint32_t) -> bool | Engine::World::Entity::saveState | saveState(entity: Entity) -> bool | - | merge | merge into Engine::World::Entity::saveState (registry mirror entity.saveState exists). C ABI removed. |
| cabi:he::entity::hasSavedState | hasSavedState(entity: uint32_t) -> bool | Engine::World::Entity::hasSavedState | hasSavedState(entity: Entity) -> bool | - | merge | merge into Engine::World::Entity::hasSavedState. |
| cabi:he::entity::applySavedState | applySavedState(entity: uint32_t) -> bool | Engine::World::Entity::applySavedState | applySavedState(entity: Entity) -> bool | - | merge | merge into Engine::World::Entity::applySavedState. |
| cpp:ScriptApi::getName | getName(world, entityId: uint32_t) -> std::string | Engine::World::Entity::name | name(entity: Entity) -> String | - | merge | merge into Engine::World::Entity::name; ScriptApi stays as the HE:: internal implementation, world comes from the scope. |
| cpp:ScriptApi::spawn | spawn(world, parentId, name) -> uint32_t | Engine::World::Entity::spawn | spawn(parent: Entity, name: String = "Entity") -> Entity | - | merge | merge into Engine::World::Entity::spawn (internal implementation). |
| cpp:ScriptApi::destroy | destroy(world, entityId) -> void | Engine::World::Entity::destroy | destroy(entity: Entity) -> void | - | merge | merge into Engine::World::Entity::destroy (internal implementation). No-op for invalid entity. |

## Transform

Local/world pose of an entity. `position`/`rotation`/`scale` are LOCAL (offset from parent; rotation is Euler degrees, X pitch, Y yaw, Z roll). Only `worldPosition`/`setWorldPosition` are world space; there is no world rotation/scale yet. Setters teleport physics bodies (position/rotation setters keep velocity). Implementations must keep the `HE::uncookEntity` step before writing.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| entity.distance | distance(a: Int, b: Int) -> distance: Float; pure | Engine::World::Transform::distance | distance(a: Entity, b: Entity) -> float | Distance Between Entities | keep | Moved from Entity: world-position metric. Returns -1 without a world (magic value; open question). Overlaps Core::Math vector distance of two worldPosition values; kept as the entity convenience. |
| transform.getPosition | getPosition(entity: Int) -> position: Vec3; pure | Engine::World::Transform::position | position(entity: Entity) -> Vec3 | Get Position | rename | Local metres. |
| transform.setPosition | setPosition(entity: Int, position: Vec3) -> void; exec | Engine::World::Transform::setPosition | setPosition(entity: Entity, position: Vec3) -> void | Set Position | keep | Local; teleports physics (velocity kept), no collision sweep (use Gameplay::Locomotion move for characters). |
| transform.getRotation | getRotation(entity: Int) -> rotation: Vec3; pure | Engine::World::Transform::rotation | rotation(entity: Entity) -> Vec3 | Get Rotation | rename | Local Euler degrees. |
| transform.setRotation | setRotation(entity: Int, rotation: Vec3) -> void; exec | Engine::World::Transform::setRotation | setRotation(entity: Entity, rotation: Vec3) -> void | Set Rotation | keep | Local Euler degrees; the caller's triple is restored so rotation() returns exactly what was set. |
| transform.getScale | getScale(entity: Int) -> scale: Vec3; pure | Engine::World::Transform::scale | scale(entity: Entity) -> Vec3 | Get Scale | rename | Local; default (1,1,1). |
| transform.setScale | setScale(entity: Int, scale: Vec3) -> void; exec | Engine::World::Transform::setScale | setScale(entity: Entity, scale: Vec3) -> void | Set Scale | keep | Physics collider follows scale only approximately. |
| transform.getWorldPosition | getWorldPosition(entity: Int) -> position: Vec3; pure | Engine::World::Transform::worldPosition | worldPosition(entity: Entity) -> Vec3 | Get World Position | rename | Composed from the parent chain at call time (not the one-frame-stale worldMatrix). |
| transform.setWorldPosition | setWorldPosition(entity: Int, position: Vec3) -> void; exec | Engine::World::Transform::setWorldPosition | setWorldPosition(entity: Entity, position: Vec3) -> void | Set World Position | keep | Converts through parents; passes the world position straight to physics. |
| lua:getPosition | horizon.getPosition(id: int) -> x,y,z | Engine::World::Transform::position | position(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::position. |
| lua:setPosition | horizon.setPosition(id: int, x,y,z: number) -> void | Engine::World::Transform::setPosition | setPosition(entity: Entity, position: Vec3) -> void | - | merge | merge into Engine::World::Transform::setPosition. Lua reads a Vec3 as three numbers, so the call shape (e, x, y, z) stays. |
| lua:getRotation | horizon.getRotation(id: int) -> x,y,z | Engine::World::Transform::rotation | rotation(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::rotation. |
| lua:setRotation | horizon.setRotation(id: int, x,y,z: number) -> void | Engine::World::Transform::setRotation | setRotation(entity: Entity, rotation: Vec3) -> void | - | merge | merge into Engine::World::Transform::setRotation. |
| lua:getScale | horizon.getScale(id: int) -> x,y,z | Engine::World::Transform::scale | scale(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::scale. |
| lua:setScale | horizon.setScale(id: int, x,y,z: number) -> void | Engine::World::Transform::setScale | setScale(entity: Entity, scale: Vec3) -> void | - | merge | merge into Engine::World::Transform::setScale. Flat shim bypassed HE::api; survivor uses the registry path. |
| lua:getPosition | horizon.getPosition(entityId: int) -> x,y,z | Engine::World::Transform::position | position(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::position. |
| lua:setPosition | horizon.setPosition(entityId: int, x,y,z: number) -> void | Engine::World::Transform::setPosition | setPosition(entity: Entity, position: Vec3) -> void | - | merge | merge into Engine::World::Transform::setPosition. |
| lua:getRotation | horizon.getRotation(entityId: int) -> x,y,z | Engine::World::Transform::rotation | rotation(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::rotation. |
| lua:setRotation | horizon.setRotation(entityId: int, x,y,z: number) -> void | Engine::World::Transform::setRotation | setRotation(entity: Entity, rotation: Vec3) -> void | - | merge | merge into Engine::World::Transform::setRotation. |
| lua:getScale | horizon.getScale(entityId: int) -> x,y,z | Engine::World::Transform::scale | scale(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::scale. |
| lua:setScale | horizon.setScale(entityId: int, x,y,z: number) -> void | Engine::World::Transform::setScale | setScale(entity: Entity, scale: Vec3) -> void | - | merge | merge into Engine::World::Transform::setScale. |
| python:getPosition | getPosition(entity: long) -> (x,y,z) | Engine::World::Transform::position | position(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::position. |
| python:setPosition | setPosition(entity: long, x,y,z: float) -> None | Engine::World::Transform::setPosition | setPosition(entity: Entity, position: Vec3) -> void | - | merge | merge into Engine::World::Transform::setPosition. x,y,z collapse to one Vec3 (Python passes a 3-sequence). |
| python:getRotation | getRotation(entity: long) -> (x,y,z) | Engine::World::Transform::rotation | rotation(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::rotation. |
| python:setRotation | setRotation(entity: long, x,y,z: float) -> None | Engine::World::Transform::setRotation | setRotation(entity: Entity, rotation: Vec3) -> void | - | merge | merge into Engine::World::Transform::setRotation. |
| python:getScale | getScale(entity: long) -> (x,y,z) | Engine::World::Transform::scale | scale(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::scale. |
| python:setScale | setScale(entity: long, x,y,z: float) -> None | Engine::World::Transform::setScale | setScale(entity: Entity, scale: Vec3) -> void | - | merge | merge into Engine::World::Transform::setScale. Flat shim bypassed HE::api; survivor must use the HE:: path. |
| python:getPosition | getPosition(entity: int) -> (x,y,z) | Engine::World::Transform::position | position(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::position. |
| python:setPosition | setPosition(entity: int, x,y,z: float) -> None | Engine::World::Transform::setPosition | setPosition(entity: Entity, position: Vec3) -> void | - | merge | merge into Engine::World::Transform::setPosition. |
| python:getRotation | getRotation(entity: int) -> (x,y,z) | Engine::World::Transform::rotation | rotation(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::rotation. |
| python:setRotation | setRotation(entity: int, x,y,z: float) -> None | Engine::World::Transform::setRotation | setRotation(entity: Entity, rotation: Vec3) -> void | - | merge | merge into Engine::World::Transform::setRotation. |
| python:getScale | getScale(entity: int) -> (x,y,z) | Engine::World::Transform::scale | scale(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::scale. |
| python:setScale | setScale(entity: int, x,y,z: float) -> None | Engine::World::Transform::setScale | setScale(entity: Entity, scale: Vec3) -> void | - | merge | merge into Engine::World::Transform::setScale. |
| cpp:ScriptApi::getPosition | getPosition(world, entityId) -> vec3 | Engine::World::Transform::position | position(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::position (internal implementation; local, 0 if invalid). |
| cpp:ScriptApi::setPosition | setPosition(world, entityId, p) -> void | Engine::World::Transform::setPosition | setPosition(entity: Entity, position: Vec3) -> void | - | merge | merge into Engine::World::Transform::setPosition; keep transformForWrite (uncook + dirty). |
| cpp:ScriptApi::getRotation | getRotation(world, entityId) -> vec3 | Engine::World::Transform::rotation | rotation(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::rotation (Euler degrees). |
| cpp:ScriptApi::setRotation | setRotation(world, entityId, r) -> void | Engine::World::Transform::setRotation | setRotation(entity: Entity, rotation: Vec3) -> void | - | merge | merge into Engine::World::Transform::setRotation; keep transformForWrite. |
| cpp:ScriptApi::getScale | getScale(world, entityId) -> vec3 | Engine::World::Transform::scale | scale(entity: Entity) -> Vec3 | - | merge | merge into Engine::World::Transform::scale; (1,1,1) for invalid. |
| cpp:ScriptApi::setScale | setScale(world, entityId, s) -> void | Engine::World::Transform::setScale | setScale(entity: Entity, scale: Vec3) -> void | - | merge | merge into Engine::World::Transform::setScale; keep transformForWrite. |

## Streaming

Cell streaming (`HE::CellRuntime`). Positions are world positions (floating origin added). `StreamingCell { int x; int z; bool exists; }` replaces the three loose results. `StreamingPin` is a handle (`unpin()`, `isValid()`) replacing the int pin handle; it is released automatically at game end or level change.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| streaming.cellAt | cellAt(position: Vec3) -> x: Int, z: Int, exists: Bool; pure | Engine::World::Streaming::cellAt | cellAt(position: Vec3) -> StreamingCell | Cell At | keep | Without an active streamer returns {0,0,false}, indistinguishable from a real cell (0,0) outside the manifest; check `exists`. |
| streaming.isLoaded | isLoaded(x: Int, z: Int) -> loaded: Bool; pure | Engine::World::Streaming::isLoaded | isLoaded(x: int, z: int) -> bool | Is Cell Loaded | keep | True only when the cell is fully built; false without a runtime. |
| streaming.isSettled | isSettled(position: Vec3, radius: Float) -> settled: Bool; pure | Engine::World::Streaming::isSettled | isSettled(position: Vec3, radius: float) -> bool | Is Area Settled | keep | TRUE when nothing streams (nothing to wait for). Use after teleports. |
| streaming.pin | pin(position: Vec3, radius: Float) -> handle: Int; exec | Engine::World::Streaming::pin | pin(position: Vec3, radius: float) -> StreamingPin | Pin Cells | keep | radius <= 0 uses the level load radius. Null pin when nothing streams. |
| streaming.unpin | unpin(handle: Int) -> ok: Bool; exec | Engine::World::Streaming::StreamingPin::unpin | unpin() -> bool (StreamingPin method) | Unpin Cells | rename | False if the pin is unknown. Optional C++ free form Streaming::unpin(StreamingPin). |
| cpp:HE::api::streaming::install | install(HE::CellRuntime*) -> void | (internal) | HE:: internal | - | remove | App hook. |
| cpp:HE::api::streaming::installed | installed() -> HE::CellRuntime* | (internal) | HE:: internal | - | remove | App accessor. |

## Water

Two families. Landscape-bound calls take `terrain: Entity` (a Terrain/Landscape entity) and a `WaterBody`; lake calls take the lake `spline: Entity`; the Thema 179 step-5 calls (`surfaceAt`, `depthAt`, `flowAt`, `submergedShare`, `buoyancy`, `disturb`; entry and exit arrive as the events `onEnterWater` / `onLeaveWater`) are world-space with no landscape handle. `WaterBody` is a value handle around the uint16 body id (0 = none, valid 1..65535, `isValid()`); it replaces the bare `int body` everywhere. Horizontal positions are `Vec2` (world X, Z); `level` is a WORLD height. Types: `WaterLevel { bool isWet; float level }`, `WaterSurface { bool isWet; float height }`.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| water.createLake | createLake(terrain: Int, spline: Int, level: Float, dig: Bool, depth: Float, bank: Float) -> body: Int; exec | Engine::World::Water::createLake | createLake(terrain: Entity, spline: Entity, level: float, dig: bool, depth: float, bank: float) -> WaterBody | Create Lake | keep | level = absolute world Y. Invalid WaterBody on failure (not a landscape, spline not closed with >= 3 points, already a lake, off landscape). |
| water.createLakeAtGround | createLakeAtGround(terrain: Int, spline: Int, above: Float, dig: Bool, depth: Float, bank: Float) -> body: Int; exec | Engine::World::Water::createLakeAtGround | createLakeAtGround(terrain: Entity, spline: Entity, above: float, dig: bool, depth: float, bank: float) -> WaterBody | Create Lake At Ground | keep | Level = lowest ground under the outline + above. Overlaps createLake; two functions kept for clarity (open question: merge with LakeLevelMode). |
| water.reshapeLake | reshapeLake(spline: Int) -> changed: Int; exec | Engine::World::Water::reshapeLake | reshapeLake(spline: Entity) -> int | Reshape Lake | keep | Changed cell count, -1 if not a lake. The world also does this each frame. |
| water.digLake | digLake(spline: Int, depth: Float, bank: Float) -> lowered: Int; exec | Engine::World::Water::digLake | digLake(spline: Entity, depth: float, bank: float) -> int | Dig Lake | keep | Lowered ground point count, -1 if not a lake; only lowers ground. |
| water.setLakeLevel | setLakeLevel(spline: Int, level: Float) -> ok: Bool; exec | Engine::World::Water::setLakeLevel | setLakeLevel(spline: Entity, level: float) -> bool | Set Lake Level | keep | World Y. No getter exists today; `lakeLevel(spline)` could be added (open question). |
| water.removeLake | removeLake(spline: Int) -> ok: Bool; exec | Engine::World::Water::removeLake | removeLake(spline: Entity) -> bool | Remove Lake | keep | Spline entity and dug ground stay. |
| water.convertToLake | convertToLake(terrain: Int, body: Int) -> spline: Int; exec | Engine::World::Water::convertToLake | convertToLake(terrain: Entity, body: WaterBody) -> Entity | Convert Pond To Lake | keep | Null Entity on failure (not a pond / too small / body outside 1..65535). |
| water.paint | paint(terrain: Int, x: Float, z: Float, radius: Float, falloff: Float) -> cells: Int; exec | Engine::World::Water::paint | paint(terrain: Entity, position: Vec2, radius: float, falloff: float) -> int | Paint Water | keep | One full-strength dab; returns changed cells. Shares dab() with erase; two functions kept (open question). |
| water.erase | erase(terrain: Int, x: Float, z: Float, radius: Float, falloff: Float) -> cells: Int; exec | Engine::World::Water::erase | erase(terrain: Entity, position: Vec2, radius: float, falloff: float) -> int | Erase Water | keep | Removes water from every body under the dab; lakes keep body + spline. |
| water.bodyAt | bodyAt(terrain: Int, x: Float, z: Float) -> body: Int; pure | Engine::World::Water::bodyAt | bodyAt(terrain: Entity, position: Vec2) -> WaterBody | Water Body At | keep | Invalid WaterBody = dry. Landscape-painted data; see levelAt/surfaceAt. |
| water.levelAt | levelAt(terrain: Int, x: Float, z: Float) -> wet: Bool, level: Float; pure | Engine::World::Water::levelAt | levelAt(terrain: Entity, position: Vec2) -> WaterLevel | Water Level At | keep | Landscape painted level; level is 0 when dry, read isWet first. Differs from surfaceAt (live world surface incl. waves, no terrain handle). |
| water.lakeBody | lakeBody(spline: Int) -> body: Int; pure | Engine::World::Water::lakeBody | lakeBody(spline: Entity) -> WaterBody | Get Lake Body | keep | Invalid if the spline is not a lake. Inverse of lakeSpline. |
| water.lakeSpline | lakeSpline(terrain: Int, body: Int) -> spline: Int; pure | Engine::World::Water::lakeSpline | lakeSpline(terrain: Entity, body: WaterBody) -> Entity | Get Lake Spline | keep | Null for painted ponds. |
| water.wetCells | wetCells(terrain: Int, body: Int) -> cells: Int; pure | Engine::World::Water::wetCellCount | wetCellCount(terrain: Entity, body: WaterBody) -> int | Count Wet Cells | rename | Invalid body counts ALL water (was body <= 0). Area in cells. Old code wrapped body > 65535 silently; a handle removes that. |
| water.surfaceAt | surfaceAt(x: Float, z: Float) -> wet: Bool, height: Float; pure | Engine::World::Water::surfaceAt | surfaceAt(position: Vec2) -> WaterSurface | Water Surface At | keep | Highest surface wins, includes waves (physics clock while playing, zero otherwise). |
| water.depthAt | depthAt(x: Float, z: Float) -> depth: Float; pure | Engine::World::Water::depthAt | depthAt(position: Vec2) -> float | Water Depth At | keep | Metres incl. waves, 0 when dry. |
| water.flowAt | flowAt(x: Float, z: Float) -> flow: Vec3; pure | Engine::World::Water::flowAt | flowAt(position: Vec2) -> Vec3 | Water Flow At | keep | m/s in world axes; zero when dry. |
| water.submerged | submerged(entity: Int) -> share: Float; pure | Engine::World::Water::submergedShare | submergedShare(entity: Entity) -> float | Get Submerged Share | rename | 0..1 as of the last physics step; 0 without physics. |
| water.buoyancy | buoyancy(entity: Int) -> lift: Float; pure | Engine::World::Water::buoyancy | buoyancy(entity: Entity) -> float | Get Water Buoyancy | keep | Lift/weight ratio (1 floats); 0 without physics. |
| water.pollImmersion | pollImmersion() -> entities: Int[], entered: Bool[], speeds: Float[], positions: Vec3[]; exec | Engine::World::Water::onEnterWater / onLeaveWater | onEnterWater(entity: Entity, speed: float, position: Vec3) and onLeaveWater(entity: Entity, speed: float, position: Vec3) (events) | On Enter Water / On Leave Water | replaced by event | R4: the destructive drain (one consumer per frame, max 256 events, four parallel arrays in HorizonCode) is gone; the engine delivers each entry/exit to every subscriber. `ImmersionEvent` is no longer public (its `entered` flag is the choice between the two events). Same pattern as Physics Joint::pollBroken (onJointBroken). |
| water.disturb | disturb(x: Float, z: Float, radius: Float, strength: Float) -> void; exec | Engine::World::Water::disturb | disturb(position: Vec2, radius: float, strength: float) -> void | Disturb Water | keep | radius clamped 0.05..6 m, strength 0..1; needs a physics world (throttled warning otherwise); ring drifts with the local flow. |
| water.setFlow | setFlow(terrain: Int, body: Int, x: Float, z: Float) -> ok: Bool; exec | Engine::World::Water::setFlow | setFlow(terrain: Entity, body: WaterBody, flow: Vec2) -> bool | Set Water Flow | keep | x,z are a world-axes velocity, not a position, hence `flow`. Clamped to +-50 m/s; non-finite or missing body returns false. |

## Weather

Rain, snow, wetness, lightning flash and wind. These six fields are `EnvironmentComponent` floats today (they were generated by the same `HE_ENV_FIELDS_FLOAT` X-macro as the sky fields); they are split out here so `Weather` is not empty. Rows live in the Environment table below (templates `env.get<Name>:FLOAT` / `env.set<Name>:FLOAT` and `cpp:HE::api::env::get<Name>/set<Name>`).

| Field | Getter | Setter | Type |
|---|---|---|---|
| rainAmount | Engine::World::Weather::rainAmount() | setRainAmount(float) | float |
| snowAmount | Engine::World::Weather::snowAmount() | setSnowAmount(float) | float |
| wetness | Engine::World::Weather::wetness() | setWetness(float) | float |
| flash | Engine::World::Weather::flash() | setFlash(float) | float |
| windDirection | Engine::World::Weather::windDirection() | setWindDirection(float) | float |
| windSpeed | Engine::World::Weather::windSpeed() | setWindSpeed(float) | float |

## Environment

NEW-SUBMODULE: `World::Environment` — sky, time of day, sun/moon, clouds, fog, stars, nebula, aurora (the `EnvironmentComponent`). Generated from the existing X-macros (keep the macro generation, add a type column to the INT list). Getter = field name, setter = `set<Field>`; booleans use `is<Field>Enabled` / `set<Field>Enabled`; colors are `Color`. The old ids `env.get<Name>` / `env.set<Name>` are removed.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| env.get<Name>:FLOAT | get<Name>() -> value: Float; pure (45 fields) | Engine::World::Environment::<field> | <field>() -> float | Get <disp> | rename | NEW-SUBMODULE: World::Environment. 39 fields here: timeOfDay cycleSeconds sunIntensity moonIntensity moonPhase moonCycleDays cloudCoverage cloudHeight cloudDomeHeight cloudShadowStrength cloudEvolution cloudDensity cloudFluffiness contrailAmount cirrusAmount cirrusSeed godRays shootingStars lensFlare fogDensity fogHeightFalloff fogVolumeDistance fogAnisotropy fogNoiseAmount fogNoiseScale fogBankDensity fogBankBaseY fogBankThickness fogLocalLightScatter auroraIntensity milkyWayIntensity nebulaIntensity nebulaSeed nebulaCoverage auroraHeight auroraFragmentation starBrightness starSize starSizeVariation starGlow starTwinkle starDensity (count to be verified against the macro). The 6 weather fields (windDirection windSpeed rainAmount snowAmount wetness flash) go to World::Weather, see that section. |
| env.set<Name>:FLOAT | set<Name>(value: Float) -> void; exec | Engine::World::Environment::set<Field> | set<Field>(value: float) -> void | Set <disp> | rename | Same field split as the getter row; Weather fields become Engine::World::Weather::set<Field>. |
| env.get<Name>:BOOL | get<Name>() -> value: Bool; pure (6 fields) | Engine::World::Environment::is<Field>Enabled | isDayNightCycleEnabled, isAutoAdvanceEnabled, isMoonPhaseAutomatic, isCloudShadowsEnabled, isCloudInterShadowsEnabled, isLowResCloudsEnabled -> bool | Get <disp> | rename | NEW-SUBMODULE: World::Environment. Fields dayNightCycle autoAdvance moonPhaseAuto cloudShadows cloudInterShadows lowResClouds. One rule: is<Field>Enabled (moonPhaseAuto reads better as isMoonPhaseAutomatic). |
| env.set<Name>:BOOL | set<Name>(value: Bool) -> void; exec | Engine::World::Environment::set<Field>Enabled | setDayNightCycleEnabled, setAutoAdvanceEnabled, setMoonPhaseAutomatic, setCloudShadowsEnabled, setCloudInterShadowsEnabled, setLowResCloudsEnabled (value: bool) -> void | Set <disp> | rename | Same 6 fields. |
| env.get<Name>:INT | get<Name>() -> value: Int; pure (7 fields) | Engine::World::Environment::<field> | cloudMode() -> CloudMode, cloudQuality() -> EnvironmentQuality, cloudStyle() -> CloudStyle, cloudType() -> CloudType, nebulaQuality() -> NebulaQuality, fogMode() -> FogMode, fogQuality() -> EnvironmentQuality | Get <disp> | split | Magic ints become enums (see New enums). Rendering::Quality's QualityLevel also has Ultra/Custom, so the 3-step environment quality gets its own EnvironmentQuality. The X-macro INT list must carry the enum type per field. Value ranges (cloudMode > 1) not verified. |
| env.set<Name>:INT | set<Name>(value: Int) -> void; exec | Engine::World::Environment::set<Field> | setCloudMode(CloudMode), setCloudQuality(EnvironmentQuality), setCloudStyle(CloudStyle), setCloudType(CloudType), setNebulaQuality(NebulaQuality), setFogMode(FogMode), setFogQuality(EnvironmentQuality) -> void | Set <disp> | split | Enums defined on the getter row. |
| env.get<Name>:COLOR | get<Name>() -> color: Color; pure (10 fields) | Engine::World::Environment::<field> | sunColor() moonColor() cloudTint() fogAlbedo() nebulaColor() nebulaColor2() nebulaColor3() auroraColor() auroraColorTop() starColor() -> Color | Get <disp> | rename | NEW-SUBMODULE: World::Environment. |
| env.set<Name>:COLOR | set<Name>(color: Color) -> void; exec | Engine::World::Environment::set<Field> | set<Field>(color: Color) -> void | Set <disp> | rename | Same 10 fields (setter took Vec3 rgb via aV3 before). |
| cpp:HE::api::env::get<Name>/set<Name> | macro-generated get<Name>(Ctx&)/set<Name>(Ctx&, value) over HE_ENV_FIELDS_* | Engine::World::Environment::<field> / set<Field> | see the env.get/set rows above | Get/Set <disp> | merge | merge into the Environment rows above (C++ side of the same X-macros; module Weather in the proposal, now Environment + Weather split). |

## Trails

NEW-SUBMODULE: `World::Trails` — ground deformation in snow/sand (footprints, tyre tracks, plowed berms); it is not a visual trail effect, so not `Rendering::Effects`. Operates on the world's `TrailSystem` runtime (no-op / 0 / false without a world). x/z pairs become `Vec2` (world metres), matching Water. Depth and berm heights are 0..1 of the surface depth; yaw is degrees about +Y (0 = +X). Trail ids drop the HE_API `trail` group; HC display names stay.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| trail.footprint | footprint(x: Float, z: Float, length: Float, width: Float, yaw: Float, depth: Float, surface: Int) -> void; exec | Engine::World::Trails::stampFootprint | stampFootprint(position: Vec2, length: float, width: float, yawDegrees: float, depth: float, surface: TrailSurface) -> void | Trail Footprint | rename | Ellipse stamp (half-extents length/2, width/2). Pit only, no heap. surface: 1 = Sand, every other int was Snow. |
| trail.press | press(x0, z0, x1, z1: Float, radius: Float, depth: Float, surface: Int) -> void; exec | Engine::World::Trails::stampCapsule | stampCapsule(from: Vec2, to: Vec2, radius: float, depth: float, surface: TrailSurface) -> void | Trail Press | rename | Pressed capsule (tyre/sled line). |
| trail.drag | drag(x0, z0, x1, z1: Float, radius: Float, depth: Float, bermWidth: Float, bermHeight: Float, surface: Int) -> void; exec | Engine::World::Trails::plowCapsule | plowCapsule(from: Vec2, to: Vec2, radius: float, depth: float, bermWidth: float, bermHeight: float, surface: TrailSurface) -> void | Trail Drag | rename | Presses a groove and heaps a berm beside it; call every frame with previous and current position. |
| trail.depthAt | depthAt(x: Float, z: Float) -> depth: Float; pure | Engine::World::Trails::depthAt | depthAt(position: Vec2) -> float | Trail Depth At | keep | 0..1, clamped >= 0, 0 on a berm. Used by footstep audio. |
| trail.heightAt | heightAt(x: Float, z: Float) -> meters: Float; pure | Engine::World::Trails::heightOffsetAt | heightOffsetAt(position: Vec2) -> float | Trail Height At | rename | Metres, negative in a groove, positive on a berm (-sample * displacementMeters). Renamed to avoid confusion with terrain height. |
| trail.clear | clear() -> void; exec | Engine::World::Trails::clear | clear() -> void | Clear Trails | keep | Wipes the whole field. |
| trail.save | save() -> ok: Bool; exec | Engine::World::Trails::saveToSaveGame | saveToSaveGame() -> bool | Save Trails | rename | Writes TrailSystem::toJson to entity-state slot "__trails__" of the active save (call Storage::SaveGame write afterwards). Slot name stays internal. |
| trail.load | load(elapsedSeconds: Float) -> ok: Bool; exec | Engine::World::Trails::loadFromSaveGame | loadFromSaveGame(elapsedSeconds: float) -> bool | Load Trails | rename | Empty slot clears and returns true; damaged JSON warns and returns false. elapsedSeconds heals trails with current weather (capped at one day). |
| trail.pageCount | pageCount() -> pages: Int; pure | Engine::World::Trails::pageCount | pageCount() -> int | Trail Page Count | keep | Diagnostic: allocated 128 m pages; could live in Core::Debug (open question). |

## New enums

- `TrailSurface` (World::Trails): `Snow`, `Sand` (replaces int 0/1; old code treated every non-1 value as Snow).
- `CloudMode` (World::Environment): `Dome`, `Volumetric` (0 = sky-dome clouds, nonzero = 3D layer; the name Volumetric is inferred, verify).
- `EnvironmentQuality` (World::Environment): `Low`, `Medium`, `High` (cloudQuality default Medium, fogQuality; not the Rendering QualityLevel).
- `CloudStyle`: `Classic`, `Realistic`.
- `CloudType`: `MixedCumulus`, `FlatCumulus`, `CumulusCongestus`, `Stratocumulus`, `Cumulonimbus`.
- `FogMode`: `Analytic`, `Volumetric`.
- `NebulaQuality`: `Performance`, `High`, `Max`.
- Types (not enums): `Zone`, `StreamingPin`, `StreamingCell`, `WaterBody`, `WaterLevel`, `WaterSurface`, `Object`.
- Internal only (HE::, not public): `EntityStateParts` {World=1, Script=2, All=3}, level `RequestKind`.

## Moved to other modules

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| event:OnLevelLoaded | onLevelLoaded() -> exec, elem=false | Engine::Scripting::Events::onLevelLoaded | onLevelLoaded() -> void | On Level Loaded | keep | Engine event belongs in Scripting::Events. Payload suggestion: level as Asset<Level>. |
| event:OnLevelUnloaded | onLevelUnloaded() -> exec, elem=false | Engine::Scripting::Events::onLevelUnloaded | onLevelUnloaded() -> void | On Level Unloaded | keep | Same. |

## Handles (member functions)

The free functions above stay; methods are the second door in.

- `Entity`: `entity.name()` ⇐ `Entity::name(entity)`, `entity.isValid()`, `entity.destroy()`, `entity.setVisible(v)` / `entity.isVisible()`, `entity.object()`, `entity.saveState()` / `hasSavedState()` / `applySavedState()`, `entity.position()` / `setPosition(p)` / `rotation()` / `setRotation(r)` / `scale()` / `setScale(s)` / `worldPosition()` / `setWorldPosition(p)` ⇐ `Transform::position(entity)` etc., `entity.distanceTo(other)` ⇐ `Transform::distance(a, b)`, `entity.submergedShare()` ⇐ `Water::submergedShare(entity)`, `entity.buoyancy()`. `entity.animator().setParam(name, value)` style sub-handles belong to the other modules (Animation, Physics) and are listed in their files.
- `Object`: `object.destroy()` ⇐ `Entity::destroy(object)`, `object.entity()` ⇐ `Entity::owner(object)`.
- `Zone`: `zone.setVisible(v)`, `zone.unload()`, `zone.position()`, `zone.setPosition(p)`, `zone.level()`, `zone.isValid()` (already methods; the old free `unloadZone(zone)` is not kept).
- `StreamingPin`: `pin.unpin()` ⇐ `Streaming::unpin(pin)`, `pin.isValid()`.
- `WaterBody`: `body.wetCellCount(terrain)` ⇐ `Water::wetCellCount(terrain, body)`, `body.spline(terrain)` ⇐ `Water::lakeSpline(terrain, body)`, `body.isValid()`.
- Terrain/landscape entity: `terrain.water().paint(position, radius, falloff)` ⇐ `Water::paint(terrain, position, radius, falloff)` (likewise `erase`, `bodyAt`, `levelAt`, `createLake`, `convertToLake`, `setFlow`); lake spline entity: `spline.lake().setLevel(level)` ⇐ `Water::setLakeLevel(spline, level)` (likewise `reshape`, `dig`, `remove`, `body`).

## Open questions for the owner

1. Entity save state (`saveState`/`hasSavedState`/`applySavedState`): keep in World::Entity (as here) or move to Storage::SaveGame as `saveEntityState` etc.? Same for Trails `saveToSaveGame`/`loadFromSaveGame`. **Recommendation:** keep them here; they act on an entity or on the world's trail field, and Storage::SaveGame only provides the slot.
2. `createLake` + `createLakeAtGround` (LakeLevelMode {Absolute, AboveGround}) and `paint` + `erase` (WaterBrushMode): merge or keep separate (kept separate here)? **Recommendation:** keep both pairs separate, the names say what happens and the HorizonCode nodes stay simple.
3. Weather vs Environment split of the six weather floats (here: Weather = rain, snow, wetness, flash, wind; the rest Environment). Accept, or put all env fields under Weather? **Recommendation:** accept the split; Weather is what changes during play, Environment is the authored sky.
4. `Transform::distance` returns -1 without a world; keep the magic value or return an optional? **Recommendation:** keep -1 as a documented value; optionals do not exist in HorizonCode and Lua.
5. `Level::load`/`available`/`Zone::level` use `Asset<Level>`; confirm levels are Asset-typed (else keep String paths). **Recommendation:** use `Asset<Level>`; levels are already listed in the packed index.
6. `isLoaded(x, z)` could take a `StreamingCell`; `cellAt` returning `{0,0,false}` without a streamer is ambiguous. **Recommendation:** make `isLoaded` take a `StreamingCell` and let `cellAt` return an invalid cell (`exists=false`) without a streamer.
7. `Trails::pageCount` fits Core::Debug better; `World::Trails` vs `Rendering::Effects` home. **Recommendation:** keep Trails in World (it changes the ground, not a visual effect) and move `pageCount` to Core::Debug.
8. Env field counts (45 float / 6 bool / 7 int / 10 color) come from the proposals and were not re-counted against the macros. **Recommendation:** have the implementer count against the X-macros when generating the module; no decision needed from the owner beyond that.
9. `Zone` has no `isValid()` source today (zones unknown to the app return empty/0); confirm the handle semantics. **Recommendation:** `isValid()` is true while the app still knows the zone id; ids are never reused, so a stale handle stays invalid.
