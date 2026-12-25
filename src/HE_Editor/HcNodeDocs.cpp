#include "HcNodeDocs.h"

#include <HorizonScene/EngineApi.h>

#include <string>

namespace HE::Ed::NodeDocs
{
namespace
{
	struct Row { const char* id; const char* doc; };

	// ── The table ────────────────────────────────────────────────────────────
	// In registry order, so a category reads as a group and a gap is visible.
	// Prose without hard line breaks: both places this is shown wrap it
	// themselves (the tooltip at a fixed column, the manual at the reading
	// width), and a baked-in newline fights whichever width it lands in.
	constexpr Row kDocs[] = {

	// ── Debug ────────────────────────────────────────────────────────────────
	{ "Core.Log.info",
	  "Writes a line to the editor's Console panel and to HorizonEngine.log. The "
	  "cheapest way to find out whether an exec chain ran at all." },
	{ "Core.Log.warning",
	  "Writes a warning line to the Console and HorizonEngine.log: something is "
	  "off, but the game can carry on." },
	{ "Core.Log.error",
	  "Writes an error line to the Console and HorizonEngine.log, for what should "
	  "never happen. It does not stop the graph." },
	{ "Core.Debug.drawLine",
	  "Draws a line in the world for Seconds (0 = this frame only). A packaged "
	  "game draws it too, so take debug drawing out before you ship." },
	{ "Core.Debug.drawSphere",
	  "Draws a wireframe sphere in the world for Seconds. Useful for showing what "
	  "an overlap or sphere cast actually covered." },
	{ "Core.Debug.drawBox",
	  "Draws a wireframe box between two world corners for Seconds." },
	{ "Core.Debug.clearDrawings",
	  "Removes every debug shape drawn so far, including ones whose time has not "
	  "run out." },

	// ── Entity ───────────────────────────────────────────────────────────────
	{ "World.Entity.name",
	  "The entity's name as the World Outliner shows it. Empty for an entity that "
	  "does not exist." },
	{ "World.Entity.spawn",
	  "Creates an empty entity at run time and returns it. It has a transform and "
	  "nothing else — add what it needs with the other calls, or use Spawn Class, "
	  "which brings the mesh, the collider, the body and the logic an author gave "
	  "the class." },
	{ "World.Entity.spawnClass",
	  "Creates an instance of a HorizonCode class at this position and returns its "
	  "entity. Unlike Spawn Entity it arrives furnished: the components the class "
	  "carries, its physics body and its graph are all in place before Construct "
	  "and Begin Play run, so its first frame already knows where it stands. "
	  "Rotation stays as the class authored it. An invalid entity, and a log line, if the "
	  "class is unknown or is not an Entity class." },
	{ "World.Entity.spawnClassRotated",
	  "Spawn Class with the rotation stated as well, in Euler degrees. The two are "
	  "separate calls because \"leave the rotation the class authored\" and \"face "
	  "zero degrees\" are different requests, and a defaulted 0,0,0 could not tell "
	  "them apart." },
	{ "World.Entity.destroyObject",
	  "Destroys a spawned object by its reference: the class instance, the entity "
	  "under it and that entity's physics bodies. The counterpart to Spawn Class — "
	  "reach the reference with Get Object On Entity. Destroy Entity is the other "
	  "half of the pair and takes an entity instead." },
	{ "World.Entity.destroy",
	  "Removes the entity and everything parented under it. Any id still held "
	  "elsewhere becomes invalid; check with Is Entity Valid before using one you kept." },
	{ "World.Entity.self",
	  "The entity this graph is running on. 0 in a graph that has none — the Game "
	  "Instance, or a widget that was never attached to one." },
	{ "World.Entity.selfObject",
	  "This graph's own instance as an object reference, for handing to Bind "
	  "Event, Call External or anything else that takes a target." },
	{ "World.Entity.object",
	  "The HorizonCode object running on this entity, if one is. An empty "
	  "reference when the entity carries no class." },
	{ "World.Entity.owner",
	  "The entity an object reference sits on — the inverse of Get Object On Entity." },
	{ "World.Transform.distance",
	  "Straight-line distance between the world positions of two entities, in "
	  "metres. Reads better than subtracting two positions and taking the length. "
	  "-1 when either entity does not exist." },
	{ "World.Entity.setVisible",
	  "Shows or hides whatever the entity draws — mesh, skeletal mesh, light. "
	  "Physics and scripts are untouched; it stops being drawn, not being there." },
	{ "World.Entity.isVisible",
	  "Whether the entity is currently drawn. True for an entity that has nothing "
	  "to draw at all." },
	{ "Storage.SaveGame.saveEntityState",
	  "Stores this entity's flagged attributes (see its Save State component) in "
	  "the active save, keyed by its UUID. Play mode only." },
	{ "Storage.SaveGame.hasEntityState",
	  "Does the active save carry state for this entity?" },
	{ "Storage.SaveGame.applyEntityState",
	  "Applies every attribute the active save carries for this entity back onto "
	  "it. Partial: what the save lacks stays as it is. Play mode only." },
	{ "World.Entity.hasTag",
	  "True when the entity carries this tag (exact, case-sensitive: \"Coin\" is "
	  "not \"coin\"). False for an invalid entity." },
	{ "World.Entity.addTag",
	  "Gives the entity this tag. A tag it already has is not added twice; an "
	  "empty name is ignored. Saved with the scene like the Tags component." },
	{ "World.Entity.removeTag",
	  "Takes this tag off the entity. A tag it does not have is no error." },
	{ "World.Entity.tags",
	  "Every tag of the entity, sorted by name. Empty when it has none or is "
	  "invalid." },
	{ "World.Entity.parent",
	  "The entity this one hangs on. Nothing (0) for an entity at the top level." },
	{ "World.Entity.setParent",
	  "Hangs the entity, with everything under it, on another one; no parent takes "
	  "it to the top level. With Keep World it stays where it is, without it keeps "
	  "its local offset and jumps to that place under the new parent. False when "
	  "the parent is the entity itself, is under it or no longer exists. When Set "
	  "Position or Set Rotation moves the parent later, static and kinematic "
	  "bodies come along; a dynamic body and a character keep their own place." },
	{ "World.Entity.children",
	  "The entities directly under this one, in the Outliner's order. Deeper "
	  "levels are not in the list; ask each child for its own." },

	// ── Transform ────────────────────────────────────────────────────────────
	{ "World.Transform.position",
	  "LOCAL position in metres: for a child entity this is its offset from the "
	  "parent, not where it ends up. Use Get World Position for that. Without a "
	  "parent the two are the same, which is why the difference only shows up on "
	  "the first attached object." },
	{ "World.Transform.setPosition",
	  "Moves the entity to a LOCAL position — relative to its parent, if it has "
	  "one. It teleports: nothing sweeps for collisions on the way, so a physics "
	  "body can end up inside a wall. Colliders and triggers below it come along, "
	  "dynamic bodies and characters do not. For a character use Move instead." },
	{ "World.Transform.worldPosition",
	  "Where the entity actually stands, with every parent taken into account. "
	  "Composed on the spot from the parent chain, so it is true even for an "
	  "entity that moved or was spawned this frame." },
	{ "World.Transform.setWorldPosition",
	  "Puts the entity at a world position whatever its parents are doing, by "
	  "converting through them. Teleports like Set Position." },
	{ "World.Transform.rotation",
	  "Rotation as euler angles in degrees (X pitch, Y yaw, Z roll)." },
	{ "World.Transform.setRotation",
	  "Turns the entity to these euler angles in degrees. Y is the one that turns "
	  "a standing character to face elsewhere." },
	{ "World.Transform.worldRotation",
	  "Which way the entity is really turned, with every parent taken into "
	  "account, as euler angles in degrees. Without a parent it is the same three "
	  "numbers as Get Rotation." },
	{ "World.Transform.setWorldRotation",
	  "Turns the entity to these euler angles in the world, whatever its parents "
	  "are doing, by converting through them. A physics body turns along and keeps "
	  "its velocity. Under an unevenly scaled parent it is the closest rotation "
	  "there is." },
	{ "World.Transform.lookAt",
	  "Turns the entity so that its forward direction points at a place in the "
	  "world, upright and without roll. It tilts up and down as well: for a "
	  "standing character pass a target at its own height. A target straight above "
	  "keeps the heading, one at the entity's own place does nothing." },
	{ "World.Transform.scale",
	  "Scale per axis. 1 is the mesh at its authored size." },
	{ "World.Transform.setScale",
	  "Resizes the entity. A physics collider follows the scale only "
	  "approximately — for anything that has to collide accurately, scale the "
	  "collider's own extents." },

	// ── Physics ──────────────────────────────────────────────────────────────
	{ "Physics.Query.raycast",
	  "Fires a ray from Origin along Direction and reports the first thing it "
	  "hits. Direction does not have to be normalised. Hit is false when nothing "
	  "is in the way, and the other outputs are then meaningless — always branch "
	  "on Hit first. Layer Mask is a bitfield of collision layers (1 is layer 0, "
	  "2 is layer 1, 65535 is all of them, 0 sees nothing); Excluded lists "
	  "entities the ray passes through, such as the caster itself. Surface is the "
	  "text of the Surface row on the Collider that was hit. A ray's Contact is its "
	  "Point and its Depth 0; the casts with a width fill them." },
	{ "Physics.Query.sphereCast",
	  "Like Raycast, but sweeps a sphere of Radius along the ray, so it catches "
	  "what a thin ray slips past — a gap between two crates, the edge of a step. "
	  "It ignores triggers. Layer Mask and Excluded work as on Raycast: a camera "
	  "boom sees the walls and leaves the player out. Point is where the sphere's "
	  "centre stopped, Contact where the two touch; Depth is how far the sphere was "
	  "inside already where it started, 0 otherwise." },
	{ "Physics.Query.overlapSphere",
	  "Every entity whose collider overlaps this sphere, as an array. The "
	  "explosion-radius query; walk the result with a For Each. Layer Mask and "
	  "Excluded narrow it, as on Raycast." },
	{ "Physics.Query.boxCast",
	  "Sweeps a box along a direction and reports the first thing it touches. "
	  "Half Extents is half the box's size on each axis, Rotation is its tilt in "
	  "degrees, the same numbers the Details panel shows for an entity. Layer "
	  "Mask is a bitfield: 1 is layer 0, 2 is layer 1, 65535 is all of them. "
	  "Distance is where the box's centre stopped, not where it touched: that is "
	  "Contact. Depth works as on Sphere Cast." },
	{ "Physics.Query.capsuleCast",
	  "Sweeps a capsule along a direction: the query that asks whether a "
	  "character fits through a gap, using that character's own Radius and "
	  "Height. Height is the full height including both rounded ends. Rotation "
	  "tilts the capsule in degrees, Layer Mask is a bitfield as on the other "
	  "casts, and Contact and Depth work as on Sphere Cast." },
	{ "Physics.Query.overlapBox",
	  "Every entity whose collider is inside this box right now, as an array. "
	  "Half Extents is half the box's size on each axis and Rotation turns it, "
	  "both in the same units the Details panel uses. A room, a corridor or a "
	  "selection rectangle, where Overlap Sphere would also catch the corners." },
	{ "Physics.Query.overlapCapsule",
	  "Every entity inside an upright capsule, as an array. Height is the full "
	  "height including both ends, and Rotation lays it on its side if you want "
	  "that. The query a respawn makes before it puts a player somewhere: is "
	  "anybody already standing there?" },
	{ "Physics.Query.raycastAll",
	  "Fires a ray and reports EVERY body along it rather than the first, nearest "
	  "first. The six outputs are parallel arrays, so index 3 of Points belongs "
	  "to index 3 of Entities. A shot that passes through two enemies, or a line "
	  "of sight that has to know it crossed a window. Each entity appears once." },
	{ "Physics.Joint.add",
	  "Ties two rigid bodies together. Type picks the kind: Fixed welds them, "
	  "Point is a ball socket, Hinge turns on one axis, Slider travels along one, "
	  "Distance keeps two points apart like a rope. Anchors are local to their "
	  "own entity, Min and Max Limit are degrees for a hinge and metres for a "
	  "slider, and Min above Max means no limit." },
	{ "Physics.Joint.remove",
	  "Cuts an entity's joint, both the constraint and the component, so it does "
	  "not come back the next time the scene is loaded. The call that drops a "
	  "grapple line or breaks a chain apart on purpose." },
	{ "Physics.Joint.has",
	  "True while this entity is actually jointed to something in the "
	  "simulation. A joint whose other end has not spawned yet is authored but "
	  "not built, and this reports the simulation rather than the component." },
	{ "Physics.Joint.setMotor",
	  "Drives a hinge or a slider under its own power: the door swings open, the "
	  "platform rises. Target Speed is radians per second for a hinge and metres "
	  "per second for a slider. Max Force is the switch — zero turns the motor "
	  "off, and a target of zero with force behind it is a brake that holds the "
	  "joint still. The other three joint types have no motor." },
	{ "Physics.Joint.setBreakForce",
	  "How much force this joint carries before it lets go, in newtons; 0 never "
	  "breaks. When it breaks the joint is gone for good — the component with it "
	  "— and On Joint Broken fires once with both entities." },
	{ "Physics.Joint.setCollideConnected",
	  "Whether the two jointed bodies may touch each other. Off by default, "
	  "which is what a chain of overlapping links needs; on for a door that must "
	  "not swing through its own frame." },
	{ "Physics.Body.setVelocity",
	  "Sets a body's velocity in metres per second outright, discarding whatever "
	  "it had: the character controller when the entity has one, the rigid body "
	  "otherwise. A character's is relative to the ground it stands on. For a nudge "
	  "use Add Impulse. Ok is false without a body." },
	{ "Physics.Body.velocity",
	  "The body's current velocity in metres per second. Zero for an entity "
	  "without a physics body. A character's is relative to the ground it stands "
	  "on: 0 on a moving platform." },
	{ "Physics.Body.addForce",
	  "Adds a continuous force (newtons) for this tick — call it every frame while "
	  "it should push. Returns false when the entity has no dynamic body, which is "
	  "the usual reason nothing moves." },
	{ "Physics.Body.addImpulse",
	  "Adds an instant change in momentum: a jump, a hit, an explosion. Call it "
	  "once, not every frame." },
	{ "Physics.Body.addTorque",
	  "Adds rotational force about the world axes, spinning the body." },
	{ "Physics.Body.addForceAtPosition",
	  "A continuous force applied at a point rather than through the middle, so "
	  "it turns the body as well as moving it. Position is a point in the WORLD, "
	  "not an offset inside the entity, so a raycast hit point can be wired "
	  "straight into it. Call it every frame while it should push." },
	{ "Physics.Body.addImpulseAtPosition",
	  "An instant push at a point rather than through the middle: the crate "
	  "tumbles away from the blast instead of sliding away from it. Position is a "
	  "point in the WORLD, so a hit point wires straight in. Call it once, not "
	  "every frame." },
	{ "Physics.Body.setAngularVelocity",
	  "Sets how fast the body spins, in RADIANS per second about the world axes "
	  "and not in degrees. One full turn a second is about 6.28. It turns rigid "
	  "bodies only: a character controller is kept upright and does not spin." },
	{ "Physics.Body.angularVelocity",
	  "How fast the body is spinning, in RADIANS per second about the world axes "
	  "and not in degrees. Zero for an entity without a rigid body." },
	{ "Physics.Simulation.setGravity",
	  "Sets gravity for the WHOLE physics world, not for one entity. The default "
	  "is (0, -9.81, 0)." },
	{ "Physics.Simulation.gravity",
	  "The physics world's gravity vector." },
	{ "Physics.Body.teleport",
	  "Teleports the entity's physics body and its transform to this LOCAL "
	  "position in one step. Nothing sweeps on the way. Reset Velocity zeroes the "
	  "linear and angular velocity on arrival — what a respawn wants, so a player "
	  "put back at a checkpoint does not keep the fall that killed them." },
	{ "Physics.Body.hasBody",
	  "Whether the entity has a rigid body or a character controller at all. False "
	  "without a physics world, and the honest answer to why a force did nothing." },

	// ── Material ─────────────────────────────────────────────────────────────
	{ "Rendering.Material.param",
	  "Reads one named parameter of the entity's material as a colour. The name is "
	  "the one the material graph's Param node declares; all four components are "
	  "stored, whatever the shader reads. It reads the material asset's value, not "
	  "an override set on this entity's Details panel." },
	{ "Rendering.Material.setParam",
	  "Writes one named parameter of the entity's material. It writes the material "
	  "ASSET, not this entity: every entity using the same material changes with "
	  "it, while an entity whose Details panel overrides this parameter keeps its "
	  "override. Ok is false when the entity has no material or the parameter is "
	  "not declared." },

	// ── Animator ─────────────────────────────────────────────────────────────
	{ "Animation.Animator.setParam",
	  "Writes a named parameter of the entity's animator state machine — the "
	  "values its transitions test. This is how gameplay drives animation: set "
	  "Speed, let the graph decide between walk and run." },
	{ "Animation.Animator.param",
	  "Reads a named animator parameter back. 0 for an unknown name or an entity "
	  "without an animator." },
	{ "Animation.Animator.state",
	  "The name of the state playing right now, as the animator asset spells it. "
	  "Empty when there is no state machine." },
	{ "Animation.Animator.notifiesOf",
	  "The notify names written on an animation clip's timeline, for the clip "
	  "picked in the Clip pin. Notify names are free text with nothing checking them, so a "
	  "misspelled one fires nothing and says nothing — this is how to see what a "
	  "clip actually carries. Empty for an unknown path or a clip without any." },
	{ "Animation.Animator.setLayerWeight",
	  "How strongly one animation layer is laid over the base pose, 0 to 1. The "
	  "layer is named the way it is named in the Animation Layers component — by "
	  "name and not by position, because reordering the stack must not silently "
	  "fade a different body part. Clamped; unknown names do nothing." },
	{ "Animation.Animator.layerWeight",
	  "The weight an animation layer is currently at. 0 for an unknown layer or "
	  "an entity without an Animation Layers component." },
	{ "Animation.Animator.playLayer",
	  "Restarts one layer's own playhead at 0, so a one-shot layer (a reload, a "
	  "flinch) plays again instead of resuming where it stopped. The weight is "
	  "left alone: fading in is a separate decision and usually takes frames." },
	{ "Animation.Animator.layerNames",
	  "The layer names on an entity, in the order they are laid onto the base "
	  "pose. Layer names are free text with nothing checking them, so this is how "
	  "to see what a character actually carries." },

	// ── Sequence ─────────────────────────────────────────────────────────────
	{ "Animation.Sequence.play",
	  "Starts the cutscene on the entity's Sequence Player — from the top, from "
	  "where Set Sequence Time put it, or on from a pause. Started is false when "
	  "the entity has no Sequence Player or is switched off. When the cutscene is "
	  "over, the entity receives the animation notify \"SequenceFinished\"." },
	{ "Animation.Sequence.pause",
	  "Holds the cutscene's clock and its sounds. The actors, the camera and the "
	  "input lock stay with the cutscene; Play Sequence carries on from here." },
	{ "Animation.Sequence.stop",
	  "Ends the cutscene and rewinds it to 0: its sounds stop, the camera goes "
	  "back to gameplay and the input lock lifts. A cutscene that was running "
	  "sends \"SequenceFinished\" — so a skip button is this node, and whatever "
	  "waits for the end runs after a skip too." },
	{ "Animation.Sequence.setTime",
	  "Jumps the cutscene to a time in seconds. Nothing between the old and the "
	  "new time fires or sounds. Clamped to the sequence's length, wrapped for a "
	  "looping player; a stopped cutscene shows the new moment once." },
	{ "Animation.Sequence.time",
	  "Where the cutscene's playhead stands, in seconds. 0 for an entity without "
	  "a Sequence Player." },
	{ "Animation.Sequence.duration",
	  "How long the entity's sequence is, in seconds. 0 while the sequence is "
	  "still loading and for an entity without a Sequence Player." },
	{ "Animation.Sequence.isPlaying",
	  "True while the cutscene's clock runs. False when it is stopped, finished "
	  "or paused." },
	{ "Animation.Sequence.bindSlot",
	  "Plays one of the sequence's actors with a different entity — how \"the "
	  "player\", spawned at runtime, gets into a cutscene authored against a "
	  "stand-in. Binding is the actor's name in the sequence, not a number. "
	  "Works before the sequence has loaded; an empty target puts the authored "
	  "actor back." },

	// ── Particles ────────────────────────────────────────────────────────────
	{ "Rendering.Effects.particleEmitter",
	  "The particle emitter on an entity, for Play Effect, Stop Effect and Burst "
	  "Particles. Those do nothing when the entity has no Particle System." },
	{ "Rendering.Effects.ParticleEmitter.burst",
	  "Emits a number of particles at once from an entity's Particle System, "
	  "ignoring its emit rate entirely. This is what a hit, a muzzle flash or a "
	  "footstep is: so many at a moment, which a rate cannot express — an emit "
	  "rate high enough to look instant depends on the frame rate. It answers how "
	  "many were actually made, which can be fewer than asked for when the "
	  "emitter's Max Particles is already reached." },
	{ "Rendering.Effects.ParticleEmitter.play",
	  "Starts the emitter, or starts it again from the beginning. A one-shot that "
	  "has already run needs this to run a second time: it resets the burst it has "
	  "emitted, so firing the same effect twice fires it twice. Particles still in "
	  "the air are left alone, which is what lets a fast repeat overlap its own "
	  "tail." },
	{ "Rendering.Effects.ParticleEmitter.stop",
	  "Stops the emitter producing anything more, while the particles already out "
	  "live out their lifetime and fade normally. Deliberately not the same as "
	  "hiding the entity, which leaves it simulating unseen, nor the same as a "
	  "pause, which would freeze a cloud of smoke in mid-air." },
	{ "Rendering.Effects.ParticleEmitter.isPlaying",
	  "Whether the effect is still running — either still emitting, or with "
	  "particles still alive. It goes false the moment a one-shot has completely "
	  "finished, which is how a graph waits for an effect instead of guessing a "
	  "duration." },
	{ "Rendering.Effects.ParticleEmitter.setRateScale",
	  "How many particles per second this one emitter makes, as a factor on what "
	  "the effect was authored with: 1 is as authored, 0 pauses the emission. Cheap "
	  "enough to set every frame, which is what a thruster that follows the "
	  "throttle does." },
	{ "Rendering.Effects.ParticleEmitter.setSpeedScale",
	  "How fast this emitter's particles leave it, as a factor on the authored "
	  "speed. It counts for particles made from now on; what is already in the air "
	  "flies on as it did." },
	{ "Rendering.Effects.ParticleEmitter.setSizeScale",
	  "How large this emitter's particles are drawn, as a factor on the authored "
	  "start and end size. Every particle changes at once, the live ones included." },
	{ "Rendering.Effects.ParticleEmitter.setLifetimeScale",
	  "How long this emitter's particles live, as a factor on the authored "
	  "lifetime. Together with the speed it is the length of a flame. It counts for "
	  "particles made from now on." },

	// ── Movement ─────────────────────────────────────────────────────────────
	{ "Gameplay.Movement.speed",
	  "How fast the character is moving across the ground, in metres per second, "
	  "ignoring any vertical motion. The value an animator's walk/run blend wants." },
	{ "Gameplay.Movement.verticalSpeed",
	  "The character's vertical speed in metres per second: positive rising, "
	  "negative falling, 0 while standing, also on a moving lift. What tells a "
	  "jump from a fall." },
	{ "Gameplay.Movement.isGrounded",
	  "Is the character standing on something? Read from the character controller, "
	  "so it is the same answer physics used this tick." },
	{ "Gameplay.Movement.velocity",
	  "The character's own velocity in metres per second, relative to the ground "
	  "it stands on: zero when it stands on a moving ship. Add Get Ground Velocity "
	  "for the speed in the world." },
	{ "Gameplay.Movement.ground",
	  "What the character is standing on: the entity, the point under its feet, "
	  "which way the ground leans, its collision layer and the Surface text of its "
	  "Collider. Known from the last physics step, so it costs no ray, and Distance "
	  "is always 0. Hit is false in the air; on a slope too steep to stand on it is "
	  "still true while Is Grounded is false, which is how a slide finds out which "
	  "way is down." },
	{ "Gameplay.Movement.groundVelocity",
	  "The velocity the ground carries the character with, in metres per second: "
	  "that of the platform under its feet, and after a jump off it the horizontal "
	  "part, kept until it lands. Add it to Get Velocity for the speed in the "
	  "world. Zero on ground that is moved by setting its position, because that "
	  "has no velocity, and on a dynamic body lighter than the character, which "
	  "does not carry it." },
	{ "Gameplay.Movement.forwardAmount",
	  "How fast the character moves the way it is facing, in metres per second: "
	  "positive ahead, negative backwards, 0 when still or moving sideways. It is a "
	  "speed and not a -1 to 1 fraction, so divide by Get Speed for that. One half "
	  "of a locomotion blend space." },
	{ "Gameplay.Movement.rightAmount",
	  "The sideways half of the same pair, also in metres per second: negative "
	  "strafing left, positive strafing right." },

	// ── Locomotion ───────────────────────────────────────────────────────────
	{ "Gameplay.Locomotion.move",
	  "Tells the character to move in a direction this frame; the length is the "
	  "throttle, 0 to 1, and anything longer is cut back to 1. The direction is "
	  "read as the Movement component's \"Move Direction Is\" says: World by "
	  "default, the main camera's heading for a Player Character. Up and down are "
	  "ignored. It has to "
	  "be called every frame it should move — the intent is cleared at the end of "
	  "each one, so a missed frame reads as \"stopped\" rather than as \"keep "
	  "going\". Two calls in one frame add up." },
	{ "Gameplay.Locomotion.look",
	  "Turns the character by Yaw Degrees this frame and tilts the camera rig "
	  "that follows it by Pitch Degrees, within the rig's pitch limits. Both add "
	  "up over the frame's calls; a rig that follows another entity ignores it." },
	{ "Gameplay.Locomotion.maxSpeed",
	  "The character's top speed in metres per second at full input, as Set Max "
	  "Speed left it. Zero when the entity has no Movement component." },
	{ "Gameplay.Locomotion.setMaxSpeed",
	  "The character's top speed in metres per second at full input. Changing it "
	  "is how sprinting and wading are done." },
	{ "Gameplay.Locomotion.setOrientToMovement",
	  "Whether the character turns to face the way it walks. Switch it off while "
	  "something else owns the facing — a camera rig with coupled rotation, an "
	  "aim mode." },
	{ "Gameplay.Locomotion.setMoveSpace",
	  "The space Move reads its direction in, the Movement component's Move "
	  "Direction Is: World axes, or Camera (forward is where the camera looks, "
	  "flattened onto the ground). No effect without a Movement component." },
	{ "Gameplay.Locomotion.moveSpace",
	  "The space Move currently reads its direction in, World or Camera. World "
	  "when the entity has no Movement component." },
	{ "Gameplay.Locomotion.jump",
	  "Throws the character upward. Speed is the upward speed in metres per "
	  "second; leave it unwired (or 0) for the Jump Speed its Character "
	  "Controller was authored with, or give one for a charged jump or a low hop. "
	  "Unlike Move this is a single event: call it once when the button goes down. "
	  "It returns whether the character actually left the ground, and refuses in "
	  "mid-air, which is what stops a held button from flying. A jump asked for "
	  "within a tenth of a second of walking off a ledge is still granted. Works "
	  "for every character, not just the player's." },

	// ── Navigation ───────────────────────────────────────────────────────────
	{ "Gameplay.Navigation.moveTo",
	  "Sends a Nav Agent walking to a world position (Destination): the route across the baked "
	  "nav mesh is searched right here, and then followed over the next frames "
	  "without anything else being called. The one node an enemy needs in order to "
	  "come after the player. It answers whether the walk started, and the answer "
	  "is worth branching on, because a false means the agent will not move at "
	  "all: no nav mesh has been baked, the destination is off the walkable "
	  "surface, or the two ends sit on parts of the level that do not connect. A "
	  "refused call also stops an agent that was already walking somewhere. For a "
	  "target that keeps moving, simply call it again — each call replans from "
	  "where the agent stands." },
	{ "Gameplay.Navigation.stop",
	  "Halts the agent where it stands and throws its route away. The way to break "
	  "off a chase or hold a patrol still during a conversation. It leaves the "
	  "destination as it was, so Move To starts a fresh walk afterwards." },
	{ "Gameplay.Navigation.isMoving",
	  "Is this agent walking a route right now? It falls to false by itself the "
	  "moment the agent arrives, which is how a patrol knows it is time to hand "
	  "out the next waypoint." },
	{ "Gameplay.Navigation.hasPath",
	  "Whether the agent is holding a route it can still follow. Is Moving is the "
	  "order that was given; this is whether there turned out to be a way. Telling "
	  "the two apart is how \"walking\" is distinguished from \"was sent somewhere "
	  "it cannot reach\"." },
	{ "Gameplay.Navigation.remainingDistance",
	  "How far the agent still has to walk, measured in metres along the route's "
	  "corners rather than straight through the walls between. Good for slowing an "
	  "NPC down near its goal, or for deciding that a chaser is close enough to "
	  "strike. It is -1, never 0, whenever there is no route to measure — an agent "
	  "standing still, or one that has just arrived — so compare against 0 only "
	  "after Has Path says there is something to compare." },
	{ "Gameplay.Navigation.setSpeed",
	  "The speed in metres per second at which the agent walks its route from now "
	  "on. The current route is kept and only the pace changes, so this is how one "
	  "guard strolls a patrol and then charges. It is the Nav Agent's own speed, "
	  "not the character's Max Speed, which belongs to input-driven movement; a "
	  "negative value is taken as standing still." },

	// ── Water ────────────────────────────────────────────────────────────────
	{ "World.Water.createLake",
	  "Makes a lake of a closed Spline over a Landscape, the way the editor's Create "
	  "Lake button does: water at Level (a world height), and with Dig a bed Depth "
	  "metres below it that slopes back up to the old ground over Bank metres. Returns "
	  "the lake's Water Body, invalid when it could not be made: the entity is not a "
	  "landscape, the spline is not closed with three points, it already is a lake, or "
	  "it lies off the landscape. Afterwards the spline's points reshape the water by "
	  "themselves; the ground is only dug again by Dig Lake." },
	{ "World.Water.createLakeAtGround",
	  "The same as Create Lake, with the water level taken from the ground instead of "
	  "typed: the lowest ground under the spline's outline, read before anything is "
	  "dug, plus Above metres. Good for a lake that has to sit in a hollow whatever "
	  "height the landscape stands at. Returns the Water Body, invalid when it failed." },
	{ "World.Water.reshapeLake",
	  "Brings the water of a lake in line with its spline right now and returns how "
	  "many water cells changed, or -1 when the spline is not a lake. The world does "
	  "this by itself every frame, so call it only when you need the answer at once. "
	  "Water painted onto the lake with the brush stays; the ground is never touched." },
	{ "World.Water.digLake",
	  "Digs the lake's bed again under its current outline: Depth metres below the "
	  "water level with a Bank slope. Moving the spline never digs, so this is what "
	  "gives a reshaped lake its new bed. Returns how many ground points were lowered, "
	  "or -1 when the spline is not a lake. The ground is only ever lowered." },
	{ "World.Water.setLakeLevel",
	  "Moves the surface of a lake to a world height. The outline and the ground stay "
	  "where they are, so a lake that is raised floods its banks and one that is "
	  "lowered leaves a wider shore. False when the spline is not a lake." },
	{ "World.Water.removeLake",
	  "Takes a lake's water away and cuts its link to the spline. The spline entity "
	  "and the ground that was dug stay. False when the spline is not a lake." },
	{ "World.Water.convertToLake",
	  "Turns a pond that was painted with the brush into a lake: creates a closed "
	  "spline around its outline, a child of the Landscape, and gives the pond to it. "
	  "The water keeps its level; its ragged edge becomes the smooth curve, an island "
	  "is filled and a separate small piece stays as painted water. Returns the new "
	  "spline, or no entity when the body is not a pond or too small to outline." },
	{ "World.Water.paint",
	  "One full-strength dab of the water brush at a world point: on water it widens "
	  "that body at its own level, on dry ground it starts a new pond a little above "
	  "the ground. Returns how many water cells changed. Call it repeatedly along a "
	  "path to paint a stream bed or a flood." },
	{ "World.Water.erase",
	  "One dab of the eraser at a world point: water is taken out of every body under "
	  "it, painted ponds and lakes alike. A lake keeps its body and its spline, a pond "
	  "with no water left is gone. Returns how many water cells changed." },
	{ "World.Water.bodyAt",
	  "The body of water at a world point on a Landscape, invalid when the "
	  "ground there is dry. Use it to ask whether a point is wet, or which of two "
	  "lakes it is in." },
	{ "World.Water.levelAt",
	  "Whether a world point on a Landscape is under water, and if so the world "
	  "height of the surface there. Level is 0 when it is dry, so read Is Wet first." },
	{ "World.Water.lakeBody",
	  "The Water Body of the lake a spline draws, invalid when the spline is not a lake. "
	  "Pair it with Count Wet Cells to ask how big the lake is." },
	{ "World.Water.lakeSpline",
	  "The spline a body of water was drawn from, none when the body is a painted pond "
	  "or does not exist. The way back from Water Body At to something you can move." },
	{ "World.Water.wetCellCount",
	  "How many cells of a Landscape's water grid are wet: those of one body, or of "
	  "all water when Body is invalid (unwired). A cell is Landscape size divided by the grid "
	  "resolution on a side, so this is an area, not a count of lakes." },
	{ "World.Water.surfaceAt",
	  "Whether there is water at a world point and how high its surface stands there, "
	  "waves included: the height the water physics floats bodies on. Needs no "
	  "Landscape, the highest surface wins where several overlap. Wet is false when "
	  "the ground stands above the water or there is none, and Height is then 0, so "
	  "read Is Wet first. While the game plays the waves move with the physics clock; "
	  "outside play the surface stands at its level plus the waves at time zero." },
	{ "World.Water.depthAt",
	  "How many metres of water lie over the ground at a world point, waves "
	  "included; 0 when it is dry. The question a swimming or wading check asks: "
	  "knee-deep, over the head, or a puddle." },
	{ "World.Water.flowAt",
	  "The current at a world point in metres per second, in world axes: the "
	  "landscape's turn is already in it. Zero where it is dry or the water stands "
	  "still. A river sets it with the Flow fields of its body of water in the "
	  "Landscape panel, or with Set Water Flow." },
	{ "World.Water.submergedShare",
	  "How much of an entity's body is under water, from 0 to 1, as of the latest "
	  "physics step: 0.5 is a crate that floats half out, 1 is a stone on the bed. 0 "
	  "for an entity that is not in water or has no physics body. Read it to know "
	  "whether something is afloat, wading or dry." },
	{ "World.Water.buoyancy",
	  "How many times its own weight the water lifts an entity's body right now: 1 "
	  "means it floats where it is, more than 1 means it rises, less than 1 means it "
	  "sinks (a stone is about 0.4 however deep). It is the water's density over the "
	  "body's, times the share under water. 0 for an entity that is not in water." },
	{ "World.Water.disturb",
	  "Raises a ring on the water at a world point: a footstep, a shot, a thrown "
	  "stone. Radius is the size it starts at in metres (0.05 to 6), Strength runs "
	  "from 0 to 1. The ring travels with the current. It only draws the water "
	  "material's ripple and moves no body, it shows while the game plays and on "
	  "every surface that uses the engine water material." },
	{ "World.Environment.fadeSeason",
	  "Sets the season over a number of seconds instead of at once: 0 spring, 1 "
	  "summer, 2 autumn, 3 winter. It takes the short way round the year, so from "
	  "winter (3) to spring (0) it runs forward. 0 seconds sets it at once, and "
	  "Set Season during a fade ends the fade. A Weather component in the scene "
	  "leaves the season alone: snow on the ground stays the weather's." },
	{ "World.Water.setFlow",
	  "Sets the current of one body of water, in world metres per second on X and "
	  "Z (held to 50 either way); Terrain is the landscape and Body the one from "
	  "Water Body At. A body floating in that water is pulled toward it. False when "
	  "the entity is no landscape or the body does not exist. Density, damping and "
	  "the on/off switch are set in the Landscape panel." },
	{ "World.Water.WaterBody.isValid",
	  "Whether a Water Body names a body at all. Water Body At answers an invalid one "
	  "for dry ground, Create Lake for a lake it could not make. A body that was valid "
	  "can still have been erased since; Count Wet Cells says how much water it has." },

	// ── UI ───────────────────────────────────────────────────────────────────
	{ "UI.Hud.text",
	  "The text of a UI Text element, by entity. Empty for an element that is not "
	  "one." },
	{ "UI.Hud.setText",
	  "Replaces a UI Text element's text. The usual way a score, a timer or a "
	  "subtitle reaches the screen." },
	{ "UI.Hud.color",
	  "The element's colour, alpha included: an Image's tint, else a Text's colour, "
	  "else a Button's normal colour. White for an element with none of the three." },
	{ "UI.Hud.setColor",
	  "Sets the element's colour. On an Image element it is the tint over the "
	  "texture, on a Text element the text itself, on a Button its normal colour. "
	  "Any other element ignores it." },
	{ "UI.Hud.isVisible",
	  "Is this UI element currently shown?" },
	{ "UI.Hud.setVisible",
	  "Shows or hides one UI element. Hiding a container hides everything inside "
	  "it, and a hidden element stops receiving clicks." },
	{ "UI.Hud.position",
	  "The element's position inside its canvas, in UI units from its anchor." },
	{ "UI.Hud.setPosition",
	  "Moves a UI element inside its canvas. Measured from its anchor, so what "
	  "this means depends on which corner or edge the element is anchored to." },
	{ "UI.Hud.size",
	  "The element's width and height in UI units." },
	{ "UI.Hud.setSize",
	  "Resizes a UI element. A stretched anchor overrides this on the axes it "
	  "stretches." },
	{ "UI.Hud.setMaterialParam",
	  "Sets a material parameter for a UI Image element that uses a material — a "
	  "progress bar's fill, a shader-driven panel. It writes the MATERIAL ASSET, "
	  "not the element: every element and entity using the same material changes "
	  "with it, so give an element that needs its own value its own material. Ok "
	  "is false when the element has no material or the parameter is not "
	  "declared." },
	{ "UI.Hud.setImage",
	  "Changes the picture a UI Image element shows. An empty texture takes it "
	  "away and leaves the plain tinted rectangle; a material on the element "
	  "covers the picture. Ok is false, and nothing changes, when the element has "
	  "no Image or the texture does not load." },
	{ "UI.Hud.rotation",
	  "The element's own rotation in degrees, clockwise. What it inherits from "
	  "the elements above it is not included." },
	{ "UI.Hud.setRotation",
	  "Turns a UI element about its pivot, in degrees clockwise: a compass "
	  "needle, a gauge, a tilted card. Everything inside it turns along, and it "
	  "is clicked where it is drawn." },
	{ "UI.Hud.textSize",
	  "How much room the element's text takes in UI units, in its own font and "
	  "size: the width of its longest line and the height of all lines. The "
	  "element's Size does not matter, and the shadow and the outline are not "
	  "counted. Zero for an element without a text." },
	{ "UI.Cursor.isPointerOverUI",
	  "Is the pointer over any UI right now? The guard to put in front of a click "
	  "that acts on the world, so a press on a button does not also shoot." },

	// ── Widget ───────────────────────────────────────────────────────────────
	{ "UI.Widget.create",
	  "Makes a live widget from a Widget asset, hidden until Show Widget (or Show "
	  "Modal, Open Popup). The Widget it answers is what every other widget node "
	  "takes; it is empty when the asset could not be made or there is no world." },
	{ "UI.Widget.destroy",
	  "Removes the widget for good: its elements, its logic and its live children. "
	  "Hide it instead when it is coming back." },
	{ "UI.Widget.show",
	  "Puts the widget on screen. A new widget starts hidden." },
	{ "UI.Widget.hide",
	  "Takes the widget off screen and keeps it for the next Show. On a dialog or "
	  "popup this is closing it: it lets go of the input and hears On Dismissed." },
	{ "UI.Widget.element",
	  "One element of the widget by its designer name: the Widget Element the "
	  "element nodes (Set Element Text, Animate Number…) take, and the one every "
	  "widget event names as its sender. Empty when there is no such element. "
	  "Leave Widget unwired for this widget's own elements." },
	{ "UI.Widget.focusedElement",
	  "The element of this widget the keyboard and gamepad are on. Empty when they "
	  "are in another widget or nowhere, or when this widget is hidden." },
	{ "UI.Widget.ofScript",
	  "The widget a HorizonCode object is the logic of: Get Self in an embedded "
	  "component answers the page it sits in. Invalid for any other object." },
	{ "UI.Widget.selectionMode",
	  "How the list lets the player pick: None, Single or Multiple (its Selection "
	  "in the designer)." },
	{ "UI.Widget.setSelectionMode",
	  "Changes how the list lets the player pick. Switching to None clears the "
	  "selection. Ok is false when there is no ListView of that name." },
	{ "UI.WidgetElement.name",
	  "The element's name in the designer; empty for an empty Widget Element." },
	{ "UI.WidgetElement.parent",
	  "The element this one sits in; empty for an element placed straight on the "
	  "canvas." },
	{ "UI.WidgetElement.text",
	  "The words a Text, Text Input, Check Box or Radio Button shows, or a "
	  "Button's caption. Empty for elements without text." },
	{ "UI.WidgetElement.setText",
	  "Writes the words of a Text, Text Input, Check Box, Radio Button or a "
	  "Button's caption. Other elements ignore it." },
	{ "UI.WidgetElement.setVisible",
	  "Shows or hides one element. Hiding a container hides everything in it." },
	{ "UI.WidgetElement.isEnabled",
	  "Is this element's own Enabled on? An element inside a disabled container "
	  "still answers true, although it takes no clicks either. False for an empty "
	  "Widget Element." },
	{ "UI.WidgetElement.setEnabled",
	  "Switches an element on or off, the designer's Enabled. Off, it and "
	  "everything in it is drawn dimmed and takes no clicks, keys or focus: a "
	  "Continue button while there is no save game." },
	{ "UI.WidgetElement.opacity",
	  "The element's Render Opacity: 1 is solid, 0 is invisible. 0 for an empty "
	  "Widget Element." },
	{ "UI.WidgetElement.setOpacity",
	  "Fades an element and everything in it at once, 0 to 1, and stops an Animate "
	  "Number running on its opacity. Use Animate Number for a fade over time. An "
	  "element drawn with a material ignores it." },
	{ "UI.WidgetElement.setImage",
	  "Changes the picture of an Image, Panel or Button, tinted by its colour; an "
	  "empty texture takes the picture away. A material on the element covers it. "
	  "Ok is false, and nothing changes, when the element has no picture or the "
	  "texture does not load." },
	{ "UI.WidgetElement.setMaterial",
	  "Draws the element with another material; an empty one takes it away and the "
	  "picture or colour shows again. An element with a material ignores its "
	  "opacity. Ok is false, and nothing changes, when the element takes no "
	  "material or the asset does not load." },
	{ "UI.WidgetElement.setFont",
	  "Changes the font of an element with text; an empty one goes back to the "
	  "default font. A Button's caption is a Text element of its own, so set it "
	  "there. Ok is false, and nothing changes, when the element has no text or "
	  "the font does not load." },
	{ "UI.WidgetElement.focus",
	  "Puts the keyboard and gamepad on this element, so a menu opens with its "
	  "first button ready. Call it after Show Widget, Show Modal or Open Popup; "
	  "the last two start with nothing focused. A text field is marked, and Enter "
	  "starts typing. Ok is false when the element cannot take the focus: "
	  "disabled, hidden, at opacity 0, scrolled out of its list, nothing to "
	  "press, or another dialog is open above it." },
	{ "UI.WidgetElement.setItems",
	  "Replaces a Combo Box's options. The pick stays when it still fits and "
	  "clears when the list got shorter. A ListView holds a count, not items: use "
	  "Set List Count there." },
	{ "UI.WidgetElement.selectedIndex",
	  "The picked entry of a Combo Box, ListView or Tree View, or -1 when nothing "
	  "is picked." },
	{ "UI.WidgetElement.selectedText",
	  "The Combo Box option that is picked, as text; empty when none is." },
	{ "UI.WidgetElement.value",
	  "The number a Slider or Progress Bar shows; 0 for other elements." },
	{ "UI.WidgetElement.setValue",
	  "Moves a Slider or Progress Bar to that number. It does not fire On Value "
	  "Changed: that event is the player's input, so a graph that answers it by "
	  "setting the value cannot loop." },
	{ "UI.Widget.setZOrder",
	  "Which widget draws over which: higher is nearer the front. For keeping a "
	  "pause menu above a HUD. Takes the Widget from a Create Widget node." },
	{ "UI.Widget.isVisible",
	  "Is this widget on screen? A new widget starts hidden, so this is false "
	  "until Show Widget (or Show Modal, Open Popup), again after Hide Widget or "
	  "a closed dialog, and for a Widget that was destroyed." },
	{ "UI.Widget.callFunction",
	  "Calls a public function on the widget's own graph by name — the way the "
	  "outside talks to a screen. Ok is false when the widget or the function is "
	  "not there." },
	{ "UI.WidgetElement.addChild",
	  "Puts another widget INSIDE this element, while it runs: the asset is "
	  "grafted under it, so a Vertical Box called \"List\" stacks a row per call. That is how a list of unknown length is built — a todo list, "
	  "search results, a chat. The Child that comes back is a live object: Set "
	  "External writes its public variables, Call External runs its functions, "
	  "Bind Event listens to what it emits. Empty when the element or the asset "
	  "is not there." },
	{ "UI.Widget.removeChild",
	  "Takes one of those rows out again, by the Child the Add gave you. Its "
	  "elements and its logic both go. Ok is false when that child is not in this "
	  "widget (already removed, or it belongs to another one)." },
	{ "UI.Widget.clearChildren",
	  "Empties one element of everything Add Widget Child put in it, and says how "
	  "many went. The short way to rebuild a list from scratch instead of "
	  "tracking every row you added." },
	{ "UI.Widget.setListCount",
	  "Tells a ListView how many items there are. It keeps no items of its own: "
	  "it works out which of them fit on screen, puts up only those rows, and asks "
	  "you to fill each one in through On Row Bind. That is why ten thousand items "
	  "cost ten rows instead of ten thousand elements. Name the list by the name "
	  "its element has in the designer. Safe to call from inside On Row Bind — an "
	  "endless list that loads more when its last row appears is written exactly "
	  "that way; the new count takes effect on the next frame." },
	{ "UI.Widget.listCount",
	  "How many items the list was last told it has. Not how many rows are on "
	  "screen — that is the list's own business." },
	{ "UI.Widget.listRow",
	  "The live row showing that item, or 0 when it is scrolled out of sight. This "
	  "is what an On Row Bind handler writes into: Set External for the row's "
	  "public variables, Call External for its functions. Do not hold on to it — "
	  "the same row is pointed at a different item as soon as the list scrolls." },
	{ "UI.Widget.openMenu",
	  "Opens the Context Menu element of that name at the pointer, the way a "
	  "right-click on its parent does. For a menu behind a button, or one that "
	  "should open on something other than the right mouse button. The pick "
	  "arrives as the menu's On Selection Changed, with the entry's index. "
	  "False when there is no such menu, it has no entries, or it is open already." },
	{ "UI.Widget.showToast",
	  "Shows a short message on the Toast element of that name: it fades in, "
	  "stays for the element's Duration and fades out. Call it again while one "
	  "is up and they stack, the newest where the element was placed. False "
	  "when the widget has no Toast of that name." },
	{ "UI.Widget.refreshList",
	  "Asks every row on screen to be filled in again, without moving anything. "
	  "What you call after sorting, filtering or editing your data: the list never "
	  "saw it, so it cannot notice that it changed. The selection is by INDEX, so "
	  "after a sort it points at whichever items now sit at those positions — "
	  "remap it yourself if it has to follow the same rows. Calling this from "
	  "inside On Row Bind is allowed: it takes effect on the next frame rather "
	  "than looping back into the bind that asked for it." },
	{ "UI.Widget.setListSelected",
	  "Picks or unpicks one item. An index of -1 clears the selection. Does nothing "
	  "when the list's Selection is None; in Single mode picking one drops the "
	  "other. Fires On Selection Changed when the set really changed." },
	{ "UI.Widget.selectedIndex",
	  "The picked item's index, or -1 when nothing is picked. With Multiple "
	  "selection this is the lowest of them." },
	{ "UI.Widget.showModal",
	  "Puts this widget up as a DIALOG: the screen behind it dims, nothing under "
	  "it can be clicked, scrolled or reached with the keyboard, and the focus "
	  "starts inside it. It is raised above every other widget, so it cannot end "
	  "up blocking input while drawing behind something. It stays until Close Top "
	  "Layer, Escape or the Back button — that is what makes it modal." },
	{ "UI.Widget.openPopup",
	  "Puts the widget up at a point on screen — in render-target pixels — and "
	  "lets a click anywhere else dismiss it. Its root elements are moved there "
	  "and pushed back inside the screen, whatever anchors they were drawn with, "
	  "so a menu near the bottom edge opens upwards instead of off the screen. No "
	  "dimming: a popup is left by looking elsewhere, a dialog has to be answered." },
	{ "UI.Widget.openPopupAtPointer",
	  "The same, at the mouse. This is the context menu: answer On Right Clicked "
	  "with it and the menu appears where the click was. The engine remembers "
	  "where the pointer last was, so the graph does not have to." },
	{ "UI.Widget.closeTopLayer",
	  "Closes the topmost dialog, popup or open dropdown and says whether there "
	  "was one. Exactly what Escape and the gamepad's Back button do — so a "
	  "\"Cancel\" button is this node and nothing else. The widget that closes gets "
	  "On Dismissed, and the keyboard focus goes back where it was before it "
	  "opened. Hide Widget on a dialog does the same thing — hiding one IS closing "
	  "it, so it lets go of the input, the focus and the dimming and fires On "
	  "Dismissed too. This node is the one to reach for when you do not have the "
	  "dialog's own id, which is the usual case for a Cancel button." },

	{ "UI.Widget.scrollListToItem",
	  "Scrolls just far enough for that item to be fully visible, and does nothing "
	  "when it already is — so stepping through a list does not re-centre it on "
	  "every step." },

	// ── Animation ────────────────────────────────────────────────────────────
	{ "UI.WidgetElement.animate",
	  "Moves a NUMBER of the element from where it is to where you say, over "
	  "the given seconds, along an easing curve (Linear, OutQuad, OutBack…). Opacity, corner radius, rotation, font size. Zero seconds "
	  "writes it at once, which is how to simply set a font size. Starting a second one on the same property replaces the "
	  "first from wherever the value has got to, so a value can be retargeted "
	  "mid-flight without a jump. OnAnimationFinished says when it lands, and "
	  "names the property it was." },
	{ "UI.WidgetElement.animateColor",
	  "The same for a COLOUR — a fade, a flash, a hover that arrives instead of "
	  "snapping. Every colour an element has can be animated, including a "
	  "button's hovered and pressed ones. Zero seconds simply sets the colour." },
	{ "UI.WidgetElement.animateVec2",
	  "The same for a POINT: Position to slide something in, Size to grow it. "
	  "OutBack is the curve that makes a dialog land rather than arrive." },
	{ "UI.Widget.playClip",
	  "Plays one of the animations the widget carries — the ones made in the "
	  "Designer's timeline — picked from the dropdown. Leave Widget unwired and "
	  "it plays this widget's own. Whether it loops is the animation's own "
	  "decision. Direction runs it forwards, backwards, or out and back. "
	  "Restore After Completed puts the properties it moved back the way they "
	  "were when it finishes, which is the whole of \"flash this and undo it\". "
	  "An embedded component's animations count too, so a page can play what its "
	  "component brought with it. OnClipFinished says when it ends; a looping "
	  "one never does, and never restores either." },
	{ "UI.Widget.playClipLooped",
	  "The same, but you decide about looping instead of the animation. For the "
	  "case where one clip is both the spinner that runs until you stop it and "
	  "the flourish that plays once." },
	{ "UI.Widget.child",
	  "A reference to the component sitting in one of this widget's slots, by "
	  "the slot's name. A component is a class like any other, so this is how "
	  "you call its functions, bind its events and read its public variables — "
	  "and how a page tells one of three identical cards apart. Leave Widget "
	  "unwired for this widget's own slots." },
	{ "UI.Widget.ofEntity",
	  "The live widget an entity's World Widget component shows — its name plate "
	  "or hint. Use it with Set Property or Call Widget Function to write a name "
	  "or a health value onto it. Invalid while the entity has no such component "
	  "or its widget has not been made yet (it is made on the next frame)." },
	{ "UI.Widget.isDesignTime",
	  "True while the widget designer runs this graph's Pre Construct to draw "
	  "what it does, false in the game and in Play. Branch on it in Pre "
	  "Construct: placeholder text and colours for the designer on true, the "
	  "real data on false. At design time only Set Property, variables and "
	  "pure Math, String, JSON and Date/Time calls run; files, saves, the "
	  "network and Create Widget are skipped." },
	{ "UI.Widget.stopAllAnimations",
	  "Stops everything moving in the widget: the authored animations and the "
	  "single-property ones both. What a screen being torn down or swapped "
	  "reaches for, because it does not have to name what it started. Values "
	  "stay where they got to; Restore Original State is the one that puts them "
	  "back." },
	{ "UI.Widget.restoreOriginalState",
	  "Stops everything and puts every property an animation ever touched back "
	  "the way it was BEFORE anything animated it — not the way it was a moment "
	  "ago. Stopping is part of it: a clip left running would write over the "
	  "restored values on the next frame. Outputs how many properties were put "
	  "back, which is 0 when nothing had been animated." },
	{ "UI.Widget.stopClip",
	  "Stops that animation, or every one of the widget's when the name is left "
	  "empty. Values stay where they got to, and nothing is reported — cancelled "
	  "is not finished." },
	{ "UI.Widget.isClipPlaying",
	  "Whether that animation is running right now. What a toggle asks before "
	  "deciding which way to go." },
	{ "UI.WidgetElement.stopAnimation",
	  "Stops what is running on that property of the element. The value stays where it got to — a stop is not a "
	  "rewind — and a stopped animation reports nothing, because cancelled is not "
	  "finished." },
	{ "UI.WidgetElement.stopAllAnimations",
	  "Stops every animation running on the element, whatever property it moves. "
	  "Values stay where they got to and nothing reports finished. Answers how "
	  "many stopped." },

	// ── Theme ────────────────────────────────────────────────────────────────
	{ "UI.Theme.set",
	  "Switches the whole application to another Theme asset. Every element bound "
	  "to a colour role takes the new colour at once — that is what a role is for. "
	  "Ok is false when there is no such asset or it cannot be read." },
	{ "UI.Theme.setPreference",
	  "Light, Dark or System. Both colours live in the SAME theme, so "
	  "this is a switch and not a second set of widgets: every bound colour "
	  "re-resolves immediately. System is the default and follows the desktop, "
	  "including while the application runs." },
	{ "UI.Theme.mode",
	  "Which of the two colours is on screen right now — Light or Dark, never "
	  "System. This is what to ask when the answer decides something else, like "
	  "which icon to show." },
	{ "UI.Theme.preference",
	  "What was ASKED for: Light, Dark or System. This is what a Preferences "
	  "screen shows and writes back, because System is a rule and not a colour — "
	  "storing what it resolved to today would stop it following tomorrow." },
	{ "UI.Theme.setFontScale",
	  "How big the text is for the person reading it: 1 is what the designer "
	  "drew, 1.5 is half again. Only the TEXT grows — corners, padding and tab "
	  "strips stay where they were authored, because a whole interface zoomed is "
	  "a different setting (the display scale, which the system supplies). "
	  "Clamped to 0.5 … 3." },
	{ "UI.Theme.fontScale",
	  "The text size actually in use, after clamping — what a Preferences screen "
	  "shows next to its slider." },

	// ── Cursor / App ─────────────────────────────────────────────────────────
	{ "UI.Cursor.isVisible",
	  "Whether the cursor is shown: the last Set Cursor Visible, true before any. "
	  "For a menu that toggles the cursor back the way it found it." },
	{ "UI.Cursor.setVisible",
	  "Shows or hides the mouse cursor. A first-person game hides it while "
	  "playing and shows it again for menus; see also the Input Mode calls, which "
	  "decide who receives the clicks." },
	{ "Platform.App.quit",
	  "Ends the application. In the editor it stops play mode instead, so a quit button "
	  "can be tested without closing the editor." },
	{ "Platform.Window.open",
	  "Opens a SECOND window with its own widget tree, and answers its Window. A "
	  "tool window beside the main one, a document per window, a panel off to "
	  "the side. The size is in logical points; zero or less opens 640x480. The "
	  "Window is not valid when it was refused: in the editor, and on a renderer "
	  "with no path into a second window (Software and Metal have one)." },
	{ "Platform.Window.main",
	  "The main window, as a Window: what Set Window Title, Set Window Size and "
	  "Get Window Size take to act on the application's own window. Always valid; "
	  "where no window is bound (the editor) its calls warn once and do nothing." },
	{ "Platform.Window.Window.isValid",
	  "Whether this Window names a window at all. False for the one Open Window "
	  "answered when it was refused, and for an unset variable." },
	{ "Platform.Window.Window.close",
	  "Closes a window this application opened. Everything that hung in it is "
	  "destroyed with it and On Window Closed fires — the same event its own "
	  "close button gives you, because it is the same thing happening. The main "
	  "window is not closed this way (a warning): ending the whole application is "
	  "Quit Application." },
	{ "Platform.Window.Window.setTitle",
	  "Sets the text in a window's title bar; Main Window for the application's "
	  "own. Only an application owns its window outright — in the editor this is "
	  "ignored rather than renaming the editor itself." },
	{ "Platform.Window.Window.setSize",
	  "Resizes a window, in logical points; Main Window for the application's "
	  "own. Both sides must be positive: a zero or negative size is refused "
	  "rather than passed on to the platform." },
	{ "Platform.Window.Window.show",
	  "Puts a widget in a window and shows it there. A real move: anything the "
	  "widget was holding in the window it came from — a dialog's grab, the "
	  "keyboard focus — stays behind, because a dialog that keeps its old window "
	  "sealed is a window nobody can click again. Main Window brings it back." },
	{ "Platform.Window.Window.size",
	  "A window's current size in logical points, as X and Y (Main Window for the "
	  "application's own). On a high-DPI display this is the points size, not the "
	  "pixel count behind it. (0, 0) for a window that is gone." },
	{ "Platform.Window.minimize",
	  "Puts the window away into the dock or the taskbar. The other half of a "
	  "title bar a window draws itself: without a system frame there is no "
	  "minimise button but the one you drew." },
	{ "Platform.Window.setMaximized",
	  "Fills the screen's work area with the window, or puts it back where it "
	  "was when this is off. One call for both, because one button on a title "
	  "bar does both: wire it to Is Window Maximized inverted." },
	{ "Platform.Window.isMaximized",
	  "Whether the window is maximised right now. Asked of the system rather "
	  "than remembered, so it stays right after somebody double-clicked the "
	  "title bar or used the platform's own shortcut." },
	{ "Platform.App.requestRedraw",
	  "Draws one more frame. An application sleeps until something happens, so "
	  "anything that changes the screen without an input event behind it — a "
	  "timer, a finished load — has to say so here." },
	{ "Platform.App.holdLoadingScreen",
	  "Keeps the game's loading picture up (on), or lets it go (off). The picture "
	  "goes by itself once the first frames are on screen; a game that still "
	  "builds its level then holds it from On Begin Play and lets go when it is "
	  "ready. The game runs and draws under it meanwhile, but hears no input. "
	  "Forgotten, it goes 60 seconds after the engine was ready. Does nothing in "
	  "the editor, and when the project shows no splash." },
	{ "Platform.App.setLoadingProgress",
	  "Moves the bar on the loading picture, 0 to 1, for what the game loads by "
	  "itself. The bar goes from where it stood at the first call to its end, "
	  "never back, and the engine's own steps no longer move it. Use it together "
	  "with Hold Loading Screen." },
	{ "Platform.Tray.show",
	  "Puts the application's icon in the system tray (the menu bar on macOS) "
	  "with a tooltip. Called again while it is up, it only changes the tooltip. "
	  "The icon is the one the export generated, so the tray and the window agree "
	  "about what this application looks like." },
	{ "Platform.Tray.hide",
	  "Takes the tray icon away again. It also goes when the application exits — "
	  "an icon left behind by a program that is gone is the worst thing a tray "
	  "can do — so this is for hiding it while still running." },
	{ "Platform.Tray.addItem",
	  "Adds an entry to the tray menu, in order. The ID is what On Tray Item "
	  "receives when somebody chooses it, and the label is what they read: "
	  "translating the menu then cannot quietly rewire what its entries do." },
	{ "Platform.Menu.add",
	  "Adds a menu to the application's menu bar, in order. The id is how Add "
	  "Menu Item names it afterwards; the label is what is drawn in the strip. "
	  "Adding the same id twice is one menu, not two. On macOS the same menus go "
	  "into the SYSTEM bar next to the Apple symbol instead, and the strip in the "
	  "window is not drawn at all — a page that leaves room for the bar gets that "
	  "room back there." },
	{ "Platform.Menu.addItem",
	  "Adds an entry to the menu with that id. Choosing it fires On Menu Item "
	  "with the ENTRY's id — the label is only what somebody reads, so "
	  "translating the menu leaves what it does alone. Shortcut is the chord "
	  "that chooses it without opening the menu, written the way people write "
	  "one: \"Ctrl+Shift+S\", \"F5\", \"Alt+Left\". It fires the same On Menu "
	  "Item, because it is the same entry answered a faster way. Ctrl means "
	  "Command on a Mac, so a chord is written once and is right on every "
	  "platform; leave it empty for an entry that has none." },
	{ "Platform.Menu.addSeparator",
	  "Adds a dividing line to a menu. It carries no id and cannot be chosen: it "
	  "is there to group the entries above and below it." },
	{ "Platform.Notification.show",
	  "Puts a banner in the system's notification centre — what an application "
	  "says when it has finished something nobody is watching any more. It is "
	  "not a dialog: nothing waits for it and nothing comes back. True means the "
	  "system took it, not that somebody read it; whether it appears is the "
	  "system's decision (Do Not Disturb, this app's own switch). On macOS it "
	  "needs the packaged app — a game runtime started straight from a build "
	  "folder has no identity to post as." },
	{ "Platform.Notification.isAvailable",
	  "Can this program show notifications at all? False in the editor preview, "
	  "and on a Linux without notify-send. Ask once instead of finding out per "
	  "notification." },
	{ "Platform.Menu.setItemEnabled",
	  "Greys a menu entry out, or brings it back. Addressed by the ENTRY's id — "
	  "the same id On Menu Item carries — so an id used in two menus is one "
	  "command offered twice and both rows follow. A disabled row cannot be "
	  "chosen and its shortcut does nothing either, which is the half that "
	  "matters: a greyed-out Save whose Ctrl+S still saves has said one thing "
	  "and done another." },
	{ "Platform.Menu.setItemChecked",
	  "Puts a mark beside a menu entry, or takes it away — for a row that names "
	  "a state (\"Show Toolbar\") rather than an action. Choosing the row still "
	  "fires On Menu Item and nothing else: whether the mark then moves is the "
	  "application's decision, because a menu that ticked itself would be wrong "
	  "the moment the command it named failed." },
	{ "Platform.Menu.isItemEnabled",
	  "Whether that menu entry can be chosen right now. False for an id no row "
	  "carries." },
	{ "Platform.Menu.isItemChecked",
	  "Whether that menu entry carries its mark right now — what a row bound to "
	  "a setting reads to flip it instead of remembering it." },
	{ "Platform.Menu.clear",
	  "Removes the whole menu bar. A menu usually changes as a set, so the way "
	  "to change one is to clear it and build the new one." },
	{ "Platform.App.setAutostart",
	  "Arranges for this application to start when the user logs in, or takes "
	  "that back. It needs the project's \"Run other programs\" permission: it "
	  "asks the SYSTEM to run a program at every login, which is more than "
	  "running one now, not less." },
	{ "Platform.App.isAutostartEnabled",
	  "Whether this application is currently set to start at login. Reads what "
	  "the system was told, not what the application believes — so a checkbox "
	  "bound to it stays right even after somebody changed it elsewhere." },
	{ "Platform.Tray.clearMenu",
	  "Removes every entry from the tray menu, leaving the icon in place. What a "
	  "menu offers usually depends on what the application is doing, and rebuilding "
	  "it is how that stays true." },

	// ── Clipboard ────────────────────────────────────────────────────────────
	{ "Platform.Clipboard.text",
	  "The text currently on the system clipboard, or an empty string when there "
	  "is none. The same clipboard Ctrl+C and Ctrl+V use in a text field." },
	{ "Platform.Clipboard.setText",
	  "Puts text on the system clipboard, replacing whatever was there. Every "
	  "other application on the machine can then paste it." },
	{ "Platform.Clipboard.hasText",
	  "True when the system clipboard currently holds text. Use it to grey out a "
	  "Paste button instead of pasting nothing." },

	// ── Dialogs ──────────────────────────────────────────────────────────────
	{ "UI.Dialog.showMessage",
	  "Shows a native message box and waits until the user dismisses it. Kind is "
	  "Info, Warning or Error. Blocking on purpose: "
	  "it is for what must be read before anything else happens." },
	// ── JSON ─────────────────────────────────────────────────────────────────
	{ "Core.Json.string",
	  "Reads a text value out of JSON. The path is dotted, with [i] for array "
	  "elements: \"user.name\", \"items[2].id\". Missing, wrong type or unparsable "
	  "text all give you the fallback." },
	{ "Core.Json.number",
	  "Reads a number out of JSON at a dotted path. Missing, wrong type or "
	  "unparsable text all give you the fallback rather than an error." },
	{ "Core.Json.boolean",
	  "Reads a true/false value out of JSON at a dotted path. Falls back to the "
	  "given value when the path is missing or holds something else." },
	{ "Core.Json.has",
	  "True when the dotted path exists in the JSON text. Says nothing about what "
	  "type the value has, only that something is there." },
	{ "Core.Json.count",
	  "How many elements the array at this path has, or zero when the path is not "
	  "an array. Use it to walk items[0], items[1] without guessing the end." },
	{ "Core.Json.withString",
	  "Writes a text value into JSON and returns the whole document as new text. "
	  "Missing objects along the path are created; an empty input starts a new "
	  "document." },
	{ "Core.Json.withNumber",
	  "Writes a number into JSON at a dotted path and returns the whole document "
	  "as new text. Missing objects along the path are created." },
	{ "Core.Json.withBoolean",
	  "Writes a true/false value into JSON at a dotted path and returns the whole "
	  "document as new text. Missing objects along the path are created." },

	// ── Preferences ──────────────────────────────────────────────────────────
	{ "Storage.Prefs.string",
	  "Reads a saved setting as text, or the fallback when it was never set. "
	  "Preferences are small scraps like a last folder — not the save system, "
	  "which is shaped by a template and belongs to a game's progress." },
	{ "Storage.Prefs.number",
	  "Reads a saved setting as a number, or the fallback when it was never set "
	  "or holds something else." },
	{ "Storage.Prefs.boolean",
	  "Reads a saved setting as true/false, or the fallback when it was never set. "
	  "The natural home for \"don't show this again\"." },
	{ "Storage.Prefs.setString",
	  "Saves a text setting under a key. Kept in memory and written to disk within "
	  "two seconds, on quit, or right away with Save Prefs." },
	{ "Storage.Prefs.setNumber",
	  "Saves a numeric setting under a key. Written within two seconds, on quit "
	  "or with Save Prefs." },
	{ "Storage.Prefs.setBool",
	  "Saves a true/false setting under a key. Written within two seconds, on "
	  "quit or with Save Prefs." },
	{ "Storage.Prefs.save",
	  "Writes the changed settings to disk now instead of within the next two "
	  "seconds. Ok is false when there is nowhere to write or the write failed." },
	{ "Storage.Prefs.has",
	  "True when this key has ever been set. Lets a first run be told apart from "
	  "one where the user deliberately chose the default." },
	{ "Storage.Prefs.remove",
	  "Forgets one setting, so the next read gets its fallback again. False when "
	  "there was nothing under that key." },
	{ "Storage.Prefs.clear",
	  "Forgets every setting at once — what a \"reset to defaults\" button does." },

	// ── Texts in the player's language (Engine::Localization) ────────────────
	{ "Localization.language",
	  "The language the game runs in, as a code (\"de\", \"pt-BR\"): the player's "
	  "choice, else the project's, else what the system prefers, else the first one "
	  "of the string tables. Empty in a project without string tables." },
	{ "Localization.setLanguage",
	  "Switch the language, at once: every \"loc:\" text on the screen changes with "
	  "it. \"de\" serves \"de-AT\"; an empty text goes back to not chosen. False when "
	  "no string table has it. Save Settings makes the choice stay." },
	{ "Localization.languages",
	  "The languages the string tables carry, in the order of their columns: what a "
	  "language menu offers. Get Language Name says what each calls itself." },
	{ "Localization.systemLanguages",
	  "What the operating system prefers, best first. The game asks this by itself "
	  "for a player who never chose." },
	{ "Localization.nativeName",
	  "What a language calls itself, for the menu: \"Deutsch\" for \"de\"." },
	{ "Localization.hasKey",
	  "Whether any string table has a text under this key." },
	{ "Localization.text",
	  "The text under a key, in the running language, as it is now. Each argument is "
	  "\"name=value\" and fills {name}; {n, plural, one {# core} other {# cores}} "
	  "picks the form the language uses for the number. A key without a text comes "
	  "back as it is. For something the player keeps looking at use Make Live Text." },
	{ "Localization.live",
	  "A text for Set UI Text or a widget that follows the language by itself: "
	  "\"loc:key\" with its arguments packed in. Typing loc:key into a text field in "
	  "the editor does the same for a text without arguments." },
	{ "Localization.formatNumber",
	  "A number with the language's separators: 1.234,5 in German, 1,234.5 in "
	  "English. Decimals below 0 keep as many as the number has, up to six." },

	// ── Player settings (Engine::Settings) ───────────────────────────────────
	{ "Settings.save",
	  "Store the player's settings (graphics, upscaler, volumes, window mode, "
	  "resolution, VSync, stick and mouse look) in the preferences file; the game "
	  "applies them at every start. Bindings have their own Save Input Bindings. "
	  "False when there is nowhere to write." },
	{ "Settings.reset",
	  "Forget the player's settings and go back to the project's, applied at "
	  "once. Use Save Settings to make that stick; bindings have their own "
	  "Reset Input Bindings." },
	{ "Settings.Graphics.level",
	  "How good one area of the game is set, as a level: Low, Medium, High, Ultra, "
	  "or Custom when the values match none of them. Overall is the preset. Feed "
	  "the result into a Switch on Enum to react per level." },
	{ "Settings.Graphics.setLevel",
	  "Set one area to a level (Low, Medium, High or Ultra), leaving every other "
	  "area as it is; Overall sets everything and turns automatic quality off. "
	  "Custom changes nothing. Applied at once; Save Settings keeps it. VFX has no "
	  "values yet and answers false." },
	{ "Settings.Graphics.value",
	  "The current value of one graphics regulator (yes/no fields are 0 or 1). "
	  "What a quality slider starts at." },
	{ "Settings.Graphics.setValue",
	  "Set one graphics regulator, for example textureQuality, shadowResolution or "
	  "giEnabled. Yes/no fields take 0 or 1; values are clamped into the field's "
	  "range. Applied at once, and the level then reads as Custom." },
	{ "Settings.Graphics.renderScale",
	  "The render scale: 1 draws the scene at the output resolution, 0.5 at half "
	  "of it in each direction, and the picture is scaled up to the screen." },
	{ "Settings.Graphics.setRenderScale",
	  "Set the render scale, 0.25 to 2: the scene is drawn at the output "
	  "resolution times this. Applied at once; Save Settings keeps it." },
	{ "Settings.Graphics.isAutoQuality",
	  "Whether the game is moving its quality by itself right now to hold the target "
	  "frame rate. Off in the editor, and off in a game unless the project or the player "
	  "turned it on." },
	{ "Settings.Graphics.setAutoQuality",
	  "Turn automatic quality on or off. On, the game steps its overall level down when "
	  "it misses the project's target frame rate and up again once it meets it, starting "
	  "from the project's own preset. Choosing a level later turns it off again. Save "
	  "Settings keeps the switch. False in the editor, where it does not run." },
	{ "Settings.Graphics.autoQualityLevel",
	  "The level automatic quality has reached, from Low to Ultra, or Custom when it is "
	  "off. Use it with a Switch on Enum, for example to show the player what the game "
	  "chose." },
	{ "Settings.Graphics.recommendedLevel",
	  "The quality level this machine can probably carry: Low, Medium, High or Ultra, a "
	  "coarse guess from the video memory, RAM and processor threads. A suggestion; pass "
	  "it to Set Quality Level with Overall if the player agrees." },
	{ "Settings.Graphics.recommendedLevelReason",
	  "The numbers the recommended level came from, as one line, for example \"12010 MB "
	  "video memory, 31859 MB RAM, 32 threads\"." },
	{ "Settings.Audio.setVolume",
	  "The player's volume for one of the project's audio buses, Master for everything. "
	  "0 is silent, 1 as authored, up to 2. It multiplies with the bus's own volume and "
	  "with any fade the game runs on it. Applied at once; Save Settings keeps it." },
	{ "Settings.Audio.volume",
	  "The player's volume for a bus, 1 when never set. What a settings menu shows its "
	  "slider at." },
	{ "Settings.Audio.buses",
	  "The project's audio buses, Master first: one volume slider each in a settings menu." },
	{ "Settings.Display.setWindowMode",
	  "Windowed, Borderless (a window without a frame) or Fullscreen. Applied at once, "
	  "kept by Save Settings; only remembered in the editor preview." },
	{ "Settings.Display.windowMode",
	  "The window mode in force: the player's choice, else the exported one." },
	{ "Settings.Display.setResolution",
	  "The display mode for Fullscreen, one of Available Resolutions: the screen "
	  "switches to it. Ignored in Windowed and Borderless. The scene is drawn at this "
	  "times the render scale." },
	{ "Settings.Display.resolution",
	  "The chosen display mode in Fullscreen, otherwise the window's own size, with "
	  "the display's refresh rate." },
	{ "Settings.Display.availableResolutions",
	  "Every mode (width, height, refresh rate) of the display the game is on, "
	  "largest first. What a resolution drop-down lists." },
	{ "Settings.Display.setVSync",
	  "The player's VSync choice, over what the export configured. Applied at once; "
	  "Save Settings keeps it. In the editor preview it is only remembered." },
	{ "Settings.Display.isVSyncEnabled",
	  "Whether VSync is on: the player's choice, else the exported setting." },
	{ "Settings.Controls.setStickDeadzone",
	  "The player's stick deadzone: how far a stick has to move before it counts, "
	  "0 to 0.9. Raise it for a worn pad that drifts. Applied from the next frame; "
	  "Save Settings keeps it." },
	{ "Settings.Controls.stickDeadzone",
	  "The stick deadzone in use: the player's choice, else the game's own (0.15)." },
	{ "Settings.Controls.setStickLookSensitivity",
	  "The player's stick look speed, as a factor on every camera rig's own: 1 as "
	  "designed, 2 twice as fast, 0.5 half, 0.05 to 10. Save Settings keeps it." },
	{ "Settings.Controls.stickLookSensitivity",
	  "The player's stick look factor, 1 when never chosen." },
	{ "Settings.Controls.setStickLookInvertY",
	  "The player's \"invert look\" for the stick: up looks down. Replaces every "
	  "rig's own Invert Stick Y once chosen; Save Settings keeps it." },
	{ "Settings.Controls.isStickLookInvertY",
	  "The player's stick invert choice; false when never chosen (the rig's own "
	  "setting applies then)." },
	{ "Settings.Controls.setMouseLookSensitivity",
	  "The player's mouse look speed, as a factor on every camera rig's own mouse "
	  "sensitivity: 1 as designed, 0.05 to 10. Save Settings keeps it." },
	{ "Settings.Controls.mouseLookSensitivity",
	  "The player's mouse look factor, 1 when never chosen." },
	{ "Settings.Controls.setMouseLookInvertY",
	  "The player's \"invert look\" for the mouse: moving it up looks down. Save "
	  "Settings keeps it." },
	{ "Settings.Controls.isMouseLookInvertY",
	  "The player's mouse invert choice; false when never chosen." },

	{ "Platform.Hardware.cpuName",
	  "The processor's model name, for example \"AMD Ryzen 9 9950X 16-Core Processor\". Empty when the system does not say." },
	{ "Platform.Hardware.cpuCores",
	  "How many physical cores the processor has. 0 when the system cannot tell (some ARM boards)." },
	{ "Platform.Hardware.cpuThreads",
	  "How many logical processors the machine runs threads on (cores times hyper-threading)." },
	{ "Platform.Hardware.cpuArchitecture",
	  "The processor family the game runs as: X64, Arm64 or X86, Unknown for a "
	  "build for anything else. An enum, so a Switch can branch on it." },
	{ "Platform.Hardware.ramTotalMB",
	  "The machine's installed working memory in megabytes." },
	{ "Platform.Hardware.ramFreeMB",
	  "The working memory currently available to programs, in megabytes. Read fresh every time, so it moves while the game runs." },
	{ "Platform.Hardware.gpuName",
	  "The graphics card the game renders on, for example \"NVIDIA GeForce RTX 4070\". Empty only when no renderer is running." },
	{ "Platform.Hardware.gpuVendor",
	  "Who makes the graphics card: Nvidia, Amd, Intel or Apple; Unknown when the vendor is not one the engine knows. Handy for deciding which upscaler to offer." },
	{ "Platform.Hardware.gpuDriver",
	  "The graphics driver's version as the manufacturer prints it (NVIDIA: 621.01). Empty when the API does not tell." },
	{ "Platform.Hardware.gpuVramMB",
	  "The graphics card's own memory in megabytes. 0 when unknown. Cards that share the system's memory (Apple, many laptops) report the share the system gives them." },
	{ "Platform.Hardware.graphicsApi",
	  "Which graphics API the game renders with: D3D11, D3D12, OpenGL, Vulkan, Metal or Software; Unknown before a renderer runs." },
	{ "Platform.Hardware.osName",
	  "The operating system, for example \"Windows 11\" or \"macOS 15.1\"." },
	{ "Platform.Hardware.osVersion",
	  "The operating system with its build, as the log prints it, for example \"Windows 11 (10.0 build 26300)\"." },
	{ "Platform.Hardware.displaySize",
	  "The size in pixels of the display the game window is on, as X (width) and Y (height). (0, 0) when unknown." },
	{ "Platform.Hardware.displayRefreshRate",
	  "The refresh rate of that display in hertz (59.94 reads as 59.94). 0 when unknown." },
	{ "Platform.Hardware.displayScale",
	  "The operating system's interface scale for that display: 1 is 100 %, 1.25 is 125 %." },
	{ "Platform.Hardware.displayName",
	  "The display's name as the operating system gives it." },
	{ "Platform.Hardware.hasBattery",
	  "Yes when the machine has a battery (a laptop or tablet)." },
	{ "Platform.Hardware.isOnBattery",
	  "Yes when the machine has a battery AND is running on it right now. Read fresh every time." },
	{ "Platform.Hardware.summary",
	  "The main facts as text, one line each for CPU, RAM, GPU, display and operating system. A line says \"unknown\" when the machine could not tell. Ready to show in an about box." },
	{ "Platform.Hardware.gpuCount",
	  "How many graphics adapters the machine has (a laptop with an integrated and a dedicated card reads 2; the software "
	  "adapter Windows always lists counts too). GPU Names, GPU Ids and Get GPU Description describe them." },
	{ "Platform.Hardware.activeGpuId",
	  "The id of the graphics adapter the game renders on, in the form GPU Ids lists (vendor:device:number, for example "
	  "10de:2786:0). Empty until a renderer is running." },
	{ "Platform.Hardware.displayCount",
	  "How many displays are connected right now. Follows monitors being plugged in or taken out while the game runs." },
	{ "Platform.Hardware.currentDisplayIndex",
	  "Which display the window is on, as a position in Display Names (0 is the first); -1 when it is not known. "
	  "Changes when the window is dragged to another monitor." },
	{ "Platform.Hardware.displayNames",
	  "The names of every connected display, as the system gives them. Fills a display drop-down." },
	{ "Platform.Hardware.displayDescription",
	  "One display as a text line, for example \"DELL U2723QE (3840x2160 @ 60 Hz, scale 1.50, primary, current)\", by its "
	  "position in Display Names (0 is the first). Empty past the end." },
	{ "Platform.Hardware.preferredGpu",
	  "The graphics card the game will start on next time, as an id from GPU Ids; empty means the system's default card. "
	  "This is the saved choice, not necessarily the card running now (that is Get Active GPU Id)." },
	{ "Platform.Hardware.setPreferredGpu",
	  "Chooses the graphics card for the next start. Pass an id from GPU Ids, or an empty text to go back to the default card. "
	  "The running game keeps its card; a card that is gone at the next start falls back to the default with a warning. "
	  "Returns false for an id that is not in GPU Ids, or when the choice could not be saved. OpenGL cannot choose a card." },
	{ "Platform.Hardware.gpuChoiceNote",
	  "One sentence on what came of the graphics-card choice at this start: which card was asked for, that it runs, or why "
	  "the default card runs instead (card gone, backend cannot choose). Empty before the renderer is up." },
	{ "Platform.Hardware.gpuNames",
	  "The names of every graphics adapter, in the same order as GPU Ids. Fills a graphics-card drop-down." },
	{ "Platform.Hardware.gpuIds",
	  "The stable ids of every graphics adapter (vendor:device:number, lower-case hex), in the order of GPU Names. The id "
	  "is what a graphics-card choice is saved as; it stays the same across restarts." },
	{ "Platform.Hardware.gpuDescription",
	  "One graphics adapter as a text line, for example \"NVIDIA GeForce RTX 4070 (12010 MB, driver 621.01)\", by its "
	  "position in GPU Names (0 is the first). Empty past the end." },
	{ "Platform.Hardware.info",
	  "One hardware value as text, picked with the HardwareProperty enum (CPU name, GPU name, RAM, display size, battery, ...). Empty when the machine could not tell. Switch on the enum, or pass the same pin to several nodes." },
	{ "World.Level.load",
	  "Replace the current level with the chosen one, at the next frame. The pin "
	  "offers the project's levels. With Hidden it loads in the background and "
	  "waits to be swapped in." },
	{ "World.Entity.findByName",
	  "The first entity with this name in the level, or an invalid entity when "
	  "none has it." },
	{ "World.Entity.isValid",
	  "Whether the entity still exists. A destroyed entity stays invalid, even if "
	  "its number is used again." },
	{ "Rendering.DLSS.Upscaling.isAvailable",
	  "Whether NVIDIA DLSS can upscale on this machine." },
	{ "Rendering.DLSS.Upscaling.availableModes",
	  "The DLSS modes Set DLSS Mode accepts here, Off first. Only Off where "
	  "DLSS does not run." },
	{ "Rendering.DLSS.Upscaling.setMode",
	  "Choose the DLSS mode. Any mode but Off makes DLSS the active upscaler "
	  "and switches the others off; Off switches upscaling off when DLSS is "
	  "the one running. Save Settings keeps it." },
	{ "Rendering.DLSS.Upscaling.mode",
	  "The DLSS mode in effect: Off while DLSS is not the active upscaler." },
	{ "Rendering.DLSS.FrameGen.isAvailable",
	  "Whether DLSS frame generation can run: DLSS is the active upscaler and "
	  "this machine supports it." },
	{ "Rendering.DLSS.FrameGen.availableModes",
	  "The frame generation modes DLSS offers here (X2 = one generated frame "
	  "per rendered one), Off first." },
	{ "Rendering.DLSS.FrameGen.setMode",
	  "Choose how many frames DLSS shows per rendered one. Only while DLSS is "
	  "the active upscaler. Save Settings keeps it." },
	{ "Rendering.DLSS.FrameGen.mode",
	  "DLSS frame generation in effect: Off while DLSS is not the active "
	  "upscaler or generates none." },
	{ "Rendering.DLSS.LowLatency.isAvailable",
	  "Whether NVIDIA Reflex runs on this GPU (it does not depend on the "
	  "active upscaler)." },
	{ "Rendering.DLSS.LowLatency.availableModes",
	  "The NVIDIA Reflex modes this GPU offers, Off first." },
	{ "Rendering.DLSS.LowLatency.setMode",
	  "Choose the NVIDIA Reflex mode: less delay between input and picture. "
	  "Save Settings keeps it." },
	{ "Rendering.DLSS.LowLatency.mode",
	  "The NVIDIA Reflex mode in effect." },
	{ "Rendering.FSR.Upscaling.isAvailable",
	  "Whether AMD FSR can upscale on this machine." },
	{ "Rendering.FSR.Upscaling.availableModes",
	  "The FSR modes Set FSR Mode accepts here, Off first. Only Off where FSR "
	  "does not run." },
	{ "Rendering.FSR.Upscaling.setMode",
	  "Choose the FSR mode. Any mode but Off makes FSR the active upscaler "
	  "and switches the others off; Off switches upscaling off when FSR is "
	  "the one running. Save Settings keeps it." },
	{ "Rendering.FSR.Upscaling.mode",
	  "The FSR mode in effect: Off while FSR is not the active upscaler." },
	{ "Rendering.FSR.FrameGen.isAvailable",
	  "Whether FSR frame generation can run: FSR is the active upscaler and "
	  "this machine supports it." },
	{ "Rendering.FSR.FrameGen.availableModes",
	  "The frame generation modes FSR offers here (X2 = one generated frame "
	  "per rendered one), Off first." },
	{ "Rendering.FSR.FrameGen.setMode",
	  "Choose how many frames FSR shows per rendered one. Only while FSR is "
	  "the active upscaler. Save Settings keeps it." },
	{ "Rendering.FSR.FrameGen.mode",
	  "FSR frame generation in effect: Off while FSR is not the active "
	  "upscaler or generates none." },
	{ "Rendering.FSR.LowLatency.isAvailable",
	  "Whether AMD Anti-Lag 2 runs on this GPU (it does not depend on the "
	  "active upscaler)." },
	{ "Rendering.FSR.LowLatency.availableModes",
	  "The AMD Anti-Lag 2 modes this GPU offers, Off first." },
	{ "Rendering.FSR.LowLatency.setMode",
	  "Choose the AMD Anti-Lag 2 mode: less delay between input and picture. "
	  "Save Settings keeps it." },
	{ "Rendering.FSR.LowLatency.mode",
	  "The AMD Anti-Lag 2 mode in effect." },
	{ "Rendering.XeSS.Upscaling.isAvailable",
	  "Whether Intel XeSS can upscale on this machine." },
	{ "Rendering.XeSS.Upscaling.availableModes",
	  "The XeSS modes Set XeSS Mode accepts here, Off first. Only Off where "
	  "XeSS does not run." },
	{ "Rendering.XeSS.Upscaling.setMode",
	  "Choose the XeSS mode. Any mode but Off makes XeSS the active upscaler "
	  "and switches the others off; Off switches upscaling off when XeSS is "
	  "the one running. Save Settings keeps it." },
	{ "Rendering.XeSS.Upscaling.mode",
	  "The XeSS mode in effect: Off while XeSS is not the active upscaler." },
	{ "Rendering.XeSS.FrameGen.isAvailable",
	  "Whether XeSS frame generation can run: XeSS is the active upscaler and "
	  "this machine supports it." },
	{ "Rendering.XeSS.FrameGen.availableModes",
	  "The frame generation modes XeSS offers here (X2 = one generated frame "
	  "per rendered one), Off first." },
	{ "Rendering.XeSS.FrameGen.setMode",
	  "Choose how many frames XeSS shows per rendered one. Only while XeSS is "
	  "the active upscaler. Save Settings keeps it." },
	{ "Rendering.XeSS.FrameGen.mode",
	  "XeSS frame generation in effect: Off while XeSS is not the active "
	  "upscaler or generates none." },
	{ "Rendering.XeSS.LowLatency.isAvailable",
	  "Whether Intel XeLL runs on its own on this GPU (D3D12 on an Intel GPU; "
	  "it does not depend on the active upscaler)." },
	{ "Rendering.XeSS.LowLatency.availableModes",
	  "The Intel XeLL modes this GPU offers, Off first." },
	{ "Rendering.XeSS.LowLatency.setMode",
	  "Choose the Intel XeLL mode: less delay between input and picture. "
	  "XeSS frame generation keeps it on while it runs. Save Settings keeps it." },
	{ "Rendering.XeSS.LowLatency.mode",
	  "The Intel XeLL mode in effect." },
	{ "Rendering.MetalFX.Upscaling.isAvailable",
	  "Whether Apple MetalFX can upscale on this machine." },
	{ "Rendering.MetalFX.Upscaling.availableModes",
	  "The MetalFX modes Set MetalFX Mode accepts here, Off first. Only Off "
	  "where MetalFX does not run." },
	{ "Rendering.MetalFX.Upscaling.setMode",
	  "Choose the MetalFX mode. Any mode but Off makes MetalFX the active "
	  "upscaler and switches the others off; Off switches upscaling off when "
	  "MetalFX is the one running. Save Settings keeps it." },
	{ "Rendering.MetalFX.Upscaling.mode",
	  "The MetalFX mode in effect: Off while MetalFX is not the active "
	  "upscaler." },
	{ "Rendering.MetalFX.FrameGen.isAvailable",
	  "Whether MetalFX frame generation can run: MetalFX is the active "
	  "upscaler and this machine supports it." },
	{ "Rendering.MetalFX.FrameGen.availableModes",
	  "The frame generation modes MetalFX offers here (X2 = one generated "
	  "frame per rendered one), Off first." },
	{ "Rendering.MetalFX.FrameGen.setMode",
	  "Choose how many frames MetalFX shows per rendered one. Only while "
	  "MetalFX is the active upscaler. Save Settings keeps it." },
	{ "Rendering.MetalFX.FrameGen.mode",
	  "MetalFX frame generation in effect: Off while MetalFX is not the "
	  "active upscaler or generates none." },
	{ "Rendering.DLSS.FrameGen.isDynamicAvailable",
	  "Whether NVIDIA dynamic multi frame generation runs here (DLSS active, "
	  "a GPU that supports it)." },
	{ "Rendering.DLSS.FrameGen.setDynamic",
	  "Let DLSS follow the display's refresh rate frame by frame; the frame "
	  "generation mode is the most it may use." },
	{ "Rendering.DLSS.FrameGen.isDynamic",
	  "Whether DLSS dynamic multi frame generation is on." },
	{ "Rendering.activeUpscaler",
	  "The upscaling technology running now: Off, FSR, DLSS, XeSS or MetalFX." },
	{ "Rendering.availableUpscalers",
	  "The upscaling technologies this machine runs, Off first: what an "
	  "options menu offers." },
	{ "Rendering.setActiveUpscaler",
	  "Switch to another upscaling technology, keeping the quality mode; Off "
	  "switches upscaling off. One this machine does not run is refused with "
	  "a warning." },
	{ "World.Transform.forward",
	  "The way the entity faces (its -Z) in the world, through its parents, as a "
	  "unit vector. Zero for an entity without a transform." },
	{ "World.Transform.right",
	  "The entity's right (+X) in the world, through its parents, as a unit vector." },
	{ "World.Transform.up",
	  "The entity's up (+Y) in the world, through its parents, as a unit vector." },

	// ── Date and time ────────────────────────────────────────────────────────
	{ "Core.DateTime.now",
	  "The current wall-clock time as seconds since 1970, with the fraction of a "
	  "second. This is the clock the operating system shows, not the game clock: "
	  "pausing does not stop it. It comes out on a Double pin, because a Float can "
	  "only count this far in steps of two minutes: keep it Double all the way into "
	  "Format or the field nodes." },
	{ "Core.DateTime.format",
	  "Turns a time into text using a strftime pattern, in local time. "
	  "\"%Y-%m-%d %H:%M\" gives you 2026-08-27 14:32." },
	{ "Core.DateTime.year",   "The year of that time, in local time, as a full number like 2026." },
	{ "Core.DateTime.month",  "The month of that time in local time, 1 for January through 12." },
	{ "Core.DateTime.day",    "The day of the month of that time, in local time, from 1 to 31." },
	{ "Core.DateTime.hour",   "The hour of that time in local time, from 0 to 23." },
	{ "Core.DateTime.minute", "The minute of that time in local time, from 0 to 59." },
	{ "Core.DateTime.second", "The second of that time in local time, 0 to 60 (leap seconds)." },
	{ "Core.DateTime.weekday",
	  "The day of the week of that time in local time, Sunday through Saturday." },
	{ "Core.DateTime.utcFormat",
	  "Like Format Time, but in UTC: the same text on every machine, whatever its "
	  "time zone. Good for log lines and server timestamps." },
	{ "Core.DateTime.utcYear",    "The year of that time in UTC, as a full number like 2026." },
	{ "Core.DateTime.utcMonth",   "The month of that time in UTC, 1 for January through 12." },
	{ "Core.DateTime.utcDay",     "The day of the month of that time in UTC, from 1 to 31." },
	{ "Core.DateTime.utcHour",    "The hour of that time in UTC, from 0 to 23." },
	{ "Core.DateTime.utcMinute",  "The minute of that time in UTC, from 0 to 59." },
	{ "Core.DateTime.utcSecond",  "The second of that time in UTC, 0 to 60 (leap seconds)." },
	{ "Core.DateTime.utcWeekday", "The day of the week of that time in UTC, Sunday through Saturday." },

	{ "UI.Dialog.confirm",
	  "Asks a yes/no question in a native dialog and returns true for the first "
	  "button. Both labels are yours, so it can ask \"Save\" against \"Discard\" "
	  "rather than only ever Yes and No. Return takes the first button, Escape "
	  "the second." },
	{ "UI.Dialog.openFile",
	  "The system's own file picker. Returns the chosen path, or empty if the "
	  "person cancelled — cancelling is a normal answer, not a failure.\n\n"
	  "What comes back is ALLOWED to the file calls from then on, even in a "
	  "project that permits nothing outside its own folder: somebody choosing a "
	  "file is the permission. This is how an application opens a document.\n\n"
	  "Filter is a description and its extensions in one string, "
	  "\"Text files:txt;md\", or empty for anything." },
	{ "UI.Dialog.saveFile",
	  "The system's own \"save as\" picker. Same as Open File Dialog in every "
	  "other way, including that the path it returns becomes writable to the file "
	  "calls. The file usually does not exist yet — that is the point." },
	{ "UI.Dialog.pickFolder",
	  "Asks for a directory. Everything INSIDE it becomes reachable to the file "
	  "calls, not just the folder itself, which is what makes \"choose a workspace "
	  "folder\" work with no permission set anywhere." },

	// ── Math ─────────────────────────────────────────────────────────────────
	// The trigonometry and rounding rows are registered through a helper rather
	// than written out one by one in EngineApi.cpp — which is exactly why the
	// coverage test walks the LIVE registry: reading the source file misses them.
	{ "Core.Math.sin",
	  "The sine of an angle given in RADIANS. Feed degrees through To Radians "
	  "first — this is the one that catches everyone." },
	{ "Core.Math.cos",
	  "The cosine of an angle in radians. Paired with Sine it turns an angle into "
	  "a direction: cos for X, sin for Z." },
	{ "Core.Math.tan",
	  "The tangent of an angle in radians. Runs off to infinity near 90 degrees, "
	  "so keep the input away from it." },
	{ "Core.Math.sqrt",
	  "The square root. A negative input has none and yields NaN, which then "
	  "spreads silently through everything downstream — clamp at 0 first if the "
	  "value can go negative." },
	{ "Core.Math.abs",
	  "Drops the sign: -3 and 3 both come out as 3. How a distance is made out of "
	  "a difference." },
	{ "Core.Math.floor",
	  "Rounds DOWN to a whole number: 2.9 becomes 2, and -2.1 becomes -3." },
	{ "Core.Math.ceil",
	  "Rounds UP to a whole number: 2.1 becomes 3." },
	{ "Core.Math.round",
	  "Rounds to the nearest whole number, halves away from zero: 2.5 becomes 3, "
	  "-2.5 becomes -3." },
	{ "Core.Math.sign",
	  "-1 for a negative number, 1 for a positive one, 0 for zero. Which way, "
	  "without how far." },
	{ "Core.Math.pow",
	  "Raises the base to the exponent." },
	{ "Core.Math.mod",
	  "The remainder after division, for doing something every Nth item. It keeps "
	  "the sign of A: -1 mod 360 is -1, not 359, so wrapping an angle into 0..360 "
	  "takes a second Modulo of the result plus 360. A divisor of 0 is a runtime "
	  "error: it is logged and the result is 0 rather than a NaN." },
	{ "Core.Math.bitAnd",
	  "Keeps only the bits set in BOTH integers. Testing a flag: AND the flags "
	  "with the one you ask about, and the result is non-zero when it is set. Not "
	  "the bool And — this works on the bits of an Int." },
	{ "Core.Math.bitOr",
	  "Sets every bit set in EITHER integer. Adding a flag to a set of flags." },
	{ "Core.Math.bitXor",
	  "Sets the bits that differ between the two integers. Toggling a flag: XOR "
	  "with it once turns it on, XOR again turns it off." },
	{ "Core.Math.bitNot",
	  "Flips every bit of the integer (two's complement, so 0 becomes -1). "
	  "Clearing a flag: AND with the NOT of it." },
	{ "Core.Math.shiftLeft",
	  "Moves the bits of X toward the high end by Count places, filling with "
	  "zeros: each place doubles the value (1 shifted by 3 is 8). Packing two "
	  "small numbers into one Int. A negative count shifts right instead; a "
	  "count of 32 or more shifts everything out and gives 0." },
	{ "Core.Math.shiftRight",
	  "Moves the bits of X toward the low end by Count places: each place halves "
	  "the value, rounding toward minus infinity. The sign is kept (-8 shifted by "
	  "1 is -4), so a negative value never turns positive. A negative count "
	  "shifts left instead; a count of 32 or more leaves 0 (or -1 for a negative "
	  "value)." },
	{ "Core.Math.min",
	  "The smaller of the two values." },
	{ "Core.Math.max",
	  "The larger of the two values. Max with 0 is the usual way to stop a value "
	  "going negative." },
	{ "Core.Math.radians",
	  "Converts degrees to radians. The engine's rotations are in degrees and the "
	  "trigonometry is in radians, so this sits between them." },
	{ "Core.Math.degrees",
	  "Converts radians back to degrees — the direction to use before writing an "
	  "angle into a transform." },
	{ "Core.Math.atan2",
	  "The angle of the vector (X, Y) in radians, over the full circle. This is "
	  "how a direction becomes a heading, and it gets the quadrant right where "
	  "plain arctangent cannot." },
	{ "Core.Math.clamp",
	  "Keeps a value inside Lo..Hi. Below Lo it becomes Lo, above Hi it becomes "
	  "Hi." },
	{ "Core.Math.lerp",
	  "Blends from A to B by T: 0 gives A, 1 gives B, 0.5 the middle. T outside "
	  "0..1 is not clamped — it keeps going past either end." },
	{ "Core.Math.length",
	  "The length of a 2D vector." },
	{ "Core.Math.distance",
	  "The distance between two 2D points." },
	{ "Core.Math.length3",
	  "The length of a 3D vector — how far it reaches, regardless of direction." },
	{ "Core.Math.distance3",
	  "The distance between two 3D points in metres." },
	{ "Core.Math.normalize",
	  "The same direction at length 1. A zero vector has no direction and stays "
	  "zero rather than becoming a NaN." },
	{ "Core.Math.dot",
	  "The dot product: how much two directions agree. 1 means the same way, 0 "
	  "perpendicular, -1 opposite. With normalised vectors it is the cosine of the "
	  "angle between them, which is how a field-of-view check is written." },
	{ "Core.Math.cross",
	  "A vector perpendicular to both inputs. Forward crossed with up gives right, "
	  "which is how a local axis is built from a facing." },

	// ── Random ───────────────────────────────────────────────────────────────
	{ "Core.Random.setSeed",
	  "Restarts the random sequence from this seed, so a run can be repeated "
	  "exactly. Without it the sequence starts from the same built-in seed at every "
	  "launch, so a game that should differ each time seeds once at start, from "
	  "the clock." },
	{ "Core.Random.value",
	  "A random number from 0 up to (but not including) 1. An exec node, not a "
	  "pure one, precisely because it changes every call: a pure node would be "
	  "re-evaluated per reader and hand two of them different numbers." },
	{ "Core.Random.range",
	  "A random number between Min and Max." },
	{ "Core.Random.rangeInt",
	  "A random whole number from Min to Max, both ends included." },
	{ "Core.Random.chance",
	  "True with probability P (0 never, 1 always). The coin flip, spelled out." },

	// ── Time ─────────────────────────────────────────────────────────────────
	{ "Core.Time.deltaTime",
	  "Seconds since the previous frame, scaled by the time scale. Multiply "
	  "anything per-second by it and the motion stays the same on a fast machine "
	  "and a slow one." },
	{ "Core.Time.unscaledDeltaTime",
	  "The same, but ignoring Set Time Scale — so a UI animation keeps running at "
	  "normal speed while the game is in slow motion or paused." },
	{ "Core.Time.elapsed",
	  "Seconds since the game started, scaled." },
	{ "Core.Time.frameCount",
	  "How many frames have been drawn. For \"every Nth frame\" work; frames are "
	  "not a unit of time, so do not pace anything with it." },
	{ "Core.Time.unscaledElapsed",
	  "Real seconds since the game started — it keeps counting through slow "
	  "motion, a pause and a hit stop, which is what a pause menu needs to time "
	  "anything at all." },
	{ "Core.Time.setTimeScale",
	  "Slows down or speeds up game time: 0.5 is half speed, 0 is slow motion "
	  "down to a standstill, 1 is normal. This is the scale you asked for; a "
	  "Pause Game or a Hit Stop overrides it without erasing it. Real-time Delay "
	  "nodes and Unscaled Delta Time are deliberately unaffected." },
	{ "Core.Time.timeScale",
	  "The time scale that was asked for — what Set Time Scale last wrote, even "
	  "while a pause or a hit stop is holding the clock at zero. Effective Time "
	  "Scale is the one actually in effect." },
	{ "Core.Time.pause",
	  "Pauses the game: Delta Time goes to zero and the player's input stops "
	  "being delivered, which is what makes a pause menu a pause menu. The time "
	  "scale is left alone, so resuming returns to the slow motion it came from." },
	{ "Core.Time.resume",
	  "Lifts the pause this script asked for. It cannot lift the one the window "
	  "put in place when the game lost focus — those are separate reasons, and "
	  "the game runs again only once none of them is left." },
	{ "Core.Time.isPaused",
	  "True while the game is paused. Note it stays FALSE during a hit stop: a "
	  "freeze stops the world, it does not stop the player being heard." },
	{ "Core.Time.hitStop",
	  "Freezes the game for a moment of real time — 0.08 to 0.12 seconds is the "
	  "usual weight for a landed hit. It returns to exactly the speed it came "
	  "from, slow motion included, and input is never swallowed. Triggering it "
	  "again takes the longer of the two windows rather than adding them up." },
	{ "Core.Time.isFrozen",
	  "True while a Hit Stop is still running. For the effect that spawned it, "
	  "not for gameplay logic." },
	{ "Core.Time.effectiveScale",
	  "What actually multiplies Delta Time this frame: the time scale, or zero "
	  "while a pause or a hit stop is on. The number to put on a debug HUD." },

	// ── Player ───────────────────────────────────────────────────────────────
	{ "Gameplay.Player.possess",
	  "Hands a character to a player: from here on the player's input drives it, "
	  "and the camera rig follows it. Possessing a second character releases the "
	  "first, and a character another player held is taken from them. The player "
	  "hears On Possessed." },
	{ "Gameplay.Player.unpossess",
	  "Releases whatever the player was driving. The character stays in the "
	  "world, just without anyone at the controls." },
	{ "Gameplay.Player.possessed",
	  "The character this player is currently driving, or an empty reference." },
	{ "Gameplay.Player.controllerOf",
	  "Which player is driving this character: the inverse of Get Possessed "
	  "Character. Empty when nobody is." },
	{ "Gameplay.Player.localPlayer",
	  "Local player Index (0 = player 1). The engine makes one player per local "
	  "player when play starts: one per Player class in the project, sorted by "
	  "asset path, or a plain one when the project has none. With two or more, "
	  "player N listens only to the gamepad whose light shows N+1, and player 1 "
	  "also has the keyboard and mouse. Empty when there is no such player." },
	{ "Gameplay.Player.localCount",
	  "How many local players the session has. One means single player, where "
	  "every gamepad and the keyboard steer the same player." },
	{ "Gameplay.Player.localCharacter",
	  "The character local player 1 is driving right now, or an empty reference. "
	  "The starting point of most single-player graphs." },
	{ "Gameplay.Player.isLocal",
	  "Whether this player sits at this machine (one of the local players), "
	  "rather than being someone else's player or an empty reference." },
	{ "Gameplay.Player.index",
	  "This player's local index, the number Get Player At takes (0 = player 1). "
	  "-1 for a player that is not local." },

	// ── Input ────────────────────────────────────────────────────────────────
	{ "Input.Keyboard.isDown",
	  "Is this key held down right now? The key is its place on the keyboard, so "
	  "W stays where W is on any layout. True for as long as it is held, so use it "
	  "for movement and put one-shot actions behind an Input Action instead." },
	{ "Input.Mouse.isDown",
	  "Is this mouse button held? Left, Right, Middle, and the two side buttons "
	  "X1 and X2 (back and forward)." },
	{ "Input.Mouse.position",
	  "The pointer's position in window pixels, measured from the top-left." },
	{ "Input.Mouse.delta",
	  "How far the pointer moved since the previous frame, in pixels. This is what "
	  "mouse look reads — not the position, which stops changing once the cursor "
	  "is captured." },
	{ "Input.Mouse.scrollDelta",
	  "How far the wheel turned this frame: X sideways (a tilting wheel or a "
	  "trackpad), Y up and down, positive away from the user." },
	{ "Input.Touch.count",
	  "How many fingers are on the touch screen right now. A tap also arrives as a "
	  "left mouse click, so this is only needed for several fingers at once." },
	{ "Input.Touch.position",
	  "Where this finger is, from 0,0 at the window's top-left to 1,1 at its "
	  "bottom-right. Index runs from 0 to Touch Count minus one." },
	{ "Input.Touch.id",
	  "A number that stays with one finger until it lifts. Follow a finger by its "
	  "id, not its index: the index shifts when an earlier finger lifts." },
	{ "Input.Gamepad.isConnected",
	  "Is a gamepad plugged in? Worth checking before showing button prompts." },
	{ "Input.Gamepad.isDown",
	  "Is this gamepad button held? Buttons are named by where they sit: South is "
	  "A on an Xbox pad and Cross on a PlayStation one." },
	{ "Input.Gamepad.axis",
	  "A stick from -1 to 1 (down is positive on the Y axes) or a trigger from 0 "
	  "to 1, the stick deadzone already applied." },
	{ "Input.Gamepad.rumble",
	  "Vibrate every connected gamepad. Low is the heavy motor (explosions, "
	  "engines), high the light one (footsteps, ticks), both 0 to 1. Duration in "
	  "seconds; 0 or less keeps going until Stop Gamepad Rumble. A new call "
	  "replaces the running rumble, it does not add to it. Stops by itself when "
	  "the game pauses or play mode ends. Ok is false when no pad could rumble." },
	{ "Input.Gamepad.rumbleTriggers",
	  "Vibrate the trigger motors (Xbox One/Series, DualSense only; elsewhere Ok "
	  "is false and nothing happens). Left and right 0 to 1, duration as for "
	  "Rumble Gamepad. Independent of the main motors." },
	{ "Input.Gamepad.stopRumble",
	  "Stop all gamepad rumble at once, main motors and triggers, on every pad." },
	{ "Input.Actions.beginRebind",
	  "Let the player choose a new button for an input action (by the name of its "
	  "InputAction asset, \"Jump\"). Device Keyboard covers keys and mouse buttons; "
	  "only that half of the action's bindings is replaced. The next press on that "
	  "device is taken, not the one still held from the click that started it. "
	  "Escape or the pad's Start button cancels. While it listens, gameplay "
	  "actions and menu navigation are silent. Button actions only; Ok is false "
	  "for an axis, an unknown action or outside a running game. Player unwired "
	  "is player 1." },
	{ "Input.Actions.cancelRebind",
	  "Stop a running rebind without changing anything." },
	{ "Input.Actions.isRebinding",
	  "True from Rebind Input Action until the chosen button is let go again (or "
	  "the rebind was cancelled). Poll it to know when to refresh the labels." },
	{ "Input.Actions.rebindConflicts",
	  "After a rebind: the other actions the new button also triggers, as a list, "
	  "empty when there are none. The binding is made anyway, so a settings menu "
	  "can warn and let the player decide." },
	{ "Input.Actions.bindingName",
	  "What an action is bound to on a device, readable: \"Space\", \"A (South)\", "
	  "\"Left Mouse Button\". Several are joined with \" / \", nothing bound is "
	  "empty. Keys use the player's keyboard layout." },
	{ "Input.Actions.resetBindings",
	  "Throw away every binding the player chose and go back to the project's "
	  "mapping contexts. Use Save Input Bindings to make that stick." },
	{ "Input.Actions.saveBindings",
	  "Store the players' bindings in the preferences file, so the next start of "
	  "the game loads them again. Unsaved rebinds last until the game ends." },
	{ "Input.Actions.isDown",
	  "Whether an input action (by the name of its InputAction asset, \"Jump\") "
	  "is held this frame for this player (unwired: player 1). The polling twin "
	  "of the action's Pressed event: ask this inside Tick rather than keeping a "
	  "flag yourself. Reads as released while the game is paused or the UI has "
	  "the input." },
	{ "Input.Actions.wasPressed",
	  "Whether an input action went down THIS frame — true for one frame per "
	  "press, the same moment its Pressed event fires." },
	{ "Input.Actions.wasReleased",
	  "Whether an input action went up THIS frame — true for one frame per "
	  "release, the same moment its Released event fires." },
	{ "Input.Actions.axis",
	  "The value of a one-dimensional axis action this frame, as the mapping "
	  "context resolved it (-1 to 1 for keys and sticks, a displacement for the "
	  "mouse). Zero while silenced by a pause or the UI." },
	{ "Input.Actions.axis2D",
	  "The value of a two-dimensional axis action this frame, as a Vec2 — a "
	  "stick, WASD, the mouse. Zero while silenced by a pause or the UI." },
	{ "Input.Routing.setMode",
	  "Who receives input. Game Only: the cursor is captured and hidden, mouse "
	  "look works, buttons cannot be clicked. Game and UI: the cursor is visible, "
	  "the UI is clickable and the game still reads keys. UI Only: the game sees "
	  "nothing, what a pause menu wants." },
	{ "Input.Routing.mode",
	  "Which input mode is active: Game Only, Game and UI or UI Only." },

	// ── Camera ───────────────────────────────────────────────────────────────
	{ "Rendering.Camera.position",
	  "The active camera's position, read from its own transform: relative to its "
	  "parent when it has one, so it is the world position only for a camera at "
	  "the top of the hierarchy. The active camera is the one marked Main, else "
	  "the first camera in the scene." },
	{ "Rendering.Camera.setPosition",
	  "Moves the active camera. Ignored the moment a camera rig is driving it — "
	  "the rig recomputes the position from its target every frame." },
	{ "Rendering.Camera.rotation",
	  "The active camera's rotation as euler degrees, from its own transform — "
	  "relative to its parent, like Get Camera Position." },
	{ "Rendering.Camera.setRotation",
	  "Turns the active camera. Same caveat as Set Position: a rig overrides it." },
	{ "Rendering.Camera.fov",
	  "The vertical field of view in degrees." },
	{ "Rendering.Camera.setFov",
	  "Sets the vertical field of view in degrees. Widening it while sprinting is "
	  "the classic speed cue; animate it rather than snapping." },
	{ "Rendering.Camera.setRigMode",
	  "Switches the camera rig between First Person and Third Person. First "
	  "person is the same rig with an arm length of zero." },
	{ "Rendering.Camera.rigMode",
	  "First Person or Third Person. First Person also when there is no rig at "
	  "all; Has Camera Rig tells the two apart." },
	{ "Rendering.Camera.hasRig",
	  "Whether the main camera carries a camera rig. Without one every rig node "
	  "does nothing and every rig getter answers zero." },
	{ "Rendering.Camera.setRigTarget",
	  "Points the rig at an entity to follow. Setting it to nothing puts the rig "
	  "back on whichever character the player possesses." },
	{ "Rendering.Camera.rigTarget",
	  "The entity the rig was pointed at with Set Camera Target. Nothing while "
	  "it follows the possessed character, or when there is no rig." },
	{ "Rendering.Camera.setArmLength",
	  "How far behind the target the third-person camera sits, in metres. 0 puts "
	  "it in the target's head." },
	{ "Rendering.Camera.armLength",
	  "The rig's current arm length in metres." },
	{ "Rendering.Camera.setArmOffset",
	  "Moves the third-person camera off to the side, in metres as the camera sees "
	  "it: X right, Y up, Z back. A small X is the over-the-shoulder look; change "
	  "its sign to switch shoulders." },
	{ "Rendering.Camera.armOffset",
	  "The rig's current shoulder offset in metres. Zero without a rig." },
	{ "Rendering.Camera.setPivotOffset",
	  "Moves the point the camera looks from and orbits around, in metres from the "
	  "target's origin along the world's axes. Lower it for crouching, raise it for "
	  "flying; the target's own rotation does not turn it." },
	{ "Rendering.Camera.pivotOffset",
	  "The rig's current pivot offset in metres. Zero without a rig." },
	{ "Rendering.Camera.setTargetYawMode",
	  "Free lets the character face where it walks while the camera looks "
	  "elsewhere. Follow turns the character with the camera, which is what "
	  "makes strafing and walking backwards work. Follow Smoothed does the "
	  "same, but swings the body after the camera at the rig's turn rate." },
	{ "Rendering.Camera.targetYawMode",
	  "Free (the character faces where it walks), Follow (it turns with the "
	  "camera) or Follow Smoothed (it swings after the camera)." },
	{ "Rendering.Camera.rigYaw",
	  "Which way the rig is looking, in degrees." },
	{ "Rendering.Camera.rigPitch",
	  "How far up or down the rig is looking, in degrees." },
	{ "Rendering.Camera.addYawPitch",
	  "Turns the rig by these degrees, clamped to the pitch limits the rig "
	  "carries. This is what a look input drives — adding to the angles rather "
	  "than setting them is what keeps two input sources from fighting." },
	{ "Rendering.Camera.setRigRoll",
	  "Tilts the view about its own line of sight, in degrees, for leaning into "
	  "turns. Positive tips the camera's top to the left. Neither where the camera "
	  "looks nor how the character turns with it changes." },
	{ "Rendering.Camera.rigRoll",
	  "How far the rig is tilting the view, in degrees. 0 without a rig." },
	{ "Rendering.Camera.setLagEnabled",
	  "Switches camera lag on or off. With it on the camera eases after its "
	  "target instead of being welded to it; off is the default, so an existing "
	  "scene looks exactly as it did." },
	{ "Rendering.Camera.isLagEnabled",
	  "Whether the rig is easing after its target rather than following it "
	  "rigidly." },
	{ "Rendering.Camera.setLagSpeeds",
	  "How quickly the camera catches up, per second: the first number moves the "
	  "camera to its target, the second swings the boom round to the look "
	  "direction. Larger is tighter; 0 never catches up at all." },
	{ "Rendering.Camera.snapRig",
	  "Puts the camera exactly where it belongs on the next frame instead of "
	  "easing into it. This is what a teleport, a respawn or a cut needs — "
	  "without it the camera sails across the level to catch up." },
	{ "Rendering.Camera.playShake",
	  "Shakes the camera, from a small footstep tremor to an explosion. It "
	  "answers the shake, which Stop Camera Shake ends early; a one-shot can "
	  "drop it. Without a camera rig nothing shakes and the shake is empty." },
	{ "Rendering.Camera.playShakeAsset",
	  "Shakes the camera the way a Camera Shake asset describes it: the pin "
	  "offers the project's Camera Shake assets (New > Rendering > Camera "
	  "Shake). Answers the shake like Play Camera Shake; it is empty without a "
	  "camera rig or when the asset cannot be read." },
	{ "Rendering.Camera.CameraShake.stop",
	  "Ends one running shake that Play Camera Shake gave out. A shake that has "
	  "already finished, or an empty one, does nothing." },
	{ "Rendering.Camera.CameraShake.isPlaying",
	  "Whether this shake is still running: false once it has run its course "
	  "or was stopped." },
	{ "Rendering.Camera.stopAllShakes",
	  "Ends every shake on the camera at once — what a cutscene or a death "
	  "screen wants, rather than remembering each handle." },
	{ "Rendering.Camera.kickFov",
	  "Pushes the field of view by these degrees and lets it fall back: attack, "
	  "hold and decay in seconds. Negative degrees zoom in. It never changes the "
	  "camera's own FOV setting, so Get Camera FOV keeps answering what the "
	  "author set." },
	{ "Rendering.Camera.blendTo",
	  "Hands the view to another camera over a number of seconds, along the "
	  "chosen curve. 0 seconds is a straight cut, and so is "
	  "switching the main camera by hand — a blend only ever starts here. The "
	  "camera blended to needs a camera rig of its own; to a camera without one "
	  "this is always a cut." },
	{ "Rendering.Camera.isBlending",
	  "Whether the picture is currently easing in from another camera. True "
	  "until the blend has fully arrived." },
	{ "Rendering.Camera.worldToScreen",
	  "Where a place in the world is in the picture, from 0,0 at the top left to "
	  "1,1 at the bottom right. Is On Screen says whether it is in front of the "
	  "camera and inside the picture; something may still hide it. Outside, the "
	  "numbers go on past 0 and 1, and for a place behind the camera they stay on "
	  "the side it is on, so a marker at the edge points the right way. With a "
	  "camera rig this is the picture last shown." },
	{ "Rendering.Camera.screenToRay",
	  "The line that runs from the camera through a place in the picture (0,0 top "
	  "left, 1,1 bottom right). Feed both outputs into Raycast to find what is "
	  "under the cursor or the crosshair. The direction is zero without a camera." },

	// ── Content ──────────────────────────────────────────────────────────────
	{ "Content.Assets.load",
	  "Brings an asset into memory ahead of the moment it is needed — the mesh "
	  "behind the door, the music for the next area — and hands back the asset; "
	  "empty when it could not be loaded. Already loaded is a "
	  "success, not a second load. Reading the file is the slow part, so do it "
	  "early rather than in the frame that needs it." },
	{ "Content.Assets.unload",
	  "Lets go of an asset again and frees what it held. False means it was not "
	  "loaded in the first place. Anything still using it — a mesh component, a "
	  "playing sound — will stop finding it, so unload what you have left "
	  "behind, not what is on screen." },
	{ "Content.Assets.isLoaded",
	  "Whether this asset is in memory right now. Asking does not load it, so "
	  "this is the safe way to check before deciding to." },
	{ "Content.Assets.type",
	  "What kind of asset this is: StaticMesh, Texture, Material, Level, Widget "
	  "and so on, as the AssetType enum. Unknown for an asset that is not loaded — "
	  "Load Asset first. Useful when a path arrives from somewhere and you want "
	  "to know what you were handed." },

	// ── Streaming ────────────────────────────────────────────────────────────
	// A level split into cells (the Streaming tab) loads them around the camera.
	// In a level without cells these answer as if everything were there.
	{ "World.Streaming.cellAt",
	  "Which cell of the level's grid a place is in: a StreamingCell with X, Z and "
	  "Exists. Exists is false when nothing was split out of that square (or the "
	  "level has no cells at all)." },
	{ "World.Streaming.isLoaded",
	  "Is this cell there, built in full? False while it is still loading, once "
	  "the camera has left it behind, and for a cell the level does not have." },
	{ "World.Streaming.isSettled",
	  "Is everything within Radius of this place loaded, collision included? Wait "
	  "for this after a teleport before you let the player go, or they fall "
	  "through a floor that is still being built. True in a level without cells." },
	{ "World.Streaming.pin",
	  "Keeps the cells within Radius of a place loaded as if the camera stood "
	  "there: a teleport's destination, a cutscene filmed somewhere else, a quest "
	  "site. Radius 0 uses the level's own load distance. Hands back a pin for "
	  "Unpin Cells; the pin also goes when the game ends or the level changes. An "
	  "invalid pin means nothing streams here." },
	{ "World.Streaming.StreamingPin.isValid",
	  "Whether this pin still holds its cells: false once Unpin Cells let it go, "
	  "after the level changed, or for a pin that never held anything." },
	{ "World.Streaming.StreamingPin.unpin",
	  "Lets the cells a Pin Cells kept go again. They unload once nothing else "
	  "(the camera, another pin) needs them. Ok is false when that pin was not "
	  "held." },

	// ── Audio ────────────────────────────────────────────────────────────────
	{ "Audio.Playback.play",
	  "Plays a sound flat — the same in both ears, wherever the listener is. "
	  "Music, UI clicks, narration. Answers the Sound, which Stop, Pause and the "
	  "other Sound nodes take, and Success. Success is false (and the Sound empty) "
	  "outside Play, without an audio device, or when the asset holds no audio. A "
	  "one-shot can simply drop the Sound." },
	{ "Audio.Playback.playAt",
	  "Plays a sound at a world position, quieter with distance. Full volume "
	  "inside Min Distance, silent past Max Distance. Distance is measured from "
	  "the level's Audio Listener; without one the main camera hears. Answers the "
	  "Sound and Success like Play Sound." },
	{ "Audio.Playback.playLayers",
	  "Starts several sounds together, on exactly the same sample: the layers of "
	  "one piece of music. Start them at volume 0 with Loop on, then bring each one "
	  "in and out with Fade Sound. Answers one Sound per asset, in the same order; a "
	  "layer that does not load is an empty Sound at its place, and the others still "
	  "play." },
	{ "Audio.Playback.stopAll",
	  "Stops every sound at once — what a level change or a hard cut wants." },
	{ "Audio.Playback.Sound.stop",
	  "Stops this sound for good. A sound that has already finished is harmless; "
	  "to hear it again, play it again." },
	{ "Audio.Playback.Sound.pause",
	  "Pauses this sound, keeping its place. Resume Sound picks up exactly there. "
	  "Unlike Stop, the sound is still alive afterwards — a pause menu wants this, "
	  "a level change wants Stop." },
	{ "Audio.Playback.Sound.resume",
	  "Continues a paused sound from where Pause Sound left it. Harmless on a "
	  "sound that is not paused." },
	{ "Audio.Playback.Sound.isPlaying",
	  "Is this sound still sounding? False once it has finished or been stopped, "
	  "and while it is paused." },
	{ "Audio.Playback.Sound.isPaused",
	  "Is this sound paused? Is Sound Playing says false for a paused sound AND "
	  "for one that has finished; this is how to tell them apart." },
	{ "Audio.Playback.Sound.setVolume",
	  "Changes the volume of this sound alone. 1 is as played, 0 is silent; for a "
	  "fade use Fade Sound. A whole group moves with Set Bus Volume (Runtime)." },
	{ "Audio.Playback.Sound.volume",
	  "The current volume of this sound — what Play or Set Sound Volume last gave "
	  "it; during a fade, the volume it is at right now. 0 for a sound that is "
	  "gone." },
	{ "Audio.Playback.Sound.fadeTo",
	  "Moves this sound's volume to a new one over some seconds, starting from "
	  "where it is now. Set Sound Volume or another fade takes over at any time, and "
	  "Get Sound Volume follows along. While the sound is paused its fade waits too. "
	  "Fading to 0 leaves the sound running silently; Fade Out Sound ends it." },
	{ "Audio.Playback.Sound.fadeOut",
	  "Fades this sound to silence, then ends it for good, as Stop Sound would but "
	  "without the hard cut. 0 seconds stops it at once. Setting a volume or "
	  "starting another fade before the end keeps the sound alive." },
	{ "Audio.Playback.Sound.setLowPass",
	  "Muffles this sound: everything above Hz is cut, as if it came through a wall "
	  "or from under water. Around 800 is clearly dull, 5000 only takes the edge "
	  "off, 0 switches it off. The change glides, so it can be called every tick. A "
	  "whole group is muffled with Set Bus Low Pass (Runtime)." },
	{ "Audio.Playback.Sound.setBus",
	  "Plays this sound through another of the project's audio buses, so that bus's "
	  "volume, mute and EQ apply to it. Best right after Play Sound, which otherwise "
	  "uses the bus set on the sound asset. A bus the project does not have is "
	  "reported in the log and changes nothing." },
	{ "Audio.Playback.Sound.setPitch",
	  "Changes the pitch of this sound. 1 is as recorded, 2 is an octave up and "
	  "twice as fast, 0.5 an octave down. An engine note or a slow-motion moment "
	  "is this." },
	{ "Audio.Playback.Sound.pitch",
	  "The current pitch of this sound. 1 for a sound that is gone." },
	{ "Audio.Playback.Sound.setLooping",
	  "Turns looping on or off for a sound that is already playing — a loop that "
	  "should end after its current pass gets looping switched off, not Stop." },
	{ "Audio.Playback.Sound.isLooping",
	  "Whether this sound starts over when it reaches its end, as Play or Set "
	  "Sound Looping left it. False for a sound that is gone." },
	{ "Audio.Playback.Sound.setPosition",
	  "Moves a sound started with Play Sound At to a new world position. For a "
	  "sound that has to follow something that moves while it plays." },
	{ "Audio.Playback.Sound.position",
	  "Where this sound is in the world: the position Play Sound At or Set Sound "
	  "Position gave it. Zero for a flat sound or one that is gone." },
	{ "Audio.Playback.Sound.seek",
	  "Jumps this sound to a time in seconds from its start. Past the end goes to "
	  "the end, below zero to the start. Works on a paused sound too." },
	{ "Audio.Playback.Sound.time",
	  "How far into the sound the playhead is, in seconds — of the clip itself, "
	  "so pitch does not stretch it. 0 for a sound that is gone." },
	{ "Audio.Playback.Sound.length",
	  "How long the sound is, in seconds. Together with Get Sound Time this is a "
	  "progress bar. 0 for a sound that is gone." },
	{ "Audio.Mixer.setVolume",
	  "The game's own volume for a mixer bus, so a whole group — music, effects, "
	  "voice — moves together: ducking under dialogue, a fade-out. It multiplies "
	  "with the project's bus volume and the player's setting (Set Bus Volume), "
	  "overwrites neither and is never saved. 0 to 2, 1 changes nothing." },
	{ "Audio.Mixer.volume",
	  "The game's own volume for a bus, as Set Bus Volume (Runtime) left it — 1 "
	  "when never set. Not the player's setting: that is Get Bus Volume." },
	{ "Audio.Mixer.setLowPass",
	  "Muffles everything a bus plays above Hz: under water, at low health, behind "
	  "a pause menu. Master muffles the whole game, 0 switches it off. It sits on top "
	  "of the bus's EQ from the project, is never saved, and glides, so nothing "
	  "clicks." },
	{ "Audio.AudioBus.AudioBus",
	  "An audio bus by its name, for scripts that build one from text. A name "
	  "that is not one of the project's buses warns and gives an invalid bus." },
	{ "Audio.AudioBus.name",
	  "The bus's name as the project's audio settings spell it (Master, Music…)." },
	{ "Audio.AudioBus.isValid",
	  "True for Master and for every bus the project's audio settings define." },

	// ── File ─────────────────────────────────────────────────────────────────
	{ "Storage.FileSystem.writeText",
	  "Writes a text file, replacing whatever was there. Paths are relative to the "
	  "game's own data directory; it cannot write outside it. For savegames use "
	  "the Save calls, which handle the format and the atomic write." },
	{ "Storage.FileSystem.readText",
	  "Reads a whole text file. Empty when the file does not exist — ask Exists "
	  "first if the difference matters." },
	{ "Storage.FileSystem.exists",
	  "Is there a file at this path?" },
	{ "Storage.FileSystem.remove",
	  "Deletes a file. Ok is false if it was not there." },
	{ "Storage.FileSystem.makeDirectory",
	  "Creates a directory, parents included. Ok is true if it already existed." },
	{ "Storage.FileSystem.isDirectory",
	  "Is there a DIRECTORY at this path? Exists answers about anything; this one "
	  "answers about the thing you can list." },
	{ "Storage.FileSystem.size",
	  "The file's size in bytes, or -1 for anything that is not a readable file — "
	  "a directory included, since a folder's size is not a number one call can "
	  "honestly give." },
	{ "Storage.FileSystem.modifiedTime",
	  "When the file was last written, in seconds, on the same clock Now uses. So "
	  "\"how old is this file\" is Now minus this, and not a second time format to "
	  "learn. -1 when there is nothing there. A Double, like Now; the math nodes "
	  "still work in Float, so do that subtraction in a script when the answer "
	  "has to be exact to the second." },
	{ "Storage.FileSystem.list",
	  "The names of everything directly inside a directory, sorted. Names only, "
	  "not full paths — joining stays yours. Empty for a path that is not a "
	  "directory. Leave the path empty for the top of your own folder." },
	{ "Storage.FileSystem.rename",
	  "Moves or renames, in one step. Both paths follow the same rules as every "
	  "other file call." },
	{ "Storage.FileSystem.copy",
	  "Copies a file. It will NOT overwrite: if something is already at the "
	  "destination it does nothing and Ok is false. This is the one file call that "
	  "could destroy something you did not name, so it refuses instead." },
	{ "Storage.FileSystem.watch",
	  "Keeps an eye on a file or a folder. From now on On File Changed fires "
	  "with the path whenever it appears, disappears or changes; for a folder "
	  "that means its immediate contents, one level deep. Returns the File Watch "
	  "for Stop Watching, not valid when the path is out of reach. Checked about "
	  "once a second, so it is for reacting, not for timing." },
	{ "Storage.FileSystem.FileWatch.isValid",
	  "Did Watch File start? False when the path was out of reach or every one "
	  "of the 32 watches is taken." },
	{ "Storage.FileSystem.FileWatch.stop",
	  "Stops a watch, using the File Watch Watch File gave you. Watches also all end "
	  "when the application does." },

	// ── Printing ─────────────────────────────────────────────────────────────
	{ "Platform.Printing.toPdf",
	  "Writes text as a PDF: a relative path lands in the project's Saved folder, "
	  "like the file nodes. It is set in Courier and laid out as a page of text: "
	  "lines break at your newlines and at the page width, pages break when they "
	  "are full; characters outside Latin-1 print as '?'. Needs the project's "
	  "\"Files outside the project\" permission for EVERY path, a relative one "
	  "included, and a path picked in a file dialog does not stand in for it." },
	{ "Platform.Printing.printFile",
	  "Hands a file to the system's printing. Ok means it was handed over, not "
	  "that it came out of a printer — what the queue does next is between the "
	  "user and their printer. Needs the \"Run other programs\" permission, "
	  "because that is what this is. Not available on Windows yet." },
	{ "Platform.Printing.isAvailable",
	  "Is there anything here to print with? Check it before offering a Print "
	  "button. It answers false on Windows, where printing still needs its own "
	  "piece of work." },

	// ── Database ─────────────────────────────────────────────────────────────
	// Open needs the project's "Files outside the project" permission, for every
	// path (EngineApi.cpp db::open checks it before resolving); a database is a
	// file. The readers do not.
	{ "Storage.Database.open",
	  "Opens a SQLite database file, creating it if it is not there yet, and "
	  "gives you a handle for the other Database nodes. A relative path lands in "
	  "the project's Saved folder, like the file nodes. Needs the project's "
	  "\"Files outside the project\" permission for EVERY path, a relative one "
	  "included, and unlike the file nodes a path picked in a dialog does not "
	  "stand in for it. Is Database Open tells whether it opened." },
	{ "Storage.Database.Connection.isValid",
	  "Did Open Database open it? False without the permission, for a path out "
	  "of reach, or when all 16 connections are taken." },
	{ "Storage.Database.Connection.close",
	  "Closes a database. They also all close when the application does." },
	{ "Storage.Database.Connection.execute",
	  "Runs SQL that gives no rows back — CREATE, INSERT, UPDATE, DELETE. Put a "
	  "? where each value goes and pass the values as a JSON array in Params "
	  "(for example [\"Ada\", 36]); never paste them into the SQL yourself, or a "
	  "name with a quote in it becomes somebody else's command. Ok is false when "
	  "it failed, and Database Error says why." },
	{ "Storage.Database.Connection.query",
	  "Runs a SELECT and gives the rows back as JSON — an array of objects, one "
	  "per row, which the JSON nodes read. Same ? and Params as Run SQL. An "
	  "empty result and a failed one both come back as [], so check Database "
	  "Error to tell them apart. Very large results are cut off (Database Error "
	  "says so); use LIMIT." },
	{ "Storage.Database.Connection.changes",
	  "How many rows the last Run SQL on this database actually changed. This is "
	  "how you tell \"it worked\" from \"nothing matched\"." },
	{ "Storage.Database.Connection.lastInsertId",
	  "The row id the last INSERT on this database created. A Double, so an id "
	  "past two billion still comes back exact." },
	{ "Storage.Database.Connection.lastError",
	  "Why the last call on this database failed, in SQLite's own words, or "
	  "empty when it did not." },

	// ── Timers ───────────────────────────────────────────────────────────────
	// None of these need a permission: a timer cannot reach anything, and what
	// it fires is this application's own graph.
	{ "Core.Timer.after",
	  "Fires On Timer once, after the seconds you give it, and hands back a "
	  "handle so you can tell it apart from other timers (and cancel it before "
	  "it goes off). Unlike Delay it does not park the graph: everything carries "
	  "on and the event arrives later. 0 means it did not start." },
	{ "Core.Timer.every",
	  "The same, but it keeps firing until you cancel it — a clock, an autosave, "
	  "a poll. If the application was busy or away it fires ONCE when it comes "
	  "back, not once for every tick it missed." },
	{ "Core.Timer.cancel",
	  "Stops a timer, using the handle it gave you. Ok is false when there was "
	  "no such timer running — it already fired, or it was cancelled before." },
	{ "Core.Timer.isActive",
	  "Is this timer still running? False for a one-shot that has already gone "
	  "off, for a cancelled one, and for a handle that never existed." },
	{ "Core.Timer.cancelAll",
	  "Stops every timer this application started. They also all stop when it "
	  "closes." },

	// ── Process ──────────────────────────────────────────────────────────────
	// All three need the project's "Run other programs" permission except Find
	// Program, which runs nothing.
	{ "Platform.Process.run",
	  "Runs another program and WAITS for it. Arguments go in one at a time — this "
	  "is not a command line, so a path with a space in it needs no quoting and "
	  "cannot inject anything.\n\n"
	  "Four answers, because a caller who only wants to know whether it worked "
	  "reads Ok, and one who has to explain a failure to a person needs the exit "
	  "code and Err. A non-zero exit code is an ANSWER, not a breakage.\n\n"
	  "It blocks the frame, so give it a timeout you are willing to wait; left at "
	  "zero it is thirty seconds. Needs the project's \"Run other programs\" "
	  "permission." },
	{ "Platform.Process.openUrl",
	  "Hands a web address (or a file) to whatever this desktop opens it with — a "
	  "browser, the file manager, the mail client. The usual way to show a manual "
	  "or a release page. Needs the project's \"Run other programs\" permission." },
	{ "Platform.Process.which",
	  "Where the system would find this program, or empty if it would not find it "
	  "at all. Deliberately needs NO permission: asking whether something is "
	  "installed runs nothing, and it is how a script tells somebody what it "
	  "would need before they decide to allow it." },

	// ── Permissions (read-only, owner answer 81) ─────────────────────────────
	{ "Platform.Permissions.isFilesGranted",
	  "Whether the project grants \"Files outside the project\": file calls on an "
	  "absolute path, and writing a PDF. Ask before offering a feature that needs "
	  "it, instead of finding out from a warning." },
	{ "Platform.Permissions.isProcessesGranted",
	  "Whether the project grants \"Run other programs\": Run Program, Open URL, "
	  "Print File and Set Start at Login need it." },
	{ "Platform.Permissions.isNetworkGranted",
	  "Whether the project grants network access, which the HTTP calls need." },

	// ── HTTP ─────────────────────────────────────────────────────────────────
	{ "Net.Http.get",
	  "Starts a GET and returns straight away with the request. The answer "
	  "arrives later as On Http Response, carrying that same request. Needs the "
	  "project's \"Network access\" permission; Request Started is false when it "
	  "never started." },
	{ "Net.Http.post",
	  "Starts a POST with this body. An empty Content Type means "
	  "application/json. Like Get it returns the request and answers later." },
	{ "Net.Http.HttpRequest.isValid",
	  "Did the request start? False when the URL was empty, the project lacks "
	  "the Network permission, or the build has no HTTP backend." },
	{ "Net.Http.HttpRequest.isDone",
	  "Has this request been answered yet? Usually not needed — On Http Response "
	  "fires exactly when it turns true — but useful for a screen that shows "
	  "\"loading\" while it waits." },
	{ "Net.Http.HttpRequest.isOk",
	  "Did the request REACH the server and come back? This is about the "
	  "connection, not about the answer: a 404 is ok=true with status 404." },
	{ "Net.Http.HttpRequest.status",
	  "The HTTP status code, 200 for the ordinary success. 0 when the request "
	  "never got an answer, and then Response Error says why." },
	{ "Net.Http.HttpRequest.body",
	  "What came back, as text. Feed it to the JSON nodes when it is JSON." },
	{ "Net.Http.HttpRequest.error",
	  "Why the request failed to reach anybody (no network, bad host, timed "
	  "out). Empty when Response OK is true." },
	{ "Net.Http.HttpRequest.forget",
	  "Drops a response you are finished with. Optional: the engine keeps the "
	  "last 32 and forgets the oldest by itself." },
	{ "Net.Http.isAvailable",
	  "Does this build have a network stack at all? False only on a Linux build "
	  "made without libcurl, where every request would fail — worth saying out "
	  "loud once instead of failing per request." },

	// ── Anti-cheat ───────────────────────────────────────────────────────────
	{ "Net.AntiCheat.expectDisplacement",
	  "Tells the anti-cheat that this entity is about to move a long way on "
	  "purpose (respawn, portal, dash), up to Max Distance. One shot: the next "
	  "move is allowed, then the usual speed check is back. Without it a respawn "
	  "would count as a teleport against the player. Only a replicated entity "
	  "is watched; for any other this does nothing." },
	{ "Net.AntiCheat.report",
	  "Reports something the engine cannot see for itself — a shot through a "
	  "wall, an impossible pickup — against this player, under a rule name of "
	  "your choosing. Weight is what it adds to the player's score (5 is the "
	  "default Suspect threshold, 20 Confirmed); the detail goes into the log." },
	{ "Net.AntiCheat.setPlayerLabel",
	  "Gives a player a name for the anti-cheat's log, reports and telemetry. "
	  "Without one a player is only a connection number there. Also what a Ban "
	  "holds on to for the rest of the session." },
	{ "Net.AntiCheat.AntiCheatReport.respond",
	  "Inside On Cheat Detected: replaces what the host would do for this "
	  "report. Responses is a sum of the Anti Cheat Response values: 1 log, 2 "
	  "event, 4 telemetry, 8 flag, 16 kick, 32 ban; 0 means log only. The host "
	  "acts at the END of the frame, so this only counts in the frame the event "
	  "fired. A kick of your own is Kick From Session." },
	{ "Net.AntiCheat.AntiCheatReport.level",
	  "How serious the report is: Info, Suspect, Confirmed or Hard. Hard means a "
	  "single thing no honest client can send; the other two are the decaying "
	  "score crossing a threshold." },
	{ "Net.AntiCheat.AntiCheatReport.rule",
	  "The name of what was violated: an engine rule like DtBudget or "
	  "Displacement, or the name your own Report Observation used. On a client "
	  "this is the one thing the host tells you about a kick." },
	{ "Net.AntiCheat.AntiCheatReport.player",
	  "The player the report is about — the one Report Observation, Set Player "
	  "Label, Player Score and Kick From Session take. Empty on a client, where "
	  "the report is about you." },
	{ "Net.AntiCheat.AntiCheatReport.entity",
	  "The entity involved, when the report names one (a movement report names "
	  "the character). Empty when it does not." },
	{ "Net.AntiCheat.AntiCheatReport.score",
	  "The player's score when the report was made. 0 on a client: the host "
	  "never tells a player their score." },
	{ "Net.AntiCheat.AntiCheatReport.detail",
	  "The observations behind the report as one readable line, for a log or an "
	  "admin overlay. On a client only the rule name — nothing about how the "
	  "host decides." },
	{ "Net.AntiCheat.AntiCheatReport.reason",
	  "The reason code a kick carried (Kick From Session's Reason Code), read on the "
	  "client to show the right message. 0 when the host's policy kicked." },
	{ "Net.AntiCheat.playerScore",
	  "The player's current anti-cheat score, decaying over time. For a "
	  "diagnostic overlay; 0 with anti-cheat off or on a client." },
	{ "Net.AntiCheat.isEnabled",
	  "Is the anti-cheat running in this session? True only on a host that has "
	  "it enabled in the project settings. Useful to hide an admin overlay "
	  "everywhere else." },

	// ── Multiplayer ──────────────────────────────────────────────────────────
	{ "Net.Session.host",
	  "Opens a multiplayer session on this machine and makes it joinable. Port 0 "
	  "takes the project's Default port (Project Settings, Game, Multiplayer), "
	  "which is where the seats, the tick rate and the rest come from too. If "
	  "that is 0 as well the system picks one, and no node reads it back, so a "
	  "game that tells joiners its port hosts on a fixed one; hand them the Join "
	  "Code too. Leave Join Code empty for a new one each time, or give one the "
	  "players keep, so that a friend enters it once: at least 20 characters, "
	  "only digits and capital letters without I, L, O and U, or hosting fails "
	  "and Session Error says so. Hosting again ends the running session first. "
	  "Everyone who joins plays in YOUR world: the host decides what really "
	  "happened." },
	{ "Net.Session.setUseRelay",
	  "Whether the next Host Session, Join By Address and Join LAN Session go "
	  "through the project's relay server (Project Settings, Game, Multiplayer). "
	  "On is the start value. Off connects directly: the session has a port on "
	  "this machine and is announced on the local network, so Refresh LAN "
	  "Sessions finds it and no internet is needed. Stays until it is set again. "
	  "Changes nothing in a project without a relay server." },
	{ "Net.Session.joinDirect",
	  "Joins a session by address and port, with the host's Join Code. The code "
	  "is not a password you can guess past: without the right one the "
	  "connection never completes. An attempt nobody answers, or one with a "
	  "wrong code, ends in Failed, and Session Error says which. Through a relay "
	  "server only the code counts." },
	{ "Net.Session.joinLan",
	  "Joins the session at this index in the LAN list (Refresh LAN Sessions "
	  "first). Same Join Code as a direct join." },
	{ "Net.Session.leave",
	  "Leaves the session, or closes it if you are the host. Says goodbye rather "
	  "than vanishing, so the others learn the seat is free now instead of in "
	  "thirty seconds." },
	{ "Net.Session.status",
	  "Idle, Hosting, Connecting, Joined or Failed. Joined means the "
	  "whole world has arrived, not just the connection — a lobby screen may "
	  "wait for it before it hands over to the game." },
	{ "Net.Session.lastError",
	  "Why the last host or join attempt failed, in words meant for a player. "
	  "Empty when nothing has failed. While you host through a relay server it "
	  "says why nobody can join yet (the relay does not answer, or still holds a "
	  "session with your code) and turns empty once they can." },
	{ "Net.Session.sessionId",
	  "This session's short id, for showing to somebody who is about to join. "
	  "Only the host has it: empty on a client and outside a session." },
	{ "Net.Session.joinCode",
	  "The secret a joiner needs. Only the HOST gets it — on a client this is "
	  "deliberately empty, so a client's own UI cannot hand out seats to a "
	  "session it does not own." },
	{ "Net.Session.refreshLan",
	  "Starts listening for sessions announced on the local network, or starts "
	  "over. Only game sessions are listed; an editor collaboration session on "
	  "the same network is not one you can join. On LAN Sessions Changed fires "
	  "when the list changes." },
	{ "Net.Session.lanSessions",
	  "The sessions the LAN browser is hearing now, one LAN Session each. On LAN "
	  "Sessions Changed says when to read it again." },
	{ "Net.Session.LanSession.name",
	  "The host's display name for this LAN session." },
	{ "Net.Session.LanSession.players",
	  "How many players this LAN session has, as it last announced itself." },
	{ "Net.Session.lanSessionCount",
	  "How many sessions the LAN browser is currently hearing. Zero right after "
	  "Refresh is normal: announcements arrive a moment later." },
	{ "Net.Session.lanSessionName",
	  "The host's display name for the session at this index." },
	{ "Net.Session.lanSessionPlayers",
	  "How many players are in the session at this index, as it last announced "
	  "itself." },
	{ "Net.Session.isAuthority",
	  "Is THIS machine the one that decides? True on the host and true with no "
	  "session at all — a single-player game is its own authority. Ask this "
	  "before anything that changes the world: simulation only with Is "
	  "Authority, display everywhere, intentions through the server." },
	{ "Net.Session.isClient",
	  "Are we a client in somebody else's session? False offline, unlike Is "
	  "Authority, because offline there is no host to be a client of." },
	{ "Net.Session.localPlayer",
	  "Our own player: the engine's Player object on this machine, on the host, "
	  "on a client and offline alike. A remote player is a Player too, and a "
	  "player is never reused, so a score kept under it stays the right one's." },
	{ "Net.Session.playerCount",
	  "How many players the session are known HERE. On the host that is all of "
	  "them; on a client it is 1 — itself — because nothing sends a client the "
	  "list yet. 1 offline as well." },
	{ "Net.Session.playerAt",
	  "The index'th player, in join order. Not valid past the end, so a loop can "
	  "stop on it. Only the host sees more than itself (see Player Count)." },
	{ "Net.Session.playerName",
	  "The display name that player joined with. Empty for a player this machine "
	  "does not know about — on a client that is everybody but itself." },
	{ "Net.Session.ping",
	  "Round trip to that player in milliseconds, as the host measures it. 0 "
	  "when there is nothing to measure: ourselves, a player nobody has timed "
	  "yet, and every player on a client, which knows only itself." },
	{ "Net.Session.kick",
	  "Host only: remove a player from the session. Reason Code is your own "
	  "number (0 when unwired). With anti-cheat on it takes the anti-cheat's "
	  "path: the player is told, sees Kicked, and the code reaches the report's "
	  "reason. Without, the connection is simply closed and the player sees a "
	  "lost connection." },
	{ "Net.Replication.owner",
	  "Which player this entity belongs to; not valid for the host's own and for "
	  "anything nobody owns (a door, a crate)." },
	{ "Net.Replication.isLocallyControlled",
	  "Do WE drive this entity? True for our own character, false for everybody "
	  "else's, and true for anything not replicated at all. This is the question "
	  "a character's graph asks before it reacts to input." },
	{ "Net.Rpc.callServer",
	  "Ask the HOST to run a function on this entity. The ordinary way to say "
	  "\"I pulled the lever\": a client may not change the world, so it asks. "
	  "Nothing comes back — a remote call has no return value. Allowed for the "
	  "entity you own, or for a function whose header has Any Client ticked; "
	  "anything else the host drops, and with anti-cheat on it is a Hard report "
	  "that removes the caller. Offline and on the host it runs here, on the "
	  "entity's HorizonCode class, so a graph works in single player; a Lua or "
	  "Python method is not reached that way." },
	{ "Net.Rpc.callClient",
	  "Host only: run a function on ONE player's machine — the hit marker, the "
	  "message only they should see. Addressed by Player. Nothing comes back." },
	{ "Net.Rpc.callAllClients",
	  "Host only: run a function on EVERY machine, including this one — the "
	  "round-over horn, the explosion everybody sees. Nothing comes back. Here "
	  "on the host only the entity's HorizonCode class runs it (a Lua or Python "
	  "method is not reached, and the result is then false although the clients "
	  "were sent the call)." },
	{ "Net.Rpc.setAllowAnyClient",
	  "Let any client call that function on this entity, not just its owner. For "
	  "Lua, Python and C++ classes, which have no function header to tick. A door "
	  "belongs to nobody, so without this nobody could open it." },
	{ "Net.Rpc.sender",
	  "Which player asked for the call being handled right now, as Player Name "
	  "and Kick From Session take it. Not valid at any other moment." },
	{ "Net.Replication.declareVariableBool",
	  "Declares a replicated Bool on this entity: the host owns it, every client "
	  "is sent its value. Call it in Begin Play. With Notify on, the clients get "
	  "On Rep when a value arrives. A HorizonCode class does not need this — it "
	  "ticks Replicated in the variable list instead." },
	{ "Net.Replication.declareVariableInt",
	  "Declares a replicated Int on this entity. See Declare Replicated Bool." },
	{ "Net.Replication.declareVariableFloat",
	  "Declares a replicated Float on this entity. See Declare Replicated Bool." },
	{ "Net.Replication.declareVariableString",
	  "Declares a replicated String on this entity. See Declare Replicated Bool." },
	{ "Net.Replication.declareVariableVec3",
	  "Declares a replicated Vector on this entity. See Declare Replicated Bool." },
	{ "Net.Replication.setVariableBool",
	  "Writes a declared Bool. On the host every client is sent the new value; on "
	  "a client it takes effect HERE and the host's next value replaces it, which "
	  "is what makes a prediction possible. False = never declared." },
	{ "Net.Replication.setVariableInt",
	  "Writes a declared Int. See Set Replicated Bool." },
	{ "Net.Replication.setVariableFloat",
	  "Writes a declared Float. See Set Replicated Bool." },
	{ "Net.Replication.setVariableString",
	  "Writes a declared String. See Set Replicated Bool." },
	{ "Net.Replication.setVariableVec3",
	  "Writes a declared Vector. See Set Replicated Bool." },
	{ "Net.Replication.variableBool",
	  "Reads a declared Bool. False when the name was never declared here, which "
	  "Has Replicated Variable tells apart from a value that is simply false." },
	{ "Net.Replication.variableInt",
	  "Reads a declared Int. 0 when the name was never declared here." },
	{ "Net.Replication.variableFloat",
	  "Reads a declared Float. 0 when the name was never declared here." },
	{ "Net.Replication.variableString",
	  "Reads a declared String. Empty when the name was never declared here." },
	{ "Net.Replication.variableVec3",
	  "Reads a declared Vector. Zero when the name was never declared here." },
	{ "Net.Replication.hasVariable",
	  "Is this name declared on this entity at all — by a script or by the "
	  "entity's HorizonCode class? The one row that tells a missing declaration "
	  "apart from a value still at its default." },

	// ── Scripting ────────────────────────────────────────────────────────────
	{ "Scripting.gameInstance",
	  "The Game Instance as an Object: the one app-wide object that lives across "
	  "levels. What Watch Variable and Get Variable As JSON take as Target for it." },
	{ "Scripting.Object.as",
	  "Object itself when it is an instance of Cls (that class or one deriving "
	  "from it), otherwise none. The question a script asks; a graph's Cast To "
	  "node answers it with its own success and failure pins." },
	// Variable Watch. Made for Lua, Python and native classes: a graph has
	// Notify on Change and Bind Event.
	{ "Scripting.HorizonCode.watchVariable",
	  "Lets Subscriber hear whenever a public variable of Target changes, at the "
	  "end of the frame: a Lua or Python script runs onChanged_<Variable>(self, "
	  "source, old, new), a native C++ class onVariableChanged. An entity as "
	  "Subscriber names the script on it; left empty it is the caller. Target "
	  "is an object (an entity's class, or Get Game Instance Object). Ok is "
	  "false when there is no such object or no public variable of that name. A "
	  "graph does not hear it itself — for that, tick Notify on Change." },
	{ "Scripting.HorizonCode.unwatchVariable",
	  "Stops what Watch Variable started for Subscriber. Nothing happens when it "
	  "was not watching." },
	{ "Scripting.HorizonCode.variable",
	  "A public variable of Target as JSON text: numbers, text, lists, and "
	  "structs as objects. Empty when there is no such object or no public "
	  "variable of that name." },

	// ── Save ─────────────────────────────────────────────────────────────────
	{ "Storage.SaveGame.create",
	  "Starts a NEW save from the project's SaveGame Template, with the fields "
	  "seeded from the template defaults, and makes it active. In memory only "
	  "until Write Save. Returns the Save; Is Save Valid is false when it failed." },
	{ "Storage.SaveGame.load",
	  "Loads Saves/<id>.json, re-validates it against the template it names and "
	  "makes it active. Fails if the save or its template is missing; the Save "
	  "it returns is then not valid." },
	{ "Storage.SaveGame.write",
	  "Persists the active save to disk, atomically." },
	{ "Storage.SaveGame.close",
	  "Drops the active save without writing it." },
	{ "Storage.SaveGame.activeId",
	  "Id of the active save; empty when there is none." },
	{ "Storage.SaveGame.list",
	  "Ids of every save on disk." },
	{ "Storage.SaveGame.exists",
	  "Is there a save with this id on disk?" },
	{ "Storage.SaveGame.remove",
	  "Deletes a save file. Does not touch the active save." },
	{ "Storage.SaveGame.fields",
	  "Field names the active save's template declares — so a graph never has to "
	  "hardcode them." },
	{ "World.Trails.stampFootprint",
	  "Presses a boot-sized pit into snow or sand at a point: Length runs along the Yaw direction "
	  "(degrees around Y, 0 = +X), Width across it, Depth is 0..1. Only a pit, no heap. Surface is Snow or Sand." },
	{ "World.Trails.stampCapsule",
	  "Presses a line of pits between two points (a tyre or a sled set down). Only a pit, no heap beside it. "
	  "Depth 0..1, Surface Snow or Sand." },
	{ "World.Trails.plowCapsule",
	  "Drags a groove through snow or sand from the last position to the new one and heaps the displaced material "
	  "along both sides (Berm Width in metres, Berm Height 0..1). Call it every frame with the previous and the current "
	  "position for a continuous track." },
	{ "World.Trails.depthAt",
	  "How deep the snow or sand is pressed at a point, 0..1 (0 on a heap and on untouched ground). What footstep audio "
	  "and tracking read." },
	{ "World.Trails.heightOffsetAt",
	  "The ground's offset at a point in metres: negative in a pit, positive on a heap, 0 untouched." },
	{ "World.Trails.clear",
	  "Forgets every trail in the world." },
	{ "World.Trails.saveToSaveGame",
	  "Writes the trails into the ACTIVE save (create or load a save first), then Write Save to put it on disk." },
	{ "World.Trails.loadFromSaveGame",
	  "Reads the trails back from the active save and applies Elapsed Seconds of healing in one go (game time since the "
	  "save was written, at most one day, with the current weather). A save without trails clears them." },
	{ "Core.Debug.trailPageCount",
	  "How many 128 m pages of trodden ground exist right now (0 = untouched world)." },
	{ "Storage.SaveGame.setNumber",
	  "Writes a Float, Int or Enum field of the active save. The field is picked "
	  "from the template on the node itself." },
	{ "Storage.SaveGame.number",
	  "Reads a Float, Int or Enum field. An unknown field, or no active save, "
	  "yields the Fallback input rather than zero." },
	{ "Storage.SaveGame.setString",
	  "Writes a String field of the active save." },
	{ "Storage.SaveGame.string",
	  "Reads a String field; falls back to the Fallback input." },
	{ "Storage.SaveGame.setBool",
	  "Writes a Bool field of the active save." },
	{ "Storage.SaveGame.boolean",
	  "Reads a Bool field; falls back to the Fallback input." },
	{ "Storage.SaveGame.setStruct",
	  "Writes a Struct field. The value's definition must match the one the "
	  "template declares." },
	{ "Storage.SaveGame.structValue",
	  "Reads a Struct field of the active save." },
	{ "Storage.SaveGame.setVec3",
	  "Writes a Vec3 field of the active save." },
	{ "Storage.SaveGame.vec3",
	  "Reads a Vec3 field; falls back to the Fallback input." },
	{ "Storage.SaveGame.setEnum",
	  "Writes an Enum field of the active save. Wire in a value of the field's "
	  "own enum." },
	{ "Storage.SaveGame.enumValue",
	  "Reads an Enum field; falls back to the Fallback input." },
	{ "Storage.SaveGame.Save.isValid",
	  "Is this Save still the active one? False when Create Save or Load Save "
	  "failed, after Close Save, and once another save was created or loaded." },
	{ "Storage.SaveGame.Save.number",
	  "Get Saved Number on this Save. Falls back when it is no longer the active "
	  "save, instead of reading another one." },
	{ "Storage.SaveGame.Save.setNumber",
	  "Set Saved Number on this Save; false when it is no longer the active save." },
	{ "Storage.SaveGame.Save.string",
	  "Get Saved String on this Save. Falls back when it is no longer the active "
	  "save." },
	{ "Storage.SaveGame.Save.setString",
	  "Set Saved String on this Save; false when it is no longer the active save." },
	{ "Storage.SaveGame.Save.write",
	  "Write Save for this Save; false when it is no longer the active save." },
	{ "Storage.SaveGame.Save.close",
	  "Close Save for this Save; does nothing when it is no longer the active save." },

	// ── Level ────────────────────────────────────────────────────────────────
	{ "World.Level.loadAdditive",
	  "Loads another level ALONGSIDE this one at a world offset and returns its "
	  "zone, which every zone call takes. Hidden loads it without showing it, so "
	  "the streaming in can be paid for before the player arrives. The zone is "
	  "there from the end of this frame on." },
	{ "World.Level.Zone.isValid",
	  "Whether the zone is loaded: true from the end of the frame that loaded it "
	  "until it is unloaded. A zone number is never used twice." },
	{ "World.Level.Zone.setVisible",
	  "Shows or hides a zone without unloading it. Showing a zone loaded hidden "
	  "is the moment its entities start being drawn; hiding is cheap to undo, "
	  "unlike unload." },
	{ "World.Level.Zone.unload",
	  "Removes an additively loaded zone and everything in it." },
	{ "World.Level.activatePending",
	  "Makes the pending level the active one. The second half of a load that was "
	  "started earlier." },
	{ "World.Level.hasPendingLevel",
	  "Is a level load waiting to be activated?" },
	{ "World.Level.Zone.position",
	  "The world offset a zone was loaded at." },
	{ "World.Level.Zone.setPosition",
	  "Moves a whole loaded zone to a new world offset. How an endless world "
	  "recycles a chunk instead of loading a new one." },
	{ "World.Level.Zone.level",
	  "Which level asset a zone was loaded from." },
	{ "World.Level.loadedZones",
	  "Every additively loaded zone, as an array." },
	{ "World.Level.available",
	  "Every level asset in the project, as an array — so a level select does "
	  "not have to hardcode the list." },

	// ── String ───────────────────────────────────────────────────────────────
	{ "Core.String.equals",
	  "Are the two texts the same? Exact and case-sensitive — put To Lower on "
	  "both sides when case should not matter. This is what to branch on after "
	  "On Menu Item or On Tray Item: the Equals node next door compares NUMBERS, "
	  "and two texts arriving there both count as 0, so every id would match "
	  "every other one." },
	{ "Core.String.length",
	  "How many characters the text has. \"ä\" counts one, though it takes two "
	  "bytes; String Byte Length gives the bytes." },
	{ "Core.String.byteLength",
	  "How many bytes the text takes as UTF-8. Plain letters and digits are one "
	  "byte each, an accented or non-Latin letter two to four (\"ä\" is 2)." },
	{ "Core.String.substring",
	  "Count characters starting at Start (counting from 0). A range past the end "
	  "is clamped rather than an error, and a character is never cut in half." },
	{ "Core.String.contains",
	  "Does the text contain this piece? Case-sensitive." },
	{ "Core.String.find",
	  "Where the piece first occurs, in characters counting from 0, or -1 when it "
	  "does not." },
	{ "Core.String.replace",
	  "Replaces every occurrence of From with To." },
	{ "Core.String.toUpper",
	  "The text in upper case: Latin (accents included), Greek and Cyrillic "
	  "letters change, everything else stays as it is." },
	{ "Core.String.toLower",
	  "The text in lower case: Latin (accents included), Greek and Cyrillic "
	  "letters change, everything else stays as it is." },
	{ "Core.String.trim",
	  "Removes whitespace from both ends — what a text input needs before it is "
	  "compared to anything." },
	{ "Core.String.startsWith",
	  "Does the text begin with this piece?" },
	{ "Core.String.endsWith",
	  "Does the text end with this piece?" },
	{ "Core.String.toNumber",
	  "Parses the text as a number. Text that is not one yields 0, so this cannot "
	  "tell \"0\" from nonsense — validate first if that matters." },
	};

	// ── The sky properties ───────────────────────────────────────────────────
	// World.Environment and World.Weather are generated from the field lists in
	// Engine/World/EnvironmentFields.h: 71 fields, each producing a getter and a
	// set… row. A hand-written table would be a hundred rows that say the same
	// thing twice and go stale the moment a field is added — so this is keyed by
	// the FIELD, capitalised ("World.Environment.cloudCoverage" and
	// "….setCloudCoverage" → "CloudCoverage"; a switch's is…/set… name keeps its
	// public spelling, "DayNightCycleEnabled"), and the wording is composed around it.
	//
	// The sentences are the ones the Sky entity's own properties carry in the
	// Details panel (EditorHelp.cpp), because they describe the same value.
	//
	// `weather` says what a Weather component does to the field, read off
	// WeatherSystem::update: Driven fields are written toward the preset every
	// tick but released once something else changes them (its `drive` back-off),
	// until the next preset reclaims them; Forced is rewritten every tick.
	enum class Wx { None, Driven, Forced };
	struct Field { const char* name; const char* what; Wx weather = Wx::None; };
	constexpr Field kEnvFields[] = {
		{ "TimeOfDay", "the sky's clock: 0 and 1 are midnight, 0.5 noon, sunrise 0.25 in summer (the season's Daylight moves it). It only moves the sun while Day Night Cycle is on" },
		{ "CycleSeconds", "how many real seconds a full day takes while Auto Advance runs the clock" },
		{ "Season", "the season, one value that runs in a circle: 0 spring, 1 summer, 2 autumn, 3 winter, 4 spring again, and 2.5 half way from autumn to winter. The sky and every material that reads the season follow it" },
		{ "SunIntensity", "how strong the sun is, and with it the whole daylit scene" },
		{ "MoonIntensity", "how strong the moonlight is — the difference between a night you can see in and a black screen" },
		{ "MoonPhase", "the moon's phase: 0 new, 0.5 full" },
		{ "MoonCycleDays", "how many days a full new-to-full-to-new cycle takes" },
		{ "CloudCoverage", "how much of the sky the cloud layer fills: 0 clear, 1 overcast", Wx::Driven },
		{ "WindDirection", "which way the clouds drift, in degrees" },
		{ "WindSpeed", "how fast the clouds drift", Wx::Driven },
		{ "CloudHeight", "the world height of the cloud deck's base, in metres" },
		{ "CloudDomeHeight", "how high the sky-dome clouds look: 1 is classic, larger is further up and smaller" },
		{ "CloudShadowStrength", "how dark the shadows the cloud layer casts on the ground get" },
		{ "CloudEvolution", "how fast clouds change shape as they drift; 0 freezes the formation" },
		{ "CloudDensity", "how solid the clouds are: low is wispy, high is thick and dark underneath" },
		{ "CloudFluffiness", "how broken up the cloud edges are, from a smooth sheet to billowy" },
		{ "ContrailAmount", "how many vapour trails cross the high sky" },
		{ "CirrusAmount", "how much thin fibrous cirrus sits above the main clouds" },
		{ "CirrusSeed", "which cirrus pattern is drawn — a different sky, not a different amount" },
		{ "GodRays", "the shafts of light through gaps in the cloud; they need broken cover to shine through" },
		{ "ShootingStars", "how often meteors streak across the night sky" },
		{ "LensFlare", "the camera artefact when the sun is in shot" },
		{ "FogDensity", "how thick the atmospheric haze is; even a very small amount gives a landscape distance", Wx::Driven },
		{ "FogHeightFalloff", "how much the fog pools near the ground instead of filling the air evenly" },
		{ "FogMode", "whether fog is the flat Analytic blend or a real raymarched Volumetric one with light shafts and in-fog shadow" },
		{ "FogQuality", "the volumetric fog's froxel grid size, Low, Medium or High — only matters in volumetric mode" },
		{ "FogVolumeDistance", "how far the volumetric fog reaches before the analytic fog above continues, in metres" },
		{ "FogAlbedo", "the volumetric fog's scattering tint; white scatters the sky and sun colour unchanged" },
		{ "FogAnisotropy", "the volumetric fog's scattering phase: negative scatters back toward the camera, positive brightens a shaft toward the sun" },
		{ "FogNoiseAmount", "how much 3D noise breaks up the volumetric fog's height formula into wisps and patches" },
		{ "FogNoiseScale", "the world size of one period of the volumetric fog's noise" },
		{ "FogBankDensity", "a ground-hugging volumetric fog bank layered on top of the height fog" },
		{ "FogBankBaseY", "the world height of the volumetric fog bank's lower edge" },
		{ "FogBankThickness", "how tall the volumetric fog bank stands; its top is soft, not a hard line" },
		{ "FogLocalLightScatter", "how much point and spot lights scatter inside the volumetric fog, 0 switches it off" },
		{ "RainAmount", "how hard it is raining, 0 to 1", Wx::Driven },
		{ "SnowAmount", "how hard it is snowing, 0 to 1", Wx::Driven },
		{ "Wetness", "how wet surfaces look after rain", Wx::Driven },
		{ "Flash", "the lightning flash, driven per strike by the Weather system", Wx::Forced },
		{ "AuroraIntensity", "how strong the aurora ribbons are; 0 switches them off" },
		{ "MilkyWayIntensity", "how bright the galaxy's band is across the night sky" },
		{ "NebulaIntensity", "how visible the deep-space nebula is behind the stars" },
		{ "NebulaSeed", "which nebula shape is generated" },
		{ "NebulaCoverage", "how much of the sky the nebula spans" },
		{ "StarBrightness", "how bright the star field is; stars fade out by themselves as the sky lightens" },
		{ "StarDensity", "how many stars there are" },
		{ "StarSize", "how large stars are drawn" },
		{ "StarSizeVariation", "how much star sizes differ; 0 makes every star the same, which reads as artificial" },
		{ "StarGlow", "the halo around each star: 0 crisp points, higher a softer sky" },
		{ "StarTwinkle", "how much the stars flicker" },
		{ "AuroraHeight", "how tall the aurora ribbons stand above the horizon" },
		{ "AuroraFragmentation", "how broken the ribbons are, from a smooth curtain to ragged streaks" },
		{ "DayNightCycleEnabled", "whether Time Of Day drives the sun, sky and shadows; off, the scene's own directional light is used" },
		{ "AutoAdvanceEnabled", "whether Time Of Day runs on by itself, one day per Day Cycle Seconds; it needs Day Night Cycle on as well" },
		{ "MoonPhaseAutomatic", "whether the moon phase moves on with the days while Auto Advance runs the clock" },
		{ "CloudShadowsEnabled", "whether the cloud layer darkens the ground under it" },
		{ "CloudInterShadowsEnabled", "whether clouds cast shadows within their own body, so a tall tower darkens what is behind it" },
		{ "LowResCloudsEnabled", "whether the clouds are raymarched at quarter resolution and upscaled — much cheaper, slightly softer" },
		{ "CloudMode", "the cloud layer: Dome is painted on the sky (cheap, never comes closer), Volumetric real 3D volumes the camera can fly into" },
		{ "CloudQuality", "how many steps the cloud raymarch takes, Low, Medium or High — the most expensive sky setting there is" },
		{ "CloudStyle", "Classic, the original flat drifting layer, or Realistic, cauliflower shapes that tower and dissolve" },
		{ "CloudType", "the kind of Realistic cloud: mixed cumulus, flat cumulus, towering cumulus congestus, stratocumulus sheets or cumulonimbus" },
		{ "NebulaQuality", "the nebula's detail level, Performance, High or Max" },
		{ "SunColor", "the tint of the sunlight; the sky reddens the sun near the horizon on its own" },
		{ "MoonColor", "the tint of the moonlight at night" },
		{ "CloudTint", "the colour multiplied into the clouds" },
		{ "NebulaColor", "the nebula's cool interior veil" },
		{ "NebulaColor2", "the nebula's warm filament regions" },
		{ "NebulaColor3", "the nebula's deep red filament regions" },
		{ "AuroraColor", "the aurora's colour at its lower edge, where it is brightest" },
		{ "AuroraColorTop", "the colour the aurora fades into at the top of the ribbon" },
		{ "StarColor", "the tint over the whole star field; the per-star variation survives it" },
	};

	// The entry both env rows for a field are built from, or null.
	const Field* envField(std::string_view name)
	{
		for (const Field& f : kEnvFields)
			if (name == f.name) return &f;
		return nullptr;
	}

	// Split "World.Environment.setCloudCoverage" into (set, "CloudCoverage"),
	// "World.Weather.windSpeed" into (get, "WindSpeed") and
	// "World.Environment.isDayNightCycleEnabled" into (get, "DayNightCycleEnabled").
	bool splitEnv(std::string_view id, bool& isSet, std::string& field)
	{
		std::string_view rest;
		for (std::string_view prefix : { std::string_view("World.Environment."), std::string_view("World.Weather.") })
			if (id.size() > prefix.size() && id.starts_with(prefix)) rest = id.substr(prefix.size());
		if (rest.empty()) return false;
		const auto upperAt = [&](size_t i) { return rest.size() > i && rest[i] >= 'A' && rest[i] <= 'Z'; };
		isSet = rest.starts_with("set") && upperAt(3);
		if (isSet) rest.remove_prefix(3);
		else if (rest.starts_with("is") && upperAt(2)) rest.remove_prefix(2);
		field = std::string(rest);
		if (field[0] >= 'a' && field[0] <= 'z') field[0] = static_cast<char>(field[0] - 'a' + 'A');
		return true;
	}
} // namespace

std::string engineCall(std::string_view id)
{
	for (const Row& r : kDocs)
		if (id == r.id) return r.doc;

	bool isSet = false;
	std::string field;
	if (splitEnv(id, isSet, field))
	{
		if (const Field* f = envField(field))
		{
			std::string out = isSet ? "Sets " : "Reads ";
			out += f->what;
			out += ". This is the Sky entity's Environment component — the same "
			       "value its Details panel shows.";
			// The one thing a graph author has to know before writing to the sky:
			// whether the Weather system owns this field while it is present.
			if (isSet)
			{
				switch (f->weather)
				{
				case Wx::Driven:
					out += " A Weather component in the scene steers this field toward "
					       "its preset every tick, but lets go of it once something "
					       "else changes it — a value set here stays until a new "
					       "weather preset is chosen.";
					break;
				case Wx::Forced:
					out += " A Weather component in the scene rewrites it every tick, "
					       "so a value set here does not survive while one exists.";
					break;
				case Wx::None:
					out += " A Weather component in the scene leaves this field alone.";
					break;
				}
			}
			return out;
		}
	}
	return {};
}

bool hasEngineCall(std::string_view id)
{
	return !engineCall(id).empty();
}

int         explicitCount()      { return static_cast<int>(std::size(kDocs)); }
const char* explicitId(int i)    { return kDocs[i].id; }
int         envFieldCount()      { return static_cast<int>(std::size(kEnvFields)); }
const char* envFieldName(int i)  { return kEnvFields[i].name; }

} // namespace HE::Ed::NodeDocs
