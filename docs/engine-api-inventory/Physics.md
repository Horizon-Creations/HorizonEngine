# Engine::Physics — API inventory (Thema 360)

Module `Engine::Physics` (C++ `Engine::Physics::<Submodule>::fn`, header `<Engine/Physics/<Submodule>.h>`, Lua/Python `horizon.physics.<submodule>.fn`). Submodules: Body, Query, Joint, Simulation. HE::api, old registry ids, flat Lua/Python shims and the C ABI are removed without aliases.

Conventions used below: `Entity` replaces raw int/uint32 ids; `Vec3` is spread as x,y,z only in the C ABI era, never in the new API; `CollisionMask` is a 32-bit bitmask type (bit N = collision channel N, 16 channels in use, `CollisionMask::All` = all bits set, 0 = sees nothing, so the default must be All and not 0). All Query functions return neutral results (miss / empty array) when no physics world exists; Body setters return `bool` (false = no body) for uniformity. All hit points and normals are WORLD space. `teleport` takes a LOCAL position. `RaycastHit` is `Engine::Physics::Query::RaycastHit { bool hit; Entity entity; Vec3 point; Vec3 normal; float distance; int layer; }`; Lua/Python get a table/object with `hit=false` on a miss (no nil/None). HorizonCode keeps the six output pins in the order hit, entity, point, normal, distance, layer.

## Query

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| physics.raycast | raycast(origin: Vec3, direction: Vec3, maxDistance: Float) -> hit, entity, point, normal, distance, layer (pure) | Engine::Physics::Query::raycast | raycast(origin: Vec3, direction: Vec3, maxDistance: float = 1000, layerMask: CollisionMask = All) -> RaycastHit | Raycast | keep (survivor) | Survivor for all raycast rows. Default 1000 is the old Lua/Python default. Direction need not be normalised. |
| physics.raycastLayers | raycastLayers(origin, direction, maxDistance, layerMask: Int) -> 6 outputs (pure) | Engine::Physics::Query::raycast | see physics.raycast | Raycast | merge into Engine::Physics::Query::raycast | The twin existed only because saved HC nodes padded missing inputs with 0; old ids may break. |
| physics.sphereCast | sphereCast(origin, direction, radius: Float, maxDistance: Float) -> 6 outputs (pure) | Engine::Physics::Query::sphereCast | sphereCast(origin: Vec3, direction: Vec3, radius: float, maxDistance: float, layerMask: CollisionMask = All) -> RaycastHit | Sphere Cast | keep (survivor) | Ignores triggers (keep documented). |
| physics.sphereCastLayers | sphereCastLayers(origin, direction, radius, maxDistance, layerMask: Int) -> 6 outputs (pure) | Engine::Physics::Query::sphereCast | see physics.sphereCast | Sphere Cast | merge into Engine::Physics::Query::sphereCast | Same reason as raycastLayers. |
| physics.overlapSphere | overlapSphere(center: Vec3, radius: Float) -> entities: Int[] (pure) | Engine::Physics::Query::overlapSphere | overlapSphere(center: Vec3, radius: float, layerMask: CollisionMask = All) -> Entity[] | Overlap Sphere | keep (survivor) | Survivor for the overlapSphere family. |
| physics.overlapSphereLayers | overlapSphereLayers(center, radius, layerMask: Int) -> entities: Int[] (pure) | Engine::Physics::Query::overlapSphere | see physics.overlapSphere | Overlap Sphere | merge into Engine::Physics::Query::overlapSphere | |
| physics.boxCast | boxCast(origin, halfExtents, rotation: Vec3, direction, maxDistance, layerMask: Int) -> 6 outputs (pure) | Engine::Physics::Query::boxCast | boxCast(origin: Vec3, halfExtents: Vec3, rotation: Vec3, direction: Vec3, maxDistance: float, layerMask: CollisionMask = All) -> RaycastHit | Box Cast | keep | rotation = Euler degrees. `distance` is where the box CENTRE stopped, not the touch point. |
| physics.capsuleCast | capsuleCast(origin, radius, height, rotation: Vec3, direction, maxDistance, layerMask: Int) -> 6 outputs (pure) | Engine::Physics::Query::capsuleCast | capsuleCast(origin: Vec3, radius: float, height: float, rotation: Vec3, direction: Vec3, maxDistance: float, layerMask: CollisionMask = All) -> RaycastHit | Capsule Cast | keep | height = FULL height incl. caps; rotation Euler degrees. |
| physics.overlapBox | overlapBox(center, halfExtents, rotation, layerMask: Int) -> entities: Int[] (pure) | Engine::Physics::Query::overlapBox | overlapBox(center: Vec3, halfExtents: Vec3, rotation: Vec3, layerMask: CollisionMask = All) -> Entity[] | Overlap Box | keep | rotation Euler degrees. |
| physics.overlapCapsule | overlapCapsule(center, radius, height, rotation, layerMask: Int) -> entities: Int[] (pure) | Engine::Physics::Query::overlapCapsule | overlapCapsule(center: Vec3, radius: float, height: float, rotation: Vec3, layerMask: CollisionMask = All) -> Entity[] | Overlap Capsule | keep | Upright capsule, full height; rotation lays it down. |
| physics.raycastAll | raycastAll(origin, direction, maxDistance, layerMask: Int) -> entities[], points[], normals[], distances[], layers[] (pure) | Engine::Physics::Query::raycastAll | raycastAll(origin: Vec3, direction: Vec3, maxDistance: float, layerMask: CollisionMask = All) -> RaycastHit[] | Raycast All | keep | Nearest first, one entry per entity. HC node keeps the five parallel arrays (no list of structs in graphs). |
| lua:raycast (ScriptContext.cpp 1-640) | horizon.raycast(ox,oy,oz,dx,dy,dz, maxDist=1000) -> table{entity,x,y,z,nx,ny,nz,distance} or nil | Engine::Physics::Query::raycast | see physics.raycast | n/a | merge into Engine::Physics::Query::raycast | Flat table with x/y/z/nx/ny/nz and nil on miss is replaced by RaycastHit (point/normal as Vec3, hit=false on miss). Script-visible break accepted. |
| lua:raycast (ScriptContext.cpp 641-1280) | horizon.raycast(ox,oy,oz,dx,dy,dz, maxDist?=1000) -> table or nil | Engine::Physics::Query::raycast | see physics.raycast | n/a | merge into Engine::Physics::Query::raycast | Duplicate listing of the same shim. |
| python:raycast (PyScriptBackend.cpp 1-580) | raycast(ox,oy,oz,dx,dy,dz, maxDist=1000) -> dict or None | Engine::Physics::Query::raycast | see physics.raycast | n/a | merge into Engine::Physics::Query::raycast | Six floats collapse to two Vec3; result object with `.hit`, no None. |
| python:raycast (PyScriptBackend.cpp 581-1160) | raycast(ox,oy,oz,dx,dy,dz, maxDist=1000) -> dict or None | Engine::Physics::Query::raycast | see physics.raycast | n/a | merge into Engine::Physics::Query::raycast | Duplicate listing of the same shim. |
| cabi:HePhysicsServices.raycast | raycast(host, float origin[3], float dir[3], float maxDist, HeRaycastHit* out) -> void | Engine::Physics::Query::raycast | see physics.raycast | n/a | merge into Engine::Physics::Query::raycast | C ABI removed; layer field gained. |
| cabi:HePhysicsServices.sphereCast | sphereCast(host, origin[3], dir[3], radius, maxDist, HeRaycastHit* out) -> void | Engine::Physics::Query::sphereCast | see physics.sphereCast | n/a | merge into Engine::Physics::Query::sphereCast | Trigger-ignoring behaviour stays documented. |
| cabi:HePhysicsServices.overlapSphere | overlapSphere(host, center[3], radius, uint32_t* out, int cap) -> int | Engine::Physics::Query::overlapSphere | see physics.overlapSphere | n/a | merge into Engine::Physics::Query::overlapSphere | Caller buffer and cap dropped; array returned. |
| cabi:he::physics::raycast | raycast(origin: const Vec3&, dir: const Vec3&, maxDist: float) -> RaycastHit | Engine::Physics::Query::raycast | see physics.raycast | n/a | merge into Engine::Physics::Query::raycast | Hit point is WORLD space. |
| cabi:he::physics::sphereCast | sphereCast(origin, dir, radius, maxDist) -> RaycastHit | Engine::Physics::Query::sphereCast | see physics.sphereCast | n/a | merge into Engine::Physics::Query::sphereCast | |
| cabi:he::physics::overlapSphere | overlapSphere(center, radius) -> std::vector<uint32_t> | Engine::Physics::Query::overlapSphere | see physics.overlapSphere | n/a | merge into Engine::Physics::Query::overlapSphere | Two-call buffer dance disappears. |
| cpp:ScriptApi::raycast | raycast(PhysicsWorld*, origin, dir, maxDist) -> ScriptApi::RaycastResult{hit, entityId, point, normal, distance} | Engine::Physics::Query::raycast | see physics.raycast | n/a | merge into Engine::Physics::Query::raycast | RaycastResult becomes Query::RaycastHit (adds layer); PhysicsWorld param becomes implicit scope. Null physics -> miss. |

## Body

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| physics.setVelocity | setVelocity(entity: Int, velocity: Vec3) -> void (exec) | Engine::Physics::Body::setVelocity | setVelocity(entity: Entity, velocity: Vec3) -> bool | Set Velocity | keep (survivor) | m/s, replaces velocity; addImpulse is the additive variant. Drives the character controller if present, else the rigid body. Return type unified to bool like the other setters. |
| physics.getVelocity | getVelocity(entity: Int) -> velocity: Vec3 (pure) | Engine::Physics::Body::velocity | velocity(entity: Entity) -> Vec3 | Get Velocity (Physics) | rename | Zero without body. Overlaps Gameplay::Movement velocity (see open questions). |
| physics.setAngularVelocity | setAngularVelocity(entity: Int, angularVelocity: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::setAngularVelocity | setAngularVelocity(entity: Entity, angularVelocity: Vec3) -> bool | Set Angular Velocity | keep | RADIANS per second, world axes; rigid bodies only. |
| physics.getAngularVelocity | getAngularVelocity(entity: Int) -> angularVelocity: Vec3 (pure) | Engine::Physics::Body::angularVelocity | angularVelocity(entity: Entity) -> Vec3 | Get Angular Velocity | rename | Radians per second. |
| physics.addForce | addForce(entity: Int, force: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::addForce | addForce(entity: Entity, force: Vec3) -> bool | Add Force | keep (survivor) | Newtons, continuous, call every frame; needs a dynamic body. |
| physics.addImpulse | addImpulse(entity: Int, impulse: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::addImpulse | addImpulse(entity: Entity, impulse: Vec3) -> bool | Add Impulse | keep (survivor) | Instant velocity change, call once. |
| physics.addTorque | addTorque(entity: Int, torque: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::addTorque | addTorque(entity: Entity, torque: Vec3) -> bool | Add Torque | keep (survivor) | About world axes. |
| physics.addForceAtPosition | addForceAtPosition(entity: Int, force: Vec3, position: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::addForceAtPosition | addForceAtPosition(entity: Entity, force: Vec3, worldPoint: Vec3) -> bool | Add Force At Position | rename | Parameter renamed worldPoint: the point is WORLD space (unlike teleport). Order unchanged. |
| physics.addImpulseAtPosition | addImpulseAtPosition(entity: Int, impulse: Vec3, position: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::addImpulseAtPosition | addImpulseAtPosition(entity: Entity, impulse: Vec3, worldPoint: Vec3) -> bool | Add Impulse At Position | rename | worldPoint is WORLD. |
| physics.setPosition | setPosition(entity: Int, position: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::teleport | teleport(entity: Entity, localPosition: Vec3, resetVelocity: bool = false) -> bool | Teleport (Physics) | rename (survivor of the teleport family) | Teleports body and transform in one step, no sweep. resetVelocity=false keeps velocity (old setPosition). Not Transform::setPosition: that one needs no body and never answers false. |
| physics.setPositionAndReset | setPositionAndReset(entity: Int, position: Vec3) -> ok: Bool (exec) | Engine::Physics::Body::teleport | see physics.setPosition | Teleport (Physics) | merge into Engine::Physics::Body::teleport | Equals teleport(..., resetVelocity=true): zeroes linear and angular velocity (respawn). |
| physics.hasPhysics | hasPhysics(entity: Int) -> has: Bool (pure) | Engine::Physics::Body::hasBody | hasBody(entity: Entity) -> bool | Has Physics | rename (survivor) | True for rigid body or character controller; false without physics world. HC name kept. |
| lua:setVelocity (ScriptContext.cpp 1-640) | horizon.setVelocity(id, x, y, z) -> void | Engine::Physics::Body::setVelocity | see physics.setVelocity | n/a | merge into Engine::Physics::Body::setVelocity | Flat x,y,z become one Vec3. |
| lua:setVelocity (ScriptContext.cpp 641-1280) | horizon.setVelocity(entityId, vx, vy, vz) -> void | Engine::Physics::Body::setVelocity | see physics.setVelocity | n/a | merge into Engine::Physics::Body::setVelocity | Duplicate listing. |
| python:setVelocity (PyScriptBackend.cpp 1-580) | setVelocity(entity, vx, vy, vz) -> None | Engine::Physics::Body::setVelocity | see physics.setVelocity | n/a | merge into Engine::Physics::Body::setVelocity | Verify the registry row is the superset for character vs body handling (same PhysicsWorld::setVelocity, believed identical). |
| python:setVelocity (PyScriptBackend.cpp 581-1160) | setVelocity(entity, vx, vy, vz) -> None | Engine::Physics::Body::setVelocity | see physics.setVelocity | n/a | merge into Engine::Physics::Body::setVelocity | Duplicate listing. |
| cabi:HePhysicsServices.addForce | addForce(host, uint32_t entity, float force[3]) -> bool | Engine::Physics::Body::addForce | see physics.addForce | n/a | merge into Engine::Physics::Body::addForce | |
| cabi:HePhysicsServices.addImpulse | addImpulse(host, entity, impulse[3]) -> bool | Engine::Physics::Body::addImpulse | see physics.addImpulse | n/a | merge into Engine::Physics::Body::addImpulse | |
| cabi:HePhysicsServices.addTorque | addTorque(host, entity, torque[3]) -> bool | Engine::Physics::Body::addTorque | see physics.addTorque | n/a | merge into Engine::Physics::Body::addTorque | |
| cabi:HePhysicsServices.setVelocity | setVelocity(host, entity, v[3]) -> void | Engine::Physics::Body::setVelocity | see physics.setVelocity | n/a | merge into Engine::Physics::Body::setVelocity | |
| cabi:HePhysicsServices.getVelocity | getVelocity(host, entity, float out[3]) -> void | Engine::Physics::Body::velocity | see physics.getVelocity | n/a | merge into Engine::Physics::Body::velocity | |
| cabi:HePhysicsServices.setPosition | setPosition(host, entity, position[3]) -> bool (LOCAL teleport) | Engine::Physics::Body::teleport | see physics.setPosition | n/a | merge into Engine::Physics::Body::teleport | resetVelocity=false. |
| cabi:HePhysicsServices.setPositionAndReset | setPositionAndReset(host, entity, position[3]) -> bool | Engine::Physics::Body::teleport | see physics.setPosition | n/a | merge into Engine::Physics::Body::teleport | resetVelocity=true. |
| cabi:HePhysicsServices.hasPhysics | hasPhysics(host, entity) -> bool | Engine::Physics::Body::hasBody | see physics.hasPhysics | n/a | merge into Engine::Physics::Body::hasBody | |
| cabi:he::physics::addForce | addForce(entity: uint32_t, force: const Vec3&) -> bool | Engine::Physics::Body::addForce | see physics.addForce | n/a | merge into Engine::Physics::Body::addForce | |
| cabi:he::physics::addImpulse | addImpulse(entity, impulse) -> bool | Engine::Physics::Body::addImpulse | see physics.addImpulse | n/a | merge into Engine::Physics::Body::addImpulse | |
| cabi:he::physics::addTorque | addTorque(entity, torque) -> bool | Engine::Physics::Body::addTorque | see physics.addTorque | n/a | merge into Engine::Physics::Body::addTorque | |
| cabi:he::physics::setVelocity | setVelocity(entity, v: const Vec3&) -> void | Engine::Physics::Body::setVelocity | see physics.setVelocity | n/a | merge into Engine::Physics::Body::setVelocity | Returns bool in the survivor. |
| cabi:he::physics::getVelocity | getVelocity(entity) -> Vec3 | Engine::Physics::Body::velocity | see physics.getVelocity | n/a | merge into Engine::Physics::Body::velocity | |
| cabi:he::physics::setPosition | setPosition(entity, position: const Vec3&) -> bool | Engine::Physics::Body::teleport | see physics.setPosition | n/a | merge into Engine::Physics::Body::teleport | LOCAL space; keeps velocity. |
| cabi:he::physics::setPositionAndReset | setPositionAndReset(entity, position) -> bool | Engine::Physics::Body::teleport | see physics.setPosition | n/a | merge into Engine::Physics::Body::teleport | resetVelocity=true. |
| cabi:he::physics::hasPhysics | hasPhysics(entity) -> bool | Engine::Physics::Body::hasBody | see physics.hasPhysics | n/a | merge into Engine::Physics::Body::hasBody | |
| cpp:ScriptApi::setVelocity | setVelocity(PhysicsWorld*, entityId: uint32_t, v: glm::vec3) -> void | Engine::Physics::Body::setVelocity | see physics.setVelocity | n/a | merge into Engine::Physics::Body::setVelocity | Becomes the implementation behind the survivor; PhysicsWorld param implicit. Document character-controller-first dispatch in the header. |

## Joint

Joints are addressed by the owning Entity (entity A). Handle methods: see "Handles (member functions)".

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| physics.addJoint | addJoint(entityA: Int, entityB: Int, type: Int, anchorA: Vec3, anchorB: Vec3, axis: Vec3, minLimit: Float, maxLimit: Float) -> ok (exec) | Engine::Physics::Joint::add | add(entityA: Entity, entityB: Entity, type: JointType, anchorA: Vec3, anchorB: Vec3, axis: Vec3, minLimit: float, maxLimit: float) -> bool | Add Joint | rename | Idempotent (replaces). Anchors LOCAL. Fixed reads none; Point/Hinge use anchorA; Slider uses axis; Distance uses anchorB. Limits: degrees (hinge), metres (slider); min >= max = no limit. Out-of-range int no longer silently becomes Fixed. Needs physics world and scene. |
| physics.removeJoint | removeJoint(entity: Int) -> ok (exec) | Engine::Physics::Joint::remove | remove(entity: Entity) -> bool | Remove Joint | rename | Removes constraint AND component. |
| physics.hasJoint | hasJoint(entity) -> has: Bool (pure) | Engine::Physics::Joint::has | has(entity: Entity) -> bool | Has Joint | rename | Simulation state: an authored joint whose other end has not spawned reads false. |
| physics.setJointMotor | setJointMotor(entity, targetSpeed: Float, maxForce: Float) -> ok (exec) | Engine::Physics::Joint::setMotor | setMotor(entity: Entity, targetSpeed: float, maxForce: float) -> bool | Set Joint Motor | rename | Hinge/slider only; rad/s or m/s; maxForce <= 0 = motor off; target 0 with force = brake. |
| physics.setJointBreakForce | setJointBreakForce(entity, breakForce: Float) -> ok (exec) | Engine::Physics::Joint::setBreakForce | setBreakForce(entity: Entity, breakForce: float) -> bool | Set Joint Break Force | rename | Newtons; 0 = never breaks. Broken joint removed for good, reported once through onJointBroken. |
| physics.setJointCollideConnected | setJointCollideConnected(entity, collide: Bool) -> ok (exec) | Engine::Physics::Joint::setCollideConnected | setCollideConnected(entity: Entity, collide: bool) -> bool | Set Joint Collide Connected | rename | Default off. |
| physics.pollJointBroken | pollJointBroken() -> entitiesA: Int[], entitiesB: Int[] (exec, drains) | Engine::Physics::Events::onJointBroken | onJointBroken(a: Entity, b: Entity) -> void (event handler; a = owning entity A, b = entity B) | On Joint Broken | replaced by event | Polling removed (R4): the drain-once queue and its "poll in ONE place" hazard disappear, every subscriber gets every break. Fires once per broken joint; the joint is already removed for good when the handler runs. HC: event node with outputs a, b instead of the two parallel arrays. |

## Simulation

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| physics.setGravity | setGravity(gravity: Vec3) -> void (exec) | Engine::Physics::Simulation::setGravity | setGravity(gravity: Vec3) -> void | Set Gravity | keep (survivor) | m/s2, default (0,-9.81,0). Rigid bodies only; character controllers use their own component gravity. |
| physics.getGravity | getGravity() -> gravity: Vec3 (pure) | Engine::Physics::Simulation::gravity | gravity() -> Vec3 | Get Gravity | rename (survivor) | |
| cabi:HePhysicsServices.setGravity | setGravity(host, float g[3]) -> void | Engine::Physics::Simulation::setGravity | see physics.setGravity | n/a | merge into Engine::Physics::Simulation::setGravity | |
| cabi:HePhysicsServices.getGravity | getGravity(host, float out[3]) -> void | Engine::Physics::Simulation::gravity | see physics.getGravity | n/a | merge into Engine::Physics::Simulation::gravity | |
| cabi:he::physics::setGravity | setGravity(g: const Vec3&) -> void | Engine::Physics::Simulation::setGravity | see physics.setGravity | n/a | merge into Engine::Physics::Simulation::setGravity | |
| cabi:he::physics::getGravity | getGravity() -> Vec3 | Engine::Physics::Simulation::gravity | see physics.getGravity | n/a | merge into Engine::Physics::Simulation::gravity | |
| cabi:he::physics::available | available() -> bool | none | none | n/a | remove | C ABI capability probe; with the ABI gone and null-tolerant calls, nothing needs it. |

## Moved to other modules

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| physics.isGrounded | isGrounded(entity: Int) -> grounded: Bool (pure) | Engine::Gameplay::Movement::isGrounded | isGrounded(entity: Entity) -> bool | Is Grounded | merge into Engine::Gameplay::Movement::isGrounded | isGrounded lives only in Gameplay::Movement (owner decision). Character-controller state only (false otherwise); duplicates movement.isGrounded. HC name loses the "(Physics)" suffix when the duplicate is gone. |
| lua:isGrounded (ScriptContext.cpp 1-640) | horizon.isGrounded(id) -> bool | Engine::Gameplay::Movement::isGrounded | see above | n/a | merge into Engine::Gameplay::Movement::isGrounded | |
| lua:isGrounded (ScriptContext.cpp 641-1280) | horizon.isGrounded(entityId) -> bool | Engine::Gameplay::Movement::isGrounded | see above | n/a | merge into Engine::Gameplay::Movement::isGrounded | Duplicate listing. |
| python:isGrounded | isGrounded(entity) -> bool | Engine::Gameplay::Movement::isGrounded | see above | n/a | merge into Engine::Gameplay::Movement::isGrounded | |
| cabi:HePhysicsServices.isGrounded | isGrounded(host, entity) -> bool | Engine::Gameplay::Movement::isGrounded | see above | n/a | merge into Engine::Gameplay::Movement::isGrounded | |
| event:OnBeginOverlap | onBeginOverlap(Int) payload other entity | Engine::Scripting::Events::onBeginOverlap | onBeginOverlap(other: Entity) -> void | On Begin Overlap | move | Trigger contact started. Engine event, belongs with BeginPlay/Tick. No point/normal today. |
| event:OnEndOverlap | onEndOverlap(Int) | Engine::Scripting::Events::onEndOverlap | onEndOverlap(other: Entity) -> void | On End Overlap | move | Trigger contact ended. |
| event:OnHit | onHit(Int) | Engine::Scripting::Events::onHit | onHit(other: Entity) -> void | On Hit | move | Blocking contact started. |
| event:OnHitEnd | onHitEnd(Int) | Engine::Scripting::Events::onHitEnd | onHitEnd(other: Entity) -> void | On Hit End | move | Blocking contact ended. |

## New enums

- JointType (Engine::Physics::JointType, mirrors HE::JointType): Fixed, Point, Hinge, Slider, Distance (0..4).
- CollisionMask (bitmask type, not a closed enum): bit N = collision channel N (channels 0..15, names set in Project Settings > Collision Layers); constants None = 0, All = every bit set (default for every layerMask parameter; 65535 in the old HC pin).

## Handles (member functions)

The free functions above stay; these methods are the second door in.

- `Entity` (body): `entity.body().addForce(force)` <= `Body::addForce(entity, force)`; same shape for `addImpulse`, `addTorque`, `addForceAtPosition(force, worldPoint)`, `addImpulseAtPosition(impulse, worldPoint)`, `setVelocity(v)`, `velocity()`, `setAngularVelocity(w)`, `angularVelocity()`, `teleport(localPosition, resetVelocity = false)`, `hasBody()`.
- `Entity` (joint): `entity.joint().add(other, type, anchorA, anchorB, axis, minLimit, maxLimit)` <= `Joint::add(entityA, entityB, ...)`; `entity.joint().setMotor(targetSpeed, maxForce)`, `.setBreakForce(f)`, `.setCollideConnected(b)`, `.has()`, `.remove()` <= the matching `Joint::*(entity, ...)`.
- Query and Simulation take no handle as first parameter (raycast, overlap*, gravity), so they get no methods.

## Open questions for the owner

1. Velocity overlap: Body::velocity/setVelocity address the character controller first, so Gameplay::Movement::velocity overlaps. Keep both or drop movement.velocity? **Recommendation:** keep both; Body is the low-level "whatever moves this entity" call, Movement the character-facing one, and the notes name which wins.
2. layerMask default: All (not 0) for every Query function; old HC nodes with the *Layers ids break (accepted). Should boxCast/capsuleCast/overlapBox/overlapCapsule also get the default (they were born with a required mask; test_engine_api arity assertions must be updated)? **Recommendation:** yes, give all of them `= All` so the whole Query family reads the same.
3. maxDistance default 1000 only on raycast (legacy Lua/Python default); give sphereCast and the others the same default or keep required? **Recommendation:** keep it required on the other casts; only raycast has a legacy default to honour.
4. teleport: merged setPosition and setPositionAndReset via resetVelocity bool (default false). Confirm the name teleport and that Transform::setPosition stays the general, body-free call. **Recommendation:** confirm both.
5. Body setters now uniformly return bool (setVelocity was void). **Recommendation:** confirm, false = no body is useful to callers and costs nothing.
6. Optional: expose an ignore-entity parameter on Query functions (currently always kNoEntity). **Recommendation:** skip for now; add when a gameplay case (self-excluding ground check) needs it.
