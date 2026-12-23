# Engine::Gameplay — API inventory (Thema 360)

Gameplay holds the character-facing layer: reading what a character is doing (Movement), steering it (Locomotion), path-following agents (Navigation) and the player/possession table (Player, the former PlayerController). All entity parameters become `Entity`; the explicit `Ctx&` parameter disappears. Getters are plain nouns or is/has, setters `setX`; HorizonCode display names keep "Get X"/"Set X".

Conventions used in this module: no handle objects (every function takes the `Entity` it acts on; Gameplay has no feature family with availability queries). Tolerance contract is kept: no component / no world means neutral return (0, false, empty Entity) or silent no-op. Lua/Python paths are `horizon.gameplay.<submodule>.<fn>`.

## Movement

Read-only, derived on the spot from the character controller; safe for animation-phase sync graphs.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| movement.speed | speed(entity: Int) -> speed: Float (pure) | Engine::Gameplay::Movement::speed | speed(entity: Entity) -> float | Get Speed | keep (done, step 6b) | Horizontal m/s only (length of x,z). |
| movement.verticalSpeed | verticalSpeed(entity: Int) -> speed: Float (pure) | Engine::Gameplay::Movement::verticalSpeed | verticalSpeed(entity: Entity) -> float | Get Vertical Speed | keep (done, step 6b) | m/s, positive rising, negative falling, 0 while standing (also on a moving lift). |
| movement.isGrounded | isGrounded(entity: Int) -> grounded: Bool (pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | keep (done, step 6b) | The single isGrounded in the engine (owner rule R6). physics.isGrounded, lua:isGrounded, python:isGrounded and cabi isGrounded all merge into it. False when the entity has no character controller. Member form: `entity.movement().isGrounded()`. |
| movement.velocity | velocity(entity: Int) -> velocity: Vec3 (pure) | Engine::Gameplay::Movement::velocity | velocity(entity: Entity) -> Vec3 | Get Velocity | keep (done, step 6b) | Full character velocity m/s, relative to the ground it stands on; zero vector without a controller. Overlaps physics.getVelocity (rigid body); kept separate because it reads the character controller, not a Body. |
| (new) | | Engine::Gameplay::Movement::ground | ground(entity: Entity) -> RaycastHit | Get Ground | add (character gaps) | What it stands on, from the last physics step, so no query. Also on a slope too steep to stand on (isGrounded false there); a miss in the air. Pins `hit, entity, point, normal, distance (0), layer, surface`; Lua gets them as seven values, Python as a tuple. |
| (new) | | Engine::Gameplay::Movement::groundVelocity | groundVelocity(entity: Entity) -> Vec3 | Get Ground Velocity | add (character gaps) | m/s of the platform under the feet, after a jump its horizontal part until landing. Speed in the world = velocity + groundVelocity. Zero on ground moved by setting its position, and on a dynamic body lighter than the character (it carries nobody). |
| movement.forwardAmount | forwardAmount(entity: Int) -> amount: Float (pure) | Engine::Gameplay::Movement::forwardAmount | forwardAmount(entity: Entity) -> float | Get Forward Amount | keep (done, step 6b) | Planar speed along facing in m/s (NOT a -1..1 fraction); negative = backwards. Uses the world facing (fixed, owner answer 38: EngineApi.cpp localTravel, test in test_movement.cpp), so a child of a rotated parent reports correctly. |
| movement.rightAmount | rightAmount(entity: Int) -> amount: Float (pure) | Engine::Gameplay::Movement::rightAmount | rightAmount(entity: Entity) -> float | Get Right Amount | keep (done, step 6b) | Sideways speed m/s; negative = left. World facing like forwardAmount (fixed, owner answer 38). |
| lua:isGrounded | horizon.isGrounded(id) -> bool (ScriptContext.cpp; pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded (done, step 6b) | Old flat Lua function (listed twice in ScriptContext.cpp); removed, Lua gets `horizon.gameplay.movement.isGrounded`. |
| python:isGrounded | isGrounded(entity: long) -> bool (ScriptApi::isGrounded; pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded (done, step 6b) | Old flat Python shim; removed, Python gets `horizon.gameplay.movement.isGrounded`. |
| cabi:he::physics::isGrounded | isGrounded(entity: uint32_t) -> bool | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded (done, item 13) | Old C ABI wrapper, removed with the C ABI (original proposal said keep; C ABI is gone, so it collapses into the one survivor). |
| cpp:ScriptApi::isGrounded | isGrounded(physics: PhysicsWorld*, entityId: uint32_t) -> bool | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded (done, step 6b) | ScriptApi stays an engine-internal helper (`HE::`) that implements the survivor via physics->isCharacterGrounded; false if physics is null. Not public API. |

## Locomotion

Write half of character control. Not offered to sync graphs. Silent no-op when the entity has no movement component.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| locomotion.move | move(entity: Int, direction: Vec3) -> void (exec) | Engine::Gameplay::Locomotion::move | move(entity: Entity, direction: Vec3) -> void | Move | keep (done, step 6b) | Length is throttle 0..1 (clamped), Y ignored. Interpreted per the component's "Move Direction Is" setting (World default, camera heading for Player Character). Accumulates (+=); call every frame, intent is cleared at frame end. |
| locomotion.look | look(entity: Int, yaw: Float, pitch: Float) -> void (exec) | Engine::Gameplay::Locomotion::look | look(entity: Entity, yawDegrees: float, pitchDegrees: float) -> void | Look | keep (done, step 6b) | Accumulates degrees this frame. Pitch is applied (owner answer 36). Param names get a Degrees suffix because units are not otherwise visible. No overlap with Camera look rows found in this module's inputs; Rendering::Camera consolidator should check. |
| locomotion.setMaxSpeed | setMaxSpeed(entity: Int, speed: Float) -> void (exec) | Engine::Gameplay::Locomotion::setMaxSpeed | setMaxSpeed(entity: Entity, speed: float) -> void | Set Max Speed | keep (done, step 6b) | Top speed m/s at full input. Read counterpart `maxSpeed(entity)` added below. |
| locomotion.setOrientToMovement | setOrientToMovement(entity: Int, on: Bool) -> void (exec) | Engine::Gameplay::Locomotion::setOrientToMovement | setOrientToMovement(entity: Entity, enabled: bool) -> void | Set Orient To Movement | keep (done, step 6b) | Param renamed on -> enabled (reads better as a named argument in Lua/Python). Disable when something else owns facing. |
| locomotion.jump | jump(entity: Int) -> jumped: Bool (exec) | Engine::Gameplay::Locomotion::jump | jump(entity: Entity, speed: float = authored jump speed) -> bool | Jump | keep (survivor) (done, step 6b) | One function (owner answer 31); speed is optional, default = the character's authored Jump Speed. Works for every character, not just the player. Returns whether the character left the ground. Refused mid-air except ~0.1 s coyote time. Lua/Python: optional argument. HC: Jump with an optional Speed pin. Check in PhysicsWorld::jumpCharacter what an explicit speed <= 0 does and document it. |
| locomotion.jumpWith | jumpWith(entity: Int, speed: Float) -> jumped: Bool (exec) | Engine::Gameplay::Locomotion::jump | see locomotion.jump | Jump | merge into Engine::Gameplay::Locomotion::jump (done, step 6b) | Becomes the optional `speed` of jump (owner answer 31). Overrides the authored jump speed in m/s; same ground rule. The HC node "Jump With Speed" goes away. |
| new:Engine::Gameplay::Locomotion::maxSpeed | none | Engine::Gameplay::Locomotion::maxSpeed | maxSpeed(entity: Entity) -> float | Get Max Speed | new (recommendation accepted) (done, step 6b) | Read counterpart of setMaxSpeed; zero without a movement component. |

## Navigation

All rows need a NavAgentComponent; without one they log a throttled warning and return a neutral value.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| nav.moveTo | moveTo(entity: Int, x: Float, y: Float, z: Float) -> started: Bool (exec) | Engine::Gameplay::Navigation::moveTo | moveTo(entity: Entity, destination: Vec3) -> bool | Move To | keep (done, step 6b) | x,y,z collapse into one Vec3 (typed-parameter rule). Destination is a WORLD point (named exception to the "local unless World" rule). Plans synchronously; false if no nav mesh is baked, destination is off the walkable surface or disconnected, and a refused call also stops a running walk. Replans on each call. |
| nav.stop | stop(entity: Int) -> void (exec) | Engine::Gameplay::Navigation::stop | stop(entity: Entity) -> void | Stop Moving | keep (done, step 6b) | Halts and discards the route, destination kept. Deliberately leaves drivingCharacter set so the character's velocity is zeroed next tick. |
| nav.isMoving | isMoving(entity: Int) -> moving: Bool (pure) | Engine::Gameplay::Navigation::isMoving | isMoving(entity: Entity) -> bool | Is Moving | keep (done, step 6b) | Falls to false on arrival. |
| nav.hasPath | hasPath(entity: Int) -> hasPath: Bool (pure) | Engine::Gameplay::Navigation::hasPath | hasPath(entity: Entity) -> bool | Has Path | keep (done, step 6b) | Whether the agent holds a followable route; distinct from isMoving. |
| nav.remainingDistance | remainingDistance(entity: Int) -> distance: Float (pure) | Engine::Gameplay::Navigation::remainingDistance | remainingDistance(entity: Entity) -> float | Remaining Distance | keep (done, step 6b) | Metres along the path corners. Returns -1 (not 0) when there is no route or the agent arrived; check hasPath first. |
| nav.setSpeed | setSpeed(entity: Int, speed: Float) -> void (exec) | Engine::Gameplay::Navigation::setSpeed | setSpeed(entity: Entity, speed: float) -> void | Set Agent Speed | keep (done, step 6b) | The nav agent's own m/s, route kept; negative clamps to 0 (stand still). Separate from Locomotion::setMaxSpeed (different component); both kept. Flat HC menu needs the "Agent" in the display name. |

## Player

Player/character table: one process-global map player -> character plus an ordered local-player list. The old PlayerController is now `Engine::Gameplay::Player` (owner answer 32, newest decision): a handle type and the optional class base of a project player class. It owns the input slot, the player's bindings (see Input) and possession. A handle that is 0 / invalid means none. The possessed character is a `PlayerCharacter` (see "New types"). The first parameter of possess/unpossess/possessed/controllerOf is also the Player/PlayerCharacter class member surface in HorizonCode.h engineClasses(); `entity.owned`-style member rows there must be re-pointed to these paths.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| player.possess | possess(controller: Ref, character: Ref) -> void (exec) | Engine::Gameplay::Player::possess | possess(player: Player, character: PlayerCharacter) -> void | Possess | keep (done, step 6b) | The player's input drives the character and the camera rig follows. Steals the character from any other controller. possess(0, x) is a no-op. Order unchanged (engineClasses member surface depends on target-first). |
| player.unpossess | unpossess(controller: Ref) -> void (exec) | Engine::Gameplay::Player::unpossess | unpossess(player: Player) -> void | Un Possess | keep (done, step 6b) | Releases the character; it stays in the world uncontrolled. |
| player.possessed | possessed(controller: Ref) -> character: Ref (pure) | Engine::Gameplay::Player::possessed | possessed(player: Player) -> PlayerCharacter | Get Possessed Character | keep (done, step 6b) | Invalid PlayerCharacter when none. |
| player.controllerOf | controllerOf(character: Ref) -> controller: Ref (pure) | Engine::Gameplay::Player::controllerOf | controllerOf(character: PlayerCharacter) -> Player | Get Player | rename (done, step 6b) | Inverse of possessed; the HC node "Get Controller" is renamed "Get Player". Invalid Player when the character is not possessed. |
| player.controller | controller() -> controller: Ref (pure) | Engine::Gameplay::Player::localPlayer | localPlayer(0) -> Player | Get Player | merge into Engine::Gameplay::Player::localPlayer (done, step 6b) | Documented as equal to `Player::localPlayer(0)` (recommendation accepted). HC node "Get Player Controller" is renamed "Get Player" and may stay as an HC-only convenience node calling localPlayer(0). |
| player.character | character() -> character: Ref (pure) | Engine::Gameplay::Player::localCharacter | localCharacter() -> PlayerCharacter | Get Player Character | rename (stays a direct function) (done, step 6b) | Owner answer 32/33: the local player's character stays one direct call, not `possessed(controllerAt(0))`. Invalid PlayerCharacter when nobody is possessed. |
| player.controllerAt | controllerAt(index: Int) -> controller: Ref (pure) | Engine::Gameplay::Player::localPlayer | localPlayer(index: int) -> Player | Get Player At | merge into Engine::Gameplay::Player::localPlayer (done, step 6b) | Folds into `Player::localPlayer(index)` (new row below), the survivor for the player lookup. Index 0 = player 1; out of range -> empty Entity. With 2+ local players, player N listens only to the gamepad whose light shows N+1; player 1 also has keyboard and mouse. |
| player.localPlayerCount | localPlayerCount() -> count: Int (pure) | Engine::Gameplay::Player::localCount | localCount() -> int | Local Player Count | merge into Engine::Gameplay::Player::localCount (done, step 6b) | Number of local `Player` instances (the engine creates one per local player); 1 = single player. Renamed `localCount` to sit beside `localPlayer(index)`. |
| new:Engine::Gameplay::Player::localPlayer | none | Engine::Gameplay::Player::localPlayer | localPlayer(index: int) -> Player | Get Player At | new (owner) (done, step 6b) | The local player with that index (0 = player 1); invalid Player when out of range. Survivor of controller/controllerAt. |
| new:Engine::Gameplay::Player::localCount | none | Engine::Gameplay::Player::localCount | localCount() -> int | Local Player Count | new (owner) (done, step 6b) | Number of local players; the engine creates one `Player` per local player automatically. |
| new:Engine::Gameplay::Player::isLocal | none | Engine::Gameplay::Player::isLocal | isLocal() -> bool | Is Local Player | new (owner) (done, step 6b) | True for the players on this machine, false for a remote player on the host (a remote player is a `Player` too, see Net). Member only. |
| new:Engine::Gameplay::Player::index | none | Engine::Gameplay::Player::index | index() -> int | Get Player Index | new (owner) (done, step 6b) | Local index (0 = player 1, the argument of `Player::localPlayer`); -1 for a remote player. Member only. |
| new:Engine::Gameplay::Player::onCharacterDestroyed | none | Engine::Gameplay::Player::onCharacterDestroyed | onCharacterDestroyed(character: PlayerCharacter) -> void | OnCharacterDestroyed | new (owner) (done, step 6b) | Event on the `Player`: the possessed character was destroyed (death, despawn); the player is unpossessed afterwards. A project `Player` class typically respawns here. NEEDS ENGINE WORK. |
| new:Engine::Gameplay::Player::onPossessed | none | Engine::Gameplay::Player::onPossessed | onPossessed(character: PlayerCharacter) -> void | OnPossessed | new (owner) (done, step 6b) | Event on the `Player`: `possess` (or `Locomotion` take-over) gave it a character. NEEDS ENGINE WORK. |
| cpp:HE::api::player::setControllers | setControllers(controllers: const std::vector<uint32_t>&) -> void (PlayerHost hook) | HE::PlayerHost::setControllers | keep engine-internal | - | keep | App hook with no registry row, not part of Engine::. Moves out of the removed HE::api namespace into an internal header. |
| cpp:HE::api::player::clear | clear() -> void (PlayerHost hook) | HE::PlayerHost::clear | keep engine-internal | - | keep | Same as setControllers. |

## Polling replaced by events

None. No function in this module is a poll*/drain-once function; Gameplay reads are pure state queries (isMoving, hasPath, isGrounded) and stay functions.

## Handles (member functions)

The free functions stay; methods are the second door in. Gameplay has two handle types: `Entity` (no sub-handle objects exist; each submodule hangs off the entity as an accessor) and `Player`.

- Entity (Movement): `entity.movement().speed()` <= `Movement::speed(entity)`; likewise `verticalSpeed()`, `isGrounded()`, `velocity()`, `ground()`, `groundVelocity()`, `forwardAmount()`, `rightAmount()`.
- Entity (Locomotion): `entity.locomotion().move(direction)` <= `Locomotion::move(entity, direction)`; likewise `look(yawDegrees, pitchDegrees)`, `setMaxSpeed(speed)`, `maxSpeed()`, `setOrientToMovement(enabled)`, `jump(speed = authored)`.
- Entity (Navigation): `entity.navigation().moveTo(destination)` <= `Navigation::moveTo(entity, destination)`; likewise `stop()`, `isMoving()`, `hasPath()`, `remainingDistance()`, `setSpeed(speed)`.
- Player (handle, class base): `player.possess(character)` <= `Player::possess(player, character)`; likewise `unpossess()`, `possessed()`, plus the member-only `isLocal()` and `index()`.
- PlayerCharacter (Player, character side): `character.controllerOf()` <= `Player::controllerOf(character)`.
- `possessed()` returns a `PlayerCharacter`; `localCharacter()`, `Player::localPlayer(index)` and `localCount()` take no entity and stay free functions.

## Classes

- `Engine::Gameplay::Player`: handle type and optional project class base. The engine creates one `Player` per local player automatically (couch co-op = several instances of one class); a project subclass is optional and is where respawn, spawn points and menus live. Notes: it owns the input slot, the player's bindings and possession. Overridable: lifecycle `onConstruct`, `onDestruct`, `onBeginPlay`, `onTick(dt)`; `onPossessed(character)`, `onCharacterDestroyed(character)`; `Input::Actions::onInputPressed(player, action)` / `onInputReleased`. Members: `possess`, `unpossess`, `possessed`, `isLocal`, `index`, plus `Player::localPlayer(index)` / `localCount()` as statics. Built: the native C++ class base (step 6b) and the per-player instances (backlog B: Project Settings "Local players" = that many instances of the Player class; the HorizonCode/on-disk class name is `Player`, an asset saved as `PlayerController` loads as it).

- `Engine::Gameplay::PlayerCharacter`: the character a controller possesses; derives from the entity class (`Behavior`) and converts to `Entity`. Overridable: lifecycle `onConstruct`, `onDestruct`, `onBeginPlay`, `onTick(dt)`; `Physics::Body::onCollisionEnter(other: Entity, contact: Contact)`, `onCollisionExit`, `onBeginOverlap`, `onEndOverlap`; `Input` and `Net` events do not belong to it. Convenience accessors on it: `transform()`, `movement()`, `locomotion()`, `navigation()` (the Entity sub-handles). NEEDS ENGINE WORK: the native C++ class base (no class authoring exists; characters are entities with a Movement component today).

## New types

- `Player` (Engine::Gameplay::Player, owner answer 32, newest decision; replaces the planned PlayerController): handle for one player, local or remote (a remote player on the host is a `Player` too, replacing `Net::PlayerId`). Converts to `Object` for `watchVariable`. Used by `possess`, `possessed`, `controllerOf`, `Player::localPlayer`, the Input Actions functions/events and the Net session functions.

- `PlayerCharacter` (Engine::Gameplay::PlayerCharacter, owner answer 32): handle for the character a controller possesses; used by `possess`, `possessed`, `localCharacter`, `controllerOf`. Whether it converts implicitly to `Entity` (so Movement/Locomotion calls accept it) is a suggestion, not yet decided: recommended yes.

## New enums

`Engine::Gameplay::Locomotion::MoveSpace {World, Camera}` (done, backlog B): the Movement component's "Move Direction Is" (`MovementComponent::Space`, same order), read and written by `Locomotion::moveSpace(entity)` / `setMoveSpace(entity, space)` (HC "Get Move Space" / "Set Move Space"; members on `entity.locomotion()`; an unknown value is ignored).

## Moved to other modules

None. Gameplay rows that duplicate rows owned elsewhere are listed above as merges into Gameplay (physics.isGrounded is merged into Movement::isGrounded, see R6).

## Open questions for the owner

1. (closed, owner answer 32) PlayerController becomes `Engine::Gameplay::Player`.
2. MoveSpace enum for "Move Direction Is" is a component property today; expose as `Locomotion::setMoveSpace(entity, MoveSpace)`? Values (World, Camera) unverified against the component. **Recommendation:** defer until the values are verified in the component. (deferred, recommendation accepted; built in backlog B: values verified against `MovementComponent::Space`, see "Enums")
