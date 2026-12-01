# Engine::Gameplay — API inventory (Thema 360)

Gameplay holds the character-facing layer: reading what a character is doing (Movement), steering it (Locomotion), path-following agents (Navigation) and the player-controller/possession table (Player). All entity parameters become `Entity`; the explicit `Ctx&` parameter disappears. Getters are plain nouns or is/has, setters `setX`; HorizonCode display names keep "Get X"/"Set X".

Conventions used in this module: no handle objects (every function takes the `Entity` it acts on; Gameplay has no feature family with availability queries). Tolerance contract is kept: no component / no world means neutral return (0, false, empty Entity) or silent no-op. Lua/Python paths are `horizon.gameplay.<submodule>.<fn>`.

## Movement

Read-only, derived on the spot from the character controller; safe for animation-phase sync graphs.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| movement.speed | speed(entity: Int) -> speed: Float (pure) | Engine::Gameplay::Movement::speed | speed(entity: Entity) -> float | Get Speed | keep | Horizontal m/s only (length of x,z). |
| movement.verticalSpeed | verticalSpeed(entity: Int) -> speed: Float (pure) | Engine::Gameplay::Movement::verticalSpeed | verticalSpeed(entity: Entity) -> float | Get Vertical Speed | keep | m/s, positive rising, negative falling. |
| movement.isGrounded | isGrounded(entity: Int) -> grounded: Bool (pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | keep | The single isGrounded in the engine (owner rule R6). physics.isGrounded, lua:isGrounded, python:isGrounded and cabi isGrounded all merge into it. False when the entity has no character controller. Member form: `entity.movement().isGrounded()`. |
| movement.velocity | velocity(entity: Int) -> velocity: Vec3 (pure) | Engine::Gameplay::Movement::velocity | velocity(entity: Entity) -> Vec3 | Get Velocity | keep | Full character velocity m/s, zero vector without a controller. Overlaps physics.getVelocity (rigid body); kept separate because it reads the character controller, not a Body. |
| movement.forwardAmount | forwardAmount(entity: Int) -> amount: Float (pure) | Engine::Gameplay::Movement::forwardAmount | forwardAmount(entity: Entity) -> float | Get Forward Amount | keep | Planar speed along facing in m/s (NOT a -1..1 fraction); negative = backwards. Uses the world facing (fixed, owner answer 38: EngineApi.cpp localTravel, test in test_movement.cpp), so a child of a rotated parent reports correctly. |
| movement.rightAmount | rightAmount(entity: Int) -> amount: Float (pure) | Engine::Gameplay::Movement::rightAmount | rightAmount(entity: Entity) -> float | Get Right Amount | keep | Sideways speed m/s; negative = left. World facing like forwardAmount (fixed, owner answer 38). |
| lua:isGrounded | horizon.isGrounded(id) -> bool (ScriptContext.cpp; pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | Old flat Lua function (listed twice in ScriptContext.cpp); removed, Lua gets `horizon.gameplay.movement.isGrounded`. |
| python:isGrounded | isGrounded(entity: long) -> bool (ScriptApi::isGrounded; pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | Old flat Python shim; removed, Python gets `horizon.gameplay.movement.isGrounded`. |
| cabi:he::physics::isGrounded | isGrounded(entity: uint32_t) -> bool | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | Old C ABI wrapper, removed with the C ABI (original proposal said keep; C ABI is gone, so it collapses into the one survivor). |
| cpp:ScriptApi::isGrounded | isGrounded(physics: PhysicsWorld*, entityId: uint32_t) -> bool | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | ScriptApi stays an engine-internal helper (`HE::`) that implements the survivor via physics->isCharacterGrounded; false if physics is null. Not public API. |

## Locomotion

Write half of character control. Not offered to sync graphs. Silent no-op when the entity has no movement component.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| locomotion.move | move(entity: Int, direction: Vec3) -> void (exec) | Engine::Gameplay::Locomotion::move | move(entity: Entity, direction: Vec3) -> void | Move | keep | Length is throttle 0..1 (clamped), Y ignored. Interpreted per the component's "Move Direction Is" setting (World default, camera heading for Player Character). Accumulates (+=); call every frame, intent is cleared at frame end. |
| locomotion.look | look(entity: Int, yaw: Float, pitch: Float) -> void (exec) | Engine::Gameplay::Locomotion::look | look(entity: Entity, yawDegrees: float, pitchDegrees: float) -> void | Look | keep | Accumulates degrees this frame. Pitch is applied (owner answer 36). Param names get a Degrees suffix because units are not otherwise visible. No overlap with Camera look rows found in this module's inputs; Rendering::Camera consolidator should check. |
| locomotion.setMaxSpeed | setMaxSpeed(entity: Int, speed: Float) -> void (exec) | Engine::Gameplay::Locomotion::setMaxSpeed | setMaxSpeed(entity: Entity, speed: float) -> void | Set Max Speed | keep | Top speed m/s at full input. Read counterpart `maxSpeed(entity)` added below. |
| locomotion.setOrientToMovement | setOrientToMovement(entity: Int, on: Bool) -> void (exec) | Engine::Gameplay::Locomotion::setOrientToMovement | setOrientToMovement(entity: Entity, enabled: bool) -> void | Set Orient To Movement | keep | Param renamed on -> enabled (reads better as a named argument in Lua/Python). Disable when something else owns facing. |
| locomotion.jump | jump(entity: Int) -> jumped: Bool (exec) | Engine::Gameplay::Locomotion::jump | jump(entity: Entity, speed: float = authored jump speed) -> bool | Jump | keep (survivor) | One function (owner answer 31); speed is optional, default = the character's authored Jump Speed. Works for every character, not just the player. Returns whether the character left the ground. Refused mid-air except ~0.1 s coyote time. Lua/Python: optional argument. HC: Jump with an optional Speed pin. Check in PhysicsWorld::jumpCharacter what an explicit speed <= 0 does and document it. |
| locomotion.jumpWith | jumpWith(entity: Int, speed: Float) -> jumped: Bool (exec) | Engine::Gameplay::Locomotion::jump | see locomotion.jump | Jump | merge into Engine::Gameplay::Locomotion::jump | Becomes the optional `speed` of jump (owner answer 31). Overrides the authored jump speed in m/s; same ground rule. The HC node "Jump With Speed" goes away. |
| new:Engine::Gameplay::Locomotion::maxSpeed | none | Engine::Gameplay::Locomotion::maxSpeed | maxSpeed(entity: Entity) -> float | Get Max Speed | new (recommendation accepted) | Read counterpart of setMaxSpeed; zero without a movement component. |

## Navigation

All rows need a NavAgentComponent; without one they log a throttled warning and return a neutral value.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| nav.moveTo | moveTo(entity: Int, x: Float, y: Float, z: Float) -> started: Bool (exec) | Engine::Gameplay::Navigation::moveTo | moveTo(entity: Entity, destination: Vec3) -> bool | Move To | keep | x,y,z collapse into one Vec3 (typed-parameter rule). Destination is a WORLD point (named exception to the "local unless World" rule). Plans synchronously; false if no nav mesh is baked, destination is off the walkable surface or disconnected, and a refused call also stops a running walk. Replans on each call. |
| nav.stop | stop(entity: Int) -> void (exec) | Engine::Gameplay::Navigation::stop | stop(entity: Entity) -> void | Stop Moving | keep | Halts and discards the route, destination kept. Deliberately leaves drivingCharacter set so the character's velocity is zeroed next tick. |
| nav.isMoving | isMoving(entity: Int) -> moving: Bool (pure) | Engine::Gameplay::Navigation::isMoving | isMoving(entity: Entity) -> bool | Is Moving | keep | Falls to false on arrival. |
| nav.hasPath | hasPath(entity: Int) -> hasPath: Bool (pure) | Engine::Gameplay::Navigation::hasPath | hasPath(entity: Entity) -> bool | Has Path | keep | Whether the agent holds a followable route; distinct from isMoving. |
| nav.remainingDistance | remainingDistance(entity: Int) -> distance: Float (pure) | Engine::Gameplay::Navigation::remainingDistance | remainingDistance(entity: Entity) -> float | Remaining Distance | keep | Metres along the path corners. Returns -1 (not 0) when there is no route or the agent arrived; check hasPath first. |
| nav.setSpeed | setSpeed(entity: Int, speed: Float) -> void (exec) | Engine::Gameplay::Navigation::setSpeed | setSpeed(entity: Entity, speed: float) -> void | Set Agent Speed | keep | The nav agent's own m/s, route kept; negative clamps to 0 (stand still). Separate from Locomotion::setMaxSpeed (different component); both kept. Flat HC menu needs the "Agent" in the display name. |

## Player

Controller/character table: one process-global map controller -> character plus an ordered local-controller list. Handles are raw instance ids; 0 / empty Entity means none. The possessed character is a `PlayerCharacter` type (owner answer 32, see "New types"); the controller stays `Entity` until PlayerController is decided. The first parameter of possess/unpossess/possessed/controllerOf is also the PlayerController/PlayerCharacter class member surface in HorizonCode.h engineClasses(); `entity.owned`-style member rows there must be re-pointed to these paths.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| player.possess | possess(controller: Ref, character: Ref) -> void (exec) | Engine::Gameplay::Player::possess | possess(controller: Entity, character: PlayerCharacter) -> void | Possess | keep | Controller input drives the character and the camera rig follows. Steals the character from any other controller. possess(0, x) is a no-op. Order unchanged (engineClasses member surface depends on target-first). |
| player.unpossess | unpossess(controller: Ref) -> void (exec) | Engine::Gameplay::Player::unpossess | unpossess(controller: Entity) -> void | Un Possess | keep | Releases the character; it stays in the world uncontrolled. |
| player.possessed | possessed(controller: Ref) -> character: Ref (pure) | Engine::Gameplay::Player::possessed | possessed(controller: Entity) -> PlayerCharacter | Get Possessed Character | keep | Invalid PlayerCharacter when none. |
| player.controllerOf | controllerOf(character: Ref) -> controller: Ref (pure) | Engine::Gameplay::Player::controllerOf | controllerOf(character: PlayerCharacter) -> Entity | Get Controller | keep | Inverse of possessed. controllerOf(0) = 0. |
| player.controller | controller() -> controller: Ref (pure) | Engine::Gameplay::Player::controllerAt | controllerAt(0) | Get Player Controller | merge into Engine::Gameplay::Player::controllerAt | Documented as equal to controllerAt(0) (recommendation accepted). HC node "Get Player Controller" may stay as an HC-only convenience node calling controllerAt(0). |
| player.character | character() -> character: Ref (pure) | Engine::Gameplay::Player::localCharacter | localCharacter() -> PlayerCharacter | Get Player Character | rename (stays a direct function) | Owner answer 32/33: the local player's character stays one direct call, not `possessed(controllerAt(0))`. Invalid PlayerCharacter when nobody is possessed. |
| player.controllerAt | controllerAt(index: Int) -> controller: Ref (pure) | Engine::Gameplay::Player::controllerAt | controllerAt(index: int) -> Entity | Get Player Controller At | keep | Survivor for the primary-controller lookup. Index 0 = player 1; out of range -> empty Entity. With 2+ local players, player N listens only to the gamepad whose light shows N+1; player 1 also has keyboard and mouse. |
| player.localPlayerCount | localPlayerCount() -> count: Int (pure) | Engine::Gameplay::Player::localPlayerCount | localPlayerCount() -> int | Local Player Count | keep | Number of PlayerController classes in the project; 1 = single player. Name kept (a noun already). |
| cpp:HE::api::player::setControllers | setControllers(controllers: const std::vector<uint32_t>&) -> void (PlayerHost hook) | HE::PlayerHost::setControllers | keep engine-internal | - | keep | App hook with no registry row, not part of Engine::. Moves out of the removed HE::api namespace into an internal header. |
| cpp:HE::api::player::clear | clear() -> void (PlayerHost hook) | HE::PlayerHost::clear | keep engine-internal | - | keep | Same as setControllers. |

## Polling replaced by events

None. No function in this module is a poll*/drain-once function; Gameplay reads are pure state queries (isMoving, hasPath, isGrounded) and stay functions.

## Handles (member functions)

The free functions stay; methods are the second door in. Gameplay has one handle type, `Entity` (no sub-handle objects exist; each submodule hangs off the entity as an accessor).

- Entity (Movement): `entity.movement().speed()` <= `Movement::speed(entity)`; likewise `verticalSpeed()`, `isGrounded()`, `velocity()`, `forwardAmount()`, `rightAmount()`.
- Entity (Locomotion): `entity.locomotion().move(direction)` <= `Locomotion::move(entity, direction)`; likewise `look(yawDegrees, pitchDegrees)`, `setMaxSpeed(speed)`, `maxSpeed()`, `setOrientToMovement(enabled)`, `jump(speed = authored)`.
- Entity (Navigation): `entity.navigation().moveTo(destination)` <= `Navigation::moveTo(entity, destination)`; likewise `stop()`, `isMoving()`, `hasPath()`, `remainingDistance()`, `setSpeed(speed)`.
- Entity (Player, controller side): `controller.player().possess(character)` <= `Player::possess(controller, character)`; likewise `unpossess()`, `possessed()`.
- PlayerCharacter (Player, character side): `character.controllerOf()` <= `Player::controllerOf(character)`.
- `possessed()` returns a `PlayerCharacter`; `localCharacter()` and `controllerAt(index)` take no entity and stay free functions.
- No handle: `localPlayerCount()` takes no entity and stays a free function only.

## Classes

- `Engine::Gameplay::PlayerCharacter`: the character a controller possesses; derives from the entity class (`Behavior`) and converts to `Entity`. Overridable: lifecycle `onConstruct`, `onDestruct`, `onBeginPlay`, `onTick(dt)`; `Physics::Body::onCollisionEnter(other: Entity, contact: Contact)`, `onCollisionExit`, `onBeginOverlap`, `onEndOverlap`; `Input` and `Net` events do not belong to it. Convenience accessors on it: `transform()`, `movement()`, `locomotion()`, `navigation()` (the Entity sub-handles). NEEDS ENGINE WORK: the native C++ class base (no class authoring exists; characters are entities with a Movement component today).

## New types

- `PlayerCharacter` (Engine::Gameplay::PlayerCharacter, owner answer 32): handle for the character a controller possesses; used by `possess`, `possessed`, `localCharacter`, `controllerOf`. Whether it converts implicitly to `Entity` (so Movement/Locomotion calls accept it) is a suggestion, not yet decided: recommended yes.

## New enums

None. No row in this module has a closed string or magic-int parameter. Candidate (not proposed, see open questions): `MoveSpace {World, Camera}` for the Movement component's "Move Direction Is" property.

## Moved to other modules

None. Gameplay rows that duplicate rows owned elsewhere are listed above as merges into Gameplay (physics.isGrounded is merged into Movement::isGrounded, see R6).

## Open questions for the owner

1. PlayerController type: should the controller side also get its own `PlayerController` type instead of `Entity` (owner answer 32: still open, to discuss)? **Recommendation:** decide together with the PlayerCharacter conversion rule; if both are typed, `possess(PlayerController, PlayerCharacter)` reads unambiguously.
2. MoveSpace enum for "Move Direction Is" is a component property today; expose as `Locomotion::setMoveSpace(entity, MoveSpace)`? Values (World, Camera) unverified against the component. **Recommendation:** defer until the values are verified in the component. (deferred, recommendation accepted)
