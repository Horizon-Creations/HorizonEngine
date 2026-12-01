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
| movement.forwardAmount | forwardAmount(entity: Int) -> amount: Float (pure) | Engine::Gameplay::Movement::forwardAmount | forwardAmount(entity: Entity) -> float | Get Forward Amount | keep | Planar speed along facing in m/s (NOT a -1..1 fraction); negative = backwards. Uses the stored local rotation, so a child of a rotated parent reads wrong (known limit, not fixed by the rename). |
| movement.rightAmount | rightAmount(entity: Int) -> amount: Float (pure) | Engine::Gameplay::Movement::rightAmount | rightAmount(entity: Entity) -> float | Get Right Amount | keep | Sideways speed m/s; negative = left. Same local-rotation limit as forwardAmount. |
| lua:isGrounded | horizon.isGrounded(id) -> bool (ScriptContext.cpp; pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | Old flat Lua function (listed twice in ScriptContext.cpp); removed, Lua gets `horizon.gameplay.movement.isGrounded`. |
| python:isGrounded | isGrounded(entity: long) -> bool (ScriptApi::isGrounded; pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | Old flat Python shim; removed, Python gets `horizon.gameplay.movement.isGrounded`. |
| cabi:he::physics::isGrounded | isGrounded(entity: uint32_t) -> bool | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | Old C ABI wrapper, removed with the C ABI (original proposal said keep; C ABI is gone, so it collapses into the one survivor). |
| cpp:ScriptApi::isGrounded | isGrounded(physics: PhysicsWorld*, entityId: uint32_t) -> bool | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | ScriptApi stays an engine-internal helper (`HE::`) that implements the survivor via physics->isCharacterGrounded; false if physics is null. Not public API. |

## Locomotion

Write half of character control. Not offered to sync graphs. Silent no-op when the entity has no movement component.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| locomotion.move | move(entity: Int, direction: Vec3) -> void (exec) | Engine::Gameplay::Locomotion::move | move(entity: Entity, direction: Vec3) -> void | Move | keep | Length is throttle 0..1 (clamped), Y ignored. Interpreted per the component's "Move Direction Is" setting (World default, camera heading for Player Character). Accumulates (+=); call every frame, intent is cleared at frame end. |
| locomotion.look | look(entity: Int, yaw: Float, pitch: Float) -> void (exec) | Engine::Gameplay::Locomotion::look | look(entity: Entity, yawDegrees: float, pitchDegrees: float) -> void | Look | keep | Accumulates degrees this frame. Pitch is accepted but currently unused. Param names get a Degrees suffix because units are not otherwise visible. No overlap with Camera look rows found in this module's inputs; Rendering::Camera consolidator should check. |
| locomotion.setMaxSpeed | setMaxSpeed(entity: Int, speed: Float) -> void (exec) | Engine::Gameplay::Locomotion::setMaxSpeed | setMaxSpeed(entity: Entity, speed: float) -> void | Set Max Speed | keep | Top speed m/s at full input. No read counterpart exists today; optional `maxSpeed(entity)` is listed under open questions. |
| locomotion.setOrientToMovement | setOrientToMovement(entity: Int, on: Bool) -> void (exec) | Engine::Gameplay::Locomotion::setOrientToMovement | setOrientToMovement(entity: Entity, enabled: bool) -> void | Set Orient To Movement | keep | Param renamed on -> enabled (reads better as a named argument in Lua/Python). Disable when something else owns facing. |
| locomotion.jump | jump(entity: Int) -> jumped: Bool (exec) | Engine::Gameplay::Locomotion::jump | jump(entity: Entity) -> bool | Jump | keep | Uses the authored Jump Speed. Returns whether the character left the ground. Refused mid-air except ~0.1 s coyote time. |
| locomotion.jumpWith | jumpWith(entity: Int, speed: Float) -> jumped: Bool (exec) | Engine::Gameplay::Locomotion::jumpWithSpeed | jumpWithSpeed(entity: Entity, speed: float) -> bool | Jump With Speed | rename | Kept as its own row (no overload, so Lua/Python get a distinct name; HC display name already says "With Speed"). Overrides the authored jump speed in m/s; same ground rule as jump. |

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

Controller/character table: one process-global map controller -> character plus an ordered local-controller list. Handles are raw instance ids; 0 / empty Entity means none. The first parameter of possess/unpossess/possessed/controllerOf is also the PlayerController/PlayerCharacter class member surface in HorizonCode.h engineClasses(); `entity.owned`-style member rows there must be re-pointed to these paths.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| player.possess | possess(controller: Ref, character: Ref) -> void (exec) | Engine::Gameplay::Player::possess | possess(controller: Entity, character: Entity) -> void | Possess | keep | Controller input drives the character and the camera rig follows. Steals the character from any other controller. possess(0, x) is a no-op. Order unchanged (engineClasses member surface depends on target-first). |
| player.unpossess | unpossess(controller: Ref) -> void (exec) | Engine::Gameplay::Player::unpossess | unpossess(controller: Entity) -> void | Un Possess | keep | Releases the character; it stays in the world uncontrolled. |
| player.possessed | possessed(controller: Ref) -> character: Ref (pure) | Engine::Gameplay::Player::possessed | possessed(controller: Entity) -> Entity | Get Possessed Character | keep | Empty Entity when none. |
| player.controllerOf | controllerOf(character: Ref) -> controller: Ref (pure) | Engine::Gameplay::Player::controllerOf | controllerOf(character: Entity) -> Entity | Get Controller | keep | Inverse of possessed. controllerOf(0) = 0. |
| player.controller | controller() -> controller: Ref (pure) | Engine::Gameplay::Player::controllerAt | controllerAt(0) | Get Player Controller | merge into Engine::Gameplay::Player::controllerAt | Documented as equal to controllerAt(0). HC node "Get Player Controller" may stay as an HC-only convenience node calling controllerAt(0). |
| player.character | character() -> character: Ref (pure) | Engine::Gameplay::Player::possessed | possessed(controllerAt(0)) | Get Player Character | merge into Engine::Gameplay::Player::possessed | Redundant composition (shorthand for possessed(controller)). HC convenience node may stay. See open questions. |
| player.controllerAt | controllerAt(index: Int) -> controller: Ref (pure) | Engine::Gameplay::Player::controllerAt | controllerAt(index: int) -> Entity | Get Player Controller At | keep | Survivor for the primary-controller lookup. Index 0 = player 1; out of range -> empty Entity. With 2+ local players, player N listens only to the gamepad whose light shows N+1; player 1 also has keyboard and mouse. |
| player.localPlayerCount | localPlayerCount() -> count: Int (pure) | Engine::Gameplay::Player::localPlayerCount | localPlayerCount() -> int | Local Player Count | keep | Number of PlayerController classes in the project; 1 = single player. Name kept (a noun already). |
| cpp:HE::api::player::setControllers | setControllers(controllers: const std::vector<uint32_t>&) -> void (PlayerHost hook) | HE::PlayerHost::setControllers | keep engine-internal | - | keep | App hook with no registry row, not part of Engine::. Moves out of the removed HE::api namespace into an internal header. |
| cpp:HE::api::player::clear | clear() -> void (PlayerHost hook) | HE::PlayerHost::clear | keep engine-internal | - | keep | Same as setControllers. |

## Polling replaced by events

None. No function in this module is a poll*/drain-once function; Gameplay reads are pure state queries (isMoving, hasPath, isGrounded) and stay functions.

## Handles (member functions)

The free functions stay; methods are the second door in. Gameplay has one handle type, `Entity` (no sub-handle objects exist; each submodule hangs off the entity as an accessor).

- Entity (Movement): `entity.movement().speed()` <= `Movement::speed(entity)`; likewise `verticalSpeed()`, `isGrounded()`, `velocity()`, `forwardAmount()`, `rightAmount()`.
- Entity (Locomotion): `entity.locomotion().move(direction)` <= `Locomotion::move(entity, direction)`; likewise `look(yawDegrees, pitchDegrees)`, `setMaxSpeed(speed)`, `setOrientToMovement(enabled)`, `jump()`, `jumpWithSpeed(speed)`.
- Entity (Navigation): `entity.navigation().moveTo(destination)` <= `Navigation::moveTo(entity, destination)`; likewise `stop()`, `isMoving()`, `hasPath()`, `remainingDistance()`, `setSpeed(speed)`.
- Entity (Player, controller side): `controller.player().possess(character)` <= `Player::possess(controller, character)`; likewise `unpossess()`, `possessed()`.
- Entity (Player, character side): `character.player().controllerOf()` <= `Player::controllerOf(character)`.
- No handle: `controllerAt(index)` and `localPlayerCount()` take no entity and stay free functions only.

## New enums

None. No row in this module has a closed string or magic-int parameter. Candidate (not proposed, see open questions): `MoveSpace {World, Camera}` for the Movement component's "Move Direction Is" property.

## Moved to other modules

None. Gameplay rows that duplicate rows owned elsewhere are listed above as merges into Gameplay (physics.isGrounded is merged into Movement::isGrounded, see R6).

## Open questions for the owner

1. jump / jumpWithSpeed: keep two functions (chosen; Lua/Python have no overloads), or one `jump(entity, speed = <authored>)`? Source facts conflict on whether speed 0 is a valid jump; needs a check in PhysicsWorld::jumpCharacter before any merge. **Recommendation:** keep two functions and document the speed <= 0 behaviour once verified.
2. Player handles: type them `Entity` (chosen) or introduce distinct `PlayerController` / `PlayerCharacter` handle types? They are HorizonCode instance ids (P::Ref), not entt entities, so Entity is a simplification. **Recommendation:** keep `Entity` and revisit only if a real type-confusion bug shows up.
3. player.character / player.controller merges: dropping them makes "local player's character" two-step (`possessed(controllerAt(0))`). **Recommendation:** keep the merge in the Engine API and keep the HC convenience nodes.
4. Add `Locomotion::maxSpeed(entity)` as a read counterpart of setMaxSpeed? **Recommendation:** yes, it is a one-line getter and makes the setter symmetric.
5. MoveSpace enum for "Move Direction Is" is a component property today; expose as `Locomotion::setMoveSpace(entity, MoveSpace)`? Values (World, Camera) unverified against the component. **Recommendation:** defer until the values are verified in the component.
6. Locomotion::look pitch is accepted but unused; keep or drop? **Recommendation:** keep the parameter for forward compatibility and document it as ignored.
7. Navigation::moveTo changes from three floats to Vec3, changing the Lua/Python call shape. **Recommendation:** accept it per the typed-parameter rule and list it in the migration notes.
8. forwardAmount/rightAmount read local rotation, so children of rotated parents are wrong. **Recommendation:** fix it during the rename by using the world rotation.
