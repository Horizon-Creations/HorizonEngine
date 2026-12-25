#include "EditorHelp.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace HE::Ed::Help
{
namespace
{
	// ── The table ────────────────────────────────────────────────────────────
	// Ordered by where the control lives, not alphabetically: the entries for
	// one component belong next to each other, because that is how they are
	// written and how a gap in them is spotted.
	//
	// Keys ending in a component name and a label ("Light/Range") are found by
	// the Details panel automatically — the component section pushes its name as
	// the scope and EditorWidgets::Row looks the row's label up. Dotted keys
	// ("viewport.play") are for hand-drawn controls that ask for their help by
	// name.
	//
	// `title` is empty wherever the label on screen already is the heading.
	constexpr Entry kEntries[] = {

	// ── Details: what each component IS ──────────────────────────────────────
	// Keyed under "Component/" because a component's NAME is also a row label in
	// places ("Material" is both a component and an asset slot).
	{ "Component/Transform", "Transform",
	  "Where the entity is, how it is turned and how big it is. Children inherit "
	  "it, so moving a parent moves everything under it.",
	  "", "scenes#components" },
	{ "Component/Transform 2D", "Transform 2D",
	  "The flat counterpart of Transform, for sprites and 2D physics: a position "
	  "in the XY plane, one rotation angle and a 2D scale.",
	  "", "scenes#components" },
	{ "Component/Mesh", "Mesh",
	  "Draws a static mesh asset at the entity's transform. Pair it with a "
	  "Material component to say what it looks like.",
	  "", "scenes#components" },
	{ "Component/Skeletal Mesh", "Skeletal Mesh",
	  "A mesh deformed by a skeleton. An Animator component on the same entity "
	  "drives the bones; without one the mesh stands in its bind pose.",
	  "", "systems#animation" },
	{ "Component/Material", "Material",
	  "Which material asset shades this entity's mesh, plus per-entity overrides "
	  "of its parameters — one material asset, differently tuned per entity.",
	  "", "materials#parameters" },
	{ "Component/Light", "Light",
	  "Makes the entity a light source. Directional lights light the whole scene "
	  "from a direction; point and spot lights have a position and a range.",
	  "", "rendering#lighting" },
	{ "Component/Decal", "Decal",
	  "Projects a texture onto whatever geometry is underneath — bullet holes, "
	  "puddles, painted markings — without touching the surface's own material.",
	  "", "rendering#postfx" },
	{ "Component/Rope", "Rope",
	  "Turns a handful of control points into a tube or a flat band — a rope, a "
	  "chain, a cable, a grapple line. It is geometry, not simulation: the points "
	  "are where you put them, or where the entities its ends are attached to are.",
	  "", "scenes#components" },
	{ "Component/Spline", "Spline",
	  "A line or a closed outline through its control points — a lake shore, a "
	  "path, a fence run. It draws nothing in the game: the editor shows it as a "
	  "guide, and whatever is built along it reads the points. Draw and edit it "
	  "with the Spline mode of the Scene toolbar, or type the points in here.",
	  "", "scenes#components" },
	{ "Component/Trail", "Trail",
	  "Leaves a band behind the entity as it moves: a weapon swipe, a tyre mark in "
	  "the air, a projectile streak. Points are dropped as it travels and fade out "
	  "again after their lifetime.",
	  "", "systems#particles" },
	{ "Component/Water Obstacle", "Water Obstacle",
	  "Makes the landscape water treat the entity as standing in it: a rock in a "
	  "river, a bridge pier, a post in a lake. Where the water runs past it, foam "
	  "gathers along its mesh bounds, thick where the water meets it and trailing "
	  "off downstream, the stronger the faster the water. Still water shows none. "
	  "The water does not flow around it: this is the foam, not a change to the water.",
	  "", "scenes#components" },
	{ "Component/Rigid Body", "Rigid Body",
	  "Hands the entity to the physics solver. Without a Collider it uses a box "
	  "derived from the transform.",
	  "", "systems#physics" },
	{ "Component/Collider", "Collider",
	  "The shape physics actually collides with, which does not have to match the "
	  "mesh. Axis-aligned in the body's local frame; a capsule stands along Y.",
	  "", "systems#physics" },
	{ "Component/Character Controller", "Character Controller",
	  "Movement for something that walks: it climbs steps, slides off steep "
	  "slopes and stays upright, instead of tumbling the way a rigid body would.",
	  "", "systems#physics" },
	{ "Component/Movement", "Movement",
	  "What a character is doing, in the form an animator wants to read: how fast "
	  "it may go and what it was told to do this frame.",
	  "", "systems#animation" },
	{ "Component/Replication", "Replication",
	  "Whether the entity is shared in a multiplayer game: the host sends its "
	  "state to the clients that are near enough. Every entity has this "
	  "category and every entity starts switched off, which is right for muzzle "
	  "flashes, debris and anything else nobody else needs to see.",
	  "", "collaboration#gameplay" },
	{ "Component/Camera", "Camera",
	  "A viewpoint the game can render from. Exactly one camera per scene may be "
	  "the main one; that is the one play mode looks through.",
	  "", "rendering#cameras" },
	{ "Component/Camera Rig", "Camera Rig",
	  "Puts this camera on a target entity — in its head (first person) or on a "
	  "boom behind it (third person). First person is simply an arm length of 0.",
	  "", "rendering#cameras" },
	{ "Component/Script", "Script",
	  "Runs a Lua or Python script on this entity: onBeginPlay once, onTick every "
	  "frame, onFixedTick at the project's fixed timestep (Project Settings). "
	  "Properties the script exposes appear below it.",
	  "", "scripting#attach" },
	{ "Component/Terrain", "Terrain",
	  "A generated landscape: a heightfield the size of the entity, split into "
	  "chunks with their own level of detail, sculptable and paintable.",
	  "", "scenes#terrain" },
	{ "Component/Landscape Stamp", "Landscape Stamp",
	  "A heightmap laid over the Tile Landscape: the texture's red channel is "
	  "added to the ground under this entity. Move, turn and scale the entity "
	  "to place it, as often as you like; the landscape is not changed until an "
	  "export bakes the stamps into the shipped pack. A stamp that is not "
	  "moved costs nothing while the editor runs.",
	  "", "scenes#terrain" },
	{ "Landscape Stamp/Enabled", "",
	  "Off takes the stamp away without deleting the entity; the ground under "
	  "it goes back to what it was.",
	  "", "scenes#terrain" },
	{ "Landscape Stamp/Heightmap File", "",
	  "The heightmap as a picture file instead of a texture asset: PNG or PGM at 8 or 16 bits, or a headerless .r16 / .raw. "
	  "A file is read at 16 bits, 65 536 height steps; a texture asset holds 8 bits, 256 steps, which shows as terraces on a "
	  "tall stamp. Absolute, or relative to the project's folder. When both are set the file is used. The file is only needed "
	  "while editing: an export bakes the stamps into the landscape.",
	  "", "scenes#terrain" },
	{ "Landscape Stamp/Browse Heightmap...", "",
	  "Opens a file dialog and puts the chosen heightmap file into the field above.",
	  "", "scenes#terrain" },
	{ "Tile Landscape/Stamp Heightmap File", "",
	  "The heightmap file the next stamp placed by the Stamp tool gets (16-bit PNG, PGM, .r16). Used instead of the texture when set.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Browse Heightmap...", "",
	  "Opens a file dialog for the Stamp tool's heightmap file.",
	  "", "editor#landscape-mode" },
	{ "Landscape Stamp/Channel", "",
	  "Which channel of the texture or file is the height: red, green, blue, alpha, or the grey value of the colour "
	  "(Luminance). One packed texture can so hold up to four different stamps. A grey picture gives its grey for red, green "
	  "and blue; a picture without an alpha channel is white (full height) for Alpha.",
	  "", "scenes#terrain" },
	{ "Tile Landscape/Stamp Channel", "",
	  "The channel of the heightmap the next stamp placed by the Stamp tool reads: red, green, blue, alpha or the grey value.",
	  "", "editor#landscape-mode" },
	{ "Landscape Stamp/Size", "",
	  "Edge length of the stamp's square footprint at scale 1. The entity's X "
	  "and Z scale stretch it.",
	  "", "scenes#terrain" },
	{ "Landscape Stamp/Height", "",
	  "How many metres a white pixel adds, at scale 1 (the entity's Y scale "
	  "multiplies it). A negative value digs instead of raising.",
	  "", "scenes#terrain" },
	{ "Landscape Stamp/Falloff", "",
	  "How far in from its edge the stamp fades out, as a share of the way to "
	  "the centre. 0 is a hard edge, 1 fades over the whole stamp.",
	  "", "scenes#terrain" },
	{ "Component/Tile Landscape", "Tile Landscape",
	  "A landscape too big to hold in memory: a grid of 512 m tiles in a pack "
	  "file, streamed in around the camera and drawn with a quadtree of "
	  "levels of detail, out to 100 km. It does not replace the Terrain "
	  "component, which stays the right tool for one small landscape; use "
	  "Migrate Terrain to Tiles to turn one into a tile landscape.",
	  "", "editor#landscape-mode" },
	{ "Component/Foliage", "Foliage",
	  "Scatters a mesh across this entity's terrain — grass, rocks, trees. The "
	  "instances are generated, not saved, so a seed reproduces the same layout.",
	  "", "scenes#foliage" },
	{ "Component/Nav Mesh", "Nav Mesh",
	  "The walkable surface, baked from the scene's static geometry. Agents can "
	  "only path where a nav mesh has been baked.",
	  "", "systems#navigation" },
	{ "Component/Nav Agent", "Nav Agent",
	  "Walks the entity along a path across the baked nav mesh — what makes an "
	  "enemy come after the player or a villager keep a patrol. Scripts drive it "
	  "with the Nav calls; give it a Character Controller as well and it walks "
	  "through the world the way the player does, colliding instead of gliding.",
	  "", "systems#navigation" },
	{ "Component/Audio Source", "Audio Source",
	  "Plays an audio asset from this entity. Switch on Spatial and it is heard "
	  "from where it stands, quieter with distance.",
	  "", "systems#audio" },
	{ "Component/Audio Listener", "Audio Listener",
	  "The ears of the scene — where spatial audio is heard from. One per scene, "
	  "normally on the camera or the player. Without one, the main camera hears.",
	  "", "systems#audio" },
	{ "Component/Animator", "Animator",
	  "Plays one animation clip on this entity's skeleton.",
	  "", "systems#animation" },
	{ "Component/Animator Blend", "Animator Blend",
	  "Cross-fades two clips by weight — walk into run, aim into idle.",
	  "", "systems#animation" },
	{ "Component/Animation Layers", "Animation Layers",
	  "Poses laid on top of whatever the animator is doing: a reload on the "
	  "upper body while the legs keep running, an aim offset over an idle. Each "
	  "layer has its own clip, its own weight and a bone mask saying which part "
	  "of the skeleton it may touch.",
	  "", "systems#animation" },
	{ "Component/Inverse Kinematics", "Inverse Kinematics",
	  "Corrects the finished pose against the world it is standing in: feet onto "
	  "the ground that is actually under them, head and spine turned towards "
	  "something worth looking at. It runs after the animators and after the "
	  "layers, so it holds whatever they came up with.",
	  "", "systems#animation" },
	{ "Component/Root Motion", "Root Motion",
	  "Moves the entity by the motion the animator put into the root bone, and "
	  "takes that motion back out of the pose. Without it a walk cycle slides on "
	  "the spot; with it, and set to Off, nothing changes.",
	  "", "systems#animation" },
	{ "Component/Animator State Machine", "Animator State Machine",
	  "Runs an animator state machine asset: states with clips, and transitions "
	  "that fire on parameters. The graph decides which clip plays.",
	  "", "systems#animation" },
	{ "Component/Property Animator", "Property Animator",
	  "Animates component properties over time from a property clip — a moving "
	  "platform, a fading light — with no skeleton involved.",
	  "", "systems#animation" },
	{ "Component/Sequence Player", "Sequence Player",
	  "Plays a cinematic sequence: several actors, their skeletal clips, camera "
	  "cuts, events and sound on one clock. The actors are the sequence's own "
	  "bindings, found by their entity ID; this entity is the cutscene's owner "
	  "and receives the events that name no actor. Runs only while the game "
	  "plays.",
	  "", "cutscenes#playing" },
	{ "Component/Particle System", "Particle System",
	  "Emits particles from this entity. The emitter's shape, rate and look come "
	  "from a particle system asset, edited in its own tab.",
	  "", "systems#particles" },
	{ "Component/Save State", "Save State",
	  "Marks what a savegame keeps for this entity, so a saved game restores it "
	  "as it was rather than as the scene file has it.",
	  "", "scenes#scene-files" },
	{ "Component/Streaming", "Streaming",
	  "Where this entity lives when the scene is split into cells: in a cell that "
	  "loads around the camera, or always loaded in the base scene.",
	  "", "scenes#streaming" },
	{ "Component/Mobility", "Mobility",
	  "Whether this entity may ever change at run time. Static lets the engine "
	  "reduce it to flat render/physics data (entity cooking) once nothing else "
	  "about it objects; Movable keeps it a full entity. With no Mobility "
	  "component the engine decides on its own from what the entity carries.",
	  "", "rendering#performance" },
	{ "Component/Tags", "Tags",
	  "Labels a script asks about (Has Tag, entity:hasTag(\"Coin\")): exact, "
	  "case-sensitive names. Scripts add and remove them at run time too.",
	  "", "scenes#scene-files" },
	{ "Component/LOD", "LOD",
	  "Swaps this entity's mesh for cheaper versions as the camera gets further "
	  "away.",
	  "", "rendering#performance" },
	{ "Component/Environment", "Environment (Sky)",
	  "The sky, sun, moon, clouds, stars and fog of this scene. It lives on an "
	  "ordinary Sky entity you can add or remove from the Environment window.",
	  "", "rendering#sky" },
	{ "Component/Weather", "Weather",
	  "Drives the sky toward a weather state — clouds, fog, wind, rain or snow — "
	  "and takes over those Environment values while it is present.",
	  "", "rendering#weather" },
	{ "Component/UI Canvas", "UI Canvas",
	  "A surface for UI elements. On an entity in the world it is a screen you "
	  "can walk up to; the elements below it are laid out inside it.",
	  "", "ui#entity-ui" },
	{ "Component/UI Element", "UI Element",
	  "Position, size and anchoring of one widget inside its canvas.",
	  "", "ui#elements" },
	{ "Component/UI Text", "UI Text", "A line of text inside a UI canvas.",
	  "", "ui#elements" },
	{ "Component/UI Image", "UI Image", "A textured rectangle inside a UI canvas.",
	  "", "ui#elements" },
	{ "Component/UI Button", "UI Button",
	  "A clickable region with a colour per state and an action to fire.",
	  "", "ui#elements" },
	{ "Component/World Widget", "World Widget",
	  "Hangs a Widget asset at this entity while the game runs: a name plate over "
	  "a head, a sign at a door. The widget is drawn on a flat plate in the scene "
	  "that stands with its bottom centre on the entity plus the offset. It is an "
	  "object like any other: smaller with distance, and a wall in front covers it. "
	  "The mouse works its buttons and sliders where they are seen, unless a "
	  "collider stands in between. While the game holds the mouse captive, the "
	  "middle of the picture is the pointer: look at a button and click.",
	  "", "ui#elements" },
	{ "World Widget/Widget", "",
	  "The Widget asset to show. Its canvas is the plate's picture, so give it a "
	  "small canvas. Pick it from the project's widgets.",
	  "", "ui#elements" },
	{ "World Widget/Offset", "",
	  "Where the plate hangs, measured from the entity's position along the world "
	  "axes, in metres. Two metres up puts it over a character's head.",
	  "", "ui#elements" },
	{ "World Widget/Pixels Per Metre", "",
	  "How many canvas pixels make one metre of plate. A 256 pixel wide widget at "
	  "256 is one metre wide; a lower number makes the plate bigger.",
	  "", "ui#elements" },
	{ "World Widget/Face Camera", "",
	  "On, the plate always turns to the camera, as a name plate does. Off, it "
	  "keeps the entity's rotation, like a sign on a wall, and is seen from both sides.",
	  "", "ui#elements" },
	{ "World Widget/Lit", "",
	  "Off, the plate shows its own colours whatever the light, with soft edges: "
	  "a name plate that reads at night. On, it is a painted board in the scene: "
	  "the lights and shadows fall on it, it casts a shadow and reflections show "
	  "it. Its edges are then cut out instead of blended, so half transparent "
	  "parts of the widget are either there or not.",
	  "", "ui#elements" },
	{ "World Widget/Max Distance", "",
	  "Farther from the camera than this and the plate is hidden. 0 shows it at "
	  "any distance.",
	  "", "ui#elements" },
	{ "World Widget/Visible", "",
	  "Switches the plate off without removing the component. Scripts get the "
	  "live widget with World Widget Of and can set its texts.",
	  "", "ui#elements" },

	// ── Transform ────────────────────────────────────────────────────────────
	{ "Transform/Position", "",
	  "Where the entity sits, in metres. Relative to the parent when it has one.",
	  "", "scenes#components" },
	{ "Transform/Rotation", "",
	  "Rotation in degrees around X, Y and Z. Y is the one that turns a standing "
	  "character to face elsewhere.",
	  "", "scenes#components" },
	{ "Transform/Scale", "",
	  "Size multiplier per axis. 1 is the mesh's authored size; non-uniform scale "
	  "on a physics body is approximated by the collider shape.",
	  "", "scenes#components" },

	// ── Mesh ─────────────────────────────────────────────────────────────────
	{ "Mesh/LOD Bias", "",
	  "Nudges level-of-detail selection: 0 lets the engine choose, higher values "
	  "force a coarser mesh sooner. For meshes that can afford to be cheap.",
	  "", "rendering#performance" },
	{ "Mesh/Visible", "",
	  "Off hides the mesh from rendering entirely — no draw call, no shadow. The "
	  "entity and its physics are untouched.",
	  "", "scenes#components" },
	{ "Mesh/Casts Shadow", "",
	  "Whether this mesh appears in the shadow maps. Turning it off for small "
	  "clutter is one of the cheapest performance wins there is.",
	  "", "rendering#shadows" },
	{ "Mesh/Receives Shadow", "",
	  "Whether shadows from other objects darken this mesh. Off is for surfaces "
	  "that should stay evenly lit, such as an emissive panel.",
	  "", "rendering#shadows" },

	// ── Material ─────────────────────────────────────────────────────────────
	{ "Material/Shader", "",
	  "The material asset that shades this mesh. Drop one from the Content "
	  "Browser, or click to pick from every material in the project.",
	  "", "materials#concept" },
	{ "Material/Base Color", "",
	  "The surface's colour under white light. For metals this is the reflection "
	  "tint rather than a paint colour.",
	  "", "rendering#lighting" },
	{ "Material/Metallic", "",
	  "0 for non-metals, 1 for bare metal. The values in between are for a "
	  "transition — dust on chrome — not for a general dial.",
	  "", "rendering#lighting" },
	{ "Material/Roughness", "",
	  "How rough the surface is: 0 is a mirror, 1 is chalk. This is the value "
	  "that decides whether something reads as wet, polished or worn. On the "
	  "engine water it is the z component of Surface: keep it low for sharp "
	  "reflections and a tight sun glint. Distant water is made rougher on top "
	  "of it, the way the eye averages ripples it can no longer resolve.",
	  "", "rendering#lighting" },
	{ "Material/Opacity", "",
	  "1 is solid. Below 1 the surface is see-through, which also moves it into "
	  "the transparent pass — so it no longer writes depth. On the engine water "
	  "(already transparent) the parameter of that name is the opacity looking "
	  "straight down into clear water; depth tint, Fresnel and foam raise it. "
	  "In the last metres before a landscape's shore it falls toward a quarter "
	  "of itself as the water gets shallower, so the ground shows through.",
	  "", "rendering#lighting" },
	{ "Material/Slot Overrides", "Slot Overrides",
	  "One picker per material slot of the entity's mesh (its LOD 0 mesh, when "
	  "it has LOD levels). A slot set here replaces that slot's material for THIS "
	  "entity only — the mesh asset and every other entity using it are "
	  "untouched. An empty slot keeps the mesh's own material, or the Asset "
	  "above when one is set: the asset covers every slot you leave empty, a "
	  "slot override wins over it. LOD levels follow along: their sections are "
	  "matched to LOD 0's slots by material, else by position.",
	  "", "materials#concept" },

	// The engine water's knobs (Engine/Materials/Water.hasset, docs/water-shader-
	// plan.md). They are rows of "Material Parameters (this entity)", whose label
	// is the parameter's NAME — data, so editor_help_audit cannot see them;
	// test_engine_materials walks the shipped asset's names against this table.
	// Roughness and Opacity share the entries above with the Surface block.
	{ "Material/ShallowColor", "",
	  "Water colour where the view ray through the water is short — looking "
	  "straight down. Blends toward Deep Color as the path through the water "
	  "grows.",
	  "", "materials#water" },
	{ "Material/DeepColor", "",
	  "Water colour where the view ray through the water is long — toward the "
	  "horizon, or in murky water. Usually a darker, bluer version of Shallow "
	  "Color.",
	  "", "materials#water" },
	{ "Material/Turbidity", "",
	  "x = absorption per metre: higher is murkier, the deep colour arrives "
	  "sooner. y = the water depth in metres the tint assumes; the scene depth "
	  "below the surface is not read yet (in the last three metres before a "
	  "landscape's shore the real depth takes over, so shallows are clear). z = shore width: at a landscape's "
	  "waterline the water fades in over this many metres of depth instead of "
	  "ending in a hard edge (0 = hard, up to 1). w = shore foam: the lace "
	  "along the waterline (0 = none, 1 = strong).",
	  "", "materials#water" },
	{ "Material/WaveA", "",
	  "The swell, the largest of three wave trains. x = direction in degrees "
	  "(0 = +X, 90 = +Z), y = speed in m/s, z = wavelength in metres, "
	  "w = steepness (0 is flat, about 0.3 is choppy). Each train also drives a "
	  "second, shorter and weaker one at a turned angle, so the sea is not a "
	  "single grid of crests. The waves bend the normal only, the mesh stays "
	  "flat.",
	  "", "materials#water" },
	{ "Material/TessWaves", "",
	  "Only in the Tessellation permutation of the water. x = how high the real waves "
	  "stand, as a multiple of the waves' own amplitude (0.6 is the default; a river "
	  "wants less, an open sea more). y = metres of water over which they grow in from "
	  "the coast (0.1 to 3): the surface is flat at the waterline whatever x is. A "
	  "landscape's water sets it per body in the landscape's Water details.",
	  "", "materials#water" },
	{ "Material/Flow", "",
	  "Only in the Flow permutation of the water, which a water body with a current draws "
	  "with (a landscape's Water details, Flow, or water.setFlow). x, y = the current's X "
	  "and Z in world axes, metres per second: the ripples, the foam lace and the caustics "
	  "are carried along it, so the surface visibly runs downstream. The big wave trains and "
	  "the tessellated swell keep their own direction. The engine sets it per body; still "
	  "water has no such knob and costs nothing extra.",
	  "", "materials#water" },
	{ "Material/WaveB", "",
	  "Second wave train, laid across the swell so the crests do not line up. "
	  "x = direction in degrees, y = speed in m/s, z = wavelength in metres, "
	  "w = steepness. A steepness of 0 switches it off. The foam sits on the "
	  "crests of this train and of the fine ripples.",
	  "", "materials#water" },
	{ "Material/WaveC", "",
	  "Fine ripples on top of the two larger trains. x = direction in degrees, "
	  "y = speed in m/s, z = wavelength in metres, w = steepness. The three "
	  "steepnesses together also set how strong the irregular chop on top is: "
	  "all three at 0 gives a flat surface.",
	  "", "materials#water" },
	{ "Material/Surface", "",
	  "The four plain surface numbers of the water in one row. x = Fresnel "
	  "exponent (1 to 10): how quickly the surface turns reflective toward "
	  "grazing angles, 5 is physical water, lower values make it mirror-like "
	  "even when you look down into it. y = reflection (0 to 1): how strongly "
	  "sky and scene reflection cover the water, it scales the Fresnel lift of "
	  "the opacity and the specular strength, 0 leaves only the water colour. "
	  "z = roughness (0 to 1): low gives sharp reflections and a tight sun "
	  "glint, distant water is made rougher on top. w = specular (0 to 1): "
	  "strength of the specular reflection for a non-metal (0.5 = F0 0.04), "
	  "multiplied by the reflection; about 0.3 gives water's real F0 of 0.02.",
	  "", "materials#water" },
	{ "Material/ShallowWater", "",
	  "How water behaves in the last three metres before a landscape's shore (a plane "
	  "has no shore, so nothing changes there). x = clear depth in metres (0 to 3): "
	  "from this much water on, Opacity is whole; shallower water lets the "
	  "ground show through more. Raise it to see further into the shallows "
	  "before the water turns opaque. y = tint start (0 to 1, shore closeness "
	  "where 0 is three metres of water or more and 1 is none): where the depth tint "
	  "has fully taken over the real depth, 0.5 is a metre and a half; further out it "
	  "blends to the assumed depth in Turbidity. z = opacity floor (0 to 1): "
	  "the share of Opacity left at no depth at all. w is reserved and does "
	  "nothing yet.",
	  "", "materials#water" },
	{ "Material/Refraction", "",
	  "How much the waves bend the view into the water: the depth tint and the "
	  "caustics move with the waves. The scene behind the water is not "
	  "distorted yet.",
	  "", "materials#water" },
	{ "Material/FoamColor", "",
	  "Colour of the foam on the wave crests. Near-white reads as foam; a "
	  "tinted value suits murky or polluted water.",
	  "", "materials#water" },
	{ "Material/Foam", "",
	  "x = coverage, the share of the wave crests that foam (0 = none; the "
	  "default is a few whitecaps, 0.3 is a rough sea), y = strength 0..1, "
	  "z = size of the noise that breaks it into lace, in metres, w = drift "
	  "speed in m/s. Foam sits on the crests of the steeper waves, not at the "
	  "shore — there is no scene depth to find a shoreline yet.",
	  "", "materials#water" },
	{ "Material/Caustics", "",
	  "Focused light that brightens the water body, as a soft moving pattern. "
	  "x = strength (0 = off), y = pattern size in metres, z = speed, "
	  "w = camera distance in metres at which the pattern has faded out, so it "
	  "does not shimmer into moiré far away. It fades with the water's own "
	  "transmittance, so it shows in clear, shallow water (low Turbidity) and "
	  "not in deep or murky water.",
	  "", "materials#water" },
	{ "Material/Variation", "",
	  "Breaks the repeat of the waves, the way texture bombing hides a tiling "
	  "texture. A sum of waves is periodic, so on a big surface the same bright "
	  "patch and the same foam dot come back row after row. The water is cut "
	  "into hexes and each wave train runs once per hex with its own direction "
	  "and phase; the hexes blend. x = hex size in wavelengths (3.5 = a few "
	  "waves per hex), y = phase offset between hexes, 0..1 of a wavelength, "
	  "z = direction offset between hexes in degrees (plus or minus), "
	  "w = seam sharpness (1 = broad blends, 8 = sharp). y = 0 and z = 0 "
	  "switch it off.",
	  "", "materials#water" },

	// ── Light ────────────────────────────────────────────────────────────────
	{ "Light/Type", "",
	  "Directional lights the whole scene from a direction, like the sun. Point "
	  "shines in every direction from where it stands; Spot shines in a cone.",
	  "", "rendering#lighting" },
	{ "Light/Color", "", "The light's colour. Warm for lamps and fire, cool for sky bounce.",
	  "", "rendering#lighting" },
	{ "Light/Intensity", "",
	  "How bright the light is. Values above a few hundred are normal for a small "
	  "point light that has to carry a whole room.",
	  "", "rendering#lighting" },
	{ "Light/Range", "",
	  "How far a point or spot light reaches, in metres. Beyond it the light "
	  "contributes nothing — keep it tight, it is also what makes lights cheap.",
	  "", "rendering#lighting" },
	{ "Light/Spot Angle", "",
	  "The width of a spot light's cone in degrees, edge to edge.",
	  "", "rendering#lighting" },
	{ "Light/Cull Distance", "",
	  "Switch this light off entirely once the camera is further away than this, "
	  "in metres. 0 keeps it on always.",
	  "", "rendering#performance" },
	{ "Light/Casts Shadow", "",
	  "Whether this light casts shadows. Each shadow-casting point or spot light "
	  "costs an extra render of the scene, so spend them where they show.",
	  "", "rendering#shadows" },
	{ "Light/Visible", "",
	  "Off switches the light off without deleting it — the way a zone hides what "
	  "is not loaded.",
	  "", "rendering#lighting" },

	// ── Rigid Body / Collider / Character ────────────────────────────────────
	{ "Rigid Body/Body Type", "",
	  "Static never moves (walls, ground). Dynamic is pushed around by forces and "
	  "gravity. Kinematic moves only where you put it, and shoves dynamic bodies "
	  "aside as it goes.",
	  "", "systems#physics" },
	{ "Rigid Body/Mass", "",
	  "How heavy the body is, in kilograms. Only Dynamic bodies use it — for the "
	  "other two the solver treats the body as immovable.",
	  "", "systems#physics" },
	{ "Rigid Body/Friction", "",
	  "How much the surface resists sliding: 0 is ice, 1 is rubber. The value used "
	  "for a contact is combined from both bodies.",
	  "", "systems#physics" },
	{ "Rigid Body/Restitution", "",
	  "Bounciness. 0 lands and stays, 1 bounces back to the height it fell from.",
	  "", "systems#physics" },
	{ "Rigid Body/2D Physics", "",
	  "Solve this body in the 2D solver — motion stays in the XY plane. For "
	  "sprite games; pair it with a Transform 2D.",
	  "", "systems#physics" },
	{ "Rigid Body/Affected By Water", "",
	  "Whether lakes, ponds and rivers act on this body: they lift it, slow it, "
	  "carry it along with the current and ring where it falls in. Switch it off "
	  "for what should ignore the water: bullets, debris, a body that has to fall "
	  "through to the bed. Read at every physics step, so it also works while the "
	  "game plays.",
	  "", "systems#water-physics" },
	{ "Rigid Body/Density", "",
	  "The density the buoyancy uses, in kilograms per cubic metre. A body floats "
	  "when it is below the water's (1000 for fresh water) and sinks when it is "
	  "above; a floating body rides with that share of its volume under water, so "
	  "500 sits half out and 920 (ice) hardly shows. 0 takes it from the Mass and "
	  "the size of the Collider. Set it when the Mass is chosen for how the body "
	  "hits things and not for how it swims: the Mass decides collisions, this "
	  "decides buoyancy. Wood 500, ice 920, stone 2600, iron 7800.",
	  "", "systems#water-physics" },
	// Two entries, one per component scope, because that is what the combo
	// resolves to: the Details panel sets the scope to the component it is
	// drawing, so a single shared key would answer under neither. They say
	// different things — a rigid body's channel is what everything else SEES,
	// a character's is what BLOCKS it.
	{ "Rigid Body/Collision Layer", "",
	  "Which of the project's sixteen collision channels this body sits in. The "
	  "matrix in Project Settings (Physics, Collision Layers) decides which pairs of "
	  "channels may touch, so this is how a bullet passes through a ragdoll or a "
	  "pickup volume only sees the player. A layer keeps its number, so renaming "
	  "one relabels it and moves nothing.",
	  "", "systems#physics" },
	{ "Character Controller/Collision Layer", "",
	  "Which collision channel the character walks in — it decides what BLOCKS "
	  "the character, through the same matrix in Project Settings (Physics, Collision "
	  "Layers). Separate from the Rigid Body row because a character need not "
	  "have a rigid body at all.",
	  "", "systems#physics" },
	{ "Collider/Shape", "",
	  "Box, Sphere or Capsule for a shape from the numbers below; Mesh or Convex "
	  "Hull to take the geometry from the entity itself. A capsule stands along Y "
	  "and is what a character usually wants; the sides let it slide past corners "
	  "instead of catching. Mesh is static-only, so a moving body wants Convex "
	  "Hull.",
	  "", "systems#physics" },
	{ "Collider/Half Extents", "",
	  "Half the box's size on each axis — so 0.5 is a one-metre cube.",
	  "", "systems#physics" },
	{ "Collider/Radius", "", "Radius of the sphere, or of the capsule's cylinder and caps.",
	  "", "systems#physics" },
	{ "Collider/Total Height", "",
	  "The capsule's full height including both rounded ends, so it cannot be "
	  "shorter than twice the radius.",
	  "", "systems#physics" },
	{ "Collider/Is Trigger", "",
	  "A trigger reports overlaps but stops nothing — doorways, pickup volumes, "
	  "kill zones. Things pass straight through it.",
	  "", "systems#physics" },
	{ "Collider/Surface", "",
	  "What this surface is made of, in your own words: Metal, Grass, Wood. Every "
	  "ray, sweep and the ground under a character report it, so footsteps, sparks "
	  "and dust can choose their sound and look. Empty means no answer. It changes "
	  "nothing in the simulation.",
	  "", "systems#physics" },
	// ── Joint ────────────────────────────────────────────────────────────────
	// Which rows are visible depends on Type, so several of these describe a
	// control the author only ever sees for one or two of the five kinds. They
	// say which, because a tooltip read on a hinge should not be about a rope.
	{ "Joint/Type", "",
	  "Fixed welds the two bodies in the pose they are in. Point is a ball socket "
	  "— the link of a chain. Hinge turns on one axis, with limits and a motor: a "
	  "door, a lid, a wheel. Slider travels along one axis, also with limits and a "
	  "motor: a drawer, a lift. Distance keeps two points a given range apart: a "
	  "rope, a grapple, a spring mount.",
	  "", "systems#physics" },
	{ "Joint/Target", "",
	  "The other entity this one is jointed to. BOTH ends need a Rigid Body — a "
	  "Character Controller is not one — and they cannot both be Static, or "
	  "nothing could ever move. The joint lives on THIS entity: deleting the "
	  "other end takes it with it.",
	  "", "systems#physics" },
	{ "Joint/Anchor A", "",
	  "Where the joint attaches, in THIS entity's own space, so it travels with a "
	  "prefab wherever it is dropped. For Point and Hinge it is the ONE shared "
	  "pivot both bodies hang from; for Distance it is this end of the rope.",
	  "", "systems#physics" },
	{ "Joint/Anchor B", "",
	  "The far end of a Distance joint, in the OTHER entity's own space. Distance "
	  "is the only type that reads it — giving a Point or a Hinge two separate "
	  "points would tell the solver to make them one and snap the bodies together.",
	  "", "systems#physics" },
	{ "Joint/Axis", "",
	  "A direction in this entity's own space: what a Hinge turns about, and what "
	  "a Slider travels along. Length does not matter, it is normalised — but it "
	  "cannot be zero, or there is no direction and no joint is built.",
	  "", "systems#physics" },
	{ "Joint/Min Limit", "",
	  "How far the joint may travel one way: DEGREES for a hinge, metres for a "
	  "slider and for a rope's shortest length. Min at or above Max means no "
	  "limit at all, which is the default.",
	  "", "systems#physics" },
	{ "Joint/Max Limit", "",
	  "The other end of the same range. A hinge and a slider measure it from the "
	  "pose the two bodies were authored in, so a door starts closed at 0 — which "
	  "is also why a range that does not contain 0 is widened until it does.",
	  "", "systems#physics" },
	{ "Joint/Motor Target Speed", "",
	  "How fast the motor drives the joint: radians per second for a hinge, "
	  "metres per second for a slider. Radians because it is a rate rather than a "
	  "pose, the same rule the limits above do not follow. A full turn a second "
	  "is 6.28.",
	  "", "systems#physics" },
	{ "Joint/Motor Max Force", "",
	  "How hard the motor may push, and the SWITCH that turns it on: at 0 there "
	  "is no motor. Newton-metres for a hinge, newtons for a slider. A target "
	  "speed of 0 with force behind it is a brake that holds the joint still.",
	  "", "systems#physics" },
	{ "Joint/Break Force", "",
	  "How much force the joint carries before it lets go, in newtons; 0 never "
	  "breaks. When it breaks it is gone for good — this component goes with it, "
	  "so the door does not come back on its hinges the next time the scene "
	  "loads. Game code hears about it once, through Poll Joint Broken.",
	  "", "systems#physics" },
	{ "Joint/Collide Connected", "",
	  "Whether the two jointed bodies may touch each other. Off by default, which "
	  "is what a chain needs: consecutive links overlap by construction and would "
	  "otherwise fight the joint holding them. On for a door that must not swing "
	  "through its own frame.",
	  "", "systems#physics" },
	{ "Character Controller/Slope Limit (deg)", "",
	  "The steepest ground the character can still walk up. Anything steeper is "
	  "slid off rather than climbed.",
	  "", "systems#physics" },
	{ "Character Controller/Step Height (m)", "",
	  "How tall a step the character walks over without jumping. Too small and it "
	  "catches on kerbs; too large and it climbs walls.",
	  "", "systems#physics" },
	{ "Character Controller/Skin Width (m)", "",
	  "A thin padding kept between the character and the world, so it never ends "
	  "up exactly touching geometry and jittering against it.",
	  "", "systems#physics" },
	{ "Character Controller/Mass (kg)", "",
	  "How heavy the character is when it pushes dynamic bodies around.",
	  "", "systems#physics" },
	{ "Character Controller/Gravity (m/s²)", "",
	  "Downward acceleration for this character alone. Lower it for a floaty jump, "
	  "raise it for a heavy one.",
	  "", "systems#physics" },
	{ "Character Controller/Jump Speed (m/s)", "",
	  "How fast the character is thrown upward by a jump. It is a speed, not a "
	  "height: how high that carries depends on Gravity above, so raising one "
	  "means revisiting the other. Jump uses this; Jump With ignores it and takes "
	  "the speed it is given.",
	  "", "systems#physics" },
	{ "Character Controller/Velocity", "",
	  "The character's current speed, written by the physics step every tick. "
	  "Shown read-only, because a value typed here would be overwritten before it "
	  "could do anything — gameplay code is what sets it.",
	  "", "systems#physics" },
	{ "Character Controller/Air Time (s)", "",
	  "How long the character has been off the ground, written by the physics "
	  "step. It doubles as the grace a late jump spends: a jump asked for within "
	  "the first tenth of a second after walking off a ledge is still granted, so "
	  "a player who presses a frame too late gets the jump they meant. Landing "
	  "puts it back to zero.",
	  "", "systems#physics" },
	{ "Character Controller/Is Grounded", "",
	  "Whether the controller is standing on something right now. Read-only "
	  "state, shown so a jump that never fires can be diagnosed: Jump refuses "
	  "once this has been off for longer than the brief grace after leaving the "
	  "ground, and Air Time below is that clock.",
	  "", "systems#physics" },

	// ── Movement / Camera / Camera Rig ───────────────────────────────────────
	{ "Movement/Max Speed", "",
	  "Top speed in metres per second at full input.",
	  "", "systems#animation" },
	{ "Movement/Turn Rate", "",
	  "How fast the character turns to face where it is going, in degrees per "
	  "second. Only used with Orient To Movement.",
	  "", "systems#animation" },
	{ "Movement/Move Direction Is", "",
	  "Which way is forward when something calls Move. World takes the direction "
	  "as given, which is what a fixed or top-down camera wants. Camera turns it "
	  "by the main camera rig's yaw first, so pushing forward walks where the "
	  "player is looking — that is what a third- or first-person game means by "
	  "the controls working, and a player character ships set to it. Not the same "
	  "as Orient To Movement below: this decides where you GO, that one decides "
	  "which way you FACE while going there, and they are usually both on.",
	  "", "rendering#cameras" },
	{ "Movement/Orient To Movement", "",
	  "Turn the character to face the direction it walks. Switch it off when "
	  "something else owns the facing — a camera rig with coupled rotation. It "
	  "does NOT change which way forward is; Move Direction Is does that.",
	  "", "rendering#cameras" },
	// ── Replication ──────────────────────────────────────────────────────────
	{ "Replication/Replicates", "",
	  "The one switch that shares this entity. On, it is registered when a "
	  "session starts and its position and rotation ride the snapshot every "
	  "tick. The variables it marks Replicated and the functions it marks Run "
	  "On travel on this same switch and no other. Off, the entity is purely "
	  "local: it still exists on every machine that loaded the scene, but "
	  "nothing about it is sent, and what it does there is its own business.\n\n"
	  "Switching it off KEEPS the settings below — the radius and the speed "
	  "limits come back with a second click. Remove Component in the header's "
	  "right-click menu is how you get rid of them.",
	  "", "collaboration#gameplay" },
	{ "Replication/Relevance Radius", "",
	  "How far away, in metres, a player can be and still receive updates for "
	  "this entity. Further than this and it is simply not sent — the single "
	  "biggest bandwidth saving in a large world, and the reason a distant "
	  "player cannot see what happens over here.",
	  "", "collaboration#gameplay" },
	{ "Replication/Replicate Transform", "",
	  "Send position and rotation every tick. Switch it off for things that "
	  "never move — level geometry, static props — so they stop taking a slot "
	  "in every snapshot once their starting state is known.",
	  "", "collaboration#gameplay" },
	{ "Replication/Max Speed", "",
	  "The fastest the host will believe this entity moves horizontally, in "
	  "metres per second; a client claiming more is reported as a possible "
	  "speed hack. 0 uses the Movement component's Max Speed if there is one, "
	  "and checks nothing if there is not. Set it explicitly for an entity "
	  "that dashes or teleports on purpose.",
	  "", "collaboration#gameplay" },
	{ "Replication/Max Vertical Speed", "",
	  "The same limit for up and down, in metres per second — how fast a jump "
	  "or fall may legitimately be. 0 means the vertical axis is not checked; "
	  "there is no Movement field to derive it from, so a game that wants it "
	  "says so here.",
	  "", "collaboration#gameplay" },
	{ "Camera/FOV", "",
	  "Vertical field of view in degrees. 60 is a normal game view; higher feels "
	  "faster and shows more, and distorts the edges.",
	  "", "rendering#cameras" },
	{ "Camera/Near Plane", "",
	  "Nothing closer than this is drawn. Keep it as large as the game allows — a "
	  "tiny near plane is what causes flickering surfaces in the distance.",
	  "", "rendering#cameras" },
	{ "Camera/Far Plane", "",
	  "How far the camera sees, in metres. Everything beyond is clipped away.",
	  "", "rendering#cameras" },
	{ "Camera/Main Camera", "",
	  "Makes this the camera the game renders through. Only one per scene can be "
	  "the main one; setting it here clears the others.",
	  "", "rendering#cameras" },
	{ "Camera/Orthographic", "",
	  "Drops perspective: parallel lines stay parallel and distance no longer "
	  "shrinks things. For 2D games and technical views.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Mode", "",
	  "First person puts the camera at the pivot; third person swings it back "
	  "along a boom. Same calculation, different arm length.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Target", "",
	  "The entity to follow. Left empty it follows whichever character the player "
	  "possesses, which is what a normal project wants.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Pivot Offset", "",
	  "Eye or shoulder height above the target's origin, in world axes. This is "
	  "the point the camera looks from and orbits around.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Arm Offset", "",
	  "Third person: how far the boom sits off to the side, in camera space. A "
	  "small X is the over-the-shoulder look.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Arm Length", "",
	  "How far behind the target the camera sits. 0 is first person.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Camera Radius", "",
	  "The boom sweeps a sphere this big and stops at the first solid thing, so "
	  "the camera does not end up inside a wall.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Target Rotation", "",
	  "Free lets the character face where it walks while the camera looks "
	  "elsewhere. Follow turns the character with the camera, which is what makes "
	  "strafing and walking backwards work. Follow Smoothed does the same but "
	  "swings the body after the camera instead of snapping it around.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Turn Rate", "",
	  "Follow Smoothed only: how fast the character turns towards the camera, in "
	  "degrees per second. Low values let the body trail the view visibly; high "
	  "ones are indistinguishable from plain Follow.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Sensitivity", "",
	  "Mouse look, in degrees per pixel of motion.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Stick Sensitivity", "",
	  "Gamepad look, in degrees per second at full stick deflection — a rate, "
	  "unlike the mouse, which is per pixel moved. 180 is half a turn per second.",
	  "", "systems#input" },
	{ "Camera Rig/Invert Stick Y", "",
	  "Pushing the stick down looks up. The preference half of all players have.",
	  "", "systems#input" },
	{ "Camera Rig/Yaw", "",
	  "Which way the rig is looking, in degrees. Saved with the scene, so a "
	  "reloaded level starts facing where you left it.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Pitch", "", "How far up or down the rig is looking, in degrees.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Roll", "",
	  "Tilts the view about its line of sight, in degrees; positive tips the "
	  "camera's top to the left. For leaning into turns a script changes it while "
	  "the game runs. Look input and the character's rotation do not notice it.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Pitch Min", "",
	  "How far down the camera may look before it stops.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Pitch Max", "",
	  "How far up the camera may look before it stops. Keeping it under 90 avoids "
	  "the moment the view flips over.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Hide Target Mesh", "",
	  "Hide the followed character while this rig is active — what first person "
	  "needs, so the camera is not inside a head.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Collide With World", "",
	  "Pull the camera in when something solid is between it and the target, "
	  "instead of letting the wall fill the screen.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Camera Lag", "",
	  "Let the camera trail the character instead of being welded to it, which "
	  "is what gives movement weight. Off by default: switching it on shifts "
	  "every shot in the scene by a fraction of a second, and that is a choice, "
	  "not a fix. Only the knobs are saved — where the camera happens to be "
	  "trailing at the moment is play state.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Position Catch-Up", "",
	  "How briskly the camera catches up to the character, in units per second. "
	  "High is tight and barely visible, low is a long lazy drift. The same at "
	  "any frame rate.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Rotation Catch-Up", "",
	  "Third person: how briskly the boom swings round behind the character "
	  "after you turn. The view itself turns instantly either way — only the arm "
	  "trails, which is what lets the character slide out of the middle of the "
	  "picture during a fast turn.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Max Trail", "",
	  "The furthest the camera may fall behind, in metres. A character faster "
	  "than the catch-up speed would otherwise leave it arbitrarily far back.",
	  "", "rendering#cameras" },
	{ "Camera Rig/Snap Distance", "",
	  "A jump bigger than this is set, not smoothed. Teleports, respawns and "
	  "cuts, where easing in would send the camera sailing across the level.",
	  "", "rendering#cameras" },

	// ── Script ───────────────────────────────────────────────────────────────
	{ "Script/Class", "",
	  "Which HorizonCode class this entity runs, picked from the project's "
	  "classes. The class's own variables then appear underneath, so an entity "
	  "can be set up differently from every other instance of the same class.",
	  "", "horizoncode#hosts" },
	{ "Script/Script Name", "",
	  "The Lua or Python file this entity runs. Its exposed properties appear "
	  "below, and each entity can override them.",
	  "", "scripting#attach" },

	// ── Terrain ──────────────────────────────────────────────────────────────
	{ "Terrain/Width (X)", "", "How wide the landscape is, in metres.",
	  "", "scenes#terrain" },
	{ "Terrain/Depth (Z)", "", "How deep the landscape is, in metres.",
	  "", "scenes#terrain" },
	{ "Terrain/Resolution", "",
	  "Vertices per side. Detail and cost both scale with the square of this, so "
	  "raise it only where the ground is actually seen up close.",
	  "", "scenes#terrain" },
	{ "Terrain/Height Scale", "",
	  "How tall the generated hills are, in metres from lowest to highest.",
	  "", "scenes#terrain" },
	{ "Terrain/Texture Tiling", "",
	  "How many times the material repeats across the whole landscape. At 1 one "
	  "texture is stretched over every metre of it.",
	  "", "scenes#terrain" },
	{ "Terrain/LOD Distance", "",
	  "How far from the camera full detail is kept: 2 keeps it twice as far as the "
	  "default. Near ground is always full resolution.",
	  "", "rendering#performance" },
	{ "Terrain/Tessellation", "",
	  "Gives the ground near the camera 2 or 4 times more triangles than the "
	  "landscape's own grid: smooth between the height samples instead of "
	  "creased, plus the displacement map's detail. Built only for the nearest "
	  "chunks. Off costs nothing.",
	  "", "scenes#terrain" },
	{ "Terrain/Tess Distance", "",
	  "How close a chunk's centre has to be to the camera, in metres, before it "
	  "switches to the tessellated mesh.",
	  "", "scenes#terrain" },
	{ "Terrain/Displacement", "",
	  "A tileable greyscale texture whose detail is added to the tessellated "
	  "ground: white raises, black lowers, mid-grey leaves it. Without one the "
	  "tessellation only smooths.",
	  "", "scenes#terrain" },
	{ "Terrain/Disp. Strength", "",
	  "Height between the displacement map's black and white, in metres. Keep it "
	  "small: collision and foliage follow the landscape, not this detail.",
	  "", "scenes#terrain" },
	{ "Terrain/Disp. Tiling", "",
	  "How many times the displacement map repeats across the whole landscape. "
	  "0 follows Texture Tiling, so it lines up with the material.",
	  "", "scenes#terrain" },
	{ "Terrain/Clip To Ground", "",
	  "Water stops where the ground comes up through it: a lake over a slope ends "
	  "at the bank instead of floating over the hill. Brushed water and lakes "
	  "alike. Off draws every water body as the flat shape it was painted or "
	  "drawn in, at its own height. The painted shape is never changed, so "
	  "switching back restores the bank.",
	  "", "scenes#terrain" },
	{ "Terrain/Shore Overshoot", "",
	  "How far above the water the ground may stand and still be covered by it, "
	  "in metres. A little keeps the water's rim tucked under the bank instead of "
	  "a hair short of it. On a gentle bank it pushes the rim further than on a "
	  "steep one. 0 ends it exactly where the surface meets the ground.",
	  "", "scenes#terrain" },
	{ "Terrain/Water Material", "",
	  "The material every lake, pond and stream of this landscape is drawn with — the "
	  "engine's Water unless you drop another one here. Its Static Switches Flow, Stream "
	  "and Tessellation are turned on where the water runs or tessellates; a material "
	  "without them draws the same everywhere. It reads the sheet (shore, depth, slope) "
	  "through the Water Surface node.",
	  "", "scenes#terrain" },
	{ "Terrain/Fall Curtain", "",
	  "The particle system that falls from the lip wherever a stream of this landscape "
	  "drops over a steep edge — the engine's water curtain unless you drop another one "
	  "here. It is placed and tuned per fall (how wide the edge, how high the drop, which "
	  "way the water leaves), the look is the asset's. Its graph's +X is the way the water "
	  "leaves, +Z runs along the edge. Empty: no curtain.",
	  "", "scenes#terrain" },
	{ "Terrain/Fall Drops", "",
	  "The particle system thrown up where fast water lands in calm water, at the foot of "
	  "a fall — the engine's drops by default, stronger for a higher fall. Its graph's +X "
	  "is the way the water arrives. Empty: none.",
	  "", "scenes#terrain" },
	{ "Terrain/Fall Mist", "",
	  "The particle system that hangs over the foot of a fall — the engine's mist by "
	  "default, thicker for a higher fall. Empty: none.",
	  "", "scenes#terrain" },
	{ "Terrain/Seed", "",
	  "Which random landscape is generated. 0 is flat ground; any other number is "
	  "a different set of hills, reproduced exactly on every load.",
	  "", "scenes#terrain" },
	{ "Terrain/Octaves", "",
	  "How many layers of noise are stacked. More layers add finer detail on top "
	  "of the big shapes, and cost more to generate.",
	  "", "scenes#terrain" },
	{ "Terrain/Frequency", "",
	  "How close together the hills are. Higher packs more of them into the same "
	  "ground.",
	  "", "scenes#terrain" },
	{ "Terrain/Lacunarity", "",
	  "How much finer each noise layer is than the one below. 2 is the usual "
	  "doubling.",
	  "", "scenes#terrain" },
	{ "Terrain/Gain", "",
	  "How much each finer layer contributes. Under 0.5 gives smooth hills, above "
	  "it rough, noisy ground.",
	  "", "scenes#terrain" },

	// ── Foliage ──────────────────────────────────────────────────────────────
	{ "Foliage/Mesh", "Foliage Mesh",
	  "The static mesh scattered across the landscape — a grass tuft, a bush, a "
	  "rock. Without one the layer scatters nothing; drop a mesh from the "
	  "Content Browser or click to pick one.",
	  "", "scenes#foliage" },
	{ "Foliage/Material", "Foliage Material",
	  "A material for every instance, overriding what the mesh brings along. "
	  "Leave it empty to use the mesh's own.",
	  "", "scenes#foliage" },
	{ "Foliage/Density", "",
	  "Instances per square metre. Small changes matter — this multiplies across "
	  "the whole landscape. A painted mask thins it per spot; this is the "
	  "ceiling the mask works down from.",
	  "", "scenes#foliage" },
	{ "Foliage/Reset Mask", "",
	  "Throws the painted density mask away, so the layer scatters evenly over "
	  "the whole landscape again — erased areas grow back. One undo step, but "
	  "the entire mask, not the last stroke.",
	  "", "scenes#foliage" },
	{ "Foliage/Draw Distance", "",
	  "Beyond this distance instances are not drawn at all, in metres.",
	  "", "scenes#foliage" },
	{ "Foliage/Min Scale", "", "Smallest random size an instance can be scattered at.",
	  "", "scenes#foliage" },
	{ "Foliage/Max Scale", "",
	  "Largest random size. Keeping a gap to Min Scale is what stops a field of "
	  "identical clones.",
	  "", "scenes#foliage" },
	{ "Foliage/Seed", "",
	  "Which scatter pattern is generated. The same seed always produces the same "
	  "layout, so nothing is saved per instance.",
	  "", "scenes#foliage" },
	{ "Foliage/Layer", "Foliage Layer",
	  "One kind of plant on this landscape — grass, a bush, a tree — with its own "
	  "mesh, density, seed and painted mask. Click a layer to edit it below; the "
	  "Landscape panel's Foliage brush paints the same layer. The number is how "
	  "many instances it scattered.",
	  "", "scenes#foliage" },
	{ "Foliage/Layer Visible", "Show Layer",
	  "Draws this layer or hides it. The scatter is kept, so turning it back on "
	  "is instant; nothing about where it grows changes.",
	  "", "scenes#foliage" },
	{ "Foliage/Add Layer", "",
	  "Adds an empty layer for another kind of plant and selects it. Give it a "
	  "mesh to make it grow; it gets a seed of its own, so it does not grow in "
	  "the same spots as the others.",
	  "", "scenes#foliage" },
	{ "Foliage/Remove Layer", "",
	  "Removes the selected layer, its painted mask included (one undo step). "
	  "The last layer cannot be removed — remove the component instead.",
	  "", "scenes#foliage" },
	{ "Foliage/Name", "Layer Name",
	  "What the layer is called in this list and in the Landscape panel. Empty "
	  "shows it as \"Layer N\".",
	  "", "scenes#foliage" },
	{ "Foliage/Casts Shadow", "",
	  "Whether the layer casts shadows. Off saves a lot for short grass, whose "
	  "shadow nobody sees.",
	  "", "scenes#foliage" },
	{ "Foliage/Ambient Occlusion", "",
	  "Whether the layer darkens the ground around it through screen-space "
	  "ambient occlusion. Off for thin grass that would only add noise.",
	  "", "scenes#foliage" },
	{ "Foliage/Shadow Distance", "",
	  "Beyond this distance the layer stops casting shadows, in metres. 0 casts "
	  "as far as it is drawn (Draw Distance).",
	  "", "scenes#foliage" },
	{ "Foliage/Mesh Preset", "",
	  "One of the engine's own layer meshes: a grass tuft, a pebble, three boulder "
	  "shapes, a drift of snow. Each comes with detail levels and with settings that "
	  "suit its size. Pick one, then press Apply Preset.",
	  "", "scenes#foliage" },
	{ "Foliage/Apply Preset", "",
	  "Fills this layer from the chosen preset: the mesh and its detail levels, "
	  "density, scale, shadow flags and the placement rules (rocks on the steep, "
	  "snow above the snow line, tufts and pebbles on the flat). It overwrites "
	  "those fields, one undo step brings them back; the seed and any painted "
	  "mask stay. Use one layer per kind, a second boulder shape is a second layer.",
	  "", "scenes#foliage" },
	{ "Foliage/Placement", "",
	  "Where the layer may grow, judged on the ground itself: how steep it is, how "
	  "high it lies and how much of a paint layer is there. A rule only removes "
	  "spots, the plants that stay keep their place and size, and the layer scatters "
	  "again when you let go of a field. The defaults are no rule at all. Use it to "
	  "put pebbles on dirt, rocks on the steep and tufts of grass on the flat, "
	  "where the landscape material shows that surface.",
	  "", "scenes#foliage" },
	{ "Foliage/Slope Min", "",
	  "Smallest steepness of the ground the layer grows on. Steepness is 1 minus "
	  "the up-component of the ground normal, as the landscape material measures "
	  "it: 0 is flat, about 0.29 a 45 degree hillside, 1 a wall. Raise it to keep "
	  "the layer off flat ground (rocks on a slope).",
	  "", "scenes#foliage" },
	{ "Foliage/Slope Max", "",
	  "Largest steepness of the ground the layer grows on (see Slope Min). Lower "
	  "it to keep the layer off cliffs: tufts of grass on the flat and gentle "
	  "only. 1 means no upper limit.",
	  "", "scenes#foliage" },
	{ "Foliage/Height Min", "",
	  "Lowest ground height the layer grows on, in metres of world height (the "
	  "landscape's own height included). \"no limit\" is the default.",
	  "", "scenes#foliage" },
	{ "Foliage/Height Max", "",
	  "Highest ground height the layer grows on, in metres of world height. Set it "
	  "to keep grass off the mountain tops, or Height Min for snow chunks that "
	  "belong to the peaks. \"no limit\" is the default.",
	  "", "scenes#foliage" },
	{ "Foliage/Paint Layer", "",
	  "Ties the layer to one of the landscape's paint layers (the ones the Layers "
	  "brush paints): the layer grows with the probability the paint gives at each "
	  "spot, fully where that layer is painted solid and thinning out toward its "
	  "edge. Off ignores the paint. Layers are numbered from 0, as the material "
	  "names them (with the Auto Landscape material: 1 Grass, 2 Dirt, 3 Rock, "
	  "4 Snow). A landscape nobody painted counts as Layer 0 everywhere. "
	  "Painting re-scatters the layers that use this.",
	  "", "scenes#foliage" },
	{ "Foliage/Detail Levels", "",
	  "What the layer turns into farther away: a simpler mesh, fewer plants, a "
	  "cross card at the far end. The mesh above is drawn near the camera; each "
	  "level takes over from its distance. Each plant picks its level by its own "
	  "distance, so a whole patch never changes at once.",
	  "", "scenes#foliage" },
	{ "Foliage/Add Level", "Add Detail Level",
	  "Adds a farther detail level, halfway between the last one and the Draw "
	  "Distance. Without a mesh of its own it draws the layer's mesh, so it can "
	  "simply thin the layer out.",
	  "", "scenes#foliage" },
	{ "Foliage/Remove Level", "Remove Detail Level",
	  "Removes this detail level; the level before it is then drawn out to the "
	  "next one, or to the Draw Distance.",
	  "", "scenes#foliage" },
	{ "Foliage/Cross Card", "",
	  "Uses the engine's cross card for this level: two crossed upright quads that "
	  "show a picture of the plant. Give the level a material with that picture "
	  "(alpha cut out) — it costs four quads per plant instead of the whole mesh.",
	  "", "scenes#foliage" },
	{ "Foliage/Level Mesh", "Detail Level Mesh",
	  "The mesh this level draws. Empty draws the layer's own mesh, which makes "
	  "the level only thin the layer out (Level Density).",
	  "", "scenes#foliage" },
	{ "Foliage/Level Material", "Detail Level Material",
	  "The material for this level's mesh. Empty takes the LAYER's material (not "
	  "the mesh's own), which is what a simpler mesh of the same plant wants.",
	  "", "scenes#foliage" },
	{ "Foliage/Level Distance", "",
	  "Where this level starts, in metres from the camera along the ground. A "
	  "level that starts beyond the Draw Distance is never drawn.",
	  "", "scenes#foliage" },
	{ "Foliage/Level Density", "",
	  "Share of the layer's plants this level still draws: 1 all, 0.25 every "
	  "fourth, 0 none. The plants kept are spread evenly over the landscape.",
	  "", "scenes#foliage" },
	{ "Foliage/Level Hysteresis", "",
	  "How far past a level boundary a plant keeps the level it had, in metres, "
	  "so a camera that hovers on a boundary does not make plants flicker "
	  "between two levels. The Draw Distance edge is not affected.",
	  "", "scenes#foliage" },
	{ "Foliage/Generate LODs", "",
	  "Makes simpler versions of the layer's mesh, kept inside the mesh's own "
	  "asset, and replaces this layer's detail levels with them. Each "
	  "level starts at the distance where its error shrinks to the pixel error "
	  "you choose, and the far ones draw fewer plants. The layer's Draw Distance "
	  "is kept; a level that would start beyond it is left out. Undo takes the "
	  "layer's levels back; the mesh keeps its new versions.",
	  "", "scenes#foliage" },

	{ "Foliage/Bake Impostor", "",
	  "Bakes a picture of the layer's plant, seen from two sides, and makes it the "
	  "layer's farthest detail level: a cross card (two crossed quads, sized to the "
	  "plant) with a cut-out material over the picture. Writes Name_Impostor, "
	  "Name_ImpostorMat and Name_ImpostorCard next to the mesh; baking again "
	  "replaces them in place. The size is the one in Generate LODs. Undo takes "
	  "the level back; the files stay on disk.",
	  "", "scenes#foliage" },

	// ── Generate LODs (dialog) ───────────────────────────────────────────────
	{ "Generate LODs/Levels", "",
	  "How many simpler copies to make after the original: 3 gives the original "
	  "plus three, each with fewer triangles.",
	  "", "rendering#performance" },
	{ "Generate LODs/Reduction Per Level", "",
	  "The share of the previous level's triangles each level keeps: 50 % halves "
	  "the count every step. The last level ignores this and lands on Lowest Level.",
	  "", "rendering#performance" },
	{ "Generate LODs/Lowest Level", "",
	  "The share of the original's triangles the last level keeps, in percent.",
	  "", "rendering#performance" },
	{ "Generate LODs/Pixel Error", "",
	  "How wrong a level may look, in pixels on a 1080 p screen at 60 degrees, "
	  "where it takes over. Each level's distance is worked out from the error "
	  "its simplification introduced, so a higher value switches earlier.",
	  "", "rendering#performance" },
	{ "Generate LODs/Foliage Mode", "",
	  "For leaf cards and other thin geometry: whole pieces may disappear, and if "
	  "the material's texture has an alpha channel a level has to keep most of "
	  "the original's visible leaf area. Leave off for solid meshes such as rocks.",
	  "", "rendering#performance" },
	{ "Generate LODs/End on Cross Card", "",
	  "Adds the engine's cross card as the last detail level. Without Bake "
	  "Impostor it draws the layer's material, so it only looks right for "
	  "materials whose texture already shows one plant.",
	  "", "scenes#foliage" },
	{ "Generate LODs/Bake Impostor", "",
	  "Also bakes a picture of the plant, seen from two sides, and puts it on the "
	  "last level's cross card (the card is sized to the plant). Implies End on "
	  "Cross Card. The files are Name_Impostor, Name_ImpostorMat and "
	  "Name_ImpostorCard next to the mesh.",
	  "", "scenes#foliage" },
	{ "Generate LODs/Impostor Size", "",
	  "Texels along one side of each view; the picture holds both views side by "
	  "side. 512 suits a plant that is a few pixels tall when the card takes over; "
	  "1024 for a tree that is still large.",
	  "", "scenes#foliage" },
	{ "Generate LODs/Generate", "",
	  "Writes the simplified meshes next to the original and applies them where "
	  "this dialog was opened from.",
	  "", "rendering#performance" },
	{ "Generate LODs/Cancel", "",
	  "Closes the dialog without making anything.",
	  "Esc", "rendering#performance" },

	// ── Navigation ───────────────────────────────────────────────────────────
	{ "Nav Mesh/Cell Size", "",
	  "How finely the bake samples the ground horizontally, in metres. Smaller "
	  "captures narrower ledges and takes longer to bake.",
	  "", "systems#navigation" },
	{ "Nav Mesh/Cell Height", "",
	  "The vertical resolution of the bake. Smaller separates floors that are "
	  "close above each other.",
	  "", "systems#navigation" },
	{ "Nav Mesh/Walk Height", "",
	  "How much headroom an agent needs. Anything lower is not walkable — set it "
	  "to your character's height.",
	  "", "systems#navigation" },
	{ "Nav Mesh/Walk Climb", "",
	  "The tallest step an agent walks up without a ramp.",
	  "", "systems#navigation" },
	{ "Nav Mesh/Walk Radius", "",
	  "How far the walkable surface is pulled back from walls — an agent's own "
	  "radius, so it does not clip corners.",
	  "", "systems#navigation" },
	{ "Nav Mesh/Max Slope", "",
	  "The steepest ground still counted as walkable, in degrees.",
	  "", "systems#navigation" },
	{ "Nav Mesh/Show NavMesh", "",
	  "Draw the baked walkable surface in the viewport. Editor only — it never "
	  "appears in the game.",
	  "", "systems#navigation" },
	{ "Nav Agent/Target", "",
	  "Where the agent walks to. Moving it drops the path it was on and searches a "
	  "new one from where the agent stands, so a pursuer can simply keep writing "
	  "the player's position here. Setting it does not start the walk on its own: "
	  "press Go below, or call Move To from a script.",
	  "", "systems#navigation" },
	{ "Nav Agent/Speed", "",
	  "How fast the agent follows its path, in metres per second. Scripts change "
	  "it with Set Speed — the same guard strolling a patrol and then charging.",
	  "", "systems#navigation" },
	{ "Nav Agent/Stop Dist", "",
	  "How close to the target counts as arrived. Too small and the agent circles "
	  "its destination forever.",
	  "", "systems#navigation" },
	{ "Nav Agent/Auto Start", "",
	  "Walk to the target as soon as the game starts, without a script saying so. "
	  "This is what an agent in a packaged game needs: the Go button below belongs "
	  "to the editor and does not exist there, so an agent that is never sent off "
	  "by a script and does not start itself simply stands still. It fires once "
	  "per play session, so stopping the agent afterwards does not restart it.",
	  "", "systems#navigation" },

	// ── Audio ────────────────────────────────────────────────────────────────
	{ "Audio Source/Asset ID", "", "The sound this source plays.", "", "systems#audio" },
	{ "Audio Source/Bus", "",
	  "Which mixer bus the sound goes through — music, sfx, voice — so a whole "
	  "group can be turned down at once. The Clip's Bus uses the bus the clip "
	  "itself was given in the Audio Editor, or the master bus when it has none. "
	  "A bus that was removed from the mixer is shown as missing and skipped the "
	  "same way.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Source/Volume", "", "Playback volume. 1 is the file as recorded.",
	  "", "systems#audio" },
	{ "Audio Source/Pitch", "",
	  "Playback speed and pitch together: 2 plays twice as fast an octave up.",
	  "", "systems#audio" },
	{ "Audio Source/Inner Range", "",
	  "Within this distance the sound plays at full volume; attenuation only "
	  "starts outside it.",
	  "", "systems#audio" },
	{ "Audio Source/Range", "",
	  "How far the sound carries, in metres. Beyond it nothing is heard.",
	  "", "systems#audio" },
	{ "Audio Source/Rolloff Factor", "",
	  "How quickly the sound fades with distance between the inner range and the "
	  "range. 1 is the plain curve; higher fades sooner, lower keeps it audible "
	  "further out.",
	  "", "systems#audio" },
	{ "Audio Source/Attenuation", "",
	  "The shape of the fade between the inner range and the range. Linear is a "
	  "straight line to silence at the range. Inverse is the physical one, fast "
	  "near the source with a long quiet tail. Exponential bends with the "
	  "rolloff factor. None keeps full volume everywhere and only pans.",
	  "", "systems#audio" },
	{ "Audio Source/Falloff", "",
	  "The curve the settings above produce: volume from the source outwards to "
	  "the range, drawn from the same formula the mixer plays with.",
	  "", "systems#audio" },
	{ "Audio Source/Spatial", "",
	  "Hear the sound from where the entity stands, quieter with distance. Off "
	  "plays it flat, everywhere at once — which is what music wants.",
	  "", "systems#audio" },
	{ "Audio Source/Loop", "", "Start over when the sound reaches its end.",
	  "", "systems#audio" },
	{ "Audio Source/Play on Start", "",
	  "Start playing as soon as the scene runs, with no script involved.",
	  "", "systems#audio" },
	{ "Audio Listener/Master Volume", "",
	  "The volume of everything the scene plays.", "", "systems#audio" },

	// ── Animation ────────────────────────────────────────────────────────────
	{ "Animator/Speed", "",
	  "Playback rate: 1 is the clip as authored, negative plays it backwards.",
	  "", "systems#animation" },
	{ "Animator/Time", "",
	  "Where the clip is now, in seconds. Drag it to scrub the pose.",
	  "", "systems#animation" },
	{ "Animator Blend/Blend", "",
	  "0 is entirely the first clip, 1 entirely the second. In between the two "
	  "poses are mixed — the walk-to-run dial.",
	  "", "systems#animation" },
	{ "Animator State Machine/Current", "",
	  "The state that is playing right now.", "", "systems#animation" },
	{ "Animator State Machine/Transitioning To", "",
	  "The state being blended into, while a transition is running.",
	  "", "systems#animation" },

	// ── Environment (Sky) ────────────────────────────────────────────────────
	{ "Environment/Time of Day", "",
	  "The clock the whole sky follows: 0 and 1 are midnight, 0.5 is noon, and "
	  "sunrise is 0.25 in summer (a season with less Daylight moves it later). "
	  "It moves the sun and the moon, and with them every shadow.",
	  "", "rendering#sky" },
	{ "Environment/Day-Night Cycle", "",
	  "Let time of day advance on its own while the scene runs.",
	  "", "rendering#sky" },
	{ "Environment/Day Length", "",
	  "How long a full day takes when the cycle runs, in seconds.",
	  "", "rendering#sky" },
	{ "Environment/Season", "",
	  "The time of year, one value that runs in a circle: 0 spring, 1 summer, 2 "
	  "autumn, 3 winter, and the part after the point blends toward the next "
	  "season. The sky follows the entries below, and materials that read the "
	  "season follow it too. Scripts set it or fade it over time.",
	  "", "rendering#sky" },
	{ "Environment/Sun Height", "",
	  "How high the sun stands at noon in this season, in degrees above the "
	  "horizon. Low winter suns give long shadows; below 20 the sky would look "
	  "like dusk all day, so it stops there.",
	  "", "rendering#sky" },
	{ "Environment/Daylight", "",
	  "The share of the day the sun is up in this season: 0.5 is sunrise at "
	  "06:00 and sunset at 18:00, less is a short winter day. Noon stays at 12:00.",
	  "", "rendering#sky" },
	{ "Environment/Light Color", "",
	  "Tints the sunlight in this season, multiplied into Sun Color. White "
	  "leaves the sun as it is.",
	  "", "rendering#sky" },
	{ "Environment/Sky Tint", "",
	  "Tints the sky in this season, and the fog with it, because the fog takes "
	  "its colour from the sky. White leaves both as they are.",
	  "", "rendering#sky" },
	{ "Environment/Cloud Offset", "",
	  "Added to the cloud Coverage in this season: +0.2 makes winter cloudier "
	  "than the same weather in summer, 0 changes nothing.",
	  "", "rendering#sky" },
	{ "Environment/Sun Color", "",
	  "Tint of the sunlight. The sky reddens the sun near the horizon on its own — "
	  "this is on top of that.",
	  "", "rendering#sky" },
	{ "Environment/Sun Brightness", "",
	  "How strong the sun is, and with it the whole daylit scene.",
	  "", "rendering#sky" },
	{ "Environment/Moon Color", "", "Tint of the moonlight at night.", "", "rendering#sky" },
	{ "Environment/Moon Brightness", "",
	  "How strong the moonlight is. This is the difference between a night you can "
	  "see in and a black screen.",
	  "", "rendering#sky" },
	{ "Environment/Phase", "",
	  "The moon's phase: 0 is new, 0.5 full. A full moon lights the ground; a new "
	  "one is only a dark disc against the stars.",
	  "", "rendering#sky" },
	{ "Environment/Auto Lunar Cycle", "",
	  "Advance the moon phase with the days instead of holding it where it is.",
	  "", "rendering#sky" },
	{ "Environment/Lunar Cycle Length", "",
	  "How many days a full new-to-full-to-new cycle takes.",
	  "", "rendering#sky" },
	{ "Environment/Coverage", "",
	  "How much of the sky the cloud layer fills: 0 is clear, 1 overcast. Most "
	  "other cloud settings only show at all with coverage above zero.",
	  "", "rendering#sky" },
	{ "Environment/Render Mode", "",
	  "Dome clouds sit painted on the sky — cheap, but they never come closer. "
	  "Volumetric clouds are real 3D shapes the camera can fly into.",
	  "", "rendering#sky" },
	{ "Environment/Cloud Altitude", "",
	  "The world height of the cloud deck's base, in metres. Set it above your "
	  "highest terrain, or the camera ends up above the weather.",
	  "", "rendering#sky" },
	{ "Environment/Dome Cloud Height", "",
	  "How high the sky-dome clouds look. 1 is the classic look; higher puts the "
	  "clouds further up, so they read smaller and drift slower against their own "
	  "size; lower brings them close and large. 3D volumetric clouds use Cloud Altitude instead.",
	  "", "rendering#sky" },
	{ "Environment/Cloud Style", "",
	  "Classic is the original flat, drifting layer. Realistic builds cauliflower "
	  "shapes that tower and dissolve, at a higher cost.",
	  "", "rendering#sky" },
	{ "Environment/Cloud Type", "",
	  "The kind of cloud the Realistic layer grows: mixed cumulus (default), flat "
	  "cumulus, towering cumulus, stratocumulus sheets or cumulonimbus. Changes cell size "
	  "and height; Coverage still decides how much sky they fill.",
	  "", "rendering#sky" },
	{ "Environment/Evolution", "",
	  "How fast clouds change shape as they drift. 0 freezes the formation and "
	  "only moves it.",
	  "", "rendering#sky" },
	{ "Environment/Quality", "",
	  "How many steps the cloud raymarch takes. The most expensive sky setting "
	  "there is, and the one to lower first when the sky costs too much.",
	  "", "rendering#performance" },
	{ "Environment/Density", "",
	  "How solid the clouds are: low is wispy and lets light through, high is "
	  "thick and dark underneath.",
	  "", "rendering#sky" },
	{ "Environment/Fluffiness", "",
	  "How broken up the cloud edges are — 0 is a smooth sheet, 1 is billowy and "
	  "full of holes.",
	  "", "rendering#sky" },
	{ "Environment/Cloud Tint", "",
	  "Multiplied into the cloud colour. A slightly warm tint at sunset, cool for "
	  "a storm.",
	  "", "rendering#sky" },
	{ "Environment/Wind Direction", "", "Which way the clouds drift, in degrees.",
	  "", "rendering#weather" },
	{ "Environment/Wind Speed", "",
	  "How fast the clouds drift. Also what weather changes drive when a Weather "
	  "component is present.",
	  "", "rendering#weather" },
	{ "Environment/Cast Cloud Shadows", "",
	  "Let the cloud layer darken the ground under it, moving as the clouds move. "
	  "It is what makes an overcast day read as overcast.",
	  "", "rendering#shadows" },
	{ "Environment/Shadow Strength", "",
	  "How dark the cloud shadows get. Full strength still keeps the sky light, so "
	  "shadowed ground reads as under a cloud rather than as night.",
	  "", "rendering#shadows" },
	{ "Environment/Clouds Shade Each Other", "",
	  "Let clouds cast shadows within their own body, so a tall tower darkens what "
	  "is behind it. Costs a second light march.",
	  "", "rendering#sky" },
	{ "Environment/Low-res clouds", "",
	  "Raymarch the clouds at quarter resolution and upscale. Much cheaper on a "
	  "sky-filled view, slightly softer edges.",
	  "", "rendering#performance" },
	{ "Environment/Contrails", "",
	  "Vapour trails high in the sky. They fill an otherwise empty blue day, and "
	  "are unrelated to the cloud layer.",
	  "", "rendering#sky" },
	{ "Environment/Cirrus", "",
	  "Thin fibrous streaks high above the main clouds.", "", "rendering#sky" },
	{ "Environment/Cirrus Seed", "",
	  "Which cirrus pattern is drawn. Change it for a different sky, not a "
	  "different amount.",
	  "", "rendering#sky" },
	{ "Environment/God Rays", "",
	  "Shafts of light through gaps in the cloud toward the sun. Needs broken "
	  "cover to have gaps to shine through.",
	  "", "rendering#postfx" },
	{ "Environment/Lens Flare", "",
	  "The camera artefact when the sun is in shot. Fades out on its own once the "
	  "sun is hidden or off screen.",
	  "", "rendering#postfx" },
	{ "Environment/Density##fog", "Fog Density",
	  "How thick the atmospheric haze is. Even a very small amount gives distance "
	  "to a landscape; 0 switches fog off.",
	  "", "rendering#sky" },
	{ "Environment/Ground Hugging", "",
	  "How much the fog pools near the ground instead of filling the air evenly. "
	  "High values give valley mist.",
	  "", "rendering#sky" },
	{ "Environment/Mode##fogvol", "Volumetric Fog Mode",
	  "Analytic keeps today's flat per-pixel blend toward the horizon. Volumetric "
	  "raymarches a real 3D fog volume with sun/light shafts and in-fog shadow, past "
	  "Volume Distance the analytic fog still takes over. A Sky you add today starts "
	  "on Volumetric (it draws nothing until Density or Bank Density is above 0); a "
	  "scene saved before this existed stays Analytic. Greyed out on a backend that "
	  "has not implemented it yet (Direct3D 11/12 for now): a scene with Volumetric "
	  "chosen still loads and plays there, with the Density fog standing in.",
	  "", "rendering#sky" },
	{ "Environment/Quality##fogvol", "Volumetric Fog Quality",
	  "Size of the froxel grid the volume is computed on. Higher resolves finer "
	  "light shafts and sharper bank edges, at a higher GPU cost.",
	  "", "rendering#performance" },
	{ "Environment/Volume Distance", "",
	  "How far the volumetric fog reaches before the Density fog above continues "
	  "seamlessly. Clamped to the directional shadow distance, so the volume is "
	  "never asked to shade past where it has a shadow map to sample.",
	  "", "rendering#sky" },
	{ "Environment/Albedo##fogvol", "Volumetric Fog Albedo",
	  "Scattering tint of the volume. White scatters the sky and sun colour "
	  "unchanged; a tint colours the fog itself, the way dust or smoke would.",
	  "", "rendering#sky" },
	{ "Environment/Anisotropy", "",
	  "Henyey-Greenstein scattering phase. Negative scatters light back toward the "
	  "camera; positive forms a brighter shaft when looking toward the sun.",
	  "", "rendering#sky" },
	{ "Environment/Noise Amount", "",
	  "How much 3D noise breaks up the volume's height formula. 0 keeps a smooth "
	  "layer; higher gives drifting wisps and clearer patches. Foggy weather raises "
	  "it; once you move it the weather leaves it alone until the next preset pick.",
	  "", "rendering#sky" },
	{ "Environment/Noise Scale", "",
	  "World size of one noise period. Small values give fine wisps, large values "
	  "broad patches of thicker and thinner fog.",
	  "", "rendering#sky" },
	{ "Environment/Bank Density", "",
	  "A ground-hugging fog bank layered on top of the height fog, with its own "
	  "edges — valley mist or haze sitting over a lake bed. A Weather preset drives "
	  "it (Foggy a thick bank, Rain a faint one); once you move it the weather leaves "
	  "it alone until the next preset pick.",
	  "", "rendering#sky" },
	{ "Environment/Bank Base", "",
	  "World Y of the fog bank's lower edge.", "", "rendering#sky" },
	{ "Environment/Bank Thickness", "",
	  "How tall the fog bank stands. Its top edge is soft and eroded by noise, "
	  "never a hard line.",
	  "", "rendering#sky" },
	{ "Environment/Local Light Scatter", "",
	  "How much point and spot lights scatter inside the volume, on top of the "
	  "sun or moon. 0 switches it off.",
	  "", "rendering#sky" },
	{ "Environment/Star Brightness", "",
	  "How bright the star field is. Stars fade out by themselves as the sky "
	  "lightens.",
	  "", "rendering#sky" },
	{ "Environment/Star Color", "",
	  "Tints the whole field. The warm and cool variation between individual stars "
	  "survives it.",
	  "", "rendering#sky" },
	{ "Environment/Star Amount", "", "How many stars there are.", "", "rendering#sky" },
	{ "Environment/Star Size", "", "How large stars are drawn.", "", "rendering#sky" },
	{ "Environment/Size Variation", "",
	  "How much star sizes differ. 0 makes every star the same, which reads as "
	  "artificial.",
	  "", "rendering#sky" },
	{ "Environment/Star Glow", "",
	  "The halo around each star: 0 is crisp points, higher is a softer sky.",
	  "", "rendering#sky" },
	{ "Environment/Twinkle", "", "How much the stars flicker.", "", "rendering#sky" },
	{ "Environment/Milky Way", "",
	  "The bright band of the galaxy across the night sky.", "", "rendering#sky" },
	{ "Environment/Shooting Stars", "",
	  "How often meteors streak across the sky. 0 is none.", "", "rendering#sky" },
	{ "Environment/Intensity##neb", "Nebula Intensity",
	  "How visible the deep-space nebula is behind the stars.", "", "rendering#sky" },
	{ "Environment/Coverage##neb", "Nebula Coverage",
	  "How much of the sky the nebula spans, from a single band to nearly all of "
	  "it.",
	  "", "rendering#sky" },
	{ "Environment/Fidelity", "",
	  "Detail level of the nebula. The expensive setting of the night sky, the way "
	  "cloud quality is of the day one.",
	  "", "rendering#performance" },
	{ "Environment/Seed##neb", "Nebula Seed",
	  "Which nebula shape is generated.", "", "rendering#sky" },
	{ "Environment/Nebula Color 1", "",
	  "The cool interior veil of the nebula.", "", "rendering#sky" },
	{ "Environment/Nebula Color 2", "",
	  "The warm filament regions.", "", "rendering#sky" },
	{ "Environment/Nebula Color 3", "",
	  "The deep red filament regions.", "", "rendering#sky" },
	{ "Environment/Intensity##aur", "Aurora Intensity",
	  "How strong the aurora ribbons are. 0 switches them off.", "", "rendering#sky" },
	{ "Environment/Color (base)", "",
	  "Colour of the aurora at its lower edge, where it is brightest.",
	  "", "rendering#sky" },
	{ "Environment/Color (top)", "",
	  "Colour the aurora fades into at the top of the ribbon.", "", "rendering#sky" },
	{ "Environment/Height", "",
	  "How tall the aurora ribbons stand above the horizon.", "", "rendering#sky" },
	{ "Environment/Fragmentation", "",
	  "How broken the ribbons are — a smooth curtain against ragged, separate "
	  "streaks.",
	  "", "rendering#sky" },

	// ── Weather ──────────────────────────────────────────────────────────────
	{ "Weather/Preset", "",
	  "The weather to move toward. The change is blended in over the transition "
	  "time rather than switching on the spot.",
	  "", "rendering#weather" },
	{ "Weather/Intensity", "",
	  "How far toward the preset the weather goes: 0.5 is half a storm.",
	  "", "rendering#weather" },
	{ "Weather/Transition", "",
	  "How long a full weather change takes, in seconds.", "", "rendering#weather" },
	{ "Weather/Auto-Cycle", "",
	  "Wander between weather states on their own, so the sky keeps changing "
	  "without anything driving it.",
	  "", "rendering#weather" },
	{ "Weather/Cycle Time", "",
	  "Roughly how long one weather state lasts before the cycle moves on.",
	  "", "rendering#weather" },
	{ "Environment/Rain", "",
	  "Rain strength for the state being shown, 0 to 1.", "", "rendering#weather" },
	{ "Environment/Snow", "",
	  "Snow strength for the state being shown, 0 to 1.", "", "rendering#weather" },
	{ "Environment/Wetness", "",
	  "How wet surfaces look once it has been raining.", "", "rendering#weather" },
	{ "Weather/Puddles", "",
	  "How much standing water the scene's materials show, 0 to 1. The auto landscape "
	  "scales its puddle level by this: 0 = dry ground, 1 = the most it can hold "
	  "(its Puddle Amount parameter). Any material can read it through the Weather "
	  "node or the MF_WeatherPuddles function. Not driven by the presets — set it by "
	  "hand, or from a script.",
	  "", "rendering#weather" },
	{ "Weather/Puddle Size", "",
	  "How big one puddle is, in metres: the scale of the hollows the standing water "
	  "collects in. Small values give many small puddles, large ones a few big pools. "
	  "The auto landscape reads it through MF_WeatherPuddles; any material can through "
	  "the Weather node.",
	  "", "rendering#weather" },
	{ "Weather/Cloud Coverage", "",
	  "How much of the sky is cloud, 0 to 1 — the Sky's own Coverage, set from here. A "
	  "preset writes it; once you move it the weather leaves it alone until the next "
	  "preset pick.",
	  "", "rendering#weather" },
	{ "Weather/Fog Density##wx", "",
	  "Atmospheric fog thickness — the Sky's Density. Moving it takes it away from the "
	  "preset until the next pick. With the Sky's Fog Mode on Volumetric the preset "
	  "also sets the ground bank and its noise (Bank Density, Noise Amount).",
	  "", "rendering#weather" },
	{ "Weather/Wind Speed##wx", "",
	  "Cloud drift and rain slant, 1 = calm. The Sky's Wind Speed, set from here.",
	  "", "rendering#weather" },
	{ "Weather/Rain##wx", "",
	  "How hard it rains, 0 to 1: the density of the rain streaks and the sky rainbow. "
	  "Independent of the preset once moved.",
	  "", "rendering#weather" },
	{ "Weather/Snow##wx", "",
	  "How hard it snows, 0 to 1: flakes in the air and the white tint on every lit "
	  "up-facing surface. Not the same as Snow Cover (below), which is what materials "
	  "that read the Weather node lay on the ground.",
	  "", "rendering#weather" },
	{ "Weather/Wetness##wx", "",
	  "How wet every lit surface looks, 0 to 1: darker and glossier. Rain presets raise it.",
	  "", "rendering#weather" },
	{ "Weather/Thunder", "",
	  "How often lightning strikes, 0 to 1: 0 = never, 1 = the storm rhythm. The Storm "
	  "preset sets it to the Intensity, every other preset to 0; move it to strike in "
	  "any weather, or to silence a storm. Each strike flashes the sky and plays the "
	  "thunder sound.",
	  "", "rendering#weather" },
	{ "Weather/Snow Cover", "",
	  "How much snow lies on the ground in materials that read it, 0 to 1. The auto "
	  "landscape adds it to its altitude snow (cliffs stay bare) through the "
	  "MF_WeatherSnow function; any material can read it through the Weather node. "
	  "It is separate from the white tint every lit surface already takes in a Snow "
	  "preset, and it is not driven by the presets.",
	  "", "rendering#weather" },
	{ "Weather/Max Rain Particles", "",
	  "Hard ceiling on live raindrops. Emission throttles itself to stay under it, "
	  "so this is the dial that trades downpour against frame rate.",
	  "", "rendering#weather" },
	{ "Weather/Max Snow Particles", "",
	  "The same ceiling for snowflakes.", "", "rendering#weather" },
	{ "Weather/Ground Y", "",
	  "The height where drops and flakes die when nothing else stops them. In play "
	  "mode collisions override it where they can.",
	  "", "rendering#weather" },
	{ "Weather/Weather Sounds", "",
	  "The weather makes its own sound: rain, wind, snow and storm beds that fade "
	  "with the weather, and thunder after each lightning strike. Off silences all "
	  "of it for this weather. The Rain, Wind, Snow, Storm and Thunder slots below "
	  "replace the engine's sound for just that one; empty plays the default.",
	  "", "rendering#weather" },
	{ "Weather/Volume", "",
	  "How loud all weather sounds are, 0 to 1. The beds still follow the weather "
	  "inside that: this only turns the whole mix up or down.",
	  "", "rendering#weather" },
	{ "Weather/Bus", "",
	  "The mixer bus the weather plays through (SFX by default), picked from the "
	  "project's buses. A bus that was removed from the mixer is shown as missing "
	  "and falls back to the clip's own bus, then to master.",
	  "", "rendering#weather" },
	{ "Weather/Rain Sound", "Rain Sound",
	  "The rain bed, a loop that fades in as rain falls and out as it stops. Empty "
	  "plays the engine's rain (Engine » Audio » Weather » Rain). Click to pick an "
	  "audio asset or drop one from the Content Browser to use your own; it is played "
	  "on repeat, so it should loop cleanly. Clear brings the engine's back.",
	  "", "rendering#weather" },
	{ "Weather/Wind Sound", "Wind Sound",
	  "The wind bed. It follows the wind speed and swells with the gusts, and is "
	  "silent when the air is calm. Empty plays the engine's wind (Engine » Audio » "
	  "Weather » Wind). Click to pick an audio asset or drop one from the Content "
	  "Browser to use your own; it is played on repeat, so it should loop cleanly.",
	  "", "rendering#weather" },
	{ "Weather/Snow Sound", "Snow Sound",
	  "The snow atmosphere, a quiet hush that fades in as snow falls and cross-fades "
	  "with the rain when one turns into the other. Empty plays the engine's (Engine » "
	  "Audio » Weather » Snow). Click to pick an audio asset or drop one from the "
	  "Content Browser to use your own; it is played on repeat, so it should loop "
	  "cleanly.",
	  "", "rendering#weather" },
	{ "Weather/Storm Sound", "Storm Sound",
	  "The storm bed, a heavy roar that comes in when strong wind and heavy rain "
	  "arrive together. It plays on top of the rain and wind beds, not instead of "
	  "them. Empty plays the engine's (Engine » Audio » Weather » Storm). Click to "
	  "pick an audio asset or drop one from the Content Browser to use your own; it "
	  "is played on repeat, so it should loop cleanly.",
	  "", "rendering#weather" },
	{ "Weather/Thunder Sound", "Thunder Sound",
	  "The thunder after each lightning strike of a storm. It arrives later and "
	  "quieter the farther away the strike was, picked at random for every strike. "
	  "Empty plays the engine's (Engine » Audio » Weather » Thunder). Click to pick "
	  "an audio asset or drop one from the Content Browser to use your own; it is "
	  "played once per strike, so it should be a single roll that starts and ends "
	  "in silence, not a loop.",
	  "", "rendering#weather" },

	// ── UI ───────────────────────────────────────────────────────────────────
	{ "UI Canvas/Width", "", "The canvas's width in UI units.", "", "ui#designer" },
	{ "UI Canvas/Height", "", "The canvas's height in UI units.", "", "ui#designer" },
	{ "UI Canvas/Scale Mode", "",
	  "How the canvas meets a screen of another shape. Stretch scales each axis on "
	  "its own, which distorts pictures on anything but the canvas's own "
	  "proportions. Fit Inside scales both axes alike so nothing is cut off, and "
	  "elements stay on the screen edge they are anchored to; that is the one a "
	  "HUD usually wants.",
	  "", "ui#entity-ui" },
	{ "UI Element/Position", "",
	  "Where the element sits inside its canvas, measured from its anchor.",
	  "", "ui#elements" },
	{ "UI Element/Size", "", "The element's width and height.", "", "ui#elements" },
	{ "UI Element/Pivot", "",
	  "The point of the element its position and rotation refer to: 0.5, 0.5 is "
	  "its middle, 0, 0 its top-left corner.",
	  "", "ui#elements" },
	{ "UI Element/Rotation", "", "Rotation around the pivot, in degrees.",
	  "", "ui#elements" },
	{ "UI Element/Anchor", "",
	  "Which part of the canvas the element sticks to as the canvas resizes — a "
	  "corner, an edge, or a stretch across it.",
	  "", "ui#elements" },
	{ "UI Element/Layer", "",
	  "Draw order within the canvas: higher numbers are drawn on top.",
	  "", "ui#elements" },
	{ "UI Element/Active", "",
	  "Off hides the element and everything inside it, and it stops receiving "
	  "clicks.",
	  "", "ui#elements" },
	{ "UI Text/Text", "",
	  "What the label says. Widget logic can replace it at runtime, so this is the "
	  "text the designer sees rather than necessarily what the player will.",
	  "", "ui#elements" },
	{ "UI Text/Font Size", "",
	  "Text height in UI units — the canvas's own coordinates, so it scales with "
	  "the canvas rather than with the screen.",
	  "", "ui#elements" },
	{ "UI Text/Color", "",
	  "Text colour, alpha included. Fading a whole panel is usually better done on "
	  "the panel's opacity than on each label.",
	  "", "ui#elements" },
	{ "UI Text/Font", "",
	  "The Font asset this text draws with, baked into its own atlas at the "
	  "font's size. Empty uses the shared default UI font — the same resolution "
	  "a widget's Font slot goes through.",
	  "", "ui#elements" },
	{ "UI Text/Align", "",
	  "Where the text sits across the element. Automatic is left, but centred on "
	  "a button. A text wider than the element always starts at the left edge.",
	  "", "ui#elements" },
	{ "UI Text/Vertical Align", "",
	  "Where the text sits in the element's height. A text of several lines moves "
	  "as one block.",
	  "", "ui#elements" },
	{ "UI Text/Wrap", "",
	  "Breaks the text into lines at the element's width instead of letting it run "
	  "on. A translation is often a third longer than the text it was made from.",
	  "", "ui#elements" },
	{ "UI Text/Shrink To Fit", "",
	  "Draws a text that is too large for the element smaller, down to half its "
	  "font size. With Wrap it is broken into lines first.",
	  "", "ui#elements" },
	{ "UI Text/Shadow", "",
	  "Draws the text once more behind itself, offset and in the shadow colour, so "
	  "it stays readable over a bright scene.",
	  "", "ui#elements" },
	{ "UI Text/Shadow Offset", "",
	  "How far the shadow is moved right and down, in UI units.",
	  "", "ui#elements" },
	{ "UI Text/Shadow Color", "",
	  "The shadow's colour. Its alpha is multiplied by the text's own, so a text "
	  "that fades out takes its shadow along.",
	  "", "ui#elements" },
	{ "UI Text/Outline Width", "",
	  "A rim around the letters, in UI units; 0 is none. It draws the text eight "
	  "more times, so keep it for short texts, and a rim wider than the letters' "
	  "strokes shows gaps.",
	  "", "ui#elements" },
	{ "UI Text/Outline Color", "",
	  "The outline's colour. Its alpha is multiplied by the text's own.",
	  "", "ui#elements" },
	{ "UI Image/Texture", "",
	  "The picture the element shows, multiplied by the tint. Click to pick one, "
	  "or drop one from the Content Browser. Empty draws a plain tinted rectangle. "
	  "A material on the element covers it. On a button the picture is also "
	  "multiplied by the button's colours, so set those to white to see it "
	  "unchanged.",
	  "", "ui#elements" },
	{ "UI Image/UV Min", "",
	  "Top left corner of the part of the texture that is shown: 0, 0 is the "
	  "picture's top left. Together with UV Max it picks one icon out of a sheet.",
	  "", "ui#elements" },
	{ "UI Image/UV Max", "",
	  "Bottom right corner of the part of the texture that is shown: 1, 1 is the "
	  "picture's bottom right. Smaller than UV Min mirrors the picture on that "
	  "axis.",
	  "", "ui#elements" },
	{ "UI Image/9-Slice", "",
	  "Borders for a frame that must not smear when the element grows: left, top, "
	  "right, bottom, in the texture's own pixels. The corners keep that many "
	  "pixels on screen, only what is between them stretches. All zero stretches "
	  "the whole picture.",
	  "", "ui#elements" },
	{ "UI Image/Pixelated", "",
	  "Keeps every texel a hard-edged square when the picture is drawn larger, for "
	  "pixel art. Off blends neighbouring texels. OpenGL, Metal and the software "
	  "renderer only for now; Direct3D and Vulkan always blend.",
	  "", "ui#elements" },
	{ "UI Image/Tint", "",
	  "Multiplied into the image. White leaves the texture alone; the alpha "
	  "channel fades it.",
	  "", "ui#elements" },
	{ "UI Button/Normal", "", "The button's colour at rest.", "", "ui#elements" },
	{ "UI Button/Hovered", "", "Its colour while the pointer is over it.",
	  "", "ui#elements" },
	{ "UI Button/Pressed", "", "Its colour while it is being held down.",
	  "", "ui#elements" },
	{ "UI Button/OnClick", "",
	  "What happens when the button is clicked — a graph event, or a script "
	  "function by name.",
	  "", "ui#graph" },

	// ── The rows the passes above left uncovered ─────────────────────────────
	// Found by walking the panels' labels against these keys rather than by
	// re-reading the table: a component whose rows carry an "##id" suffix looks
	// covered from here and is not, because the lookup tries the suffixed
	// spelling first. Every one of these is a row somebody can hover today.
	{ "Transform 2D/Position", "",
	  "Where the entity sits in the XY plane. Z is not a position here — draw "
	  "order is the UI layer or the sprite's own sorting.",
	  "", "scenes#components" },
	{ "Transform 2D/Rotation", "",
	  "One angle, in degrees, about the axis pointing at the viewer.",
	  "", "scenes#components" },
	{ "Transform 2D/Scale", "", "Size multiplier in X and Y.", "", "scenes#components" },
	{ "Skeletal Mesh/Visible", "",
	  "Off hides the character entirely — no draw call, no shadow. Its animation "
	  "keeps running.",
	  "", "systems#animation" },
	{ "Skeletal Mesh/Casts Shadow", "",
	  "Whether the animated mesh appears in the shadow maps. It is skinned again "
	  "for the shadow pass, so this one is not free.",
	  "", "rendering#shadows" },
	{ "Skeletal Mesh/Receives Shadow", "",
	  "Whether shadows from other objects darken this character.",
	  "", "rendering#shadows" },
	{ "Animator/Playing", "",
	  "Runs the clip. Off freezes the pose where it stands, which is what makes "
	  "the Time row worth dragging.",
	  "", "systems#animation" },
	{ "Animator/Looping", "",
	  "Start the clip over when it ends, instead of holding the last pose.",
	  "", "systems#animation" },
	{ "Animator Blend/Speed", "",
	  "Playback rate for both clips at once, so the blend stays in step.",
	  "", "systems#animation" },
	{ "Animator Blend/Time", "",
	  "Where both clips are, in seconds. Drag it to scrub the blended pose.",
	  "", "systems#animation" },
	{ "Animator Blend/Playing", "",
	  "Runs both clips. Off freezes the blended pose.", "", "systems#animation" },
	{ "Animator Blend/Looping", "",
	  "Start over at the end. Both clips loop together, on the longer one's clock.",
	  "", "systems#animation" },
	{ "Animator State Machine/Speed", "",
	  "Playback rate for whichever state is running.", "", "systems#animation" },
	{ "Root Motion/Mode", "",
	  "Off changes nothing. Transform moves the entity directly, for props and "
	  "anything that is not a physical figure. Character Controller hands the "
	  "motion to the physics character, which is what a walking figure wants: it "
	  "keeps its own gravity and still collides with the world.",
	  "", "systems#animation" },
	{ "Root Motion/Root Joint", "",
	  "Which bone carries the motion. Empty picks the skeleton's first root, "
	  "which is right for almost every rig — name one only if the skeleton has "
	  "several roots. A name that matches nothing suspends root motion and says "
	  "so in the log, rather than moving the wrong bone.",
	  "", "systems#animation" },
	{ "Root Motion/Translation XZ", "",
	  "Take the horizontal travel out of the pose and give it to the entity. "
	  "This is the part that turns a walk cycle into walking.",
	  "", "systems#animation" },
	{ "Root Motion/Translation Y", "",
	  "The same for the vertical. Off by default: a character controller owns its "
	  "own up and down (gravity, a jump still in flight), and a clip pushing "
	  "against that fights it every frame. Worth turning on for a clip that is "
	  "meant to lift the figure, on the Transform mode.",
	  "", "systems#animation" },
	{ "Root Motion/Yaw", "",
	  "Turn the entity by the turning in the clip, so a turn-in-place actually "
	  "turns. While this is on it overrides Movement's Orient To Movement — two "
	  "things turning one character is a jitter nobody can locate afterwards.",
	  "", "systems#animation" },
	{ "Root Motion/Lock", "",
	  "What the root bone does in the pose once its motion has been taken out. "
	  "Zero parks it at the origin. First Frame parks it where the clip starts, "
	  "for clips authored away from the origin. Translation Only leaves the "
	  "rotation in the pose — pair that one with Yaw off, or the turn happens twice.",
	  "", "systems#animation" },
	{ "Root Motion/Last Delta", "",
	  "What the last frame actually moved, in metres and degrees. All zeroes "
	  "while a clip carries no root motion — which is how you tell that apart "
	  "from a joint name that matches nothing.",
	  "", "systems#animation" },
	{ "Animation Layers/Name", "",
	  "What this layer is called. Scripts address a layer by this name and not "
	  "by its position in the list, so reordering the stack cannot silently fade "
	  "a different body part. Two layers may share a name; the first one wins.",
	  "", "systems#animation" },
	{ "Animation Layers/Mode", "",
	  "Override replaces the pose underneath, weighted — what an upper-body "
	  "reload wants. Additive adds this clip's DIFFERENCE against a reference "
	  "pose on top of whatever is underneath, so a breathing wobble or an aim "
	  "offset keeps the run running while it leans on it.",
	  "", "systems#animation" },
	{ "Animation Layers/Source", "",
	  "Where this layer's pose comes from: one clip, or a blend space — several "
	  "clips mixed by parameter, a strafe set over a run. A layer has no "
	  "parameters of its own and reads the entity's state-machine parameters, so "
	  "a layer and the state underneath it cannot disagree about the speed.",
	  "", "systems#animation" },
	{ "Animation Layers/Blend Space", "",
	  "The blend space this layer poses from. Its axes read the same parameters "
	  "the state machine uses; without a state machine on the entity both axes "
	  "read 0, which the clamp turns into the outermost sample.",
	  "", "systems#animation" },
	{ "Animation Layers/Weight", "",
	  "How much of this layer reaches the pose, before its mask is applied. 0 is "
	  "off, but the layer's own playhead keeps running — so fading it back in "
	  "does not restart it mid-stride. This is the value gameplay sets while a "
	  "weapon is raised or a reload plays.",
	  "", "systems#animation" },
	{ "Animation Layers/Reference Time", "",
	  "Where on the reference clip the additive difference is measured from. 0 "
	  "is the ordinary answer: an additive clip is usually authored as \"the "
	  "difference from where this animation starts\".",
	  "", "systems#animation" },
	{ "Animation Layers/Speed", "",
	  "Playback rate of this layer's own clip. Each layer has its own playhead, "
	  "so a slow flinch over a fast run is one number, not a compromise.",
	  "", "systems#animation" },
	{ "Animation Layers/Time", "",
	  "Where this layer's playhead stands: SECONDS on a clip source, but a "
	  "normalised phase between 0 and 1 on a blend space, whose samples share "
	  "one cycle rather than one clock. Scrubbable, and the field a one-shot "
	  "layer is set back to 0 in — or Animation.Animator.playLayer from a script, which "
	  "also re-arms the clip's frame-0 notify.",
	  "", "systems#animation" },
	{ "Animation Layers/Looping", "",
	  "Start over at the end. Off makes the layer a one-shot: it clamps at the "
	  "last frame and stops, and playing it again means restarting the playhead.",
	  "", "systems#animation" },
	{ "Animation Layers/Playing", "",
	  "Whether this layer's playhead advances. Off freezes it where it stands "
	  "and still blends it in — which is how a held pose is done. Not the same "
	  "as Weight 0, which blends nothing and keeps running.",
	  "", "systems#animation" },
	{ "Animation Layers/Add Layer", "",
	  "Another pose on top of the stack. Layers are applied in order, each onto "
	  "the result of the one before it, so the last one in the list has the last "
	  "word wherever its mask lets it.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Foot Joint", "",
	  "The ankle this leg ends at, by name. Everything else about the leg is "
	  "found from here, so this is the one field that has to be right — a name "
	  "the skeleton does not have switches this foot off and says so in the log.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Knee Joint", "",
	  "Leave it empty and the joint above the foot is used, which is right on "
	  "every humanoid rig. Fill it in for a leg that has an extra joint in the "
	  "way — a dog or a bird bends two joints up from the paw, and bending the "
	  "wrong two makes it walk on its ankles.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Hip Joint", "",
	  "Same rule as the knee: empty means the joint above it. The hip is the top "
	  "of the two-bone chain — it aims the leg, the knee bends it.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Foot Weight", "",
	  "How much of the correction this foot gets. 0 leaves the leg exactly as the "
	  "animation posed it. Gameplay fades this down while a character is in the "
	  "air or in a cutscene, and the solver also drops it to 0 by itself whenever "
	  "the ground ray finds nothing.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Trace Up", "",
	  "How far ABOVE the foot the ground ray starts. This is what finds a step "
	  "the animation has already pushed the foot into: start the ray at the "
	  "ankle and it begins inside the geometry and misses it.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Trace Down", "",
	  "How far below the foot the ray still looks. Past this the character counts "
	  "as being in the air and the leg is left where the animation put it — so "
	  "this is also the height a ledge has to be for the feet to let go of it.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Sole Offset", "",
	  "Ankle to sole, in metres. No skeleton knows this by itself: the foot joint "
	  "sits inside the ankle, so putting the JOINT on the ground buries the foot "
	  "up to it. Measure it once per character and it is right for every surface.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Foot Interp Speed", "",
	  "How fast the foot catches up with ground that moved. Higher is more exact "
	  "and more twitchy; 0 snaps. It exists because a stair edge moves the ground "
	  "under a ray by a whole step in one frame, and a foot that follows that "
	  "literally pops.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Align To Normal", "",
	  "Tilt the foot to match the slope it landed on, instead of leaving it flat. "
	  "Off is the right answer for a character that only ever walks on level "
	  "ground, and one calculation cheaper.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Max Pitch", "",
	  "How far the toe may tip up or down to follow a slope. The limit matters "
	  "more than the value: a foot that finds a wall would otherwise stand itself "
	  "up on end at 90°, which is the most recognisable IK failure there is.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Max Roll", "",
	  "The same limit sideways, across the foot. Usually smaller than the pitch "
	  "limit, because an ankle has less to give in that direction than a human "
	  "one does.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Remove Foot", "",
	  "Takes this leg out of the list. The other legs keep their settings.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Add Foot", "",
	  "Another leg. Two is the usual answer; four works the same way and so does "
	  "one, for anything that hops.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Adjust Pelvis", "",
	  "Lower the whole body by the deepest foot's drop before solving the legs. "
	  "This is the difference between IK and IK that works on stairs: without it "
	  "the low leg has to reach further than it has bone and straightens out.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Pelvis Joint", "",
	  "Which joint counts as the body. Empty means the parent of the first leg's "
	  "hip, which on a normal rig is the pelvis.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Look At", "",
	  "Turn the head — and as much of the spine as you let it — towards a target. "
	  "Unlike the feet this needs no physics at all, so it works in the editor "
	  "and you can see what you are aiming.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Look Chain", "",
	  "The joints that share the turn, root first, separated by commas — usually "
	  "Spine, Neck, Head. One joint alone is the look of a bird; a spine that "
	  "carries part of it is what makes a character look AT something.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Chain Weights", "",
	  "How the turn is split over the chain, in the same order and separated by "
	  "commas. They are normalised, so 1, 2, 3 and 0.17, 0.33, 0.5 mean the same "
	  "thing. Empty splits it evenly.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Look Target", "",
	  "The entity to look at. Its position is followed as it moves, so this is "
	  "what a guard watching a player is. Set to \"(world point)\" to aim at a "
	  "fixed place instead.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Target Point", "",
	  "The place in the world to look at, when no target entity is chosen. In "
	  "world coordinates, not relative to the character.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Head Forward", "",
	  "Which way the head looks in its OWN frame. 0, 0, -1 is this engine's "
	  "forward and the right answer for most rigs; an import from a tool with "
	  "another convention needs its own axis here, and the sign of it is what "
	  "decides whether the character looks at the target or away from it.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Look Weight", "",
	  "How much of the turn reaches the pose. Gameplay fades this in when a "
	  "character notices something and back out when it looks away, which is the "
	  "difference between a head that turns and a head that snaps.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Max Yaw", "",
	  "How far the head may turn left or right before it gives up and stops "
	  "following. Without a limit a target walking behind the character spins the "
	  "head 180° and the neck with it.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Look Max Pitch", "",
	  "How far the head may tip up or down. Separate from the yaw limit because a "
	  "neck has far less of this to give: a character can look most of the way "
	  "over its shoulder long before it can look at its own feet.",
	  "", "systems#animation" },
	{ "Inverse Kinematics/Look Interp Speed", "",
	  "How fast the head follows a target that moved. Low is a slow, deliberate "
	  "look; high is alert. It also softens the moment a target leaves the cone "
	  "and the angle clamps.",
	  "", "systems#animation" },
	{ "Property Animator/Speed", "",
	  "Playback rate of the property clip: 1 is as authored, negative runs it "
	  "backwards.",
	  "", "systems#animation" },
	{ "Property Animator/Time", "",
	  "Where the clip is, in seconds. Drag it to scrub the animated properties.",
	  "", "systems#animation" },
	{ "Property Animator/Playing", "",
	  "Runs the clip. Off leaves the properties wherever it last put them.",
	  "", "systems#animation" },
	{ "Property Animator/Looping", "",
	  "Start over at the end — what a moving platform or a pulsing light wants.",
	  "", "systems#animation" },
	{ "Sequence Player/Sequence", "",
	  "The sequence asset to play. Drop one from the Content Browser, or click "
	  "to pick it.",
	  "", "cutscenes#playing" },
	{ "Sequence Player/Autoplay", "",
	  "Start on the first frame of play. Off waits for a script to start it.",
	  "", "cutscenes#playing" },
	{ "Sequence Player/Loop", "",
	  "Start over at the end. Off stops on the last frame, and the actors keep "
	  "the pose and place it left them in.",
	  "", "cutscenes#playing" },
	{ "Sequence Player/Play Rate", "",
	  "Playback speed: 1 is as authored, negative plays backwards. Events fire "
	  "backwards too; sounds only start going forwards.",
	  "", "cutscenes#playing" },
	{ "Sequence Player/Blend Out", "",
	  "Seconds the view takes to travel back to the gameplay camera when the "
	  "sequence lets go of it: at its end, when it is stopped, or at a cut to no "
	  "camera. 0 is a cut, and so is a gameplay camera without a rig.",
	  "", "cutscenes#playing" },
	{ "Sequence Player/Blend Out Curve", "",
	  "How that travel is paced. Smooth Step eases in and out; Linear moves at "
	  "one speed; Ease Out starts fast and settles.",
	  "", "cutscenes#playing" },
	{ "Sequence Player/Lock Player Input", "",
	  "While the sequence plays, the player's controls do nothing, as in a "
	  "pause. Actions marked to run while paused still arrive, so a skip key "
	  "or the pause menu keeps working.",
	  "", "cutscenes#playing" },
	{ "Particle System/Playing", "",
	  "Emits in the editor, so an effect can be judged without entering play "
	  "mode.",
	  "", "systems#particles" },
	{ "Particle System/Follow Rotation", "",
	  "The particles leave the way the entity is turned: their direction, the "
	  "spread and the area they start from turn with it, parents included. This is "
	  "what a thruster or a muzzle flash needs. Off, they always leave along the "
	  "world's axes, like smoke from a fire. Gravity stays the world's either way, "
	  "and particles already in the air keep their path.",
	  "", "systems#particles" },
	{ "Particle System/Destroy When Finished", "",
	  "The entity goes away with the effect: once a one-shot emitter has made its "
	  "particles and the last one has died, it deletes itself. This is what makes "
	  "a hit effect spawnable — a graph creates one at the impact point and never "
	  "has to think about it again. Leave it off for anything that belongs to the "
	  "scene, like a torch, and note that a looping emitter never finishes and so "
	  "is never cleaned up unless something stops it.",
	  "", "systems#particles" },
	{ "Decal/Color", "",
	  "Tints the projected texture; the alpha channel fades the whole decal.",
	  "", "rendering#postfx" },
	{ "Rope/Visible", "",
	  "Off hides the rope without losing its shape. The control-point handles "
	  "still show in the viewport while it is selected.",
	  "", "scenes#components" },
	{ "Rope/Shape", "",
	  "A tube is a round rope or cable, closed all the way round. A ribbon is a "
	  "flat band of the same width — a strap, a belt, a length of tape.",
	  "", "scenes#components" },
	{ "Rope/Radius", "",
	  "How thick the rope is: the radius of the tube, or half the width of the "
	  "ribbon.",
	  "", "scenes#components" },
	{ "Rope/Radial Segments", "",
	  "How many sides the tube's cross-section has. Eight looks round at arm's "
	  "length; raise it for a rope the camera gets close to, lower it for one that "
	  "is only ever seen across a room.",
	  "", "rendering#performance" },
	{ "Rope/Two Sided", "",
	  "Builds the band a second time facing the other way, so a LIT ribbon is "
	  "shaded correctly from behind instead of going dark. Unnecessary for a "
	  "glowing or unlit material, and it doubles the triangles.",
	  "", "rendering#pipeline" },
	{ "Rope/Samples Per Span", "",
	  "How finely the curve is sampled between each pair of control points. Higher "
	  "is smoother and costs more triangles; a straight run needs almost none.",
	  "", "rendering#performance" },
	{ "Rope/Sag", "",
	  "How far the middle of the rope droops below the straight line between its "
	  "ends. This is a shape, not a physics solve — a taut cable is 0.",
	  "", "scenes#components" },
	{ "Rope/UV Tile Length", "",
	  "How many metres of rope one repeat of the texture covers, so a braid or a "
	  "chain link keeps its real size however long the rope is. 0 stretches a "
	  "single repeat over the whole length instead.",
	  "", "materials#concept" },
	{ "Rope/Casts Shadow", "",
	  "Whether the rope appears in the shadow maps. A thin cable's shadow is often "
	  "more noise than it is worth at a distance.",
	  "", "rendering#shadows" },
	{ "Rope/Attach Start", "",
	  "An entity whose position takes over the FIRST control point, so the rope "
	  "follows it as it moves. This is how a grapple line stays fastened to what "
	  "it was fired at.",
	  "", "scenes#components" },
	{ "Rope/Attach End", "",
	  "The same for the LAST control point. With both ends attached the rope hangs "
	  "between two moving objects and rebuilds itself as either of them travels.",
	  "", "scenes#components" },
	{ "Rope/Point", "",
	  "One control point, in the entity's own space. The curve passes through every "
	  "one of them; drag a handle in the viewport or type the numbers here.",
	  "", "scenes#components" },
	{ "Rope/+ Point", "",
	  "Adds a control point at the far end, carrying on in the direction the last "
	  "two describe, so it lands somewhere you can see and grab.",
	  "", "scenes#components" },
	{ "Spline/Closed", "",
	  "Joins the last point back to the first, with the curve smooth across the "
	  "join, so the line becomes an outline. It needs at least three points; with "
	  "fewer it stays an open line until you add the third.",
	  "", "scenes#components" },
	{ "Spline/Point", "",
	  "One control point, in the entity's own space. The curve passes through every "
	  "one of them; drag the handle in the Scene view (Spline mode) or type the "
	  "numbers here.",
	  "", "scenes#components" },
	{ "Spline/Add Point", "",
	  "Adds a control point at the far end, carrying on in the direction of the "
	  "last segment, so it lands somewhere you can see and grab.",
	  "", "scenes#components" },
	{ "Spline/Remove", "",
	  "Deletes this control point. The spline stays even with none left, so you "
	  "can start it again.",
	  "", "scenes#components" },
	{ "Spline Tool/Closed", "",
	  "Joins the last point back to the first so the line becomes an outline "
	  "(it needs three points). One undo step.",
	  "", "editor#viewport" },
	{ "Spline Tool/Remove Point", "",
	  "Removes the selected point from the line. The Delete key does the same "
	  "while the Scene view has the focus; the neighbouring point is selected "
	  "next, so holding the key eats the line from the end you are at.",
	  "", "editor#viewport" },
	{ "Spline Tool/New Spline", "",
	  "Lets go of the spline, so the next click on the ground starts a new line "
	  "instead of adding to this one.",
	  "", "editor#viewport" },

	// ── Spline tool: the lake ────────────────────────────────────────────────
	{ "Spline Tool/From Ground##lake", "Level From Ground",
	  "Takes the water level from the lowest ground under the outline, plus "
	  "Above Ground. Switch it off to type the level yourself. The ground is "
	  "read before the bed is dug.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Above Ground##lake", "Lake Above Ground",
	  "How far above the lowest ground under the outline the surface stands, "
	  "in metres. At 0 the water is level with the lowest point of the bank.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Level##lake", "Lake Level",
	  "The height of the surface, in metres on the landscape's own height scale "
	  "(a landscape standing at Y = 100 with level 2 has its water at 102). On "
	  "a lake that exists this moves the surface; the shape and the ground stay. "
	  "One undo step per drag.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Dig Bed##lake", "Dig Bed",
	  "Makes the lake with a bed: the ground inside the outline is lowered to "
	  "Depth below the water level, with a Bank that eases on both sides of "
	  "the outline — down to the bed inside it, back up to the old ground "
	  "outside it. It only ever lowers, and never below the water level "
	  "outside the outline. Off makes just the water, for a lake that fills a "
	  "hollow that is already there.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Depth##lake", "Lake Depth",
	  "How far below the water level the bed is dug, in metres. Used by Create "
	  "Lake with Dig Bed on, and by Dig Again.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Bank##lake", "Lake Bank",
	  "The width of the slope on either side of the outline, in metres: inward "
	  "down to the bed, outward back up to the old ground, both starting at "
	  "the water's own level right on the outline, so the water reaches the "
	  "outline and nothing outside it ever sinks below the water's level. 0 is "
	  "a hard edge; a wide bank makes a gentle shore.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Clip To Ground##lake", "Clip To Ground",
	  "A landscape setting, shared by every lake and every painted pond on it: "
	  "the water surface stops where the ground comes up through it instead of "
	  "reaching over the bank. Off draws the surface over the whole outline at "
	  "its level.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Tessellation##lake", "Tessellation",
	  "A landscape setting, shared by every lake and painted pond on it: the water's "
	  "swell is drawn as real geometry instead of only a lit normal, so the surface "
	  "rises and falls with the waves. Needs a graphics backend with GPU tessellation "
	  "(OpenGL, Vulkan, D3D11, D3D12); on Metal the surface stays flat. It costs GPU "
	  "time, so it is off by default. The material's own Static Switch is called "
	  "Tessellation too.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Shore Overshoot##lake", "Shore Overshoot",
	  "How far above the water the ground may stand and still count as under "
	  "it, in metres, so the edge of the surface sits under the bank and not a "
	  "hair short of it. The same landscape setting as in the Terrain details.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Create Lake", "",
	  "Turns the closed outline into a lake: digs the bed (with Dig Bed on) and "
	  "lays the water over it, at the level set above, in one undo step. From "
	  "then on, moving a point (or the whole spline) reshapes the water and, "
	  "if the bed was dug, moves the bed with it while you drag: the old bed is "
	  "filled back in and a new one dug under the new outline. Water you paint "
	  "with the Water brush on this lake stays when the points move.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Dig Again", "",
	  "Digs the bed again under the lake's current outline, to Depth below "
	  "its water level with the Bank slope. It only lowers; one undo step. "
	  "From then on the bed follows the points with this Depth and Bank — "
	  "which is also how a lake made without Dig Bed, or one from an older "
	  "scene, starts taking its bed along when its points move.",
	  "", "editor#landscape-mode" },
	{ "Spline Tool/Remove Lake", "",
	  "Takes the lake's water away and cuts its link to the spline. The spline "
	  "stays, and so does the ground that was dug. One undo step.",
	  "", "editor#landscape-mode" },
	{ "Trail/Visible", "",
	  "Off hides the band. Points keep being dropped and keep ageing, so switching "
	  "it back on shows the trail as it would have been.",
	  "", "systems#particles" },
	{ "Trail/Emitting", "",
	  "Off stops NEW points; the ones already laid down still fade out. That is "
	  "what stopping a trail has to mean — clearing it instead would leave a band "
	  "vanishing in mid-air.",
	  "", "systems#particles" },
	{ "Trail/Lifetime", "",
	  "How long a dropped point survives. It is also the length of the band in "
	  "time: a fast entity with a short lifetime leaves a short streak.",
	  "", "systems#particles" },
	{ "Water Obstacle/Enabled", "",
	  "Off: no foam around this entity, the settings stay.",
	  "", "scenes#components" },
	{ "Water Obstacle/Foam", "",
	  "How much foam: 1 is the default look, 0 none, up to 4 for a churning rapid. "
	  "The current scales it further — slow water foams little, from 1.5 m/s on it "
	  "is at full strength.",
	  "", "scenes#components" },
	{ "Water Obstacle/Margin", "",
	  "How far the foam reaches out from the mesh bounds at the sides and upstream, "
	  "where the water piles against it.",
	  "", "scenes#components" },
	{ "Water Obstacle/Foam Material", "",
	  "The material the foam band is drawn with: the engine's own foam by default. "
	  "Any translucent material can take its place; it reads the band through the "
	  "Foam Band node (where on the band, how strong, which way the water runs). Give "
	  "it a higher Sort Priority than the water so it draws on top.",
	  "", "scenes#components" },
	{ "Water Obstacle/Wake", "",
	  "How far the foam trails downstream behind it at full current. A slower current "
	  "draws a shorter wake.",
	  "", "scenes#components" },
	{ "Trail/Min Vertex Distance", "",
	  "How far the entity has to travel before the next point is dropped. Larger "
	  "spends fewer points on a long trail; smaller follows a tight curve without "
	  "cutting the corner.",
	  "", "systems#particles" },
	{ "Trail/Max Points", "",
	  "The most points the trail keeps at once. When it is full the oldest one "
	  "goes, however much lifetime it had left — the ceiling on what one trail can "
	  "cost.",
	  "", "rendering#performance" },
	{ "Trail/Start Width", "",
	  "How wide the band is at the tip, where the entity is now.",
	  "", "systems#particles" },
	{ "Trail/End Width", "",
	  "How wide the band is at the tail, the oldest end. Zero tapers the trail to "
	  "a point as it dies.",
	  "", "systems#particles" },
	{ "Trail/Alignment", "",
	  "Camera turns the band to face the viewer, which is what a weapon swipe "
	  "wants — it never disappears edge-on. Frame keeps it in a fixed orientation "
	  "in the world, for something that is really a flat strap.",
	  "", "systems#particles" },
	{ "Trail/Points", "",
	  "How many points the trail is holding right now, against its cap. Two are "
	  "needed before there is any band at all, so a reading of 0 or 1 is the answer "
	  "to \"why do I see nothing\": the entity has not moved.",
	  "", "systems#particles" },
	{ "Script/Enabled", "",
	  "Off leaves the script attached but never calls it — neither onBeginPlay nor "
	  "onTick. The way to take one out of the picture without losing its "
	  "property values.",
	  "", "scripting#attach" },
	{ "Streaming/Mode", "",
	  "Resident keeps this entity in the base scene, always loaded, and with it "
	  "everything in the same top-level group (its parents and their children): use "
	  "it for what the level's logic needs at all times, a manager script or a "
	  "waypoint a script looks up by name. Auto leaves the choice to the split. Takes "
	  "effect the next time the scene is split.",
	  "", "scenes#streaming" },
	{ "Tags/New Tag", "",
	  "The name of a tag to add: exact and case-sensitive, so \"Coin\" and "
	  "\"coin\" are two tags.",
	  "", "scenes#scene-files" },
	{ "Tags/Add", "",
	  "Adds the tag typed above. A tag the entity already has is not added twice.",
	  "", "scenes#scene-files" },
	{ "Tags/Remove", "",
	  "Takes this tag off the entity.",
	  "", "scenes#scene-files" },
	{ "Mobility/Static", "",
	  "This entity never moves, scripts or reparents, so it may be cooked into "
	  "flat render/physics data at export and at startup. Click to make it "
	  "Movable. Static on an entity that still carries a script, an animator or "
	  "a dynamic body does not cook it either way; the analysis reports the "
	  "contradiction instead. Without a choice of its own, an entity shows "
	  "Static when nothing about it blocks cooking.",
	  "", "rendering#performance" },
	{ "Mobility/Movable", "",
	  "Keeps this entity a full entity, never cooked — use it to pin an entity "
	  "that is still changed from outside the paths cooking watches (code that "
	  "writes the transform directly, for instance). Click to make it Static.",
	  "", "rendering#performance" },
	{ "Save State/Enabled", "",
	  "Include this entity in savegames. Off, it is whatever the scene file says "
	  "every time the game is loaded.",
	  "", "scenes#scene-files" },
	{ "Save State/Transform", "",
	  "Remember where this entity ended up. For anything the player moves or "
	  "that moves itself.",
	  "", "scenes#scene-files" },
	{ "Save State/Visibility", "",
	  "Remember whether it was visible — a door that was opened, a pickup that "
	  "was taken.",
	  "", "scenes#scene-files" },
	{ "Save State/Script Variables", "",
	  "Remember the variables of this entity's HorizonCode class that are ticked "
	  "Save Game in the class. Which ones travel is decided there, per variable; "
	  "this box only says whether they do for this entity. A variable the class "
	  "no longer has is skipped when loading, one the save does not have keeps "
	  "its value. Lua and Python scripts are not captured — keep their state in "
	  "the save's own fields (save.set / save.get).",
	  "", "scenes#scene-files" },
	{ "UI Canvas/Active", "",
	  "Off hides the whole canvas and everything on it, and it stops receiving "
	  "clicks.",
	  "", "ui#entity-ui" },
	{ "Environment/Auto-Advance", "",
	  "Let the moon phase move with the days on its own.", "", "rendering#sky" },
	// ── Details: the actions inside a component ──────────────────────────────
	// Buttons rather than values, and the earlier pass counted only values —
	// which is why these were missing while every row above them was covered.
	{ "Component/Remove Component", "Remove Component",
	  "Takes this component off the entity. What it drove stops: a Mesh removed "
	  "leaves the entity in the scene with nothing to draw.",
	  "", "editor#details" },
	{ "Component/Copy Component", "Copy Component",
	  "Puts this component, with every one of its values, on the clipboard as "
	  "text. Paste it onto another entity through its Add Component menu, or "
	  "onto the same component there with Paste Component Values. It is plain "
	  "text, so it also travels between two editors and into a chat message.",
	  "", "editor#details" },
	{ "Component/Paste Component Values", "Paste Component Values",
	  "Overwrites every value of this component with the copy on the clipboard. "
	  "Only offered while the clipboard holds a component of this same kind. "
	  "Undo brings the old values back.",
	  "", "editor#details" },
	{ "Component/Reset to Default", "Reset to Default",
	  "Puts every value of this component back to what a freshly added one has. "
	  "Authored data goes with the values: a terrain loses its sculpting and "
	  "painting, a nav mesh its bake, a foliage layer its placements. One undo "
	  "step brings all of it back.",
	  "", "editor#details" },
	{ "Nav Mesh/Bake", "",
	  "Walks the scene's static geometry and builds the walkable surface from "
	  "it. Nothing can path until this has run, and it has to run again after "
	  "the level's shape changes.",
	  "", "systems#navigation" },
	{ "Nav Agent/Go", "",
	  "Sends the agent to the target position now, from the editor — the way to "
	  "check a nav mesh without entering play mode. It is a test button and "
	  "nothing more: the packaged game has no Details panel, so what sends an "
	  "agent off there is Auto Start above, or Move To from a script.",
	  "", "systems#navigation" },
	{ "Nav Agent/Stop", "",
	  "Drops the current path and leaves the agent where it is.",
	  "", "systems#navigation" },
	{ "Material/+ Texture Slot", "",
	  "Adds a texture slot to this entity's material override. The material's "
	  "graph decides what a slot is used for; this only fills one in per entity.",
	  "", "materials#parameters" },
	{ "Material/Reset to material default", "",
	  "Drops this entity's override of the parameter and goes back to what the "
	  "material asset itself says.",
	  "", "materials#parameters" },
	{ "Terrain/Set for 4 m tiles", "",
	  "Sets the texture tiling so one repeat covers four metres of ground, "
	  "computed from this terrain's size — the usual starting point, instead of "
	  "one texture stretched over the whole landscape.",
	  "", "scenes#terrain" },
	{ "LOD/+ Level", "",
	  "Adds a detail level: a cheaper mesh and the distance from which it takes "
	  "over.",
	  "", "rendering#performance" },
	{ "LOD/Generate LODs", "",
	  "Makes simpler versions of this entity's mesh, kept inside the mesh's own "
	  "asset, and replaces the levels here with them: LOD 0 stays the "
	  "mesh itself, each further level shows from the distance where its error "
	  "shrinks to the pixel error you choose, scaled by the entity's size. Undo "
	  "takes the levels here back; the mesh keeps its new versions.",
	  "", "rendering#performance" },
	{ "UI Canvas/Screen Space", "",
	  "The canvas is drawn flat on the screen, at the same size wherever the "
	  "camera is — a HUD, a menu.",
	  "", "ui#runtime" },
	{ "UI Canvas/World Space", "",
	  "The canvas stands in the world as a surface you can walk up to and view "
	  "from an angle — a terminal, a sign.",
	  "", "ui#entity-ui" },

	// ── The menu bar ─────────────────────────────────────────────────────────
	// Each menu pushes its own name as the scope, so these are keyed by the
	// label the row carries. A menu is the densest place in the editor where a
	// verb does more than the word says — "Save All" is the example everyone
	// meets first.
	{ "File/New Project", "",
	  "Creates a project folder with its content tree, settings and a first "
	  "scene, from a template. The editor then opens it — the current project is "
	  "closed, after asking about anything unsaved.",
	  "Ctrl+N", "editor#project-hub" },
	{ "File/Open Project", "",
	  "Opens a .heproj from disk. Everything in the editor belongs to a project: "
	  "the content tree, the settings, the layout.",
	  "Ctrl+O", "editor#project-hub" },
	{ "File/Recent Projects", "",
	  "The projects opened on this machine, newest first — the Project Hub's "
	  "list, without going back to the hub. Opening one closes the current "
	  "project, after asking about anything unsaved. A project whose file has "
	  "moved is listed greyed out.",
	  "", "editor#project-hub" },
	{ "File/Import Asset...", "",
	  "Brings a file from outside into the project — meshes, textures, audio, "
	  "fonts — converting it on the way in. The same import as Assets » Import "
	  "Asset, offered here too because File is where a newcomer looks for it.",
	  "", "editor#content-browser" },
	{ "File/Close Project", "",
	  "Returns to the Project Hub. Tabs, scene and undo history end with the "
	  "project — the next one starts clean.",
	  "Ctrl+W", "editor#project-hub" },
	{ "File/New Scene", "",
	  "Replaces what is open with an empty scene. The old one is not deleted, "
	  "only closed, and you are asked about unsaved changes first.",
	  "", "scenes#scene-files" },
	{ "File/Open Scene...", "",
	  "Loads a scene from the project, replacing the open one.",
	  "", "scenes#scene-files" },
	{ "File/Add Scene Additive...", "",
	  "Loads a second scene ALONGSIDE the open one, at an offset — the editor "
	  "side of zone streaming. Both are live at once; the additive one keeps its "
	  "own file.",
	  "", "scenes#streaming" },
	{ "File/Save All", "",
	  "Writes every unsaved asset — open tabs and closed ones that still hold "
	  "edits — and then the scene. Saving the scene alone leaves a changed "
	  "material or graph on disk as it was.",
	  "Ctrl+Shift+S", "editor#menus" },
	{ "File/Save Scene As...", "",
	  "Writes the scene to a new file and continues in that one. The original "
	  "stays on disk as it was.",
	  "Ctrl+Alt+S", "scenes#scene-files" },
	{ "File/Exit", "",
	  "Closes the editor, asking about anything unsaved first — including asset "
	  "tabs, which the scene's own saved state says nothing about.",
	  "", "editor#menus" },
	{ "Edit/Duplicate", "",
	  "Copies every selected entity with all its components and children, next "
	  "to the original. The copies become the selection; one undo removes them "
	  "all.",
	  "Ctrl+D", "editor#outliner" },
	{ "Edit/Select All", "",
	  "Selects every entity the Outliner lists, children included; the sun, the "
	  "moon and a terrain's generated chunks stay out. The entity that was "
	  "active stays active, so the Details panel keeps showing its values. The "
	  "key works when a Scene view, the Outliner or the Details panel was the "
	  "last thing clicked, and not while you type.",
	  "Ctrl+A", "editor#outliner" },
	{ "Edit/Deselect All", "",
	  "Empties the selection. Esc does the same from a Scene view, the Outliner "
	  "or the Details panel, but only when it has nothing else to do: an open "
	  "menu or list, a field being typed into, a dialog and a fly-look in the "
	  "viewport each take the Esc first, and the next press clears.",
	  "Esc", "editor#outliner" },
	{ "Edit/Preferences", "",
	  "Opens the settings as an editor tab: appearance, input, renderer, "
	  "collaboration, tools, and the open project's own pages (Project, World, "
	  "Online), which are saved in the project and not on this machine.",
	  "Ctrl+,", "editor#preferences" },
	{ "View/Toggle Fullscreen", "",
	  "Fills the screen with the editor window. On a Mac the View menu's own "
	  "system entry is the reliable one — the key is usually claimed before the "
	  "editor sees it.",
	  "F11", "editor#layout" },
	{ "Window/Reset Layout", "",
	  "Puts every panel back where it started. The escape hatch for a layout "
	  "that ended up with a panel dragged somewhere it cannot be reached.",
	  "", "editor#layout" },
	{ "Window/Performance Profiler", "",
	  "Where the frame time goes: a live CPU and GPU readout, and captures that "
	  "break one frame down pass by pass.",
	  "", "editor#profiler" },
	{ "Window/Collaboration", "",
	  "Host or join a live editing session — several people in one scene, with "
	  "locks so two of you cannot edit the same thing.",
	  "", "collaboration#overview" },
	{ "Window/Team", "",
	  "Your team on the team server: who is in it and who is online, the "
	  "sessions they host, and Invite, Join or Decline. Admins add and remove "
	  "members here.",
	  "", "collaboration" },
	{ "Window/Source Control", "",
	  "The repository: what changed, what to commit, what the others have "
	  "pushed. Large assets included.",
	  "", "editor#layout" },
	{ "Window/Console", "",
	  "Everything the engine logged this session. The first place to look when "
	  "something did not happen.",
	  "Ctrl+`", "advanced#diagnostics" },
	{ "Window/Undo History", "",
	  "Every step Undo can still take back, as a list with the current state "
	  "marked. Click a row to jump straight there — several steps in one go, "
	  "forwards or backwards.",
	  "", "editor#menus" },
	{ "Window/Watch", "",
	  "What a HorizonCode graph stopped at a breakpoint is holding: the event's "
	  "argument, the function it is inside of with its inputs and locals, the "
	  "object's variables, and what the nodes before the stop produced. Opens "
	  "by itself when a run stops; while nothing is stopped it shows the Game "
	  "Instance's variables live.",
	  "", "horizoncode#debugging" },
	{ "Window/Stamp Heightmap", "",
	  "Opens the tab that makes the heightmap of a Landscape Stamp: generate a landform, or sketch roughly and let "
	  "Naturalize turn the sketch into ground that looks grown, then erode and filter. A test landscape beside the "
	  "picture shows the result in 3D; with Live Preview the real landscape follows too.",
	  "", "editor#landscape-mode" },
	{ "Landscape Stamp/Edit Heightmap...", "",
	  "Opens the Stamp Heightmap tab with this stamp's heightmap file in it. Without a file the tab keeps its picture; "
	  "Assign to Selected Stamp there gives it to this stamp.",
	  "", "scenes#terrain" },
	{ "Tile Landscape/Edit Heightmap...", "",
	  "Opens the Stamp Heightmap tab with the Stamp tool's heightmap file in it.",
	  "", "editor#landscape-mode" },
	// ── Stamp Heightmap ──────────────────────────────────────────────────────
	{ "Stamp Heightmap/Tool", "",
	  "Raise and Lower add or take height under the brush, Smooth evens it out, Flatten pulls it to Start Height. Line: "
	  "drag from one point to another, the ground along it is pulled to a height that runs from Start Height to End "
	  "Height (a ridge, a wall, a road, a valley; a click is a dot). Transition: drag a direction, the whole picture runs "
	  "from Start Height to End Height along it. Select and Deselect paint the selection that Generate and the filters "
	  "are limited to. A rough sketch is enough: Naturalize works it out.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Redo Step", "",
	  "Brings back the step Undo Step took away.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Landform", "",
	  "What Generate makes: rolling hills, a single mountain, a mountain range of ridges, a plateau with a steep edge, "
	  "a crater, a volcano with its crater, dunes with a long windward and a short lee side, or an island.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Blend", "",
	  "How the generated landform meets what is in the picture: replace it, add to it, subtract from it, or keep the "
	  "higher (Lighten) or the lower (Darken) of the two.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Seed", "",
	  "The number the landform, Naturalize and Erode take their randomness from. The same seed gives the same result, "
	  "another seed a sibling of it.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Feature Size", "",
	  "Size of the largest features as a share of the picture: small for many hills, large for one broad form.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Octaves", "",
	  "How many times the features repeat at half the size on top of each other. More gives finer detail.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Roughness", "",
	  "How much each finer octave keeps of the one above: low is soft, high is craggy.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Warp", "",
	  "Bends the form with slow noise, so nothing in it stays straight or perfectly round.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Peak Height", "",
	  "The height of the landform's highest point, from 0 to 1 (the stamp's full height).",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Generate", "",
	  "Makes the landform with the settings above. With a selection only inside it, blended over its soft edge, so one "
	  "region can be made again while the rest stays.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/New Seed", "",
	  "Counts the seed up and generates again: another variant of the same landform, in the selection when there is one.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Smoothing", "",
	  "How much of the hand Naturalize takes out of the sketch before it works: the blur radius as a share of the picture.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Relief", "",
	  "How much ridged detail Naturalize lays over the sketch. It grows with the height: plains stay calm, heights get crags.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Erosion", "",
	  "How strongly water and gravity work on the result of Naturalize: channels, fans and slopes that have slid.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Naturalize Sketch", "",
	  "Turns what is in the picture into ground that looks grown rather than drawn: brush marks are blurred away, outlines "
	  "bent, ridged relief added and the result eroded. Sketch where it is high and how high, roughly; this does the rest. "
	  "Works in the selection when there is one.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Water", "",
	  "How many drops Erode lets run downhill. Each takes ground where it is fast and lays it down where it slows.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Gravity Passes", "",
	  "How often Erode lets slopes steeper than the angle of repose slide to the neighbour below. More passes, gentler slopes.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Erode", "",
	  "Runs water and gravity over the picture (or the selection). A large picture takes a moment.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Blur Radius", "",
	  "How far Blur spreads each height, in pixels of the picture.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Blur", "",
	  "Softens the picture (or the selection).",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Terrace Steps", "",
	  "How many levels Terrace cuts the heights into.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Terrace Sharpness", "",
	  "From 0 (the ground as it is) to 1 (flat treads with short risers).",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Terrace", "",
	  "Cuts the picture (or the selection) into steps, as on rice terraces or layered rock.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Edge Fade Width", "",
	  "How far in from the border Fade Edges reaches, as a share of half the picture.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Fade Edges", "",
	  "Fades the picture to nothing toward its border, so the stamp meets the landscape without a rim.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Normalize", "",
	  "Stretches the heights so the lowest becomes 0 and the highest 1: the stamp uses its whole height.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Invert", "",
	  "Turns high into low and low into high, in the selection when there is one.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Clear Selection", "",
	  "Drops the selection: Generate and the filters work on the whole picture again.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Invert Selection", "",
	  "Selects what was not selected and the other way round.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Feather Selection", "",
	  "Softens the selection's edge by half the brush radius, so what is made inside it blends into the rest.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Test Size", "",
	  "Edge of the test landscape beside the picture, in metres. Set it to the stamp's size to judge slopes as they will be.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Test Height", "",
	  "What white is on the test landscape, in metres. Set it to the stamp's height.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Time of Day", "",
	  "Where the sun stands over the test landscape. A low sun shows relief best.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Radius", "",
	  "Half the width of the brush or the line, in pixels of the picture. The stroke fades out toward it.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Strength", "",
	  "How fast the brush works, and how far a line or a transition replaces what is there: 1 sets the height, less blends.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Start Height", "",
	  "The height where a line or a transition begins, from 0 (black, nothing added) to 1 (white, the stamp's full height). Fill uses it too.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/End Height", "",
	  "The height where a line or a transition ends. The same as Start Height gives a level line.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Undo Step", "",
	  "Takes back the last stroke, generator, filter, New, Fill or Load. Up to 16 steps.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/New Picture", "",
	  "Starts a black picture at the size picked. The stamp stretches it over its footprint, so more pixels give finer detail.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/128 x 128", "",
	  "A small picture: fast, for a simple form.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/256 x 256", "",
	  "The usual size for one hill or one mountain.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/512 x 512", "",
	  "For a stamp with fine relief or a large footprint.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/1024 x 1024", "",
	  "The finest picture. Erode and Naturalize take a moment at this size.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Brush", "",
	  "Whether a stroke in the Select mode adds to the selection or takes away from it.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Ground Colours", "",
	  "Colours the test landscape as ground: grass low, soil above, rock where it is steep, snow on top. Off shows it in "
	  "one even grey, to judge the form alone.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Brightness", "",
	  "How bright the ground of the test landscape is. Turn it down when the relief burns out in the sun; the sky behind "
	  "it keeps its own brightness.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Clouds", "",
	  "How overcast the sky over the test landscape is. More clouds dim the sun and soften the shadows.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Frame Test Landscape", "",
	  "Puts the whole test landscape back in view. F does the same while the mouse is over it.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Fill", "",
	  "Sets the whole picture to Start Height.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Name", "",
	  "The file's name: the picture is saved as Heightmaps/<Name>.pgm in the project's folder, at 16 bits.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Save", "",
	  "Writes the picture to its file. Stamps that use the file show it at once.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Open", "",
	  "Reads the file of the name above (Heightmaps/<Name>.pgm) into the editor to go on working on it.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Live Preview", "",
	  "Once the picture has been saved or loaded, every stroke is written to the file and the stamps that use it follow "
	  "on the landscape while you paint. Changing the name stops it until the next Save.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Assign to Selected Stamp", "",
	  "Saves the picture and makes it the heightmap file of the selected Landscape Stamp entity.",
	  "", "editor#landscape-mode" },
	{ "Stamp Heightmap/Use in Stamp Tool", "",
	  "Saves the picture and makes it the heightmap file of the Landscape mode's Stamp tool: the next click on the "
	  "landscape places a stamp with it.",
	  "", "editor#landscape-mode" },
	{ "Window/Task Board", "",
	  "Opens the Planner on its Tasks database: the project's to-do list, with a "
	  "status and a priority per task, linked to the assets, entities, scenes and "
	  "panels it is about. Kept in Config/TaskBoard.json, so it travels with the "
	  "project through source control and the whole team sees the same list.",
	  "", "editor#menus" },
	{ "View/View Mode", "",
	  "How the Scene window draws the whole scene: Lit, Unlit, Wireframe, or "
	  "one channel of the G-buffer. The same picker as the toolbar's View Mode "
	  "cell — a menu row for it, with the keys printed.",
	  "", "editor#viewport" },
	{ "View/Show", "",
	  "The overlays the editor draws over the scene — grid, icons, colliders, "
	  "navmesh, guides, stats — one switch each, and Show All / Hide All. The "
	  "same list as the toolbar's Show cell.",
	  "", "editor#viewport" },
	{ "View/Camera", "",
	  "Where the Scene window looks from: the axis views (Top, Front, Right and "
	  "their opposites), Perspective, the Orthographic switch and the camera "
	  "bookmarks. The same picker as the toolbar's View cell and the keypad.",
	  "", "editor#viewport" },
	{ "Window/Landscape Tools", "",
	  "Switches the Scene toolbar to Landscape mode and brings the landscape "
	  "panel forward: it is the Quick Settings panel, which turns into the "
	  "sculpt and paint tools while the mode is on. Pick it again to return "
	  "to View mode.",
	  "", "editor#landscape-mode" },
	// ── Secondary scene viewports ────────────────────────────────────────────
	// Three more panes onto the same level, each with a camera of its own.
	// The picture is the preview pass (base colour, sun or headlight, grid),
	// not the Scene window's renderer — hence the sentence about shadows.
	{ "Window/Scene 2", "",
	  "A second window onto the same level, with its own camera — it opens as a "
	  "Top view, so the floor plan can be lined up while the Scene window stays "
	  "where it is. Navigates like the Scene window (orbit, pan, fly, F, the "
	  "keypad views, the bookmarks). Drawn with the preview renderer: base "
	  "colour and a sun, no shadows or post, and nothing can be picked or moved "
	  "in it. Dock it beside the Scene window and it comes back with the layout.",
	  "", "editor#viewport" },
	{ "Window/Scene 3", "",
	  "A third window onto the level, opening as a Front view. Otherwise the "
	  "same as Scene 2.",
	  "", "editor#viewport" },
	{ "Window/Scene 4", "",
	  "A fourth window onto the level, opening as a Right view. Otherwise the "
	  "same as Scene 2.",
	  "", "editor#viewport" },
	{ "Secondary Viewport/Grid", "",
	  "The ground grid in this pane. Also follows the Scene window's Ground "
	  "Grid show flag — both have to be on.",
	  "", "editor#viewport" },
	{ "Secondary Viewport/Match Scene", "",
	  "Puts this pane's camera exactly where the Scene window's camera is, lens "
	  "included. From there, pick an axis view to swing around the same pivot.",
	  "", "editor#viewport" },
	{ "secondary-viewport.view", "View",
	  "Which way this pane looks — the same picker as the Scene window's, over "
	  "this pane's own camera: Perspective, Top, Bottom, Front, Back, Left, "
	  "Right, the Orthographic switch and the bookmarks.",
	  "", "editor#viewport" },
	{ "Window/Level Script", "",
	  "The HorizonCode graph belonging to THIS scene — where its own events and "
	  "logic live. Opens as a tab.",
	  "", "horizoncode#hosts" },
	{ "Window/Game Instance", "",
	  "The graph that outlives every scene: the app-wide state a level change "
	  "must not reset.",
	  "", "horizoncode#hosts" },
	{ "Window/Planner", "",
	  "Project planning for the game: databases of features, bugs, tasks and "
	  "milestones, shown as a table or as lanes, kept in Config/Planner so they "
	  "travel with the project through source control. Opens as a tab, so the "
	  "content gets the whole window.",
	  "", "editor#menus" },
	// ── The Entity menu ──────────────────────────────────────────────────────
	// The viewport's and the Outliner's right-click verbs with a fixed address.
	// Same actions, same sentences in spirit as "Viewport Menu/…" — written
	// again because a menu row and a context row are read in different places.
	{ "Entity/Create", "",
	  "A new entity at the top of the scene: empty, a cube, a camera with or "
	  "without a rig, a light, a rope, a trail. The same list the Outliner's "
	  "right-click menu offers; the new entity becomes the selection.",
	  "", "editor#outliner" },
	{ "Entity/Focus Selected", "",
	  "Moves the Scene camera so the selection fills the view. Also F while "
	  "the pointer is over the viewport.",
	  "F", "editor#viewport" },
	{ "Entity/Snap to Ground", "",
	  "Drops every selected entity onto whatever scene surface lies beneath it "
	  "— its own subtree excluded — so a placed object stops floating.",
	  "End", "editor#viewport" },
	{ "Entity/Hide Selected", "",
	  "Hides the selection in the editor view. An editor-only switch — the "
	  "packaged game does not read it; Show All brings everything back.",
	  "H", "editor#viewport" },
	{ "Entity/Isolate Selected", "",
	  "Hides everything except the selection, for working on one thing in a "
	  "crowded scene. Show All undoes it.",
	  "Shift+H", "editor#viewport" },
	{ "Entity/Show All", "",
	  "Reveals every entity hidden with Hide or Isolate.",
	  "Alt+H", "editor#viewport" },
	{ "Entity/Group", "",
	  "Parents the selection under a new empty entity, keeping every world "
	  "pose where it is. Built-ins like the sun cannot be grouped.",
	  "Ctrl+G", "editor#outliner" },
	{ "Entity/Ungroup", "",
	  "Dissolves the selected group: its children move up to its parent, "
	  "keeping their world pose, and the empty group is removed.",
	  "Shift+G", "editor#outliner" },
	{ "Entity/Lock", "",
	  "Locks the selection against being picked or moved in the viewport. The "
	  "Outliner still selects it, and the padlock on its row shows the state.",
	  "", "editor#outliner" },
	{ "Entity/Unlock", "",
	  "Lets a locked selection be picked and moved again.",
	  "", "editor#outliner" },
	{ "Entity/Save as Prefab", "",
	  "Writes the selected entity and everything under it to Content/Prefabs "
	  "as a reusable asset. The entity stays in the scene; dropping the prefab "
	  "from the Content Browser makes another copy.",
	  "", "editor#outliner" },

	// ── The Play menu ────────────────────────────────────────────────────────
	// The toolbar's transport as rows: the same verbs, the same gates
	// (ViewportToolbar.cpp), with their keys printed. The labels follow the
	// state, so every spelling has its entry.
	{ "Play/Play", "",
	  "Starts the scene: physics, scripts, animation and the game camera, on a "
	  "throwaway copy of the world. Stop puts the editor's copy back — nothing "
	  "changed during play survives it.",
	  "Ctrl+P", "editor#play-mode" },
	{ "Play/Stop", "",
	  "Ends the play session and restores the scene as it was before Play. "
	  "Anything moved, spawned or edited while playing is discarded.",
	  "Ctrl+P", "editor#play-mode" },
	{ "Play/Restart Preview", "",
	  "An application has no play mode: its interface is always live. This "
	  "restarts that preview from the Game Instance's OnInit.",
	  "Ctrl+P", "editor#play-mode" },
	{ "Play/Pause", "",
	  "Freezes the world tick — physics, scripts, animation, particles — while "
	  "the viewport keeps drawing. Does not touch the game's own time scale.",
	  "Ctrl+Shift+P", "editor#play-mode" },
	{ "Play/Resume", "",
	  "Lets the paused world tick again.",
	  "Ctrl+Shift+P", "editor#play-mode" },
	{ "Play/Continue", "",
	  "A HorizonCode run is stopped at a breakpoint: runs it on, then lets the "
	  "world tick. The Watch window shows what it was holding.",
	  "Ctrl+Shift+P", "horizoncode#debugging" },
	{ "Play/Step Frame", "",
	  "Advances the paused world by exactly one frame, then pauses again — for "
	  "watching a collision or an animation one tick at a time.",
	  "Ctrl+Alt+P", "editor#play-mode" },
	{ "Play/Step Node", "",
	  "With a HorizonCode run stopped at a breakpoint: runs the stopped node "
	  "and stops at the next one.",
	  "", "horizoncode#debugging" },
	{ "Assets/Create Asset...", "",
	  "Opens the Content Browser's create menu at the folder it is showing — "
	  "scenes, widgets, gameplay classes, materials, data types, a folder. The "
	  "same menu a right-click on the browser's empty space opens.",
	  "", "editor#content-browser" },
	{ "Assets/Import Asset...", "",
	  "Brings a file from outside into the project — meshes (glTF/GLB, FBX, OBJ, "
	  "COLLADA, Blender up to 3.4), textures, audio, fonts — converting it to the engine's own format "
	  "on the way in.",
	  "", "editor#content-browser" },
	{ "Assets/Refresh Assets", "",
	  "Re-walks the content tree. What makes a file dropped in from the Finder "
	  "appear without restarting the editor.",
	  "", "editor#content-browser" },
	{ "Assets/Publish Engine Content to Server...", "",
	  "Uploads the engine-wide content library to the shared server. Only for "
	  "maintainers of that library — a project's own assets are not touched.",
	  "", "editor#engine-content" },
	{ "Assets/Rebuild Manifest from Server...", "",
	  "Rebuilds the engine library's index from what is actually on the server. "
	  "The repair path for a manifest that no longer matches.",
	  "", "editor#engine-content" },
	{ "Build/Export Project...", "",
	  "Packages the project as a standalone game: cooked assets, the runtime, "
	  "and a config beside it. The export profile decides platform and packing.",
	  "", "export#overview" },
	{ "Build/Show Last Build Log", "",
	  "Reopens the Build window on the last export or game-logic build. Click a "
	  "ring to read that step's log — Package lists every asset that went into "
	  "the pak. Greyed until something has been built in this session.",
	  "", "export#overview" },
	{ "Build/Build and Reload Game Logic", "",
	  "Compiles this project's Source/ folder into its native GameLogic library "
	  "and swaps it into a running preview: the play session keeps going, with "
	  "the new code in it. Outside play mode it only builds, and the module is "
	  "what the next Play loads. Only for C++ projects — anything else scripts "
	  "its gameplay in a language that needs no compiler.",
	  "", "scripting#cpp" },
	{ "Help/Documentation", "",
	  "This manual, inside the editor. The reference half is generated from the "
	  "editor itself, so it describes the build you are running.",
	  "F1", "editor#menus" },
	{ "Help/Search the Documentation...", "",
	  "Opens the manual with the search box focused — the fastest route when you "
	  "know a word but not a page.",
	  "Ctrl+F1", "editor#menus" },
	{ "Help/Documentation (Website)", "",
	  "The same manual in a browser: shareable, always current, and the only "
	  "version with the pictures at full size.",
	  "", "editor#menus" },
	{ "Help/Interactive Tutorial", "",
	  "A guided tour through the editor in a sandbox project it creates for you. "
	  "It watches what you do rather than telling you to press Next.",
	  "", "getting-started#first-project" },
	{ "Help/Report Issue...", "",
	  "Opens a pre-filled issue on the project's tracker, with the version, the "
	  "platform and the recent log already in it.",
	  "", "editor#notifications" },
	{ "Help/Check for Updates...", "",
	  "Asks the update server whether a newer editor is out, downloads it for "
	  "this platform and checks it byte for byte. Installing restarts the editor "
	  "after the usual question about unsaved changes, and reopens the project.",
	  "", "editor#menus" },
	{ "Help/About", "",
	  "Which version this is — the number to quote in a bug report.",
	  "", "editor#menus" },
	{ "Help/Website", "",
	  "horizoncreations.dev: releases, the roadmap and the devlog.",
	  "", "editor#menus" },

	// ── The viewport's options popup ─────────────────────────────────────────
	{ "Viewport Options/Snapping", "",
	  "Constrain dragging, so pieces line up exactly instead of nearly. A move "
	  "snaps to whichever of the three targets below is chosen; a rotate or "
	  "scale always goes in the fixed steps, because a metre, a degree and a "
	  "factor are not the same number.",
	  "", "editor#viewport" },
	{ "Viewport Options/Snap to grid", "",
	  "A move goes in fixed steps of the Move increment. The one to use for "
	  "modular pieces that are built to a size.",
	  "", "editor#viewport" },
	{ "Viewport Options/Snap to surface", "",
	  "A move lands the object on whatever scene surface lies under it as you "
	  "drag: the floor, a table, the terrain. The object itself is looked "
	  "through, so it can never rest on its own back.",
	  "", "editor#viewport" },
	{ "Viewport Options/Snap to vertex", "",
	  "A move puts the object's pivot on the nearest corner of another mesh, "
	  "when one is within the vertex radius on screen; otherwise it moves "
	  "freely. For butting pieces up against each other exactly. The landscape "
	  "is left out, it has a vertex every metre and no corner anyone means.",
	  "", "editor#viewport" },
	{ "Viewport Options/Rest on surface", "",
	  "With surface snapping, lift the object so the bottom of what it draws "
	  "sits on the surface, instead of sinking its pivot into it. Off puts the "
	  "pivot itself on the surface, which is what a pivot at the base wants.",
	  "", "editor#viewport" },
	{ "Viewport Options/Vertex radius (px)", "",
	  "How close, in pixels on screen, a corner has to be before vertex "
	  "snapping takes hold.",
	  "", "editor#viewport" },
	{ "Viewport Options/Move (m)", "",
	  "How far one snapped step moves, in metres.", "", "editor#viewport" },
	{ "Viewport Options/Rotate (\xc2\xb0)", "",
	  "How far one snapped step turns, in degrees. 15 gives you the eight "
	  "compass directions.",
	  "", "editor#viewport" },
	{ "Viewport Options/Scale (\xc3\x97)", "",
	  "How much one snapped step scales by.", "", "editor#viewport" },
	{ "Viewport Options/Screen-space rotation ring", "",
	  "The rotate gizmo's outer ring, which turns the object about the axis you "
	  "are looking along. Off by default: it behaves relative to the camera, "
	  "which surprises people mid-drag.",
	  "", "editor#viewport" },
	{ "Viewport Options/Speed", "",
	  "The editor fly camera's speed in units per second. Hold Shift while "
	  "flying for three times this.",
	  "", "editor#viewport" },

	// ── The viewport's Show popup ────────────────────────────────────────────
	// One switch per overlay the editor draws over the scene. All of it is
	// editor furniture: the game never draws any of it, and none of it is
	// saved with the scene — the switches are remembered with the editor.
	{ "Viewport Show/Ground Grid", "",
	  "The reference grid under the scene. Off while playing either way.",
	  "", "editor#viewport" },
	{ "Viewport Show/Editor Icons", "",
	  "The symbols standing in for lights, cameras and audio sources, which "
	  "have no mesh of their own. A light's symbol wears the light's colour. "
	  "With them off those entities are still there "
	  "and still selectable in the Outliner — but not by clicking in the scene, "
	  "since there is nothing to click.",
	  "", "editor#viewport" },
	{ "Viewport Show/Selection", "",
	  "The amber box on each selected entity, and what a selected light or "
	  "camera reaches: a point light's range as a sphere, a spot light's cone, "
	  "a camera's view frustum (blue). Only for what is selected, so a scene "
	  "full of lights is not a scene full of spheres. Off is for judging a "
	  "scene without the marker over the thing you are looking at; the gizmo "
	  "stays.",
	  "", "editor#viewport" },
	{ "Viewport Show/Colliders", "",
	  "Collider wireframes for every entity that has one: cyan for solid, "
	  "magenta for triggers. The way to see a box that is bigger than its mesh.",
	  "", "editor#viewport" },
	{ "Viewport Show/Joints", "",
	  "Joint lines between the two bodies of every joint, with their anchors "
	  "and hinge arcs — a line that does not go where you thought is the usual "
	  "joint bug.",
	  "", "editor#viewport" },
	{ "Viewport Show/NavMesh", "",
	  "The baked NavMesh polygons. Each NavMesh component has its own Show "
	  "Debug Mesh switch as well; this one is over all of them at once.",
	  "", "editor#viewport" },
	{ "Viewport Show/Guides", "",
	  "The authoring handles of the SELECTED entity: a rope's or trail's control "
	  "points, an animated figure's root-motion path and its look-at aim.",
	  "", "editor#viewport" },
	{ "Viewport Show/Script Debug", "",
	  "The lines, boxes and spheres a script or HorizonCode graph draws through "
	  "Core.Debug.drawLine / drawBox / drawSphere. They keep ageing while hidden, so "
	  "switching them back on shows only what is still alive.",
	  "", "editor#viewport" },
	{ "Viewport Show/Collaborators", "",
	  "Where the other people in a collaboration session are and what they have "
	  "selected: their rings and boxes in the scene, and their name tags over it. "
	  "Also the screenshot cameras of connected MCP clients (Remote Control): a "
	  "frustum in the scene and an MCP #n tag over it, one per client.",
	  "", "editor#viewport" },
	{ "Viewport Show/Streaming Cells", "",
	  "For a scene split into streaming cells: their squares on the ground and "
	  "two rings around the camera. Green squares lie within the load radius, the "
	  "game builds them from here; orange ones within the unload radius, it keeps "
	  "them once built; grey ones it drops. The rings are the two radii. Nothing "
	  "shows for a scene without cells. The numbers are in the profiler's "
	  "Streaming tab.",
	  "", "editor#viewport" },
	{ "Viewport Show/Landscape Tiles", "",
	  "For a world-scale tile landscape: one square per tile around the camera, "
	  "lying on the ground. Green tiles are in memory, yellow ones are loading, "
	  "blue ones lie within the keep radius but are not loaded, red ones were "
	  "just dropped, grey ones lie beyond the keep radius. The two rings are the "
	  "load and keep radius. Off by default. The numbers, the memory budget and "
	  "the HLOD are in the profiler's Streaming tab.",
	  "", "editor#viewport" },
	{ "Viewport Show/Stats", "",
	  "The frame's counters in the corner of the viewport: frame rate and frame "
	  "time, draw calls, triangles, visible objects out of all of them, and GPU "
	  "time and video memory where the backend can measure them. The same "
	  "numbers the profiler shows, read off the last frame. Off by default.",
	  "", "editor#viewport" },
	{ "Viewport Show/Show All Overlays", "",
	  "Switches every overlay back to its default — on for all of them except "
	  "Stats and Landscape Tiles, which are diagnostics rather than part of the "
	  "scene.",
	  "", "editor#viewport" },
	{ "Viewport Show/Hide All Overlays", "",
	  "Switches every overlay off — the scene and nothing else, for a moment.",
	  "", "editor#viewport" },

	// ── The viewport's right-click menu ──────────────────────────────────────
	// Opens on a right-click that did not become a fly-look (press and release
	// without moving), or on the Menu key / Shift+F10 over the scene. What it
	// acts on is the selection, settled the way the Outliner's menu settles it:
	// a click on something outside the selection selects it first.
	{ "Viewport Menu/Focus Selected", "",
	  "Moves the camera so the selected entity and everything under it fills "
	  "the view.",
	  "F", "editor#viewport" },
	{ "Viewport Menu/Snap to Ground", "",
	  "Drops each selected object straight down onto whatever is beneath it, "
	  "the floor, a table, the terrain, so the bottom of what it draws rests "
	  "there. An object hovering above the ground lands; one sunk into it is "
	  "raised. Nothing beneath it, nothing happens.",
	  "End", "editor#viewport" },
	{ "Viewport Menu/Hide Selected", "",
	  "Hides every selected entity with everything under it — the same switch "
	  "as the eye in the Outliner, which is also where a hidden entity can be "
	  "found again. Saved with the scene, like the eye; undo puts it back.",
	  "H", "editor#viewport" },
	{ "Viewport Menu/Isolate Selected", "",
	  "Hides everything EXCEPT the selection, for looking at one thing without "
	  "the rest of the level in the way. The sun and moon stay. Show All brings "
	  "the rest back.",
	  "Shift+H", "editor#viewport" },
	{ "Viewport Menu/Show All", "",
	  "Shows every hidden entity in the scene again — after Hide, Isolate or "
	  "the Outliner's eye.",
	  "Alt+H", "editor#viewport" },
	{ "Viewport Menu/Group", "",
	  "Puts the selected entities under one new, empty Group entity placed at "
	  "their centre, so they move, rotate and scale as one. Nothing moves on "
	  "screen. The group is an ordinary entity: rename it, add to it, drag "
	  "things out of it in the Outliner.",
	  "Ctrl+G", "editor#viewport" },
	{ "Viewport Menu/Ungroup", "",
	  "Takes the children of the selected entity out from under it, keeps them "
	  "where they stand, and deletes the emptied parent. The reverse of Group; "
	  "it also flattens any other parent you ask it to.",
	  "Shift+G", "editor#viewport" },
	{ "Viewport Menu/Lock", "",
	  "Locks every selected entity: the viewport's click, selection frame and "
	  "gizmo leave them alone, so the floor stops catching clicks meant for the "
	  "prop on it. The Outliner still selects them.",
	  "", "editor#viewport" },
	{ "Viewport Menu/Unlock", "",
	  "Unlocks every selected entity, so the viewport can pick and move them "
	  "again.",
	  "", "editor#viewport" },
	{ "Viewport Menu/Duplicate", "",
	  "A copy of the selection beside the original, selected and ready to move.",
	  "Ctrl+D", "editor#viewport" },

	// ── The viewport's view picker ───────────────────────────────────────────
	// Each axis view is orthographic: parallel lines stay parallel, the far
	// wall is as tall as the near one, which is what lining things up needs.
	{ "Viewport View/Perspective", "",
	  "Back to a lens: things further away look smaller. Keeps the current "
	  "heading, so from a Top view this gives a perspective look from straight "
	  "above.",
	  "Num 5", "editor#viewport" },
	{ "Viewport View/Top", "",
	  "Straight down, without perspective: a map of the scene with -Z at the top "
	  "and X to the right. The view for laying out a floor plan.",
	  "Num 7", "editor#viewport" },
	{ "Viewport View/Bottom", "",
	  "Straight up from below, without perspective. Mirrors Top left-to-right, "
	  "as it must to be looking the other way.",
	  "Ctrl+Num 7", "editor#viewport" },
	{ "Viewport View/Front", "",
	  "Along -Z, without perspective: X to the right, Y up. The view for "
	  "checking heights against each other.",
	  "Num 1", "editor#viewport" },
	{ "Viewport View/Back", "",
	  "Along +Z, without perspective — Front seen from the other side.",
	  "Ctrl+Num 1", "editor#viewport" },
	{ "Viewport View/Right", "",
	  "From +X looking toward -X, without perspective: -Z to the right, Y up.",
	  "Num 3", "editor#viewport" },
	{ "Viewport View/Left", "",
	  "From -X looking toward +X, without perspective — Right seen from the "
	  "other side.",
	  "Ctrl+Num 3", "editor#viewport" },
	{ "Viewport View/Orthographic", "",
	  "Drop the lens at the current heading without snapping to an axis. The "
	  "view keeps whatever sits at the orbit pivot the same size when it "
	  "switches; the wheel zooms it the way it dollies the perspective camera. "
	  "Orbiting or flying keeps the projection you chose.",
	  "Num 5", "editor#viewport" },
	// ── Looking through a scene camera ───────────────────────────────────────
	// The Scene window only; the secondary panes have no scene camera to lock.
	{ "Viewport View/Look Through Selected Camera", "",
	  "Shows the scene through the selected camera — its position, heading and "
	  "field of view, the way the game would. Select a Camera entity first. The "
	  "view stays on that camera while you select and move other things, so a "
	  "shot can be framed and dressed at the same time; moving the camera itself "
	  "moves the picture. Flying, orbiting or zooming ends it and carries on from "
	  "the camera's position. Editor icons are hidden while looking through.",
	  "", "cutscenes#look-through" },
	{ "Viewport View/Stop Looking Through Camera", "",
	  "Returns the Scene window to the editor camera, where it was before.",
	  "", "cutscenes#look-through" },
	// ── Camera bookmarks ─────────────────────────────────────────────────────
	// Ten remembered views on the digit keys; the rows are built at run time
	// ("Bookmark 3"), so they ask by key, and the submenu heads are literals.
	{ "Viewport View/Bookmarks", "",
	  "Ten remembered camera views on the digit keys: Ctrl+<digit> remembers "
	  "where the camera is, <digit> jumps back there. A bookmark is the whole "
	  "pose — place, heading, orbit distance and whether the view is "
	  "orthographic — and is shared by every scene pane. Remembered with the "
	  "editor, across projects.",
	  "", "editor#viewport" },
	{ "viewport.bookmark-go", "Go to bookmark",
	  "Jumps the camera to this remembered view. Greyed out until something is "
	  "stored there.",
	  "0-9", "editor#viewport" },
	{ "Viewport View/Set Bookmark", "",
	  "Remembers the current view in one of the ten slots; a slot already in "
	  "use is overwritten.",
	  "", "editor#viewport" },
	{ "viewport.bookmark-set", "Set bookmark",
	  "Stores the camera's current pose here. A tick marks a slot that already "
	  "holds a view.",
	  "Ctrl+0-9", "editor#viewport" },
	{ "Viewport View/Clear Bookmarks", "",
	  "Forgets all ten bookmarks.",
	  "", "editor#viewport" },

	// ── The viewport's view-mode picker ──────────────────────────────────────
	// Lit / Unlit / Wireframe redraw the whole scene; the G-buffer rows show one
	// attachment of the deferred renderer and are greyed out on the forward
	// path, where there is no G-buffer to show.
	{ "Viewport View Mode/Lit", "",
	  "The scene as the game draws it: lights, shadows, sky, fog, post effects.",
	  "Alt+4", "editor#viewport" },
	{ "Viewport View Mode/Unlit", "",
	  "Base colour only — no lights, no shadows, no ambient, no fog. The way to "
	  "see what a texture or a material actually holds, without the lighting "
	  "arguing with it.",
	  "Alt+3", "editor#viewport" },
	{ "Viewport View Mode/Wireframe", "",
	  "The triangle edges of every mesh, unlit. Shows how dense a model is and "
	  "where the LOD switches; the sky and particles stay as they are.",
	  "Alt+2", "editor#viewport" },
	{ "Viewport View Mode/RVT Mip Levels", "",
	  "Unlit, with every landscape drawn from the Runtime Virtual Texture coloured "
	  "by the detail level of the page it reads: red finest (mip 0), then orange, "
	  "yellow, green, cyan, blue, magenta for ever coarser pages. Dark stripes mark "
	  "pixels that want a finer page than the pool holds there, so they show a "
	  "coarser one. Surfaces without RVT stay plain Unlit; with the virtual texture "
	  "off (Preferences > World > Virtual Texture) nothing is coloured.",
	  "", "editor#viewport" },
	{ "Viewport View Mode/Base Color", "",
	  "The G-buffer's base colour, straight from the material. Needs the "
	  "Deferred render path (Preferences > Rendering) — the forward path has "
	  "no G-buffer, which is why this is greyed out there.",
	  "", "editor#viewport" },
	{ "Viewport View Mode/Normals", "",
	  "The G-buffer's world-space normals as colour: +X red, +Y green, +Z blue. "
	  "A normal map that was imported the wrong way round shows up here as a "
	  "surface that lights from the wrong side. Deferred render path only.",
	  "", "editor#viewport" },
	{ "Viewport View Mode/Rough / Spec / Metal", "",
	  "The G-buffer's roughness in red, specular in green and metallic in blue. "
	  "A rough matte wall is red, a chrome sphere blue. Deferred render path "
	  "only.",
	  "", "editor#viewport" },
	{ "Viewport View Mode/Emissive", "",
	  "The G-buffer's emissive colour on its own — what glows, and how much, "
	  "before bloom gets to it. Deferred render path only.",
	  "", "editor#viewport" },
	{ "Viewport View Mode/Virtual Texture", "",
	  "The page map of the Runtime Virtual Texture, drawn unlit. A landscape read "
	  "from pages is coloured by the mip of the page it shows (green is the "
	  "finest, each coarser mip steps round the colour wheel); thin white lines "
	  "are page borders, dark diagonal stripes mark a page that stands in for a "
	  "finer one that is not painted yet, a pale checker marks a painted page "
	  "that is stale and waits to be repainted, and flat black is no page at all. "
	  "Needs the RVT switch on (Preferences > Rendering) and a landscape drawn "
	  "from pages; anything else is shown unlit.",
	  "", "editor#viewport" },

	// ── World Outliner ───────────────────────────────────────────────────────
	{ "World Outliner/Create Child", "",
	  "Creates an entity parented to this one. A child follows its parent's "
	  "transform, which is how a hierarchy is built.",
	  "", "editor#outliner" },
	{ "World Outliner/Duplicate", "",
	  "Copies every selected entity, its components and its children, beside "
	  "the original.",
	  "Ctrl+D", "editor#outliner" },
	{ "World Outliner/Save as Prefab", "",
	  "Saves this entity and everything under it as a reusable asset, so the "
	  "same thing can be dropped into any scene.",
	  "", "scenes#prefabs" },
	{ "World Outliner/Move Up", "",
	  "Moves this entity one place up among its siblings. The order under a "
	  "parent is part of the scene, not just of this list.",
	  "", "editor#outliner" },
	{ "World Outliner/Move Down", "",
	  "Moves this entity one place down among its siblings.",
	  "", "editor#outliner" },
	{ "World Outliner/Sort Children by Name", "",
	  "Puts the entities directly under this one in alphabetical order. "
	  "Deeper levels are left as they are.",
	  "", "editor#outliner" },
	{ "World Outliner/Lock", "",
	  "Locks every selected entity: the viewport's click, selection frame and "
	  "gizmo leave them alone. The padlock on a row does one entity; this does "
	  "the whole selection.",
	  "", "editor#outliner" },
	{ "World Outliner/Unlock", "",
	  "Unlocks every selected entity, so the viewport can pick and move them "
	  "again.",
	  "", "editor#outliner" },

	// ── Content Browser ──────────────────────────────────────────────────────
	{ "Content Browser/Base class", "",
	  "The engine class the new C++ class derives from: Object (plain), Entity (on "
	  "an entity, with collisions), Player Character, Player (a local "
	  "player: input and possession), or Game Instance (the app-wide object). It also writes the class asset the class is used by; the engine "
	  "registers the class from that asset when it builds the game module.",
	  "", "scripting#cpp" },
	{ "Content Browser/Create Asset", "",
	  "Makes a new asset in this folder. What kinds there are is the list below "
	  "it — everything the editor can author itself, as opposed to import.",
	  "", "editor#content-browser" },
	{ "Content Browser/Import", "",
	  "Brings this file into the project as an engine asset. The original is not "
	  "moved; a .hasset beside it records where it came from. Greyed out for an "
	  "FBX/OBJ/COLLADA/Blender file when this build of the editor has no Assimp to read it.",
	  "", "editor#content-browser" },
	{ "Content Browser/Import to Project", "",
	  "For source files inside the engine's own content (a sound, a picture, a "
	  "model) — one, a whole selection, or a folder: copies them into this "
	  "project's Content folder, in the same sub-folders, and imports the copies "
	  "as new assets there. The engine's files are left as they are, and a name "
	  "already taken in the project gets a number instead of being overwritten.",
	  "", "editor#engine-content" },
	{ "Content Browser/Import to Project...", "",
	  "The same as Import to Project, but asks where first: pick a folder of the "
	  "project, optionally name a new one, and say whether the engine's own "
	  "sub-folders are kept underneath.",
	  "", "editor#engine-content" },
	{ "Import to Project/Content", "",
	  "The project's Content root as the target folder. Pick a sub-folder below "
	  "it to import there instead.",
	  "", "editor#engine-content" },
	{ "Import to Project/Import", "",
	  "Copies the listed engine files into the target folder and imports the "
	  "copies as new assets. The engine's own files are left as they are.",
	  "", "editor#engine-content" },
	{ "Import to Project/Keep the engine's folder structure", "",
	  "On: Engine/Audio/click.wav lands in <target>/Audio/. Off: every file goes "
	  "straight into the target folder.",
	  "", "editor#engine-content" },
	{ "Content Browser/Reimport", "",
	  "Reads the source file again and rebuilds the asset from it — after the "
	  "model was changed in the program it came from. A texture keeps its "
	  "color space setting.",
	  "", "editor#content-browser" },
	{ "Content Browser/Generate LODs...", "",
	  "Makes simpler versions of this static mesh, e.g. 100 / 50 / 25 / 10 % of the "
	  "triangles, and keeps them inside the mesh's asset: no extra files in the "
	  "Content Browser. They draw with the mesh's material slots. Every entity that "
	  "shows the mesh switches between them by distance on its own; the Static Mesh "
	  "tab shows each one. Running it again replaces them and keeps their references. "
	  "Old Name_LOD1 files beside the mesh are merged in and removed.",
	  "", "editor#content-browser" },
	{ "Mesh Viewer/LOD", "Detail level",
	  "Which detail level the tab shows. LOD 0 is the mesh itself; the others are "
	  "the simpler versions kept inside this asset, which the game draws from "
	  "further away. The views and the numbers on the left follow the choice; the "
	  "material slots are the mesh's and apply to every level.",
	  "", "editor#content-browser" },
	{ "Mesh Viewer/Generate LODs...", "",
	  "Makes (or remakes) the simpler versions of this mesh inside its asset. "
	  "Existing levels keep their identity, so whatever uses them keeps working.",
	  "", "editor#content-browser" },
	{ "Mesh Viewer/Merge Level Files", "",
	  "This mesh still has its levels as separate Name_LOD1 files from an older "
	  "engine version. Rebuilds them inside the mesh's asset from the mesh itself "
	  "and removes the files. The levels keep their identity, so scenes and foliage "
	  "layers that use them need no change.",
	  "", "editor#content-browser" },
	{ "Content Browser/Color Space...", "",
	  "Says whether the selected textures hold color (sRGB, decoded by the GPU) "
	  "or data such as normals, roughness or masks (linear). Changes the asset "
	  "in place; nothing is re-imported.",
	  "", "editor#content-browser" },
	{ "Content Browser/Texture Color Spaces...", "",
	  "Lists every texture in this folder and below with a guess from its file "
	  "name. The fix for textures imported before the color space setting "
	  "existed, which all read as linear and look washed out.",
	  "", "editor#content-browser" },

	// ── The color space dialog (TextureColourSpaceDialog) ────────────────────
	{ "Texture Color Space/All Color", "",
	  "Ticks every row: all of these textures are color, stored sRGB-encoded.",
	  "", "editor#content-browser" },
	{ "Texture Color Space/All Data", "",
	  "Unticks every row: all of these textures are data (normals, masks, "
	  "roughness and the like) and are sampled as stored.",
	  "", "editor#content-browser" },
	{ "Texture Color Space/Guess from Name", "",
	  "Sets every tick back to what the file name suggests: names ending in "
	  "_normal, _n, _orm, _rough, _metal, _ao, _height or _mask are data, "
	  "everything else is color.",
	  "", "editor#content-browser" },
	{ "Texture Color Space/Keep Current", "",
	  "Sets every tick to what the texture already has, so Apply would change "
	  "nothing. Start here to fix only a few rows by hand.",
	  "", "editor#content-browser" },
	{ "Content Browser/Create Material Instance", "",
	  "A new material that inherits this one and overrides only what you change. "
	  "The way to get twenty variants without twenty graphs.",
	  "", "materials#parameters" },
	{ "Content Browser/Add to Scene", "",
	  "Puts this asset into the open scene as an entity, at the origin, already "
	  "carrying the components it needs.",
	  "", "editor#content-browser" },
	{ "Content Browser/Find References", "",
	  "Everything in the project that points at this asset. What to check before "
	  "deleting or renaming one.",
	  "", "editor#content-browser" },
	{ "Content Browser/Revert to Default", "",
	  "Throws away this project's copy of an engine asset and goes back to the "
	  "one the editor ships.",
	  "", "editor#engine-content" },
	{ "Content Browser/Remove Local Copy", "",
	  "Deletes the downloaded copy of an engine-library asset. It stays "
	  "available and is fetched again when something needs it.",
	  "", "editor#engine-content" },
	{ "Content Browser/Download", "",
	  "Fetches this engine-library asset from the server so it is available "
	  "offline and can be opened.",
	  "", "editor#engine-content" },
	{ "Content Browser/Ask to Edit", "",
	  "Asks the session host to hand you the lock on this asset. In a "
	  "collaboration session only one person may edit a thing at a time.",
	  "", "collaboration#locks" },
	{ "Content Browser/Number them", "",
	  "Renaming several files at once: appends a running number instead of "
	  "giving them all the same name.",
	  "", "editor#content-browser" },
	{ "Content Browser/starting at", "",
	  "The first number of that run.", "", "editor#content-browser" },

	// ── What the Create Asset menu offers ────────────────────────────────────
	{ "New Asset/Scene", "",
	  "A level: entities, their components, and the sky and weather that belong "
	  "to it.",
	  "", "scenes#scene-files" },
	{ "New Asset/UI Widget", "",
	  "A screen — HUD, menu, dialog — laid out in the widget designer, with its "
	  "own graph for what its buttons do.",
	  "", "ui#designer" },
	{ "New Asset/Theme", "",
	  "What the whole application looks like: ten colour ROLES — background, "
	  "surface, border, text, muted text, accent, accent text, warning, error, "
	  "success — each "
	  "in a light and a dark value, plus the size steps and the shadows. Elements "
	  "point at a role instead of carrying a colour, so one edit here changes "
	  "every one of them, and light/dark becomes a switch instead of a second set "
	  "of widgets. A new theme starts as a copy of the shipped default.",
	  "", "ui#elements" },
	{ "New Asset/HorizonCode Class", "",
	  "A visual-scripting class: variables, functions and events, instantiated "
	  "at run time or put on an entity.",
	  "", "horizoncode#hosts" },
	{ "New Asset/Entity", "",
	  "A HorizonCode class that lives on an entity in the world — the usual "
	  "shape for a pickup, a door, an enemy.",
	  "", "horizoncode#hosts" },
	{ "New Asset/Player", "",
	  "The class that receives the player's input and decides what to possess. "
	  "It outlives the character it drives.",
	  "", "horizoncode#players" },
	{ "New Asset/Player Character", "",
	  "The class for the thing the player moves: a character controller, a "
	  "camera rig and the logic between them.",
	  "", "horizoncode#players" },
	{ "New Asset/C++ Class", "",
	  "A native gameplay class, scaffolded into the project's Source folder and "
	  "compiled into the game module.",
	  "", "scripting#cpp" },
	{ "New Asset/Input Action", "",
	  "One named thing the player can do — Jump, Fire, Move. Bound to keys, "
	  "buttons and axes by a mapping context, never to a device directly.",
	  "", "systems#input" },
	{ "New Asset/Input Mapping Context", "",
	  "A set of bindings that can be switched as a whole: on foot, in a vehicle, "
	  "in a menu.",
	  "", "systems#input" },
	{ "New Asset/Material Function", "",
	  "A piece of material graph saved for reuse, with its own inputs and "
	  "outputs — a function, in a graph made of nodes.",
	  "", "materials#functions" },
	{ "New Asset/Struct", "",
	  "A named group of fields you can pass around as one value in graphs, "
	  "scripts and savegames.",
	  "", "horizoncode#functions" },
	{ "New Asset/Enum", "",
	  "A fixed list of named states — Idle, Walking, Dead — instead of numbers "
	  "nobody can read at the call site.",
	  "", "horizoncode#functions" },
	{ "New Asset/String Table", "",
	  "An empty table for the game's texts, a row per key and a column per "
	  "language. Texts that already live in a spreadsheet are imported instead: "
	  "a .csv whose first column is called key.",
	  "", "ui#elements" },
	{ "New Asset/SaveGame Template", "",
	  "Declares what a savegame holds: the fields, their types and their "
	  "defaults. Every save is validated against it.",
	  "", "scenes#scene-files" },
	{ "New Asset/Folder", "",
	  "A folder in the content tree. Only that — the engine finds assets by "
	  "their id, so moving one breaks nothing.",
	  "", "editor#content-browser" },

	{ "Collaboration/Ask to edit", "",
	  "Asks the session host for the lock on this asset. Until it is granted the "
	  "tab is read-only: in a session exactly one person may edit a thing, and "
	  "this is how it changes hands.",
	  "", "collaboration#locks" },
	{ "Source Root/C++ Class", "",
	  "Scaffolds a native class into this project's Source folder — header and "
	  "source — plus its class asset in Content. The engine generates its "
	  "registration from the asset and compiles it into the game module on the "
	  "next build.",
	  "", "scripting#cpp" },
	{ "New Asset/Gameplay", "",
	  "The classes that run logic: HorizonCode classes, the player controller "
	  "and character, and native C++ classes.",
	  "", "horizoncode#hosts" },
	{ "New Asset/Input", "",
	  "Actions and the contexts that bind them — what the player can do, and "
	  "which keys mean it right now.",
	  "", "systems#input" },
	{ "New Asset/Rendering", "",
	  "What things look like: materials and the graph pieces they are built "
	  "from.",
	  "", "materials#concept" },
	{ "New Asset/Data", "",
	  "Types you define yourself: structs, enums, and the template a savegame is "
	  "validated against.",
	  "", "horizoncode#functions" },

	// ── Console and notifications ────────────────────────────────────────────
	{ "Console/Clear", "",
	  "Empties the view. The log file next to the executable keeps everything.",
	  "", "advanced#diagnostics" },
	{ "Console/Copy", "",
	  "Copies every line currently shown, in the shape of the log file — the "
	  "level chips, the category filter and the search all apply.",
	  "", "advanced#diagnostics" },
	{ "Console/Search", "",
	  "Narrows the list to lines containing this text, anywhere in them: the "
	  "message, the category, the time. Not case sensitive.",
	  "", "advanced#diagnostics" },
	{ "Console/All", "",
	  "Shows every level again. The number is how many lines the console holds "
	  "right now, repeats included.",
	  "", "advanced#diagnostics" },
	{ "Console/Debug", "",
	  "Debug and Trace lines. Click to show only these; click again to show "
	  "everything. Ctrl-click (Cmd on a Mac) adds or removes this level from "
	  "what is shown. The engine only logs these for categories whose "
	  "verbosity is raised (HE_LOG, or logVerbosity in config.json).",
	  "", "advanced#diagnostics" },
	{ "Console/Info", "",
	  "Ordinary progress lines and everything a script prints. Click to show "
	  "only these; click again to show everything. Ctrl-click (Cmd on a Mac) "
	  "adds or removes this level from what is shown.",
	  "", "advanced#diagnostics" },
	{ "Console/Warnings", "",
	  "Things that went wrong but did not stop anything. Click to show only "
	  "warnings; click again to show everything. Ctrl-click (Cmd on a Mac) "
	  "adds or removes this level from what is shown.",
	  "", "advanced#diagnostics" },
	{ "Console/Errors", "",
	  "Errors and critical failures. Click to show only these; click again to "
	  "show everything. Ctrl-click (Cmd on a Mac) adds or removes this level "
	  "from what is shown. The number counts repeats too.",
	  "", "advanced#diagnostics" },
	{ "Console/Category", "",
	  "Hide or show whole parts of the engine — Render, Physics, Script and so "
	  "on. Only categories that have logged something are listed, with how "
	  "many lines each has under the current search and levels.",
	  "", "advanced#diagnostics" },
	{ "Console/Show all categories", "",
	  "Brings back every category hidden in this list.",
	  "", "advanced#diagnostics" },
	{ "Console/Reset filters", "",
	  "Clears the search, shows every level and every category again.",
	  "", "advanced#diagnostics" },
	{ "Console/Latest", "",
	  "Jumps to the newest line and follows the log again. Shown while you "
	  "have scrolled away from the end; the number is what arrived since.",
	  "", "advanced#diagnostics" },
	{ "Console/Copy Line", "",
	  "Copies this line, in the shape of the log file — the one to paste into "
	  "a bug report.",
	  "", "advanced#diagnostics" },
	{ "Console/Copy All Shown", "",
	  "Copies everything the current filter leaves visible, not the whole log.",
	  "", "advanced#diagnostics" },
	{ "Console/Go to Node", "",
	  "Opens the HorizonCode graph this line came from and selects the node "
	  "that wrote it — a Print, or the node whose call raised the warning. "
	  "Only on lines with a `node N` link after the message; clicking the link "
	  "or double-clicking the line does the same.",
	  "", "advanced#diagnostics" },
	{ "Console/Go to Line", "",
	  "Opens the Lua or Python script this error names and selects the line — "
	  "the `script:7:` in front of the message, shown as a link after it. Only "
	  "on script errors that carry a line, and only while an entity in the "
	  "scene runs the script under that name; clicking the link or "
	  "double-clicking the line does the same.",
	  "", "advanced#diagnostics" },
	// ── Undo History ─────────────────────────────────────────────────────────
	// The scene undo stack as a list. Its rows are the operations' own labels
	// (built at run time, so the scan never sees them); the one fixed control
	// is the button that empties it.
	{ "Undo History/Clear", "Clear",
	  "Forgets every step, backwards and forwards. The scene stays as it is; "
	  "only the way back is gone. For a history that has grown past the point "
	  "of being useful, or before a long session you want to start clean.",
	  "", "editor#menus" },

	// ── Watch ────────────────────────────────────────────────────────────────
	// A stopped HorizonCode run's values. The rows are the run's own names
	// (variables, function inputs, locals — built at run time, so the scan
	// never sees them); the fixed controls are the way to the node, the run
	// picker and the row menu.
	{ "Watch/Go to Node", "Go to Node",
	  "Opens the graph the run is stopped in and selects the node — the one "
	  "with the yellow frame. The same jump the stop itself made; for when you "
	  "have since gone elsewhere.",
	  "", "horizoncode#debugging" },
	{ "Watch/Copy Value", "Copy Value",
	  "Puts this row's value on the clipboard as it is shown here — the whole "
	  "string, the whole array, not the part that fits the column.",
	  "", "horizoncode#debugging" },
	{ "Watch/Copy Row", "Copy Row",
	  "Puts name, type and value on the clipboard as one line, for a bug "
	  "report or a note.",
	  "", "horizoncode#debugging" },
	{ "Watch/Break on Next Node", "Break on Next Node",
	  "A pause that lands on a node instead of between frames: the very next "
	  "exec node ANY graph runs stops as if it had a breakpoint — once. For "
	  "catching whatever fires next without knowing which node that is. Stays "
	  "armed until something runs (a game waiting on input runs nothing) or "
	  "you disarm it; stopping play disarms it too.",
	  "", "horizoncode#debugging" },
	{ "Watch/Disarm", "Disarm",
	  "Takes Break on Next Node back before anything has run, so the next node "
	  "goes through as usual.",
	  "", "horizoncode#debugging" },

	// ── Planner ──────────────────────────────────────────────────────────────
	// The planning tab (Window > Planner). The databases, rows, property names
	// and options are the project's own data, built at run time; the fixed
	// controls are the sidebar, the view bar and the toolbar.
	{ "Planner/New Database", "New Database",
	  "Makes an empty database with one table view and saves it into "
	  "Config/Planner/Databases. Rename it at the top, then add columns with "
	  "Properties.",
	  "", "" },
	{ "Planner/Reload", "Reload",
	  "Reads the databases from disk again, for a file that could not be read "
	  "(fix it first; a merge conflict leaves <<<<<<< markers in it) or one you "
	  "changed outside the editor.",
	  "", "" },
	{ "Planner/Open", "Open",
	  "Lists everything you can open: tables, timelines, boards, calendars, pages and whiteboards. Each is open once; picking one that is open takes you to its tab. The x on a tab closes the tab, not the thing.",
	  "", "" },
	{ "Planner/Open Row", "Open Row",
	  "Opens this row in the side panel: every property and the page the row carries.",
	  "", "" },
	{ "Planner/+ Table", "+ Table",
	  "Adds a table view to this database: rows down, one column per property. "
	  "Each view keeps its own filters, sorting and hidden columns.",
	  "", "" },
	{ "Planner/+ Board", "+ Board",
	  "Adds a board view: one lane per option of a Select property, a card per "
	  "row. Drag a card to another lane to change its value.",
	  "", "" },
	{ "Planner/New data", "New data",
	  "Creates a new database for this view to show (a table, board, timeline or "
	  "calendar of its own) instead of showing one of the databases listed below.",
	  "", "" },
	{ "Planner/This database", "This database",
	  "Makes the relation point at rows of this same database, for things like "
	  "\"blocked by\" between two tasks. Pick another database in the list to "
	  "point at its rows instead.",
	  "", "" },
	{ "Planner/New Page", "New Page",
	  "Makes an empty page in the sidebar: a write-up for the design document, a "
	  "level concept, playtest notes. Saved in Config/Planner/Pages, so it travels "
	  "with the project through source control.",
	  "", "" },
	{ "Planner/Open Page", "Open Page",
	  "Opens this row as a page: its properties on top, and below them a "
	  "document you write in blocks. The page is saved only once it has a block.",
	  "", "" },
	{ "Planner/Add Block", "Add Block",
	  "Adds an empty text block at the end of the page and puts the cursor in it. "
	  "Enter in a block makes the next one; type # for a heading, - for a list, "
	  "[] for a to-do, > for a quote, --- for a divider.",
	  "", "" },
	{ "Planner/Turn into", "Turn into",
	  "Changes this block into another kind: text, heading, list, to-do, quote, "
	  "callout, code, divider, an engine object, a database view or a link to "
	  "another page. The text stays.",
	  "", "" },
	{ "Planner/New Sub-page", "New Sub-page",
	  "Makes a page under this one and adds a link to it at the end of this page. "
	  "The sub-page also shows under this page in the sidebar; deleting this page "
	  "deletes it too.",
	  "", "" },
	{ "Planner/Add Block Below", "Add Block Below",
	  "Adds an empty text block right under this one, at the same level.",
	  "", "" },
	{ "Planner/Move Up", "Move Up",
	  "Moves this block one place up among the blocks at its level.",
	  "", "" },
	{ "Planner/Move Down", "Move Down",
	  "Moves this block one place down among the blocks at its level.",
	  "", "" },
	{ "Planner/Indent", "Indent",
	  "Makes this block a child of the block above it, shown indented under it.",
	  "", "" },
	{ "Planner/Outdent", "Outdent",
	  "Takes this block out of its parent, so it follows the parent at the level "
	  "above. The blocks that came after it stay under it.",
	  "", "" },
	{ "Planner/Delete Block", "Delete Block",
	  "Removes this block and the blocks indented under it. Backspace in an empty "
	  "block does the same. Source control has the previous version.",
	  "", "" },
	{ "Planner/Delete Page", "Delete Page",
	  "Deletes this page, its sub-pages and their files after you confirm. Source "
	  "control has the previous version.",
	  "", "" },
	{ "Planner/+ Calendar", "+ Calendar",
	  "Adds a calendar view: a month in a grid, each row on the day of its Date "
	  "property (on every day up to its End, if you pick one). Drag a row onto "
	  "another day to move it, double-click a day to add a row there, click a row "
	  "to open it.",
	  "", "" },
	{ "Planner/Previous", "Previous",
	  "Shows the month before the one on screen.",
	  "", "" },
	{ "Planner/Today", "Today",
	  "Jumps the calendar back to the current month.",
	  "", "" },
	{ "Planner/Next", "Next",
	  "Shows the month after the one on screen.",
	  "", "" },
	{ "Planner/New Board", "New Board",
	  "Makes an empty whiteboard: a free surface for cards and arrows, for ideas "
	  "that a document is too tidy for. Saved in Config/Planner/Boards.",
	  "", "" },
	{ "Planner/Delete Board", "Delete Board",
	  "Deletes this whiteboard and its file after you confirm. Source control has "
	  "the previous version.",
	  "", "" },
	{ "Planner/New Card", "New Card",
	  "Adds a text card in the middle of what you see and puts the cursor in it. "
	  "Double-click empty space to make one there instead.",
	  "", "" },
	{ "Planner/New Frame", "New Frame",
	  "Adds a frame: a titled rectangle behind the cards. A frame moves with "
	  "everything that lies wholly inside it.",
	  "", "" },
	{ "Planner/Add", "Add",
	  "Puts a card for a page or a row of a database in the middle of what you see. Double-click the card to open the page or row. Assets, scenes and entities are dragged in from the Content Browser or the Outliner.",
	  "", "" },
	{ "Planner/Duplicate", "Duplicate",
	  "Copies the selected cards, with the arrows between them, a little to the side (Cmd/Ctrl+D). Cmd/Ctrl+C and V copy and paste, also into another board.",
	  "", "" },
	{ "Planner/Align", "Align",
	  "Lines up the selected cards (two or more) on their left, right, top or bottom edge or on their middle, or spreads three or more evenly.",
	  "", "" },
	{ "Planner/Align Left", "Align Left",
	  "Moves the selected cards to the leftmost edge among them.",
	  "", "" },
	{ "Planner/Align Center", "Align Center",
	  "Centres the selected cards on a common vertical line.",
	  "", "" },
	{ "Planner/Align Right", "Align Right",
	  "Moves the selected cards to the rightmost edge among them.",
	  "", "" },
	{ "Planner/Align Top", "Align Top",
	  "Moves the selected cards up to the topmost edge among them.",
	  "", "" },
	{ "Planner/Align Middle", "Align Middle",
	  "Centres the selected cards on a common horizontal line.",
	  "", "" },
	{ "Planner/Align Bottom", "Align Bottom",
	  "Moves the selected cards down to the lowest edge among them.",
	  "", "" },
	{ "Planner/Distribute Horizontally", "Distribute Horizontally",
	  "Spaces three or more selected cards evenly from the leftmost to the rightmost; those two stay where they are.",
	  "", "" },
	{ "Planner/Distribute Vertically", "Distribute Vertically",
	  "Spaces three or more selected cards evenly from the topmost to the lowest; those two stay where they are.",
	  "", "" },
	{ "Planner/Snap", "Snap",
	  "While on, moving or resizing a card puts it on a grid of 20 units.",
	  "", "" },
	{ "Planner/Map", "Map",
	  "Shows or hides the overview in the bottom right corner of the board: every card as a small box and the part you see as an outline. Click or drag in it to go there.",
	  "", "" },
	{ "Planner/Export PNG", "Export PNG",
	  "Saves the whole board as a picture in the project's Export/Planner folder, named after the board, and says where. Pictures from the board's media folder are in it; a Texture asset shows as its name.",
	  "", "" },
	{ "Planner/Zoom In", "Zoom In",
	  "Zooms in around the middle of what you see. The mouse wheel and the trackpad's pinch zoom at the cursor. Drag with the right or middle mouse button to pan.",
	  "", "" },
	{ "Planner/Zoom Out", "Zoom Out",
	  "Zooms out around the middle of what you see.",
	  "", "" },
	{ "Planner/New Step", "New Step",
	  "Adds an event that starts today and runs three days, and opens its details to name it. Double-click the axis to make a one-day event anywhere; drag an event to move it and the ends of a bar to change its length.",
	  "", "" },
	{ "Planner/Timeline Zoom", "Timeline Zoom",
	  "How wide a day is: Days to plan closely, Weeks and Months to see far ahead. The mouse wheel (a trackpad's pinch) zooms freely at the cursor; drag the background to move along the time.",
	  "", "" },
	{ "Planner/Timeline Settings", "Timeline Settings",
	  "Which Date properties a step starts and ends at, and which Select property colours the bars.",
	  "", "" },
	{ "Planner/New Table", "New Table",
	  "Makes a table: rows down, a column per property. Choose new data of its own, or data that exists, to look at the same rows another way.",
	  "", "" },
	{ "Planner/New Timeline", "New Timeline",
	  "Makes a timeline: a bar per row from its Start to its End date. Choose new data (with Start and End columns ready) or data that exists.",
	  "", "" },
	{ "Planner/New Calendar", "New Calendar",
	  "Makes a calendar: each row on its day. New data comes with a Date column.",
	  "", "" },
	{ "Planner/Data", "Data",
	  "The rows and columns behind this view. Rename them here. Tables, timelines, boards and calendars made from the same data show the same rows; change a row in one and it changes in all.",
	  "", "" },
	{ "Planner/Timeline or Calendar", "Timeline / Calendar",
	  "Shows the same dated rows along a time axis (Timeline) or on the days of a month (Calendar). The choice is saved with the view.",
	  "", "" },
	{ "Planner/Code Language", "",
	  "The language this code block is coloured as. A new code block (three backticks) starts in the language picked last.",
	  "", "" },
	{ "Planner/Export Page", "Export",
	  "Writes this page as Markdown (.md) or as a Word document (.docx) into the project's Export/Planner folder. Headings, lists, to-dos, quotes, code and dividers keep their look; links to engine objects, pages and tables become their names.",
	  "", "" },
	{ "Planner/Export Calendar", "Export",
	  "Writes the dated rows this view shows as all-day events into an iCalendar file (.ics) in the project's Export/Planner folder. On macOS, Add to Calendar also opens it in Calendar, which asks which calendar to add them to; doing it again updates the events instead of adding them twice.",
	  "", "" },
	{ "Planner/Assigned to me", "Mine",
	  "Shows only the rows assigned to you: your name in the data's people column (Assignees on Tasks). Signed in to a team server, you are your member name; otherwise the name this editor writes under.",
	  "", "" },
	{ "Planner/Markdown (.md)", "",
	  "Writes this page as Markdown into the project's Export/Planner folder: headings, lists, to-dos, quotes, code and dividers as Markdown marks them.",
	  "", "" },
	{ "Planner/Word (.docx)", "",
	  "Writes this page as a Word document into the project's Export/Planner folder, with Word's own heading styles.",
	  "", "" },
	{ "Planner/iCalendar file (.ics)", "",
	  "Writes the dated rows this view shows as all-day events into an .ics file in the project's Export/Planner folder.",
	  "", "" },
	{ "Planner/Add to Calendar", "",
	  "Writes the .ics file and opens it in Calendar, which asks which calendar to add the events to. Doing it again updates them.",
	  "", "" },
	{ "Planner/Group By", "Group",
	  "Which Select property makes the lanes of this board: one lane per option. Dragging a card to another lane sets that option.",
	  "", "" },
	{ "Planner/Delete Data", "Delete Data",
	  "Deletes the data behind a view that is its only one, with all its rows, after you confirm. Source control has the previous version.",
	  "", "" },
	{ "Planner/New Event", "New Event",
	  "Adds an event on today (or the first day of the month shown) and opens it. A + in the corner of a day, or a double-click on it, makes one there; drag across several days to make an event that covers them, and pull the right end of a bar to give it more or fewer days.",
	  "", "" },
	{ "Planner/New Item", "New Item",
	  "Adds a card in the first lane and opens it. The + at the top of a lane adds to that lane.",
	  "", "" },
	{ "Planner/Add Card to Lane", "Add Card",
	  "Adds a card to this lane, with the lane's value already set.",
	  "", "" },
	{ "Planner/Remove Filter", "Remove Filter",
	  "Removes this filter from the view.",
	  "", "" },
	{ "Planner/Remove Link", "Remove Link",
	  "Removes this link. What it points at is not changed.",
	  "", "" },
	{ "Planner/Remove Page Link", "Remove Page Link",
	  "Clears the page this block points to. The page itself stays.",
	  "", "" },
	{ "Planner/Close Details", "Close Details",
	  "Closes the details of this row (Esc does too). The row stays as it is.",
	  "", "" },
	{ "Planner/Undo", "Undo",
	  "Takes back the last change to this board (Cmd/Ctrl+Z). Up to a hundred steps; "
	  "the history is not saved with the project.",
	  "", "" },
	{ "Planner/Redo", "Redo",
	  "Puts back what Undo took away (Shift+Cmd/Ctrl+Z).",
	  "", "" },
	{ "Planner/Delete", "Delete",
	  "Removes the selected cards, or the selected arrow. Cards take the arrows that "
	  "ended at them along. Delete or Backspace does the same.",
	  "", "" },
	{ "Planner/Card color", "",
	  "Colours the selected cards. The first square takes the colour away.",
	  "", "" },
	{ "Planner/Fit", "Fit",
	  "Zooms and scrolls so that every card is in view.",
	  "", "" },
	{ "Planner/100%", "100%",
	  "Back to normal size, around the middle of what you see.",
	  "", "" },
	{ "Planner/Arrow", "Arrow",
	  "Whether the selected arrow has a head at the end. Click an arrow to select it, "
	  "then give it a label in the field beside this.",
	  "", "" },
	{ "Planner/+ Timeline", "+ Timeline",
	  "Adds a timeline view: a row per line and a day per column, a bar from "
	  "each row's Start date to its End date. Drag a bar to move the row's "
	  "dates; click it to open the row. Pick the Date properties above.",
	  "", "" },
	{ "Planner/New Row", "New Row",
	  "Adds an empty row at the end and saves it. Type its title in the first "
	  "column; click a cell to fill in the rest.",
	  "", "" },
	{ "Planner/Filter", "Filter",
	  "Choose which rows this view shows. All conditions must hold. The filter "
	  "belongs to the view and is saved with it; the search box beside it is "
	  "temporary.",
	  "", "" },
	{ "Planner/Add Filter", "Add Filter",
	  "Adds a condition to this view: pick a property, how to compare it and "
	  "the value.",
	  "", "" },
	{ "Planner/Properties", "Properties",
	  "The columns of this database: show or hide each in this view, rename "
	  "them, delete them, or add a new one with a type (text, number, checkbox, "
	  "date, select, multi-select, person, relation, engine link, URL).",
	  "", "" },
	{ "Planner/Add Property", "Add Property",
	  "Adds a column of the chosen type to the database. Every row gets an "
	  "empty cell for it.",
	  "", "" },
	{ "Planner/Title", "Title",
	  "The row's name. Click the header to sort by it: once ascending, twice "
	  "descending, a third time to clear the sort. Every other column header "
	  "works the same way.",
	  "", "" },
	{ "Planner/Delete Row", "Delete Row",
	  "Removes this row from the database, and from any relation that pointed "
	  "at it. There is no undo for it; source control has the previous version.",
	  "", "" },
	{ "Planner/Delete Step", "Delete Step",
	  "Removes this step from the data behind the timeline (and from every other view of it). You are asked first; source control has the previous version.",
	  "", "" },
	{ "Planner/Delete Event", "Delete Event",
	  "Removes this event from the data behind the calendar (and from every other view of it). You are asked first; source control has the previous version.",
	  "", "" },
	{ "Planner/Delete Card", "Delete Card",
	  "Removes this card from the data behind the board (and from every other view of it). You are asked first; source control has the previous version.",
	  "", "" },
	{ "Planner/Delete View", "Delete View",
	  "Removes this view. The rows and properties stay; a database always keeps "
	  "at least one view.",
	  "", "" },
	{ "Planner/Delete Property", "Delete Property",
	  "Deletes the column and its value in every row. Press twice to confirm; "
	  "source control has the previous version.",
	  "", "" },
	{ "Planner/Link Selection", "Link Selection",
	  "Links the entities selected in the scene to this row. Each link is "
	  "stored by the entity's lasting id, so it survives a reload.",
	  "", "" },
	{ "Planner/Link Scene", "Link Scene",
	  "Links the scene that is open to this row. Needs a saved scene.",
	  "", "" },
	{ "Planner/Link Panel", "Link Panel",
	  "Links an editor panel to this row, so a click on the chip brings that "
	  "panel up. Pick the panel from the list.",
	  "", "" },
	{ "Planner/Add Comment", "Add Comment",
	  "Adds your comment to the task's history, under your name. The people it "
	  "concerns hear about it when you are signed in to a team.",
	  "", "" },
	{ "Planner/From the Team", "From the Team",
	  "What teammates did to tasks that concern you: assigned, commented, "
	  "changed the status. A row opens its task. Shown once something has come in.",
	  "", "" },
	{ "Planner/Reload Tasks", "Reload Tasks",
	  "Reads Config/TaskBoard.json again. For a file that could not be read "
	  "(fix it first; a merge conflict leaves <<<<<<< markers in it) or to drop "
	  "an edit that could not be saved and take what is on disk instead.",
	  "", "" },
	{ "Planner/Retry Save", "Retry Save",
	  "Writes the tasks to Config/TaskBoard.json again, after a save failed "
	  "(the file was locked or read-only).",
	  "", "" },
	{ "Planner/Search titles", "Search titles",
	  "Shows only rows whose title contains this text. Not saved with the view.",
	  "", "" },
	// ── Task Board (footer) ──────────────────────────────────────────────────
	// The task list is the Planner's Tasks database now (the "Planner/..." entries
	// above); what is left under this scope is the footer widget and its list.
	{ "Task Board/Footer", "Tasks",
	  "How many tasks are still open in this project — everything not Done — "
	  "and, in the accent colour, how many of them are assigned to you; then "
	  "the next one: yours first, blocked ones last, then by priority. Click "
	  "for the list of open tasks, where you can tick one off.",
	  "", "" },
	{ "Task Board/Tick Off", "Done",
	  "Marks the task Done, with your name in its history, and saves the "
	  "board. The row stays in the list until it closes — untick it to put "
	  "the task back the way it was.",
	  "", "" },
	{ "Task Board/Footer Task", "",
	  "Opens the Task Board with this task's details.",
	  "", "" },
	{ "Task Board/Open Planner", "Open Planner",
	  "Opens the Planner on Tasks, where tasks are added, linked and assigned.",
	  "", "" },

	// ── Audio Mixer ──────────────────────────────────────────────────────────
	{ "Audio Mixer/Master", "",
	  "The volume of everything at once, in front of every bus. Drag it, or "
	  "double-click to put it back to 0 dB. Saved with the project and used by "
	  "the exported game.",
	  "", "systems#audio" },
	{ "Audio Mixer/Fader", "",
	  "The volume of this bus. Every source whose Bus field names it, and every "
	  "sound a script routes to it, passes through here. Double-click resets to "
	  "0 dB. Saved with the project and used by the exported game.",
	  "", "systems#audio" },
	{ "Audio Mixer/M", "",
	  "Mute: silence this bus while you listen to the others. Not saved, so a "
	  "bus muted today cannot ship muted.",
	  "", "systems#audio" },
	{ "Audio Mixer/S", "",
	  "Solo: hear only this bus, and any other soloed one. Not saved, like mute.",
	  "", "systems#audio" },
	{ "Audio Mixer/Remove", "",
	  "Deletes the bus. Sources that still name it play on the master bus "
	  "from now on, with a warning in the log.",
	  "", "systems#audio" },
	{ "Audio Mixer/Steam Audio (HRTF)", "",
	  "Spatialises 3D sounds with Steam Audio's HRTF instead of the engine's own "
	  "pan and distance volume. On headphones a source is heard in front, behind, "
	  "above or beside you, not only left or right. Saved with the project. "
	  "Greyed out when this build was made without Steam Audio "
	  "(HE_ENABLE_STEAM_AUDIO=OFF); if it is ticked but its library cannot be "
	  "loaded, the status beside it says why and the sound stays on the engine's "
	  "own spatialiser.",
	  "", "systems#audio" },
	{ "Audio Mixer/Air absorption", "",
	  "Distant 3D sounds lose their high frequencies, the way air swallows them: a far "
	  "voice sounds duller, not only quieter. Needs Steam Audio (HRTF) switched on, and "
	  "acts on 3D voices started while it is. Saved with the project.",
	  "", "systems#audio" },
	{ "Audio Mixer/Occlusion", "",
	  "A wall between a 3D voice and the listener dims it and takes its treble, like a "
	  "real wall: the bass still leaks through. Found by casting rays through the "
	  "physics colliders (a trigger volume does not block), so whatever stops the "
	  "player stops the sound; a source half behind a pillar is half muffled. Needs "
	  "Steam Audio (HRTF) switched on, and acts while the game plays. Saved with the "
	  "project.",
	  "", "systems#audio" },
	{ "Audio Mixer/Reflections", "",
	  "Adds reverb that follows the room the listener stands in: a small tiled room "
	  "rings briefly, a hall for much longer, open ground not at all. The room is "
	  "measured with rays through the physics colliders (size, how closed it is) and "
	  "drives Steam Audio's parametric reverb, so it is an estimate of the room, not "
	  "a simulation of every reflection. Needs Steam Audio (HRTF) switched on, and acts "
	  "while the game plays. Saved with the project.",
	  "", "systems#audio" },
	{ "Audio Mixer/Pathing", "",
	  "Lets sound find its way round corners and through doors: when a wall blocks the "
	  "straight line to a 3D voice, a few detours beside it are tried through the "
	  "physics colliders, and if one is open the voice is heard from the doorway, "
	  "farther away and a little duller, instead of through the wall. This is a live "
	  "estimate; it does not use Steam Audio's baked probe pathing, so there is nothing "
	  "to bake. Needs Steam Audio (HRTF) switched on, and acts while the game plays. "
	  "Saved with the project.",
	  "", "systems#audio" },
	{ "Audio Mixer/Name", "",
	  "The name of the bus to add. It is what a source's Bus field and a "
	  "script's Set Bus Volume refer to, so keep it short and spell it the same "
	  "way everywhere. Master is taken: that is the fader in front of all buses.",
	  "", "systems#audio" },
	{ "Audio Mixer/EQ", "Bus EQ",
	  "Opens this bus's EQ under the strips; press again to close it. Lit while "
	  "the EQ filters. It shapes everything the bus plays, after the sounds on it "
	  "are mixed, with the same bands and graph as a clip's EQ in the Audio "
	  "Editor, and a clip's own EQ comes first. Heard at once, saved with the "
	  "project and used by the exported game.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Mixer/Add Bus", "",
	  "Creates the bus named on the left, at 0 dB, and saves it with the "
	  "project.",
	  "", "systems#audio" },
	{ "Audio Mixer/Add Music, SFX and Voice", "",
	  "Creates the three buses most games end up with, in one click, spelled "
	  "the way a source's Bus field most likely already is.",
	  "", "systems#audio" },
	{ "Notifications/Mark all as seen", "",
	  "Clears the bell without discarding the entries — they stay readable in "
	  "the list.",
	  "", "editor#notifications" },
	{ "Notifications/Dismiss", "",
	  "Closes this message without choosing any of its buttons. It stays in the "
	  "notification centre (the bell in the footer), marked as read.",
	  "", "editor#notifications" },
	{ "Notifications/OK", "",
	  "Closes this message. It stays in the notification centre (the bell in "
	  "the footer), marked as read.",
	  "", "editor#notifications" },
	{ "Notifications/x", "",
	  "Closes this popup now instead of waiting for it to fade. It stays in the "
	  "notification centre (the bell in the footer), still unread.",
	  "", "editor#notifications" },
	{ "Notifications/Clear", "",
	  "Discards every notification. Anything that still needs doing is not "
	  "undone by this — only the reminder is gone.",
	  "", "editor#notifications" },
	{ "Play Report/Show warnings", "",
	  "Include the warnings the session logged, not just the errors. Off keeps "
	  "the report to what actually went wrong.",
	  "", "editor#play-mode" },
	{ "Play Report/Copy All", "",
	  "Copies the whole report as text — what to paste into a bug report after a "
	  "session went wrong.",
	  "", "editor#play-mode" },

	// ── Project Hub and the reader itself ────────────────────────────────────
	{ "Project Hub/Advanced Shader Effects", "",
	  "Which renderer the packaged application ships. Off, it is the small software "
	  "renderer: no GPU and no driver needed, and materials are limited to the "
	  "widget nodes it runs itself (colours, parameters, textures, the element's "
	  "size, state and shape, maths, logic, Backdrop and the shipped UI effects). "
	  "On, everything a game has is available, every material node included, and "
	  "the build carries a GPU renderer. Offered for applications only, and it "
	  "cannot be changed afterwards.",
	  "", "editor#project-hub" },
	{ "Project Hub/Remove from list", "",
	  "Takes the project off this list. The project itself is untouched on disk "
	  "— this is the list of what you have opened, not of what exists.",
	  "", "editor#project-hub" },
	{ "Project Hub/Browse .heproj...", "",
	  "Opens a project the list does not know yet. It is added to the list "
	  "afterwards.",
	  "", "editor#project-hub" },
	{ "Project Hub/Clone from GitHub...", "",
	  "Makes a project out of a repository on your GitHub account: pick it from "
	  "the list, choose a folder, and it is cloned there, Git LFS assets "
	  "included, and opened.",
	  "", "editor#project-hub" },
	{ "Project Hub/Start the tutorial", "",
	  "Creates a sandbox project and starts the guided tour in it. Nothing you "
	  "build there is lost — it is an ordinary project.",
	  "", "getting-started#first-project" },
	{ "Project Hub/Include the HorizonCode chapter", "",
	  "Whether the guided tour walks through HorizonCode, the visual scripting "
	  "language. Untick it if you will write gameplay in Lua, Python or C++ — the "
	  "tour then goes straight from the UI chapter to gameplay logic. Remembered "
	  "for the next time the tour starts.",
	  "", "getting-started#first-project" },
	{ "Project Hub/Not now", "",
	  "Puts the offer away. It comes back through Help » Interactive Tutorial "
	  "whenever you want it.",
	  "", "getting-started#first-project" },
	{ "Scene Changed/Reload Scene", "",
	  "Loads the scene file as it is on disk now, replacing what is open. Use it "
	  "after a git pull that brought a newer version of this scene. Unsaved edits "
	  "in the open scene are dropped, and the undo history starts over.",
	  "", "" },
	{ "Scene Changed/Keep My Version", "",
	  "Leaves the open scene as it is. Nothing is loaded, and the next save "
	  "overwrites the file that came from disk with what is open here. Another "
	  "change to the file on disk asks again.",
	  "", "" },
	{ "Project Hub/Try Again", "",
	  "Asks the team server for the project's newest version again (and signs in again with the saved session if that had failed).",
	  "", "" },
	{ "Project Hub/Open Without Updating", "",
	  "Opens the project as it is on this machine, without waiting for the team server. Your saves go to the team and the newest version comes once the sync gets through.",
	  "", "" },
	{ "Project Hub/Open Anyway", "",
	  "Opens the project although something could not be had first. Engine content that "
	  "could not be downloaded: materials and meshes that use it look wrong until it "
	  "arrives, the editor keeps trying. The team's newest version: you work on the copy "
	  "on this machine, and it catches up once the team server is reachable.",
	  "", "editor#project-hub" },
	{ "Project Hub/Close Project", "",
	  "Does not open the project and goes back to the Project Hub. Nothing was loaded, "
	  "so nothing needs saving; open it again once the server it waits for is reachable.",
	  "", "editor#project-hub" },
	{ "Project Hub/Close Editor", "",
	  "Quits the editor without opening the project.",
	  "", "editor#project-hub" },
	{ "Project Hub/Cancel", "",
	  "Stops checking the project's engine content and does not open it.",
	  "", "editor#project-hub" },
	{ "Documentation/Start", "",
	  "Back to the first page of the manual.", "", "editor#menus" },
	{ "Documentation/Online", "",
	  "Opens the page you are reading on the website — the version to send "
	  "somebody a link to.",
	  "", "editor#menus" },
	{ "Documentation/Open the manual online", "",
	  "The offline copy could not be read — this opens the same manual on the "
	  "website instead. The copy ships beside the editor as Docs/he-docs.json, "
	  "so a missing one usually means an incomplete install.",
	  "", "editor#menus" },
	{ "Documentation/Show me", "",
	  "Opens the panel this entry is about and outlines it, so \"where is that\" "
	  "is answered by pointing rather than by describing.",
	  "", "editor#layout" },
	// The language switcher above a worked example. Four entries rather than
	// one because each cell is its own control and F1 on it should land in that
	// language's chapter — and the keys are the labels the PAGE puts on the
	// buttons, which is what the panel looks them up by (DocsPanel::drawLangTabs
	// builds "Documentation/" + the variant's label). A language the manual
	// grows later shows the plain one-liner until it is given an entry here.
	{ "Documentation/Lua", "",
	  "Shows this example as a Lua script. The choice holds for the whole "
	  "manual, so the next example is in Lua too.",
	  "", "scripting#lua" },
	{ "Documentation/Python", "",
	  "Shows this example as a Python script. The choice holds for the whole "
	  "manual, so the next example is in Python too.",
	  "", "scripting#python" },
	{ "Documentation/C++", "",
	  "Shows this example as native game code. The choice holds for the whole "
	  "manual, so the next example is in C++ too.",
	  "", "scripting#cpp" },
	{ "Documentation/HorizonCode", "",
	  "Shows this example as a node graph, written out as a diagram. The choice "
	  "holds for the whole manual, so the next example is a graph too.",
	  "", "horizoncode#intro" },
	{ "Tutorial/Start over", "",
	  "Begins the guided tour again from its first step. What you built while "
	  "following it stays where it is.",
	  "", "getting-started#first-project" },

	// ── Creating an entity ───────────────────────────────────────────────────
	// The Outliner's create menu offers recipes, not components — which is the
	// knowledge the menu used to hide rather than teach.
	{ "New Entity/Empty", "",
	  "An entity with a name and a transform and nothing else. Everything it "
	  "does comes from components you add in the Details panel.",
	  "", "editor#outliner" },
	{ "New Entity/Cube", "",
	  "A visible box: the engine's default cube mesh on a fresh entity. What to "
	  "reach for when you need something to stand on or aim at.",
	  "", "scenes#components" },
	{ "New Entity/Third Person", "",
	  "A camera on a boom behind the player, already following whoever the "
	  "player possesses — the whole setup, not just a camera.",
	  "", "rendering#cameras" },
	{ "New Entity/First Person", "",
	  "A camera in the player's head, with the character turning to face where "
	  "it looks. Same rig as third person with the boom at zero.",
	  "", "rendering#cameras" },
	{ "New Entity/Plain (no rig)", "",
	  "A camera that stays exactly where you put it — for a fixed shot, a "
	  "security monitor, a cutscene.",
	  "", "rendering#cameras" },
	{ "New Entity/Directional", "",
	  "A light with a direction and no position, like the sun: it lights the "
	  "whole scene from one angle.",
	  "", "rendering#lighting" },
	{ "New Entity/Point", "",
	  "A light shining in every direction from where it stands, out to its "
	  "range — a lamp, a fire, a torch.",
	  "", "rendering#lighting" },
	{ "New Entity/Spot", "",
	  "A light shining in a cone — a torch, a headlight, a stage light.",
	  "", "rendering#lighting" },
	{ "New Entity/Rope", "",
	  "A line of rope hanging straight down, ready to be shaped: drag its control "
	  "points where you want them, or point its ends at two other entities and let "
	  "it hang between them.",
	  "", "scenes#components" },
	{ "New Entity/Trail", "",
	  "An entity that leaves a band behind itself as it moves — a weapon swipe, a "
	  "projectile streak. It shows nothing until something moves it.",
	  "", "systems#particles" },

	// ── The viewport and its toolbar ─────────────────────────────────────────
	{ "viewport.play", "Play",
	  "Runs the scene in the viewport: scripts start, physics ticks and the game's "
	  "own camera takes over. Stopping restores the scene exactly as it was — "
	  "changes made while playing are not kept.",
	  "", "editor#play-mode" },
	{ "viewport.restartPreview", "Restart Live Preview",
	  "An application has no play mode: its interface is already running in the "
	  "panel. This builds it again from the saved assets — the same thing a save "
	  "does automatically, for when the preview has been driven into a state you "
	  "want out of. Whatever it was holding (typed text, scroll positions) is gone.",
	  "", "editor#play-mode" },
	{ "viewport.pause", "Pause",
	  "Freezes a running session without ending it. Everything stays where it is, "
	  "so the frame can be inspected in the Details panel.",
	  "", "editor#play-mode" },
	{ "viewport.step", "Step",
	  "Advances a paused session by exactly one frame — the way to watch a bug "
	  "happen instead of catching it afterwards. With a script stopped at a "
	  "breakpoint, that run finishes first: one frame is one whole frame.",
	  "", "editor#play-mode" },
	{ "viewport.continue", "Continue",
	  "A HorizonCode graph is stopped at a breakpoint (the yellow-framed node). "
	  "This runs it on from there — the node itself, the rest of its chain, the "
	  "remaining iterations of a loop it stopped inside — and then lets the world "
	  "tick again. The next breakpoint stops it again. Breakpoints are set on a "
	  "node's right-click menu in the graph.",
	  "", "horizoncode#debugging" },
	{ "viewport.step-node", "Step Node",
	  "Runs exactly the node the graph is stopped at and stops at the next one — "
	  "into a called function, out to the caller, wherever the next node is. "
	  "When the chain simply ends, the run is over and the world goes on until "
	  "the next breakpoint.",
	  "", "horizoncode#debugging" },
	// ── Play ▸ multiplayer (docs/gameplay-replication-plan.md §5.6) ──────────
	// Keyed under the menu's own scope, like every other menu entry: the Play
	// menu pushes "Play", so the wrapper at the call site needs nothing.
	{ "Play/Play as Host", "",
	  "Starts play mode AND opens a session others can join. The menu then shows "
	  "the port and the join code — the two things somebody else needs. Everyone "
	  "who joins plays in this editor's world: what happens here is what "
	  "happened.\n\n"
	  "The port, the number of seats and the tick rate come from Project "
	  "Settings under Game, Multiplayer. Two editors hosting on the SAME machine "
	  "need that page's Default port set to 0, or the second one finds the port "
	  "taken.",
	  "", "editor#play-mode" },
	{ "Play/Join Session...", "",
	  "Starts play mode and connects to somebody else's session, with their "
	  "address and join code. Without the code the connection cannot complete at "
	  "all, so both fields are required.",
	  "", "editor#play-mode" },
	{ "Play/Copy Join Code", "",
	  "Puts this session's join code on the clipboard, to send to whoever is "
	  "about to join.",
	  "", "editor#play-mode" },
	// The dialog that entry opens. Its own scope rather than "Play/": the modal
	// is drawn outside the menu bar, because a dialog inside a menu closes with
	// the menu — so by the time these are submitted, "Play" is long popped.
	{ "Join Session/Host", "",
	  "Where the host is: an address or a name, and a port after a colon if it "
	  "is not the default one. On the same network the host's local address is "
	  "enough; over the internet it is the address the host's router shows.",
	  "", "editor#play-mode" },
	{ "Join Session/Join code", "",
	  "The code the host's Play menu is showing. It is not a password for a "
	  "person, it is half of the handshake: without the right one the "
	  "connection is refused before anything else is tried, which is why an "
	  "empty field greys the button rather than failing later as \"could not "
	  "connect\".",
	  "", "editor#play-mode" },
	{ "Join Session/Join", "",
	  "Starts play mode and connects. The session belongs to the host: this "
	  "editor's own scene is loaded for the view, but what happens in it is "
	  "what the host says happens.",
	  "", "editor#play-mode" },
	// Help ▸ About. The two buttons under the version string; the third is
	// Close, which needs nothing. Scoped for the same reason as the dialog
	// above — the modal outlives the menu that opened it.
	{ "About/Documentation", "",
	  "Opens the manual inside the editor, at its first page. The same thing F1 "
	  "does on a control, minus the control.",
	  "", "editor#menus" },
	{ "About/Website", "",
	  "Opens horizoncreations.dev in the system browser: releases, the roadmap "
	  "and the online copy of this manual.",
	  "", "editor#menus" },
	{ "viewport.time-scale", "Game time",
	  "What the RUNNING GAME is doing to its own clock, which is not the same as "
	  "the Pause button next to it: this reads the scale a script set with Set "
	  "Time Scale, \"Paused\" while the game itself is paused, and \"Freeze\" "
	  "during a hit stop. Amber means the clock is not running normally — so a "
	  "preview that has stopped moving says here whether the editor stopped it or "
	  "the game did.",
	  "", "editor#play-mode" },
	{ "viewport.translate", "Move",
	  "Drag the arrows to move the selection along an axis, or a square to slide "
	  "it in a plane.",
	  "W", "editor#viewport" },
	{ "viewport.rotate", "Rotate",
	  "Drag a ring to turn the selection around that axis.",
	  "E", "editor#viewport" },
	{ "viewport.scale", "Scale",
	  "Drag a handle to resize the selection along an axis, or the middle to "
	  "resize it evenly.",
	  "R", "editor#viewport" },
	{ "viewport.space", "Local / World",
	  "Whether the gizmo's axes follow the object's own orientation or the world's. "
	  "World is what you want to line things up with the ground.",
	  "", "editor#viewport" },
	{ "viewport.snap", "Snap",
	  "Constrain dragging so pieces line up exactly instead of nearly: to fixed "
	  "increments — a metre, fifteen degrees — or, for a move, to the surface "
	  "or the nearest vertex under it. The value cell beside it picks which.",
	  "", "editor#viewport" },
	{ "viewport.camera-speed", "Camera Speed",
	  "How fast the editor's fly camera moves, in metres per second. Hold Shift "
	  "while flying for four times this. While flying (right mouse button held), "
	  "the scroll wheel changes it on the spot: up is faster, down is slower, and "
	  "this field follows.",
	  "", "editor#viewport" },
	{ "viewport.view", "View",
	  "Which way the scene is looked at: Perspective, or an orthographic Top, "
	  "Bottom, Front, Back, Left or Right view for lining things up without a "
	  "lens. The label reads what the camera is actually doing — orbit out of "
	  "Top and it says Ortho, since that is no longer Top. On the keypad, 7 / 1 "
	  "/ 3 pick Top / Front / Right, Ctrl flips each to its opposite, 5 toggles "
	  "the lens.",
	  "", "editor#viewport" },
	{ "viewport.viewmode", "View Mode",
	  "How the scene is drawn, as opposed to where it is looked at from. Lit is "
	  "the game's image. Unlit shows base colour only, Wireframe the triangle "
	  "edges, and the G-buffer rows show one attachment of the deferred "
	  "renderer straight to the screen. The cell lights up whenever the scene "
	  "is drawn some way other than Lit, so an odd-looking viewport is never a "
	  "mystery. Alt+4 / Alt+3 / Alt+2 for Lit / Unlit / Wireframe.",
	  "", "editor#viewport" },
	{ "viewport.mode", "Viewport Mode",
	  "Scene is normal editing. Landscape turns the viewport into the terrain "
	  "sculpting and painting tool, with its brushes in Quick Settings. Spline "
	  "draws lines and outlines: click the ground to add points, click the line "
	  "to insert one, drag the gizmo to move one, Delete removes it.",
	  "", "editor#landscape-mode" },
	{ "viewport.show", "Show",
	  "Which overlays the editor draws over the scene: the ground grid, the "
	  "light / camera / audio icons, the selection box, colliders, joints, the "
	  "NavMesh, the selected entity's authoring guides, script debug lines and "
	  "the other collaborators. All of it is editor furniture — the game draws "
	  "none of it — and the switches are remembered with the editor, not the "
	  "scene. The cell lights up while anything is switched off, so a missing "
	  "collider outline is never a mystery.",
	  "", "editor#viewport" },
	{ "viewport.context-menu", "Right-click menu",
	  "A right-click on the scene that does not turn into a fly-look (press and "
	  "release without moving) opens a menu for what is under the cursor: focus, "
	  "hide, isolate, show all, group, lock, the clipboard, delete. On a "
	  "trackpad, where the tap toggles fly mode, use the Menu key or Shift+F10 "
	  "over the scene instead.",
	  "", "editor#viewport" },
	{ "viewport.frame", "Frame Selected",
	  "Moves the editor camera so the selected entity fills the view — the fastest "
	  "way back to something you have lost.",
	  "F", "editor#viewport" },
	{ "viewport.marquee", "Selecting with a frame",
	  "Drag with the left button over the scene to draw a frame: on release, "
	  "every mesh whose whole box or whose origin lies inside it is selected. "
	  "Ctrl (Cmd on macOS) or Shift while dragging adds the frame's contents to "
	  "what is already selected; a click still picks the one object under the "
	  "cursor. The ground and anything not drawn in the viewport, such as lights "
	  "and cameras, are never framed.",
	  "Drag, Ctrl+Drag, Shift+Drag", "editor#viewport" },
	{ "viewport.group-gizmo", "Moving several entities at once",
	  "With more than one entity selected the gizmo sits at the centre of the "
	  "group and moves, turns or scales all of them together, about that point. "
	  "In Local space its handles follow the active entity; in World space the "
	  "world axes. A child selected along with its parent moves through the "
	  "parent. One drag is one undo step.",
	  "", "editor#viewport" },

	// ── World Outliner ───────────────────────────────────────────────────────
	{ "outliner.duplicate", "Duplicate",
	  "Copies every selected entity with all its components, alongside the "
	  "original. One undo removes all the copies.",
	  "Ctrl+D", "editor#outliner" },
	{ "outliner.delete", "Delete",
	  "Removes every selected entity and everything parented under it. One "
	  "undo step brings the whole selection back.",
	  "Delete", "editor#outliner" },
	{ "outliner.multiselect", "Selecting several entities",
	  "Click selects one entity. Ctrl-click (Cmd on macOS) adds or removes a "
	  "row, Shift-click selects everything between the last plain click and "
	  "this row. The last one clicked is the active entity — the one the gizmo "
	  "moves and the Details panel edits.",
	  "Ctrl+Click, Shift+Click", "editor#outliner" },
	{ "outliner.prefab", "Save as Prefab",
	  "Saves this entity and its children as a reusable asset, so the same thing "
	  "can be dropped into any scene. The entity itself becomes a placement of the "
	  "new prefab and follows it from then on, like any dropped copy.",
	  "", "scenes#prefabs" },
	{ "outliner.create", "New entity",
	  "Opens the Create menu — Empty, Cube, a Camera, a Light, a Rope, a Trail "
	  "— and puts the new entity at the top level of the scene, selected. The "
	  "same menu a right-click on the panel's empty space opens, and the same "
	  "one as Entity » Create in the main bar; this button is for an Outliner "
	  "with no empty space left. Greyed while the game is playing.",
	  "", "editor#outliner" },
	{ "outliner.search", "Search",
	  "Narrows the tree to entities whose name contains this text, in any case. "
	  "Every entity in the scene is searched, including those under folded "
	  "rows. Hits are shown with the matching letters marked and the rows above "
	  "them dimmed, so you can see where each one lives; clearing the box puts "
	  "the tree back as it was.",
	  "", "editor#outliner" },
	{ "outliner.type-filter", "Type filter",
	  "One pill per kind of entity the scene contains, with how many there are: "
	  "click Mesh to see only meshes, click it again to see everything. An "
	  "entity is the sum of its components, so a kind means \"carries that "
	  "component\" — the crate that is a Mesh, a Collider and a Rigid Body is "
	  "counted under all three, and its icon shows the one that tells it apart. "
	  "Combined with the search box, both have to match. If the pills do not "
	  "fit, the rest are behind the +N one.",
	  "", "editor#outliner" },
	{ "outliner.visibility", "Visibility",
	  "Hides or shows this entity and everything under it: every mesh, light, "
	  "particle system, foliage, rope and trail in the subtree is switched off "
	  "or on. This is the same Visible flag the Details panel and scripts use, "
	  "so it is saved with the scene and applies in the game too. The eye "
	  "shows while the pointer is on the row; a hidden entity keeps its slashed "
	  "eye in the accent colour and its row dimmed. A row with nothing to draw "
	  "under it has no eye. One undo step.",
	  "", "editor#outliner" },
	{ "outliner.lock", "Lock",
	  "Keeps the mouse in the viewport off this entity: a click passes through "
	  "it to whatever is behind, the selection frame does not take it, and the "
	  "gizmo will not move it. It can still be selected here and edited in the "
	  "Details panel. Lock the floor and the walls, and the props in front of "
	  "them stop being hard to grab. The padlock shows while the pointer is on "
	  "the row; a locked entity keeps it in the accent colour. Saved with the "
	  "scene.",
	  "", "editor#outliner" },
	{ "outliner.rename", "Rename",
	  "Double-click a name, or press F2 with the entity selected, to type a new "
	  "one in place. Enter keeps it, Escape leaves the old name, an empty name "
	  "changes nothing. One undo step. (Drag a row onto another to parent it; "
	  "on a row's top or bottom edge, where a line shows, to place it before or "
	  "after that row instead. Alt-click on a folded row's arrow opens the whole "
	  "branch.)",
	  "F2", "editor#outliner" },

	// ── Details panel ────────────────────────────────────────────────────────
	{ "details.add-component", "Add Component",
	  "Gives the entity a new capability — a mesh to draw, a body for physics, a "
	  "script to run. An entity is only ever the sum of its components.",
	  "", "editor#details" },
	{ "details.name", "Name",
	  "What this entity is called in the Outliner and to scripts that look it up "
	  "by name.",
	  "", "editor#details" },
	{ "details.active", "Active",
	  "The one switch for the whole entity. Off means it is not in the game: "
	  "its meshes, lights, particles, decals, ropes, trails, foliage and UI are "
	  "not drawn, its script does not start, no physics body is built for it "
	  "and its audio source does not play on start. It takes everything under "
	  "it along. Unlike the Outliner's eye, which only hides what is drawn, "
	  "this is saved as part of the entity and is off in the packaged game too. "
	  "Flipping it while the game runs takes effect at the next start, not "
	  "immediately.",
	  "", "editor#details" },
	{ "details.active-through-parent", "Switched off through a parent",
	  "This entity's own switch is on, but an entity above it in the Outliner "
	  "is off, and off is inherited. Select that parent to switch the whole "
	  "group back on.",
	  "", "editor#details" },
	{ "details.paste-component", "Paste Component",
	  "Adds the component on the clipboard to this entity, with the values it "
	  "was copied with. An entity can carry one of each kind, so a component it "
	  "already has takes the copied values instead of being doubled.",
	  "", "editor#details" },
	{ "details.add-component-search", "Search components",
	  "Type part of a component's name and the groups give way to a flat list "
	  "of everything that matches, with the group each one lives in beside it. "
	  "Enter adds the first hit. Components the entity already carries are not "
	  "listed — it can have one of each.",
	  "", "editor#details" },
	// The Add Component menu's groups. One sentence each on what belongs there,
	// so a reader who does not know which group holds Decal can hover the
	// headings instead of opening all seven.
	{ "Add Component/Transform", "Transform",
	  "Where the entity is: a position, rotation and scale in the world, or in "
	  "the plane for a 2D entity. Almost everything else builds on one of these.",
	  "", "editor#details" },
	{ "Add Component/Rendering", "Rendering",
	  "What is drawn for the entity: meshes and their material, lights, decals, "
	  "particles, foliage, level-of-detail switching, and the rope and trail "
	  "effects.",
	  "", "editor#details" },
	{ "Add Component/Physics", "Physics",
	  "How the entity takes part in the simulation: a rigid body that moves, a "
	  "collider that gives it a shape, a joint that ties it to another body.",
	  "", "editor#details" },
	{ "Add Component/Animation", "Animation",
	  "What moves a skeleton: a state machine, root motion, animation layers "
	  "and inverse kinematics, which read a Skeletal Mesh's pose and are greyed "
	  "until the entity has one — add that first, from Rendering. And a "
	  "Sequence Player, which plays a cutscene and fits on any entity.",
	  "", "editor#details" },
	{ "Add Component/Gameplay", "Gameplay",
	  "What makes the entity part of the game: a camera and its rig, movement, "
	  "a script or HorizonCode class, a saved state, and a place on the wire "
	  "for multiplayer.",
	  "", "editor#details" },
	{ "Add Component/Navigation", "Navigation",
	  "Pathfinding: a nav mesh that describes where walking is possible, and an "
	  "agent that walks it.",
	  "", "editor#details" },
	{ "Add Component/Audio", "Audio",
	  "Sound: a source that plays from the entity's position, and the listener "
	  "that hears the scene — usually the camera.",
	  "", "editor#details" },
	// ── Placed prefabs ───────────────────────────────────────────────────────
	{ "details.prefab", "Prefab Instance",
	  "This entity is part of a placed prefab. The section names the asset it "
	  "came from and lists what was changed on this placement — those values "
	  "are kept when the prefab changes; everything else follows the asset.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Select Root", "Select Root",
	  "Selects the entity the prefab was placed as. That is where the whole "
	  "placement's changes are listed and where it can be pushed back into the "
	  "asset.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Revert", "Revert",
	  "Puts this value back to what the prefab says and stops protecting it, so "
	  "later changes to the prefab reach it again. One undo step.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Revert All", "Revert All",
	  "Puts every changed value on this placement, children included, back to "
	  "what the prefab says, and undoes what was changed in its structure: a "
	  "child added here goes, one deleted here comes back. The placement's own "
	  "position stays where it is. One undo step per change.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Restore", "Restore",
	  "Brings a child that was deleted from this placement back from the prefab, "
	  "with everything the prefab has under it. One undo step.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Select", "Select",
	  "Selects the entity that was added to this placement here.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Remove Addition", "Remove Addition",
	  "Deletes an entity that was added to this placement here, with everything "
	  "under it. It is not part of the prefab, so nothing else changes. One "
	  "undo step.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Push to Prefab", "Push to Prefab",
	  "Writes this placement into the prefab asset, so every placement of it in "
	  "every scene takes these values. What another placement changed for itself "
	  "is kept there. The asset's own position is not touched — a placement's "
	  "position is where it stands, not what the prefab is.",
	  "", "scenes#prefabs" },
	{ "Prefab Instance/Push", "Push",
	  "Overwrites the prefab file with this placement. The other placements in "
	  "this scene follow at once; scenes on disk follow when they are opened.",
	  "", "scenes#prefabs" },
	{ "details.multi.count", "Entities selected",
	  "How many entities the selection holds, and which. The one marked active "
	  "is the last one clicked; its values are what the rows below show.",
	  "", "editor#details" },
	{ "details.multi.shared", "Edits apply to every selected entity",
	  "With several entities selected the panel shows the components they all "
	  "share, with the active entity's values. Changing a value here sets that "
	  "same value on every selected entity that has the component — only the "
	  "value you touched, so dragging Position X leaves each entity's Y and Z as "
	  "they were. One undo puts all of them back. A field on which the selected "
	  "entities disagree says (mixed) beside its name.",
	  "", "editor#details" },
	{ "details.multi.mixed", "Differs across the selection",
	  "The fields of this component that do not hold the same value on every "
	  "selected entity. The row above shows the active entity's value; where "
	  "the row is that field's own, it says (mixed) and shows a dash instead of "
	  "the number. Setting the field gives all of them the value you set.",
	  "", "editor#details" },
	{ "details.multi.held", "Only the entity you hold",
	  "In a collaboration session the editor holds a lock on the active entity "
	  "alone, and only what you hold reaches the other participants. The other "
	  "selected entities keep their values, so nothing moves on your screen "
	  "that the others cannot see. Edit them one at a time in a session.",
	  "", "editor#details" },
	{ "details.multi.partial", "Not on every selected entity",
	  "Components the active entity has but at least one other selected entity "
	  "does not. They are left out above because there is no shared value to show.",
	  "", "editor#details" },
	{ "details.multi.add-component", "Add Component to every selected entity",
	  "The same menu as for one entity, over the whole selection. It lists every "
	  "component at least one selected entity is missing, including the ones in "
	  "the list above, and gives the one you pick to each entity that does not "
	  "have it yet. One undo takes it off all of them again.",
	  "", "editor#details" },

	// ── Content Browser ──────────────────────────────────────────────────────
	{ "content.import", "Import Asset",
	  "Brings a file from outside into the project — meshes (glTF/GLB, FBX, OBJ, "
	  "COLLADA, .blend files saved with Blender 3.4 or older — export newer ones "
	  "as glTF), textures, audio, fonts. It is converted to the engine's own format "
	  "on the way in.",
	  "", "editor#content-browser" },
	{ "content.create", "Create Asset",
	  "Makes a new asset in this folder: a material, a particle system, a widget, "
	  "a HorizonCode class.",
	  "", "editor#content-browser" },
	{ "content.roots", "Content · Engine · Source",
	  "Content is your project's assets. Engine is the library that ships with the "
	  "editor, shared by every project and read-only. Source is your C++ code.",
	  "", "editor#engine-content" },
	{ "content.rename", "Rename",
	  "Renames the asset and repoints everything that referenced it.",
	  "F2", "editor#content-browser" },
	{ "content.delete", "Delete",
	  "Deletes the asset after showing what still references it — so nothing "
	  "vanishes from under a scene by accident.",
	  "Delete", "editor#content-browser" },

	// ── Preferences ──────────────────────────────────────────────────────────
	// Scoped "Preferences" and keyed by the label, like the Details rows — the
	// settings catalog draws through the same Row helpers, so these need no call
	// site either. The labels are the panel's, exactly.
	{ "Preferences/Display/Backend", "Backend",
	  "Which graphics API the editor and the game render through. Changing it "
	  "takes effect on the next start, and the list holds only what this build "
	  "and this machine actually support — some features (ray-traced GI) exist "
	  "on some backends and not on others.",
	  "", "rendering#backends" },
	{ "Preferences/Display/Renderer Capabilities", "Renderer Capabilities",
	  "What the renderer the editor is running on can do on this platform: each line is a feature, yes or no. The answers "
	  "come from the backend itself, for this machine: a feature can be missing because the graphics API has no way to do "
	  "it, because the driver is short of something it needs, or because it is not built for this backend yet. A feature "
	  "that says no is skipped without an error: the frame is drawn without it. The Tile Landscape lines say where its "
	  "ground takes part (shadows, ambient occlusion, GI, the virtual texture); they differ most between backends. A "
	  "backend picked in the list above only starts with the next launch, so until then the list is still the running one's.",
	  "", "rendering#backends" },
	{ "Preferences/Display/Render Path", "",
	  "Forward shades each object as it is drawn. Deferred shades the whole screen "
	  "at once, which is what lifts the light count and turns on SSAO and SSR.",
	  "", "rendering#pipeline" },
	{ "Preferences/Display/Occlusion Culling", "",
	  "Skips drawing what a wall, a hill or a building is already hiding. The "
	  "picture stays the same; the draw count drops. Off by default until it "
	  "has proven itself on real scenes.",
	  "", "rendering#performance" },
	{ "Preferences/Display/Runtime Virtual Texture", "",
	  "The one switch for Runtime Virtual Textures. On: a material with an RVT Write node is painted once into pages of a "
	  "shared pool, and the RVT Read node only reads them back, so what comes before the Write node runs again only when "
	  "something there changes. Off: the RVT Write node is skipped, the RVT Read node is replaced by whatever feeds the Write "
	  "node, and the graph computes directly, the same shader as a graph without the pair.\n\n"
	  "Needs a graphics backend that can hold a virtual texture (Metal, D3D11, D3D12, Vulkan and OpenGL with enough texture "
	  "units do; the software renderer, an OpenGL driver with too few texture units or a Vulkan device at the sampler minimum "
	  "do not): there it stays off whatever this says. The export follows the same switch, so a game exported with it off "
	  "ships the direct graph. The environment variable HE_RVT=1 or 0 forces it on or off over this switch.",
	  "", "rendering#performance" },
	{ "Preferences/Display/VSync", "",
	  "Waits for the display before showing a frame: no tearing, and the frame "
	  "rate is capped to the monitor's. Off is for measuring performance.",
	  "", "rendering#performance" },
	{ "Preferences/Display/Max FPS (VSync off)", "",
	  "Upper limit on frames per second once VSync is off. A cap keeps a laptop "
	  "quiet without giving up responsiveness. 0 is unlimited.",
	  "", "rendering#performance" },
	{ "Preferences/Post-Processing/Anti-Aliasing", "",
	  "How jagged edges are smoothed. SMAA is one cheap pass; TAA is steadier in "
	  "motion but needs a velocity buffer, which falls back to SMAA on a backend "
	  "that is not ready to write one yet. FSR is AMD's temporal upscaler "
	  "(DirectX 12 and Vulkan, any GPU vendor); DLSS is NVIDIA's (NVIDIA RTX GPUs, "
	  "through NVIDIA Streamline; DLSS at Render Scale 1 is DLAA); XeSS is Intel's "
	  "(DirectX 12 and Vulkan; Intel Arc runs it on its XMX units, other GPUs with Shader "
	  "Model 6.4 through DP4a). An entry this machine cannot run is greyed out with the "
	  "reason; a config that names one falls back (DLSS/XeSS to FSR, FSR to TAA). "
	  "A game that ships with DLSS must name NVIDIA DLSS in its credits (NVIDIA's licence). "
	  "Frame generation in the packaged game follows the upscaler: AMD's with FSR, NVIDIA "
	  "DLSS Frame Generation (with Reflex) with DLSS.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/AA Sharpness", "",
	  "How much detail is pulled back after the anti-aliasing pass softened it. "
	  "Too much re-introduces the edges it just removed.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Render Scale", "",
	  "Renders the 3D view at a fraction of the window size and upscales it. The "
	  "single most effective performance dial there is; 0.75 is often invisible. "
	  "With FSR, DLSS, XeSS or MetalFX as the anti-aliasing that upscaler does it; with any "
	  "other AA (or none) the frame is anti-aliased at the smaller size and AMD FSR 1 "
	  "scales and sharpens it (AA Sharpness). On the Windows backends values above 1 count "
	  "as 1. DLSS picks its mode from it: 1 DLAA, 0.67 Quality, 0.58 Balanced, 0.5 "
	  "Performance, 0.33 Ultra Performance.",
	  "", "rendering#upscaling" },
	{ "Preferences/Post-Processing/Upscaler Quality", "",
	  "The upscalers' named modes as presets of Render Scale: Native AA 1, Quality 0.67, "
	  "Balanced 0.59, Performance 0.5, Ultra Performance 0.33. Custom means the slider sits "
	  "between them. Players can pick their own in a settings menu (Rendering.<Tech>.Upscaling.setMode).",
	  "", "rendering#upscaling" },
	{ "Preferences/Post-Processing/Frame Generation", "",
	  "Extra frames generated between two rendered ones in the packaged game: AMD's with FSR, "
	  "NVIDIA DLSS Frame Generation (with Reflex) with DLSS, Intel's with XeSS, Apple's with MetalFX "
	  "(VSync on: the game then renders at half the display's rate). It raises the frames shown, "
	  "not the frames rendered, and adds a little latency, so it pays off only below the "
	  "display's refresh rate. This is the game's default; players "
	  "change it in a settings menu (Rendering.<Tech>.FrameGen.setMode). The editor viewport never "
	  "generates frames. Greyed-out entries need another upscaler or a newer GPU.",
	  "", "rendering#upscaling" },
	{ "Preferences/Post-Processing/Dynamic Frame Generation", "",
	  "NVIDIA dynamic multi frame generation (DLSS, GeForce RTX 50): instead of a fixed multiplier, "
	  "DLSS generates as many frames each moment as the display's refresh rate needs, the Frame "
	  "Generation multiplier being the most it may use. This is the game's default; players "
	  "change it in a settings menu (Rendering.DLSS.FrameGen.setDynamic). Greyed out without "
	  "DLSS as the anti-aliasing or on a GPU that does not offer it.",
	  "", "rendering#upscaling" },
	{ "Preferences/Post-Processing/Specular AA", "",
	  "Tames the sparkle that fine, shiny detail produces in motion, by widening "
	  "the highlight where the surface curves too fast for the pixel.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Specular AA Strength", "",
	  "How aggressively that is done. Too high and polished surfaces go dull.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Bloom", "",
	  "Lets bright areas bleed light into what surrounds them, the way a camera "
	  "does.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Bloom Threshold", "",
	  "How bright a pixel has to be before it blooms. Low values make the whole "
	  "image glow, which is rarely what is wanted.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Bloom Intensity", "",
	  "How much of the bloom is added back on top of the image.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/AO", "",
	  "Ambient occlusion: darkens the creases and contact points that ambient "
	  "light cannot reach. It is what stops objects looking as if they float.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/AO Method", "",
	  "SSAO is the cheapest. HBAO follows the surface horizon and is more "
	  "accurate; GTAO is the most accurate and the most expensive.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/AO Radius", "",
	  "How far, in world units, a surface looks for neighbours that might be "
	  "shadowing it. Large radii darken whole surfaces rather than their creases.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/AO Intensity", "",
	  "How dark the occlusion gets. Past 1 it stops reading as shadow and starts "
	  "reading as dirt.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Depth of Field", "",
	  "Blurs what is nearer or farther than the focus distance, the way a camera "
	  "lens does. Near things spill over the background; the background never "
	  "bleeds over a sharp foreground. OpenGL and Metal.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Focus Distance", "",
	  "How far from the camera, in metres, the picture is sharpest.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Focus Range", "",
	  "How deep the fully sharp band around that distance is, in metres. The "
	  "blur then ramps up over the same distance again on either side.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Aperture", "",
	  "The lens's f-number. f/1.4 blurs everything outside the band heavily, "
	  "f/22 leaves almost everything sharp.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Motion Blur", "",
	  "Streaks the picture along the camera's movement between two frames, the "
	  "way a real shutter does. Only the camera counts: an object crossing a "
	  "still camera stays sharp. Every backend but the software renderer.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Shutter", "",
	  "How much of one frame's motion goes into the streak. 0.5 is the classic "
	  "film shutter; 1 smears the full frame's worth.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Max Blur", "",
	  "The longest streak allowed, in pixels at 720p. Keeps a camera cut from "
	  "wiping the whole screen for a frame.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/Screen-Space Reflections", "",
	  "Reflects what is already on screen in wet and polished surfaces. What is "
	  "off screen cannot be reflected — that is the method's limit, not a bug.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/SSR Intensity", "",
	  "How strongly the screen-space reflection is blended in.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/SSR Max Roughness", "",
	  "The roughest surface still worth reflecting into. Rough surfaces scatter "
	  "so much that the reflection costs more than it shows.",
	  "", "rendering#postfx" },
	{ "Preferences/Post-Processing/SSR Quality", "",
	  "How many steps each reflection ray takes. More steps reach further before "
	  "the reflection gives up and fades.",
	  "", "rendering#performance" },
	{ "Preferences/Global Illumination/Global Illumination (ray-traced, Metal)", "",
	  "Ray-traced bounce light: colour carried from lit surfaces into the shadows "
	  "around them. Needs a ray-tracing capable GPU.",
	  "", "rendering#lighting" },
	{ "Preferences/Global Illumination/GI Indirect Intensity", "",
	  "How much of that bounced light is applied. Above 1 rooms glow from their "
	  "own walls.",
	  "", "rendering#lighting" },
	{ "Preferences/Global Illumination/GI Light Radius (deg)", "",
	  "How large the light source is treated as being, in degrees. Wider means "
	  "softer, more diffuse indirect shadows.",
	  "", "rendering#lighting" },
	{ "Preferences/Global Illumination/GI Shadow Quality", "",
	  "Shadow rays per pixel toward the sun. More rays calm the shimmer at soft "
	  "shadow edges; on GPUs without hardware ray tracing every extra ray costs "
	  "as much as the first.",
	  "", "rendering#performance" },
	{ "Preferences/Global Illumination/GI Reflections (ray-traced)", "",
	  "Traced reflections instead of screen-space ones: they can show what is "
	  "behind the camera, at the cost of tracing the scene.",
	  "", "rendering#postfx" },
	{ "Preferences/Global Illumination/GI Refl Intensity", "",
	  "How strongly the traced reflection is blended in.", "", "rendering#postfx" },
	{ "Preferences/Global Illumination/GI Refl Max Roughness", "",
	  "The roughest surface still traced. Above it the cheaper approximation "
	  "takes over.",
	  "", "rendering#postfx" },
	{ "Preferences/Global Illumination/GI Refl Quality", "",
	  "Rays per pixel for the traced reflections — the dial between noise and "
	  "frame time.",
	  "", "rendering#performance" },
	{ "Preferences/Global Illumination/GI Refl Bounces (Metal)", "",
	  "How many times a reflection ray may bounce on. Two is enough for a mirror "
	  "facing a mirror to look right.",
	  "", "rendering#performance" },
	{ "Preferences/Global Illumination/GI Refl Blur", "",
	  "Smooths the traced reflections before they are composited, which is what "
	  "hides the noise a low ray count leaves.",
	  "", "rendering#postfx" },
	{ "Preferences/Effects/GPU Weather Particles", "",
	  "Simulate rain and snow on the GPU. Far more drops for the same frame time; "
	  "it needs a backend that can do it, and falls back quietly where it cannot.",
	  "", "rendering#weather" },
	{ "Preferences/Effects/Particle Density", "",
	  "How many of the particles every emitter and the weather would spawn are drawn: 1 is "
	  "all of them, 0.25 a quarter. The VFX quality area's one value; Low and Medium lower it.",
	  "", "rendering#weather" },
	{ "Preferences/Effects/Weather Sounds in Edit Mode", "",
	  "Hear the scene's weather (rain, wind, snow, storm, thunder) in the edit-mode "
	  "viewport as well as in Play. Turn it off when a rain loop is in the way; the "
	  "Weather component's own Weather Sounds switch is the one that counts in Play.",
	  "", "rendering#weather" },
	{ "Preferences/Team/Find Sessions on the Local Network", "",
	  "Announce and discover collaboration sessions on this network, so joining "
	  "needs no address. Off, a session is still reachable by its id and code.",
	  "", "collaboration#discovery" },
	{ "Preferences/Team/Sync Large Assets (Meshes, Textures, Audio)", "",
	  "Send the big files to peers as well as the small ones. Off, everybody needs "
	  "their own copy of the meshes and textures — but joining is instant.",
	  "", "collaboration#bigassets" },
	{ "Preferences/Remote Control/Allow External Tools to Control This Editor", "",
	  "Lets a program on this machine drive the editor: place and move objects, "
	  "set properties, author HorizonCode. Loopback only and token-guarded, but "
	  "while it is on, anything running as you may change the scene. Off by "
	  "default on purpose.",
	  "", "collaboration#remote-control" },
	{ "Preferences/Remote Control/Listening Port", "",
	  "0 lets the system pick, which is normal — the port is published in the "
	  "endpoint file with the token. Pin one only for a client that cannot read "
	  "that file. Fixed while the listener is up.",
	  "", "collaboration#remote-control" },
	{ "Preferences/Remote Control/Try Again", "",
	  "Reopens the listener after a failed start — the setting is on but the port "
	  "could not be taken, and nothing retries that on its own.",
	  "", "collaboration#remote-control" },
	{ "Preferences/Remote Control/Add to Claude", "",
	  "Tells the Claude command line tool about this editor, so a Claude session "
	  "on this machine can drive it. It writes one entry with this installation's "
	  "paths; press it again after moving the editor, and turn the switch above on "
	  "before asking Claude to connect.",
	  "", "collaboration#remote-control" },
	{ "Preferences/Remote Control/Look for Claude Again", "",
	  "Searches for the Claude command line tool once more. For the case where it "
	  "was installed while this editor was already running — the search happens "
	  "when the page opens, and nothing notices an install on its own.",
	  "", "collaboration#remote-control" },
	{ "Preferences/Team/Largest Asset to Transfer (MB)", "",
	  "The ceiling on a single transferred file. Anything above it is skipped and "
	  "reported rather than holding up the session.",
	  "", "collaboration#bigassets" },
	{ "Preferences/Viewport/Camera Speed", "",
	  "How fast the editor's fly camera moves, in units per second. The viewport "
	  "toolbar's speed field is the same value.",
	  "", "editor#viewport" },
	{ "Preferences/Viewport/Pointer Device", "",
	  "Whether the preview panes expect a mouse or a trackpad. On a trackpad a "
	  "two-finger swipe steers and zoom moves behind the modifier key.",
	  "", "editor#preferences" },
	{ "Preferences/Input/Stick Deadzone", "",
	  "How far a gamepad stick must be pushed before it counts as moved. It is "
	  "what stops a worn stick from drifting the camera on its own.",
	  "", "systems#input" },
	{ "Preferences/Input/Trigger Deadzone", "",
	  "The same for the analogue triggers.", "", "systems#input" },
	{ "Preferences/Appearance/UI Font Scale", "",
	  "Scales the editor's entire interface. For a high-resolution display, or "
	  "simply for reading comfort.",
	  "", "editor#preferences" },
	{ "Preferences/Content Browser/Keep CPU Asset Cache", "",
	  "Keeps mesh and texture data in main memory after it has been uploaded to "
	  "the GPU. It costs RAM and saves a re-read.",
	  "", "advanced#assets" },
	{ "Preferences/Content Browser/Generate LODs on Import", "",
	  "When a static mesh is imported, also make simplified versions of it at 50, "
	  "25 and 10 % of the triangles, kept inside the mesh's asset. Reimporting "
	  "a mesh that already has them refreshes them. Off by default: it makes every "
	  "import slower and every mesh bigger. Generate LODs in the Content Browser does "
	  "the same for a mesh that is already in the project.",
	  "", "editor#preferences" },
	{ "Preferences/Content Browser/Refresh Interval (s)", "",
	  "How often the Content Browser re-checks the project folder for files "
	  "changed outside the editor.",
	  "", "editor#content-browser" },
	{ "Preferences/Autosave/Autosave", "",
	  "Writes a recovery copy of the edited scene, and of every asset tab with "
	  "unsaved edits (scripts, C++ classes, materials, widgets, HorizonCode "
	  "classes, input, types, themes, animation assets), into the project's "
	  "Saved/Autosave folder at a fixed interval. The files themselves are never "
	  "written by the timer: saving stays your decision. A real save or a clean "
	  "exit removes the copy; after a crash it is what the next start can "
	  "restore from.",
	  "", "editor#preferences" },
	{ "Preferences/Autosave/Autosave Interval (s)", "",
	  "Seconds between two recovery copies. The scene's copy is only written when "
	  "the scene has changed since the last one; an asset tab's is rewritten while "
	  "the tab has unsaved edits. Ten seconds is the floor: below "
	  "that, writing the scene is itself the pause it was meant to spare you.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Success Feedback", "",
	  "When a save you made, a build, an import, a HorizonCode compile, a commit "
	  "or push, or the last step of the tutorial has just worked, the middle of "
	  "the footer says so for about a second and a half (\"Saved\", \"Build "
	  "succeeded\", \"Imported 3 assets\", \"Compiles clean\", \"Committed and "
	  "pushed\", \"Tutorial complete\") and then goes back to \"Ready\". "
	  "Nothing opens, nothing takes focus and nothing waits for it. Saves by an "
	  "MCP client or a script, the autosave, failed builds and compiles that "
	  "found a problem show nothing (each can have a sound of its own, see "
	  "Build Failed Sound and Compile Failed Sound). Off: no feedback at all, "
	  "no sound, no pulse and no progress counted.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Compile Moment", "",
	  "\"Compiles clean\" in the footer when the Compile button of a HorizonCode "
	  "graph (level script, Game Instance, a class or a widget's script) found "
	  "nothing that would keep it from shipping compiled. A compile that found "
	  "a problem shows nothing here: the graph already jumps to the node. Off: "
	  "not shown, but the day still counts as one you worked on.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Commit Moment", "",
	  "\"Committed\", \"Pushed\" or \"Committed and pushed\" in the footer when "
	  "a commit or push you started in the Source Control panel went through. "
	  "Pull and fetch say nothing, and neither does a commit whose automatic "
	  "push failed (the panel says why). Commits are counted per day for the "
	  "Recent Days Tooltip. Off: not shown, still counted.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Tutorial Moment", "",
	  "\"Tutorial complete\" in the footer once, when the last step of the "
	  "interactive tutorial is done. Single steps keep their own \"Done.\" in "
	  "the tutorial card. Off: not shown, still counted.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Visual Cues", "",
	  "The moment's line in the middle of the footer (\"Saved\", \"Build "
	  "succeeded\", \"Imported 3 assets\") and the thin line under it, with its "
	  "check mark and light edge below. Off: the footer stays on \"Ready\" and "
	  "the progress counters, the sound (if on) still plays and counting goes "
	  "on. The tab check, the import highlight and the problem pulse have "
	  "switches of their own.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Check Mark", "",
	  "A small check drawn beside the footer line, so \"it worked\" does not "
	  "rest on the green alone. It is written in a sixth of a second, or "
	  "appears whole with reduced motion, and fades with the line. Saving "
	  "again right after does not draw it again. The same check is written "
	  "into a HorizonCode graph's \"Compiles clean\" readout after Compile.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Light Edge", "",
	  "One thin line of light along the top edge of the footer that spreads "
	  "from the middle and fades within about half a second when the line "
	  "appears. One pulse, never a blink; left out with reduced motion.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Tab Check on Save", "",
	  "When you save, the \" *\" behind the saved tab's name turns into a small "
	  "check for about half a second, right where you are looking. Undoing back "
	  "to the saved state is not a save and shows none.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Highlight Imports", "",
	  "Assets an import just wrote get a green frame in the Content Browser "
	  "that fades after about two seconds, so you can find them. The frame "
	  "starts when the tile comes into view, as long as that is within half a "
	  "minute of the import.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Reduced Motion", "",
	  "Follow System: when the system asks for reduced motion (macOS: "
	  "Accessibility \xe2\x96\xb8 Display \xe2\x96\xb8 Reduce motion; Windows: "
	  "Animation effects off), check marks appear whole at once and the light "
	  "edge, the rolling numbers and the shrinking line under the footer text "
	  "are left out; fades stay. Off: always the full motion. Nothing here ever "
	  "blinks either way.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Success Sound", "",
	  "Short, quiet sounds when a save, a build, an import, a HorizonCode "
	  "compile, a commit or push or the tutorial worked, when a build or a "
	  "compile failed, and when a problem arrives while you are in another "
	  "app; each can be switched off below. Off by default, and works "
	  "with or without Visual Cues. At most one sound every two seconds; saves "
	  "are heard at most every twenty seconds, and the same moment again right "
	  "after is not heard at all. Silent during Play. The editor plays these on "
	  "an output of its own: the project's volume and mute do not change them, "
	  "and the output is only opened while this is on.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Sound Volume", "",
	  "How loud the feedback sounds are, from silent to full. The slider follows "
	  "your ear: half way sounds about half as loud. Zero plays nothing.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Save Sound", "",
	  "A soft tick when you save. It is the sound you would hear most, so it is "
	  "the quietest and shortest, and at most one every twenty seconds.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Build Sound", "",
	  "A two-note chime when a build succeeded, played only while the editor is "
	  "in the background: a build you watched finish needs no sound, one you "
	  "switched away from does.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Build Failed Sound", "",
	  "Two calm notes going down when a build failed, played only while the "
	  "editor is in the background, so you know to come back and look. The "
	  "Build window and the problem notification say what went wrong, as "
	  "always.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Import Sound", "",
	  "A short pop when files were imported as assets. The same sound for one "
	  "file or fifty.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Compile Sound", "",
	  "Two short notes stepping up when the Compile button of a HorizonCode "
	  "graph found nothing to fix. It plays with the editor in front, since the "
	  "compile runs on your click; quieter than the build chime.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Compile Failed Sound", "",
	  "The same two notes stepping down, with a softer start, when the Compile "
	  "button found a problem. The graph jumps to the node and its red halo "
	  "pulses once (Problem Pulse); the sound is for when you look away while "
	  "it runs. No buzzer, no low note.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Commit Sound", "",
	  "Three rising notes when a commit or push you started in the Source "
	  "Control panel went through. Like the build sounds it only plays while "
	  "the editor is in the background: a push can take a while, and one you "
	  "watched finish needs no sound.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Tutorial Sound", "",
	  "The build chime with a third note on top when the last step of the "
	  "interactive tutorial is done. Once per run through the tutorial.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Problem Sound", "",
	  "Two quiet knocks when a new problem arrives in the notifications behind "
	  "the footer bell, played only while the editor is in the background (in "
	  "front of it the bell's ring says it, see Problem Pulse) and at most once "
	  "every thirty seconds, however many errors arrive at once.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Drag and Drop Sound", "",
	  "Short, quiet cues for drag and drop in the HorizonCode graphs (Level "
	  "Script, Game Instance, classes, widget graphs): a blip when a wire or a "
	  "variable is picked up, a light tick over a pin it would connect to and a "
	  "muted one over a pin it would not, a snap when it lands and a falling "
	  "blip when the drop is cancelled or refused. Once per event, never per "
	  "frame; dragging a node around stays silent. Same volume and mute as the "
	  "other feedback sounds. Preview plays all five in a row.",
	  "", "horizoncode#graphs" },
	{ "Preferences/Feedback/Show Notification Popups", "",
	  "On (the default): an important notification shows as a small card in the "
	  "bottom-right corner for a few seconds without taking the keyboard, and a "
	  "critical one as a dialog you have to acknowledge. Off: none of that — every "
	  "notification goes to the notification centre only (the bell in the footer, "
	  "which still counts and rings). Buttons like Join or Retry are then on the "
	  "rows in the centre. Popups that are up when you switch this off close at once.",
	  "", "editor#notifications" },
	{ "Preferences/Feedback/Problem Pulse", "",
	  "When a new problem arrives in the notifications, one thin ring widens "
	  "around the footer bell and fades within about half a second; with "
	  "reduced motion it only fades. When a HorizonCode compile found a "
	  "problem, the red halo of the node it jumps to brightens once. One "
	  "pulse each, never a blink; the bell's colour and count stay as they "
	  "were.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Preview", "",
	  "Play this sound once at the current volume, whether its switch is on or "
	  "not, so you can hear it without waiting for a save, build, import, "
	  "compile, commit or problem.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Mute Editor Sounds", "",
	  "Silence the sounds the editor plays on its own output (the feedback "
	  "sounds above) at once, and keep each sound's own switch as it is for "
	  "when you unmute. Clips you audition in the Audio Editor and your "
	  "project's audio play through the project's mixer and are not affected.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Show Progress", "",
	  "Beside \"Ready\" in the footer: how many builds succeeded today, and from "
	  "the second day on how many days in a row you have saved, built, "
	  "imported, compiled or committed something or finished the tutorial. A "
	  "day counts from its first such action, not from "
	  "opening the editor. No points, no levels, nothing shared: the numbers "
	  "stay in this computer's editor settings. Off hides them; they keep "
	  "counting while Success Feedback is on, and Success Feedback off stops "
	  "both.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Counter Tick", "",
	  "When a counter beside \"Ready\" goes up, only that number lights up "
	  "green for about half a second and the old one rolls away (with reduced "
	  "motion it only lights up). It waits until the moment's line is gone. "
	  "There is no bar and no goal to fill.",
	  "", "editor#preferences" },
	{ "Preferences/Feedback/Recent Days Tooltip", "",
	  "Rest the mouse on the counters beside \"Ready\" to see the last seven "
	  "days: a dot for each day you saved, built, imported, compiled or "
	  "committed something or finished the tutorial, that day's successful "
	  "builds, and in green below them its commits (a row that only appears "
	  "once there were any). It only appears while you hover, never on its "
	  "own.",
	  "", "editor#preferences" },
	{ "Graph Appearance/Detailed", "",
	  "How a variable is drawn in a HorizonCode graph's list: name and type on "
	  "two lines, with the type written out and coloured. The default.",
	  "", "horizoncode#graphs" },
	{ "Graph Appearance/Compact", "",
	  "Name and type on one line instead. Half the height per variable, so a long "
	  "list stays readable without scrolling.",
	  "", "horizoncode#graphs" },
	// ── Preferences » Editor » Shortcuts ─────────────────────────────────────
	{ "Shortcuts/Search", "",
	  "Narrows the list to the actions whose name, group or key contains this. "
	  "\"ctrl\" finds every shortcut that uses the modifier.",
	  "", "editor#preferences" },
	{ "Shortcuts/Reset All", "",
	  "Puts every shortcut back to the key it shipped with, in one go. Each row "
	  "has its own Reset for one at a time.",
	  "", "editor#preferences" },
	{ "Shortcuts/Reset", "",
	  "Puts this one shortcut back to its default. Only shown on a row you have "
	  "changed.",
	  "", "editor#preferences" },
	{ "shortcuts.binding", "Shortcut",
	  "The keys that trigger this action. Click, then press the new combination: "
	  "Esc keeps the old one, Backspace removes the shortcut altogether. Gold "
	  "means changed from the default; red means another action in the same "
	  "place answers to the same keys, and hovering says which.",
	  "", "editor#preferences" },
	{ "Preferences/Restore Defaults", "Restore Defaults",
	  "Puts the settings in the category you are looking at back the way they "
	  "shipped. Only this category, and only the ones the engine owns — your "
	  "pinned settings and the project itself are untouched.",
	  "", "editor#preferences" },

	// ── Preferences » Editor » Source Control ────────────────────────────────
	// The one-time setup page: is git usable on this machine, and is this
	// project in a repository. Its own scope rather than "Preferences" because
	// its labels are about a repository, not about the editor — and because the
	// three entries this page used to have were keyed "Preferences/…" and never
	// resolved: no scope is open on that path at all.
	{ "Source Control/Recheck##git", "Recheck",
	  "Looks for git and git-lfs again. Press this after installing one of them, "
	  "rather than restarting the editor.",
	  "", "editor#preferences" },
	{ "Source Control/Save Identity", "Save Identity",
	  "Writes your name and email into git's global configuration. git records "
	  "who made each change and refuses to commit without them, so this is asked "
	  "once and then holds for every project on this machine.",
	  "", "editor#preferences" },
	{ "Source Control/Initialize Git repository", "Initialize Git repository",
	  "Turns the project folder into a git repository. It also writes a "
	  ".gitignore, so the engine's own output stays out of it, and a "
	  ".gitattributes, so meshes, textures and audio go through Git LFS instead "
	  "of being stored whole in every commit.",
	  "", "editor#preferences" },
	{ "Source Control/Name##gh", "Name",
	  "What the repository will be called on GitHub. It defaults to the project "
	  "folder's name, which is nearly always the answer.",
	  "", "editor#preferences" },
	{ "Source Control/Private", "",
	  "Create the new repository as private. It can be made public later on the "
	  "hosting side; the other direction is the awkward one.",
	  "", "editor#preferences" },
	{ "Source Control/Create & push", "Create & push",
	  "Creates the repository on the GitHub account you signed in with above, "
	  "points this project at it and pushes what is committed. Needs the GitHub "
	  "sign-in; there is no token to type.",
	  "", "editor#preferences" },
	// "Clone from GitHub..." and the dialog it opens (GitCloneDialog.cpp), which
	// pushes this same scope — the reverse of Create & push, one chapter.
	{ "Source Control/Clone from GitHub...", "",
	  "Opens a list of the repositories on your GitHub account. The one you pick "
	  "is cloned into a new folder, Git LFS assets included, and opened as a "
	  "project. The project open now is not touched.",
	  "", "editor#preferences" },
	{ "Source Control/Browse##clone", "Browse",
	  "Choose the folder the clone goes INTO. A new folder with the name below "
	  "is made there for the repository.",
	  "", "editor#preferences" },
	{ "Source Control/Clone", "",
	  "Clones the chosen repository into the folder shown above it, which must "
	  "be new or empty, then downloads its Git LFS assets. It uses your GitHub "
	  "sign-in, and so do later pushes and pulls. Once started it cannot be "
	  "stopped.",
	  "", "editor#preferences" },
	{ "Source Control/Download LFS assets again", "",
	  "The repository was cloned but its large files were not downloaded — "
	  "git-lfs was missing or the connection dropped. This fetches only what is "
	  "still missing.",
	  "", "editor#preferences" },
	{ "Source Control/Open project", "",
	  "Opens the project in the cloned folder, even though some of its large "
	  "files may still be placeholders.",
	  "", "editor#preferences" },
	{ "Source Control/Set##remote", "Set",
	  "Points the project at a repository that already exists — GitHub, GitLab, "
	  "Azure DevOps, anything git can push to. Use this instead of Create & push "
	  "when somebody else made the repository.",
	  "", "editor#preferences" },
	{ "Source Control/Save token", "Save token",
	  "Stores an access token for pushing and pulling on GitLab, Azure DevOps "
	  "and other hosts (github.com uses the GitHub sign-in instead). It goes "
	  "straight into the system keychain through git's credential helper; the "
	  "engine keeps no copy and no project or engine file ever contains it.",
	  "", "editor#preferences" },
	// The GitHub sign-in (GitHubSignIn.cpp, GitHubSignInView.cpp): the account
	// row on this page and in the clone dialog, and the code dialog itself.
	{ "Source Control/Sign in with GitHub...", "Sign in with GitHub",
	  "Signs the editor in to your GitHub account without a token to create by "
	  "hand. You get a short code, approve it on github.com in your browser, and "
	  "the editor receives access to your repositories and gists. It is kept in "
	  "git's credential helper (the system keychain), where git finds it for "
	  "every push and pull.",
	  "", "editor#github" },
	{ "Source Control/Sign Out", "Sign Out",
	  "Removes the GitHub token from git's credential helper, so neither the "
	  "editor nor git on this machine uses it any more. GitHub still lists "
	  "Horizon Engine under Settings \xe2\x96\xb8 Applications until you revoke it "
	  "there.",
	  "", "editor#github" },
	{ "Source Control/Copy Code & Open GitHub", "Copy Code & Open GitHub",
	  "Puts the code on the clipboard and opens GitHub's device page in your "
	  "browser. Paste the code there and approve. The editor notices on its own.",
	  "", "editor#github" },
	{ "Source Control/Copy Code", "Copy Code",
	  "Puts the code on the clipboard, for when the browser is on another "
	  "machine or already open.",
	  "", "editor#github" },
	{ "Source Control/Get a new code", "Get a new code",
	  "The old code ran out (they last about fifteen minutes). Asks GitHub for a "
	  "fresh one.",
	  "", "editor#github" },
	{ "Source Control/Try again", "Try again",
	  "Starts the sign-in over with a fresh code.",
	  "", "editor#github" },
	// The clone dialog loads the list on its own once signed in; this asks again.
	{ "Source Control/Refresh##repos", "Refresh",
	  "Asks GitHub again for every repository your sign-in can see \xe2\x80\x94 yours, "
	  "and those of organisations you belong to \xe2\x80\x94 newest first. The list "
	  "loads by itself when the dialog opens; use this after creating a repository "
	  "on GitHub, or when loading failed.",
	  "", "editor#github" },
	{ "Source Control/Push automatically after each commit", "",
	  "Send every commit to the remote as it is made. Convenient alone, and a "
	  "way to publish half-finished work when several people share the branch.",
	  "", "editor#preferences" },
	{ "Source Control/Check the remote for new commits periodically", "",
	  "Poll for what the others have pushed, so the footer's status is about the "
	  "repository rather than about the last time you looked.",
	  "", "editor#preferences" },

	// ── Project Settings ─────────────────────────────────────────────────────
	// The tab that edits the PROJECT (Edit ▸ Project Settings). Everything on
	// Preferences follows the editor from project to project; these travel with
	// the project and into the build it exports. Each page pushes its own scope
	// ("Shadows", "Physics", …), so a key here is "<page>/<label>".
	//
	// The five pages below write Config/ProjectSettings.json; the four after
	// them (Collision Layers, Permissions, Application, Fonts) write the .heproj
	// and moved here from Preferences with their keys unchanged.
	// ── Game ▸ General ───────────────────────────────────────────────────────
	{ "Project General/Project name", "Project name",
	  "The project's name — the .heproj's file name, and what the export derives "
	  "the bundle name from. Shown here so the page says whose settings these "
	  "are; it is changed by renaming the project in the Project Hub, not typed "
	  "over.",
	  "", "editor#preferences" },
	{ "Project General/Title", "Title",
	  "What the game calls itself to a player: the window title, the name a "
	  "launcher shows. Leave it empty and the project name is used, which is "
	  "what every build has done so far.\n\n"
	  "Saved to Config/ProjectSettings.json, which the export ships next to the "
	  "game data: the packaged game titles its window with it, and the export "
	  "writes it as the display name of the .app, the .desktop entry and the "
	  "Windows registration. The folder, the .hpak and the save directory keep "
	  "the project name, so retitling a game strands nobody's saves.",
	  "", "editor#preferences" },
	{ "Project General/Show a splash while starting", "Show a splash while starting",
	  "Shows your picture while the game loads, from the first moment until its "
	  "first frames are on screen. Without it a shipped game shows a black "
	  "rectangle for as long as the renderer and the first frames take, which is "
	  "seconds. A script can keep it up longer with Hold Loading Screen.\n\n"
	  "It only opens when a picture is set: with no logo the splash would draw "
	  "the engine's own wordmark, and the engine does not advertise itself "
	  "inside your game. Saved to Config/ProjectSettings.json.",
	  "", "export#overview" },
	{ "Project General/Splash style", "Splash style",
	  "Small window: a panel in the middle of the screen with your picture as a "
	  "logo, the title, the subtitle and the name of the step that is running.\n\n"
	  "Fills the game's window: a loading picture in the place of the game's own "
	  "window, the whole screen in fullscreen. The picture is scaled to cover it "
	  "and keeps its proportions, so its edges are cut off on a screen of another "
	  "shape. Over it only a thin progress bar and the subtitle; no word of the "
	  "engine's. Use a picture at least as large as the screen, and keep what "
	  "matters away from the edges. Saved to Config/ProjectSettings.json.",
	  "", "export#overview" },
	{ "Project General/Local players", "Local players",
	  "How many people play on this machine (couch co-op). When play starts the "
	  "engine makes one Player per local player: that many instances of the "
	  "project's Player class, or at least one per class when there are several "
	  "(sorted by asset path; the last class fills the remaining seats). Player 2 "
	  "and up read only their own gamepad, player 1 also the keyboard and mouse. "
	  "Saved to Config/ProjectSettings.json.",
	  "", "horizoncode#players" },
	{ "Project General/Fixed timestep", "Fixed timestep",
	  "The step of every object's Fixed Tick event (onFixedTick in C++, Lua and "
	  "Python), in game seconds. Each frame runs as many whole steps as its game "
	  "time holds and carries the remainder, so logic in Fixed Tick advances at "
	  "the same rate whatever the frame rate; a pause stops it. The default, "
	  "0.0167 s (60 a second), is what a project without the setting uses.\n\n"
	  "Saved to Config/ProjectSettings.json and used in the editor's Play and in "
	  "the exported game alike.",
	  "", "horizoncode#hosts" },
	{ "Project General/Max fixed steps", "Max fixed steps",
	  "How many Fixed Ticks one frame may run. A frame that holds more (a "
	  "loading hitch, a breakpoint) runs this many and drops the rest of its "
	  "time instead of carrying it, so a slow frame cannot snowball into ever "
	  "more catch-up work. Multiplied by the time scale while the game runs "
	  "faster than real time. Default 5.\n\n"
	  "Saved to Config/ProjectSettings.json.",
	  "", "horizoncode#hosts" },
	{ "Project General/Cook static entities", "Cook static entities",
	  "On by default. When on, the export finds the meshes that never change while the game runs "
	  "(no script, animation, physics body, replication or level of detail, and no "
	  "such parent) and ships that list inside each scene. The game then draws them "
	  "from a flat block of ready data instead of walking every entity each frame, "
	  "and skips the analysis at load. A scene exported without it loads and draws "
	  "exactly as before.\n\n"
	  "An entity that a script or the engine API changes afterwards, or that gets a "
	  "script, an animator or a body, falls back to normal handling on its own. "
	  "Saved to Config/ProjectSettings.json as game.cookStaticEntities. The editor "
	  "viewport is not affected; HE_COOK_STATIC=1 is the editor's switch.",
	  "", "export#overview" },
	{ "Project General/Splash image", "Splash image",
	  "A PNG the splash shows, project-relative (Content/Splash.png). The export "
	  "copies it beside project.hcfg as Splash.png; the game reads it from "
	  "there. A file outside the project is stored with its absolute path and "
	  "does not travel with the project — copy it into Content/ instead.",
	  "", "export#overview" },
	{ "Project General/Subtitle", "Subtitle",
	  "The small line under the title on the splash, or over the progress bar "
	  "when it fills the game's window — a version, a studio name, a tagline. "
	  "Free text; it is not the bundle version, which never reaches the running "
	  "game. Empty = no line.",
	  "", "export#overview" },
	{ "Project General/Browse...", "Browse",
	  "Pick the PNG in a file dialog. Choosing one inside the project stores "
	  "the path relative to it.",
	  "", "editor#preferences" },
	{ "Project General/Default language", "Default language",
	  "The language a new player starts in, until they choose one in the game "
	  "(Engine.Localization.setLanguage). On \"The player's system language\" the "
	  "game asks the operating system and takes the best match its string tables "
	  "have. Used by the exported game and by Play. Saved to "
	  "Config/ProjectSettings.json as game.defaultLanguage.",
	  "", "export#overview" },
	{ "Project General/Scene", "Startup scene",
	  "The scene the game opens with — and the one the editor opens when the "
	  "project loads. Listed are the .hescene files under Content. An export "
	  "profile may name a different scene for its own build; this is the "
	  "project's default.",
	  "", "export#profiles" },
	{ "Project General/Rescan", "Rescan",
	  "Reads the Content folder again for scenes. The list is made once when the "
	  "page opens, so a scene saved since then is not in it until you press this.",
	  "", "editor#preferences" },
	// ── Game ▸ Anti-Cheat ────────────────────────────────────────────────────
	// The host's side of a multiplayer session: what it refuses to believe from
	// a client and what it does about it. Off by default, which is the host as
	// it always was; the numbers below are read only once the switch is on.
	{ "Anti-Cheat/Enable anti-cheat", "Enable anti-cheat",
	  "On, the host scores what every client sends — more inputs than a client "
	  "can produce, simulated time running ahead of the clock, moves faster than "
	  "the entity's Max Speed — and acts on the policy below when a score "
	  "crosses a level. Off, the same refusals still happen (the host never "
	  "trusted a client's position) but nothing is counted, reported or kicked, "
	  "which is how every session ran before this page existed.\n\n"
	  "Saved to Config/ProjectSettings.json and read by whoever hosts: the "
	  "editor in Play as host and the exported build alike.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Check client integrity at join", "Check client integrity at join",
	  "A joining client sends the hashes of its executable, its engine libraries "
	  "and every pak; the host compares them with its own, because in a "
	  "listen-server both run the same packaged build. A mismatch is an "
	  "observation with the file's name. Catches an edited script or asset and "
	  "a swapped library; it cannot catch a patched executable, which would "
	  "send the right hashes anyway. Does nothing while anti-cheat is off, and "
	  "nothing in the editor, where there is no packaged build to hash.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Clock tolerance", "Clock tolerance",
	  "How much faster than real time a client's simulated time may run, as a "
	  "fraction, before it counts as a stretched clock: 0.15 allows 15 %. Clocks "
	  "drift and a client under load sends long frames, both of which only ever "
	  "make the ratio SMALLER — only a speed hack pushes it up. Lower is "
	  "stricter and closer to flagging an honest machine.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Clock window", "Clock window",
	  "The span, in seconds, over which simulated time is compared with the "
	  "clock. It has to be seconds and not a frame: after a network stall the "
	  "client's queued commands arrive in one burst, and their time adds up to "
	  "exactly what the host waited. Three seconds absorbs a stall; a much "
	  "longer window notices a speed hack later.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Max inputs per second", "Max inputs per second",
	  "More input commands than this in a second are dropped, not applied. Four "
	  "times a 60 Hz client's rate by default, so a burst after a stall still "
	  "fits; a client that sends this many steadily is not a game client.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Score half-life", "Score half-life",
	  "Every observation adds its weight to the connection's score, and the score "
	  "halves every this many seconds. A single hitch therefore fades out; only "
	  "a pattern keeps the score up. Shorter forgives faster and needs a denser "
	  "pattern to reach a level.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Suspect at", "Suspect at",
	  "The score at which a connection becomes Suspect — the first level that "
	  "produces a report and runs its policy row. A starting value from "
	  "reasoning, not measurement: run with a log-only policy first and read "
	  "what real players score before you let this level kick anyone.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Confirmed at", "Confirmed at",
	  "The score at which Suspect becomes Confirmed, with its own policy row. "
	  "Kept at or above Suspect at, otherwise Suspect could never be reached. "
	  "Hard is not a score level: a frame that does not parse or input for an "
	  "entity the client does not own is Hard on its own, whatever the score.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Policy Event", "Event",
	  "Raise OnCheatDetected — in HorizonCode, Lua, Python and C++ — with the "
	  "report's ticket, so the game can look at it and, in the same frame, "
	  "replace the rest of this row with its own response. Log is always on and "
	  "has no box.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Policy Telemetry", "Telemetry",
	  "Queue the report for upload to the Telemetry URL below. Nothing is sent "
	  "while that URL is empty. Reports carry the connection, the level, the "
	  "score and the recent observations; never a join secret, key material or a "
	  "player name the game did not attach itself.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Policy Flag", "Flag",
	  "Mark the connection as \"for review\": its score and the flag are readable "
	  "by the game and show in later reports. No effect on play — a marker for "
	  "a human or a handler to act on.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Policy Kick", "Kick",
	  "Disconnect the client after a notice with the reason, at the end of the "
	  "frame so a handler can still overrule it. Off by default on Suspect and "
	  "Confirmed, whose thresholds are unmeasured starting values; on for Hard, "
	  "which no hitch, burst or clock can produce.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Policy Ban", "Ban",
	  "Kick, and refuse the same client for the rest of THIS session. There is no "
	  "player identity to remember across sessions, so a lasting ban is the "
	  "game's to keep; this one ends with the host.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Telemetry URL", "Telemetry URL",
	  "Where reports go when a policy row has Telemetry ticked: an HTTPS "
	  "endpoint that receives them as JSON, buffered and sent from a background "
	  "thread. Empty means no telemetry at all, which is the default. This is "
	  "the engine's own setting and not the scripts' Network permission on the "
	  "Permissions page — the two are kept apart on purpose.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Rule Name", "Rule name",
	  "The row's name. The engine cannot know what damage or loot means, so the "
	  "game declares the value here once. The per-claim check that looked a row "
	  "up by this name is not part of the 0.8 Engine API (it always allowed the "
	  "claim); the table is kept for it.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Rule Min", "Min",
	  "The smallest value a single claim may carry. Anything below fails the "
	  "check and counts as the rule's level.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Rule Max", "Max",
	  "The largest value a single claim may carry; kept at or above Min. A hit "
	  "for 10,000 against a Max of 100 fails before the game ever sees it.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Rule Per second", "Per second",
	  "The most the values of this rule may add up to in one second from one "
	  "player, whatever each claim says on its own. 0 does not check the rate.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Rule Level", "Level",
	  "What a violation counts as. Suspect and Confirmed add weight to the "
	  "score like any engine observation; Hard is for values where a single "
	  "violation is proof — a currency that jumps from 0 to a billion — and "
	  "runs the Hard policy row at once.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Remove rule", "Remove rule",
	  "Takes the rule out. A game that still calls check() with its name gets "
	  "true — no rule, no check — so remove the call as well.",
	  "", "collaboration#gameplay" },
	{ "Anti-Cheat/Add Rule", "Add Rule",
	  "Adds an empty row. Name it after the value the game will ask about, then "
	  "set its range and rate; the row is saved as you go, and a nameless row "
	  "is simply never matched.",
	  "", "collaboration#gameplay" },
	// ── Game ▸ Multiplayer ───────────────────────────────────────────────────
	// What a session of this project IS. Every number here is read the moment a
	// session STARTS, so an edit reaches the next Play as Host and never the one
	// already running.
	{ "Multiplayer/Default port", "Default port",
	  "The port a host opens when nothing else names one — the editor's Play as "
	  "Host, a packaged game started with --host, a script calling Engine.Net.Session.host "
	  "without a number. 47824 is deliberately one above the port sessions "
	  "announce themselves on, so a single firewall rule can name the pair.\n\n"
	  "0 means \"let the system pick a free one\", which is what two instances on "
	  "the same machine need; the port that was actually opened is then in the "
	  "log and in the Play menu.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Max players", "Max players",
	  "How many players fit, counting the host. Somebody joining a full session "
	  "is refused with a reason they can read, not silently dropped.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Connection timeout", "Connection timeout",
	  "How long a peer may go completely silent before the session gives up on "
	  "it. A player whose connection dies sends nothing at all, and over UDP "
	  "that is indistinguishable from a quiet moment — this is where the line "
	  "is drawn. Short turns a brief hiccup into a disconnect; long leaves "
	  "everybody else waiting for somebody whose cable is out.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Tick rate", "Tick rate",
	  "How many times a second the host sends the state of the entities with "
	  "Replication switched on. Bandwidth grows with it in a straight line, so "
	  "this is the biggest single lever on what a session costs; much below 20 "
	  "and the smoothing between snapshots becomes visible as remote players "
	  "lagging behind what they do.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/World extent", "World extent",
	  "Half the width of the area positions are packed for, in metres from the "
	  "origin. A position is sent as a whole number of tiny steps across this "
	  "range, which is what makes it nine bytes instead of twelve — and why "
	  "anything outside it is CLAMPED on the way over. It has to contain the "
	  "playable area comfortably; making it larger costs precision, not bytes.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Interpolation delay", "Interpolation delay",
	  "How far in the past a client draws the OTHER players, so it always has "
	  "two snapshots to move between instead of waiting for the next one. This "
	  "is what makes remote players glide rather than jump — and it is also "
	  "exactly how far behind what they are doing you see them, which is why "
	  "a shooter keeps it small and a slower game can afford more.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Correction snap distance", "Correction snap distance",
	  "A client moves its OWN character the moment you press a key and the host "
	  "confirms it a round trip later. When the two disagree by more than this, "
	  "the character is put straight where the host says, because easing away a "
	  "large error looks like sliding on ice. Smaller snaps more often and more "
	  "visibly; larger lets a big error linger.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Correction smoothing", "Correction smoothing",
	  "And how quickly a SMALL disagreement is eased away, as a fraction of it "
	  "per second. Higher follows the host more closely and shows more of the "
	  "correction; 0 leaves the error standing until the next one replaces it.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Max pending inputs", "Max pending inputs",
	  "How many movements a client keeps after sending them, so it can replay "
	  "them against a correction that arrives later. At 60 frames a second, 64 "
	  "is about a second of round trip; past that the connection is the problem "
	  "and a bigger buffer only delays noticing it.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Announce on the local network", "Announce on the local network",
	  "The host says it is there on the local network, so a second instance can "
	  "offer it in a list instead of somebody typing an address. Only the "
	  "session's name, its project and its port travel — the join code never "
	  "does, and without the code nobody gets in.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Register with the session directory", "Register with the session directory",
	  "For a session played over the internet, where an announcement on the "
	  "local network reaches nobody.\n\n"
	  "STORED BUT NOT YET READ: the directory is wired up in a later step of "
	  "the multiplayer work. Until then a session is found on the local network "
	  "or by its address, whatever this says.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Ask the router to open the port", "Ask the router to open the port",
	  "Automatic port forwarding (UPnP, NAT-PMP, PCP), so players outside the "
	  "local network can reach a host that sits behind a router.\n\n"
	  "STORED BUT NOT YET READ: same later step as the directory above. A host "
	  "on the internet needs the forwarding set up by hand for now.",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Relay server (host:port)", "Relay server (host:port)",
	  "A relay server that every connection of a game session goes through, "
	  "for when the host cannot open a port. Empty is the default: the host "
	  "opens a UDP port and players connect to it directly.\n\n"
	  "With an address, nobody opens a port: the host registers the session on "
	  "the relay and players connect out to it, finding the session by the join "
	  "code alone; the address and port of the Join dialog are not used. The "
	  "session then runs over TCP, so it arrives a little later under packet "
	  "loss than direct UDP. Everyone needs the same relay, which only passes "
	  "encrypted bytes along. Port 7777 if none is given.\n\n"
	  "A script can leave the relay out for one session, for playing in the home "
	  "network: Engine.Net.Session.setUseRelay(false).",
	  "", "collaboration#gameplay" },
	{ "Multiplayer/Max remote calls per second", "Max remote calls per second",
	  "What one client may ask the host to run per second before the excess "
	  "counts as suspicious — the rate limit on calling a function across the "
	  "wire.\n\n"
	  "Measured over a two-second window, so a burst after a stall does not "
	  "count as an attack. A client past the limit has its extra calls dropped "
	  "and the overage weighed against it, exactly like a flood of input.",
	  "", "collaboration#gameplay" },
	// ── Settings sorting: project graphics, input, viewport quality ──────────
	{ "Project Graphics/This project sets its own graphics", "This project sets its own graphics",
	  "Off, the exported build ships the graphics of whoever exports it (their "
	  "Preferences) and every editor previews the project with its own values — "
	  "the way every project has worked so far. On, the rows on this page are the "
	  "project's answer: they are written into Config/ProjectSettings.json, go "
	  "into the exported build's config.json and are what the viewport previews "
	  "with, unless the user chose their own values under Preferences » Viewport "
	  "Quality.\n\n"
	  "Switching on starts from the values the editor shows right now, so nothing "
	  "jumps. Switching off leaves the project's values in the file, unused.",
	  "", "export#overview" },
	{ "Input/This project sets its own deadzones", "This project sets its own deadzones",
	  "Off, the game uses the deadzones of the machine it runs on: your "
	  "Preferences in the editor, the defaults in an exported build. On, play mode "
	  "and the exported game both use the stick and trigger deadzones below, so "
	  "what you tuned is what ships. Switching on starts from your current values.",
	  "", "" },
	{ "Input/Stick Deadzone", "Stick Deadzone",
	  "How far a stick must be pushed before the game sees it move. Below this "
	  "the stick reads exactly zero; above it the value is re-scaled so full tilt "
	  "still reaches 1. Raise it for worn sticks; lower it for finer low-speed "
	  "control.",
	  "", "" },
	{ "Input/Trigger Deadzone", "Trigger Deadzone",
	  "How far a trigger must be pulled before the game sees it. Below this it "
	  "reads zero; the rest of the travel is re-scaled to 0–1.",
	  "", "" },
	{ "Viewport Quality/Same as the project", "Same as the project",
	  "The viewport previews with the values of the open project's graphics "
	  "pages when the project sets its own, so what you see is what it ships. A "
	  "project that sets none is previewed with your own values. The rows on the "
	  "page are locked while this is on and a project's values are showing.",
	  "", "" },
	{ "Viewport Quality/My own values", "My own values",
	  "The viewport previews with the values on this page even when the project "
	  "sets its own — for a machine that cannot carry the project's bloom and "
	  "global illumination. Only the preview changes: exporting still writes the "
	  "project's values, and play mode follows the project.",
	  "", "" },
	// ── Rendering ▸ Defaults ─────────────────────────────────────────────────
	{ "Render Defaults/Use the editor's settings", "Use the editor's settings",
	  "On, the packaged build boots with the window and backend this editor's "
	  "Export dialog holds at export time — the way every export has worked, and "
	  "what a project that never opened this page keeps doing. Off, the window "
	  "and backend below are the project's answer, on every machine it is "
	  "exported from.\n\n"
	  "Saved to Config/ProjectSettings.json. With this off, the Export dialog "
	  "shows the project's window and backend instead of its own rows and writes "
	  "them into the build's config.json. How the game looks (anti-aliasing, "
	  "bloom, ambient occlusion, GI) is the project's on the Quality, "
	  "Post-Processing and Reflections & GI pages.",
	  "", "export#overview" },
	{ "Render Defaults/Width", "Width",
	  "The window's width in pixels when the game starts windowed. Ignored in "
	  "fullscreen, where the display decides.",
	  "", "export#overview" },
	{ "Render Defaults/Height", "Height",
	  "The window's height in pixels when the game starts windowed.",
	  "", "export#overview" },
	{ "Render Defaults/Window mode", "Window mode",
	  "Windowed opens a frame of the size above. Fullscreen takes the display. "
	  "Borderless is a frameless window covering the display — the choice for "
	  "fast alt-tabbing, and for an application that draws its own title bar.",
	  "", "export#overview" },
	{ "Render Defaults/VSync", "VSync",
	  "Whether the game waits for the display's refresh before presenting a "
	  "frame. On removes tearing and caps the rate at the refresh rate; off "
	  "runs as fast as it can.",
	  "", "rendering#performance" },
	{ "Render Defaults/Graphics backend", "Graphics backend",
	  "Which graphics API the packaged build renders through. The platform "
	  "default is the right answer almost always; a backend the target machine "
	  "cannot create falls back to that default at start with a line in the "
	  "log. The names are the same ones Preferences » Display offers.",
	  "", "rendering#backends" },
	// ── Rendering ▸ Shadows ──────────────────────────────────────────────────
	{ "Shadows/Shadow distance", "Shadow distance",
	  "How far from the camera the sun's shadows reach, in metres. Beyond it "
	  "nothing casts a shadow. The cascades share this range, so a longer "
	  "distance spreads the same texels thinner — 250 is what the engine has "
	  "always used.\n\n"
	  "Saved to Config/ProjectSettings.json and read by the renderer as you "
	  "edit.",
	  "", "rendering#shadows" },
	{ "Shadows/Cascades", "Cascades",
	  "How many shadow maps the distance is cut into: a sharp one near the "
	  "camera, coarser ones further out. More cascades means sharper shadows up "
	  "close and more depth passes per frame. Three is the engine's default and "
	  "its ceiling: every cascade consumer is built for three.",
	  "", "rendering#shadows" },
	{ "Shadows/Resolution", "Resolution",
	  "Texels along one edge of each cascade's shadow map. 2048 is the default; "
	  "4096 sharpens the far cascades at four times the memory and the fill.",
	  "", "rendering#shadows" },
	{ "Shadows/Split blend", "Split blend",
	  "Where the cascade boundaries fall. 0 spaces them evenly over the shadow "
	  "distance, 1 places them logarithmically — most of the maps close to the "
	  "camera, where one texel covers the least ground. 0.5 is the usual "
	  "compromise.",
	  "", "rendering#shadows" },
	{ "Shadows/Slope bias", "Slope bias",
	  "The depth offset that grows with the angle between a surface and the "
	  "light, so a surface lit at a grazing angle does not stripe with its own "
	  "shadow. Raise it for acne, lower it if shadows detach from their casters.",
	  "", "rendering#shadows" },
	{ "Shadows/Minimum bias", "Minimum bias",
	  "The depth offset a surface facing the light straight on still gets. The "
	  "floor under the slope bias — the number that matters on flat ground under "
	  "a high sun.",
	  "", "rendering#shadows" },
	// ── World ▸ Quality ──────────────────────────────────────────────────────
	{ "Quality/Quality preset", "Quality preset",
	  "One word for the whole quality bundle. Low and Medium save frame time on slower machines, High is the everyday setting, Ultra turns every effect up. A preset writes shadows, anti-aliasing, render scale, ambient occlusion, reflections, global illumination and texture and material detail together, and makes this project's graphics its own.\n\n"
	  "Change any single value afterwards and the preset reads Custom. Picking Custom keeps the values as they are. Scripts change the player's choice at run time with Set Quality Level (Overall).",
	  "", "rendering#quality" },
	{ "Quality/Anti-aliasing", "Anti-aliasing",
	  "How edges are smoothed: Off, FXAA (cheap blur of edges), SMAA (sharper, a bit dearer), TAA (uses earlier frames, softest and best on thin detail, Metal and OpenGL) or MetalFX (Metal only). A method the backend cannot do falls back to the next simpler one.",
	  "", "rendering#quality" },
	{ "Quality/Render scale", "Render scale",
	  "How large the picture is drawn before it is put on screen, as a fraction of the window. Below 1 draws fewer pixels and upscales, which is the cheapest way to gain frames; above 1 draws more and shrinks, a costly supersample.",
	  "", "rendering#quality" },
	{ "Quality/Shadow resolution", "Shadow resolution",
	  "Texels along one edge of each cascade's shadow map: the same value as Shadows ▸ Resolution. 2048 is the engine's default; 4096 sharpens the far cascades at four times the memory and fill.",
	  "", "rendering#quality" },
	{ "Quality/Shadow distance", "Shadow distance",
	  "How far from the camera the sun's shadows reach, in metres: the same value as Shadows ▸ Shadow distance. Beyond it nothing casts a shadow.",
	  "", "rendering#quality" },
	{ "Quality/Shadow cascades", "Shadow cascades",
	  "How many shadow maps the distance is cut into: the same value as Shadows ▸ Cascades. More is sharper close to the camera and costs one more depth pass each; three is the ceiling.",
	  "", "rendering#quality" },
	{ "Quality/Ambient occlusion", "Ambient occlusion",
	  "Darkens creases and contact points where ambient light cannot reach. Costs a screen-space pass per frame. The radius, strength and method are on Post-Processing.",
	  "", "rendering#quality" },
	{ "Quality/Screen-space reflections", "Screen-space reflections",
	  "Reflections of what is already on screen, on glossy surfaces. Cheap next to ray-traced ones, but cannot show what is off screen. Used where the backend supports it (Metal deferred in the first version).",
	  "", "rendering#quality" },
	{ "Quality/Reflection quality", "Reflection quality",
	  "How many steps the reflection ray takes: Low 16, Medium 32 with a blur, High 64 with glossy blur. More steps find thinner detail and cost more.",
	  "", "rendering#quality" },
	{ "Quality/Global illumination", "Global illumination",
	  "Light that bounces between surfaces, so a sunlit floor tints the wall beside it and shadows are not pure black. The most expensive effect in this list; used where the backend can ray trace.",
	  "", "rendering#quality" },
	{ "Quality/GI shadow quality", "GI shadow quality",
	  "How many sun rays are traced per pixel for the shadow mask of global illumination: Low 1, Medium 2, High more. More rays reduce flicker in soft shadow edges and cost a full trace each.",
	  "", "rendering#quality" },
	{ "Quality/GI reflections", "GI reflections",
	  "Ray-traced reflections that include global illumination, so a mirror shows bounced light too. Needs ray tracing hardware support; where there is none the setting does nothing.",
	  "", "rendering#quality" },
	{ "Quality/GI reflection quality", "GI reflection quality",
	  "The resolution and ray count of the ray-traced reflections: Low raw, Medium blurred, High glossy with temporal smoothing. Each step costs noticeably more.",
	  "", "rendering#quality" },
	{ "Quality/GI reflection bounces", "GI reflection bounces",
	  "How many times a reflection ray may bounce between mirrors, 1 to 4. Metal only; OpenGL traces one segment. Each extra bounce adds a full trace.",
	  "", "rendering#quality" },
	{ "Quality/Texture quality", "Texture quality",
	  "How much texture detail the game uses. Low and Medium keep material textures off their finest two or one mip levels, so they read blurrier and take less memory bandwidth. High uses every level, as the engine always did. Acts on Metal today; a texture without a mip chain does not change.",
	  "", "rendering#quality" },
	{ "Quality/Material quality", "Material quality",
	  "Switches expensive material features off on weaker machines. Materials with procedural noise (the water and landscape graphs) use fewer noise octaves at Low and Medium and all four at High, and a Quality Level node lets a material graph branch on the level itself. Acts on every render backend through the shared material parameters.",
	  "", "rendering#quality" },
	{ "Quality/Automatic quality", "Automatic quality",
	  "Lets the game lower and raise its own quality level to hold a frame rate. A frame rate that stays below the target for about two seconds steps the level down; a long steady stretch (about fifteen seconds) tries one level up, and a level that just failed is left alone for a minute. Saved with the project, but not part of the preset. The player can turn it off by picking a preset, and the editor viewport never uses it.",
	  "", "rendering#quality" },
	{ "Quality/Target frame rate", "Target frame rate",
	  "The frame rate automatic quality tries to hold. A game that meets it for a long time may try a higher level; one that misses it steps down.",
	  "", "rendering#quality" },
	{ "Quality/Lowest level", "Lowest level",
	  "The level automatic quality never goes below, however slow the machine is.",
	  "", "rendering#quality" },
	{ "Quality/Highest level", "Highest level",
	  "The level automatic quality never goes above, however fast the machine is.",
	  "", "rendering#quality" },
	// ── World ▸ Virtual Texture ──────────────────────────────────────────────
	{ "Virtual Texture/Native near view on tile landscapes", "Native near view on tile landscapes",
	  "The native near view for a Tile Landscape: its ground close to the camera is drawn with the material itself instead of "
	  "from pages, which is sharper from close up. Off by default, because a tile landscape changes material a whole patch "
	  "(128 m and more) at a time, so much more ground than the near radius is computed in place: about a fifth more frame "
	  "time for the ground. Turn it on when the ground right at the camera looks soft and the frame time allows it.",
	  "", "rendering#performance" },
	{ "Virtual Texture/Pool size", "Pool size",
	  "How many pages the pool holds, shared by every landscape: each page is 136 x 136 pixels in three layers, about "
	  "0.22 MB, so 512 pages are 108 MB of video memory. A pool that is too small shows up on this page as a request "
	  "count and an orange line: the farthest pages are then not painted and that part of the landscape stays on its "
	  "own material.\n\n"
	  "Changing it rebuilds the pool and repaints every page, so pick it once.",
	  "", "rendering#performance" },
	{ "Virtual Texture/Texel size", "Texel size",
	  "How much ground one pixel of the finest page covers. 0.25 m is a pixel the size of a hand span on the screen from a "
	  "walking camera; each finer step (12.5, 6.3, 3.1, 1.6 cm) doubles the detail. The finest level is only kept within a "
	  "short distance of the camera: up to where one of its texels still covers a screen pixel (about 15 m at 1.6 cm on a "
	  "1080-pixel image), each coarser level twice as far, so a finer texel costs pages close by, not over the whole landscape. 0.5 m and 1 m are the coarse end. Where the "
	  "backend reports which pages the image actually reads (Metal), those are painted, within the same distance bands. "
	  "A landscape too large for the finest choice (over 2048 pages a side) gets the finest texel that fits.\n\n"
	  "Changing it rebuilds the pool and repaints every page, so pick it once.",
	  "", "rendering#performance" },
	{ "Virtual Texture/Near radius", "Near radius",
	  "How far around the camera the landscape is kept at the finest level, in metres. Beyond it coarser levels are used, "
	  "four times fewer pages per step. A larger radius needs more pages (see the pool size) and paints more after a "
	  "change; changes to it apply at once, without rebuilding anything.",
	  "", "rendering#performance" },
	{ "Virtual Texture/Pages per frame", "Pages per frame",
	  "The most pages one frame may paint, over every landscape together: the budget that spreads a first fill or the "
	  "repaint after a stroke over several frames instead of one long one. A higher number finishes sooner and makes the "
	  "frames it works in longer. The status line on this page shows what the last painting cost.",
	  "", "rendering#performance" },
	// ── Physics ▸ Simulation ─────────────────────────────────────────────────
	{ "Physics/Fixed rate", "Fixed rate",
	  "How many simulation steps a second of game time is cut into, whatever "
	  "the frame rate. Higher is more accurate and more expensive; 60 is what "
	  "every project has run at. A rate rather than a step length because 60 is "
	  "exact and 0.01667 is not.\n\n"
	  "Saved to Config/ProjectSettings.json and read on every step, in the "
	  "editor's Play and in the exported build alike — the two cannot simulate "
	  "at different rates.\n\n"
	  "Below about 40 Hz a step is longer than the physics engine likes (it asks "
	  "for at most 1/60 s per collision step), so the engine splits it into "
	  "several collision steps on its own: 30 Hz runs two, 10 Hz six.",
	  "", "systems#physics" },
	{ "Physics/Physics threads", "Physics threads",
	  "How many threads work on one simulation step, the one that runs the game "
	  "included. Auto leaves about half the cores to streaming, rendering and "
	  "audio and uses at most four physics workers beside the game thread; 1 "
	  "simulates on the game thread alone.\n\n"
	  "The result of the simulation is the same whatever the number — only the "
	  "time a step takes changes — so this is safe to tune for a machine. The "
	  "environment variable HE_PHYSICS_THREADS overrides it for one run, which "
	  "is what a benchmark or a bug report wants.\n\n"
	  "Saved to Config/ProjectSettings.json; the editor's Play and the exported "
	  "build read the same value.",
	  "", "systems#physics" },
	{ "Physics/Physics budget", "Physics budget",
	  "How many milliseconds one simulation step may spend on the work around the "
	  "physics engine itself: the character controllers' update, scene queries "
	  "(raycasts, sweeps, overlaps) and adding or removing the bodies of streamed "
	  "cells. It does not limit the simulation: the fixed rate and the physics "
	  "threads do that.\n\n"
	  "When the budget is spent, the characters that have not been updated yet "
	  "wait for the next step and are then updated with the time they missed, so "
	  "they walk and fall the same distance, a step or two later. The ones that "
	  "waited longest go first. The first 32 characters are always updated, so "
	  "an ordinary game never notices the budget; it is there for crowds. Scene "
	  "queries and streaming cannot wait (a script wants its answer now), so "
	  "they are counted against the budget and leave less for the characters.\n\n"
	  "Off applies no limit. What the budget spent and put off is shown in the "
	  "Performance Profiler under Overview, Physics budget. The environment "
	  "variable HE_PHYSICS_BUDGET_MS overrides this for one run.\n\n"
	  "Saved to Config/ProjectSettings.json; the editor's Play and the exported "
	  "build read the same value.",
	  "", "systems#physics" },
	{ "Physics/Gravity", "Gravity",
	  "The acceleration every rigid body is under, in metres per second squared "
	  "along X, Y and Z. Earth is 0, −9.81, 0. A character controller falls by "
	  "its own component's gravity value on purpose — a floaty player in "
	  "ordinary gravity is a design choice.",
	  "", "systems#physics" },
	{ "Physics/Earth", "Earth",
	  "Puts gravity back to 0, −9.81, 0.",
	  "", "systems#physics" },
	{ "Physics/Floating origin radius", "Floating origin radius",
	  "Positions are 32-bit floats: 30 km from the origin objects start to shake "
	  "by a pixel, at 250 km a walking step is rounded away. With a radius set, "
	  "the exported game moves the whole world back by whole multiples of it "
	  "once the camera is further out than this on any axis — entities, physics "
	  "bodies, particles, trails, rain, the rig camera, nav agents — and keeps "
	  "the absolute offset itself. Savegames and multiplayer carry absolute "
	  "positions, the navmesh is queried with the offset added.\n\n"
	  "0 is off, the default. What does not move along: positions a script "
	  "keeps in its own variables, keyframes that set a top-level entity's "
	  "position, and GPU particles — each jumps by the shift. The editor and its "
	  "Play keep absolute coordinates. 5 000–10 000 m is a good radius.",
	  "", "systems#physics" },
	// ── Audio ▸ Buses ────────────────────────────────────────────────────────
	// ── Physics ▸ Collision Layers ───────────────────────────────────────────
	{ "Collision Layers/Name", "Layer name",
	  "What this channel is called, everywhere it is offered. The NUMBER is what "
	  "a scene stores, so renaming a layer relabels it and moves nothing. Leave "
	  "one empty and it reads back as its built-in name, which for the five "
	  "presets is Default, Player, Trigger, Character or Terrain.",
	  "", "systems#physics" },
	{ "Collision Layers/Everything Collides", "Everything Collides",
	  "Ticks every box in the matrix again, which is the state a new project "
	  "starts in. The names are left alone. The way back out of a matrix with "
	  "most of it switched off.",
	  "", "systems#physics" },
	{ "Permissions/Files outside the project", "Files outside the project",
	  "Off, a script reads and writes only inside the project's Saved folder — an "
	  "absolute path is simply refused. On, it may name any path on the machine.\n\n"
	  "This is about what a SCRIPT may name on its own, never about what a PERSON "
	  "may choose: a file somebody picks in a file dialog is allowed either way, "
	  "because choosing it IS the permission. Most applications never need this "
	  "switch — they need the dialog.\n\n"
	  "Open Database and Write PDF are the exception today: they need this switch "
	  "for every path, one inside the project included, and a file picked in a "
	  "dialog does not count for them.",
	  "", "editor#preferences" },
	{ "Permissions/Run other programs", "Run other programs",
	  "Whether Run Program and Open URL work. Off, they do nothing and say so in "
	  "the log.\n\n"
	  "Find Program is deliberately outside this: asking whether something is "
	  "installed runs nothing, so a script can still say \"this needs git\" — "
	  "which is the message somebody needs in order to decide whether to grant "
	  "the permission at all.",
	  "", "editor#preferences" },
	{ "Permissions/Network access", "Network access",
	  "Whether HTTP Get and HTTP Post work. Off, they start no request, answer "
	  "ticket 0 and say so in the log.\n\n"
	  "This is the scripts' own network access. It has nothing to do with the "
	  "engine's multiplayer sessions, which have their own settings.",
	  "", "editor#preferences" },
	{ "Application/Icon", "Icon",
	  "The name of one of the engine's built-in icons — the same names <icon=…> "
	  "uses in a rich text label. The export GENERATES the icon from it: a .icns "
	  "for macOS, an .ico for Windows and a .png the runtime uses as its window "
	  "icon, all from one picture on a coloured plate.\n\n"
	  "So there is nothing to draw and nothing to keep in three formats. Leave it "
	  "empty and the export writes no icon at all, which is what it did before "
	  "this existed.",
	  "", "editor#preferences" },
	{ "Application/Plate color", "Plate color",
	  "The rounded square the icon sits on. The icon itself is white on a dark "
	  "plate and near-black on a light one, so this is one choice and not two — "
	  "white on yellow is not an option somebody should be able to pick by "
	  "accident.",
	  "", "editor#preferences" },
	{ "Application/Bundle identifier", "Bundle identifier",
	  "What the system calls this application: CFBundleIdentifier on macOS, and "
	  "the name every later per-app setting hangs off. Empty derives "
	  "com.horizonengine.<project>, which is what every export did before this "
	  "field existed — set it to your own reverse domain once you have one.\n\n"
	  "Changing it after release makes the system treat the result as a DIFFERENT "
	  "application: new settings, new permissions, new place in the Dock.",
	  "", "editor#preferences" },
	{ "Application/Version", "Version",
	  "CFBundleShortVersionString and CFBundleVersion in the exported bundle. "
	  "Free-form text; \"1.4\" and \"1.4.2\" are both fine.",
	  "", "editor#preferences" },
	{ "Application/Icon file", "Icon file",
	  "A PNG of your own instead of the generated icon: every size (16 to 512) "
	  "and every container — .icns, .ico, the window's .png — is resampled from "
	  "it, so one picture is enough. A non-square picture is centred on a "
	  "transparent square. Project-relative paths travel with the project; a "
	  "file that went missing falls back to the generated icon rather than to "
	  "no icon at all.",
	  "", "editor#preferences" },
	{ "Application/Browse...", "Browse",
	  "Pick the PNG in a file dialog. Choosing one inside the project stores "
	  "the path relative to it.",
	  "", "editor#preferences" },
	{ "Application/Extension", "Extension",
	  "The file ending this type owns, without the dot: \"hnote\". Letters and "
	  "digits only, because the system's own name for the type is derived from "
	  "it — the UTI on macOS, the MIME type on Linux, the ProgId on Windows — and "
	  "those may not contain anything else.\n\n"
	  "Deriving rather than asking is deliberate: three names that can disagree "
	  "with each other is how a file ends up opening in the wrong application.",
	  "", "editor#preferences" },
	{ "Application/Name", "Name",
	  "What a file dialog calls this type — \"Horizon Note\", not \"hnote\". It "
	  "is what somebody reads in an Open panel and in the Get Info window.",
	  "", "editor#preferences" },
	{ "Application/Icon##doc", "Icon",
	  "The built-in icon these files wear, on the same plate as the application. "
	  "Empty gives them the application's own icon, which is fine — a folder of "
	  "files that all look alike is only a problem once there are two types.",
	  "", "editor#preferences" },
	{ "Application/Remove", "Remove",
	  "Drops this file type. The declaration disappears from the next export; a "
	  "system that already learned the association keeps it until something "
	  "replaces it, which is the system's business and not the export's.",
	  "", "editor#preferences" },
	{ "Application/Add file type", "Add file type",
	  "Adds a file type this application owns. It takes effect at the next "
	  "export: a declaration only means something to a system that has an "
	  "application installed to read it.",
	  "", "editor#preferences" },
	{ "Fonts/Regular", "Regular",
	  "Ordinary body text, and the setting a new project starts with. It is also "
	  "what makes <b> in rich text visible: a bold run is drawn in the same "
	  "family's Bold, which only looks like anything if the text around it is "
	  "not already bold.",
	  "", "editor#preferences" },
	{ "Fonts/Bold", "Bold",
	  "What the engine has always drawn, so a project made before this setting "
	  "existed keeps it and nothing moves.\n\n"
	  "With Bold as the base weight there is nothing bolder to reach for, so <b> "
	  "draws the same letters. That is deliberate: the alternative is a second "
	  "atlas holding the same glyphs and a tag that pretends.",
	  "", "editor#preferences" },
	{ "Fonts/Greek", "Greek",
	  "Adds the Greek alphabet to the font atlas. Off by default, like Cyrillic: "
	  "the base set (Latin, its umlauts and accents, the punctuation and the Euro "
	  "sign) is always there, and everything past it costs room in a texture "
	  "every project pays for.\n\n"
	  "A character the atlas does not carry draws nothing at all — no box, no "
	  "gap in the width — so a Greek label in a project that never ticked this "
	  "is simply blank.",
	  "", "editor#preferences" },
	{ "Fonts/Cyrillic", "Cyrillic",
	  "Adds the Cyrillic alphabet to the font atlas. See Greek above for what the "
	  "base set already covers.\n\n"
	  "Both take effect when the atlas is baked, which happens once per run. The "
	  "exported application bakes on its own start and gets this immediately; "
	  "this editor session has to be restarted, and the page says so when that "
	  "is the case.",
	  "", "editor#preferences" },

	// ── Preferences » Editor » Tool Status ───────────────────────────────────
	// One table of every external thing the editor leans on. The rows are text;
	// only these two are controls.
	{ "Tool Status/Fix", "Fix",
	  "Goes where this row can be put right — the page that installs the tool, "
	  "or the dialog that does it for you. It only appears on rows that are not "
	  "already in order.",
	  "", "editor#preferences" },
	// The one setting on the page, under "File types" at its foot.
	{ "Tool Status/Register .heproj with this editor", "Register .heproj with this editor",
	  "Lets the editor make .heproj project files open with it when you double-click "
	  "them in the file manager. At every start it looks whether that is already so "
	  "and, only when it is not (first start, or the editor was moved or updated), "
	  "writes the registration for your user account: the HKCU registry keys on "
	  "Windows, the .desktop entry and MIME files in your XDG data folder on Linux. "
	  "No administrator rights, nothing machine-wide. If another application "
	  "already handles .heproj, the editor leaves that alone and tells you once. "
	  "Off: it never touches the file association (the scripts in the FileTypes "
	  "folder still work). macOS needs none of this; the app bundle carries it.",
	  "", "editor#project-hub" },
	{ "Tool Status/Recheck all", "Recheck all",
	  "Runs every probe again: git, the C++ toolchain, the router, and the Claude "
	  "connection. The first three are cached from startup, so this is what to "
	  "press after installing something or changing the network. The Claude check "
	  "is the one that is not free — it starts the shim and completes a real "
	  "handshake — so press it after switching Remote Control on or moving the "
	  "editor, which are the two things that change its answer.",
	  "", "editor#preferences" },

	// ── Preferences » Preview » Hardware ─────────────────────────────────────
	// A table of what this machine is, as text; only the copy button is a control.
	{ "Hardware/Graphics card to use", "Graphics card to use",
	  "Which graphics card the program starts on when the machine has more than one (a laptop with an "
	  "integrated and a dedicated card, a PC with two). \"Default (system)\" lets the system decide, as "
	  "before. A chosen card is looked up by its id when the program starts; one that is gone (removed, or "
	  "the settings moved to another PC) falls back to the default card with a warning in the log. The "
	  "change takes effect at the next start. OpenGL cannot pick a card (the drop-down is greyed and says "
	  "so): use Direct3D 11, Direct3D 12 or Vulkan. A game sets the same choice with Set Preferred GPU.",
	  "", "rendering#hardware" },
	{ "Hardware/Copy summary", "Copy summary",
	  "Puts the main facts on the clipboard as text: processor, memory, graphics card with "
	  "driver and video memory, display, and operating system. Paste it into a bug report or a "
	  "forum post. A line says \"unknown\" when the machine could not tell. Nothing is sent "
	  "anywhere; the same values are what a game reads through the hardware rows.",
	  "", "rendering#hardware" },

	// ── The tool setup dialog (ToolSetupDialog) ──────────────────────────────
	// cmake, the C++ compiler, git, Git LFS and the git identity in one list. It
	// opens at startup when something is missing and from every "Set Up…" notice.
	// Its own scope because its "Recheck" and the settings page's are the same word
	// for the same probes in two very different situations.
	{ "Tool Setup/Install", "Install",
	  "Installs this one tool with the system's package manager: winget on Windows, "
	  "Homebrew or Apple's Command Line Tools on macOS, apt, dnf, pacman or zypper "
	  "on Linux. The row names the package and says what to expect first (a "
	  "Windows permission prompt, a password dialog, Apple's installer window). It "
	  "runs in plain sight: the row shows the phase and how long it has been "
	  "running, and Install log has the installer's own output. Only one install "
	  "runs at a time.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Install All Missing", "Install All Missing",
	  "Installs every missing tool the editor can install, one after another. "
	  "cmake and the compiler go in one run, so there is one password prompt for "
	  "both. It stops at the first failure instead of asking for a password for "
	  "each of the rest. Tools the editor cannot install here are left for Manual "
	  "install below.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Retry", "Retry",
	  "Runs the install for this tool again. The log of the failed run is still "
	  "there until the new one starts.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Cancel", "Cancel",
	  "Ends the running install: winget and every installer it started are "
	  "terminated. A half-finished Visual Studio setup can be left behind; Retry "
	  "starts it again. An installer that runs with administrator rights may refuse "
	  "to end, then the install stays listed as running until it exits.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Copy Command", "Copy the install command",
	  "Puts the command on the clipboard, for running it in your own terminal "
	  "instead of letting the editor do it. Press Recheck afterwards; no restart "
	  "is needed.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Open Download Page", "Open Download Page",
	  "Opens the tool's download page in a browser, for installing it by hand.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Don't show this at startup", "",
	  "Stops this dialog appearing at startup. The tools stay missing, and "
	  "Preferences » Editor » Tool Status still says so — this only silences the "
	  "interruption. Every \"Set Up…\" notice still opens it.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Recheck", "Recheck",
	  "Looks for cmake, a compiler, git and Git LFS again, without restarting the "
	  "editor. This is what to press after installing something by hand. When "
	  "everything is found the dialog closes on its own.",
	  "", "horizoncode#compiler" },
	{ "Tool Setup/Set Up…", "Set Up…",
	  "Opens the tool setup dialog on the row of the missing tool, where it can be "
	  "installed.",
	  "", "horizoncode#compiler" },

	// ── The recovery dialog (SceneRecoveryDialog) ────────────────────────────
	// Raised at startup when the autosave (Preferences » Autosave) left a copy
	// behind. Three answers that are not symmetric, so each says what it costs.
	{ "Scene Recovery/Restore", "Restore",
	  "Loads the autosaved copy over the scene it came from, as a single undo "
	  "step: Undo takes you back to what the file on disk holds. The scene is "
	  "then unsaved until you save it yourself; nothing is written to the file "
	  "here.",
	  "", "editor#preferences" },
	{ "Scene Recovery/Delete Copy", "Delete Copy",
	  "Removes the autosaved copy for good. The scene file is not touched. "
	  "Choose this when the copy holds nothing you want to keep, for example "
	  "an experiment you had already decided against.",
	  "", "editor#preferences" },
	{ "Scene Recovery/Keep for Later", "Keep for Later",
	  "Closes the dialog and leaves the copy where it is, so it is offered "
	  "again the next time this project opens. The one answer that cannot lose "
	  "anything, which is why Escape does the same.",
	  "Esc", "editor#preferences" },

	// ── The asset recovery dialog (AssetRecoveryDialog) ──────────────────────
	// The same offer for asset tabs (scripts, materials, widgets, classes, ...).
	// Unlike the scene's Restore, this one writes the file, so it says where the
	// replaced version went.
	{ "Asset Recovery/Restore", "Restore",
	  "Writes the autosaved copy into this asset's file and reloads any tab that "
	  "shows it. The version on disk is copied to Saved/Autosave/Assets/Replaced "
	  "first, so nothing is lost if the copy turns out to be the wrong one.",
	  "", "editor#preferences" },
	{ "Asset Recovery/Delete Copy", "Delete Copy",
	  "Removes this autosaved copy for good. The asset's file is not touched.",
	  "", "editor#preferences" },
	{ "Asset Recovery/Restore All", "Restore All",
	  "Restore for every row that can be restored. A row that fails stays in the "
	  "list with the reason underneath; the others are done.",
	  "", "editor#preferences" },
	{ "Asset Recovery/Delete All", "Delete All",
	  "Removes every autosaved copy in the list. No asset file is touched.",
	  "", "editor#preferences" },
	{ "Asset Recovery/Keep for Later", "Keep for Later",
	  "Closes the dialog and leaves every copy where it is, so they are offered "
	  "again the next time this project opens. Escape does the same.",
	  "Esc", "editor#preferences" },

	// ── The material editor ──────────────────────────────────────────────────
	// The graph's nodes are drawn small, so their fields carry the shortest
	// labels anywhere in the editor: "Pow", "Off", "Tile", "Clip". A three-letter
	// label on a node is a control with no explanation at all — which is exactly
	// the case these entries exist for.
	{ "Material Node/Pow", "Power",
	  "How sharply the Fresnel effect falls off towards the middle of a surface. "
	  "1 is a soft, wide rim; higher numbers pull the brightness into a thin edge, "
	  "the way a glancing reflection actually behaves.",
	  "", "materials#nodes" },
	{ "Material Node/Tile", "Tiling",
	  "How often the texture repeats across the mesh's UVs. 1 is one copy over "
	  "the whole unwrap; 4 is sixteen copies, four in each direction.",
	  "", "materials#nodes" },
	{ "Material Node/Off", "Offset",
	  "Slides the texture across the surface. In whole tiles: 0.5 shifts it by "
	  "half a repeat. Animating this is what makes a texture scroll.",
	  "", "materials#nodes" },
	{ "Material Node/Strength", "Normal Strength",
	  "How far the normal map is allowed to tilt the surface. 1 is the map as it "
	  "was authored, 0 flattens it back to the geometry, and past 1 the bumps "
	  "start lighting themselves in ways no real surface does.",
	  "", "materials#nodes" },
	{ "Material Node/Rot", "Bombing Rotation",
	  "How far each hex of a bombed texture may be turned. 1 is any angle, 0 keeps "
	  "every copy upright and only shifts it. Turn it down for textures with a "
	  "direction in them: lit from one side, grass leaning one way.",
	  "", "materials#nodes" },
	{ "Material Node/Blend", "Bombing Blend Sharpness",
	  "How hard the seams between the hexes are. Low numbers blend wide and soft, "
	  "which also washes the texture out a little; high numbers keep each copy crisp "
	  "and the seam narrow. 7 is a good start.",
	  "", "materials#nodes" },
	{ "Material Node/Seed", "Bombing Seed",
	  "Picks a different random layout of the hexes. Give the Albedo, Normal and "
	  "Mask reads of ONE texture the same seed (and rotation and blend) so their "
	  "copies line up; give different textures different seeds so their patterns "
	  "do not repeat together.",
	  "", "materials#nodes" },
	{ "Material Node/Scale", "Noise Scale",
	  "How fine the procedural noise is. Bigger numbers mean smaller speckle: the "
	  "value is how many noise cells fit across one UV unit.",
	  "", "materials#nodes" },
	{ "Material Node/Clear", "Clear",
	  "Drops the picked texture and puts the node back on the material's own "
	  "base texture — whatever the mesh brought with it.",
	  "", "materials#nodes" },
	{ "Material Node/+ Layer", "Add Layer",
	  "Adds a paint layer to this blend node, which also adds its pin. The list "
	  "here IS the set of layers the Landscape tool offers, in this order — up to "
	  "eight, four per RGBA weightmap page (both pages travel in one texture).",
	  "", "materials#nodes" },
	{ "Material Node/Foliage Set", "Landscape Foliage Set",
	  "The foliage set (a Landscape Foliage asset) this landscape material names for "
	  "its terrain: which plants grow on which paint layer, and where. Click to pick one "
	  "or drop it from the Content Browser. The node draws nothing and changes no "
	  "shader, it only tells the Landscape tool which set belongs to this material.",
	  "", "materials#nodes" },
	{ "Material Node/Lit", "",
	  "Whether the scene's lights reach this material. Off makes it emissive-flat: "
	  "the graph's colour is the pixel, useful for skies, holograms and anything "
	  "that should not take a shadow.",
	  "", "materials#concept" },
	{ "Material Node/True", "",
	  "The value this constant hands out. It is baked into the shader, so the two "
	  "settings are two different shaders, not one shader with a branch.",
	  "", "materials#nodes" },
	{ "Material Node/Default", "",
	  "What this boolean parameter is before anything overrides it. It stays "
	  "changeable at run time, unlike the static switch.",
	  "", "materials#parameters" },
	{ "Material Node/On (default)", "",
	  "Which branch the static switch takes when nothing overrides it. Static "
	  "means the choice is made while the shader is compiled: the other branch is "
	  "not in the shader at all, so it costs nothing, and flipping this rebuilds "
	  "the shader rather than setting a value.",
	  "", "materials#nodes" },
	{ "Material Node/Set Texture", "Set Texture",
	  "Picks the texture this node samples, from the project's textures. Dragging "
	  "one onto the node from the Content Browser does the same thing.",
	  "", "materials#nodes" },
	{ "Material Node/(mesh texture)", "(mesh texture)",
	  "Leaves the slot empty, which means the node samples whatever texture the "
	  "mesh's material already carries. That is what makes one graph work for many "
	  "different meshes.",
	  "", "materials#nodes" },
	{ "Material Function/Default", "Default",
	  "What a caller's pin is worth while nothing is wired to it. One number, used "
	  "for every component of a vector input — enough for a shipped effect to mean "
	  "something the moment it is dropped into a graph, instead of showing nothing "
	  "until every pin is connected.",
	  "", "materials#functions" },
	{ "Material Node/Open Function", "Open Function",
	  "Opens the material function this node calls, in its own tab. "
	  "Double-clicking the node does the same.",
	  "", "materials#functions" },
	{ "Material Node/Preview This Node", "Preview This Node",
	  "Puts THIS node's output on the preview ball instead of the finished "
	  "material, unlit. The way to see what a branch of the graph actually "
	  "produces before it is mixed into everything else.",
	  "", "materials#editor-usage" },
	{ "Material Node/Delete Node", "Delete Node",
	  "Removes the node and every link that ran through it. The Output node "
	  "cannot be deleted — a graph without one has nothing to compile.",
	  "", "materials#editor-usage" },
	{ "Material Graph/Delete Comment", "Delete Comment",
	  "Removes the comment frame. The nodes inside it stay where they are; a "
	  "comment groups them visually and owns none of them.",
	  "", "materials#editor-usage" },

	{ "Material Parameter/..", "Parameter metadata",
	  "The range, group and hint for this parameter — everything about how it is "
	  "PRESENTED to whoever sets it later, on a material instance or from a "
	  "script.",
	  "", "materials#parameters" },
	{ "Material Parameter/Min", "",
	  "Lower end of the slider this parameter is edited with. Leave min and max "
	  "equal and it stays a free drag with no bounds at all.",
	  "", "materials#parameters" },
	{ "Material Parameter/Max", "",
	  "Upper end of that slider. It bounds the editing widget, not the shader — "
	  "a script can still write past it.",
	  "", "materials#parameters" },
	{ "Material Parameter/Group", "",
	  "A heading to file this parameter under. Parameters sharing a group are "
	  "shown together, which is what keeps a material with twenty of them "
	  "readable.",
	  "", "materials#parameters" },
	{ "Material Parameter/Tooltip", "",
	  "A sentence for whoever uses this material later. It becomes the hint on "
	  "the parameter's own row, so it is worth writing in the same voice as the "
	  "rest of the editor.",
	  "", "materials#parameters" },

	{ "Material Settings/Sort Priority", "",
	  "For a translucent material: which blended draws come later. Within one priority "
	  "the far ones are drawn first; a higher priority is drawn after every lower one, "
	  "whatever the distances. Give foam or spray lying on water a higher priority than "
	  "the water, or a lake whose middle is nearer the camera covers them.",
	  "", "materials#concept" },
	{ "Material Settings/Clip", "Clip Threshold",
	  "Where a masked material cuts: pixels whose opacity falls below this are "
	  "discarded entirely, leaving a hard edge. It is what makes leaves and "
	  "chain-link fences out of one quad.",
	  "", "materials#concept" },
	{ "Material Settings/Max Factor", "Tessellation Factor",
	  "How finely each triangle is subdivided close to the camera, so the "
	  "Displacement pin has vertices to move. 1 adds none, 64 is the most the "
	  "engine allows (the D3D11 limit). Detail costs: a factor of 16 turns one "
	  "triangle into a few hundred.",
	  "", "materials#concept" },
	{ "Material Settings/Fade Near", "Fade Near",
	  "Up to this distance from the camera, in metres, triangles get the full "
	  "Max Factor.",
	  "", "materials#concept" },
	{ "Material Settings/Fade Far", "Fade Far",
	  "From this distance on, in metres, triangles are no longer subdivided and "
	  "only the mesh's own vertices move. Between Fade Near and here the factor "
	  "falls off. It always stays above Fade Near.",
	  "", "materials#concept" },
	{ "Material Settings/Max Displacement", "Max Displacement",
	  "The furthest, in metres, the Displacement pin may push the surface in or "
	  "out. Larger heights are clamped to it. Keep it close to what the graph "
	  "really produces: shadows and lighting still see the flat mesh.",
	  "", "materials#concept" },
	{ "Material Preview/Show Material", "Show Material",
	  "Puts the finished material back on the preview ball, after Preview This "
	  "Node put a single node's output there.",
	  "", "materials#editor-usage" },
	{ "Material Preview/Load", "Load",
	  "Loads this mesh for the preview anyway. It is asked because the file is "
	  "large: the whole mesh stays in memory and goes to the GPU. The read runs "
	  "in the background, so the editor keeps working while it happens.",
	  "", "materials#editor-usage" },

	// ── The UI designer ──────────────────────────────────────────────────────
	// The layout fields here are the one part of the editor whose labels CHANGE
	// with the state of another control: anchor an element across a whole side
	// and "Position X" becomes "Left/Right", because on a stretched axis the
	// element has no position, it has two margins. Each shape gets its own
	// entry, and each says why it is the shape it is.
	// The gesture, not a control: a drop zone has no label to hover, so this one
	// is asked for by key from the "(?)" beside the tree's heading. The coverage
	// audit counts labelled widgets and therefore never sees it — which is the
	// reason it has to be written deliberately rather than waiting to go red.
	{ "ui.hierarchy-drop", "Moving widgets in the tree",
	  "Drag a row onto another one to move that widget. A row has THREE zones, "
	  "not one: the middle of a container puts the widget inside it, and the top "
	  "and bottom edges put it in front of or behind that row among its siblings "
	  "— which is how a Spacer lands BETWEEN two children of a Vertical Box "
	  "instead of only ever at the end. Every other widget — a label, an image, "
	  "a slider — can hold children too, it just has a narrower middle, so that "
	  "dropping between two of them stays easy; only a List View has no inside. "
	  "The line drawn while you drag is where the widget would land. The whole "
	  "subtree moves, and it stays where it was on the canvas: its anchor is "
	  "kept and its position re-expressed in the new parent.\n\n"
	  "Without dragging: Alt+Up / Alt+Down move the selection among its "
	  "siblings, Alt+Left takes it out of its parent, Alt+Right puts it into "
	  "the sibling above, and Ctrl+Shift+M (Move To) picks any target by name. "
	  "On the canvas, hold Ctrl (Cmd) while dragging to let go INTO the widget "
	  "under the pointer; a widget a layout box places is carried that way by "
	  "a plain drag.\n\n"
	  "What the order then means depends on the parent. In a box, a grid or "
	  "another layout container it is the layout order, top to bottom or left to "
	  "right. In a Panel, on a Button or at the top level it is the DRAWING "
	  "order — of two overlapping elements on the same Layer, the later one is "
	  "on top — so the same gesture is how you put one picture in front of "
	  "another without touching a number.",
	  "", "ui#designer" },
	{ "UI Hierarchy/Canvas", "Canvas",
	  "The root of the widget tree. Selecting it selects nothing in particular, "
	  "which is what puts the canvas settings in the details panel; dropping a "
	  "widget on it moves that widget out to the top level, at the end. To put "
	  "one between two top-level widgets, drop on one of their rows instead.",
	  "", "ui#designer" },
	{ "UI Hierarchy/Open Widget", "Open Widget",
	  "Opens the widget this element embeds in a tab of its own, where it is "
	  "edited; every place that embeds it follows. A double click on it on the "
	  "canvas does the same.",
	  "", "ui#designer" },
	{ "UI Palette/List", "List",
	  "Shows the components as rows of one line (a small picture and the whole "
	  "name) instead of tiles, so about three times as many fit. Click again for "
	  "the tiles. Remembered like the panel sizes.",
	  "", "ui#designer" },
	{ "UI Hierarchy/Duplicate", "Duplicate",
	  "Copies this widget and everything under it, as a sibling. The copy keeps "
	  "the properties and the layout, and gets its own name. With several rows "
	  "selected, every one of them is copied, and one undo removes all the "
	  "copies.",
	  "Ctrl+D", "ui#designer" },
	{ "UI Hierarchy/Move", "Move",
	  "Moves the selected widgets, each with everything under it, one step "
	  "through the hierarchy or into any other widget. Every move keeps the "
	  "widget where it is on the canvas: the anchor stays and the position is "
	  "re-expressed in the new parent (inside a layout box the box places it). "
	  "One undo takes each step back.",
	  "", "ui#designer" },
	{ "UI Hierarchy/Move Up", "Move Up",
	  "Swaps the selected widget with the sibling before it. In a layout box "
	  "that is the layout order; in a Panel or at the top level it is the "
	  "drawing order, so the widget goes one place further back.",
	  "Alt+Up", "ui#designer" },
	{ "UI Hierarchy/Move Down", "Move Down",
	  "Swaps the selected widget with the sibling after it: one place later in "
	  "a layout box, one place further to the front in a Panel.",
	  "Alt+Down", "ui#designer" },
	{ "UI Hierarchy/Out of Parent", "Out of Parent",
	  "Takes the selected widget, with its children, out of its parent and puts "
	  "it right behind that parent, one level up. It stays where it is on the "
	  "canvas.",
	  "Alt+Left", "ui#designer" },
	{ "UI Hierarchy/Into Previous", "Into Previous",
	  "Makes the selected widget, with its children, the last child of the "
	  "sibling just above it. Any widget can take children this way except a "
	  "List View. It stays where it is on the canvas.",
	  "Alt+Right", "ui#designer" },
	{ "UI Hierarchy/Move To...", "Move To...",
	  "Opens a list of every widget the selection could go into, as the tree "
	  "shows them, with a search box: type a few letters of the name or the "
	  "type and press Enter, or click a row. The whole subtree moves and keeps "
	  "its place on the canvas.",
	  "Ctrl+Shift+M", "ui#designer" },
	{ "ui.hierarchy-moveto", "Move To",
	  "Search the widgets by name or type. Enter takes the first one that can "
	  "hold the selection; greyed rows cannot (the selection itself, what is "
	  "inside it, a List View).",
	  "", "ui#designer" },
	{ "UI Hierarchy/Wrap In", "Wrap In",
	  "Puts the selected widgets into a NEW container of the type you pick. The "
	  "container takes their place among their siblings and is exactly as large "
	  "as all of them together, so nothing moves on screen. Inside a Panel each "
	  "widget keeps its rectangle, as a top-left anchored box; inside a layout "
	  "box (Vertical, Horizontal, Wrap, Grid, Scroll) the box places them, in "
	  "the order they had. Greyed out when the selection spans more than one "
	  "parent. One undo takes it back.",
	  "", "ui#designer" },
	{ "UI Hierarchy/Change Type", "Change Type",
	  "Turns the selected widget into another kind of widget. It keeps its "
	  "name, its place in the tree, its children, its layout, its material and "
	  "every property the new type also has under the same name (a Text's "
	  "text becomes the Text Input's); what the new type does not know is "
	  "dropped. A type that cannot hold children is greyed out while the widget "
	  "has some. Graph nodes and animation tracks that name the widget still "
	  "point at it; one that names a property the new type lacks does nothing "
	  "until you change it.",
	  "", "ui#designer" },
	{ "UI Hierarchy/Hidden In Designer", "Hidden In Designer",
	  "Takes the selected widgets, and everything under them, off the canvas "
	  "while you work: they are not drawn and cannot be clicked there, so what "
	  "lies behind them can be reached. The layout does not change, and nothing "
	  "about the widget does: this is not the Visible property, the game still "
	  "shows them, and it is not saved with the widget. The same switch as the "
	  "eye on a row.",
	  "", "ui#designer" },
	{ "UI Hierarchy/Locked In Designer", "Locked In Designer",
	  "Keeps the selected widgets, and everything under them, from being "
	  "clicked, dragged, resized or moved with the arrow keys on the canvas; a "
	  "click goes through to what is under them. They can still be selected in "
	  "the hierarchy and edited in Details. A working aid like the eye: not "
	  "saved with the widget, and the game knows nothing of it. The same switch "
	  "as the padlock on a row.",
	  "", "ui#designer" },
	{ "ui.designer-hide", "Hide in the designer",
	  "Click the eye to take this widget and its children off the canvas while "
	  "you work, for instance a full-screen panel that covers what you want to "
	  "reach. The layout stays as it is. It is not the Visible property: the "
	  "game still shows the widget, and the eye is not saved with it.",
	  "", "ui#designer" },
	{ "ui.designer-lock", "Lock in the designer",
	  "Click the padlock to keep this widget and its children from being "
	  "clicked or moved on the canvas; clicks go through to what is under it. "
	  "It can still be selected here and edited in Details. Not saved with the "
	  "widget.",
	  "", "ui#designer" },
	{ "ui.hierarchy-search", "Search widgets",
	  "Type part of a widget's name or of its type. While the box holds text, "
	  "the tree below is a flat list of the widgets that match; clear it to get "
	  "the tree back. Rows of the list select, open the menu and carry the eye "
	  "and the padlock as usual, but cannot be dragged.",
	  "", "ui#designer" },
	{ "ui.designer-canvas-menu", "The canvas's right-click menu",
	  "A right click on a widget on the canvas opens the same menu as a right "
	  "click on its row: copy, cut, paste, duplicate, wrap in a container, "
	  "change the type, hide, lock and delete. On a widget outside the "
	  "selection it selects that one first. Dragging with the right button "
	  "still pans the view.",
	  "", "ui#designer" },
	{ "ui.designer-nudge", "Moving the selection with the arrow keys",
	  "With the canvas clicked, the arrow keys move the selection by one unit, "
	  "and by ten with Shift held. Holding a key repeats, and the whole hold is "
	  "one undo step. A widget placed by a layout box does not move: the box "
	  "decides where it is.",
	  "Arrow keys", "ui#designer" },
	{ "ui.designer-try", "Try",
	  "Makes the canvas a live copy of the widget, as the game would show it: "
	  "buttons hover and press, check boxes tick, sliders drag, text fields "
	  "take typing, Tab and the arrow keys move the focus, a connected gamepad "
	  "does the same as in the game (D-pad or left stick moves, the stick also "
	  "diagonally, A activates, B goes back; "
	  "click the canvas once so it has the keyboard), "
	  "and the widget's graph runs. Nothing reaches the document; switching Try off shows the "
	  "widget as authored again. The graph runs in the designer's sandbox: "
	  "calls into the world, files or the network are refused and listed "
	  "under the canvas. The pointer takes the cursor each element asks for (a "
	  "crosshair is drawn at the pointer). The second line at the top names the "
	  "element the pointer is on and the one that has the focus. "
	  "While Try is on, everything that edits the widget is greyed out: the "
	  "palette, the hierarchy, the timeline and Details. Dragging with the "
	  "right mouse button still pans; a right click that does not move goes "
	  "to the widget (OnRightClicked, a context menu).",
	  "", "ui#designer" },
	{ "UI Hierarchy/Copy", "Copy",
	  "Puts the selected widgets and everything under them on the clipboard. "
	  "The clipboard is shared by every open widget, so a card built in one "
	  "pastes into another. A widget whose parent is also selected comes along "
	  "inside its parent, not as a second copy.",
	  "Ctrl+C", "ui#designer" },
	{ "UI Hierarchy/Cut", "Cut",
	  "Copy, then delete: the selection goes to the clipboard and leaves the "
	  "widget. One undo brings it back.",
	  "Ctrl+X", "ui#designer" },
	{ "UI Hierarchy/Paste", "Paste",
	  "Puts the clipboard's widgets INTO the selected container, or beside the "
	  "selected widget when it takes no children, or on the canvas when nothing "
	  "is selected. A copy landing next to its original is shifted a little so "
	  "the two do not sit on top of each other. Greyed out while the clipboard "
	  "is empty.",
	  "Ctrl+V", "ui#designer" },
	{ "ui.multiselect", "Selecting several widgets",
	  "Shift+click adds a widget to the selection or takes it out again, on the "
	  "canvas and in the hierarchy alike. Dragging on empty canvas draws a band, "
	  "and everything wholly inside it is selected when you let go (with Shift, "
	  "added). Ctrl+A takes every top-level widget. The last one clicked is the "
	  "one Details shows and the handles sit on; dragging any member moves the "
	  "whole group, and Delete, Duplicate, Copy and Align all mean the whole "
	  "group.",
	  "", "ui#designer" },

	{ "Canvas/Width", "Canvas Width",
	  "The width this layout is DESIGNED for, in pixels. It is a reference, not a "
	  "promise: what the canvas becomes on a real screen is the Scale mode's "
	  "business.",
	  "", "ui#designer" },
	{ "Canvas/Height", "Canvas Height",
	  "The height the layout is designed for. Together with the width it fixes "
	  "the aspect the anchors were placed against.",
	  "", "ui#designer" },
	{ "Canvas/Preview size", "",
	  "Which screen the designer shows this canvas on. Authored size draws it as "
	  "designed; any other entry resolves it for that screen through the Scale mode "
	  "above, so anchors and stretching can be checked without running the game. "
	  "A view setting only, never saved with the widget.",
	  "", "ui#designer" },
	{ "Canvas/Scale", "Canvas Scale",
	  "How this canvas meets a screen that is not exactly the size above. Stretch "
	  "fits each axis separately: the canvas always covers the screen exactly, "
	  "and everything on it is distorted the moment the aspect differs. Every "
	  "other mode scales both axes by one factor, so nothing is distorted, and "
	  "treats the size above as a reference for how big things appear — the "
	  "canvas is then as large as the screen really is, so an element anchored to "
	  "an edge stays on that edge.",
	  "", "ui#designer" },

	{ "UI Widget/Name", "",
	  "What this widget is called. The graph finds it by this name, so renaming "
	  "one that the logic already refers to is worth doing deliberately.",
	  "", "ui#designer" },
	// ── The theme's styles ───────────────────────────────────────────────────
	// A role is one colour; a style is a whole kind of element, and the only
	// place a hover or a pressed colour can be themed at all.
	{ "Theme Styles/Add Variant", "",
	  "A named KIND of this type — \"success\", \"danger\", \"ghost\" — that an "
	  "element opts into with its Tag. It layers ON TOP of the plain type's style: "
	  "a variant that names one colour keeps the rounding, the border and "
	  "everything else the base decided, which is the whole reason to write a "
	  "variant instead of a second style. This is CSS's Button.success, with the "
	  "same cascade and none of its combinators.",
	  "", "ui#elements" },
	{ "Theme Styles/Add Named Style", "",
	  "A look that is not tied to one element type. An element points at it by "
	  "name, and it layers over whatever its type already said — so \"Card\" can "
	  "round a Panel and a Button the same way without either of them stopping "
	  "being what it is.",
	  "", "ui#elements" },
	{ "Theme Styles/Add Value", "",
	  "Which further property this VARIANT decides. A variant holds only what is "
	  "different about it — everything it does not name comes from the plain "
	  "type's style above, which already holds every value that type has. The "
	  "list is the element's own: whatever a type exposes, a style can answer "
	  "for, which is why hover and pressed are here and no role vocabulary has "
	  "them.",
	  "", "ui#elements" },
	{ "Theme Styles/Remove Style", "",
	  "Drops this variant or named style. Elements that followed it keep the "
	  "values they last got "
	  "rather than turning white — the same rule a renamed role follows, because "
	  "visible and fixable beats vanished.",
	  "", "ui#elements" },
	{ "Theme Editor/Start from", "",
	  "Replaces every value below with one of the palettes the engine ships: the "
	  "neutral Default, or Amber, which is the editor's own. They are a starting "
	  "point and not a link — once taken, the theme is yours and editing it "
	  "changes nothing else. The asset keeps its own name.",
	  "", "ui#elements" },
	{ "Theme Editor/Use for this Project", "",
	  "Makes this the theme the project's interface resolves against, and the one "
	  "an exported application boots with. It is stored in the project, not in "
	  "this asset — a project has one theme, a folder may hold several.",
	  "", "ui#elements" },
	{ "Theme Editor/Starts in", "",
	  "Which of the two the application opens in. \"System\" follows the desktop "
	  "and keeps following it while the application runs, which is why what is "
	  "stored is the QUESTION and not today's answer — writing down \"Dark\" "
	  "because the machine that built it was dark would ship as dark for "
	  "everybody. A script can still change it later with Set Theme Mode.",
	  "", "ui#elements" },
	{ "Theme Editor/Blur", "",
	  "How far this shadow fades out past the shape, in canvas pixels. Raised is "
	  "a card lying on the page, Overlay is a dialog floating well above it.",
	  "", "ui#elements" },
	{ "Theme Editor/Offset", "",
	  "How far the shadow is pushed from the shape, x then y. It is where the "
	  "light is, and one offset for the whole application is what makes a screen "
	  "look lit rather than assembled.",
	  "", "ui#elements" },
	{ "New Asset/Bone Mask", "",
	  "A list of joint names an animation layer is allowed to touch. Made here "
	  "and edited in its own tab; a layer without one covers the whole skeleton.",
	  "", "systems#animation" },
	{ "New Asset/Camera Shake", "",
	  "A camera shake authored once and played from anywhere: how far it "
	  "moves and turns the camera, how fast, and how it fades in and out. "
	  "Made here and edited in its own tab; a script or a graph plays it with "
	  "Play Camera Shake Asset.",
	  "", "rendering#cameras" },
	{ "New Asset/Blend Space", "",
	  "Several animation clips placed in a 1D or 2D parameter space and mixed by "
	  "where the parameters stand — speed into walk/jog/run, direction and speed "
	  "into a whole strafe set. Made here and edited in its own tab; a state or "
	  "an animation layer then points at it instead of at a single clip.",
	  "", "systems#animation" },
	{ "New Asset/Property Animation Clip", "",
	  "A clip that moves, turns, scales or recolours an entity over time — "
	  "position, rotation and scale, or the material's colour, metallic, "
	  "roughness and opacity, each as its own track of keys. Made here as an "
	  "empty clip, filled with tracks in the Sequencer, and played by a "
	  "Property Animator component on the entity.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Kind", "",
	  "1D reads one parameter and interpolates along a line — speed into "
	  "walk/jog/run. 2D reads two and mixes freely placed samples in a plane, "
	  "which is what a strafe set needs. 1D is the 2D case that ignores Y, so "
	  "switching keeps every sample where it is.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Parameter X", "",
	  "The name of the animator parameter this axis reads — the same name a "
	  "script writes with Animation.Animator.setParam. A name nothing writes reads 0, "
	  "which the clamp turns into the leftmost sample rather than into nothing.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Parameter Y", "",
	  "The second axis, for a 2D space. Direction is the usual one: X how fast, "
	  "Y which way.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Range X Min", "",
	  "The left edge of the DIAGRAM, not of the mix. The sampler clamps to the "
	  "outermost sample and never extrapolates, so widening this shows more empty "
	  "space and changes no pose.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Range X Max", "",
	  "The right edge of the diagram. Same as the minimum: an editor axis, not a "
	  "limit on the parameter.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Range Y Min", "",
	  "The bottom edge of the diagram in a 2D space.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Range Y Max", "",
	  "The top edge of the diagram in a 2D space.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Looping", "",
	  "Whether the shared cycle wraps at the end or stops there. It belongs to "
	  "the SPACE and not to each place it is used, because all its samples run "
	  "on one phase: a locomotion set either cycles or it does not.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Cursor X", "",
	  "Where the preview cursor stands on the first axis. It is this editor's "
	  "own question and is not saved into the asset — the weights under it are "
	  "computed by the same function the game uses, so what you read here is "
	  "what will play.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Cursor Y", "",
	  "The preview cursor's second axis, for a 2D space.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Clip", "",
	  "The animation this sample contributes. Every sample is read at the same "
	  "point in its OWN cycle — at phase 0.5 a 1.2 s walk is read at 0.6 s and a "
	  "0.8 s run at 0.4 s — which is what keeps clips of different length from "
	  "drifting apart and crossing the feet mid-blend.",
	  "", "systems#animation" },
	{ "Blend Space Editor/X", "",
	  "Where this sample sits on the first axis: the parameter value at which it "
	  "plays alone, at full weight. Between two samples the mix is linear; "
	  "outside the outermost ones it clamps.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Y", "",
	  "Where this sample sits on the second axis of a 2D space. Samples may be "
	  "placed anywhere — no grid, no triangulation.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Speed Scale", "",
	  "A tempo correction for a clip whose author got the timing wrong. It does "
	  "not run this one sample faster on its own — all samples share one phase — "
	  "it shortens the seconds this sample contributes to the shared cycle, "
	  "which speeds the whole mix up in proportion to its weight.",
	  "", "systems#animation" },
	{ "Blend Space Editor/Add Sample", "",
	  "Another clip in the space, placed where the preview cursor stands. At most "
	  "four samples are ever evaluated at once: a fifth with real weight means "
	  "the space is packed tighter than anyone can see.",
	  "", "systems#animation" },

	// ── The Sequencer: a Property Animation Clip on a timeline ───────────────
	// A track is one property of the entity the clip plays on — Position X,
	// Roughness — and a key is what that property is at a moment. The same
	// three words the UI Designer's strip uses, on the scene side.
	{ "Sequencer/Zoom In", "",
	  "Spreads the time axis out around the playhead, so keys milliseconds "
	  "apart become separate things you can point at. The ruler follows: its "
	  "labels turn from seconds into milliseconds by themselves. The wheel over "
	  "the lane does the same around the pointer, and Shift+wheel slides along.",
	  "", "systems#animation" },
	{ "Sequencer/Zoom Out", "",
	  "Back towards the whole clip in one lane. Zoom stops at fit — there is "
	  "nothing outside a clip to look at.",
	  "", "systems#animation" },
	{ "Sequencer/Fit", "",
	  "The whole clip across the lane again, from the start. The way back when "
	  "zooming has left you somewhere in the middle of a long clip.",
	  "", "systems#animation" },
	{ "sequencer.ruler", "Time ruler",
	  "Drag along it to scrub: the playhead follows the pointer and every "
	  "track's value beside its name is the value at that moment — the same "
	  "number the Property Animator would write into the entity there. The "
	  "labels sit on whole seconds, or milliseconds once you have zoomed in.",
	  "", "systems#animation" },
	{ "sequencer.track", "Track",
	  "One animated property of the entity this clip plays on. Blue tracks "
	  "write into the Transform — position, rotation, scale — and violet ones "
	  "into the material: colour, metallic, roughness, opacity. The number on "
	  "the right is its value at the playhead. Click to select the track; "
	  "double-click its lane to add a key there; right-click the name to "
	  "remove the whole track.",
	  "", "systems#animation" },
	{ "sequencer.key", "Key",
	  "A value at a moment. Clicking a key selects it and puts the playhead on "
	  "it, so the readout under the strip shows this key's own time and value, "
	  "and every track's number beside its name is what it holds at that "
	  "instant. Drag it to move it in time — in the curve view, in value too. "
	  "Keys can pass each other; the track stays in order. Right-click for "
	  "the menu, or press Delete to remove the selected one.",
	  "", "systems#animation" },
	{ "sequencer.length", "Length",
	  "How long the clip runs, in seconds. It cannot be made shorter than the "
	  "last key on any track: a key past the end would be one nobody could "
	  "reach to move or delete. Move or delete that key first, then shorten.",
	  "", "systems#animation" },
	{ "sequencer.view", "Curves / Dope Sheet",
	  "Switches the lane between the dope sheet — every track a row, every key "
	  "a diamond, time across — and the curve view, where the selected track "
	  "is one graph of value over time and a key is a point you drag in both "
	  "directions. The curve is straight between keys and flat beyond the first "
	  "and last, because that is exactly what the Property Animator plays.",
	  "", "systems#animation" },
	{ "Sequencer/Add Track", "",
	  "Another property of the entity to animate: one of the nine transform "
	  "values or the six material ones. A property already in the clip is "
	  "greyed out — a second track for it would only overwrite the first. The "
	  "new track starts with one key at zero holding the property's rest value "
	  "(1 for scale, colour and opacity, 0 for the rest).",
	  "", "systems#animation" },
	{ "sequencer.add-target", "Property",
	  "The property the new track animates. Greyed if the clip already has a "
	  "track for it.",
	  "", "systems#animation" },
	{ "Sequencer/Add Key", "",
	  "A key on the selected track at the playhead, holding what the track "
	  "already is at that moment — so adding a key pins the curve where it is "
	  "and bends nothing. Change the value afterwards in the readout below, or "
	  "drag the point in the curve view. Double-clicking a lane does the same "
	  "at the pointer.",
	  "", "systems#animation" },
	{ "Sequencer/Remove Track", "",
	  "Removes the selected track with all its keys. The property it animated "
	  "is simply left alone from then on.",
	  "", "systems#animation" },
	{ "Sequencer/Delete Key", "",
	  "Removes this key. The track keeps the others, and a track with one key "
	  "left is simply a constant.",
	  "", "systems#animation" },
	{ "sequencer.key-time", "Key time",
	  "When this key happens, in seconds from the clip's start. Dragging it "
	  "past a neighbouring key is fine: the keys swap places and the track "
	  "stays in order.",
	  "", "systems#animation" },
	{ "sequencer.key-value", "Key value",
	  "What the property is at this key. Position and scale in scene units, "
	  "rotation in degrees, colour channels and the material scalars from 0 "
	  "to 1. Between keys the runtime blends in a straight line.",
	  "", "systems#animation" },
	// The transport and the actors: the clip played back in the viewport, on
	// the entities that carry it.
	{ "sequencer.play", "Play / Pause",
	  "Runs the playhead along the clip at its own pace and moves every actor "
	  "with it, so the viewport shows the clip the way the Property Animator "
	  "will play it. Pause holds the playhead where it is; scrubbing the ruler "
	  "while paused moves the actors too. A clip of no length has nothing to "
	  "play and stays stopped.",
	  "Space", "systems#animation" },
	{ "Sequencer/Stop", "",
	  "Stops playback and puts the playhead back to the start, the actors "
	  "with it.",
	  "", "systems#animation" },
	{ "Sequencer/Loop", "",
	  "Whether playback wraps round at the end of the clip or stops there. "
	  "This is the transport's own setting for previewing; how an entity plays "
	  "the clip in the game is the Looping switch on its Property Animator.",
	  "", "systems#animation" },
	{ "sequencer.actor", "Actor",
	  "An entity in the open scene whose Property Animator plays this clip. "
	  "While this tab is in front, every actor follows the playhead — scrub, "
	  "play or click a key and it moves in the viewport — so a property the "
	  "clip animates cannot be placed by hand meanwhile. Click to select the "
	  "entity in the scene; the Details panel then shows its Property "
	  "Animator.",
	  "", "systems#animation" },
	{ "Sequencer/Bind Selected", "",
	  "Makes the selected entity an actor of this clip: it gets a Property "
	  "Animator pointing here, or the one it has is pointed here. Greyed when "
	  "nothing is selected or the selection already plays this clip. Undo in "
	  "the scene takes it back.",
	  "", "systems#animation" },

	// ── The Cinematic tab: a Sequence on a timeline ─────────────────────────
	// A cutscene: several actors on one clock, camera cuts, skeletal clips,
	// events and sound. An ACTOR is an entity of the scene the sequence
	// drives, remembered by its id; a TRACK is one thing done to one actor
	// (or to nobody, for music and events); a CUT says which camera is live.
	{ "New Asset/Sequence", "",
	  "A cutscene: several actors moving on one clock, camera cuts and blends, "
	  "skeletal clips, events and sound. Made here as an empty sequence and "
	  "edited in its own Cinematic tab; a Sequence Player component in the "
	  "scene plays it, on start or from a script (Animation.Sequence.play).",
	  "", "cutscenes#overview" },
	{ "cinematic.play", "Play / Pause",
	  "Runs the playhead along the sequence and shows it in the preview above "
	  "the strip. Nothing in the scene moves for good: the preview writes the "
	  "sequence into the scene only while the picture is drawn and puts every "
	  "value back straight after, so saving, Play and undo never see a "
	  "cutscene frame. Events do not fire and sounds do not play while "
	  "previewing; they run when a Sequence Player plays it in the game.",
	  "Space", "cutscenes#cinematic-tab" },
	{ "Cinematic/Stop", "",
	  "Stops the preview and puts the playhead back to the start.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Loop", "",
	  "Whether the preview wraps round at the end. How the sequence plays in "
	  "the game is the Loop switch on its Sequence Player.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.length", "Length",
	  "How long the sequence runs, in seconds. It cannot be shorter than the "
	  "last thing that happens in it: a key, a cut, the end of a section or "
	  "of an event.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Zoom In", "",
	  "Spreads the time axis out around the playhead. The wheel over the "
	  "strip does the same around the pointer, Shift+wheel slides along.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Zoom Out", "",
	  "Back towards the whole sequence in one lane.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Fit", "",
	  "The whole sequence across the lane again, from the start.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Add Track", "",
	  "Adds a track. With an actor picked (click its name in the strip or in "
	  "the Actors row) you get its properties, a skeletal track and events "
	  "or sound at that actor; the Camera Cuts, Events and Sound tracks that "
	  "belong to nobody are always there. A sequence has one Camera Cuts "
	  "track, so that entry is greyed once it exists.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.add-target", "Property",
	  "A property track for the picked actor. Its first key holds what the "
	  "actor has now, so adding the track moves nothing. Greyed if the actor "
	  "already has a track for it: a second one would only overwrite the first.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Skeletal Animation", "",
	  "A track of animation clips on the picked actor's skeleton. Each "
	  "section plays one clip over its span and takes the skeleton over from "
	  "the actor's own animator while it runs; between sections the "
	  "animator has it back.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Events on this actor", "",
	  "Named events sent to the picked actor while the sequence plays, "
	  "through the same handler as animation notifies (onAnimationNotify, "
	  "OnAnimationNotify).",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Sound at this actor", "",
	  "Sounds started at the picked actor's position while the sequence "
	  "plays: a line of dialogue from the one who speaks it.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Camera Cuts", "",
	  "The track that says which camera is live. Each cut switches to a "
	  "bound camera, or back to the gameplay camera, with a hard cut or a "
	  "blend. The sequence holds the view from the first cut until it ends.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Events", "",
	  "Named events that belong to nobody in particular: they go to the "
	  "entity with the Sequence Player. Handy for \"open the gate\" or "
	  "\"show the title\" in the owner's script.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Sound", "",
	  "Sounds that play flat, not at a position: music, narration.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Add at Playhead", "",
	  "Adds what the selected track holds at the playhead: a key holding the "
	  "track's value there, a two-second section, a cut to the camera live "
	  "there, an event called Event, or an empty sound slot to fill in below.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.actor", "Actor",
	  "An entity of the scene this sequence drives, remembered by its id so "
	  "it survives renaming and saving. Red means no entity in the open scene "
	  "has that id any more: pick it, select a replacement in the scene and "
	  "Rebind to Selected. Clicking a present one selects it in the scene.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Bind Selected", "",
	  "Makes every selected entity that is not an actor yet one, under its "
	  "own name. Greyed when there is nothing new to bind.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Rebind to Selected", "",
	  "The picked actor now means the selected entity instead. Its tracks and "
	  "cuts stay as they are, they simply drive the new entity. For an actor "
	  "that went missing, or a shot that is re-cast.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Remove Binding", "",
	  "Removes the picked actor together with its tracks and every cut to "
	  "it. Other actors keep theirs. Ctrl+Z in this tab brings it back.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.ruler", "Time ruler",
	  "Drag along it to scrub: the preview and every property value beside "
	  "its track follow the playhead. Scrubbing fires no events and plays no "
	  "sound, however often you cross them.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.fold", "Fold",
	  "Folds this actor's tracks away, or opens them again.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.binding", "Actor",
	  "This actor's header: its tracks are listed under it. Click to pick it "
	  "(Add Track then offers its properties); right-click to remove it. "
	  "Red, marked missing: the scene has no entity with its id.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.unbound", "Unbound",
	  "Tracks that belong to no actor: music and narration, events for the "
	  "owner, and anything whose actor was removed.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.cut-track", "Camera Cuts",
	  "Which camera is live, cut by cut. A flag is a cut, labelled with its "
	  "camera; the pale ramp after it is its blend-in. Double-click the row "
	  "to add a cut there, drag a flag to move it.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.track", "Track",
	  "One thing done to an actor. Diamonds are keys of a property (a "
	  "Visible track is lit where the actor shows); bars are clip sections, "
	  "dragged to move and at either edge to trim; flags are events and "
	  "sounds. Double-click an empty spot of a key or event row to add one; "
	  "right-click the name to remove the track.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.item", "Key, cut, section, event or sound",
	  "Click to select it and move the playhead onto it; its fields are in "
	  "the readout under the strip. Drag to move it in time. Right-click to "
	  "delete it, or press Delete.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Remove Track", "",
	  "Removes this track with everything on it.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.item-time", "Time",
	  "When the selected item happens, in seconds from the start. For a "
	  "section, when it starts; its length stays.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.key-value", "Key value",
	  "What the property is at this key. Position and scale in scene units, "
	  "rotation and field of view in degrees, colour and material values "
	  "from 0 to 1. Between keys the value runs in a straight line.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Shown", "",
	  "Whether the actor is drawn from this key on. A switch, not a fade: it "
	  "holds until the next key. The actor's scripts and collision keep "
	  "running while it is hidden.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.cut-camera", "Camera",
	  "The camera this cut switches to. An actor without a Camera component "
	  "is marked; cutting to it hands the view back to gameplay, as a cut to "
	  "a missing camera does.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/(gameplay camera)", "",
	  "Hands the view back to the player's camera at this cut. The sequence "
	  "takes it again at the next cut to a camera.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.blend-in", "Blend in",
	  "Seconds the view takes to travel from the previous camera (or the "
	  "gameplay camera, for the first cut) to this one. 0 is a hard cut. The "
	  "blend scrubs like everything else.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.blend-curve", "Blend curve",
	  "How the blend moves: evenly, easing in and out, or fast then settling.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.event-name", "Event name",
	  "The name a script's handler receives. SequenceFinished is taken: it "
	  "is what the Sequence Player sends when the sequence ends.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.event-duration", "Duration",
	  "0 fires the event once. Longer makes it a state: a begin at its time "
	  "and an end when the duration is over.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.sound", "Sound",
	  "The sound asset this entry starts. Click to pick one from the project.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.volume", "Volume",
	  "Loudness of this sound, 1 as imported.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.pitch", "Pitch",
	  "Playback speed of this sound, 1 as imported.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.clip", "Clip",
	  "The animation clip this section plays. Click to pick one from the "
	  "project. It has to fit the actor's skeleton.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.section-end", "End",
	  "When the section ends. Dragging the bar's right edge does the same.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.clip-offset", "Clip offset",
	  "Where in the clip the section starts, in clip seconds. To begin a walk "
	  "mid-stride, or to use the second half of a long take.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.play-rate", "Rate",
	  "How fast the clip plays in this section: 1 as authored, 0.5 at half "
	  "speed, negative backwards.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Loop Clip", "",
	  "Whether the clip starts over when it runs out before the section "
	  "ends. Off, it holds its last frame.",
	  "", "cutscenes#cinematic-tab" },
	{ "cinematic.binding-name", "Actor name",
	  "The label this actor wears in the strip and the name a script uses "
	  "with Animation.Sequence.bindSlot to cast a different entity at run time, the "
	  "spawned player character for instance.",
	  "", "cutscenes#cinematic-tab" },
	{ "Cinematic/Through Camera", "",
	  "On, the preview looks through the sequence's live cut, blends "
	  "included, the way the game will show it. Off, or before the first "
	  "cut, it looks through the Scene window's editor camera.",
	  "", "cutscenes#cinematic-tab" },
	{ "String Table Editor/Text", "Text",
	  "The text of this key in this language. Red means it is missing: the game "
	  "then shows the first column's. \\n is a line break, {name} is filled in by "
	  "the game, {n, plural, one {# core} other {# cores}} chooses by a number. "
	  "Write loc:key wherever the game shows a text to use it.",
	  "", "ui#elements" },
	{ "String Table Editor/Find", "Find",
	  "Shows only the rows with this in their key or in one of their texts.",
	  "", "ui#elements" },
	{ "String Table Editor/Only missing", "",
	  "Shows only the rows some language has no text for: what is left to "
	  "translate.",
	  "", "ui#elements" },
	{ "String Table Editor/Preview language", "Preview language",
	  "The language the editor shows loc: texts in, in the viewport and the UI "
	  "designer, until the next Play or restart. It changes nothing in the "
	  "project; what a new player starts in is set under Project, General.",
	  "", "ui#elements" },
	{ "String Table Editor/Add key", "",
	  "Adds a row. A key is what the game names the text by, like menu.start; it "
	  "is never shown to a player unless the text is missing in every language.",
	  "", "ui#elements" },
	{ "String Table Editor/Add language", "",
	  "Adds a column. The code is the one operating systems use: de, fr, ja, or "
	  "pt-BR for a regional one. The first column is the source language: its "
	  "text stands in wherever another has none.",
	  "", "ui#elements" },
	{ "String Table Editor/Remove language", "",
	  "Takes the column and all its texts out of the table, and out of the .csv "
	  "it came from when you save.",
	  "", "ui#elements" },
	{ "String Table Editor/Remove key", "Remove key",
	  "Takes this row out in every language.",
	  "", "ui#elements" },
	{ "Camera Shake Editor/Position", "",
	  "How far the shake moves the camera at its peak, in metres, along the "
	  "camera's own right, up and forward axes. A few centimetres already reads "
	  "as a hit; whole metres read as the camera falling off its rig.",
	  "", "rendering#cameras" },
	{ "Camera Shake Editor/Rotation", "",
	  "How far the shake turns the camera at its peak, in degrees, as pitch, "
	  "yaw and roll. Roll is what makes a hit feel like a hit: the rig never "
	  "rolls otherwise, so a little of it is noticed at once.",
	  "", "rendering#cameras" },
	{ "Camera Shake Editor/Frequency", "",
	  "How many times a second the shake changes direction. Low is a heavy "
	  "rumble, high is a buzz.",
	  "", "rendering#cameras" },
	{ "Camera Shake Editor/Duration", "",
	  "How long the shake lasts, in seconds, fades included. 0 runs until the "
	  "script stops the shake it got back: an engine idling, a quake.",
	  "", "rendering#cameras" },
	{ "Camera Shake Editor/Blend In", "",
	  "Seconds the shake takes to reach full strength. A few hundredths for an "
	  "impact, longer for something that builds up.",
	  "", "rendering#cameras" },
	{ "Camera Shake Editor/Blend Out", "",
	  "Seconds the shake takes to die down at its end. Ignored when Duration is "
	  "0, since an endless shake stops when it is told to.",
	  "", "rendering#cameras" },
	{ "Camera Shake Editor/Seed", "",
	  "Picks which noise the shake follows. 0 gives every play its own; any "
	  "other number makes every play of this asset move exactly the same way.",
	  "", "rendering#cameras" },
	{ "Bone Mask Editor/Reference Skeleton", "",
	  "A skeleton to pick joints from. It is this editor's own reference and is "
	  "NOT saved into the mask: a mask holds joint names, so it works on every "
	  "rig that spells them the same way, and baking one skeleton into it would "
	  "quietly make it the only rig it fits.",
	  "", "systems#animation" },
	{ "Bone Mask Editor/Joint", "",
	  "Whether a layer using this mask may touch this joint at all. Unticked "
	  "means weight 0 — a mask is an allow-list, and one that matches no joint "
	  "means the layer does nothing rather than everything.",
	  "", "systems#animation" },
	{ "Bone Mask Editor/Weight", "",
	  "How strongly this one joint follows the layer, multiplied onto the "
	  "layer's own weight. Values below 1 along a spine are what makes a "
	  "masked layer fade into the base pose instead of ending at a hard edge.",
	  "", "systems#animation" },
	{ "Bone Mask Editor/Add Subtree", "",
	  "Ticks this joint and everything below it, at weight 1. It expands to "
	  "explicit names right now rather than storing \"and its children\": the "
	  "mask carries no skeleton, so a subtree rule would mean different joints "
	  "on two different rigs under the same name.",
	  "", "systems#animation" },
	{ "Bone Mask Editor/Clear Subtree", "",
	  "The opposite: unticks this joint and everything below it. The quick way "
	  "to say \"the upper body except the fingers\".",
	  "", "systems#animation" },
	{ "Bone Mask Editor/Drop", "",
	  "Removes a name the reference skeleton does not have. They are listed "
	  "rather than hidden because at run time they weigh nothing, and a mask "
	  "that silently stopped covering the joint it was written for looks exactly "
	  "like a layer that stopped working for no reason.",
	  "", "systems#animation" },
	{ "UI Widget/Style", "",
	  "Which of the theme's styles dresses this element — one decision for its "
	  "whole look, instead of binding value after value below. The entry named "
	  "after the element's TYPE is the theme's answer for every element of that "
	  "type, and it is what a newly placed element follows. A name of your own "
	  "(\"Card\", \"Danger\") is one you point at deliberately. \"None\" means the "
	  "theme's styles leave this element alone, which is where every widget "
	  "authored before styles existed starts.",
	  "", "ui#elements" },
	{ "UI Widget/Tag", "",
	  "Which KIND of its type this element is: a Button with the tag \"success\" "
	  "takes the theme's Button style and then Button.success on top of it, value "
	  "by value. That is CSS's class, and the layering is the point — the variant "
	  "only says what is different, everything else still comes from the plain "
	  "type. The list is what the theme in the toolbar defines for this type, so a "
	  "tag is picked from what exists rather than typed from memory; a tag the "
	  "theme does not define leaves the element an ordinary one of its type.",
	  "", "ui#elements" },
	{ "UI Widget/None (this element decides for itself)", "",
	  "No style. The values below are this element's own and nothing but a role "
	  "binding will change them.",
	  "", "ui#elements" },
	{ "UI Widget/Locked (keep this value)", "",
	  "Holds this one value against the theme: no role and no style may write it. "
	  "Different from \"Literal\", which only means nothing is bound — a style "
	  "answers for properties nobody bound, and this is what keeps it out. It is "
	  "what a component parameter sets when a page tells a component what colour "
	  "to be.",
	  "", "ui#elements" },
	{ "UI Widget/Literal (type it here)", "",
	  "Where this colour comes from. \"Literal\" means you typed it and it is "
	  "yours; picking one of the ten theme ROLES instead means the theme decides "
	  "it, every element with that role changes together, and light/dark switches "
	  "it for you. A bound colour's swatch is read-only, because editing it would "
	  "be overwritten the next time the theme or the mode changes.",
	  "", "ui#elements" },
	{ "UI Widget/Cell (col, row)", "",
	  "Which cell of the Grid this element sits in, counted from 0 at the top "
	  "left. -1 on either number means \"the next free cell\", which is what almost "
	  "everything wants: fill a form from the top and never type a coordinate. "
	  "Naming a cell PINS the element there, and pinned ones are placed first — so "
	  "an element that asked for a cell cannot have it taken by one that did not "
	  "care but happened to come earlier. Pinned also means the order in the "
	  "hierarchy no longer counts for this element: dragging it past its siblings "
	  "moves it in the tree and changes nothing on screen, because the cell it "
	  "named is where it goes.",
	  "", "ui#elements" },
	{ "UI Widget/Span (cols, rows)", "",
	  "How many cells this element covers, at least one of each. A span takes the "
	  "gaps it crosses with it, so two columns and the space between them are one "
	  "wide cell — that is how a heading sits over a whole form. Cells under a span "
	  "are taken: everything placed automatically steps around it.",
	  "", "ui#elements" },
	{ "UI Widget/Column Sizes", "",
	  "One entry per column, in order. \"120\" is a fixed width, \"*\" is one share of "
	  "whatever is left over, \"2*\" is two shares, and \"auto\" is as wide as the "
	  "widest thing in that column. A form is usually \"auto\" for the labels and "
	  "\"*\" for the fields, which is exactly what two stacked boxes cannot do. "
	  "Anything unreadable is treated as \"*\" — a track you can see and fix beats "
	  "one that collapsed to nothing and hid the typo.",
	  "", "ui#elements" },
	{ "UI Widget/Row Sizes", "",
	  "The same, downwards. If there are more children than declared rows, the LAST "
	  "entry is repeated for as many rows as they need — a settings page with twenty "
	  "rows does not have to declare twenty.",
	  "", "ui#elements" },
	{ "UI Widget/Row Spacing", "",
	  "The gap between two ROWS of a Grid. Spacing is the gap between two columns; "
	  "two numbers because a form almost always wants its rows further apart than "
	  "its columns.",
	  "", "ui#elements" },
	// ── The palette: what each element type IS ───────────────────────────────
	// One line per widget type, because a palette of nineteen bare nouns is a
	// list you have to place things from to find out what they are.
	//
	// These are keyed by the type's own NAME (uiWidgetTypeName), which is why
	// the coverage audit cannot see them: the palette draws ImGui::Button with a
	// computed label, and the scan only reads literals. A runtime test in
	// test_editor_help.cpp asks the registry instead — every registered type must
	// have an entry here, and a new widget type fails that test until it does.
	{ "UI Palette/Panel", "",
	  "A rectangle of one colour, and the plainest container there is. What you "
	  "reach for to give a group of things a background, a border or a rounding.",
	  "", "ui#elements" },
	{ "UI Palette/Image", "",
	  "A picture. Point it at a texture; nine-slice settings let a small source "
	  "stretch into a big frame without the corners smearing.",
	  "", "ui#elements" },
	{ "UI Palette/Text", "",
	  "A run of text. Alignment in nine positions, optional word wrap, and Auto "
	  "Size to make the element fit what it says.",
	  "", "ui#elements" },
	{ "UI Palette/Button", "",
	  "A surface that reacts to the pointer and fires OnClicked. What is written "
	  "ON it is a child — a Text, an Image, or both — which is what lets a button "
	  "carry an icon beside its caption.",
	  "", "ui#elements" },
	{ "UI Palette/CheckBox", "",
	  "A box that is ticked or not, with a label beside it. Fires OnValueChanged "
	  "when it flips.",
	  "", "ui#elements" },
	{ "UI Palette/Slider", "",
	  "A value between a minimum and a maximum, dragged with the pointer.",
	  "", "ui#elements" },
	{ "UI Palette/ProgressBar", "",
	  "A fill between 0 and 1 that shows how far something got. Read-only: it is "
	  "told, it does not ask.",
	  "", "ui#elements" },
	{ "UI Palette/TextInput", "",
	  "An editable field. Placeholder, maximum length, password dots, an input "
	  "filter for numbers-only — and Multiline for a box that holds paragraphs.",
	  "", "ui#elements" },
	{ "UI Palette/ComboBox", "",
	  "A list to pick one entry from, shown as a dropdown. The entries are the "
	  "Options list; Selected Index is which one it shows.",
	  "", "ui#elements" },
	{ "UI Palette/VerticalBox", "",
	  "Stacks its children top to bottom, spaced and padded. A child in a box "
	  "does not place itself — the box decides — and Slot Fill lets one of them "
	  "take the space left over.",
	  "", "ui#elements" },
	{ "UI Palette/HorizontalBox", "",
	  "The same, left to right. A row of buttons with one Spacer set to fill is "
	  "how you push the last of them to the far end.",
	  "", "ui#elements" },
	{ "UI Palette/ScrollBox", "",
	  "A vertical box whose content may be taller than it is. Scrolls with the "
	  "wheel and clips what hangs out.",
	  "", "ui#elements" },
	{ "UI Palette/Spacer", "",
	  "Nothing, with a size. It draws no pixel and takes no click; all it does is "
	  "occupy its slot, which in a box is what pushes everything after it along.",
	  "", "ui#elements" },
	{ "UI Palette/ContextMenu", "",
	  "A menu that opens at the pointer. Put it UNDER the element it belongs "
	  "to: a right-click on that element, or on anything inside it, opens the "
	  "menu. It draws nothing until then. The entries are its Options; a pick "
	  "fires On Selection Changed with the entry's index. Its Width is the "
	  "menu's width. A graph opens it with Open Menu.",
	  "", "ui#elements" },
	{ "UI Widget/Track Material", "",
	  "A User Interface material for the groove behind the fill of a slider or "
	  "a progress bar. The Material slot above stays the fill's. Empty draws "
	  "the track in its colour.",
	  "", "ui#designer" },
	{ "UI Widget/Handle Material", "",
	  "A User Interface material for the slider's handle (both handles of a "
	  "range slider). Empty draws the handle in its colour.",
	  "", "ui#designer" },
	{ "UI Widget/Mark Material", "",
	  "A User Interface material for the mark: a check box's tick, a switch's "
	  "knob, a radio button's dot. The Material slot above stays the box's. "
	  "Empty draws the mark in its colour.",
	  "", "ui#designer" },
	{ "UI Widget/Hover Sound", "",
	  "An audio asset played when the pointer comes onto this element. Empty "
	  "means silent. Only a running widget plays it, the designer does not.",
	  "", "ui#designer" },
	{ "UI Widget/Click Sound", "",
	  "An audio asset played when this element is activated: a click, or "
	  "Enter while it has the focus. A disabled element makes no sound.",
	  "", "ui#designer" },
	{ "UI Widget/Focus Sound", "",
	  "An audio asset played when this element takes the keyboard or gamepad "
	  "focus, which is what a menu walked with a controller sounds like.",
	  "", "ui#designer" },
	{ "UI Palette/SafeArea", "",
	  "A container that stays out of what the screen cuts off: a notch, "
	  "rounded corners, the system's bars, and the edge a television crops. "
	  "It starts stretched over its parent; hang the HUD inside it and its "
	  "corners are always readable. It draws nothing itself.",
	  "", "ui#elements" },
	{ "UI Widget/Overscan", "",
	  "Percent of the canvas kept free on every side, for televisions that "
	  "crop the picture. The device's own cut-off (a notch) is respected "
	  "anyway; the larger of the two wins per edge. 0 = only the device's.",
	  "", "ui#elements" },
	{ "UI Palette/InputGlyph", "",
	  "A keycap that shows what an Input Action is bound to: the key while the "
	  "player uses the keyboard, the pad button once they pick up the gamepad, "
	  "and the new one after a rebind. Put it next to a Text for a prompt like "
	  "\"Press [E] to open\". In the designer it shows the action's name.",
	  "", "ui#elements" },
	{ "UI Widget/Input Action", "",
	  "The Input Action whose binding this glyph shows. It shows the first "
	  "binding on the device the player last touched, or the other device's "
	  "when that one has none.",
	  "", "ui#elements" },
	{ "UI Widget/Open On Right Click", "",
	  "On: a right-click on the menu's parent element opens it. Off: only a "
	  "graph or script does (Open Menu), for a menu behind a button.",
	  "", "ui#designer" },
	{ "UI Palette/Separator", "",
	  "A dividing line through the middle of its rect: horizontal, or Vertical "
	  "for one between the items of a row. In a layout box it spans the box on "
	  "its own. The rect around the line is the room it keeps on either side.",
	  "", "ui#elements" },
	{ "UI Widget/Thickness", "",
	  "How thick the separator's line is, in canvas pixels. The line stays "
	  "centred in the element's rect.",
	  "", "ui#designer" },
	{ "UI Palette/ListView", "",
	  "A list of any length built from ONE authored row. It holds a COUNT and a "
	  "row widget, not the items — so ten thousand entries cost the rows the "
	  "window can show, and you answer OnRowBind for the ones on screen.",
	  "", "ui#elements" },
	{ "UI Palette/WrapBox", "",
	  "A row until it cannot be one: children run left to right and break onto a "
	  "new line when the next will not fit. Tags, chips, a toolbar that has to "
	  "survive a narrow window.",
	  "", "ui#elements" },
	{ "UI Palette/Grid", "",
	  "Rows and columns, with spans. What a FORM is made of: a label column that "
	  "fits its labels beside a field column that takes the rest — which two "
	  "stacked boxes can only fake, and only by hand-matching sizes.",
	  "", "ui#elements" },
	{ "UI Palette/TabBox", "",
	  "Pages behind a strip of tabs, one showing at a time. Its CHILDREN are the "
	  "pages and each child's NAME is its tab label, so there is no second list "
	  "to keep in step.",
	  "", "ui#elements" },
	{ "UI Palette/Splitter", "",
	  "Two panes and a divider you can drag. Exactly two: a three-pane layout is "
	  "a splitter inside a splitter, which says the same thing with the "
	  "arithmetic already solved.",
	  "", "ui#elements" },
	{ "UI Palette/Accordion", "",
	  "A stack of sections you fold open, several at once. Its CHILDREN are the "
	  "sections and each child's NAME is its heading, the same design the Tab Box "
	  "uses. Not a Tab Box with another skin: a folded section is zero high, so "
	  "everything below an opened one moves down, and the stack scrolls when it "
	  "outgrows its frame.",
	  "", "ui#elements" },
	{ "UI Palette/DatePicker", "",
	  "A month at a time, as a grid of days you can click. Built in rather than "
	  "hanging out of its own frame: put it in a form, or — if it should float — "
	  "in a modal, which is the same thing without a second mechanism. Six rows "
	  "always, so paging through the months does not move what is under it.",
	  "", "ui#elements" },
	{ "UI Palette/ColorPicker", "",
	  "A saturation/value field with a hue strip beside it, and an alpha strip "
	  "when Show Alpha is on. The field and the strip are ordinary gradient "
	  "quads and are EXACT, not an approximation: the hue wheel runs straight in "
	  "RGB across every 60 degrees.",
	  "", "ui#elements" },
	{ "UI Palette/WidgetRef", "",
	  "Another widget, used here as one element. Not offered in the palette as a "
	  "bare type — you pick the widget itself from Components or User Defined, "
	  "which is the same thing without an empty slot to point somewhere first.",
	  "", "ui#elements" },
	{ "UI Palette/RadioButton", "",
	  "One of several, where exactly one is on. Pressing one turns the others in "
	  "its Group off, each firing OnCheckChanged(false); pressing the one that is "
	  "already on leaves it on. Buttons with the same Group name are one question, "
	  "wherever they sit; with no name, the radio buttons under the same parent are.",
	  "", "ui#elements" },
	{ "UI Palette/TreeView", "",
	  "Rows with an indent and a fold arrow: an outliner, a file browser, a table "
	  "of contents. The nodes are the lines of Items, and a line's indentation "
	  "(tabs, or two spaces a level) is its depth. Self-contained like a "
	  "ComboBox, not a row template like a ListView — a graph writes the whole "
	  "tree as one string. Events carry the NODE index, the line number, which "
	  "does not change when something folds.",
	  "", "ui#elements" },
	{ "UI Palette/NamedSlot", "",
	  "A hole in a component that the page using it fills. Put one inside a "
	  "widget you mean to embed, name it; on the page, add children under the "
	  "embedded widget and they land in the slot with the same name — or in the "
	  "only slot, whatever they are called. Children you put in the slot here are "
	  "its default content, shown when the page puts nothing in.",
	  "", "ui#elements" },

	// ── Lining elements up while dragging ────────────────────────────────────
	{ "ui.cpp-class", "C++ Class",
	  "In a C++ project: writes this widget's logic as a C++ class, Source/<Widget>Logic.h "
	  "and .cpp deriving from Engine::UI::Widget, plus a class asset naming this "
	  "widget. The engine registers it before the next build and runs it for every "
	  "instance of the widget. Lit once the class exists.",
	  "", "scripting#cpp" },
	{ "ui.snap", "Snap",
	  "While you drag or resize an element, its edges and its middle catch on "
	  "the edges and middles of its neighbours and of the frame around it — the "
	  "parent, or the canvas for an element that has none. A line shows what it "
	  "caught: solid for an edge, dashed for a middle. Hold ALT to ignore it for "
	  "one drag, which is quicker than turning it off and back on. A resize only "
	  "snaps the edge you have hold of; the other side stands still. Nothing "
	  "here is stored in the widget — it is a way of dragging, not a property.",
	  "", "ui#designer" },

	// ── The widget's Pre Construct, run while designing ──────────────────────
	// A Preferences ▸ Editor ▸ Panels ▸ Widgets checkbox; it used to be a cell on
	// the designer's toolbar.
	{ "Widgets/Run Pre Construct", "",
	  "Runs the widget's Pre Construct event on the canvas, the way the game "
	  "runs it before the first frame, so text and colours your graph sets show "
	  "here too. Embedded widgets run theirs as well. Only Pre Construct runs, "
	  "never Construct or Tick, and only in a sandbox: Set Property, variables "
	  "and pure Math, String, JSON and Date/Time calls work, while files, saves, "
	  "the network, sound and Create Widget are skipped and listed under the "
	  "canvas. Use Is Design Time to give the designer placeholder data. What it "
	  "sets is shown, never saved: Details still shows the authored values.",
	  "", "ui#designer" },

	// ── Lining up what is already placed ─────────────────────────────────────
	// The toolbar cell and the eight entries of its popup.
	{ "ui.align", "Align",
	  "Lines the selected widgets up in one go — the same help the snap lines "
	  "give while dragging, applied to what is already placed. With several "
	  "selected they line up among themselves: Left puts every left edge on the "
	  "leftmost one, Center puts the middles on the selection's middle, and so "
	  "on. With ONE selected it lines up with its frame, the parent or the "
	  "canvas, which is how you centre a button on its panel. A widget inside "
	  "a layout box is left alone: the box places it. One undo step.",
	  "", "ui#designer" },
	{ "UI Align/Left", "",
	  "Every left edge onto the leftmost one — or, alone, onto the frame's left "
	  "edge.",
	  "", "ui#designer" },
	{ "UI Align/Center", "",
	  "Every widget's middle onto the middle of the selection, or of the frame "
	  "when it is alone. Widths stay as they are.",
	  "", "ui#designer" },
	{ "UI Align/Right", "",
	  "Every right edge onto the rightmost one, or the frame's right edge.",
	  "", "ui#designer" },
	{ "UI Align/Top", "",
	  "Every top edge onto the topmost one, or the frame's top.",
	  "", "ui#designer" },
	{ "UI Align/Middle", "",
	  "Every widget's vertical middle onto the selection's, or the frame's.",
	  "", "ui#designer" },
	{ "UI Align/Bottom", "",
	  "Every bottom edge onto the lowest one, or the frame's bottom.",
	  "", "ui#designer" },
	{ "UI Align/Distribute Horizontally", "",
	  "Keeps the leftmost and rightmost where they are and spaces the ones "
	  "between so the GAPS come out equal — equal gaps rather than equal "
	  "centres, because that is what the eye reads. Needs three or more.",
	  "", "ui#designer" },
	{ "UI Align/Distribute Vertically", "",
	  "The same down the page: the top and bottom widgets stay, the rest are "
	  "spaced with equal gaps between them. Needs three or more.",
	  "", "ui#designer" },

	// ── Looking at the widget under another theme ────────────────────────────
	// The toolbar cell and the six entries of its popup. All of it is a way of
	// LOOKING: nothing here is stored in the widget, and nothing reaches the
	// running preview.
	{ "ui.theme-preview", "Theme",
	  "Which theme the canvas resolves bound colours against, and in which mode. "
	  "Only the picture changes — the widget keeps its bindings, the preview keeps "
	  "its theme, and nothing is written to the asset. What it is for is the "
	  "question every themed widget raises: does this still read on somebody "
	  "else's palette?",
	  "", "ui#designer" },
	// ── Looking at the selection in another state ───────────────────────────
	{ "ui.state-preview", "State",
	  "Shows the selected elements as they look under the pointer, pressed, with "
	  "the keyboard on them or switched off — hover colours, pressed colours, the "
	  "focus ring, the disabled grey and every material that reads Element State. "
	  "Only the picture changes; nothing is written to the widget. Needs the "
	  "renderer-drawn canvas (any backend with a renderer).",
	  "", "ui#designer" },
	{ "ui.focus-paths", "Focus",
	  "Draws where the arrow keys and the gamepad move the focus: a dot on "
	  "every element they can land on, an arrow to where each direction leads, "
	  "and a ring on the widget's Start Focus. An element with no arrow coming "
	  "in cannot be reached without a mouse. Only a picture; nothing is written.",
	  "", "ui#designer" },
	{ "UI Widget/Start Focus", "",
	  "The element the keyboard or the gamepad starts on: focused when the "
	  "widget is shown with nothing in it focused. Shown again later, the widget "
	  "goes on where it was. One per widget; ticking it "
	  "here takes it from the element that had it.",
	  "", "ui#widgets" },
	{ "UI State Preview/Normal", "",
	  "The selection as authored, with nothing hovering, pressing or focusing it.",
	  "", "ui#designer" },
	{ "UI State Preview/Hovered", "",
	  "The selection as it looks with the pointer resting on it.",
	  "", "ui#designer" },
	{ "UI State Preview/Pressed", "",
	  "The selection while it is held down: hovered and pressed together, as a "
	  "click is.",
	  "", "ui#designer" },
	{ "UI State Preview/Focused", "",
	  "The selection with the keyboard or gamepad on it, including the focus ring "
	  "the running application draws (around the Focus Frame ancestor, if one is set).",
	  "", "ui#designer" },
	{ "UI State Preview/Disabled", "",
	  "The selection switched off: greyed out, together with everything inside it, "
	  "exactly as Enabled = off makes it at runtime.",
	  "", "ui#designer" },
	{ "UI Theme Preview/From the preview", "",
	  "Draw with the theme the running preview uses, which is what the widget "
	  "will actually look like when the application runs. The default, and where "
	  "you go back to.",
	  "", "ui#designer" },
	{ "UI Theme Preview/Default", "",
	  "The engine's built-in theme — the one a project has before it sets one. "
	  "Worth a look because it is what an element falls back to when a binding "
	  "no longer resolves.",
	  "", "ui#designer" },
	{ "UI Theme Preview/Amber", "",
	  "The editor's own palette, shipped as a theme. A second real palette to "
	  "check against without authoring one first.",
	  "", "ui#designer" },
	{ "UI Theme Preview/Follow the preview", "",
	  "Light or dark as the preview resolved it — which, when the project follows "
	  "the desktop, is whatever this machine is set to.",
	  "", "ui#designer" },
	{ "UI Theme Preview/Light", "",
	  "Force the light half of every role, whatever the preview is in. Each role "
	  "carries both values, so this is the same theme read the other way, not a "
	  "second one.",
	  "", "ui#designer" },
	{ "UI Theme Preview/Dark", "",
	  "Force the dark half. The pair with Light is the cheap way to find the "
	  "colour somebody typed as a literal instead of binding to a role: it is the "
	  "one that does not change.",
	  "", "ui#designer" },

	{ "Canvas/Theme", "",
	  "The theme THIS widget resolves against, overriding the project's. Empty is "
	  "the normal answer — a project has one theme and everything follows it — and "
	  "this is for the widget that must not: a launcher, an overlay, a screen that "
	  "has to look like somebody else's product. It covers everything embedded in "
	  "this widget too; one widget, one theme, no cascade of themes down the tree. "
	  "The designer draws with it as soon as it is set, since that is what the "
	  "running application would do.",
	  "", "ui#elements" },
	{ "Canvas/Follow the Theme", "",
	  "Switches every element of this widget over to the theme's styles at once. "
	  "An element read from a file that predates styles follows none — that is "
	  "what keeps opening an old widget from repainting it — and this is the one "
	  "button that undoes that decision for the whole widget. Each element still "
	  "follows the style named after its own TYPE unless you point it somewhere "
	  "else, and anything locked or bound to a role stays where it is.",
	  "", "ui#elements" },

	// ── The timeline: animations a widget owns ───────────────────────────────
	// A track is one property of one element, a key is what that property is at
	// a moment, and the easing sits on the key. The same three words every
	// animation editor uses, in the vocabulary this one already had.
	{ "UI Timeline/Animation", "",
	  "Which of this widget's animations the timeline below is showing. They "
	  "belong to the widget and travel with it, so a component brings its own — "
	  "and a page that embeds it can play them by name.",
	  "", "ui#elements" },
	{ "UI Timeline/New", "",
	  "Makes an animation and names it. The name is the identity: a graph plays "
	  "it by name. Renaming it later is safe — \"Rename\" carries this widget's "
	  "own Play and Stop nodes with it and asks about the rest of the project.",
	  "", "ui#elements" },
	{ "UI Timeline/Rename", "",
	  "Renames this animation and retargets what plays it. The Play and Stop "
	  "nodes in this widget's own graph follow immediately; every other asset "
	  "that names it is listed first and only rewritten once you say so. A node "
	  "that names it but whose target cannot be proved — a Play on a widget this "
	  "graph was handed rather than one it made — is reported and left alone, "
	  "because renaming it on the strength of the name would break graphs that "
	  "were correct.",
	  "", "ui#elements" },
	{ "UI Timeline/Length", "",
	  "How much time you have room to work in, which is not the same as how "
	  "long the animation runs: playing stops at the LAST KEY, and the lane "
	  "greys out everything after it. Keys past the end still exist and still "
	  "hold their value — shortening the clip hides them rather than throwing "
	  "them away, so lengthening it again brings them back.",
	  "", "ui#elements" },
	{ "UI Timeline/Loop", "",
	  "Runs it again from the start instead of ending. A looping animation never "
	  "reports finished — the only way it ends is somebody stopping it — which is "
	  "what a spinner or a pulse wants.",
	  "", "ui#elements" },
	{ "ui.timeline-play", "Play",
	  "Plays the animation in the DESIGNER — the running application is not "
	  "involved — and stops at the last key, exactly where the running one "
	  "would. Drag the ruler to scrub by hand; either way the canvas shows the "
	  "clip at the playhead. To see the widget's own values again, pick "
	  "\"(none)\" as the animation.",
	  "", "ui#elements" },
	{ "UI Timeline/|<", "To Start",
	  "Puts the playhead at the very start of the animation, so the canvas "
	  "shows where it begins.",
	  "", "ui#elements" },
	{ "UI Timeline/>|", "To End",
	  "Puts the playhead exactly at the end of the Length — the moment a fade "
	  "or a slide should arrive at. Press \"Key\" there and the end state has "
	  "its key without any aiming.",
	  "", "ui#elements" },
	{ "UI Timeline/Stretch to Length", "",
	  "Shown when the last key sits before the end of the Length, which is "
	  "where the animation stops. Spreads every key out so the last one lands "
	  "exactly on the end and the gaps between keys keep their proportions: a "
	  "fade keyed over 50 ms of a one-second clip becomes a one-second fade. "
	  "Undo takes it back.",
	  "", "ui#elements" },
	{ "UI Timeline/Zoom In", "",
	  "Spreads the time axis out around the playhead, so keys milliseconds "
	  "apart become separate things you can grab. The ruler follows: its labels "
	  "turn from seconds into milliseconds by themselves. The wheel over the "
	  "lane does the same around the pointer, and Shift+wheel slides along.",
	  "", "ui#elements" },
	{ "UI Timeline/Zoom Out", "",
	  "Back towards the whole clip in one lane. Zoom stops at fit — there is "
	  "nothing outside an animation to look at.",
	  "", "ui#elements" },
	{ "UI Timeline/Fit", "",
	  "The whole clip across the lane again, from the start. The way back when "
	  "zooming has left you somewhere in the middle of a long animation.",
	  "", "ui#elements" },
	{ "UI Timeline/Time", "",
	  "When the selected key happens. The playhead follows while you drag it, "
	  "so the canvas keeps showing the key you are moving — the same thing "
	  "dragging its diamond does, with a number for when you know the number.",
	  "", "ui#elements" },
	{ "UI Timeline/Value", "",
	  "What the animated property IS at this key. This is where an animation is "
	  "edited: the Details panel writes the widget's own values, which is what "
	  "the widget looks like with no animation playing. On a switch (Visible, "
	  "Enabled) it is a tick box, and the value holds from this key until the "
	  "next one.",
	  "", "ui#elements" },
	{ "UI Timeline/Ease", "",
	  "The curve leading INTO this key — how the value arrives from the one "
	  "before it. On the first key it means nothing; there is nothing to come "
	  "from. Out curves land softly, In curves leave softly, and Out Back "
	  "overshoots and settles, which is what makes a dialog land. Switches have "
	  "no ease: they jump at the key.",
	  "", "ui#elements" },
	{ "UI Timeline/Add Track", "",
	  "Adds a row for one property of the SELECTED element. Numbers, colours "
	  "and points glide from key to key. Under \"Switches\" are Visible and "
	  "Enabled, which jump: each key holds until the next one. Visible also "
	  "takes the element out of its layout box, so the siblings move up; fade "
	  "Render Opacity instead if they should stay put. Enabled locks the "
	  "element and everything inside it, dimmed. A new track starts with a key "
	  "holding the value the element has right now; a switch also gets one at "
	  "0, so switching it at the playhead does not reach back to the start.",
	  "", "ui#elements" },
	{ "ui.timeline-track-no-effect", "No effect here",
	  "Enabled would change nothing on this element: nothing in it reacts to "
	  "the pointer or the keyboard, and it holds no children that could. Pick "
	  "it on the button, or on the panel around the controls to lock them all.",
	  "", "ui#elements" },
	{ "UI Timeline/Key", "",
	  "Adds a key at the playhead, holding whatever the animation already shows "
	  "there, and replaces one that was already at that moment. Adding it "
	  "changes nothing on its own — that is the point: you place the moment "
	  "first, then type what should happen at it in the row below. Scrubbing "
	  "the ruler and dragging a key both snap to the start, the end and the "
	  "other keys when the pointer is a few pixels from one; hold Alt to place "
	  "freely.",
	  "", "ui#elements" },
	{ "UI Timeline/Key at End", "",
	  "Adds a key exactly at the end of the Length on the selected track, "
	  "selects it and moves the playhead there — so the Value field is the end "
	  "state, ready to type. A fade is a key at the start and one here; an "
	  "animation stops at its last key, so an end key placed short of the end "
	  "makes the whole change happen in that short stretch.",
	  "", "ui#elements" },
	{ "UI Timeline/Delete Key", "",
	  "Removes this key. The track keeps the others, and a track with one key "
	  "left is simply a constant.",
	  "", "ui#elements" },
	{ "UI Timeline/Remove Track", "Remove Track",
	  "Takes this property out of the animation, with all of its keys. The "
	  "element keeps its own value again while the animation plays.",
	  "", "ui#elements" },

	// ── Components: what a widget offers whoever embeds it ───────────────────
	{ "Canvas/Parameter Name", "",
	  "What a page that embeds this widget calls this knob — \"Label\", \"Help Text\", "
	  "\"Icon\". This name is what the page STORES, not the element and property "
	  "underneath it, which is why you can rebuild the inside of this widget and "
	  "every page that uses it keeps working. Rename it and the pages that set it "
	  "fall back to the default, so rename early or not at all.",
	  // The handbook has no "components" section yet (the docs live in the
	  // Website repository). Pointed at the one that exists rather than at one
	  // that would 404 — a dead link teaches people the button does nothing.
	  "", "ui#widgets" },
	{ "Canvas/Element", "",
	  "Which element inside this widget the parameter writes. Listed by the same "
	  "names the hierarchy shows, so what you pick here is findable up there — "
	  "which is a reason to name the element before exposing it.",
	  // The handbook has no "components" section yet (the docs live in the
	  // Website repository). Pointed at the one that exists rather than at one
	  // that would 404 — a dead link teaches people the button does nothing.
	  "", "ui#widgets" },
	{ "Canvas/Property", "",
	  "Which of that element's properties the parameter sets. Only the ones the "
	  "element really has are offered, and picking a different element clears this "
	  "again: a parameter naming a property that is not there would write nothing "
	  "at all, quietly.",
	  // The handbook has no "components" section yet (the docs live in the
	  // Website repository). Pointed at the one that exists rather than at one
	  // that would 404 — a dead link teaches people the button does nothing.
	  "", "ui#widgets" },
	{ "Canvas/Help", "",
	  "One sentence, shown to whoever sets this parameter on a page. Worth writing "
	  "for anything whose name does not already say it — the person setting it is "
	  "looking at your component from the outside and cannot see what it does.",
	  // The handbook has no "components" section yet (the docs live in the
	  // Website repository). Pointed at the one that exists rather than at one
	  // that would 404 — a dead link teaches people the button does nothing.
	  "", "ui#widgets" },
	{ "Canvas/Add Parameter", "",
	  "Adds a knob to this widget, pointed at whatever is selected. A widget with "
	  "no parameters is a page: it can be embedded, but every copy of it looks "
	  "exactly the same. One with parameters is a component — the same form row "
	  "used twenty times with twenty different labels.",
	  // The handbook has no "components" section yet (the docs live in the
	  // Website repository). Pointed at the one that exists rather than at one
	  // that would 404 — a dead link teaches people the button does nothing.
	  "", "ui#widgets" },
	{ "UI Widget/Default", "",
	  "Stops setting this parameter on this copy, so it shows whatever the widget "
	  "itself was authored with. Not the same as clearing the field: an empty text "
	  "box is a label that says nothing, this is a label that says what its "
	  "component says.",
	  // The handbook has no "components" section yet (the docs live in the
	  // Website repository). Pointed at the one that exists rather than at one
	  // that would 404 — a dead link teaches people the button does nothing.
	  "", "ui#widgets" },
	{ "UI Widget/Parameters", "",
	  "What the embedded widget lets this page set. Each row is a knob that widget "
	  "declared for itself; what you see before touching one is the default it was "
	  "authored with, and \"Default\" gives that back. The values are written in when "
	  "the widget is created and not again — this is a starting state, not a live "
	  "link, so anything that has to change while the app runs changes through a "
	  "script.",
	  // The handbook has no "components" section yet (the docs live in the
	  // Website repository). Pointed at the one that exists rather than at one
	  // that would 404 — a dead link teaches people the button does nothing.
	  "", "ui#widgets" },
	{ "UI Widget/Justify", "",
	  "Where the room goes that no child takes. Start puts every child at the "
	  "beginning (what a box always did), End at the end, Center in the middle; "
	  "Space Between spreads them from edge to edge, Space Around gives each the "
	  "same room on both sides, Space Evenly makes every gap the same, the two "
	  "at the edges included. A child with Slot Fill takes the room itself, so "
	  "then Justify changes nothing. A Wrap Box does this per line.",
	  "", "ui#elements" },
	{ "UI Widget/Reverse Order", "",
	  "Stacks the children last to first: the last one in the tree stands at "
	  "the start. The tree order, and with it the drawing and Tab order, stays "
	  "as it is — a chat log that grows upwards or a button row that reads "
	  "right to left without re-sorting the hierarchy.",
	  "", "ui#elements" },
	{ "UI Widget/Padding Left", "",
	  "Extra room inside the container on its left edge, ADDED to Padding. "
	  "Padding 10 with Padding Left 20 is 10 on three sides and 30 on the left.",
	  "", "ui#elements" },
	{ "UI Widget/Padding Top", "",
	  "Extra room inside the container on its top edge, added to Padding — a "
	  "card with a heading band wants more above than beside.",
	  "", "ui#elements" },
	{ "UI Widget/Padding Right", "",
	  "Extra room inside the container on its right edge, added to Padding. In "
	  "a Scroll Box this keeps the content clear of the scrollbar.",
	  "", "ui#elements" },
	{ "UI Widget/Padding Bottom", "",
	  "Extra room inside the container on its bottom edge, added to Padding.",
	  "", "ui#elements" },
	{ "UI Widget/Line Spacing", "",
	  "The gap between two LINES of a Wrap Box. Its own number beside Spacing, "
	  "which is the gap between two items on the same line — a row of chips almost "
	  "always wants to sit tighter sideways than it does downwards, and one number "
	  "for both would force a compromise nobody wants.",
	  "", "ui#elements" },
	{ "UI Widget/Tooltip", "",
	  "What this element says about itself when the pointer rests on it for half a "
	  "second. Empty means nothing to say, which is most elements. The DELAY is the "
	  "point: a hint that appears the instant you cross a button is a hint in the "
	  "way of using it. The nearest element upwards that has one wins, so putting "
	  "it on a button covers the caption sitting on that button too.",
	  "", "ui#elements" },
	{ "UI Widget/Row Widget", "",
	  "The widget one row of this list is made of — authored once, in this same "
	  "designer, and repeated. The list keeps no items: the running application "
	  "says how many there are (Set List Count) and the list asks On Row Bind to "
	  "fill in each row it actually puts on screen. That is why ten thousand items "
	  "cost the ten rows you can see instead of ten thousand elements. Without a "
	  "row widget a list can never show anything, which the designer says on the "
	  "list itself.",
	  "", "ui#elements" },
	{ "UI Widget/Selection", "",
	  "What clicking a row does. \"None\" is a list you only read. \"Single\" picks "
	  "one and drops the one before it. \"Multiple\" toggles each row you click, so "
	  "a second one adds rather than replaces — no key held down. Either way the "
	  "list fires On Selection Changed with the item's index, and Get List Selected "
	  "answers it later.",
	  "", "ui#elements" },
	{ "UI Widget/Show Header", "",
	  "Turns a list into a table: a band of column titles above the rows. The "
	  "titles are the NAMES of the elements in the row widget — rename the cell "
	  "and you rename the column, so the two can never say different things. The "
	  "row widget has to be a single Horizontal Box whose cells do not use Slot "
	  "Fill; anything else and the header shows nothing and says why once.",
	  "", "ui#elements" },
	{ "UI Widget/Header Height", "",
	  "How tall the band of titles is, in canvas units. It comes off the top of "
	  "the room the rows have, so a taller header is fewer rows and not a taller "
	  "list.",
	  "", "ui#elements" },
	{ "UI Widget/Header Color", "",
	  "What the band behind the column titles is filled with. Fully transparent "
	  "leaves it showing the list's own back colour, which is what a table inside "
	  "an already-dark card usually wants.",
	  "", "ui#elements" },
	{ "UI Widget/Header Text Color", "",
	  "The colour of the column titles, and of the thin seams between them. Its "
	  "own colour rather than the row text's: a header that reads exactly as loud "
	  "as its rows is a header nobody sees.",
	  "", "ui#elements" },
	{ "UI Widget/Header Font Size", "",
	  "How big the column titles are. Separate from anything in the row widget, "
	  "because the titles are drawn by the LIST and the rows draw themselves.",
	  "", "ui#elements" },
	{ "UI Widget/Resizable Columns", "",
	  "Whether the seams between the titles can be dragged. A drag takes from the "
	  "column on the right exactly what it gives the one on the left, so the "
	  "total stays the width of the list — nothing here scrolls sideways, and a "
	  "column dragged wider has to come from somewhere.",
	  "", "ui#elements" },
	{ "UI Widget/Column Widths", "",
	  "The column widths as text: \"120,80,200\". Read as PROPORTIONS, so a list "
	  "twice as wide gives every column twice the room and the numbers keep "
	  "meaning something after a resize. Too many entries are dropped and missing "
	  "ones take an average share, which is what makes adding a cell to the row "
	  "widget safe. Dragging a seam writes this, and it is carried across a "
	  "preview reload like anything else a person arranged by hand.",
	  "", "ui#elements" },
	{ "UI Widget/Sort Column", "",
	  "Which column shows the little sort marker, or -1 for none. It sorts "
	  "NOTHING: the list holds no items and cannot. A click on a title fires On "
	  "Header Clicked with the column index, the owner sorts its own array, calls "
	  "Refresh List and sets this to say which column it went by — the same "
	  "division of labour that lets ten thousand rows cost ten elements.",
	  "", "ui#elements" },
	{ "UI Widget/Sort Ascending", "",
	  "Which way the sort marker points. Like Sort Column it is a picture of what "
	  "the owner did, not an instruction to the list.",
	  "", "ui#elements" },
	{ "UI Widget/Expanded", "",
	  "Which sections of an accordion are folded open, as a bitmask — one bit per "
	  "child, the first section is bit 1. The tick boxes above set it; a graph can "
	  "set the number directly to open a set of sections at once. At most 32 "
	  "sections, because that is how many bits there are.",
	  "", "ui#elements" },
	{ "UI Widget/Group", "",
	  "Which radio buttons answer the same question. Buttons with the same name "
	  "are one group wherever they sit on the page — three rows of a grid, say. "
	  "Empty means the radio buttons under the same parent, which is the usual "
	  "case and needs no typing. Inside an embedded component the group stays "
	  "inside that copy, so two cards with a \"Size\" group are two questions.",
	  "", "ui#elements" },
	{ "UI Widget/Items", "",
	  "The tree, as text: one node per line, and the line's indentation is its "
	  "depth — a tab or two spaces per level. A line indented deeper than one "
	  "level below the line above is pulled back to that, so a stray tab never "
	  "loses a row. Events and Selected use the LINE NUMBER as the node index, "
	  "counting from 0 and skipping blank lines.",
	  "", "ui#elements" },
	{ "UI Widget/Indent", "",
	  "How far each level steps in, in canvas units. It is also the width of the "
	  "fold arrow's column at the row's own level: a press there folds, a press "
	  "anywhere else on the row picks.",
	  "", "ui#elements" },
	{ "UI Widget/Arrow Color", "",
	  "The colour of the fold arrows, which point down on an open branch and "
	  "right on a folded one. Leaves have no arrow.",
	  "", "ui#elements" },
	{ "UI Widget/Selected", "",
	  "The picked node, as its index in Items (the line number from 0), or -1 "
	  "for none. A node, not a row: folding a branch above it hides the "
	  "highlight but does not change the number, and unfolding brings it back. "
	  "Carried across a preview reload like anything a person picked.",
	  "", "ui#elements" },
	{ "UI Widget/Collapsed", "",
	  "Which branches are folded shut, as node indices: \"2,5\". Empty is "
	  "everything open, which is how a tree starts. Folding a branch that the "
	  "selection sits under moves the selection up onto it. A graph can set this "
	  "to fold a whole tree at once; OnNodeToggled fires when a person does.",
	  "", "ui#elements" },
	{ "UI Widget/Allow Multiple", "",
	  "On, any number of sections can be open at the same time. Off, opening one "
	  "folds the rest — which is a Tab Box that stacks, and sometimes exactly what "
	  "is wanted. Closing the last open one is allowed either way.",
	  "", "ui#elements" },
	{ "UI Widget/Open Header Color", "",
	  "What the heading band of an OPEN section is filled with. It is the one "
	  "thing that says open from closed, so it should not be the same colour as "
	  "Header Color.",
	  "", "ui#elements" },
	{ "UI Widget/Body Color", "",
	  "What is drawn behind an open section's content, under whatever the section "
	  "itself draws. Fully transparent by default: the section is usually a panel "
	  "with its own background.",
	  "", "ui#elements" },
	{ "UI Widget/Text Indent", "",
	  "How far in from the left edge a heading's text starts, in canvas units.",
	  "", "ui#elements" },
	{ "UI Widget/Bar Width", "",
	  "On anything that scrolls, how wide the scrollbar on the right edge is, in "
	  "canvas units — zero hides it and the wheel still works. On a Color Picker "
	  "the name means the hue strip beside the field instead.",
	  "", "ui#elements" },
	{ "UI Widget/Bar Color", "",
	  "What a scrollbar's thumb is filled with. There is no track behind it — an "
	  "empty groove is furniture nobody reads.",
	  "", "ui#elements" },
	{ "UI Widget/9-Slice", "",
	  "Stretches a picture without stretching its border: the four margins cut the "
	  "texture into a frame and a centre, the corners keep their size and only the "
	  "edges and the centre grow with the box. The heading shows the margins, or "
	  "\"off\" while all four are 0, which draws the picture whole.",
	  "", "ui#elements" },
	{ "UI Widget/Margins (L, T, R, B)", "",
	  "The 9-slice margins, left, top, right, bottom, counted in the texture's own "
	  "pixels (the source size is shown under the Texture slot). 0 on every side "
	  "switches slicing off. Graphs set them one at a time, as Slice Left, Slice "
	  "Top, Slice Right and Slice Bottom.",
	  "", "ui#elements" },
	{ "UI Widget/Slice Fill Centre", "",
	  "Whether the middle piece of a 9-sliced picture is drawn. Off leaves only the "
	  "frame, for a border around content that brings its own background.",
	  "", "ui#elements" },
	{ "UI Widget/Flip Horizontal", "",
	  "Mirrors the image left to right inside its box, the way the finished picture "
	  "looks: an arrow that points right now points left. On a 9-sliced image the "
	  "whole frame is mirrored, so the Slice Left margin ends up on the right edge. "
	  "The editor preview and the running game flip the same way.",
	  "", "ui#elements" },
	{ "UI Widget/Pixelated", "",
	  "Draws the image without smoothing: every pixel of the picture stays a sharp "
	  "square however large the element is, which is what pixel art wants. Off "
	  "blends neighbouring pixels, which suits photos and icons. The designer "
	  "preview always draws smoothed; Play and the exported game show the setting "
	  "(Software, Metal and OpenGL; Vulkan and Direct3D still smooth).",
	  "", "ui#elements" },
	{ "UI Widget/Sheet Columns", "",
	  "Plays the picture as a sprite sheet: how many frames sit side by side in "
	  "it. 1 column and 1 row is an ordinary picture. Frames play left to right, "
	  "then row by row, looping.",
	  "", "ui#elements" },
	{ "UI Widget/Sheet Rows", "",
	  "How many rows of frames the sprite sheet has. Together with Sheet Columns "
	  "it cuts the picture into equal cells.",
	  "", "ui#elements" },
	{ "UI Widget/Sheet Frames", "",
	  "How many of the cells are frames, counted from the top left. 0 uses every "
	  "cell; fewer leaves the last cells of the grid out, for a sheet whose last "
	  "row is not full.",
	  "", "ui#elements" },
	{ "UI Widget/Sheet FPS", "",
	  "Frames per second the sheet plays at. 0 holds the first frame. The "
	  "designer shows the first frame; Play and the exported application animate.",
	  "", "ui#elements" },
	{ "UI Widget/Flip Vertical", "",
	  "Mirrors the image top to bottom inside its box. Combined with Flip "
	  "Horizontal it is the picture turned half a circle. On a 9-sliced image the "
	  "Slice Top margin ends up at the bottom edge.",
	  "", "ui#elements" },
	{ "UI Widget/Corner Radius", "",
	  "How far the surface's corners are rounded off, in canvas pixels. It is one "
	  "number for all four; at half the shorter side the shape becomes a capsule, "
	  "and no further, so the field stops there: a larger number would change "
	  "nothing on screen. Text and the layout boxes do not have it, because they "
	  "have no surface to round.",
	  "", "ui#elements" },
	{ "UI Widget/Per Corner", "",
	  "Rounds each corner on its own: the four fields are laid out where the "
	  "corners are, top row first. A tab, a chat bubble and the head of a card are "
	  "all one rounded and one square pair. Switching back off keeps the top-left "
	  "value and gives it to the other three.",
	  "", "ui#elements" },
	{ "UI Widget/Border Width", "",
	  "An outline drawn INSIDE the surface, following its rounding. Inside rather "
	  "than around it, so a thicker line never overlaps the neighbours: the "
	  "element's rectangle is what the layout gave it and does not grow.",
	  "", "ui#elements" },
	{ "UI Widget/Border Color", "",
	  "The outline's colour. Its own alpha, so a faint hairline over a dark "
	  "surface needs no second element.",
	  "", "ui#elements" },
	{ "UI Widget/Gradient", "",
	  "Fades the surface from its own colour to a second one instead of filling it "
	  "flat. It is a property, not a shader: it costs no material, shows in the "
	  "designer straight away, and works in every backend.",
	  "", "ui#elements" },
	{ "UI Widget/Gradient Color", "",
	  "The colour the surface fades TO. It starts at the element's own colour, so "
	  "a gradient is two colours and an angle and nothing else.",
	  "", "ui#elements" },
	{ "UI Widget/Gradient Shape", "",
	  "Linear fades along an angle, across the whole surface. Radial fades out of "
	  "the middle to the farthest corner — a glow behind a dialog, a spotlit card, "
	  "the soft centre of a button. A radial fade has no direction, so the angle "
	  "is not offered while it is picked.",
	  "", "ui#elements" },
	{ "UI Widget/Gradient Angle", "",
	  "Which way the fade runs, clockwise from straight down: 0 fades top to "
	  "bottom, 90 left to right. Down at zero because a vertical fade is what a "
	  "button or a header almost always wants, and the common case should need no "
	  "number typed into it.",
	  "", "ui#elements" },
	{ "UI Widget/Shadow", "",
	  "A drop shadow: the element's own shape drawn again underneath it, in one "
	  "colour, offset and softened. It is not a blur pass — it is one more "
	  "rectangle, which is why it costs nothing and works everywhere.",
	  "", "ui#elements" },
	{ "UI Widget/Shadow Color", "",
	  "The shadow's colour, alpha included. Real shadows are not black: a shadow "
	  "tinted towards the surface under it looks like light instead of like dirt.",
	  "", "ui#elements" },
	{ "UI Widget/Shadow Blur", "",
	  "How far the shadow fades out past the shape, in canvas pixels. Small and "
	  "tight reads as a card lying on the page, wide and faint as something "
	  "floating well above it.",
	  "", "ui#elements" },
	{ "UI Widget/Shadow Offset", "",
	  "How far the shadow is pushed from the shape, x then y, positive being right "
	  "and down. It is where the light is: one offset for everything on a screen "
	  "looks lit, a different one per element looks broken.",
	  "", "ui#elements" },
	{ "UI Widget/Inner Shadow", "",
	  "The same falloff cast INWARDS from the element's own edge, drawn on its "
	  "surface: a pressed key, a well, a field sunk into the page. Independent of "
	  "the drop shadow — an element may have both, one, or neither.",
	  "", "ui#elements" },
	{ "UI Widget/Inner Shadow Color", "",
	  "The colour darkening the inside of the rim, alpha included.",
	  "", "ui#elements" },
	{ "UI Widget/Inner Shadow Blur", "",
	  "How deep into the element the rim shading reaches, in canvas pixels.",
	  "", "ui#elements" },
	{ "UI Widget/Text Shadow", "",
	  "The words drawn once more behind themselves, moved and in one colour. It "
	  "keeps a label readable on a bright or busy picture. Not the Shadow of a "
	  "panel, which is its box.",
	  "", "ui#elements" },
	{ "UI Widget/Text Shadow Offset", "",
	  "How far the shadow is moved from the letters, x then y, positive being "
	  "right and down. In canvas pixels; it grows with the reader's text size.",
	  "", "ui#elements" },
	{ "UI Widget/Text Shadow Color", "",
	  "The shadow's colour, alpha included. Text that fades out takes its shadow "
	  "along.",
	  "", "ui#elements" },
	{ "UI Widget/Outline Width", "",
	  "How thick the line around each letter is, in canvas pixels; 0 is none. "
	  "Much wider than the letters' own strokes it shows gaps at the corners.",
	  "", "ui#elements" },
	{ "UI Widget/Outline Color", "",
	  "The colour of the line around the letters. Keep it solid: a see-through "
	  "one gets darker where the copies overlap.",
	  "", "ui#elements" },
	{ "UI Widget/Text Align", "",
	  "Where the text sits inside its own box: the nine cells are left/centre/right "
	  "across and top/middle/bottom down. This is not the anchor — the anchor places "
	  "the element in its parent, this places the letters in the element. A caption "
	  "stretched across a button needs this one. A Combo Box has it too: the "
	  "selected entry sits there, and every row of the open list takes the "
	  "left/centre/right half of it. Every other control that draws text of its "
	  "own (a text field's content, the label of a check box or radio button, tab "
	  "and section captions, list headers, a toast) has the middle row of that grid "
	  "instead: left, centre or right. No cell lit is Default, what that control has "
	  "always done; click the lit cell to go back to it. In a text field it "
	  "moves a line shorter than the field; a longer one scrolls as before. A "
	  "multi-line field aligns each of its lines by itself.",
	  "", "ui#designer" },
	{ "UI Widget/Slot Fill", "",
	  "0 keeps the widget's own size along the box's axis. Above 0 it takes a "
	  "share of the space left over instead, split between the filling children "
	  "in proportion — two at 1 each take half.",
	  "", "ui#widgets" },
	{ "UI Widget/Slot Align H", "",
	  "Where the widget sits sideways inside the slot its container gives it. "
	  "Fill stretches it to the slot's full width, which is what every box child "
	  "did before this existed; Left, Center and Right keep the widget's own "
	  "Width and pin it to that side of the slot. In a Grid the slot is the cell; "
	  "a Wrap Box has no such row because there the slot is the widget's width.",
	  "", "ui#widgets" },
	{ "UI Widget/Slot Align V", "",
	  "The same for the vertical direction: Fill takes the slot's full height, "
	  "Top, Center and Bottom keep the widget's own Height and pin it. Along a "
	  "box's own axis the slot is only taller than the widget when Slot Fill is "
	  "above 0, so this row mostly matters for a filling child, for a cell in a "
	  "Grid, and for a short widget on a tall line in a Wrap Box.",
	  "", "ui#widgets" },
	{ "UI Widget/Slot Padding (L, T, R, B)", "",
	  "Room the slot keeps free around the widget, one number per side: left, "
	  "top, right, bottom, in canvas units. Unlike the container's own Padding, "
	  "which is one distance around everything, this belongs to one child — a "
	  "label that wants space on its right and nowhere else. It counts towards "
	  "what the widget occupies, so the next child starts after it, Size To "
	  "Content grows by it and a Scroll Box scrolls that much further.",
	  "", "ui#widgets" },
	{ "UI Widget/Width", "",
	  "How wide the widget is, in canvas pixels. It is gone from this panel on an "
	  "axis the widget is stretched across: there it has margins, not a width.",
	  "", "ui#designer" },
	{ "UI Widget/Height", "",
	  "How tall the widget is. Same rule as the width — a stretched axis has "
	  "margins instead.",
	  "", "ui#designer" },
	{ "UI Widget/Position", "",
	  "Where the widget's pivot sits, measured from its anchor. Not from the "
	  "corner of the screen: that is the whole point of the anchor, and it is why "
	  "these numbers stay small and stay right on a different screen.",
	  "", "ui#designer" },
	{ "UI Widget/Position X", "",
	  "The horizontal half of that, shown alone because the vertical axis is "
	  "stretched and has margins instead.",
	  "", "ui#designer" },
	{ "UI Widget/Position Y", "",
	  "The vertical half, shown alone because the horizontal axis is stretched.",
	  "", "ui#designer" },
	{ "UI Widget/Size", "",
	  "Width and height together. A container set to size itself to its content "
	  "owns these two numbers, so there they are greyed out.",
	  "", "ui#designer" },
	{ "UI Widget/Pivot", "",
	  "The point of the widget that its position refers to, and the point it "
	  "rotates about. 0,0 is the top left corner, 0.5,0.5 the middle, 1,1 the "
	  "bottom right. On the canvas it is the ringed dot in the selected "
	  "element: drag it to move the pivot while the element stays where it is "
	  "(it catches at the edges and the middle; hold Alt to place it freely).",
	  "", "ui#designer" },
	{ "UI Widget/Step", "",
	  "The grid a slider's value lands on, counted from Min: dragging and the "
	  "arrow keys both move in steps of this size. 0 means any value. If the "
	  "step does not divide the range, the last step below Max is the end.",
	  "", "ui#designer" },
	{ "UI Widget/Vertical", "",
	  "Turns the slider upright: Min at the bottom, Max at the top. Up and "
	  "Down change the value then, and Left and Right move the focus on.",
	  "", "ui#designer" },
	{ "UI Widget/Use Material's Value", "",
	  "Drops this element's own value for the parameter: it shows the "
	  "material's value again and follows it when the material changes.",
	  "", "ui#designer" },
	{ "UI Palette/Carousel", "",
	  "Pages shown one at a time and turned: its children are the pages. An "
	  "arrow on either side, a row of dots underneath (click one to jump), a "
	  "swipe across it, or Left/Right on keys and gamepad once the focus has "
	  "nowhere further to go inside the page. On Value Changed fires with "
	  "the new page. The page switches at once; it does not slide. Work on "
	  "another page in the designer by setting Page.",
	  "", "ui#elements" },
	{ "UI Widget/Page", "",
	  "Which of the carousel's pages shows, counted from 0. Out of range "
	  "shows the first.",
	  "", "ui#designer" },
	{ "UI Widget/Wrap", "",
	  "After the last page comes the first again, and before the first the "
	  "last. Off: the arrows stop at the ends and go pale there.",
	  "", "ui#designer" },
	{ "UI Widget/Show Arrows", "",
	  "The arrow on either side. They take their width from the page; "
	  "without them the page is as wide as the carousel.",
	  "", "ui#designer" },
	{ "UI Widget/Show Dots", "",
	  "The row of dots under the page, one per page, the shown one "
	  "highlighted. A click on a dot goes to its page.",
	  "", "ui#designer" },
	{ "UI Widget/Arrow Size", "",
	  "Width of each arrow's column, in canvas pixels. The arrow itself is "
	  "drawn to fit it.",
	  "", "ui#designer" },
	{ "UI Widget/Dot Size", "",
	  "Diameter of a page dot, in canvas pixels. The row under the page is "
	  "two and a half dots high.",
	  "", "ui#designer" },
	{ "UI Palette/Toast", "",
	  "Short messages that fade in, stay a moment and fade out by themselves "
	  "(\"Saved\", \"Item picked up\"). Nothing shows until a graph or script "
	  "calls Show Toast with this element's name and a text. The element's "
	  "rect is one message; further ones stack beside it, the newest in "
	  "place. It never takes a click. The stacked rows lie outside the rect, "
	  "so do not put it inside a box that clips.",
	  "", "ui#elements" },
	{ "UI Widget/Duration", "",
	  "Seconds a toast message stays fully visible. The two fades come on top.",
	  "", "ui#designer" },
	{ "UI Widget/Fade", "",
	  "Seconds a toast message takes to fade in, and again to fade out. 0 = "
	  "it is simply there and gone.",
	  "", "ui#designer" },
	{ "UI Widget/Max Count", "",
	  "How many toast messages may be up at once. One more than this and the "
	  "oldest goes at once.",
	  "", "ui#designer" },
	{ "UI Widget/Stack Up", "",
	  "Older toast messages move up instead of down. For a toast placed at "
	  "the bottom of the screen.",
	  "", "ui#designer" },
	{ "UI Widget/Range", "",
	  "Gives the slider a second handle: it then holds a span from Value Low "
	  "to Value, and the fill lies between the two. A press takes the nearer "
	  "handle. With keys or a gamepad the arrows move one handle, and Enter or "
	  "the south button switches to the other. On Value Changed fires for "
	  "either handle, with the value of the one that moved.",
	  "", "ui#designer" },
	{ "UI Widget/Value Low", "",
	  "The lower end of a Range slider. It never passes Value: where the two "
	  "would cross, the one being moved stops at the other.",
	  "", "ui#designer" },
	{ "UI Widget/Radial", "",
	  "Fills the progress bar as a pie that grows clockwise, cut to the bar's "
	  "own shape: round it fully for a circular timer, or leave it square for "
	  "a cooldown over an icon. The element's Material is not used for a "
	  "radial fill.",
	  "", "ui#designer" },
	{ "UI Widget/Start Angle", "",
	  "Where a radial fill begins, in degrees clockwise from straight up.",
	  "", "ui#designer" },
	{ "UI Widget/Min Size", "",
	  "The width and height this widget never goes below, whoever decides its "
	  "size: a layout box, an anchor stretched across the parent, or its own "
	  "content. 0 on an axis means no floor there.",
	  "", "ui#designer" },
	{ "UI Widget/Max Size", "",
	  "The width and height it never goes above. 0 on an axis means no ceiling "
	  "there. A ceiling below the floor loses, because \"never smaller than "
	  "this\" is the promise a layout can keep.",
	  "", "ui#designer" },
	{ "UI Widget/Left/Right", "",
	  "The margins from the parent's left and right edges. They replace position "
	  "and width because this widget is anchored across the whole horizontal "
	  "axis: it has no width of its own there, it has two distances.",
	  "", "ui#designer" },
	{ "UI Widget/Top/Bottom", "",
	  "The same for the vertical axis: distance from the top edge, distance from "
	  "the bottom.",
	  "", "ui#designer" },
	{ "UI Widget/Offset TL", "",
	  "Distance from the anchored top and left edges of the parent. Stretched on "
	  "both axes, a widget is four margins and nothing else — all four at 0 means "
	  "exactly the anchored area.",
	  "", "ui#designer" },
	{ "UI Widget/Offset BR", "",
	  "Distance from the anchored right and bottom edges. Positive numbers pull "
	  "the edge inwards, whichever edge it is.",
	  "", "ui#designer" },
	{ "UI Widget/Layer", "",
	  "Who is drawn on top when two widgets overlap. Higher wins; ties fall back "
	  "to the order in the hierarchy.",
	  "", "ui#designer" },
	{ "UI Widget/Visible", "",
	  "Off hides this widget and everything inside it. It still exists, the graph "
	  "can still reach it, and it takes no clicks while hidden.",
	  "", "ui#widgets" },
	{ "UI Widget/Enabled", "",
	  "Off greys the widget out and makes it inert — this one and everything "
	  "inside it. Visible but not usable, which is the state a form control wants "
	  "while it is not applicable.",
	  "", "ui#widgets" },
	{ "UI Widget/Rotation", "",
	  "Turns this widget AND its children about the pivot. Layout is computed "
	  "unrotated, so a tilted widget does not shove its neighbours around.",
	  "", "ui#designer" },
	{ "UI Widget/Opacity", "",
	  "Fades this widget and everything inside it. One value on a root panel "
	  "fades a whole menu, which is what a menu fade-in is made of.",
	  "", "ui#widgets" },
	{ "UI Widget/Hover Cursor", "",
	  "Which mouse cursor is shown while the pointer is over this widget. It "
	  "needs the widget to be hit-testable, since a widget the pointer passes "
	  "through is never hovered.",
	  "", "ui#runtime" },
	{ "UI Widget/Hit Testable", "",
	  "Off makes the widget transparent to the pointer: clicks pass straight "
	  "through it to whatever is behind. For decoration that must not swallow "
	  "input.",
	  "", "ui#runtime" },
	{ "UI Widget/Window Drag", "",
	  "Pressing here moves the WINDOW, the way a title bar does. For an "
	  "application that draws its own title bar and asked the system for a "
	  "window without one (window mode Borderless). Independent of hit-testable: "
	  "a title bar is usually a container the pointer passes through, and "
	  "anything clickable sitting on it — a close button — keeps its click.",
	  "", "ui#runtime" },
	{ "UI Widget/Effects", "",
	  "What this element does while it is hovered, pressed, focused or disabled: "
	  "a tint, a scale, a shift, a glow, a sheen, a fade to grey. No material and "
	  "no graph needed; the engine builds the shader for the ones that need one.",
	  "", "ui#widgets" },
	{ "UI Widget/Bindings", "",
	  "Properties of this element that follow something else: a variable of "
	  "this widget's graph (written into the property every frame while the "
	  "widget runs) or a parameter the page embedding the widget sets. No "
	  "node needed for either.",
	  "", "ui#widgets" },
	{ "UI Widget Bindings/Add Binding", "",
	  "Pick a property, then a variable of this widget's graph whose type "
	  "fits, or make the property a new parameter. A number, a switch or a "
	  "text can feed a text property; numbers feed numbers; a colour a colour.",
	  "", "ui#widgets" },
	{ "UI Widget Bindings/New Parameter", "",
	  "Offers this property to pages that embed the widget, under the "
	  "property's name. Rename or remove it in the canvas's Parameters list.",
	  "", "ui#widgets" },
	{ "UI Widget Bindings/Remove", "",
	  "Unbinds the property; it keeps the value it holds here.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/State", "",
	  "Which state's effects are listed below. The canvas shows the selection in "
	  "that state while you edit (the toolbar's State preview follows).",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Tint", "",
	  "The colour the element leans towards in this state. Alpha is how far: 0 "
	  "leaves it alone, 1 replaces its colour.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Scale", "",
	  "Size in this state, about the element's centre. 1 = as authored. Children "
	  "grow with it. The clickable area stays where it was.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Offset", "",
	  "How far the element moves in this state, in canvas units. Children move "
	  "with it.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Glow", "",
	  "Light along the inside of the element's outline. Alpha is the strength. "
	  "Drawn over the element, which keeps its texture and border. Needs the "
	  "element's Material slot to be empty: an own Material replaces it.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Sheen", "",
	  "A highlight that sweeps across the element while the state lasts. "
	  "0..1 = how bright.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Desaturate", "",
	  "Fades the element's colours towards grey; 1 leaves none. A texture keeps "
	  "its own colours (tint it instead). The usual look of a "
	  "disabled control.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Remove", "",
	  "Takes this effect out of the state (back to its neutral value).",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Add Effect", "",
	  "Adds an effect to the state chosen above. Glow and Sheen are "
	  "only offered on elements that have a Material slot.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Transition", "",
	  "Seconds a state change takes to arrive, for all four states and for a "
	  "button's own hover colours. 0 = at once.",
	  "", "ui#widgets" },
	{ "UI Widget Effects/Takes Pointer", "",
	  "Lets hover and press reach an element that is not a control by itself (a "
	  "panel, an image). Buttons and the other controls take the pointer anyway.",
	  "", "ui#widgets" },
	{ "UI Widget/Clip Children", "",
	  "Cuts everything inside this widget off at its own edge. Clipped pixels are "
	  "neither drawn nor clickable — it is what makes a list longer than its box "
	  "look like a list in a box instead of spilling across the screen.",
	  "", "ui#widgets" },
	{ "UI Widget/Focus Frame", "",
	  "While anything INSIDE this element has the keyboard focus, the focus ring "
	  "is drawn around this element instead of around whatever holds it. A "
	  "search field is a rounded frame with an icon and a text field inset "
	  "between them: the field takes the keys, but the frame is what a person "
	  "sees as the control, and a ring around the field alone is a small "
	  "rectangle floating inside a pill. Set it on the frame.",
	  "", "ui#widgets" },
	{ "UI Widget/Tab Index", "",
	  "Where Tab goes next. Left at 0 the route follows the tree on the left, "
	  "parents before their children, which is the order you arranged and the "
	  "only one you can predict. A number above 0 pulls the element to the front "
	  "of the route, ahead of every 0, in ascending order: that is how a grid "
	  "that reads down its columns gets tabbed down its columns. A number below "
	  "0 takes it off the route altogether, and only off the route — a click and "
	  "the arrow keys still reach it.",
	  "", "ui#widgets" },
	{ "UI Widget/Accepts Drop", "",
	  "Makes this element a drop zone: a file dragged in from the desktop and let "
	  "go over it fires On File Dropped, once per file, with the file's path. The "
	  "drop travels UP from whatever the pointer met to the first element that "
	  "accepts one, so set it on the panel and not on the label inside it. Where "
	  "nothing accepts, the window took it and the Game Instance hears it instead. "
	  "Something Draggable from inside the application lands here too, with On "
	  "Drop — and before that On Drag Enter (with the carried payload) when it "
	  "arrives over this zone and On Drag Leave when it moves off again or the "
	  "drag is cancelled, so an inventory slot can light up or open a gap while "
	  "the hand is still deciding.",
	  "", "ui#widgets" },
	{ "UI Widget/RichText", "",
	  "Reads the Text as MARKUP instead of as plain words. What it understands: "
	  "<color=#ff8800>, <size=1.5>, <b> and <link=id>, each closed by </>, plus "
	  "<icon=home> for one of the built-in icons and << for a literal '<'. An "
	  "icon inserts a single character and inherits the colour, size and link it "
	  "stands in. <b> needs the project's text weight to be Regular, since "
	  "nothing is bolder than bold (Project Settings > Game > Fonts). A link makes "
	  "that stretch of words "
	  "clickable — the pointer turns into a hand over it and On Link Clicked "
	  "fires with the id — while the rest of the label stays as inert as any "
	  "other text. Anything the parser does not fully understand is left as "
	  "text, so a stray '<' shows up as one rather than eating the sentence. "
	  "Off by default: a label written before this may hold a '<' that means a "
	  "'<'. Sizes are a MULTIPLE of Font Size, not pixels.",
	  "", "ui#widgets" },
	{ "UI Widget/Draggable", "",
	  "Lets this element be picked up and carried onto a drop zone. The drag "
	  "begins at a DISTANCE, not at the press, so a draggable element can still "
	  "be clicked. It fires On Drag Started when it lifts, On Drag Moved for "
	  "every movement while it is carried (with the pointer as a point in this "
	  "widget's canvas units, the same space Position is in, so a ghost at the "
	  "root follows the hand with nothing but a Set Position; inside a container "
	  "subtract the parent's offset), and On Drag Ended when it lands, with a "
	  "bool saying whether anything took it; the zone it was dropped on gets On "
	  "Drop. Like Accepts drop, this bubbles: pressing the label of a draggable "
	  "card carries the card.",
	  "", "ui#widgets" },
	{ "UI Widget/Drag Payload", "",
	  "What this element calls itself when it is dropped somewhere: the string "
	  "the target receives with On Drop. A list row writes its index in here, a "
	  "tool button its tool. Left empty it falls back to the element's name, "
	  "which is enough for dragging one named thing onto another without a line "
	  "of logic.",
	  "", "ui#widgets" },

	{ "UI Graph/Event Graph", "Event Graph",
	  "The widget's main graph, where the event handlers live. The functions "
	  "below it are sub-graphs of their own; this is the one that runs by itself.",
	  "", "ui#graph" },
	{ "UI Graph/Get", "Get",
	  "Adds a node that READS this property or variable. Dropping something from "
	  "the hierarchy or the variables list onto the canvas is what offers this. "
	  "For an element it adds two: the element's reference and a Get of the "
	  "property on it, already wired.",
	  "", "ui#graph" },
	{ "UI Graph/Set", "Set",
	  "Adds a node that WRITES it. A function-local variable can only be used "
	  "inside its own function, which is why this is sometimes greyed out. For "
	  "an element: its reference and a Set of the property on it, wired.",
	  "", "ui#graph" },
	{ "UI Graph/Reference", "Reference",
	  "Adds the element as an object: a small node with the element's name and "
	  "one output. Drag off that output for Get or Set of any of its properties, "
	  "or store it in a variable of the element's type.",
	  "", "ui#graph" },
	{ "UI Graph/Get Ref", "Get Ref",
	  "The same read, but through a REFERENCE: the node takes a widget and the "
	  "element's NAME instead of being tied to this one element. Leave its "
	  "Target unwired and it means this widget, so it behaves like the plain "
	  "Get — wire one in and the same node reads the same element of a widget "
	  "somewhere else. That is what lets one function serve every card on a "
	  "page instead of one node per card.",
	  "", "ui#graph" },
	{ "UI Graph/Set Ref", "Set Ref",
	  "The same write through a reference. Needs the element to have a name, "
	  "because a name is what a reference can carry — an id belongs to the asset "
	  "that made it and means nothing in another widget.",
	  "", "ui#graph" },
	{ "UI Graph/Get Widget Ref", "Get Widget Ref",
	  "A reference to the COMPONENT sitting in this slot. A component is a class "
	  "like any other, so from here you can call its functions, bind its events "
	  "and read its public variables — and tell one of three identical cards "
	  "apart. Offered only on a slot, because only a slot holds an instance; "
	  "everything else on this menu is a property.",
	  "", "ui#graph" },
	{ "UI Graph/Show the node that failed", "Show the node that failed",
	  "Jumps to the node the compile check stopped at, opening its sub-graph and "
	  "selecting it. The message says what went wrong; this says where.",
	  "", "horizoncode#compiler" },

	{ "UI Variable/Name", "",
	  "What this variable is called. The rename carries: every Get and Set node "
	  "using it is renamed with it, so the wiring survives.",
	  "", "ui#graph" },
	{ "UI Variable/Access", "",
	  "Public can be read and written from a script through "
	  "widget:callFunction (UI.Widget.callFunction). Private is the widget's own "
	  "business.",
	  "", "ui#graph" },
	{ "UI Variable/Expose on Spawn", "",
	  "Every Create Widget of this widget gets an input for this variable. A "
	  "wired input, or one with a value typed on it, is set on the new widget "
	  "before its Pre Construct runs, so the widget's own first code already "
	  "sees it. Left alone, the input keeps the default shown here. Public "
	  "variables only.",
	  "", "ui#graph" },
	{ "UI Variable/Source Mode", "",
	  "Pull on Construct fills this variable from somewhere else the moment the "
	  "widget is created, before PreConstruct runs, once. Bind To keeps it "
	  "following the source: at the end of every frame a changed source value "
	  "is written here, in time for that frame's picture. When the source cannot "
	  "answer, the default (now called Fallback) stays, and the log says why "
	  "once per widget class.",
	  "", "ui#graph" },
	{ "UI Variable/Source", "",
	  "Game Instance: one of its public variables. Creator: a public variable of "
	  "whoever ran the Create Widget that made this one. Reference (Bind To "
	  "only): a public variable of whatever an object variable of this widget "
	  "holds.",
	  "", "ui#graph" },
	{ "UI Variable/Reference", "",
	  "The object variable to bind through. Whatever it holds is the source; "
	  "empty means the Initial Value stays, without a warning.",
	  "", "ui#graph" },
	{ "UI Variable/Creator Class", "",
	  "The class expected to create this widget. It fills the Variable list and "
	  "is where Add to Target writes; another creator leaves the fallback.",
	  "", "ui#graph" },
	{ "UI Variable/Variable", "",
	  "The public variable of the source to copy. What cannot land here is "
	  "greyed with the reason.",
	  "", "ui#graph" },
	{ "UI Variable/Member", "",
	  "One field of a struct variable instead of the whole struct. Renamed "
	  "fields are still found.",
	  "", "ui#graph" },
	{ "UI Variable/Struct Type", "",
	  "The struct a missing source variable is created as, for a member pull.",
	  "", "ui#graph" },
	{ "UI Variable/Add to Target", "",
	  "Creates what the source is missing, in the Game Instance or the creator "
	  "class: the variable, a struct variable, or the struct's field.",
	  "", "ui#graph" },
	{ "UI Variable/Position##vdef", "Default Position",
	  "The position this transform variable starts at, when the widget is "
	  "created. It is a starting value, not a binding to anything.",
	  "", "ui#graph" },
	{ "UI Variable/Rotation##vdef", "Default Rotation",
	  "The rotation it starts at, in degrees per axis.", "", "ui#graph" },
	{ "UI Variable/Scale##vdef", "Default Scale",
	  "The scale it starts at. 1,1,1 is unscaled.", "", "ui#graph" },
	{ "UI Variable/Delete Variable", "Delete Variable",
	  "Removes the variable. Get and Set nodes that used it are left where they "
	  "are and read a default from then on, so nothing breaks silently — but "
	  "nothing is repaired either.",
	  "", "ui#graph" },

	{ "UI Graph Node/Name", "",
	  "What this function is called. Calls resolve by name, so renaming it "
	  "renames the Call and Return nodes that named it and the wiring survives.",
	  "", "ui#graph" },
	{ "UI Graph Node/Access", "",
	  "Public makes the function callable from a script through "
	  "widget:callFunction() (UI.Widget.callFunction). Private keeps it inside the widget.",
	  "", "ui#graph" },
	{ "UI Graph Node/Event", "",
	  "Which event this handler answers. Picked from the bound widget's own "
	  "events, or typed freely when the node is bound to no particular widget — "
	  "Construct, Tick and Destruct are fired by every widget there is.",
	  "", "ui#graph" },
	{ "UI Graph Node/(Any)", "(Any)",
	  "Bind this node to no particular widget. It then answers for the widget as "
	  "a whole, which is what the lifecycle events need.",
	  "", "ui#graph" },
	{ "UI Graph Node/Property", "",
	  "Which property of the bound widget this node reads or writes — its own "
	  "type-specific ones plus the shared set every widget has. Picking one "
	  "re-types the node's value pin, and a wire that no longer typechecks is "
	  "dropped.",
	  "", "ui#graph" },
	{ "UI Graph Node/Function", "",
	  "Which of this widget's functions the call runs. Picking one re-syncs the "
	  "call's pins with that function's inputs and results.",
	  "", "ui#graph" },
	{ "UI Graph Node/Delete Node", "Delete Node",
	  "Removes the selected node and the links that ran through it.",
	  "", "ui#graph" },

	// ── Input actions ────────────────────────────────────────────────────────
	// An input asset is a list of actions and, under each, the physical things
	// that fire it. The panel's buttons are short verbs whose difference is the
	// whole point: Bind REPLACES one row, Auto Detect ADDS a row.
	{ "Input Action/Button", "",
	  "The action is on or off — a key, a mouse button, a pad button. It fires a "
	  "pressed and a released event and carries no number.",
	  "", "systems#input" },
	{ "Input Action/Axis", "",
	  "The action is one number, from -1 to 1. A stick or a trigger drives it "
	  "directly; a pair of keys drives it as the + and the - half.",
	  "", "systems#input" },
	{ "Input Action/Axis 2D", "",
	  "The action is two numbers, a direction rather than an amount — a stick, or "
	  "four keys. Movement wants this rather than two separate axes, because "
	  "diagonal is then one movement and not two.",
	  "", "systems#input" },
	{ "Input Action/Bind", "Bind",
	  "Arms this row and waits for the input it should read — a key, a gamepad "
	  "button, a mouse button, a stick or a trigger, whichever the row is for. "
	  "What you press REPLACES what the row had. Click again or press Esc to "
	  "cancel; a mouse row takes Esc only, because the click would be the "
	  "binding.",
	  "", "systems#input" },
	{ "Input Action/+ Add Binding", "Add Binding",
	  "Opens a searchable list of everything this action could be bound to, "
	  "narrowed to what its type can use. The way in when you know the name of "
	  "the key or button you want.",
	  "", "systems#input" },
	{ "Input Action/Auto Detect", "Auto Detect",
	  "Listens on the keyboard, the mouse and the gamepad at once, and ADDS "
	  "whatever you press first as a new binding. To replace one that is already "
	  "there, use the Bind button in its own row instead.",
	  "", "systems#input" },
	{ "Input Action/Press any input\xE2\x80\xA6", "Press any input",
	  "Auto Detect is listening. Press a key, click a mouse button or press a "
	  "gamepad button and it is added. On an axis action a key or pad button "
	  "becomes the + half of the pair, and moving a stick or pulling a trigger "
	  "binds that instead. Esc, or this button, cancels.",
	  "", "systems#input" },
	{ "Input Action/+ Add Action Entry", "Add Action Entry",
	  "Adds another action to this asset — one more named thing the game can "
	  "ask about, with its own bindings.",
	  "", "systems#input" },
	{ "Input Action/Fires while the game is paused", "",
	  "A pause (Set Time Scale 0) silences every action by default, or the "
	  "player would keep shooting through the pause menu. Switch this on for the "
	  "few that have to get through anyway: opening and closing the menu, "
	  "navigating it, confirming. Presses that arrive while a silenced action is "
	  "paused are dropped, not queued for the moment the game resumes.",
	  "", "systems#input" },

	// ── Landscape: the creation form ─────────────────────────────────────────
	// Nine numbers that decide what the ground looks like before there is any
	// ground to look at. Octaves, Lacunarity and Gain are the noise vocabulary,
	// and nobody should have to know it to make a hill.
	{ "New Landscape/Material", "",
	  "The material the new landscape is created with; it decides which layers can "
	  "be painted. Leave it empty for the engine's default terrain material. It "
	  "can be changed later from the Landscape panel.",
	  "", "editor#landscape-mode" },
	{ "New Landscape/Heightmap", "",
	  "A greyscale texture that shapes the ground as the landscape is created: "
	  "black is 0 m, white is the Height Scale. With one set, the noise settings "
	  "are not used. Project textures are 8-bit; use Choose File for a 16-bit PNG "
	  "or an .r16 when the terrain is tall.",
	  "", "editor#landscape-mode" },
	{ "New Landscape/Choose File...", "",
	  "Picks a heightmap straight from the disk: 8- or 16-bit PNG, PGM, or a "
	  "headerless 16-bit .r16/.raw. Reading it directly keeps the full 16-bit "
	  "precision, which a texture asset does not.",
	  "", "editor#landscape-mode" },
	{ "New Landscape/Remove File", "",
	  "Forgets the chosen heightmap file; the landscape will be created from the "
	  "noise settings below instead.",
	  "", "editor#landscape-mode" },
	{ "New Landscape/Flip Z", "",
	  "Mirrors the heightmap top-to-bottom before it is laid over the landscape. "
	  "Some tools export their maps the other way up; this is the fix.",
	  "", "editor#landscape-mode" },
	{ "New Landscape/Use Image Resolution", "",
	  "Gives the landscape the heightmap's own vertex resolution (rounded to the "
	  "2^n+1 the chunks use, at most 513) instead of resampling the picture onto "
	  "the Resolution above.",
	  "", "editor#landscape-mode" },
	{ "New Landscape/Width (X)", "",
	  "How wide the new landscape will be along X, in metres. The green preview "
	  "grid in the viewport is this size.",
	  "", "scenes#terrain" },
	{ "New Landscape/Depth (Z)", "",
	  "How deep it will be along Z, in metres. With the width it sets the "
	  "footprint the preview grid shows.",
	  "", "scenes#terrain" },
	{ "New Landscape/Resolution", "",
	  "How many vertices the landscape has per side, from 2 to 512. Detail and "
	  "cost both grow with the square of this number, so a wide landscape does "
	  "not need a high one unless it is seen from close up.",
	  "", "scenes#terrain" },
	{ "New Landscape/Height Scale", "",
	  "How tall the generated hills are, in metres from the lowest point to the "
	  "highest. It scales the noise, so it does nothing at all while the seed is "
	  "0 and the ground is flat.",
	  "", "scenes#terrain" },
	{ "New Landscape/Seed", "",
	  "Which random landscape is generated. 0 makes flat ground; any other "
	  "number is a different set of hills, reproduced exactly from the same "
	  "number. The shape is baked into editable heights the moment the landscape "
	  "is created, so the seed is a starting point and not a live setting.",
	  "", "scenes#terrain" },
	{ "New Landscape/Octaves", "",
	  "How many layers of noise are stacked into the shape, from 1 to 8. Each "
	  "further layer adds finer detail on top of the big landforms, and costs a "
	  "little more to generate.",
	  "", "scenes#terrain" },
	{ "New Landscape/Frequency", "",
	  "How many hills the noise packs across the landscape. The noise runs from "
	  "0 to 1 over the whole terrain, so raising this makes the same ground "
	  "bumpier rather than bigger.",
	  "", "scenes#terrain" },
	{ "New Landscape/Lacunarity", "",
	  "How much finer each noise layer is than the one below it. 2, the usual "
	  "value, means every layer has twice the detail of the last.",
	  "", "scenes#terrain" },
	{ "New Landscape/Gain", "",
	  "How much each finer noise layer contributes compared with the one below, "
	  "between 0 and 1. Under 0.5 gives smooth rolling ground, above it rough "
	  "and noisy ground.",
	  "", "scenes#terrain" },
	{ "New Landscape/Create Landscape", "",
	  "Creates the landscape from the settings above and selects it: one Terrain "
	  "entity with a transform, the Terrain component and the engine's default "
	  "landscape material. With a seed other than 0 the generated surface is "
	  "baked into editable per-vertex heights straight away, so the sculpt "
	  "brushes start from those hills rather than from flat ground.",
	  "", "scenes#terrain" },

	// ── Landscape: the tools, once there is ground ───────────────────────────
	{ "Landscape/Material", "Landscape Material",
	  "The material the landscape is shaded with — drag one onto it from the "
	  "Content Browser. It is also what makes painting possible: the layers you "
	  "can paint are the ones named by the material's Landscape Layer Blend "
	  "node, and with no such node the Paint tool stays greyed out.",
	  "", "scenes#terrain" },
	{ "Landscape/Texture Group", "Texture Group",
	  "The terrain theme the landscape is shaded as: Mountains, Forest, "
	  "Grassland or Desert. Each is its own landscape material with its own textures and its "
	  "own names for the paint layers. Switching keeps everything you painted — "
	  "there is one weightmap per landscape and layer 1 to 4 mean the same role "
	  "(ground, soil, rock, snow) in every group, so only the look changes. Auto "
	  "(layer 0) picks the texture by slope and height; painting a layer on top "
	  "chooses one by hand. Layer 6 is Path and layer 7 is Water (river-bed pebbles) in "
	  "every group — painted by hand only, with no automatic placement of their own.",
	  "", "scenes#terrain" },
	{ "Landscape/Mix Texture Groups", "",
	  "Lets this landscape show all four texture groups at once. The group chosen above "
	  "stays what every spot starts as; the Paint tab's Group row then paints any other "
	  "group onto it, with that group's own layers underneath. It uses the paint channels "
	  "8 to 11 for the groups' shares, so a custom material that paints there loses that "
	  "paint when this is switched on (it is folded into layer 0). Switching it off drops "
	  "the groups' shares and the landscape is its one group again.",
	  "", "scenes#terrain" },
	{ "Landscape/Apply Group Meshes", "",
	  "Adds a foliage layer for every procedural mesh of the landscape's texture "
	  "group that it does not scatter yet: ferns, stumps, logs and mossy rocks in "
	  "the Forest, tall grass, flower tufts and a few stones in the Grassland, dune "
	  "grass, cacti and sandstone blocks in the Desert, grass "
	  "tufts, pebbles, boulders and snow drifts in the Mountains. Rock is placed "
	  "where the group's own material shows rock. It only adds - switching the "
	  "group never removes or changes a layer, and a layer you already have is left "
	  "alone.",
	  "", "scenes#terrain" },
	{ "Landscape/Apply Foliage", "",
	  "Materializes the foliage set named on the landscape's material (a Landscape "
	  "Foliage node in its graph) into this terrain's foliage layers: one layer per "
	  "entry, with the mesh, material, density and placement rules (slope, height, "
	  "paint channel) the set author gave it. It only adds and refreshes its own "
	  "layers - a layer you added by hand, or one from a different foliage set, is "
	  "never touched, and re-pressing it after editing the set brings its layers up "
	  "to date without losing their painted density masks or visibility. Disabled "
	  "while the set is still downloading from the EngineContent server.",
	  "", "scenes#terrain" },
	{ "Landscape/Reset to Engine Default", "",
	  "Puts the built-in landscape material back on the terrain. It is only "
	  "offered while a material of your own is assigned.",
	  "", "scenes#terrain" },
	{ "Landscape/Sculpt", "Sculpt",
	  "Shapes the ground itself: the six brushes below raise, lower, smooth, "
	  "flatten, ramp and roughen the heights under the cursor, and Mountain "
	  "grows a whole formation inside an area you drag out.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Paint", "Paint",
	  "Paints the material's layers onto the ground instead of reshaping it. It "
	  "needs a material whose graph has a Landscape Layer Blend node, because "
	  "that node's list IS the set of layers there are to paint — without one "
	  "this stays greyed out.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Setup", "Landscape Setup",
	  "The things done once rather than per stroke: the landscape's material, "
	  "importing a heightmap, the weightmap and foliage-mask resolutions, and the "
	  "reset buttons. The brush is off while this tab is open.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Fill With Layer", "",
	  "Puts the selected layer on every texel of the landscape, replacing whatever "
	  "was painted. A starting point for a landscape built by hand: fill with the "
	  "base layer, then paint the rest over it. One undo step.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Active Group", "Group",
	  "Which texture group this stroke paints, beside the layer below: the terrain's "
	  "own group or any other, all on the same landscape. Picking a group other than the "
	  "terrain's own switches Mix Texture Groups on (Setup tab); the layer list below "
	  "then shows that group's own layers. Ctrl+drag always hands the spot back to the "
	  "terrain's own group, whichever is picked.",
	  "", "scenes#terrain" },
	{ "Landscape/Layer", "Paint Layer",
	  "Which of the material's layers the brush paints. The names come from the "
	  "material's Landscape Layer Blend node, in weightmap-channel order — up to "
	  "twelve, four per weightmap page.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Radius", "Brush Radius",
	  "The inner, full-strength part of the brush, in metres — the tight circle "
	  "drawn on the ground. The same value is used for sculpting, painting, "
	  "foliage and water, so changing it in one tab changes it in the others. "
	  "In the viewport, [ and ] make it smaller and larger.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Falloff", "Brush Falloff",
	  "How far past the radius the brush keeps working, in metres — the faint "
	  "outer circle. Strength falls off linearly from full at the radius to "
	  "nothing at the outer edge, so 0 gives a hard-edged brush and a large "
	  "value a very soft one. Shared with painting and the water brush, where "
	  "it is the width of the shore the water thins out over. In the viewport, "
	  "Shift+[ and Shift+] change it. The curve above the sliders draws the "
	  "profile.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Strength", "Brush Strength",
	  "How hard the brush works while the left button is held, from 0 to 1. For "
	  "Raise and Lower the scale is squared, so the gentle end gets most of the "
	  "slider; at 1 the ground moves about 50 m a second under the full-strength "
	  "part of the brush. Smooth, Flatten and Ramp use it as a rate of blending "
	  "towards their target instead. The water brush uses it as how fast a spot "
	  "fills with water (or dries) while the button is held. Hold Ctrl while "
	  "dragging to turn the brush around: Raise lowers, Lower raises.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Paint Strength", "Paint Strength",
	  "How much of the selected layer a texel takes while you paint, from 0 to 1. "
	  "At 1 the first touch gives the layer 100 % at once, whatever was there "
	  "before; lower values build it up the longer the left button is held "
	  "(0.1 takes about half a second to cover a spot). Applies to layer painting "
	  "only — sculpting, foliage and water keep the Brush Strength.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Weightmap", "Weightmap Resolution",
	  "How many texels per side the layer weightmap has, from 32 to 2048 (drag, or "
	  "double-click and type a number), "
	  "stretched over the whole landscape — a large terrain needs more of them "
	  "before a painted edge stops looking blocky. It is locked as soon as "
	  "anything has been painted, because changing it would throw the existing "
	  "paint away; Clear Paint unlocks it again.",
	  "", "scenes#terrain" },
	{ "Landscape/Raise", "Raise",
	  "Pulls the ground up under the brush while you drag, at the brush's "
	  "strength per second.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Lower", "Lower",
	  "Pushes the ground down, the same way round.", "", "editor#landscape-mode" },
	{ "Landscape/Smooth", "Smooth",
	  "Averages each height with its neighbours, which takes the sharpness out "
	  "of whatever the other brushes left behind.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Flatten", "Flatten",
	  "Levels the ground towards one height: the height under the cursor when "
	  "the drag BEGAN. That is what makes it a plateau tool rather than a "
	  "smoother — where you start the drag decides the level.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Ramp", "Ramp",
	  "Blends between two heights along the drag: the ground at the start of the "
	  "stroke and the ground at the end. A road up a hillside is one drag.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Roughen", "Roughen",
	  "Adds fixed noise bumps under the brush, for ground that came out too "
	  "clean to read as earth.",
	  "", "editor#landscape-mode" },
	// ── Landscape: the Mountain area tool ────────────────────────────────────
	{ "Landscape/Mountain", "Mountain",
	  "Grows a mountain inside an area instead of under a brush. Drag across "
	  "the ground to mark the area — its outline follows the pointer — and the "
	  "whole formation appears when you let go, as one undo step. It is added "
	  "on top of the ground that is already there, so whatever you sculpted "
	  "stays underneath, and outside the area nothing moves.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Rectangle", "Rectangle Area",
	  "Drag from one corner to the opposite one. The mountain fills the "
	  "ellipse that fits inside the rectangle, so a long thin drag makes a "
	  "ridge and a square one a round peak.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Circle", "Circle Area",
	  "Press at the centre and drag out to the rim: the distance you drag is "
	  "the radius of the round area the mountain fills.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Max Height##mountain", "Mountain Height",
	  "How much the highest point of the mountain rises above the ground it "
	  "stands on, in metres. The shape is scaled so its peak lands exactly "
	  "here. A negative value digs a basin of the same shape instead.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Falloff##mountain", "Mountain Falloff",
	  "How wide the slope is where the mountain blends back into the ground, "
	  "in metres, measured inwards from the rim of the area. A small value "
	  "gives a massif with steep flanks, a value as wide as the area gives one "
	  "long slope up to a summit in the middle. 0 is a hard edge. The inner "
	  "faint line in the viewport shows where the full height begins.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Roughness##mountain", "Mountain Roughness",
	  "How much of the height is noisy relief rather than a smooth profile, "
	  "from 0 to 1. At 0 you get a clean dome; towards 1 the noise carves "
	  "peaks, saddles and gullies into it.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Octaves##mountain", "Mountain Octaves",
	  "How many layers of noise make up the relief, from 1 to 12. Each "
	  "further layer adds finer detail at half the height of the one before, "
	  "the same noise the landscape itself is generated from.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Frequency##mountain", "Mountain Frequency",
	  "How many noise features fit across the area. It is counted per area, "
	  "not per metre, so the same settings give the same-looking mountain "
	  "whether you drag out 50 m or 2 km.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Seed##mountain", "Mountain Seed",
	  "Which variation of the noise the mountain uses. The same seed, area "
	  "and settings give exactly the same mountain again.",
	  "", "editor#landscape-mode" },
	{ "Landscape/New Seed##mountain", "New Seed",
	  "Picks a different random seed, so the next mountain you drag out has a "
	  "fresh shape with the same settings. Mountains already made stay as "
	  "they are.",
	  "", "editor#landscape-mode" },
	{ "Preferences/Content Browser/Far Landscape Bake", "",
	  "When the editor bakes a landscape's far tiles, and the distant proxies of "
	  "the streaming cells (Streaming tab). Off: only the export does. "
	  "Manual: with Bake Far Image in Tile Landscape and Bake Cell Proxies in the "
	  "Streaming tab. Automatic: by itself, a "
	  "few seconds after a landscape was last changed, and for the cell proxies "
	  "every few seconds a cell's file changed; the editor pauses for the "
	  "length of a far landscape bake.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Ridges##mountain", "Mountain Ridges",
	  "How much of the relief is ridged: sharp crests with V-shaped valleys "
	  "between them, the ridgelines wandering instead of running straight. At 0 "
	  "the relief is the round noise of the landscape itself. Needs Roughness "
	  "above 0 to show.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Erosion##mountain", "Mountain Erosion",
	  "Lets flanks that are steeper than a scree slope (about 40 degrees) shed "
	  "material downhill, so spikes and cliffs of the noise become the debris "
	  "fans a real mountain has. Higher values run more passes. The peak still "
	  "reaches Max Height and the rim stays where it is.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Terraces##mountain", "Mountain Terraces",
	  "Cuts the height into this many level steps from the ground up to the "
	  "peak, like rice terraces or the benches of a quarry. 0 turns it off.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Terrace Sharpness##mountain", "Terrace Sharpness",
	  "How much of each step is a level bench. At 0 the slope stays as it was, "
	  "at 1 the mountain is a staircase with steep risers.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Paths##mountain", "Mountain Paths",
	  "How many trails lead from the rim of the area up to the summit, spread "
	  "evenly round the mountain. Each is cut into the ground as a level bench "
	  "and turns back on itself where the flank is steeper than Path Max Grade. "
	  "0 makes none.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Path Width##mountain", "Path Width",
	  "How wide the level bench of a path is, in metres. It blends into the "
	  "slope over another half width on either side.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Path Max Grade##mountain", "Path Max Grade",
	  "The steepest a path should climb, as rise over run: 0.3 is 30 cm up per "
	  "metre walked. On a steeper flank the path traverses and turns back "
	  "instead of going straight up. A low value gives long winding trails.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Create Path Splines##mountain", "Create Path Splines",
	  "On: every path also becomes a Spline entity named Mountain Path that "
	  "follows the trail, so a fence, a road or a script can use the line. "
	  "They are created in the same undo step as the mountain.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Clear Paint", "",
	  "Throws away every painted layer weight, putting the whole landscape back "
	  "on the first layer. It is one undo step, but it removes the entire "
	  "weightmap rather than the last stroke — and it is what unlocks the "
	  "weightmap resolution again. Any Mix Groups are dropped with it, since "
	  "their shares lived in the same weightmap.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Reset Sculpting", "",
	  "Discards every sculpted height, so the landscape falls back to the shape "
	  "its Seed and noise settings generate — flat ground if the seed is 0. It "
	  "is one undo step, but it drops the whole sculpt, not the last stroke. "
	  "Painted layers are left alone.",
	  "", "editor#landscape-mode" },

	// ── Landscape: heightmap import ──────────────────────────────────────────
	// Drawn under this scope from both the Landscape panel and the Terrain
	// section in Details (TerrainTools::drawHeightmapBlock pushes it).
	{ "Landscape/Heightmap", "Heightmap",
	  "A greyscale texture from the project to shape the landscape from: black "
	  "is the ground at 0 m, white is Height Scale up, and everything between "
	  "is a slope. The picture is laid over the whole landscape, top edge at "
	  "-Z, and resampled onto its vertex grid when you press Apply. Project "
	  "textures are 8-bit, so there are 256 height steps; for finer relief "
	  "import a 16-bit file instead.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Apply Heightmap", "",
	  "Reads the assigned heightmap texture into the landscape's heights. It "
	  "replaces the whole sculpt — every stroke made so far — but leaves the "
	  "painted layers and the foliage mask alone. One undo step.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Import Heightmap File...", "",
	  "Shapes the landscape from an image file on disk, without adding it to "
	  "the project. PNG and PGM are read at 8 or 16 bits, .r16/.raw as square "
	  "16-bit heightmaps the way World Machine and Unreal exchange them, and "
	  "JPEG, BMP, TGA at 8 bits. Same rules as Apply: black is 0 m, white is "
	  "Height Scale, the sculpt is replaced, paint and foliage stay.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Enabled", "",
	  "Switches the whole tile landscape off without losing its settings. Turning it off releases the pack file and every tile in memory.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Pack File", "",
	  "The pack the landscape streams from (a .hlp file). Changing it opens the new pack at once; a path that cannot be opened is reported in the log and the landscape stays empty. Use an absolute path: the game opens it as written.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Browse...", "",
	  "Picks an existing pack file for this landscape.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Load Radius", "",
	  "How far around the camera the tiles are kept in memory, in metres. The tiles beyond are drawn from the coarse world that is always loaded. A larger radius needs more memory; the budget below cuts it down if it does not fit.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Memory Budget", "",
	  "The most the decoded tiles may take, in megabytes. The load radius shrinks to fit rather than the budget being passed. The Streaming tab of the Profiler shows how much is used.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Height Min", "",
	  "The height in metres of a stored value of 0. A pack made here writes the right number in; change it only for a pack that came from elsewhere.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Height Range", "",
	  "The height in metres from a stored value of 0 to the highest (65535). The pack's own header wins when it has one, this is the fallback for older packs.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Texture Group", "",
	  "The ground textures the landscape is drawn with: Mountains, Forest, Grassland or Desert, tiled in world coordinates, or flat layer colours. A group whose textures are not on this machine yet is drawn flat until they arrive.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Texture Metres", "",
	  "How many metres one repeat of the ground texture covers.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Output File", "",
	  "Where Generate, Migrate and Import write the pack. An existing file is replaced only when the build succeeds; a cancelled or failed build leaves it alone. When the build ends, the landscape points at this file.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Choose Output...", "",
	  "Picks the file the next build writes.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Tile Size", "",
	  "The edge of one tile in the packs made below. 512 m is right for large worlds. Smaller tiles suit small worlds: a 300 m island is one mostly empty 512 m tile, or nine 128 m tiles. A pack keeps the tile size it was made with.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Vertex Spacing", "",
	  "The distance between two height samples in the packs made below. 1 m has four times the vertices of 2 m, and 0.5 m sixteen times; a tile takes about 2 and 7 times the memory (the paint stays at 4 m) and about 2 and 5 times the disk. The two lines below show what a tile costs and how much of the memory budget the load radius takes. Paint, water and foliage stay at 4 m. A pack keeps the spacing it was made with.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Tiles X", "",
	  "How many tiles the generated world has from west to east. The line below the button shows the size in kilometres for the chosen Tile Size.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Tiles Z", "",
	  "How many tiles the generated world has from north to south.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Seed", "",
	  "The same seed and size always give the same world.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Octaves", "",
	  "How many layers of noise the relief is made of. More octaves add finer detail and cost time to generate.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Generated Height Range", "",
	  "The height in metres between the lowest and the highest ground of the generated world.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/100 km World", "",
	  "Sets Tiles X and Z so the world is a little over 100 km on a side (196 tiles of 512 m). Generating it took 9 minutes and 3.6 GB of disk at 2 m between vertices on a fast Mac, and 23 minutes and 5.8 GB at 1 m (the disk depends on how rough the ground is).",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Generate Procedural World", "",
	  "Builds a pack from the engine's noise: mountains, valleys, and layer paint by height and slope. It runs in the background with a progress bar and can be cancelled. Good for tests and as a starting point.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Bake Far Image", "",
	  "Bakes the image the ground beyond the loaded tiles is drawn with, from the tiles as you edited them: the same bake the "
	  "export runs, only the regions whose tiles changed are painted again. It runs in the background, the editor goes on. The "
	  "result is kept in the project's Saved folder, where the next export finds it, and shows at once. Preferences decides "
	  "whether it runs by itself after an edit.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Migrate Terrain to Tiles", "",
	  "Cuts the scene's Terrain (its sculpted heights and painted layers) into tiles and writes them as a pack. The tiles keep the vertices the Terrain has (2 m, 1 m or 0.5 m) and are as small as the Terrain needs: a 300 m island is nine 128 m tiles. Tile Size and Vertex Spacing above do not apply here. The Terrain's south-west corner lands at the pack's origin. Its water is not carried over. The Terrain stays in the scene; hide or delete it once the tile landscape looks right.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Metres per Pixel", "",
	  "How far apart the height map's pixels are on the ground. A 4097 pixel picture at 2 m covers 8 km.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Import Height Min", "",
	  "The height in metres of a black pixel.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Import Height Range", "",
	  "The height in metres from a black to a white pixel. A 16-bit picture keeps its full precision.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Flip File Rows", "",
	  "For a tile set whose first row of files (y0) is the southern-most, as World Machine numbers them. The pictures themselves stay as they are.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Paint Layers from Shape", "",
	  "Paints the ground layers from the heights: flat ground, steep rock and high ground. Off puts layer 0 everywhere. The paint can be changed afterwards.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Import Height Map File...", "",
	  "Makes a pack from one height map picture: 16-bit PNG, PGM, or a square .r16/.raw as World Machine and Gaea export them. Pixels become height samples, Metres per Pixel apart.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Import Tiled Height Map Folder...", "",
	  "Makes a pack from a folder of tiles named name_x0_y0.png (or .r16, .raw, .pgm), as World Machine and Gaea write a tiled build. The files are read as they are needed, so the set can be far larger than memory. A missing file is a hole at height 0; files of different sizes are refused.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Cancel Build", "",
	  "Stops the build under way. The pack file that was being written is removed and the old one is left as it was.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Stream Tiles", "",
	  "On: only the tiles within Load Radius of the camera are in memory, and far ground is drawn from the coarse levels. Off: every tile of the world is loaded and kept, whatever the camera does; the far levels are there all the same, so the picture does not change. Off works for worlds of up to 1024 tiles (16 km a side at 512 m tiles), because each loaded tile is a layer of the GPU atlas; a larger world says so in the log and stays unloaded until streaming is on again.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Paint Group", "",
	  "On a landscape with mixed texture groups: the group whose layer the Paint brush paints. A stroke makes the ground under it that group's and paints the chosen layer of it, so Forest and Mossy Rock is one pick here and one in Paint Layer.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Foliage Layer", "",
	  "Which foliage the brush works on. A layer of the landscape's Foliage component has a mask of its own, so trees can be cleared where the grass stays. All Layers paints the one mask every layer shares.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Foliage Target Density", "",
	  "The density the Foliage brush pulls the painted mask toward: 0 thins the foliage out until none is left, 1 lets all of it stand, a value between leaves that share. Holding Ctrl always grows the foliage back fully.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Shape", "",
	  "How the drag marks the Mountain tool's area. Circle: press at the centre and drag out to the rim. Rectangle: press at one corner and drag to the opposite one; the mountain fills the ellipse inside it.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Seed", "",
	  "The number the Mountain tool's shape is made from. The same drag with the same seed and settings gives the same mountain. It counts up by one after every mountain, so the next one differs; type a seed back in to repeat one.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/New Mountain Seed", "",
	  "Picks a random seed for the next mountain.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Erase Water", "",
	  "On: the Water brush takes water away instead of painting it. Holding Ctrl turns the brush around for one stroke either way.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Level from Ground", "",
	  "On: a new lake's surface lies at the height of the ground where the stroke begins, plus the offset. Off: it lies at the height typed in Water Level. A stroke that begins on existing water always continues that water at its own level.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Level Offset", "",
	  "How far above the ground under the stroke's first point a new lake's surface lies, in metres.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Level", "",
	  "The height of a new lake's surface in metres, when the level is not taken from the ground.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Bed Slope", "",
	  "How steeply the dug bed sinks from the shore: metres down per metre away from the water's edge, until Water Depth is reached.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Bed Roughness", "",
	  "How uneven the dug bed is: the share of its depth that a fixed noise adds or takes. 0 is a smooth bed.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Close Water Bed on Erase", "",
	  "On: erasing water also gives back the ground the brush dug under it, so no dry pit is left.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Flow From Slope", "",
	  "When a stroke ends, the water it painted gets a current that runs downhill along the ground under it, faster the steeper that is. The current is stored in the body's Flow (Water Physics, below) and switches that body's Flow From Slope on.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Follows Slope", "",
	  "On: a stroke that starts on dry ground paints a stream, one sheet that lies on the ground and runs down the hill with it in a channel it digs itself, instead of flat water at one level. For a pond or a lake turn it off.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Paint Pebbles", "",
	  "Also paints the material's Water layer (river-bed pebbles) while you paint water: the whole reach of the brush at full strength and a bank half as wide again fading out past it, so the shore is stony and the bed under the water too. On a world with mixed texture groups the pebbles go to the group picked as Paint Group in the Paint tab. Erasing water takes the pebbles away again, and only them: other painted layers stay. Greyed out when the landscape's material has no layer called Water (the auto landscape materials have one). By hand, the layer is the Water row of the Paint tab. One undo step takes it back together with the water.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Tile Brush", "",
	  "What the Sculpt brush does. Hold the left button in the viewport to work; each press is one stroke and one step of Undo. Raise and Lower move the ground (Ctrl turns one into the other), Smooth evens it out, Flatten pulls it to the height where the stroke began, Roughen adds small bumps, Ramp draws a straight slope from where the stroke began to the cursor, Mountain grows one mountain in the area a drag marks, Stamp places a heightmap as an entity that can be moved afterwards. The pack itself is never changed: edits are kept in a file beside it (<pack>.edits), shown by every editor and game that opens the pack, and baked into the shipped pack by an export.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Dig Water Bed", "",
	  "On: the Water tool also lowers the ground under the water it paints, so the lake gets a bed instead of lying on the surface. The ground is edited like with the sculpt tools and is saved with the tile edits.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Water Depth", "",
	  "How deep the Water tool digs the bed below the lake's surface at most, in metres.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Stamp Height", "",
	  "How many metres a white pixel of the heightmap adds where the Stamp tool places it. Negative digs. The brush radius plus falloff is half the stamp's edge. Each click makes a Landscape Stamp entity: select it in the Scene mode to move, turn or scale the stamp later; an export bakes all stamps into the shipped landscape.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Height", "",
	  "How high the Mountain tool's peak rises above the ground, in metres. Negative digs a basin. Drag in the viewport to mark the mountain's foot (its outline is shown on the ground); it grows when the button is let go. The brush falloff is how softly it meets the ground.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Ridges", "",
	  "How much of the mountain's relief is ridged: sharp crests with V-shaped valleys between them. At 0 it is the round noise of a plain hill.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Erosion", "",
	  "Lets flanks steeper than a scree slope shed material downhill, so spikes of the noise become debris fans. Higher values run more passes.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Terraces", "",
	  "Cuts the mountain's height into this many level steps from the ground up to the peak. 0 turns it off.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Paths", "",
	  "How many trails lead from the foot of the mountain up to its summit, spread evenly round it. Each is cut into the ground as a level bench and turns back on itself where the flank is too steep. 0 makes none.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Path Width", "",
	  "How wide the level bench of a mountain path is, in metres.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mountain Path Splines", "",
	  "On: every path the Mountain tool cuts also becomes a Spline entity named Mountain Path that follows the trail. One Undo takes the mountain and its splines back together.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Brush Radius", "",
	  "The radius of full strength, in metres. Radius plus falloff can be about 950 m at most: the brush works on a block of up to 4 x 4 tiles around the cursor, and the ring turns red where no block holds it.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Brush Falloff", "",
	  "The width outside the radius over which the brush fades to nothing, in metres.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Brush Strength", "",
	  "How fast the brush works: metres a second times twenty for Raise and Lower, the share a second for Smooth and Paint Layer. A change smaller than half a height step (shown below the buttons) is lost, because a tile stores heights in 16 bit.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Paint Layer", "",
	  "The ground layer the Paint brush paints, by the name the landscape's material gives it (Auto is the automatic ground of a texture group; the next four are the group's own surfaces). A material without a Landscape Layer Blend node shows the twelve layers as numbers.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Mix Texture Groups", "",
	  "On: the Paint tab can paint any of the four texture groups on this landscape; the group it has now stays what every unpainted spot is. The groups' shares are stored in every tile, so switching it is a job over the whole pack with a progress line (Undo does not take it back). Off again drops the shares and the landscape looks like its one group.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Fill World With Layer", "",
	  "Covers the whole world with the picked layer: every tile of the pack is written again, with the edits so far in it. This is a job with a progress line, not a brush stroke, and Undo does not take it back. On a world with mixed texture groups the groups' shares stay.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Erase Foliage Everywhere", "",
	  "Sets the picked foliage layer's mask to zero over the whole world (All Layers: the mask every layer shares), so nothing grows until it is painted back in. A job over every tile of the pack; Undo does not take it back.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Reset Foliage Mask", "",
	  "Throws the picked foliage layer's painted mask away over the whole world, so the layer grows everywhere its rules allow again. A job over every tile of the pack; Undo does not take it back.",
	  "", "editor#landscape-mode" },
	{ "Tile Landscape/Save Tile Edits", "",
	  "Writes the edited tiles to the file beside the pack. Saving the scene does the same.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Flip Z", "",
	  "Mirrors the picture top-to-bottom before laying it over the ground. "
	  "Normally the top row of the image is the landscape's -Z edge, which "
	  "matches the terrain's own texture direction; some tools export their "
	  "heightmaps the other way up, and this is the fix.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Use Image Resolution", "",
	  "Sets the landscape's vertex resolution to the picture's own size "
	  "(rounded to the 2^n+1 the chunks use, at most 513) instead of "
	  "resampling the picture onto the current grid. Right for a map made for "
	  "this landscape; off by default so an import never multiplies the vertex "
	  "count without asking.",
	  "", "editor#landscape-mode" },

	// ── Landscape: the foliage brush ─────────────────────────────────────────
	{ "Landscape/Foliage", "Foliage",
	  "Paints where a foliage layer grows and where it must not. The brush "
	  "writes the selected layer's density mask over the ground: Grow lets the "
	  "layer come up under the cursor, Erase clears it — a yard, a road, a "
	  "lake. The instances follow the stroke while you drag.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Add Foliage Layer", "",
	  "Puts a Foliage component on the landscape, the same one Details' Add "
	  "Component would, or — when it has one — another layer for another kind "
	  "of plant, selected straight away. Give it a mesh next, or the brush "
	  "paints a mask nobody can see.",
	  "", "scenes#foliage" },
	{ "Landscape/Foliage Layer", "Foliage Layer",
	  "One kind of plant on this landscape — grass, a bush, a tree — each with "
	  "its own mesh, density and mask. Click one to paint it; the brush, Density "
	  "and the mask resets below act on the selected layer only. The number is "
	  "how many instances it scattered; a dimmed name is a hidden layer.",
	  "", "scenes#foliage" },
	{ "Landscape/Density", "Foliage Density",
	  "Instances per square metre for the layer, the same number as Density on "
	  "the Foliage component in Details. The mask thins it per spot; this is "
	  "the ceiling.",
	  "", "scenes#foliage" },
	{ "Landscape/Grow", "Grow",
	  "Raises the mask under the brush toward the target density, so the layer "
	  "scatters there. Painting over an erased spot brings the foliage back; the "
	  "instances that return are the ones the uniform layer would have put "
	  "there, so nothing shuffles.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Erase", "Erase",
	  "Pulls the mask under the brush to nothing, and nothing is scattered "
	  "there at all — not thinned, empty. This is how an exclusion area is "
	  "made: a path, a building's footprint, a clearing. The cursor turns red.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Target Density", "Target Density",
	  "How thick the layer grows where Grow paints, as a share of the layer's "
	  "Density: 100 % is the full scatter, 30 % a sparse one. Painting at less "
	  "than full is what makes a meadow thin out toward its edge.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Mask", "Mask Resolution",
	  "How many texels per side the selected layer's density mask has, from 32 to 2048, "
	  "stretched over the whole landscape — the finer it is, the sharper an "
	  "erased edge can be. Locked as soon as anything is painted, because "
	  "changing it would throw the mask away; Reset Mask unlocks it again.",
	  "", "scenes#foliage" },
	{ "Landscape/Erase Everywhere", "",
	  "Clears the selected foliage layer's whole mask, so it scatters nothing anywhere until you "
	  "Grow it back in. The way to start from bare ground and paint the meadows "
	  "in, rather than erase the paths out. One undo step.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Reset Mask", "",
	  "Throws the selected foliage layer's painted mask away entirely: it goes back to an even "
	  "scatter over the whole landscape, as if nothing had been painted, and "
	  "the mask resolution unlocks. One undo step, the whole mask.",
	  "", "editor#landscape-mode" },

	// ── Landscape: the water brush ───────────────────────────────────────────
	{ "Landscape/Water", "Water",
	  "Paints water onto the landscape the way the other brushes paint ground: "
	  "drag in the viewport and a pond appears under the cursor, hold Ctrl to "
	  "wipe it off again. It writes into the landscape's water — the same data "
	  "a lake drawn from a spline lives in — so a stroke that starts on a lake "
	  "widens that lake, and the eraser can notch it. The surface only exists "
	  "where the ground is below the water, so it never climbs a bank. A "
	  "stroke is one undo step.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Paint Water", "Paint Water",
	  "Water goes where you drag. A stroke that starts on dry ground makes a "
	  "new body of water at the level set below; one that starts on water goes "
	  "on with that water, at its level. Holding the button over a spot fills "
	  "it up (Strength sets how fast), so a quick pass leaves a thin trail "
	  "and a slow one a solid pond. The cursor is blue; the faint dashed ring "
	  "marks the height the surface will stand at.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Erase Water", "Erase Water",
	  "Takes water away under the brush, from every body of water it touches. "
	  "A pond painted with the brush is gone once it has no water left; a lake "
	  "drawn from a spline stays and can be drawn back in. The cursor turns "
	  "red. Holding Ctrl while you drag does the same without switching.",
	  "", "editor#landscape-mode" },
	{ "Landscape/From Ground##water", "Level From Ground",
	  "Takes the surface height from the ground under the first point of each "
	  "stroke, plus Above Ground — click in a hollow and the water stands "
	  "just above its bottom. Switch it off to type the level yourself, for a "
	  "second pond that has to match the first. Dragging uphill afterwards "
	  "does not tilt the water: the level is fixed when the stroke begins.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Above Ground##water", "Water Above Ground",
	  "How far above the ground at the first point the surface stands, in "
	  "metres. Water level with the ground has no depth at all, so a click on "
	  "flat ground paints nothing visible at 0; the default puts the first "
	  "point a little under water. A negative value starts the surface below "
	  "the ground: the pond then fills only the lower land around it.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Level##water", "Water Level",
	  "The height of the surface for new water, in metres on the landscape's "
	  "own height scale (a landscape standing at Y = 100 with level 2 has its "
	  "water at 102). Strokes that start on existing water ignore it and keep "
	  "that water's level.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Dig Bed##water", "Dig Bed",
	  "Also digs while you paint, and it is what makes the water look like water: "
	  "the surface material shades by how deep the water is, so a pond on flat "
	  "ground without a bed is nothing but shallow shore (clear, foamy, no body "
	  "colour). The bed is dug from the shore, not from the brush: under the "
	  "water the ground sinks by Slope metres for every metre from the shoreline "
	  "until it is Max Depth below the surface, and stays there. Painting on or "
	  "pushing the shore out digs the newly inner ground the same way, as far in "
	  "as it takes to reach Max Depth. "
	  "It digs only where the water is, so the pit never reaches past it; ground "
	  "above the water level under the water is cut down to it at once. "
	  "Where that leaves ground standing above the water (painting uphill), "
	  "it is shaved into a dry bank that slopes down to the waterline, "
	  "reaching up to the brush's radius plus falloff past the shore. "
	  "It only ever lowers — a hole already deeper stays — and holding still "
	  "does not dig on forever. "
	  "With Follow Slope, a stream always digs a channel, with or without Dig "
	  "Bed: the ground under it goes down a little deeper than the water, with "
	  "steep banks, so the water does not stand over the slope. Dig Bed makes "
	  "that channel deeper (Max Depth) and the banks gentler (Slope). No bank is "
	  "shaved there. "
	  "The eraser never digs. One undo step takes the water and the pit back "
	  "together.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Flow From Slope##water", "Flow From Slope",
	  "When a stroke ends, the water it painted gets a current that runs downhill "
	  "along the ground under it, faster the steeper that is (still on level ground "
	  "and in a bowl, up to 3 m/s on a steep slope). The current is stored in the "
	  "body's Flow (Water Physics) and switches that body's Flow From Slope on. "
	  "Off: a stroke never switches it on, so the Flow you set stays. A body "
	  "that already follows the ground keeps doing so until you turn that off in "
	  "its Water Physics.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Follow Slope##water", "Follow Slope",
	  "Water stays flat, so a stroke dragged down a hillside would only grow an ever "
	  "deeper wedge hanging in the air over the slope. With this on, a stroke that "
	  "starts on dry ground paints a stream: one smooth sheet that lies on the ground, "
	  "Above Ground deep, runs down the hill with it and thins out at its edges, in a "
	  "channel it digs for itself so the water does not stand over the slope. Its "
	  "current at every point is the way the ground falls there, faster the steeper it "
	  "is, and you see it in the ripples and the streaks along the water. On level "
	  "ground the same water stands still, so a stroke that runs on over the foot of "
	  "the hill is one body without a seam. A stroke that starts on water that is "
	  "already there leaves that water as it is, and a stream that runs into a lake "
	  "joins it. For a pond or a lake with a level of its own, turn this off. With Dig "
	  "Bed on, the channel can be deeper (see Dig Bed). One undo step still takes the "
	  "whole stroke back.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Close Bed on Erase##water", "Close Bed on Erase",
	  "When the eraser dries ground the brush dug (Dig Bed), that ground is raised "
	  "again, back toward the height it had before the digging, at the brush's "
	  "strength and profile. Only the brush's own digging is returned, and only "
	  "where the water is gone: under water that is left, the bed stays. Ground you "
	  "sculpted yourself afterwards keeps your changes. Off: erasing takes the water "
	  "and leaves the hole. One undo step takes it back.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Max Depth##water", "Bed Max Depth",
	  "The deepest the bed gets below the water level, in metres. It is reached at "
	  "Max Depth / Slope metres from the shore (shown under the sliders) and held "
	  "from there to the middle. Only used with Dig Bed.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Slope##water", "Bed Slope",
	  "How steeply the bed falls from the shore towards the middle: metres of depth "
	  "per metre walked in. 0.25 drops a metre over four. A low slope gives a long "
	  "gentle beach before the water is at full depth, a high one a steep drop-off "
	  "close to the bank. Only used with Dig Bed.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Bed Roughness##water", "Bed Roughness",
	  "A little unevenness on the floor of the water, from 0 (smooth) to 1. It is a "
	  "share of the depth at each point that a fixed pattern adds or takes away, so "
	  "the shoreline itself stays clean and the same stroke always digs the same "
	  "floor. Only used with Dig Bed.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Resolution##water", "Water Grid Resolution",
	  "How many cells per side the landscape's water is stored in, from 32 to "
	  "2048, stretched over the whole landscape. The cell size is shown under "
	  "it: a shore can only be as fine as that, so a large landscape wants more "
	  "cells for small ponds. Drag it, or double-click and type: it "
	  "is applied when you let go, not on every step, keeping the shape of what is "
	  "painted; one undo step.",
	  "", "editor#landscape-mode" },
	{ "Landscape/To Lake", "",
	  "Turns this painted pond into a lake: reads the outline of its water, "
	  "draws a closed spline through it (a handful of points, in the Outliner "
	  "under the landscape) and gives the pond to that spline, with the Spline "
	  "tool switched on so you can move the points. The surface keeps its "
	  "level. The ragged painted edge becomes the smooth curve of the spline, "
	  "an island inside the pond is filled (erase it again with the brush; the "
	  "erase stays when the points move), and a piece of the pond that is "
	  "separate from the main one stays as painted water. One undo step.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Select Spline", "",
	  "Selects the spline this lake was drawn from and switches to the Spline "
	  "tool, where its points and the Lake controls are.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Detach", "",
	  "This lake's spline has been deleted, so the water has nothing to follow. "
	  "Detach makes it a painted pond: the water stays exactly as it is, and "
	  "it can be turned into a lake again with To Lake. One undo step.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Clear All Water", "",
	  "Removes every body of water from the landscape — painted ponds and "
	  "spline lakes alike. The ground is not touched, and the grid resolution "
	  "stays. One undo step. On a tile world it is a job over every tile of "
	  "the pack (the water's cells are in the tiles) and Undo does not take it back.",
	  "", "editor#landscape-mode" },
	{ "Landscape/Physics##wphys", "Water Physics",
	  "What this body of water does to a body in it: it lifts the light ones, "
	  "slows the moving ones, carries them along with its current and rings where "
	  "something falls in. The settings are saved with the landscape and every "
	  "change is one undo step. The surface a body floats on is this water's "
	  "level plus the waves of the engine water material, so the waves are not "
	  "set here; Density, the drags and Flow are.",
	  "", "systems#water-physics" },
	{ "Landscape/Enabled##wphys", "Water Physics On",
	  "Off makes this water do nothing to the bodies in it: no lift, no damping, "
	  "no current, so a body falls through to the bed. It is still a lake to look "
	  "at. Bodies can opt out on their own with Affected By Water on the Rigid "
	  "Body.",
	  "", "systems#water-physics" },
	{ "Landscape/Density##wphys", "Water Density",
	  "The density of this water in kilograms per cubic metre: 1000 is fresh "
	  "water, 1025 sea water, more for brine or mud. A body whose own Density is "
	  "lower floats, a higher one sinks, and the share of a floating body that "
	  "is under water is its density over this one, so heavier water carries "
	  "more. From 1 to 20000.",
	  "", "systems#water-physics" },
	{ "Landscape/Linear Drag##wphys", "Water Linear Drag",
	  "How strongly this water slows a body moving through it, growing with the "
	  "square of the speed against the current and with the share of the body "
	  "under water. 0.5 is a good start. Above about 3 a light body no longer "
	  "settles (its speed collapses and creeps back), so 3 is the top of the "
	  "useful range; the field accepts up to 10.",
	  "", "systems#water-physics" },
	{ "Landscape/Angular Drag##wphys", "Water Angular Drag",
	  "How strongly this water stops a body from spinning, in proportion to the "
	  "share of it under water. The default 0.05 settles a crate that rocks on "
	  "the waves; 0 lets it roll on.",
	  "", "systems#water-physics" },
	{ "Landscape/Flow##wphys", "Water Flow",
	  "The current of this water in metres per second, along the landscape's own "
	  "X and Z axes (the world's, unless the landscape is turned about Y). A body "
	  "in the water is pulled toward it through the drag, so a river carries what "
	  "floats on it; there is no force beyond that, and the waves of the water "
	  "material do not follow it. Rings travel with it. 0 is still water.",
	  "", "systems#water-physics" },
	{ "Landscape/Flow From Slope##wphysauto", "Water Flow From Slope",
	  "On: when the water brush finishes a stroke on this body, it works out the "
	  "current from the ground under the water: downhill, as fast as the slope is "
	  "steep (still below about 2 degrees, 3 m/s from about 35 degrees), and writes it "
	  "into Flow. A pond in a bowl stays still. Off (the default): Flow is yours and "
	  "painting never changes it. Sculpting afterwards does not recompute it.",
	  "", "systems#water-physics" },
	{ "Landscape/Splash##wphys", "Water Splash",
	  "How strong the rings are that a body makes in this water when it falls in, "
	  "comes out or cuts across the surface. 1 is the default; 0 makes none (the "
	  "body itself is unaffected); up to 4 for something thick. The rings are "
	  "the water material's picture and move no body.",
	  "", "systems#water-physics" },

	// ── What the water looks like from below (Thema 185) ─────────────────────
	{ "Landscape/Underwater Fog##wfog", "Underwater Fog",
	  "How the view looks while the camera is under this water: a tint that deepens "
	  "with the camera's own depth, and a fog that thickens with the distance the "
	  "view ray travels through the water. Separate from the water material's own "
	  "colours, which shade the surface when you look down into it.",
	  "", "systems#water-physics" },
	{ "Landscape/Shallow Color##wfog", "Underwater Shallow Color",
	  "The tint just under the surface.",
	  "", "systems#water-physics" },
	{ "Landscape/Deep Color##wfog", "Underwater Deep Color",
	  "The tint the view ramps toward the deeper the camera dives.",
	  "", "systems#water-physics" },
	{ "Landscape/Density##wfog", "Underwater Density",
	  "How fast the water swallows the view, per metre (Beer-Lambert). Higher is "
	  "murkier: things vanish into the tint sooner. 0 is perfectly clear.",
	  "", "systems#water-physics" },
	{ "Landscape/Depth Curve##wfog", "Underwater Depth Curve",
	  "Shapes how fast the tint goes from shallow to deep. Above 1 it lingers near "
	  "the shallow colour before darkening, below 1 it reaches the deep colour "
	  "sooner. Does not touch the fog.",
	  "", "systems#water-physics" },
	{ "Landscape/Tessellation##water", "Tessellation",
	  "Draws this landscape's water waves as real geometry instead of only a lit "
	  "normal, so the surface rises and falls with the swell. It follows the wind "
	  "like the shading does. Needs a graphics backend with GPU tessellation "
	  "(OpenGL, Vulkan, D3D11, D3D12); on Metal the surface stays flat. It costs GPU "
	  "time, so it is off by default. Saved with the scene; the water material's "
	  "Static Switch of the same name is what this turns on.",
	  "", "systems#water-physics" },
	{ "Landscape/Tessellated Waves##wtess", "Tessellated Waves",
	  "How this water body looks when the landscape's Tessellation switch is on: how "
	  "high the real waves stand and how far from the coast they grow in. They are "
	  "per body because a river wants a fraction of what an open sea does.",
	  "", "systems#water-physics" },
	{ "Landscape/Wave Height##wtess", "Wave Height",
	  "The height of the real waves as a multiple of the waves' own amplitude. 0 is a "
	  "flat surface, 0.6 the default, 1 the full swell; a river wants little, a sea "
	  "more. It follows the wind like the shading does, so a storm raises it further. "
	  "Saved with the body.",
	  "", "systems#water-physics" },
	{ "Landscape/Coast Fade##wtess", "Coast Fade",
	  "Metres of water over which the waves grow in from the coast: at the waterline "
	  "the surface is flat, and from this depth on the waves stand at full height. "
	  "A larger value keeps the shore calmer. Held to 0.1 to 3 m. Saved with the body.",
	  "", "systems#water-physics" },
	{ "Landscape/Refracted Light##wcau", "Refracted Light",
	  "The moving net of bright lines the waves throw onto whatever lies below the "
	  "surface while the camera is under water. It follows the same waves the "
	  "water material draws (Physics/WaterWaves.h) plus a fine chop, so it moves "
	  "with the swell you see from above, takes the sun's colour and is gone at "
	  "night. It is strongest in shallow water and fades out with depth; the light "
	  "the lines gain is taken from the patches between them. It eases in over the "
	  "first half metre of a dive, so crossing the waterline never pops. Intensity "
	  "0 turns it off and costs nothing.",
	  "", "systems#water-physics" },
	{ "Landscape/Intensity##wcau", "Refracted Light Intensity",
	  "How bright the net is, as a multiple of the sun's light on the spot, and how "
	  "much darker the patches between its lines get. 0 is off. Around 0.5 is a "
	  "clear net on a sunny day; up to 4 for a stylised look.",
	  "", "systems#water-physics" },
	{ "Landscape/Scale##wcau", "Refracted Light Scale",
	  "The size of the net's cells. At 1 they are around half a metre across; 2 "
	  "makes the net twice as fine, 0.5 twice as wide.",
	  "", "systems#water-physics" },
	{ "Landscape/Speed##wcau", "Refracted Light Speed",
	  "How fast the net moves relative to the surface's waves. 1 keeps step with "
	  "them, 0 freezes the net.",
	  "", "systems#water-physics" },
	{ "Landscape/Fade Depth##wcau", "Refracted Light Fade Depth",
	  "The depth below the surface where the net is gone. It is at full strength in "
	  "the shallows and eases out toward this depth, its lines growing wider and "
	  "dimmer on the way. Deeper floors get no net at all.",
	  "", "systems#water-physics" },

	// ── The Environment window ───────────────────────────────────────────────
	{ "Environment Window/Select", "Select the entity",
	  "Selects the Sky or Weather entity, which is what puts its settings into "
	  "the Details panel. This window only adds and removes them; everything "
	  "there is to tune lives on the entity itself.",
	  "", "editor#environment-window" },
	{ "Environment Window/Add Sky", "",
	  "Creates the scene's Sky and selects it: an entity carrying the "
	  "Environment component, with the built-in sun and moon lights attached "
	  "underneath it. Without a sky the background is flat and there is no "
	  "sunlight.",
	  "", "scenes#sky-weather-entities" },
	{ "Environment Window/Add Weather", "",
	  "Creates the scene's Weather entity and selects it; its preset, intensity "
	  "and automatic cycle are then edited in the Details panel. Weather works "
	  "by writing cloud coverage, fog and wind into the Sky, so with no Sky in "
	  "the scene there is nothing for it to change.",
	  "", "scenes#sky-weather-entities" },
	{ "Environment Window/Remove##sky", "Remove Sky",
	  "Deletes the Sky entity and everything under it, the built-in sun and moon "
	  "lights included, leaving the scene with a flat background and no "
	  "sunlight. It is one undo step.",
	  "", "scenes#sky-weather-entities" },
	{ "Environment Window/Remove##weather", "Remove Weather",
	  "Deletes the Weather entity, so nothing drives the sky's clouds and fog "
	  "any more. The Sky itself is left untouched. It is one undo step.",
	  "", "scenes#sky-weather-entities" },

	// ── The export dialog ────────────────────────────────────────────────────
	// Every option here changes what ships, and several of them are irreversible
	// once a build is in someone's hands. Four of these sentences used to live in
	// a hand-written tooltip behind a "(?)" mark beside the checkbox; they are
	// entries now, so the whole checkbox is the hover target and F1 works.
	{ "Export/Save Profile", "",
	  "Writes the fields below back into the profile chosen in the dropdown and "
	  "makes it the project's active one. The profile lives in the .heproj "
	  "manifest, so it is saved with the project. It overwrites the selected "
	  "profile in place — use Save As to keep the old settings under a different "
	  "name.",
	  "", "export#profiles" },
	{ "Export/Save As", "",
	  "Saves the fields below under the name typed in the box to its left. A name "
	  "that already exists overwrites that profile rather than adding a second "
	  "one; otherwise a new profile is appended. Either way the result becomes "
	  "the selected and active profile.",
	  "", "export#profiles" },
	{ "Export/(currently open scene)", "Currently Open Scene",
	  "Boots the packaged game into whichever scene the editor has open at the "
	  "moment you export, instead of a fixed one. The scene is read from its file "
	  "on disk and not from the live editor world, so unsaved edits are not in "
	  "the build — save the scene first.",
	  "", "export#overview" },
	{ "Export/(platform default)", "Platform Default",
	  "Ships no graphics-backend choice at all, so the packaged game picks its "
	  "own default for whatever machine it starts on. That is a different answer "
	  "from naming a backend: an absent key lets the runtime decide, a named one "
	  "the target does not have only falls back after trying.",
	  "", "export#shipped-files" },
	{ "Export/VSync", "",
	  "Whether the shipped game waits for the display's refresh before presenting "
	  "a frame. This rides to the player in config.json beside the executable "
	  "rather than inside the archive, so it stays editable after the export.",
	  "", "export#shipped-files" },
	{ "Export/Compress assets", "",
	  "Compresses every packed asset on the way into the archive — zstd where "
	  "this build has it, LZ4 otherwise. Off stores the bytes as they are: a much "
	  "larger file that needs no decompression at load.",
	  "", "export#hpak" },
	{ "Export/Encrypt assets", "",
	  "Encrypts the packed archive so the shipped assets cannot simply be "
	  "unpacked. The key travels inside the build, which makes this a barrier "
	  "against casual copying rather than against a determined attacker — "
	  "managing anything stronger is the project's own job.",
	  "", "export#encryption" },
	{ "Export/Enable mod support", "",
	  "The shipped game scans a Mods/ folder next to its executable and mounts "
	  "every .hpak it finds as an overlay on the base archive. An entry with the "
	  "same UUID replaces the original and a new UUID is added, the packed "
	  "startup scene included.",
	  "", "export#mods" },
	{ "Export/Development hotkeys", "",
	  "The exported game answers two keys meant for testing: F10 shows a card in "
	  "the top-right corner with frame times and the GPU time of each render "
	  "pass, and V toggles VSync. The Development profile has it on, Shipping off "
	  "- leave it off for the build players get. Works with any runtime, release "
	  "builds included. The log says what the game did with the key. It also picks "
	  "the engine SDK lib set every export compiles the game against: on the dev "
	  "set, off the release set, which has no development code at all; the line "
	  "under these settings says whether this editor has it.",
	  "", "export#mods" },
	{ "Export/Incremental packing", "",
	  "Reuses the stored bytes of unchanged assets from the previous export at "
	  "the same output directory instead of compressing them again, matched by a "
	  "hash kept in a sidecar file. It falls back to a full pack on its own "
	  "whenever that pak or sidecar is missing, does not match, or the packing "
	  "settings changed, so it cannot quietly ship a stale archive.",
	  "", "export#incremental" },
	{ "Export/Compile HorizonCode", "",
	  "Translates HorizonCode graphs — classes, widgets, level scripts and the "
	  "GameInstance — into C++ and ships them as a compiled library. It needs "
	  "cmake and a C++ toolchain on this machine and only runs for a Host target. "
	  "The library is built against the same engine SDK and profile the export "
	  "compiles the game from; it ships in the HorizonEngine folder beside the "
	  "engine library, and the game refuses a library of another profile. The "
	  "graphs ship as well either way, so by default anything that fails to "
	  "translate simply runs interpreted.",
	  "", "horizoncode#compiler" },
	{ "Export/Interpret on failure", "",
	  "A graph that cannot be translated ships interpreted. The build always "
	  "succeeds, and compiled and interpreted objects work together.",
	  "", "horizoncode#compiler" },
	{ "Export/Stop on failure", "",
	  "A graph that cannot be translated FAILS the export instead, naming every "
	  "offending graph and node. Use this when the packaged build has to be fully "
	  "native.",
	  "", "horizoncode#compiler" },
	{ "Export/macOS .app bundle", "",
	  "Emits a signed .app instead of a flat folder: the executable and libraries "
	  "in Contents/MacOS, the pak and config in Contents/Resources, a generated "
	  "Info.plist, and an ad-hoc codesign of the whole bundle. It appears only "
	  "when this editor runs on macOS and the target is macOS or Host, because "
	  "building it needs codesign.",
	  "", "export#platforms" },
	{ "Export/Metal", "Precompile for Metal",
	  "Cross-compiles every node-graph material into the pak as Metal shaders, so "
	  "the shipped game never cross-compiles at load. Tick only the backends the "
	  "target actually runs; with none ticked the game compiles shaders on first "
	  "use instead.",
	  "", "materials#pipeline" },
	{ "Export/OpenGL", "Precompile for OpenGL",
	  "The same for OpenGL. Every backend ticked adds its own copy of every "
	  "material to the archive.",
	  "", "materials#pipeline" },
	{ "Export/Vulkan", "Precompile for Vulkan",
	  "The same for Vulkan, on the targets that run it.",
	  "", "materials#pipeline" },
	{ "Export/D3D11", "Precompile for Direct3D 11",
	  "The same for Direct3D 11, which is the Windows fallback path.",
	  "", "materials#pipeline" },
	{ "Export/D3D12", "Precompile for Direct3D 12",
	  "The same for Direct3D 12, the newer of the two Windows backends.",
	  "", "materials#pipeline" },
	{ "Export/Texture compression", "Texture compression",
	  "Which block format the pak's textures are cooked to at export. Auto picks "
	  "it from the target's GPU family, the way every export always has: ASTC "
	  "for Metal, BC3 for OpenGL on macOS, BC7 on desktop. None ships the "
	  "textures as plain RGBA8 with their mip chain baked in — the exact pixels "
	  "and the largest pak; for a pixel-art game, or to see what compression "
	  "costs a particular texture. Saved in the export profile.",
	  "", "export#overview" },
	{ "Export/Auto (per target)", "Auto (per target)",
	  "The block format the target's GPUs sample: ASTC for Metal, BC3 for "
	  "OpenGL on macOS, BC7 on desktop. What every export chose before the "
	  "row existed.",
	  "", "export#overview" },
	{ "Export/None (RGBA8)", "None (RGBA8)",
	  "No block compression: RGBA8 with the mip chain baked in. The exact "
	  "pixels, at roughly four to eight times the size of a compressed texture.",
	  "", "export#overview" },
	{ "Export/Pack only referenced assets", "Pack only referenced assets",
	  "Leave out every asset the game never reaches. The game starts from the "
	  "startup scene, the scenes something loads, the project manifest, "
	  "GameInstance, the scripts and the C++ in Source/, and follows what they name: a scene's "
	  "meshes and their materials and textures, a widget's textures, a "
	  "graph's classes. Reaching is transitive from those starting points: a "
	  "mesh that names a material is no reason to keep either when nothing "
	  "reachable names the mesh. The engine's own needs (input actions, "
	  "player classes, struct and enum types, weather sounds, layer meshes) "
	  "always stay. A script that builds a path at run time cannot be "
	  "followed: list it under Always include. The export log lists what "
	  "was left out. Saved in the profile.",
	  "", "export#overview" },
	{ "Export/Compress texture arrays", "Compress texture arrays",
	  "Also block-compress texture arrays: the Auto landscape's albedo, normal "
	  "and mask arrays, about 110 MB each as RGBA8 and by far the largest part "
	  "of an exported game. They shrink to a quarter, in the pak and in video "
	  "memory, at the same quality as every other compressed texture. The GI "
	  "keeps its landscape colours: they are baked into the pak from the "
	  "uncompressed pixels. Switch it off to ship the arrays as RGBA8. "
	  "Needs a texture compression other than None. Saved in the profile.",
	  "", "export#overview" },
	{ "Export/Bake textures onto meshes", "Bake textures onto meshes",
	  "A mesh with several materials that only show textures (a plain PBR set: "
	  "base color, metal/rough/occlusion, normal map, emissive) is exported on ONE "
	  "material with atlas textures, so it draws in one call with one set of "
	  "texture binds, and the source materials and textures leave the pak. Each mesh "
	  "decides in the Mesh Viewer (Export bake) whether and how: Merge textures "
	  "copies the texels unchanged, One UV texture resamples and resolves tiling "
	  "and may make the atlas larger. A mesh that an entity in an exported scene "
	  "draws with a material of its own (a Material component override, whole mesh "
	  "or one slot) is left as it is, because the override would read its texture "
	  "through the atlas UVs. The scan covers every scene (placed prefabs are "
	  "plain entities there) and the component body of every HorizonCode class. "
	  "A material a script assigns at run time is not seen: switch Export bake "
	  "off in the Mesh Viewer for such a mesh. Needs Pack only referenced "
	  "assets. Saved in the profile.",
	  "", "export#overview" },
	{ "Export/Bake far landscape", "Bake far landscape",
	  "Far terrain is drawn from a picture instead of from the landscape's material. "
	  "A Tile Landscape gets a far image: one picture of the whole world, what "
	  "its layer blend comes to, written into the shipped copy of its pack and read "
	  "with one texture access for all ground beyond the streamed tiles. It is made "
	  "in regions of 8 x 8 tiles and only the regions whose tiles changed since the "
	  "last export are made again (the last result is kept under Saved/LandscapeFar); "
	  "the export log's cook step says how many were baked and how many unchanged. "
	  "Saved in the profile.",
	  "", "export#overview" },
	{ "Export/Bake streaming cell proxies", "Bake streaming cell proxies",
	  "A scene with a Tile Landscape and streaming cells (Streaming tab, Split into Cells) ships the "
	  "landscape's pack as a loose file in the game's data folder (Landscape/<name>.pack), and the "
	  "exported scene names that copy. With this on, the export also merges the static meshes of every "
	  "cell (visible, no skeleton, no animator, no moving body) into one distant proxy per cell and "
	  "appends them to the shipped copy of the pack: while a cell is not built yet, or has been unloaded, "
	  "its proxy stands in as a plain silhouette in the right place and size, drawn with the default "
	  "material. A cell is capped at 20 000 triangles and 4 000 instances, the biggest first. Your "
	  "project's own pack is never changed. Off: the pack is still shipped, without proxies. Saved in "
	  "the profile.",
	  "", "export#overview" },
	{ "Export/Far landscape budget (MB)", "Far landscape budget (MB)",
	  "What the far image of a Tile Landscape may cost in the shipped pack, in "
	  "megabytes. When the picture the screen would want does not fit, it is made "
	  "coarser until it does. Saved in the profile.",
	  "", "export#overview" },
	{ "Export/Match the game's backend", "Match the game's backend",
	  "Bake the precompiled material shaders for the one graphics backend the "
	  "exported game runs: the one the project's Render Defaults name, else the "
	  "platform's default (Metal on macOS, OpenGL elsewhere). The other "
	  "backends' variants would only be dead weight in the pak. Switch it off "
	  "to pick the backends by hand, for a build that may run on several. A "
	  "game that ends up on a backend without baked shaders compiles them on "
	  "first use, as it does with none selected. Saved in the profile.",
	  "", "export#overview" },
	{ "Export/Texture quality", "Texture quality",
	  "How hard the encoder works on each texture. Fast is what every export "
	  "did before this existed; Balanced tries every block partition; High adds "
	  "another refinement pass. Each step costs several times the encode time "
	  "of the one before and shows on smooth gradients and fine text, rarely "
	  "elsewhere. Changing it re-encodes every texture on the next export, so "
	  "an incremental pack is not incremental that once. Saved in the profile.",
	  "", "export#overview" },
	// ── Application: icon, version, splash (the same rows Project Settings has)
	{ "Export/Icon", "Icon",
	  "The name of one of the engine's built-in icons the export generates the "
	  "application icon from — the same field as Project Settings > "
	  "Application, shown here so a build does not ship with the icon nobody "
	  "chose. The plate colour and the bundle identifier stay on that page.",
	  "", "editor#preferences" },
	{ "Export/Icon file", "Icon file",
	  "A PNG of your own instead of the generated icon: every size (16 to 512) "
	  "and every container — .icns, .ico, the window's .png — is resampled from "
	  "it, so one picture is enough. A non-square picture is centred on a "
	  "transparent square. Project-relative paths travel with the project; a "
	  "file that went missing falls back to the generated icon rather than to "
	  "no icon at all.",
	  "", "editor#preferences" },
	{ "Export/Browse...", "Browse",
	  "Pick the PNG in a file dialog. Choosing one inside the project stores "
	  "the path relative to it.",
	  "", "editor#preferences" },
	{ "Export/Version", "Version",
	  "CFBundleShortVersionString and CFBundleVersion in the exported bundle — "
	  "the same field as Project Settings > Application. Free-form text; "
	  "\"1.4\" and \"1.4.2\" are both fine. Saved to the .heproj when you "
	  "leave the field.",
	  "", "editor#preferences" },
	{ "Export/Show a splash while starting", "Show a splash while starting",
	  "Shows your picture while the game loads, from the first moment until its "
	  "first frames are on screen. Without it a shipped game shows a black "
	  "rectangle for as long as the renderer and the first frames take, which is "
	  "seconds. A script can keep it up longer with Hold Loading Screen.\n\n"
	  "It only opens when a picture is set: with no logo the splash would draw "
	  "the engine's own wordmark, and the engine does not advertise itself "
	  "inside your game. Saved to Config/ProjectSettings.json.",
	  "", "export#overview" },
	{ "Export/Splash style", "Splash style",
	  "Small window: a panel in the middle of the screen with your picture as a "
	  "logo, the title, the subtitle and the name of the step that is running.\n\n"
	  "Fills the game's window: a loading picture in the place of the game's own "
	  "window, the whole screen in fullscreen. The picture is scaled to cover it "
	  "and keeps its proportions, so its edges are cut off on a screen of another "
	  "shape. Over it only a thin progress bar and the subtitle; no word of the "
	  "engine's. Use a picture at least as large as the screen, and keep what "
	  "matters away from the edges. Saved to Config/ProjectSettings.json.",
	  "", "export#overview" },
	{ "Export/Splash image", "Splash image",
	  "A PNG the splash shows, project-relative (Content/Splash.png). The export "
	  "copies it beside project.hcfg as Splash.png; the game reads it from "
	  "there. A file outside the project is stored with its absolute path and "
	  "does not travel with the project — copy it into Content/ instead.",
	  "", "export#overview" },
	{ "Export/Subtitle", "Subtitle",
	  "The small line under the title on the splash, or over the progress bar "
	  "when it fills the game's window — a version, a studio name, a tagline. "
	  "Free text; it is not the bundle version, which never reaches the running "
	  "game. Empty = no line.",
	  "", "export#overview" },
	{ "Export/Export", "",
	  "Starts the export with the settings above and hands over to the Build "
	  "window, which shows each step, its own progress and its log. The packing "
	  "runs on a worker thread; the Build window stays up for the whole run so "
	  "nothing changes the project's content underneath it. Disabled until an "
	  "output directory is set, and while a run is going.",
	  "", "export#overview" },

	// ── The Build window ─────────────────────────────────────────────────────
	// Not "Build": that scope is the menu bar's Build menu.
	{ "Build Window/Start Game", "",
	  "Launches the executable this export just produced. It runs as a separate "
	  "process and keeps running when you close the editor. Available only after "
	  "an export that succeeded and shipped a runtime this machine can run: an "
	  "export aimed at another platform, or one that shipped no game runtime at "
	  "all, leaves it greyed out.",
	  "", "export#shipped-files" },
	{ "Build Window/Hide", "",
	  "Puts this window away while the build keeps running. The footer shows its "
	  "progress; click that to bring the window back. When the build ends with the "
	  "window away, a notification says how it went.",
	  "", "export#shipped-files" },
	{ "Build Window/Cancel", "",
	  "Stops the step that is compiling right now (the game from the engine SDK). "
	  "A cancelled compile is a failed export: no prebuilt game ships in its place, "
	  "and what was compiled so far is kept for the next export.",
	  "", "export#shipped-files" },
	{ "Build Window/Build Again", "",
	  "Runs the same export once more with the settings the last run used, "
	  "reporting into this window. Unlike the other two buttons it leaves the "
	  "window open, because the next run reports here anyway.",
	  "", "export#overview" },
	{ "Build Window/Build Settings", "",
	  "Closes this window and reopens the export dialog on the same profile, so "
	  "the target, packing options or output directory can be changed before the "
	  "next run. The next export reports back into this window.",
	  "", "export#profiles" },

	// ── The profiler ─────────────────────────────────────────────────────────
	{ "Profiler/Target", "Target Frame Rate",
	  "The frame rate everything on this tab is judged against. It fixes the "
	  "budget in milliseconds — 60 FPS is 16.67 ms — which colours the FPS tile, "
	  "draws the budget line across the frame-time graph and scales the CPU and "
	  "GPU bars. It changes how the numbers are presented, never how the engine "
	  "runs.",
	  "", "editor#profiler" },
	{ "Profiler/GPU time graph", "",
	  "Adds a second graph under the frame-time one plotting GPU milliseconds per "
	  "frame, so a frame that is slow on the GPU can be told apart from one that "
	  "is slow on the CPU. It appears only when the frames on screen carry GPU "
	  "times at all.",
	  "", "editor#profiler" },
	{ "Profiler/Show the cells in the Scene window", "",
	  "The same switch as Show > Streaming Cells in the Scene window: the cell "
	  "squares on the ground, coloured by what the game would load, keep or drop "
	  "from the editor camera, and the load and unload radius around it.",
	  "", "editor#profiler" },
	{ "Profiler/Show the tiles in the Scene window", "",
	  "The same switch as Show > Landscape Tiles in the Scene window: the tile "
	  "landscape's tiles on the ground, coloured like the map below (resident, "
	  "loading, kept, just dropped), and the load and keep radius around the "
	  "editor camera.",
	  "", "editor#profiler" },
	{ "Profiler/Split into Streaming Cells", "",
	  "Moves the scene's placed things (meshes, point and spot lights, static "
	  "bodies, decals, placed prefabs, particle systems, skeletal meshes and "
	  "animators) into one scene file per grid square, next to the scene in "
	  "a folder named after it. The rest stays: sky, terrain, cameras, scripts, "
	  "characters, dynamic bodies, audio sources. The game then loads the "
	  "squares around its camera and drops the far ones; the things in a square "
	  "keep their ids, so a placed prefab comes back as the same entities. Play "
	  "in the editor streams the squares the same way, around the play camera. "
	  "One undo step; save the "
	  "scene to keep it. The scene has to have been saved once.",
	  "", "editor#profiler" },
	{ "Profiler/Merge Cells into the Scene", "",
	  "Loads every cell of a split scene back into it as ordinary entities and "
	  "drops the cell list, so the scene is one piece again and everything in it "
	  "can be edited. Split again when done. One undo step; save to keep it.",
	  "", "editor#profiler" },
	{ "Profiler/Bake Cell Proxies", "",
	  "Bakes what Play and the game draw for a streaming cell that is not built: "
	  "the static meshes of the cell merged into one simple mesh, coloured like "
	  "the materials, drawn out to a few kilometres while the real objects stay "
	  "unloaded. The file reading and the merge run on worker threads, the "
	  "editor goes on. Only cells whose file changed are baked again; the result "
	  "is kept in the project's Saved folder. A changed mesh or material is not "
	  "seen: split again to bake those cells. Preferences > Far Landscape Bake "
	  "decides whether this runs by itself.",
	  "", "editor#profiler" },
	{ "Profiler/Fit", "",
	  "Resets the timeline's zoom and pan so the whole capture fits the view "
	  "again. The way back after wheel-zooming into one span.",
	  "", "editor#profiler" },
	{ "Profiler/Back to live", "",
	  "Leaves the recorded capture you loaded and points all the tabs back at "
	  "this editor session. It also clears the frame picked for Frame Detail and "
	  "the timeline's zoom, because neither means anything against a different "
	  "set of frames.",
	  "", "editor#profiler" },
	{ "Profiler/Start Benchmark Capture  (F9)", "Start Benchmark Capture",
	  "Records every frame until you stop it, with vsync forced off so the frame "
	  "times show what a frame actually costs rather than what the display "
	  "allows. Only the newest frames are kept, so a capture left running cannot "
	  "grow without limit. Any capture file you had loaded is closed first.",
	  "F9", "editor#profiler" },
	{ "Profiler/Stop & Dump  (F9)", "Stop & Dump",
	  "Ends the running benchmark capture, writes it to a file in the dumps "
	  "folder, and puts back the vsync setting the capture switched off.",
	  "F9", "editor#profiler" },
	{ "Profiler/Capture Single Frame", "",
	  "Records exactly one frame in full — every CPU scope, the counters and the "
	  "per-pass GPU times — and shows it in the Frame Detail tab. No file is "
	  "written. It forces detailed GPU timing for that frame, which makes the "
	  "frame itself slow; that is the price of an exclusive per-pass breakdown.",
	  "", "editor#profiler" },
	// The label carries a real em dash, and the key has to carry the same
	// character rather than an escape: the coverage scan reads this file as text.
	{ "Profiler/Detailed GPU pass timing (serializes GPU — capture only)",
	  "Detailed GPU Pass Timing",
	  "Makes the backends that support it submit each render pass in its own "
	  "command buffer, so each pass is measured on its own and the per-pass "
	  "numbers add up. Those per-pass costs are a reliable ranking and an upper "
	  "bound rather than the real cost. It serialises the GPU while it is on, so "
	  "the frame times measured during such a capture are not numbers to quote "
	  "for a shipping build.",
	  "", "editor#profiler" },
	{ "Profiler/GPU counter sampling (per-pass split)", "GPU Counter Sampling",
	  "In a normal capture, samples GPU timestamps at the start and end of every "
	  "render pass so the frame can be split per pass. On Apple GPUs that sampling "
	  "can stop passes from overlapping, so the frames it measures may run slower "
	  "than the ones you see without it. Turn it off for frame-rate runs: the "
	  "capture then records the whole-frame GPU time only. Detailed GPU pass "
	  "timing does not use it.",
	  "", "editor#profiler" },
	{ "Profiler/Per-thread timeline (worker lanes)", "Per-thread Timeline",
	  "Records scopes on every thread rather than the main one alone. This is "
	  "what fills the Timeline tab and what shows whether the job pool is "
	  "actually being fed — gaps on a worker lane are idle cores. It costs memory "
	  "during a capture.",
	  "", "editor#profiler" },
	{ "Profiler/Debug: shadow cascades (cascade-index tint)", "Shadow Cascade Debug",
	  "Tints lit surfaces by which shadow cascade they sample, to check where the "
	  "cascade splits land — cascade 0 should hug the camera. It is a rendering "
	  "debug view, not a measurement, and only some backends honour it. It is not "
	  "saved, so it is off again after a restart.",
	  "", "rendering#shadows" },
	{ "Profiler/Dump Now", "",
	  "Writes whatever has been recorded so far to a file in the dumps folder "
	  "without stopping a capture that is running. It does nothing when nothing "
	  "has been recorded yet. The path it wrote is logged to the Console.",
	  "", "editor#profiler" },
	{ "Profiler/Open Dumps Folder", "",
	  "Opens the folder the capture files are written to in the system file "
	  "browser. The path itself is printed on the line below the button; it sits "
	  "next to the engine log, and the engine creates it if it is not there yet.",
	  "", "advanced#diagnostics" },
	{ "Profiler/Open Capture...", "",
	  "Reads a dump written by an earlier run — this machine's or someone "
	  "else's — and shows it through these same tabs. A banner appears above them "
	  "naming the file, the backend and the resolution it was recorded at, so a "
	  "recording is never mistaken for the live session.",
	  "", "editor#profiler" },
	{ "Profiler/clear", "Clear Frame Selection",
	  "Drops the frame you picked — from the hitch list, or by clicking a spike "
	  "in the frame-time graph of a loaded capture. Frame Detail then falls back "
	  "to the last single-frame capture, or failing that to the last frame of the "
	  "benchmark.",
	  "", "editor#profiler" },

	// ── The animator state machine ───────────────────────────────────────────
	// A transition row is six abbreviations in a narrow column: From, To, Op,
	// Param, Thresh, Duration. Together they are the whole condition under which
	// a character changes what it is doing, which is more weight than six short
	// words can carry on their own.
	{ "State Machine/Add State", "",
	  "Adds a state at the point on the canvas where you opened the menu. It "
	  "starts with no clip: drop an Animation Clip from the Content Browser onto "
	  "the node's slot to give it one. With Start State left empty, the first "
	  "state in the list is the one an entity enters.",
	  "", "systems#animation" },
	{ "State Machine/Loop", "",
	  "Play this state's clip over and over instead of stopping at its end. Off, "
	  "the clip runs once and the pose holds on the last frame. Either way the "
	  "state does not leave by itself when the clip ends; only a transition moves "
	  "the machine on.",
	  "", "systems#animation" },
	// The two slots on a state node. They carry no label — a node body has room
	// for the readout and nothing else — so the audit cannot see them and they
	// are hovered rather than read. Which is exactly why they need an entry: a
	// drop target that says "(no blend space)" and nothing else does not explain
	// what it would do with one.
	{ "State Machine/Clip Slot", "Clip",
	  "The animation this state poses from: drop an Animation Clip from the "
	  "Content Browser onto it. A state with no clip holds the pose it entered "
	  "with, which looks like a frozen character rather than like a missing "
	  "asset — the readout on the node is what tells the two apart.",
	  "", "systems#animation" },
	{ "State Machine/Blend Space Slot", "Blend Space",
	  "A blend space instead of the clip above: several clips mixed by where the "
	  "animator's parameters stand, which is how walk, jog and run become one "
	  "state. Drop one on, and it WINS over the clip — a state carrying both "
	  "poses from the space and ignores the clip, which is what the node says out "
	  "loud rather than leaving you to guess. Right-click takes it off again.",
	  "", "systems#animation" },
	{ "State Machine Transitions/From", "From State",
	  "The state this transition leaves, written as that state's name. Names, not "
	  "ids, are how a transition points at its endpoints, so a name matching no "
	  "state means the transition is never considered and no link is drawn for it "
	  "on the canvas. Renaming a state in the canvas rewrites this field for you.",
	  "", "systems#animation" },
	{ "State Machine Transitions/To", "To State",
	  "The state this transition enters, written as that state's name. A name "
	  "that matches no state still lets the transition fire: the crossfade blends "
	  "towards an empty pose, logs one error saying so, and leaves the machine "
	  "sitting in a state that does not exist — at which point the character "
	  "stops animating altogether.",
	  "", "systems#animation" },
	{ "State Machine Transitions/Op", "Comparison",
	  "How the parameter is held against the threshold: greater than, less than, "
	  "or equal to. Equal is an exact floating-point comparison, so it fits a "
	  "parameter something sets to that value outright and not one that arrives "
	  "there by arithmetic.",
	  "", "systems#animation" },
	{ "State Machine Transitions/Param", "Parameter",
	  "Which of the machine's parameters this transition watches, by name. It has "
	  "to be one the machine actually carries, either declared under Default "
	  "Params or written at run time. A transition whose parameter has no value "
	  "never fires.",
	  "", "systems#animation" },
	{ "State Machine Transitions/Thresh", "Threshold",
	  "The number the parameter is compared against. With the comparison it is "
	  "the whole condition — nothing about the clip or its length is consulted. "
	  "The machine still only looks at transitions leaving the state it is in, "
	  "and only when it is not already mid-crossfade.",
	  "", "systems#animation" },
	{ "State Machine Transitions/Duration", "Crossfade Duration",
	  "How long the blend into the new state lasts, in seconds. Both clips are "
	  "sampled and mixed for that long, which is what smooths a hard change of "
	  "pose; zero makes the swap immediate. While a crossfade is running the "
	  "machine considers no further transition.",
	  "", "systems#animation" },
	{ "State Machine Transitions/+ Transition", "Add Transition",
	  "Appends an empty transition to the list. It stays inert until you name a "
	  "state at each end and give it a parameter to watch — a row with no "
	  "parameter never fires. Dragging from one state's Out pin to another's In "
	  "pin on the canvas produces the same row with both ends already filled in.",
	  "", "systems#animation" },
	{ "State Machine Parameters/+ Param", "Add Parameter",
	  "Declares the parameter named in the field beside it and gives it a "
	  "starting value of 0. Every entity running this machine is seeded with "
	  "these defaults, which is what lets a transition read a parameter before "
	  "any script has written to it.",
	  "", "systems#animation" },
	{ "Sync Graph/Show node", "",
	  "Selects the node the compile check blamed and brings the canvas to it. It "
	  "appears only after a check that failed, beside the line saying this graph "
	  "will ship interpreted instead of translated to C++.",
	  "", "horizoncode#compiler" },

	// ── The audio and mesh tabs ──────────────────────────────────────────────
	{ "Audio Editor/Volume", "Preview Volume",
	  "How loud this tab plays the clip, from silent to twice the recorded level. "
	  "It moves a preview that is already running. Preview only: an Audio Source "
	  "component in the scene carries its own volume.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Pitch", "Preview Pitch",
	  "Playback rate for the preview, from a quarter speed to double. Speed and "
	  "pitch move together, so raising it both shortens the clip and lifts it. "
	  "Preview only, like the volume above it.",
	  "", "systems#audio-editor" },
	// The waveform canvas (AudioWaveformView.cpp) and the toolbar above it.
	// Toolbar cells and canvas strips have no visible label, so these are
	// looked up by key.
	{ "Audio Editor/Waveform", "Waveform",
	  "One lane per channel, drawn from the loudest and quietest sample under "
	  "each pixel. Drag across it to select a range; the readout under the "
	  "canvas gives its start, end and length in time and in frames. A click "
	  "without a drag puts the playhead there and drops the selection. "
	  "Shift-click stretches the selection to the pointer, or makes one from "
	  "the playhead. Press on an edge of the selection to move just that edge. "
	  "The wheel zooms around the pointer, Shift+wheel or a middle-drag pans; "
	  "on a trackpad the swipe pans and Cmd/Ctrl+scroll zooms. Zoomed in far "
	  "enough, the single samples appear as points. With Curve switched on in "
	  "the toolbar the lanes edit the volume curve instead of the selection.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Ruler", "Time ruler",
	  "Drag along it to scrub: the playhead follows the pointer, and a clip "
	  "that is playing jumps with it. Unlike the waveform below it, the ruler "
	  "never touches the selection. The labels are time, or frame numbers with "
	  "Samples switched on in the toolbar.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Overview", "Overview",
	  "The whole clip in one strip, with the part the canvas shows framed, the "
	  "selection shaded and the playhead as a line. Drag the frame to scroll, "
	  "or click beside it to bring that part of the clip into view.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Play", "Play / Pause",
	  "Plays the selection if there is one, otherwise the clip as the game plays "
	  "it: the trimmed part, or all of it when it has no trim. It starts at the "
	  "playhead when that sits inside the range and at the range's start when it "
	  "does not. With Loop on, the selection repeats on its own. Marking a new "
	  "selection while it plays restarts playback on the new range. Pause "
	  "keeps the position. Greyed out when the editor has no audio device.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Stop", "",
	  "Stops playback and puts the playhead back to the start of the selection, "
	  "or of the trim, or of the clip when there is neither.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Trim", "Trim to Selection",
	  "Keeps only the selected range: from now on the clip plays from the start "
	  "of the selection to its end, in this tab and wherever the game plays it. "
	  "Nothing is deleted. The rest stays in the asset, shaded on the waveform, "
	  "and Clear Trim brings it back. Ctrl+Z (Cmd+Z) undoes it, and Save writes "
	  "it into the asset. Only an imported asset can be trimmed: a source "
	  ".wav or .ogg has nowhere to keep a trim, and engine content is read-only.",
	  "", "systems#audio-trim" },
	{ "Audio Editor/Clear Trim", "",
	  "Removes the trim, so the whole clip plays again. Undoable like the trim "
	  "itself.",
	  "", "systems#audio-trim" },
	{ "Audio Editor/Extract", "Extract Selection",
	  "Writes the selected range as a new audio asset next to this one, named "
	  "after it with _extract (then _extract_2 and so on, never over an existing "
	  "file). The new asset is PCM with exactly the selected frames, a new id of "
	  "its own and the same bus and EQ. Over its range it also keeps the volume "
	  "curve. The clip you cut from is left exactly as it was. The new asset has "
	  "no source file, so Reimport cannot overwrite it with the whole recording. "
	  "Engine content goes into the project's own Content/Audio. With Bake Curve "
	  "into Extract ticked, the curve is multiplied into the new samples instead.",
	  "", "systems#audio-trim" },
	{ "Audio Editor/Bake Curve into Extract", "",
	  "Extract writes the selection with the volume curve already applied to the "
	  "samples, so the new clip sounds exactly as the range plays here and needs "
	  "no curve of its own. Off, the samples are copied untouched and the curve "
	  "goes along as an edit you can still change. Where the curve lifts a loud "
	  "passage past full scale, those samples are clipped, and the status line "
	  "says how many. Only shown when the clip has a curve.",
	  "", "systems#audio-trim" },
	{ "Audio Editor/Curve", "Volume Curve",
	  "Switches the waveform to editing the clip's volume curve, drawn in yellow "
	  "on a dB scale from silence at the bottom to +12 dB at the top. Click to add "
	  "a point, drag a point to move it (hold Shift to change only its gain), "
	  "right-click or double-click a point, or press Delete, to remove it. The "
	  "gain of the point under the pointer is shown beside it, and the readout "
	  "gives the curve's gain at the pointer. The curve is heard at once in the "
	  "preview, and it applies wherever the game plays the clip. It is an edit "
	  "like the trim: undoable, saved with the asset, the samples untouched.",
	  "", "systems#audio-curve" },
	{ "Audio Editor/Linear", "",
	  "The segment from the selected curve point to the next one becomes a "
	  "straight line in level. Click a point with Curve on to select it.",
	  "", "systems#audio-curve" },
	{ "Audio Editor/Smooth", "",
	  "The segment from the selected curve point to the next one becomes an eased "
	  "curve, flat at both ends, so the level glides in and out without a corner.",
	  "", "systems#audio-curve" },
	{ "Audio Editor/Clear Curve", "",
	  "Removes every point of the volume curve, so the clip plays at its own "
	  "level again. Undoable.",
	  "", "systems#audio-curve" },
	// Bus and EQ (AudioMixView.cpp). Unlabelled cells, looked up by key.
	{ "Audio Editor/Bus", "Mixer Bus",
	  "The Audio Mixer bus this clip plays through, wherever the game plays it: "
	  "its fader, mute and solo apply to it. The list is the project's own, the "
	  "one Project Settings > Audio Buses edits. An Audio Source whose Bus field names a "
	  "bus still overrides this for that source. When the bus has since been "
	  "removed or renamed in the mixer, it is shown as missing and the clip plays "
	  "on Master; the name is kept, so the clip finds the bus again if it comes "
	  "back. The preview in this tab plays through the same bus. Undoable, saved "
	  "with the asset.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/EQ", "Show EQ",
	  "Shows the clip's EQ under the waveform: the response curve and one row per "
	  "band. The EQ is an edit like the trim and the curve: heard at once in the "
	  "preview, applied wherever the game plays the clip, undoable, saved with "
	  "the asset, the samples untouched. Hiding the pane does not switch it off; "
	  "EQ On does.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/EQ On", "",
	  "Switches the whole EQ in or out. Off keeps every band as it is but filters "
	  "nothing, which is the quickest way to compare the sound with and without it.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Add Band", "",
	  "Adds a bell band at 0 dB at a frequency no other band uses yet, so it "
	  "changes nothing until you drag it. Up to eight bands.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/EQ Graph", "EQ response",
	  "The EQ's summed response, from 20 Hz to 20 kHz on a log axis and ±18 dB. "
	  "Each numbered handle is a band: drag it to move its frequency and gain, "
	  "use the wheel over it to change its width (Q), right-click it to remove "
	  "it. Double-click an empty spot to add a bell there. The faint line is the "
	  "selected band on its own. For a clip, a shaded part on the right lies above "
	  "its Nyquist frequency, half its sample rate: nothing can be shaped there, "
	  "because the clip holds nothing that high. In the Audio Mixer the same graph "
	  "shapes a whole bus.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Band On", "",
	  "Switches this band in or out without losing its settings.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Band Type", "",
	  "Bell lifts or cuts around its frequency. Low Shelf and High Shelf lift or "
	  "cut everything below or above it. Low Pass and High Pass cut away "
	  "everything above or below it; they have no gain, and Q sets how sharp "
	  "the corner is.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Band Frequency", "",
	  "The band's centre or corner frequency, 10 Hz to 22 kHz. Drag, or "
	  "double-click to type a value.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Band Gain", "",
	  "How far the band lifts or cuts, from -24 to +24 dB. Greyed out for the "
	  "pass filters, which only cut.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Band Q", "",
	  "The band's width: low values shape a broad region, high values a narrow "
	  "one. For the pass filters it is the resonance at the corner; 0.71 is the "
	  "plain, flat one.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Remove Band", "",
	  "Deletes this band. Undoable.",
	  "", "systems#audio-bus-eq" },
	{ "Audio Editor/Loop", "",
	  "Whether playback wraps round at the end or stops there. With a selection "
	  "it loops exactly the selected range, which is the quickest way to hear "
	  "whether a cut point will click. Preview only: how a sound loops in the "
	  "game is the Loop switch on its Audio Source.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Zoom to Selection", "",
	  "Fills the canvas with the selection, with a sliver of room either side "
	  "so both edges stay visible. Greyed out when nothing is selected.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Fit", "",
	  "The whole clip across the canvas again, from the start. The way back "
	  "after zooming into a long clip.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Samples", "",
	  "Labels the ruler with frame numbers instead of time. A frame is one "
	  "sample on every channel; frame 48,000 of a 48 kHz clip is one second in. "
	  "The readout under the canvas always shows both.",
	  "", "systems#audio-editor" },
	{ "Audio Editor/Import as Audio Asset", "",
	  "Turns the source .wav or .ogg open in this tab into an asset the project "
	  "can reference, at the path printed under the button. It only appears for a "
	  "raw source file, not for a clip that is already an asset. A .wav is stored "
	  "as PCM, an .ogg keeps its Ogg Vorbis stream and is decoded while it plays. "
	  "Engine content is read-only unless the editor is in engine-content dev "
	  "mode, so a file from the engine library normally lands in the project's "
	  "own content instead.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/Fit", "",
	  "Scales the picture to fill the canvas and centres it. A double-click on the "
	  "canvas does the same. Zooming or panning leaves it again.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/1:1", "",
	  "One texel per screen pixel, centred: the picture at its real resolution, "
	  "which is where blur, banding and compression edges show.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/Red", "",
	  "Shows the red channel. With only one channel on, it is drawn as grey, so a "
	  "mask or a roughness map reads as brightness. Only changes the view, never "
	  "the texture.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/Green", "",
	  "Shows the green channel. On its own it is drawn as grey. Only changes the "
	  "view, never the texture.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/Blue", "",
	  "Shows the blue channel. On its own it is drawn as grey. Only changes the "
	  "view, never the texture.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/Alpha", "",
	  "Uses the alpha channel for transparency. Off, the picture is drawn opaque; "
	  "on its own, the alpha is drawn as grey, white being fully opaque.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/Checkerboard", "",
	  "The grey checks behind the picture that make transparent pixels visible. "
	  "They are only drawn under the picture, never around it.",
	  "", "editor#asset-editors" },
	{ "Texture Viewer/Import as Texture Asset", "",
	  "Turns the image open in this tab into a texture asset at the path printed "
	  "under the button, and turns this tab into that asset's tab. The asset "
	  "shows the picture the way this preview does. Only there for an image file "
	  "that is not an asset yet; a file from the read-only engine library goes to "
	  "the project's own content instead.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/Sky", "Sky lighting",
	  "Lights the preview with the sky at a chosen hour, so the mesh can be "
	  "judged in the light it will actually stand in. The time slider below picks "
	  "the hour.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/Studio", "Studio lighting",
	  "Lights the preview with one fixed key light and no colour cast — the shape "
	  "alone, without the sky's opinion about it. It is the same light every "
	  "asset thumbnail is rendered under.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/Ground grid", "",
	  "Draws the ground plane, its grid and the origin marker under the mesh, "
	  "which is what tells the eye how big the model is and where its origin "
	  "sits. A view aid in this tab only; nothing about the asset changes.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/Material Slots", "Material Slots",
	  "The mesh's material slots, one per section the importer found — a glTF "
	  "with three materials arrives as three slots, each over its own run of "
	  "triangles. Click to pick a material or drop one from the Content Browser; "
	  "the choice is written into the MESH asset and saved at once, so every "
	  "entity using the mesh picks it up. Slot 0 is the mesh's own material, "
	  "which the single-material draw paths still use for the whole mesh; a "
	  "slot left empty draws with slot 0. A slot whose material file is gone "
	  "shows the path it still names, with a Clear button that empties it. A "
	  "Material component on an entity "
	  "overrides all slots for that entity alone. Cmd/Ctrl+Z steps back over "
	  "slot changes while this tab is hovered.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/Vertex colors", "Vertex colors",
	  "Export bake. For a mesh whose materials only show textures, the export "
	  "samples each texture at every vertex and stores the color in the mesh, so "
	  "the material needs no texture lookup at run time and the texture can drop "
	  "out of the pak. It looks right on a dense mesh or a smooth texture and "
	  "blurs detail on coarse low-poly. Applied only when the export targets "
	  "OpenGL and/or Metal; off by default. Does nothing in the editor. At most "
	  "one bake form is applied per mesh, in the order Vertex colors, Merge "
	  "textures, One UV texture. Saved in the mesh asset.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/Merge textures", "Merge textures",
	  "Export bake. A mesh with several simple texture-only materials gets one "
	  "material and one atlas texture, so it draws in one call with one texture "
	  "bind. Lossless: only when every UV lies inside the 0..1 tile, the source "
	  "texels are copied unchanged. On by default. Does nothing in the editor. "
	  "Saved in the mesh asset.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/One UV texture", "One UV texture",
	  "Export bake. The textures of all simple texture-only sections are "
	  "resampled into a single texture over the mesh's own UVs, with tiling "
	  "baked out. The texture can end up larger than the sources (it is capped "
	  "at 4096 per side) but the mesh draws in one call. Used when Merge "
	  "textures does not apply, for example because the UVs tile. On by "
	  "default. Does nothing in the editor. Saved in the mesh asset.",
	  "", "editor#asset-editors" },
	{ "Mesh Viewer/Clip:", "Preview Clip",
	  "An animation clip to pose this skeleton with, dropped from the Content "
	  "Browser. Empty leaves it in its bind pose. Choosing one is preview state on "
	  "this tab and pushes no undo step — but the notifies and the Root Motion "
	  "switch below are edits to the CLIP, and they are saved into it.",
	  "", "systems#animation" },
	{ "Mesh Viewer/Root Motion", "",
	  "Does this clip's root bone carry motion that belongs on the character? On, "
	  "the motion is taken out of the pose here and the figure animates in place, "
	  "with the path beside the preview showing where it would travel. Off, the "
	  "root stays in the pose — which is what an idle with a pinned root wants. "
	  "It is a property of the CLIP; whether an entity acts on the motion is the "
	  "Root Motion component's Mode.",
	  "", "systems#animation" },
	{ "Mesh Viewer/Name", "Notify Name",
	  "The name gameplay listens for. It is the entire payload of a notify: a "
	  "graph reacts to \"Footstep\", and a name nothing listens to fires nothing "
	  "rather than failing. There is no list to pick from on purpose — a clip is "
	  "authored against the graph that hears it.",
	  "", "systems#animation" },
	{ "Mesh Viewer/Time", "Notify Time",
	  "Where on the clip the event sits, in seconds. Dragging the marker on the "
	  "lane does the same thing, against a pose you can see — which is the reason "
	  "this timeline lives in the mesh tab and not in an editor of its own.",
	  "", "systems#animation" },
	{ "Mesh Viewer/Duration", "Notify Duration",
	  "Zero makes it a notify: it fires once as the playhead sweeps past. Anything "
	  "above zero makes it a notify STATE, which fires Begin at Time and End at "
	  "Time plus this — a hit window, an invulnerability, a trail. A state reaching "
	  "past the end of its clip ends with the clip rather than never.",
	  "", "systems#animation" },
	{ "anim.notify-lane", "Notify Timeline",
	  "The events on this clip's timeline. A diamond is a notify, a bar a notify "
	  "state. Double-click empty space to add one, drag a marker to move it, "
	  "right-click for the menu; clicking empty lane moves the playhead, so an "
	  "event can be placed against the pose it belongs to. Everything here is "
	  "saved into the clip, not into the mesh.",
	  "", "systems#animation" },
	{ "Notify Timeline/Add Notify", "",
	  "Adds an event at the playhead that fires once when the animation sweeps "
	  "past it. Give it the name the listening graph uses.",
	  "", "systems#animation" },
	{ "Notify Timeline/Add Notify State", "",
	  "Adds an event with a length: it fires Begin when the playhead enters it and "
	  "End when it leaves, so a window can be opened and closed by the animation "
	  "that motivates it.",
	  "", "systems#animation" },
	{ "Notify Timeline/Delete", "",
	  "Removes the selected event from the clip. Nothing else moves — the firing "
	  "walk compares every entry against the span, so the order of the list has "
	  "never meant anything.",
	  "", "systems#animation" },
	{ "anim.root-path", "Root Motion Path",
	  "Where one lap of this clip would carry a character, seen from above, with "
	  "the marker showing where the playhead stands on it and the metres covered "
	  "printed underneath. Nothing moves for it: the motion is extracted, the root "
	  "is locked, and the travel is drawn instead — the same line appears in the "
	  "viewport under a selected entity that has a Root Motion component.",
	  "", "systems#animation" },
	{ "anim.clip-save", "Save Clip",
	  "Writes this clip's notifies and its Root Motion switch back to the clip "
	  "asset. Greyed out when there is nothing unsaved. Closing the tab keeps the "
	  "edits, and the quit prompt lists the clip by its own name — the mesh in the "
	  "title is not what changed, so the tab carries no unsaved mark of its own.",
	  "Ctrl+S", "systems#animation" },

	// ── HorizonCode: the panels around the graph ─────────────────────────────
	// The node reference covers what each NODE does. This covers the panels that
	// surround the canvas — the graph list, the declared events, the variables,
	// the selected node's rows — and the two shared files every host draws
	// through, which is why some of these scopes are pushed in HcGraphHost and
	// HcEditorUtil rather than in a panel: four editors share those rows, and a
	// sentence under those scopes has to be true in all four.
	{ "Script Graph/Event Graph", "Event Graph",
	  "The graph that holds the event handlers. The functions listed under it are "
	  "sub-graphs of their own; this is the one that runs by itself when the host "
	  "raises an event.",
	  "", "horizoncode#graphs" },
	{ "Script Graph/Show node", "Show node",
	  "Jumps to the node the compile check stopped at: it opens that node's "
	  "sub-graph, selects it and scrolls it into view. The strip above says what "
	  "went wrong; this says where.",
	  "", "horizoncode#compiler" },
	{ "Script Graph/Get", "Get",
	  "Adds a node that READS the variable you dropped on the canvas, already "
	  "typed like the variable. Greyed out when that variable is local to another "
	  "function, because a function's locals do not exist outside it.",
	  "", "horizoncode#graphs" },
	{ "Script Graph/Set", "Set",
	  "Adds a node that WRITES it. Same rule as Get: a variable belonging to "
	  "another function cannot be reached from here.",
	  "", "horizoncode#graphs" },

	// ── HorizonCode: comment boxes and reroutes ──────────────────────────────
	// Canvas furniture shared by every HorizonCode editor (HcGraphHost): the
	// frames that group a region of nodes, and the knots a wire is bent through.
	// Neither changes what the graph does.
	{ "HorizonCode Graph/Comment Box", "Comment Box",
	  "Drops a titled frame on the canvas. Drag its header to move it together "
	  "with every node inside it, double-click the header to name it, pull the "
	  "corner grip to resize. Purely a note to the reader: the graph runs the "
	  "same with or without it.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Graph/Wrap in Comment", "Wrap in Comment",
	  "Puts a comment frame around this node, sized to fit. Name it afterwards "
	  "by double-clicking the header.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Graph/Wrap Selection in Comment", "Wrap Selection in Comment",
	  "Puts one comment frame around every selected node, sized to the group. "
	  "From then on dragging the frame's header moves them all.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Graph/Add Breakpoint", "Add Breakpoint",
	  "Marks this node with a red dot: the next time a running graph reaches it, "
	  "execution stops BEFORE the node runs, the world freezes, and the graph "
	  "opens on the node with a yellow frame. Continue and Step Node in the "
	  "viewport's transport carry on from there. Only nodes with an exec pin can "
	  "be stopped at — a pure node is read, never run. Breakpoints are kept per "
	  "project in Saved/Breakpoints.json, not in the asset — they survive an "
	  "editor restart but never travel with the class; compiled (packaged) "
	  "classes never stop.",
	  "", "horizoncode#debugging" },
	{ "HorizonCode Graph/Remove Breakpoint", "Remove Breakpoint",
	  "Takes the breakpoint off this node. A run already stopped there stays "
	  "stopped until Continue.",
	  "", "horizoncode#debugging" },
	{ "HorizonCode Graph/Remove All Breakpoints", "Remove All Breakpoints",
	  "Clears every breakpoint in every graph of the project at once.",
	  "", "horizoncode#debugging" },
	{ "HorizonCode Graph/Rename Comment", "Rename Comment",
	  "Opens the frame's title for editing — the same as double-clicking its "
	  "header.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Graph/Delete Comment", "Delete Comment",
	  "Removes the frame. The nodes inside it stay where they are; a comment "
	  "groups them visually and owns none of them.",
	  "", "horizoncode#graphs" },

	{ "HorizonCode Event/Name", "",
	  "What this declared event is called. Renaming it rewrites every Event, Emit "
	  "Event and Bind Event node that used the old name, so the two halves of a "
	  "binding cannot drift apart by a typo. A name another event already has, or "
	  "one the engine declares, is refused and the box snaps back.",
	  "", "horizoncode#communication" },
	{ "HorizonCode Event/Carries a value", "",
	  "Gives the event one argument. Every Event and Emit Event node of this name "
	  "takes the declaration's shape, so an Emit that sent a number and a handler "
	  "that read text can no longer disagree. Changing that shape drops the wire "
	  "on the value pin.",
	  "", "horizoncode#communication" },
	{ "HorizonCode Event/Delete Event", "Delete Event",
	  "Removes the declaration. Nodes that used the name are left exactly where "
	  "they are: this says the event is no longer part of the class's interface, "
	  "not that the graph should be rewritten.",
	  "", "horizoncode#communication" },
	{ "HorizonCode Event/Event", "",
	  "Which declared event this node binds to or raises. Picking one copies the "
	  "declaration's argument shape onto the node, so its value pin always "
	  "matches. The list holds the events this graph declares; the box under it "
	  "declares a new one.",
	  "", "horizoncode#communication" },
	{ "HorizonCode Event/Declare", "Declare",
	  "Declares the name typed beside it as a new event on this graph and points "
	  "the node at it. Greyed out while the box is empty, while the name is "
	  "already declared, or while it names an engine event — every class can "
	  "handle those and none declares them.",
	  "", "horizoncode#communication" },

	{ "Script Variable/Name", "",
	  "What this variable is called. The rename carries: every Get Variable and "
	  "Set Variable node using it is renamed with it, so the wiring survives. A "
	  "name this graph or a base class already uses is refused, private ones "
	  "included — an instance has one variable store, so the same name would be "
	  "that variable rather than a new one.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Access", "",
	  "Public lets another graph reach the variable through a Get (Ref) or Set "
	  "(Ref) node on a reference to this object. Private keeps it to this graph. "
	  "A function-local has no access at all, which is why a \"Local to\" line "
	  "stands here instead for those.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Replicated", "",
	  "In a multiplayer session the host owns this variable and every client is "
	  "sent its value. This box is the whole declaration — nothing has to be "
	  "called and nothing has to be wired; Set Variable keeps working exactly as "
	  "it does offline, and the change is on its way at the end of the frame. A "
	  "client may write it too: the write takes effect there and the host's next "
	  "value replaces it, which is what lets a graph predict. An Object variable "
	  "cannot be ticked, because a reference points into THIS machine's memory "
	  "and means nothing on another one — replicate a name or an id instead. A "
	  "value that changes every frame belongs in the transform replication, not "
	  "here; Debug > Network Stats shows which variables cost the most.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Notify", "",
	  "Calls OnRep_<variable> on the clients whenever a new value arrives, with "
	  "the value this machine held before as its one parameter. Ticking the box "
	  "writes that function for you, private and with the right parameter, so "
	  "the name cannot be mistyped. It is never called on the host — the host "
	  "set the value and knows it — so a graph that has to react on both sides "
	  "calls its own handler after the Set. Untick and tick again and the "
	  "existing function is kept, not duplicated.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Notify on Change", "",
	  "The variable reports its own change. At the end of every frame the engine "
	  "compares it with the value it had at the end of the last one, and when it "
	  "moved, calls OnChanged_<variable> with the old value as its one parameter "
	  "(ticking the box writes that function for you, private). Instances bound "
	  "to this one with Bind Event get the event <variable>Changed with the new "
	  "value. It does not matter what wrote it: a node, Bind To, the network or a "
	  "save. Several writes in one frame report once, a write undone in the same "
	  "frame not at all, and the starting value (default, pull, Construct) never.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Save Game", "",
	  "Part of the savegame. When an entity running this class has a Save State "
	  "component, Storage.SaveGame.saveEntityState writes this variable's value into "
	  "the active save and applyEntityState sets it back, by name. Unticked variables "
	  "are never saved. An Object variable cannot be ticked: a reference points "
	  "at something that exists only in this run — save a name or an id "
	  "instead.",
	  "", "horizoncode#functions" },
	// Pull on Construct and Bind To (HcPullUi draws them; the same block sits
	// in the widget editor under "UI Variable/" below).
	{ "Script Variable/Source Mode", "",
	  "Whether this variable takes its value from somewhere else. Pull on "
	  "Construct fills it once, the moment an instance is created, before any of "
	  "its own events run: PreConstruct, Construct and BeginPlay already see the "
	  "pulled value, and a later change at the source does not follow. Bind To "
	  "does the same and then keeps following: at the end of every frame, when "
	  "the source has changed, the new value is written here (a value you set "
	  "yourself stays until the source changes again). When the source cannot "
	  "answer, the default below (now called Fallback) stays, and the log says "
	  "why once per class. Bind To is not offered on a Replicated variable.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Source", "",
	  "Where the value comes from. Game Instance: one of its public variables, "
	  "which exist before anything else is created. Creator: a public variable of "
	  "whoever ran the Create Object or Create Widget that made this instance. A "
	  "placed object has no creator and keeps its fallback. Reference (Bind To "
	  "only): a public variable of whatever one of this class's object variables "
	  "holds right now.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Reference", "",
	  "The object variable of this class to bind through. Whatever it holds is "
	  "the source; point it at another object and the value follows that one. "
	  "While it is empty the variable keeps its Initial Value, without a "
	  "warning. Its declared class fills the Variable list.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Creator Class", "",
	  "The class the creator is expected to be. It fills the Variable list and "
	  "tells Add to Target where to write. At run time a creator of another class "
	  "leaves the fallback in place; derived classes count. Any creator accepts "
	  "whoever has a public variable of that name.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Variable", "",
	  "The public variable of the source to copy. Every public variable is "
	  "listed; one that cannot land here is greyed with the reason. A struct that "
	  "only fits through one of its fields opens the Member choice.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Member", "",
	  "One field of a struct variable, instead of the whole struct. A field "
	  "renamed in the struct is still found under its old name, and the new name "
	  "is written here.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Struct Type", "",
	  "Which struct the missing source variable is declared as, when Add to "
	  "Target creates it for a member pull. Only structs with a fitting field of "
	  "that name are offered.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Add to Target", "",
	  "Creates what the source is missing: a public variable with this one's "
	  "type and default, a struct variable for a member pull, or the missing "
	  "field in the struct. It writes into the Game Instance or the creator "
	  "class, never into a class open with unsaved changes.",
	  "", "horizoncode#functions" },
	// Extract on Destruct (HcExtractUi draws it, in the class tabs and in the
	// widget editor's graph view alike — one scope for both).
	{ "Extract on Destruct/Extract on Destruct", "",
	  "When an instance of this class is destroyed, its own Destruct runs first, "
	  "then the engine fills the struct chosen here from its variables and sends "
	  "it as OnDestroyed to everything bound to the instance with Bind Event. "
	  "Nobody bound: the data is dropped. The instance itself never gets it.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/(not available)", "",
	  "The Level Script and the Game Instance are never destroyed like an object "
	  "(they unload or shut down), so they have nothing to extract.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Struct", "",
	  "The struct listeners receive. One per class. Choosing one fills every "
	  "member that has a variable of the same name and type; correct the rest "
	  "below. A derived class without its own struct sends its parent's.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/From", "",
	  "What fills this member: one of the class's variables (private and "
	  "inherited ones too), Self for an object member, or nothing, which keeps "
	  "the struct's default. Variables that do not fit are greyed with the "
	  "reason. Drag a variable from the list onto the row to map it.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Self", "",
	  "A reference to the instance being destroyed. Lets a listener bound to "
	  "several objects tell them apart. It is still readable inside OnDestroyed "
	  "and dead right after.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/New Struct from Variables...", "",
	  "Makes a struct asset from the variables you tick, with their names, "
	  "types and defaults, and maps each to its variable. The quickest start "
	  "when there is no struct yet.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Name", "",
	  "The new struct's name: letters, digits and underscores, not starting "
	  "with a digit. It becomes the asset's file name.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Folder", "",
	  "Where in the project the struct asset is created, relative to the "
	  "content folder.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Auto-Map by Name", "",
	  "Fills every member still at its default with the variable of the same "
	  "name (ignoring case) when the types fit, and an object member called "
	  "Self, Owner, Who or Source with Self. Rows already mapped stay.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Clear", "",
	  "Puts every member back to the struct's default. The struct stays chosen.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Open Extract Table", "",
	  "Shows the Extract on Destruct table this variable is mapped in.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Data", "",
	  "What the Target sends when it dies, when this graph cannot tell which "
	  "class the Target is: a struct, or no data.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/(no data)", "",
	  "The Target extracts nothing: OnDestroyed arrives without an argument, "
	  "which still says that it died.",
	  "", "horizoncode#functions" },
	{ "Extract on Destruct/Create OnDestroyed Event", "",
	  "Declares OnDestroyed in this class, with the struct the Target sends as "
	  "its argument, and places its event node. Bind Event on OnDestroyed then "
	  "runs it when the Target is destroyed. A class has one OnDestroyed, so "
	  "everything it listens to should send the same struct.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Position##vdef", "Default Position",
	  "The position this Transform variable starts at. It is a starting value, "
	  "not a binding to anything.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Rotation##vdef", "Default Rotation",
	  "The rotation it starts at, in degrees per axis.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Scale##vdef", "Default Scale",
	  "The scale it starts at. 1, 1, 1 is unscaled.",
	  "", "horizoncode#functions" },
	{ "Script Variable/Delete Variable", "Delete Variable",
	  "Removes the variable from this graph. Get Variable and Set Variable nodes "
	  "that used it are left where they are, still naming something no longer "
	  "declared — nothing is repaired for you.",
	  "", "horizoncode#functions" },

	{ "Script Node/Run On", "",
	  "Which machine actually runs this function in a multiplayer session. "
	  "Local is every function that ever existed: it runs wherever it was "
	  "called. Server hands the call to the host — the ordinary way a player "
	  "says \"I pulled the lever\", because only the host may change the world. "
	  "Owning Client runs it on the machine of the player who owns this entity; "
	  "All Clients runs it everywhere, host included. Nothing at the Call "
	  "Function node says any of this, so one graph works offline and online: "
	  "with no session, every mode simply runs here.",
	  "A function that runs elsewhere returns nothing — there is nobody on this "
	  "machine to hand a value back to, so the Outputs list disappears and any "
	  "outputs it had are dropped. If the other side needs a value, pass it as "
	  "an argument.\n\n"
	  "A DOOR, END TO END. The class runs on every machine, so the rule is: "
	  "simulate only with Is Authority, show everywhere, and send intentions "
	  "with a Server function.\n\n"
	  "  On Interact  ->  Open()            (Open is Run On: Server, Any Client)\n"
	  "  Open [Server]  ->  Is Authority?  ->  Set doorOpen = true\n"
	  "  OnRep_doorOpen  ->  Play Animation\n\n"
	  "The player's machine runs On Interact and calls Open; because Open is a "
	  "Server function, the call travels instead of running there. The host runs "
	  "Open and sets doorOpen, which is a Replicated variable with Notify, so "
	  "every client hears OnRep_doorOpen and plays the animation.\n\n"
	  "The host does NOT hear its own OnRep — it set the value and knows it — so "
	  "if the host should see the door swing too, play the animation right after "
	  "the Set as well. Any Client is ticked because a door belongs to nobody: "
	  "without it the host would refuse every player who tried to open it.",
	  "horizoncode#functions" },

	{ "Script Node/Any Client", "",
	  "May a player who does NOT own this entity call this Server function? Off "
	  "by default, so \"anyone may trigger this\" is a decision somebody made. A "
	  "door belongs to nobody, so its Open needs this ticked; a character's "
	  "Respawn does not, because its owner is the only one who should ask.",
	  "The host refuses a call from a player who owns neither the entity nor "
	  "this permission, and counts it against them — that refusal is what stops "
	  "one player driving everybody else's character.",
	  "horizoncode#functions" },

	{ "Script Node/Overridable", "",
	  "Lets a class derived from this one replace this event or function. It then "
	  "appears in the derived class's add menu as an override, and only the "
	  "derived version runs. The row shows only on a class asset — a level script "
	  "and the Game Instance are nobody's base class.",
	  "", "horizoncode#functions" },
	{ "Script Node/Event", "",
	  "Which event this handler answers. Where the graph has a fixed catalogue — "
	  "the level script's world events, the Game Instance's app events — it is "
	  "picked from the list; a class names its own instead. Two Event nodes may "
	  "not share a name, so one that is already handled is greyed out.",
	  "", "horizoncode#communication" },
	{ "Script Node/Name", "",
	  "What this function is called. Renaming it renames the Call and Return "
	  "nodes that named it, so the wiring survives. Calls resolve by name and "
	  "the first match wins, so a second function with the same name is dead "
	  "code that still looks live.",
	  "", "horizoncode#functions" },
	// The dialog raised after a rename that reaches beyond its own graph. Both
	// buttons are looked up under a fixed key: the first one's text counts the
	// hits, so it is built at run time and has no stable label to key on.
	{ "Rename Across Project/Rename in place", "Rename everywhere",
	  "Rewrites and SAVES the listed assets, so every call, read and handler goes "
	  "on naming the same member. Undo only reaches the graph you renamed it in.",
	  "", "horizoncode#functions" },
	{ "Rename Across Project/Leave the others alone", "Rename here only",
	  "Keeps the rename inside the graph you are editing. Everything listed goes "
	  "on naming the old one, which for a call means it now names nothing.",
	  "", "horizoncode#functions" },
	{ "Rename Across Project/Ask for it", "Ask the person editing it",
	  "Somebody else in the collaboration session is editing this graph, so the "
	  "rename cannot be written into it. This asks them to hand it over; once they "
	  "say yes it moves up to the list that will be renamed.",
	  "", "horizoncode#functions" },
	{ "Script Node/Access", "",
	  "Public functions can be called from outside the graph: from Lua and "
	  "Python, and through a Call Function (Ref) node on a reference to this "
	  "object. Private keeps the function inside the graph.",
	  "", "horizoncode#functions" },
	{ "Script Node/Function", "",
	  "Which of this graph's own functions the call runs. Only named functions "
	  "are offered — an unnamed one has no label to click. Picking one re-syncs "
	  "the call's pins with that function's inputs and results.",
	  "", "horizoncode#functions" },

	{ "HorizonCode Node/Value", "",
	  "The constant this literal node hands out. Nothing feeds it: it is typed "
	  "here and read by whatever its output pin is wired to. On an enum literal "
	  "the list holds the entries of the definition picked above it.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Node/Variable", "",
	  "Which variable the node reads or writes. Get Variable and Set Variable "
	  "choose from this graph's own variables plus the public ones a base class "
	  "brings, and a function-local only when the node itself sits in that "
	  "function's sub-graph; the node then takes that variable's type, and a wire "
	  "the pin can no longer carry is dropped. Get (Ref) and Set (Ref) name a "
	  "public variable on the object wired to Target instead, picked from the "
	  "Target Class above once that is known.",
	  "", "horizoncode#functions" },
	{ "HorizonCode Node/Function", "",
	  "Which public function to call on the object wired to Target. Once the "
	  "Target Class above is known the list holds that class's own functions, and "
	  "picking one mirrors its parameters and results onto the node. A name that "
	  "class does not have is shown as such rather than hidden, because that is "
	  "what a rename elsewhere leaves behind.",
	  "", "horizoncode#communication" },
	{ "HorizonCode Node/Target Class", "",
	  "Which class the object wired to Target is expected to be. Left on \"From "
	  "the wire\" it is read off whatever produces the reference — a Create "
	  "Object, a Cast, a typed object variable, Get Self — which is one place to "
	  "change instead of two. Naming it here is for the cases the wire cannot "
	  "answer, and it is also what lets renaming a member of that class find this "
	  "node instead of leaving it pointing at a name nothing has.",
	  "", "horizoncode#communication" },
	{ "HorizonCode Node/Struct", "",
	  "Which struct definition this node is bound to. Rebinding re-mirrors the "
	  "node's pins to the new definition's fields and carries the links over "
	  "where it can, because the shape of the node IS the definition.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Node/Enum", "",
	  "Which enum definition this node is bound to. The value list below it comes "
	  "from that definition, so picking a different one re-offers a different set "
	  "of entries.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Node/Field", "",
	  "Which member of the struct above this node reads or writes. The node's "
	  "value pin takes that member's type.",
	  "", "horizoncode#graphs" },
	{ "HorizonCode Node/Widget", "",
	  "Which UI Widget asset to instantiate. The node outputs the new widget's "
	  "id, which is what the rest of the graph then talks to it by.",
	  "", "ui#runtime" },
	{ "HorizonCode Node/Class", "",
	  "Which HorizonCode class to instantiate as a live object. The node outputs "
	  "a reference to it. Wire Location and Rotation to place it; left unwired it "
	  "keeps the placement the class was authored with.",
	  "", "horizoncode#hosts" },
	{ "HorizonCode Node/Cast to", "",
	  "What to try to read the incoming reference as — one of the engine's own "
	  "kinds, or one of the project's HorizonCode classes. The cast succeeds only "
	  "when the object really is that thing or derives from it, and the output is "
	  "valid on the Success branch alone.",
	  "", "horizoncode#hosts" },
	{ "Function Return/Function", "Return of",
	  "Which of this graph's functions this Return node belongs to. Picking one "
	  "mirrors that function's results onto the node, so its input pins are the "
	  "values the function promises to hand back.",
	  "", "horizoncode#functions" },
	{ "Node Parameter/Field", "Save Field",
	  "Which field of the project's savegame template this call reads or writes. "
	  "The list holds only the fields whose type this particular call can carry.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Scene", "Scene",
	  "Which scene this call loads, picked from the project rather than typed, so "
	  "a renamed or moved scene cannot leave a path behind that no longer points "
	  "anywhere.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Clip", "Clip",
	  "Which of the widget's animations this call plays or asks about, picked "
	  "from the ones it actually has — its own and the ones its embedded "
	  "components brought with them. A typed name that does not match plays "
	  "nothing and says nothing, which is the whole reason this is a list.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Element", "Element",
	  "Which element of this widget the call acts on, by the name it carries in "
	  "the Designer. Only named elements are offered: a name is what a graph can "
	  "hold on to, and an element without one is the asset's private business.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Name", "Name",
	  "Which element of this widget, by the name it carries in the Designer, or "
	  "on Call Widget Function which of its public functions. Only named elements "
	  "are offered: a name is what a graph can hold on to.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/List", "List",
	  "Which list this call drives. Only ListView elements are offered, because "
	  "a Set List Count pointed at a button is a call that cannot work.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Parent", "Parent",
	  "Which element the new child is placed under, by name.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Function", "Function",
	  "Which function to call. The list holds this widget's own public "
	  "functions; a function on a widget somebody else made cannot be listed "
	  "from here, so that one is typed.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Mode", "Mode",
	  "Light, Dark, or System. The third is a rule and not a colour: an "
	  "application set to System follows the desktop, and follows it again when "
	  "the desktop changes while it is running.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Button", "Button",
	  "Which gamepad button, in the names the platform layer uses. Picked "
	  "rather than typed, because a name that does not match is a button that "
	  "is simply never down.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Axis", "Axis",
	  "Which gamepad axis, in the names the platform layer uses. A name that "
	  "does not match reads zero for ever, and says nothing.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Class", "Class",
	  "Which HorizonCode class to spawn, from the ones in the project.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/Asset", "Asset",
	  "Which asset this call uses, from the ones in the project. Picked rather "
	  "than typed: a moved or renamed asset would otherwise leave a path behind "
	  "that points nowhere, and fails silently.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/WidgetAsset", "Widget Asset",
	  "Which widget to instantiate, from the ones in the project.",
	  "", "horizoncode#palette" },
	{ "Node Parameter/ThemeAsset", "Theme Asset",
	  "Which theme to switch to, from the ones in the project.",
	  "", "horizoncode#palette" },
	{ "HorizonCode Node/Type", "",
	  "The type of the external variable this node reads or writes, so the node's "
	  "value pin matches the variable on the other side. Changing it drops the "
	  "wire on that pin.",
	  "", "horizoncode#communication" },

	{ "HorizonCode Default Value/Pos", "Position",
	  "The position part of this Transform default.",
	  "", "horizoncode#functions" },
	{ "HorizonCode Default Value/Rot", "Rotation",
	  "The rotation part, in degrees per axis.",
	  "", "horizoncode#functions" },
	{ "HorizonCode Default Value/Scl", "Scale",
	  "The scale part. 1, 1, 1 is unscaled.",
	  "", "horizoncode#functions" },
	{ "HorizonCode Default Value/Reset", "Reset",
	  "Drops the value set here and follows the struct's own default for this "
	  "field again. It appears only while the field is overridden.",
	  "", "horizoncode#functions" },
	{ "HorizonCode Default Value/+ Add Slot", "Add Slot",
	  "Appends one more element to the list that seeds this container when it is "
	  "created. A new slot starts at the element type's zero, which for a "
	  "Transform means scale 1. The length is not fixed: Array Append, Insert and "
	  "Remove grow and shrink it the same way at run time.",
	  "", "horizoncode#functions" },

	{ "Class Components/Add Child", "Add Child",
	  "Adds a child entity under the selected one, with a Transform of its own. A "
	  "class is a real subtree rather than a flat list — a character carrying a "
	  "camera has it as a child — so what is selected decides where the new "
	  "entity lands.",
	  "", "scenes#components" },

	// The struct, enum and savegame-template editor. No topic: the manual has no
	// chapter about project types yet, and a link to a near-miss is worse than
	// none.
	{ "Type Editor/+ Add Entry", "Add Entry",
	  "Adds one named constant to this enum. It takes the next free value — one "
	  "past the highest already in the list, never below 0 — and both the name "
	  "and the number can be changed afterwards. Two entries sharing a name are "
	  "flagged in red, because the generated constants would be ambiguous. "
	  "Renaming an entry and saving keeps the old name as an alias (hover the "
	  "name to see it), so graphs and defaults that still spell it find the "
	  "entry; scripts that spell it in their source have to be updated by hand.",
	  "", "" },
	{ "Type Editor/+ Add Field", "Add Field",
	  "Adds one field to this struct or savegame template. Give it a type, "
	  "optionally a container, and a default. A duplicate field name is flagged "
	  "in red, and a struct whose fields lead back to itself refuses to save — "
	  "that cycle would never finish. Renaming a field and saving keeps the old "
	  "name as an alias (\"Formerly\" under the name), so savegames and graphs "
	  "written before the rename still load into it. Remove and re-add loses "
	  "them; rename instead.",
	  "", "" },
	{ "Type Editor/Set as Project Default", "Set as Project Default",
	  "Makes this savegame template the one a script gets when it creates a save "
	  "without naming a template. It is stored in the project, so it applies "
	  "project-wide; the template that already holds the role shows a note here "
	  "instead of the button.",
	  "", "" },

	// ── The collaboration window ─────────────────────────────────────────────
	// "Collaboration Session" rather than "Collaboration": the shorter name is
	// the viewport's lock banner and already owns keys.
	{ "Collaboration Session/Display name", "",
	  "The name everyone else in the session sees, stored with your picture so it "
	  "is set once instead of typed on every join. The identity is read when a "
	  "session starts, so changing it during one takes effect at the next join.",
	  "", "collaboration#presence" },
	{ "Collaboration Session/Auto", "Automatic colour",
	  "Lets the host give you a colour that is still free, instead of picking one "
	  "yourself. It is the only choice that can never collide, and the colour is "
	  "what marks your camera, your selection and your locks for the others.",
	  "", "collaboration#presence" },
	{ "Collaboration Session/Custom", "Custom colour",
	  "Picks a colour of your own. Nothing here is a promise: the host settles "
	  "collisions, so if somebody already had the colour you asked for you are "
	  "given a free one and the panel says so.",
	  "", "collaboration#presence" },
	{ "Collaboration Session/Port", "",
	  "The port guests connect to when you host. 0 lets the system pick a free "
	  "one. This is the session itself; the announcements that put it in other "
	  "people's lists go over a separate socket of their own.",
	  "", "collaboration#discovery" },
	{ "Collaboration Session/Open session", "",
	  "Starts hosting on the port above. The editor opens the port, generates a "
	  "session ID and a join code, and publishes where it can be reached, so a "
	  "guest needs those two values and never an address. Your open scene becomes "
	  "the session's scene.",
	  "", "collaboration#starting" },
	{ "Collaboration Session/Join code", "",
	  "The code the host gives you, and the only thing keeping strangers out of a "
	  "session they can otherwise see. It is never announced on the network and "
	  "is not kept between runs, so it is typed for each join.",
	  "", "collaboration#starting" },
	{ "Collaboration Session/Session ID", "",
	  "The host's session ID. It is looked up in the session directory, which "
	  "turns it into an address, so no IP address and no port are needed.",
	  "", "collaboration#starting" },
	{ "Collaboration Session/Join this session", "",
	  "Joins the session picked above, at the address it announced rather than "
	  "through the directory — a router usually refuses to let a machine reach "
	  "its own network by its public address. Your open scene is replaced by the "
	  "host's, so save anything you want to keep first.",
	  "", "collaboration#starting" },
	{ "Collaboration Session/Join", "",
	  "Connects to the session named by the ID and the code above; both are "
	  "required. Your open scene is replaced by the host's, so save anything you "
	  "want to keep first.",
	  "", "collaboration#starting" },
	{ "Collaboration Session/Enable and join", "",
	  "Agrees to this session's larger assets — meshes, textures and audio — and "
	  "dials the same host again. If there is no join left to retry the setting "
	  "is turned on anyway and the panel says to join again by hand. It is "
	  "remembered and applies to every session from then on; it can be turned off "
	  "again in Preferences while you are not in a session, and it can use "
	  "considerably more data than an ordinary session.",
	  "", "collaboration#bigassets" },
	{ "Collaboration Session/Approve", "",
	  "Lets this delete or rename go through, for everyone including you. Nothing "
	  "happens to the file until you say so. A row that says \"Delete folder\" "
	  "removes everything underneath it, with no trash and no undo.",
	  "", "collaboration#assets" },
	{ "Collaboration Session/Approve all", "",
	  "Answers a whole bundle at once: the files somebody selected and deleted or "
	  "renamed in one action, which arrive as one decision rather than twenty. "
	  "Open the row first to answer them one by one — \"all but that one\" is a "
	  "real answer.",
	  "", "collaboration#assets" },
	{ "Collaboration Session/Hand over", "",
	  "Gives the asset to whoever asked for it. Your lock is released and theirs "
	  "granted in one step, so no third person can take it in between. You keep "
	  "what you have already done; what you have open on it simply stops "
	  "accepting edits.",
	  "", "collaboration#locks" },
	{ "Collaboration Session/Leave session", "",
	  "Disconnects you and puts the panel back to the host-or-join form. As the "
	  "host it ends the session for everyone: the announcements stop, and the "
	  "port forward and the directory entry are given back rather than left "
	  "standing for people to click on.",
	  "", "collaboration#starting" },
	{ "Collaboration Session/Dismiss", "",
	  "Clears the failure above and puts the panel back to the host-or-join form. "
	  "It retries nothing: the attempt it is reporting has already ended.",
	  "", "collaboration#starting" },
	{ "Collaboration Session/Rejoin", "",
	  "Shown when the connection to the host dropped. Joins the same session again, "
	  "the same way you joined it the first time. The host then sends you the scene "
	  "and every file the session changed while you were away, so nothing you missed "
	  "stays missing. Changes you made here while you were disconnected are replaced "
	  "by the session's state.",
	  "", "collaboration#starting" },

	// ── The team (Preferences ▸ Team and Window ▸ Team, TeamView.cpp) ────────
	{ "Team/Team Server (host:port)", "",
	  "The team server: it keeps the team's members and passwords, shows who is "
	  "online and is where team sessions are announced. It is also the relay those "
	  "sessions run on, and the one sessions from the Collaboration window use. "
	  "Empty means peer to peer and no team. Port 7777 if none is given.",
	  "", "collaboration" },
	{ "Team/Team", "",
	  "The team's name on the server: 1-64 letters, digits, - or _. Everyone in "
	  "the team signs in with the same one.",
	  "", "collaboration" },
	{ "Team/Member", "",
	  "Your name in the team, as an admin created it (or as you created the team "
	  "with). Upper and lower case do not matter.",
	  "", "collaboration" },
	{ "Team/Password", "",
	  "Your team password. It is never written to disk: once you are signed in, "
	  "the team server hands this editor a session token instead, which is what "
	  "signs you in again after a restart.",
	  "", "collaboration" },
	{ "Team/Sign In", "",
	  "Signs in to the team server. Signed in, the others see you as online and "
	  "can invite you; the connection is kept and comes back on its own after a "
	  "dropped network. You stay signed in across restarts until you sign out, "
	  "change your password or are removed from the team.",
	  "", "collaboration" },
	{ "Team/Create Team", "",
	  "Creates a new team on the server with you as its first admin, and signs "
	  "you in. Refused when the name is taken.",
	  "", "collaboration" },
	{ "Team/Sign Out", "",
	  "Closes the connection to the team server: the others see you go offline "
	  "and a session you announced disappears from their list. This computer "
	  "forgets the saved sign-in and the server revokes it, so the next start "
	  "asks for the password. A collaboration session that is running carries on.",
	  "", "collaboration" },
	{ "Team/Sign Out Everywhere", "",
	  "Signs you out here and on every other computer that stays signed in as "
	  "you: the server revokes all of your saved sign-ins, and those editors ask "
	  "for the password again. For a computer you no longer have.",
	  "", "collaboration" },
	{ "Team/Invite", "",
	  "Invites this member to the session you are hosting. Their editor shows the "
	  "invitation and they join with one press. Only online members can be "
	  "invited.",
	  "", "collaboration" },
	{ "Team/Open Team Window", "",
	  "Opens Window > Team: the whole roster, sessions, and (for admins) adding "
	  "and removing members. The footer's list only invites.",
	  "", "collaboration" },
	{ "Team/Remove", "",
	  "Removes this member from the team (admins only). Asks once more first.",
	  "", "collaboration" },
	{ "Team/Confirm Remove", "",
	  "Removes the member for good: their editors are signed out and their name "
	  "and password are gone from the server.",
	  "", "collaboration" },
	{ "Team/Anyone in the Team May Join", "",
	  "On: every member sees the session and can join it without an invitation. "
	  "Off: only the members you invite can join. Can be changed while hosting.",
	  "", "collaboration" },
	{ "Team/Stop Hosting", "",
	  "Ends the session you host. Everyone in it is disconnected, and the team "
	  "stops seeing it.",
	  "", "collaboration" },
	{ "Team/Invite Again", "",
	  "Sends the invitation to your session again, for a member who missed or "
	  "dismissed the first one.",
	  "", "collaboration" },
	{ "Team/Host Session", "",
	  "Starts a collaboration session through the team server and announces it "
	  "to the team. Nobody needs an address or a join code: the session is found "
	  "by its announcement.",
	  "", "collaboration" },
	{ "Team/Join", "",
	  "Joins this member's session: through an invitation, or because the host "
	  "opened it to the whole team. The project is synced the way any "
	  "collaboration join syncs it.",
	  "", "collaboration" },
	{ "Team/Decline", "",
	  "Turns the invitation down; the host is told.",
	  "", "collaboration" },
	{ "Team/New Member", "",
	  "The name the new member signs in with (admins only).",
	  "", "collaboration" },
	{ "Team/Their Password", "",
	  "The new member's first password. Tell it to them yourself; they can change "
	  "it once signed in.",
	  "", "collaboration" },
	{ "Team/Admin", "",
	  "Admins can add and remove members. A team always keeps at least one.",
	  "", "collaboration" },
	{ "Team/Add Member", "",
	  "Adds the member to the team on the server. They can sign in right away.",
	  "", "collaboration" },
	{ "Team/Current Password", "",
	  "Your password as it is now — the server checks it before changing it.",
	  "", "collaboration" },
	{ "Team/New Password", "",
	  "The password you will sign in with from now on.",
	  "", "collaboration" },
	{ "Team/Change Password", "",
	  "Changes your team password on the server. This editor keeps its "
	  "connection; your other editors use the new one at their next sign-in.",
	  "", "collaboration" },
	{ "Team/Choose Picture...", "",
	  "Picks an image file (PNG, JPG, BMP, TGA, GIF) as your team picture. It is "
	  "cropped to a square and scaled to 64 pixels here, then kept by the team "
	  "server: every member sees it next to your name, on any computer you sign "
	  "in from.",
	  "", "collaboration" },
	{ "Team/Change Picture...", "",
	  "Picks another image file as your team picture. Cropped to a square and "
	  "scaled to 64 pixels; the team sees the new one right away.",
	  "", "collaboration" },
	{ "Team/Remove Picture", "",
	  "Removes your team picture from the server. The team sees your colour with "
	  "your initial instead.",
	  "", "collaboration" },
	{ "Team/Use Collaboration Profile", "",
	  "Copies the picture and colour you set in the Collaboration window to your "
	  "team profile, so you look the same in a session and in the team. Without a "
	  "picture there, the team picture is removed too.",
	  "", "collaboration" },
	{ "Team/None", "",
	  "No colour of your own: the team shows you in grey, and in a session the "
	  "host picks a free colour for you.",
	  "", "collaboration" },
	{ "Team/Custom", "Custom colour",
	  "Any colour, not just the presets. The team sees it shortly after you stop "
	  "changing it. Two members may have the same colour; in a session the host "
	  "gives one of them another if they collide.",
	  "", "collaboration" },

	{ "Session Participants/Block", "",
	  "Removes this person from the session and refuses them if they try to "
	  "rejoin. It asks first. The block lasts as long as this session — it does "
	  "not affect a session you open later, and it can be lifted again in the "
	  "blocked list below.",
	  "", "collaboration#overview" },
	{ "Session Participants/Allow", "",
	  "Lifts the block on someone you removed, so this session will have them "
	  "back. It does not reconnect them: they have to join again the way they did "
	  "the first time.",
	  "", "collaboration#overview" },
	{ "Block Participant/Block", "Block participant",
	  "Confirms it: the person is removed from the session, and a further attempt "
	  "to join is refused without you being asked again. The block lasts until "
	  "you close this session and can be lifted again from the participant list.",
	  "", "collaboration#overview" },

	// ── The Source Control window ────────────────────────────────────────────
	// "Source Control Panel", because "Source Control" is the Preferences page
	// that installs and configures git. Several of these carry no topic: the
	// shipped manual has no source-control chapter, and a link to a near-miss is
	// worse than none.
	{ "Source Control Panel/Recheck##git", "Recheck",
	  "Looks for git again, without restarting the editor. Press this after "
	  "installing git yourself; when it is found, the panel reads this project's "
	  "repository at once. An install started with Install Git does this by itself.",
	  "", "editor#preferences" },
	{ "Source Control Panel/New branch…", "New branch",
	  "Opens the branch dialog, starting from the current state of the project "
	  "rather than from a commit in the history. It is unavailable while a git "
	  "command is running, before the first commit exists, and for a guest in a "
	  "collaboration session, where the host manages source control.",
	  "", "" },
	{ "Source Control Panel/Tree view", "",
	  "Shows the changed files as a folder tree, with single-child folders folded "
	  "into one row. The choice is remembered between sessions.",
	  "", "" },
	{ "Source Control Panel/Flat list", "",
	  "Shows every changed file as one row carrying its full path from the "
	  "project root, instead of as a folder tree. The choice is remembered "
	  "between sessions.",
	  "", "" },
	{ "Source Control Panel/Open source-control settings…", "Open source-control settings",
	  "Opens Preferences \xe2\x96\xb8 Source Control, which owns the setup: initialising the "
	  "repository, the remote, the access token, auto-push and the fetch "
	  "schedule. This window only commits, pushes, pulls and shows the history.",
	  "", "editor#preferences" },
	{ "Source Control Panel/Set up in Project Settings…", "Set up in Project Settings",
	  "Opens the Project Settings page where a project folder is turned into a git "
	  "repository and a remote is added. Until it is one, this window has nothing "
	  "to show.",
	  "", "editor#preferences" },
	{ "Source Control Panel/Create branch from this commit…", "Create branch from this commit",
	  "Opens the branch dialog with this commit as the starting point rather than "
	  "the current state. Creating a branch only writes a reference, so it stays "
	  "available with uncommitted changes; it is SWITCHING to the new branch that "
	  "needs a clean project.",
	  "", "" },
	{ "Source Control Panel/Restore project to this commit…", "Restore project to this commit",
	  "Puts every file in the project folder back to how it was at this commit: "
	  "files added since are removed, changed files are reverted, deleted files "
	  "come back. Your history is kept, because the restore is recorded as a new "
	  "commit — so it can be undone by restoring to a later one. It needs a clean "
	  "project and is refused while anything is uncommitted.",
	  "", "" },
	{ "Source Control Panel/Switch to it right away", "",
	  "Checks the new branch out as soon as it is created. It needs a clean "
	  "project: with uncommitted changes the branch is still created, but this is "
	  "switched off and you move to it once you have committed.",
	  "", "" },
	{ "sc.commit", "Commit",
	  "Records a commit with the message above. With files ticked it commits exactly "
	  "those, and the button says how many; with nothing ticked it commits every "
	  "changed file, as it always did. It stays unavailable without a message, with "
	  "nothing changed, and while a conflict is unresolved — a commit that keeps "
	  "conflict markers preserves the mess for good. With auto-push on, the commit "
	  "goes to the remote as it is made.",
	  "", "" },
	{ "sc.commit.more", "More ways to commit",
	  "Commit and push in one step, commit everything even though some files are "
	  "ticked, or fold what is staged into the last commit.",
	  "", "" },
	{ "Team Sync/Open Team Settings", "",
	  "Opens Preferences, Team, where you sign in to the team this project "
	  "belongs to.",
	  "", "collaboration" },
	{ "Team Sync/Sync Now", "",
	  "Sends every change in the project folder that the team server does not have "
	  "yet, and fetches what the others saved. Every save in the editor does this "
	  "by itself a second later; the button is for files changed outside the "
	  "editor (a script edited in an IDE, a texture exported from a paint program).",
	  "", "" },
	{ "Team Sync/Take the Team's Versions", "",
	  "This copy has never synced with the team server, and the files listed differ "
	  "from the team's. Replaces each of them with the team's version. Your copies "
	  "are not uploaded: pick this for an old copy of the project.",
	  "", "" },
	{ "Team Sync/Keep Mine and Merge", "",
	  "Uploads the listed files as your changes. The server merges each with the "
	  "team's version: scenes by entity and settings by key keep both sides where "
	  "they differ in different places; where both changed the same thing, and for "
	  "graphs and binary assets, your version wins and the team's is kept on the "
	  "server's horizon-conflicts branch.",
	  "", "" },
	{ "Team Sync/Branch", "",
	  "Which version of the project you work on: the project itself (main) or one of its branches. "
	  "Switching makes your folder exactly that version; it waits until your changes are on the team server. "
	  "Only you switch; the others stay where they are.",
	  "", "" },
	{ "Team Sync/Create Branch", "",
	  "Makes a branch of the project as it is now on the team server and switches you to it. Your saves then "
	  "go to the branch until you merge it back.",
	  "", "" },
	{ "Team Sync/Merge into Project", "",
	  "Switches you back to the project and has the team server apply everything the branch changed since it "
	  "was made, merged with what changed meanwhile like any save. Where both changed the same thing, the "
	  "branch's version wins and the other is kept to resolve.",
	  "", "" },
	{ "Team Sync/Resolve", "",
	  "Opens this conflict: your version and the one in the project side by side, and you pick or merge.",
	  "", "" },
	{ "Team Sync/Restore", "",
	  "Puts the whole project back to this revision and saves that for the team as a new revision. "
	  "Nothing in the history is lost; the state from before can be restored the same way.",
	  "", "" },
	{ "Team Sync/Cancel", "",
	  "Leaves everything as it is.",
	  "", "" },
	{ "Team Sync/Pick", "",
	  "Which side this changed block keeps: Yours (your save that lost), Theirs (what the project has now) or Both (yours, then theirs).",
	  "", "" },
	{ "Team Sync/All Yours", "",
	  "Takes your side for every changed block.",
	  "", "" },
	{ "Team Sync/All Theirs", "",
	  "Takes the project's side for every changed block, as it is now.",
	  "", "" },
	{ "Team Sync/Use This Result", "",
	  "Writes the merged file into the project and saves it for the team. Only when the result is still valid "
	  "(a scene or settings file must stay JSON).",
	  "", "" },
	{ "Team Sync/Keep Theirs", "",
	  "Keeps the project's version as it is and closes the conflict. Your version stays on the team server.",
	  "", "" },
	{ "Team Sync/Use Yours", "",
	  "Puts your version back into the project and saves it for the team; theirs stays on the team server.",
	  "", "" },
	{ "Team Sync/Use the Team Server...", "",
	  "Lets the team server you are signed in to keep this project's history instead of git. "
	  "Every save then goes there and is merged with the others' saves; nothing is committed, "
	  "pulled or pushed by hand. Asks for the project's name on the server first.",
	  "", "" },
	{ "Team Sync/Switch to the Team Server", "",
	  "Writes the switch into Config/ProjectSettings.json (everyone who gets the project switches "
	  "with it) and starts syncing. If the project does not exist on the server yet, a team admin "
	  "creates it with this copy from the view that follows.",
	  "", "" },
	{ "Team Sync/Switch Back to Git...", "",
	  "Stops sending this project's saves to the team server and uses the local git repository "
	  "again. Not while a collaboration session is running.",
	  "", "" },
	{ "Team Sync/Switch to Git", "",
	  "Writes the switch back into Config/ProjectSettings.json. The local repository picks up where "
	  "it stopped; the team server keeps the history it has.",
	  "", "" },
	{ "Team Sync/Create Project on Team Server", "",
	  "Team admins only. Creates this project on the team server and uploads the "
	  "project folder as its first revision. From then on every member's saves go "
	  "through the server, which merges them.",
	  "", "" },
	{ "Team Sync/Open My Version", "",
	  "Somebody's later save won over yours for this file. Downloads your version "
	  "from the team server into Saved/TeamSync/Lost/ and shows that folder; the "
	  "project keeps the winning version. To bring yours back, copy it over the "
	  "project's file and save.",
	  "", "" },
	{ "Source Control Panel/Commit & Push", "",
	  "Commits (the ticked files, or everything when none is ticked) and pushes the "
	  "branch to the remote straight away. If the push fails the commit stays; "
	  "the message says so.",
	  "", "" },
	{ "Source Control Panel/Commit everything (stage all first)", "",
	  "Stages every changed file and commits them all, ignoring which ones are "
	  "ticked. For the moment you ticked a few files and then decided you wanted "
	  "the lot after all.",
	  "", "" },
	{ "Source Control Panel/Amend last commit", "",
	  "Rewrites the last commit: the ticked files are added to it and, if you "
	  "typed a message, it replaces the old one. Only offered while that commit has "
	  "not been pushed, because rewriting one the server already has would hurt "
	  "everyone who pulled it.",
	  "", "" },
	{ "sc.row.stage", "Stage",
	  "Tick to include this file in the next commit. Ticked files are committed "
	  "alone; leave all unticked to commit everything.",
	  "", "" },
	{ "sc.row.unstage", "Unstage",
	  "Untick to take this file out of the next commit. The file itself is not "
	  "touched; it moves back to Changes.",
	  "", "" },
	{ "sc.row.discard", "Discard changes",
	  "Throws away your edits to this file and puts it back to how the last commit "
	  "has it. Asks first, because the edits are not in any commit and cannot be "
	  "brought back.",
	  "", "" },
	{ "sc.row.delete", "Delete new file",
	  "Deletes this file from the project folder. It is not in any commit yet, so "
	  "there is no getting it back. Asks first.",
	  "", "" },
	{ "sc.row.reveal", "Show in Content Browser",
	  "Opens the Content Browser at this file and selects it. Double-clicking the "
	  "row does the same.",
	  "", "" },
	{ "sc.row.mine", "Keep mine",
	  "Resolves the conflict with the version from the branch you are on and "
	  "stages the file. The other side's edits to it are dropped.",
	  "", "" },
	{ "sc.row.theirs", "Take theirs",
	  "Resolves the conflict with the incoming version and stages the file. Your "
	  "edits to it are dropped.",
	  "", "" },
	{ "sc.stage_all", "Stage all",
	  "Ticks every file in this group (only the ones the filter shows).",
	  "", "" },
	{ "sc.unstage_all", "Unstage all",
	  "Unticks every staged file (only the ones the filter shows). Nothing on "
	  "disk changes.",
	  "", "" },
	{ "sc.discard_all", "Discard all",
	  "Throws away your edits to every file in this group (only the ones the filter "
	  "shows) after asking. Not undoable.",
	  "", "" },
	{ "sc.delete_all", "Delete all",
	  "Deletes every new file in this group (only the ones the filter shows) from "
	  "the project folder after asking. They are in no commit, so not undoable.",
	  "", "" },
	{ "sc.filter", "Filter by type",
	  "Shows only one kind of asset in the list below: scenes, materials, "
	  "textures, meshes, code, audio. The number is how many changed files there "
	  "are of that kind.",
	  "", "" },
	{ "Source Control Panel/Switch", "",
	  "Checks this branch out and replaces the files in the project folder with "
	  "its contents. With uncommitted changes it asks whether to stash them or "
	  "carry them over.",
	  "", "" },
	{ "Source Control Panel/Check out", "",
	  "Creates a local branch that follows this one on the server and switches to "
	  "it. With uncommitted changes it asks whether to stash them or carry them "
	  "over.",
	  "", "" },
	{ "Source Control Panel/Bring back stashed changes", "",
	  "Re-applies the most recent stash and removes it from the list. If it "
	  "conflicts with the current files, git keeps the stash and the conflicts "
	  "show up under Changes.",
	  "", "" },
	{ "Source Control Panel/Manage branches…", "",
	  "Opens the Branches tab: every branch on this computer, the ones that only "
	  "exist on the server, and any stashed changes.",
	  "", "" },
	{ "Source Control Panel/Carry them over", "",
	  "Switches branch and takes your uncommitted changes along. This works only "
	  "when the other branch has not changed the same files; otherwise git refuses "
	  "and nothing moves.",
	  "", "" },
	{ "Source Control Panel/Stash & switch", "",
	  "Puts all uncommitted changes (new files included) in a stash, switches to a "
	  "clean project on the other branch, and keeps the stash for you to bring "
	  "back from the Branches tab.",
	  "", "" },

	// ── The startup dialog for a missing git ─────────────────────────────────
	// Under the Preferences page's scope on purpose: the dialog and that page
	// state the same facts about the same machine, and its remedy buttons are
	// drawn by helpers the page calls too. "Save Identity" is already an entry
	// there and is deliberately not repeated here.
	{ "Source Control/Recheck", "",
	  "Looks for git and Git LFS again, without restarting the editor. This is "
	  "what to press once an install has finished elsewhere.",
	  "", "editor#preferences" },
	// The git remedy (GitMissingDialog::drawGitInstallRemedy) opens this scope
	// itself, so these three hold in the dialog, Preferences, the clone dialog
	// and the Source Control panel alike.
	{ "Source Control/Install Git", "Install Git",
	  "Installs git with this machine's own installer: winget on Windows, Homebrew "
	  "or Apple's Command Line Tools on macOS, the distribution's package manager "
	  "on Linux. It runs in the background, but in plain sight: the installer's "
	  "output appears below the button, and Windows, macOS or Linux may ask for "
	  "permission or a password on the way. When git runs afterwards, the editor "
	  "looks again by itself and source control picks up where it was.",
	  "", "editor#preferences" },
	{ "Source Control/Copy Install Command", "Copy the install command",
	  "Puts the command shown above on the clipboard, to run in your own "
	  "terminal. This is the way when the editor cannot install git itself, for "
	  "example on Linux without a graphical password prompt. For Git LFS it is "
	  "the Git LFS command. Press Recheck afterwards; no restart is needed.",
	  "", "editor#preferences" },
	{ "Source Control/Download Page", "Download Page",
	  "Opens git's download page for this system in a browser, for installing it "
	  "by hand. On Windows without winget this is the Git for Windows installer, "
	  "which brings Git LFS along. For Git LFS alone it opens git-lfs.com.",
	  "", "editor#preferences" },
	{ "Source Control/Install Git LFS", "Install Git LFS",
	  "Installs Git LFS the same way: winget on Windows, Homebrew on macOS, the "
	  "distribution's package manager on Linux. Git LFS is what keeps meshes, "
	  "textures and audio out of the repository's own history, so a clone does not "
	  "drag down every version of every asset. Where the editor cannot install it "
	  "(Apple's Command Line Tools have no LFS), the command to run yourself is "
	  "shown instead.",
	  "", "editor#preferences" },

	// ── The issue reporter ───────────────────────────────────────────────────
	{ "Report Issue/Attach the engine log", "",
	  "Adds recent log lines to the report. They travel inside the issue text, "
	  "and filing directly also uploads the complete log file as a secret gist "
	  "and links it. A browser link cannot carry a file, so on that route the "
	  "rest has to be dragged in by hand.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Warnings & errors", "",
	  "Attaches only the lines logged as a warning or an error. Few lines survive "
	  "the length limit of a browser link, so which ones they are matters more "
	  "than how many. It is the default whenever anything was logged as a problem "
	  "this run.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Everything", "",
	  "Attaches the tail of the whole log rather than the problems alone. It is "
	  "the right choice for a bug that never logged a word — wrong pixels, a "
	  "frozen gizmo — where a filtered log would be empty.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Show Log File", "",
	  "Opens the folder the engine log sits in, so the file can be dragged into "
	  "an issue in the browser. It is the complete log; what the report carries "
	  "is only the tail of it.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Copy Log Path", "",
	  "Puts the full path of the log file on the clipboard, for opening it in "
	  "something else or pasting it into a message.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Sign in with GitHub...", "Sign in with GitHub",
	  "Signs the editor in to GitHub with a code you approve in your browser, "
	  "right here in this dialog. Afterwards the issue can be filed directly "
	  "under your account and the whole log uploaded. The sign-in stays for "
	  "source control too.",
	  "", "editor#github" },
	{ "Report Issue/Create a token", "",
	  "Opens GitHub's personal access token page. A token with issues and gist "
	  "access is what lets the editor file the report and upload the whole log "
	  "for you; it is used once and never stored.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/File on GitHub", "",
	  "Files the issue from here, under your own GitHub account. With the log "
	  "attached it also uploads the log file as a secret gist and links it. It "
	  "needs a title, because GitHub rejects an issue without one, and either an "
	  "account the credential helper already holds or a token in the field above.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Open in Browser", "",
	  "Opens the pre-filled issue form on GitHub instead of filing it from here, "
	  "so nothing is sent until you submit it there. It needs no account. A link "
	  "can only carry so much: if the report does not fit, the full text is put "
	  "on your clipboard to paste over the form.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Copy Report", "",
	  "Puts the whole report on the clipboard — the title, what you wrote, your "
	  "engine version and this machine, and the log lines you chose — for sending "
	  "it somewhere other than GitHub.",
	  "", "advanced#diagnostics" },
	{ "Report Issue/Open Issue", "",
	  "Opens the issue that has just been filed in your browser. Its address is "
	  "shown above and stays there until this dialog is closed.",
	  "", "advanced#diagnostics" },
	{ "Self-Update/Download", "",
	  "Fetches the new version for this platform into a staging folder and "
	  "checks its size and SHA-256 against the server's list. Nothing is "
	  "installed yet, and the editor keeps running as it is.",
	  "", "editor#menus" },
	{ "Self-Update/Restart to Update", "",
	  "Closes the editor, swaps in the downloaded version and starts it again "
	  "with the same project. Unsaved changes are asked about first, exactly as "
	  "when quitting; Cancel there keeps everything as it is. If the new version "
	  "fails to start, the old one is put back.",
	  "", "editor#menus" },
	{ "Self-Update/Check Again", "",
	  "Asks the update server once more, for instance after a release was "
	  "published while this window was open.",
	  "", "editor#menus" },
	{ "Report Issue/Copy Link", "",
	  "Puts the address of the issue that has just been filed on the clipboard. "
	  "The report itself is already on GitHub; this is only the way back to it.",
	  "", "advanced#diagnostics" },

	// ── Windows and panels ───────────────────────────────────────────────────
	{ "panel.console", "Console",
	  "Everything the engine logged this session — warnings, errors, script "
	  "output. The first place to look when something did not happen.",
	  "Ctrl+`", "advanced#diagnostics" },
	{ "panel.profiler", "Performance Profiler",
	  "Where the frame time goes: a live CPU and GPU readout, and captures that "
	  "break a single frame down pass by pass.",
	  "F9", "editor#profiler" },
	{ "panel.environment", "Environment",
	  "Adds or removes the scene's Sky and Weather entities. Their settings then "
	  "live in the Details panel like any other component.",
	  "", "editor#environment-window" },
	{ "panel.collab", "Collaboration",
	  "Host or join a live editing session: several people in one scene, with "
	  "locks so two of you cannot edit the same thing at once.",
	  "", "collaboration#overview" },
	{ "panel.team", "Team",
	  "Your team on the team server: members and who is online, the sessions "
	  "they host, invitations. Signing in is in Preferences » Team or right here.",
	  "", "collaboration" },
	{ "panel.source-control", "Source Control",
	  "Git for the whole project, large assets included: what has changed, what to "
	  "commit, and what the rest of the team has pushed.",
	  "", "editor#layout" },
	{ "panel.notifications", "Notifications",
	  "Things that happened without you doing them — a failed sync, a peer's "
	  "change that could not be applied. It keeps them until you have read them.",
	  "", "editor#notifications" },
	{ "panel.quick-settings", "Quick Settings",
	  "The engine settings you pinned, at hand. In Landscape mode this becomes the "
	  "terrain brush instead.",
	  "", "editor#layout" },
	{ "panel.play-report", "Play Session Report",
	  "What happened during the play session that just ended: how long it ran, "
	  "what it logged, what went wrong.",
	  "", "editor#play-mode" },

	// ── Build and export ─────────────────────────────────────────────────────
	{ "export.profile", "Export Profile",
	  "A saved set of export settings — platform, packing, encryption — so a "
	  "release build is one click and always the same one.",
	  "", "export#profiles" },
	{ "export.platform", "Target Platform",
	  "Which system the packaged game is built for. Cross-building needs that "
	  "platform's toolchain installed.",
	  "", "export#platforms" },
	{ "export.encryption", "Encryption",
	  "Encrypts the packed archive so shipped assets cannot simply be unpacked.",
	  "", "export#encryption" },
	{ "export.incremental", "Incremental Packing",
	  "Repacks only what changed since the last export, which turns a coffee break "
	  "back into a few seconds.",
	  "", "export#incremental" },
	};

	// ── Topics that are about a PANEL ────────────────────────────────────────
	// Only real windows: a topic about a concept has nowhere to point, and a
	// "Show me" that opens the wrong thing is worse than none. The window names
	// are the ImGui ones — the stable id after "###" where a panel has one.
	constexpr PanelTopic kPanelTopics[] = {
		{ "editor#viewport",           "Scene",               "" },
		{ "editor#play-mode",          "Scene",               "" },
		{ "editor#landscape-mode",     "Quick Settings",      "" },
		{ "editor#outliner",           "World Outliner",      "" },
		{ "editor#details",            "Details",             "" },
		{ "editor#content-browser",    "Content Browser",     "" },
		{ "editor#engine-content",     "Content Browser",     "" },
		{ "editor#profiler",           "Performance Profiler","Window » Performance Profiler" },
		{ "editor#environment-window", "Environment",         "Window » Environment" },
		{ "editor#layout",             "Scene",               "" },
		{ "advanced#diagnostics",      "Console",             "Window » Console" },
		{ "collaboration#overview",    "Collaboration",       "Window » Collaboration" },
		{ "collaboration#starting",    "Collaboration",       "Window » Collaboration" },
		{ "scenes#terrain",            "Quick Settings",      "" },
		{ "scenes#components",         "Details",             "" },
		{ "systems#physics",           "Details",             "" },
	};

	// ── Which page of the reference an entry lands on ────────────────────────
	// Longest prefix wins. The component scopes all fold into one page — a
	// reader looking up "Mass" is in the Details panel whichever component it
	// belongs to, and the component's own name becomes the group inside the
	// page, which is exactly how the panel is arranged.
	constexpr Area kAreas[] = {
		// ── Interface ────────────────────────────────────────────────────────
		{ "viewport.", "editor-interface", "Editor Interface", "Scene viewport" },
		{ "outliner.", "editor-interface", "Editor Interface", "World Outliner" },
		{ "content.",  "editor-interface", "Editor Interface", "Content Browser" },
		{ "details.",  "editor-interface", "Editor Interface", "Details panel" },
		{ "Prefab Instance/", "editor-interface", "Editor Interface", "Details panel" },
		{ "Add Component/",   "editor-interface", "Editor Interface", "Details panel" },
		{ "panel.",    "editor-interface", "Editor Interface", "Panels and windows" },
		{ "hub.",      "editor-interface", "Editor Interface", "Project Hub" },
		// The menu bar, one rule per menu — the scope a menu pushes IS its name,
		// so an entry is keyed "File/Save All" and needs nothing at the call
		// site but the wrapper.
		{ "File/",   "editor-interface", "Editor Interface", "File menu" },
		{ "Edit/",   "editor-interface", "Editor Interface", "Edit menu" },
		{ "Entity/", "editor-interface", "Editor Interface", "Entity menu" },
		{ "Assets/", "editor-interface", "Editor Interface", "Assets menu" },
		{ "Play/",   "editor-interface", "Editor Interface", "Play menu" },
		{ "Build/",  "editor-interface", "Editor Interface", "Build menu" },
		{ "View/",   "editor-interface", "Editor Interface", "View menu" },
		{ "Window/", "editor-interface", "Editor Interface", "Window menu" },
		{ "Help/",   "editor-interface", "Editor Interface", "Help menu" },
		// The panels whose controls are looked up by label within the panel.
		{ "World Outliner/",   "editor-interface", "Editor Interface", "World Outliner" },
		{ "Content Browser/",  "editor-interface", "Editor Interface", "Content Browser" },
		{ "Texture Viewer/",   "editor-interface", "Editor Interface", "Texture viewer" },
		// Raised from the Content Browser (and File ▸ Import Asset), so it is
		// read under the same heading.
		{ "Texture Color Space/", "editor-interface", "Editor Interface", "Content Browser" },
		// The target-folder dialog of "Import to Project...", raised from the same
		// context menu.
		{ "Import to Project/", "editor-interface", "Editor Interface", "Content Browser" },
		{ "Generate LODs/",     "editor-interface", "Editor Interface", "Content Browser" },
		{ "New Asset/",        "editor-interface", "Editor Interface", "Creating assets" },
		{ "Console/",          "editor-interface", "Editor Interface", "Console" },
		{ "Audio Mixer/",      "editor-interface", "Editor Interface", "Audio Mixer" },
		{ "Undo History/",     "editor-interface", "Editor Interface", "Undo History" },
		{ "Watch/",            "editor-interface", "Editor Interface", "Watch" },
		{ "Stamp Heightmap/",  "editor-interface", "Editor Interface", "Stamp Heightmap" },
		{ "Task Board/",       "editor-interface", "Editor Interface", "Task Board" },
		{ "Planner/",          "editor-interface", "Editor Interface", "Planner" },
		{ "Notifications/",    "editor-interface", "Editor Interface", "Notifications" },
		{ "Play Report/",      "editor-interface", "Editor Interface", "Play Session Report" },
		{ "Project Hub/",      "editor-interface", "Editor Interface", "Project Hub" },
		{ "Documentation/",    "editor-interface", "Editor Interface", "Documentation reader" },
		{ "Tutorial/",         "editor-interface", "Editor Interface", "Interactive tutorial" },
		{ "Collaboration/",    "editor-interface", "Editor Interface", "Collaboration" },
		{ "Source Root/",      "editor-interface", "Editor Interface", "Source root" },
		{ "New Entity/",       "editor-interface", "Editor Interface", "Creating entities" },
		// The Play menu's join dialog. Under the Play menu's group, because
		// that is where a reader met it, even though the modal is drawn
		// elsewhere.
		{ "Join Session/",     "editor-interface", "Editor Interface", "Play menu" },
		{ "About/",            "editor-interface", "Editor Interface", "Help menu" },
		{ "Viewport Options/", "editor-interface", "Editor Interface", "Viewport options" },
		{ "Viewport View/",    "editor-interface", "Editor Interface", "View presets" },
		{ "Viewport View Mode/", "editor-interface", "Editor Interface", "View modes" },
		{ "Viewport Show/",      "editor-interface", "Editor Interface", "Show flags" },
		{ "Viewport Menu/",      "editor-interface", "Editor Interface", "The viewport's right-click menu" },
		{ "Secondary Viewport/", "editor-interface", "Editor Interface", "Secondary scene viewports" },
		{ "secondary-viewport.", "editor-interface", "Editor Interface", "Secondary scene viewports" },
		// ── The Details panel's components ───────────────────────────────────
		{ "Component/", "editor-components", "Component Reference", "The components" },
		// ── Settings ─────────────────────────────────────────────────────────
		// One rule per category of the Preferences window, so the reference page
		// is split the way the window is: the group heading a reader sees here is
		// the SeparatorText they see there. The plain "Preferences/" rule stays
		// underneath as the fallback — longest prefix wins, so a categorised key
		// takes its category's rule and anything else (the footer's Restore
		// Defaults) still lands on the page.
		{ "Preferences/Display/",             "editor-settings", "Settings Reference", "Display" },
		{ "Preferences/Post-Processing/",     "editor-settings", "Settings Reference", "Post-Processing" },
		{ "Preferences/Global Illumination/", "editor-settings", "Settings Reference", "Global Illumination" },
		{ "Preferences/Effects/",             "editor-settings", "Settings Reference", "Effects" },
		{ "Preferences/Team/",                "editor-settings", "Settings Reference", "Team" },
		// Above the bare "Preferences/" fallback like the rest — without its own
		// rule these three would land under the "Preferences" heading instead of
		// their own, which is the silent kind of wrong: the entry exists, F1
		// works, and it opens the wrong section.
		{ "Preferences/Remote Control/",      "editor-settings", "Settings Reference", "Remote Control" },
		{ "Preferences/Viewport/",            "editor-settings", "Settings Reference", "Viewport" },
		{ "Preferences/Input/",               "editor-settings", "Settings Reference", "Input" },
		{ "Preferences/Appearance/",          "editor-settings", "Settings Reference", "Appearance" },
		{ "Preferences/Content Browser/",     "editor-settings", "Settings Reference", "Content Browser" },
		{ "Preferences/Autosave/",            "editor-settings", "Settings Reference", "Autosave" },
		{ "Preferences/Feedback/",            "editor-settings", "Settings Reference", "Feedback" },
		{ "Preferences/","editor-settings", "Settings Reference", "Preferences" },
		{ "settings.",       "editor-settings", "Settings Reference", "Preferences" },
		{ "Source Control/", "editor-settings", "Settings Reference", "Source control setup" },
		{ "Tool Status/",    "editor-settings", "Settings Reference", "Tool status" },
		{ "Hardware/",       "editor-settings", "Settings Reference", "Hardware" },
		// The palette's element types get their own section of the UI chapter:
		// "what can I put on a page" is the first question somebody has, and it
		// deserves a list rather than being scattered through the designer's
		// controls.
		{ "UI Palette/",     "editor-ui", "UI Designer", "The elements" },
		// The Project Settings tab — the pages that edit the PROJECT rather than
		// the editor, one section per page so the reference is split the way
		// the tab's rail is.
		{ "Project General/",  "editor-settings", "Settings Reference", "Project: general" },
		{ "Project Graphics/", "editor-settings", "Settings Reference", "Project: graphics" },
		{ "Input/",            "editor-settings", "Settings Reference", "Project: input" },
		{ "Viewport Quality/", "editor-settings", "Settings Reference", "Viewport" },
		{ "Anti-Cheat/",      "editor-settings", "Settings Reference", "Project: anti-cheat" },
		{ "Multiplayer/",      "editor-settings", "Settings Reference", "Project: multiplayer" },
		{ "Render Defaults/",  "editor-settings", "Settings Reference", "Project: render defaults" },
		{ "Quality/",          "editor-settings", "Settings Reference", "Project: quality" },
		{ "Shadows/",          "editor-settings", "Settings Reference", "Project: shadows" },
		{ "Virtual Texture/",  "editor-settings", "Settings Reference", "Project: virtual texture" },
		{ "Physics/",         "editor-settings", "Settings Reference", "Project: physics" },
		{ "Audio Buses/",      "editor-settings", "Settings Reference", "Project: audio buses" },
		{ "Permissions/",    "editor-settings", "Settings Reference", "Project permissions" },
		{ "Fonts/",          "editor-settings", "Settings Reference", "Project fonts" },
		{ "Application/",    "editor-settings", "Settings Reference", "The application" },
		{ "Collision Layers/", "editor-settings", "Settings Reference", "Collision layers" },
		{ "Tool Setup/",      "editor-settings", "Settings Reference", "Build tools" },
		// The recovery dialog is the autosave's other half, so its three
		// buttons are listed under the setting that produces the copy.
		{ "Scene Recovery/",  "editor-settings", "Settings Reference", "Autosave" },
		{ "Asset Recovery/",  "editor-settings", "Settings Reference", "Autosave" },
		{ "Graph Appearance/", "editor-settings", "Settings Reference", "Graph appearance" },
		{ "Widgets/",          "editor-settings", "Settings Reference", "Widgets" },
		{ "Shortcuts/",        "editor-settings", "Settings Reference", "Shortcuts" },
		{ "shortcuts.",        "editor-settings", "Settings Reference", "Shortcuts" },
		// ── The asset editors ────────────────────────────────────────────────
		{ "material.",           "editor-materials", "Material Editor", "Material graph" },
		{ "Material Node/",      "editor-materials", "Material Editor", "Values on a node" },
		{ "Material Graph/",     "editor-materials", "Material Editor", "The graph canvas" },
		{ "Material Parameter/", "editor-materials", "Material Editor", "Parameters" },
		{ "Material Settings/",  "editor-materials", "Material Editor", "Material settings" },
		{ "Material Preview/",   "editor-materials", "Material Editor", "The preview" },
		{ "Material Function/",  "editor-materials", "Material Editor", "Function interface" },
		{ "ui.",             "editor-ui", "UI Designer", "Widget designer" },
		{ "String Table Editor/", "editor-ui", "UI Designer", "String tables" },
		{ "UI Hierarchy/",   "editor-ui", "UI Designer", "The hierarchy" },
		{ "Canvas/",         "editor-ui", "UI Designer", "The canvas" },
		{ "UI Widget/",      "editor-ui", "UI Designer", "Widget properties" },
		{ "UI Graph/",       "editor-ui", "UI Designer", "Widget logic" },
		{ "UI Theme Preview/", "editor-ui", "UI Designer", "Previewing a theme" },
		{ "UI State Preview/", "editor-ui", "UI Designer", "Previewing a state" },
		{ "UI Widget Effects/", "editor-ui", "UI Designer", "State effects" },
		{ "UI Widget Bindings/", "editor-ui", "UI Designer", "Bindings" },
		{ "UI Align/",       "editor-ui", "UI Designer", "Lining widgets up" },
		{ "UI Timeline/",    "editor-ui", "UI Designer", "The timeline" },
		{ "UI Graph Node/",  "editor-ui", "UI Designer", "Nodes in the graph" },
		{ "UI Variable/",    "editor-ui", "UI Designer", "Graph variables" },
		{ "input.",         "editor-input", "Input Reference", "Input assets" },
		{ "Input Action/",  "editor-input", "Input Reference", "Actions and bindings" },
		{ "hc.",                         "editor-horizoncode", "HorizonCode Editor", "Graph editing" },
		{ "Script Graph/",               "editor-horizoncode", "HorizonCode Editor", "Script graphs" },
		{ "HorizonCode Graph/",          "editor-horizoncode", "HorizonCode Editor", "Comments and reroutes" },
		{ "Script Variable/",            "editor-horizoncode", "HorizonCode Editor", "Graph variables" },
		{ "Extract on Destruct/",        "editor-horizoncode", "HorizonCode Editor", "Extract on Destruct" },
		{ "Script Node/",                "editor-horizoncode", "HorizonCode Editor", "Nodes in a script graph" },
		{ "HorizonCode Event/",          "editor-horizoncode", "HorizonCode Editor", "Declared events" },
		{ "HorizonCode Node/",           "editor-horizoncode", "HorizonCode Editor", "Nodes in any graph" },
		{ "HorizonCode Default Value/",  "editor-horizoncode", "HorizonCode Editor", "Default values" },
		{ "Function Return/",            "editor-horizoncode", "HorizonCode Editor", "Nodes in any graph" },
		{ "Rename Across Project/",      "editor-horizoncode", "HorizonCode Editor", "Renaming a member" },
		{ "Node Parameter/",             "editor-horizoncode", "HorizonCode Editor", "Nodes in any graph" },
		{ "Class Components/",           "editor-horizoncode", "HorizonCode Editor", "Class components" },
		{ "Type Editor/",                "editor-horizoncode", "HorizonCode Editor", "Struct, enum and savegame types" },
		{ "Theme Editor/",               "editor-ui", "UI Designer", "Theme" },
		{ "Theme Styles/",               "editor-ui", "UI Designer", "Theme styles" },
		{ "terrain.",             "editor-landscape", "Landscape Tools", "Terrain brush" },
		{ "env.",                 "editor-landscape", "Landscape Tools", "Environment window" },
		{ "New Landscape/",       "editor-landscape", "Landscape Tools", "Creating a landscape" },
		{ "Landscape/",           "editor-landscape", "Landscape Tools", "Sculpting and painting" },
		{ "Spline Tool/",         "editor-landscape", "Landscape Tools", "Drawing splines" },
		{ "Environment Window/",  "editor-landscape", "Landscape Tools", "Environment window" },
		{ "anim.",                      "editor-animation", "Animation Editors", "Animator" },
		{ "State Machine/",             "editor-animation", "Animation Editors", "State machine" },
		{ "State Machine Transitions/", "editor-animation", "Animation Editors", "Transitions" },
		{ "State Machine Parameters/",  "editor-animation", "Animation Editors", "Parameters" },
		{ "Sync Graph/",                "editor-animation", "Animation Editors", "Sync graph" },
		{ "Audio Editor/",              "editor-animation", "Animation Editors", "Audio editor" },
		{ "Mesh Viewer/",               "editor-animation", "Animation Editors", "Mesh viewer" },
		{ "Notify Timeline/",           "editor-animation", "Animation Editors", "Notify timeline" },
		{ "Bone Mask Editor/",          "editor-animation", "Animation Editors", "Bone mask editor" },
		{ "Camera Shake Editor/",       "editor-animation", "Animation Editors", "Camera shake editor" },
		{ "Blend Space Editor/",        "editor-animation", "Animation Editors", "Blend space editor" },
		{ "Sequencer/",                 "editor-animation", "Animation Editors", "Sequencer" },
		{ "sequencer.",                 "editor-animation", "Animation Editors", "Sequencer" },
		{ "Cinematic/",                 "editor-animation", "Animation Editors", "Cinematic" },
		{ "cinematic.",                 "editor-animation", "Animation Editors", "Cinematic" },
		// ── Build, diagnose, collaborate ─────────────────────────────────────
		{ "export.",       "editor-export", "Export & Diagnostics", "Export" },
		{ "profiler.",     "editor-export", "Export & Diagnostics", "Profiler" },
		{ "Export/",       "editor-export", "Export & Diagnostics", "Export dialog" },
		{ "Build Window/", "editor-export", "Export & Diagnostics", "Build window" },
		{ "Profiler/",     "editor-export", "Export & Diagnostics", "Profiler" },
		{ "collab.",   "editor-collab",    "Collaboration & Source Control", "Collaboration" },
		{ "sc.",                    "editor-collab", "Collaboration & Source Control", "Source control" },
		{ "Collaboration Session/", "editor-collab", "Collaboration & Source Control", "Collaboration window" },
		{ "Team/",                  "editor-collab", "Collaboration & Source Control", "Team" },
		{ "Session Participants/",  "editor-collab", "Collaboration & Source Control", "Participants" },
		{ "Block Participant/",     "editor-collab", "Collaboration & Source Control", "Participants" },
		{ "Source Control Panel/",  "editor-collab", "Collaboration & Source Control", "Source control" },
		// The Source Control window when the team server keeps the history.
		{ "Team Sync/",             "editor-collab", "Collaboration & Source Control", "Source control" },
		// The reload question after a pull changed the open scene's file.
		{ "Scene Changed/",         "editor-collab", "Collaboration & Source Control", "Scene changed on disk" },
		// The bug reporter is neither collaboration nor source control: it
		// attaches the engine log and files an issue, which is diagnostics.
		{ "Report Issue/",          "editor-export", "Export & Diagnostics", "Report an issue" },
		// Help ▸ Check for Updates: diagnostics' neighbour in the Help menu.
		{ "Self-Update/",           "editor-export", "Export & Diagnostics", "Updating the editor" },
	};

	// Every component scope maps to the component page, with the component as
	// the group. Listed rather than pattern-matched: a scope is a display name,
	// and "does this string contain a slash" is not a statement about the
	// editor.
	constexpr const char* kComponentScopes[] = {
		"Transform", "Transform 2D", "Mesh", "Skeletal Mesh", "Material", "Light",
		"Decal", "Rope", "Spline", "Trail", "Water Obstacle", "Rigid Body", "Collider", "Joint", "Character Controller", "Movement",
		"Replication",
		"Camera", "Camera Rig", "Script", "Terrain", "Tile Landscape", "Landscape Stamp", "Foliage", "Nav Mesh",
		"Nav Agent", "Audio Source", "Audio Listener", "Animator", "Animator Blend",
		"Animator State Machine", "Root Motion", "Animation Layers",
		"Inverse Kinematics",
		"Property Animator", "Sequence Player", "Particle System",
		"Save State", "Streaming", "Mobility", "Tags", "LOD", "Environment", "Weather", "UI Canvas", "UI Element",
		"UI Text", "UI Image", "UI Button", "World Widget",
	};

	// The current section, as a stack. A vector rather than one string because
	// panels nest (a component inside the Details panel inside a tab) and an
	// unwound scope has to restore what was there, not clear it.
	std::vector<const char*>& scopes()
	{
		static std::vector<const char*> s;
		return s;
	}

	// The visible part of an ImGui label: everything before "##".
	std::string_view visible(std::string_view label)
	{
		const std::size_t hash = label.find("##");
		return hash == std::string_view::npos ? label : label.substr(0, hash);
	}
} // namespace

const Entry* findKey(std::string_view key)
{
	if (key.empty()) return nullptr;
	// Hashed, not walked. The walk was a string_view per entry — a strlen over
	// each of the ~1 300 keys — and the toolbar alone asks twice per cell every
	// frame: 12 % of the editor's main-thread CPU in the performance audit
	// (docs/perf-audit/step3-cpu-memory-deep-dive-2026-09-27.md, 3.2).
	// try_emplace keeps the FIRST entry for a key, which is what the walk
	// returned, so a duplicate cannot quietly change which tooltip wins.
	static const std::unordered_map<std::string_view, const Entry*> s_index = [] {
		std::unordered_map<std::string_view, const Entry*> m;
		m.reserve(std::size(kEntries));
		for (const Entry& e : kEntries) m.try_emplace(e.key, &e);
		return m;
	}();
	const auto it = s_index.find(key);
	return it == s_index.end() ? nullptr : it->second;
}

const Entry* find(std::string_view label)
{
	if (label.empty()) return nullptr;
	const std::string_view vis = visible(label);

	// Most specific first: the label EXACTLY as written, "##" suffix included.
	// That suffix is the only thing telling two rows apart when a component has
	// a "Density" for its clouds and another for its fog.
	const std::vector<const char*>& stack = scopes();
	if (!stack.empty() && stack.back() && stack.back()[0])
	{
		// One buffer, reused: "<scope>/" stays and only the label behind it is
		// swapped, so a lookup allocates nothing once the buffer has grown to
		// the longest key it has seen. thread_local rather than static so a
		// lookup from anywhere but the UI thread cannot scribble over it.
		thread_local std::string scoped;
		scoped.assign(stack.back());
		scoped += '/';
		const std::size_t prefix = scoped.size();
		scoped.append(label);
		if (const Entry* e = findKey(scoped)) return e;
		if (vis.size() != label.size())
		{
			scoped.resize(prefix);
			scoped.append(vis);
			if (const Entry* e = findKey(scoped)) return e;
		}
	}
	if (const Entry* e = findKey(label)) return e;
	return findKey(vis);
}

Scope::Scope(const char* name) { scopes().push_back(name ? name : ""); }
Scope::~Scope() { if (!scopes().empty()) scopes().pop_back(); }

void setScope(const char* name)
{
	// Silently ignored with no Scope open. That is deliberate: the Details panel
	// also runs this path in its two SILENT modes (collect the component names,
	// remove one) where nothing is drawn and no scope was pushed, and neither
	// wants a special case at the call site.
	if (!scopes().empty()) scopes().back() = name ? name : "";
}

const char* currentScope()
{
	const std::vector<const char*>& s = scopes();
	return (s.empty() || !s.back()) ? "" : s.back();
}

std::string shortcutLabel(std::string_view shortcut)
{
	std::string out(shortcut);
#ifdef __APPLE__
	// The editor accepts Ctrl and Cmd interchangeably everywhere (KeyCtrl ||
	// KeySuper), so this is not a different binding — it is the key a Mac
	// keyboard actually has under the user's thumb.
	for (std::size_t p = out.find("Ctrl"); p != std::string::npos;
	     p = out.find("Ctrl", p + 3))
		out.replace(p, 4, "Cmd");
#endif
	return out;
}

const PanelTopic* panelForTopic(std::string_view topic)
{
	if (topic.empty()) return nullptr;
	for (const PanelTopic& p : kPanelTopics)
		if (topic == p.topic) return &p;

	// A section with no mapping of its own falls back to its page's, so a topic
	// somewhere in the editor manual still points at the editor.
	const std::size_t hash = topic.find('#');
	if (hash == std::string_view::npos) return nullptr;
	const std::string_view page = topic.substr(0, hash);
	for (const PanelTopic& p : kPanelTopics)
	{
		const std::string_view t(p.topic);
		const std::size_t h = t.find('#');
		if (h != std::string_view::npos && t.substr(0, h) == page && t.substr(h + 1) == page)
			return &p;
	}
	return nullptr;
}

const Area* areaOf(std::string_view key)
{
	// Longest matching prefix, so a specific rule can sit in front of a general
	// one without depending on the order they were written in.
	const Area* best = nullptr;
	std::size_t bestLen = 0;
	for (const Area& a : kAreas)
	{
		const std::string_view p(a.prefix);
		if (key.size() >= p.size() && key.substr(0, p.size()) == p && p.size() > bestLen)
		{
			best = &a;
			bestLen = p.size();
		}
	}
	if (best) return best;

	// A component's own rows ("Rigid Body/Mass"): the scope names the component,
	// which is both the page's group and how the Details panel is arranged.
	//
	// The rows are built ONCE, in full, and never appended to afterwards — the
	// first version grew the vector per component and handed out pointers into
	// it, so the next component to be looked up reallocated the storage and
	// every pointer returned so far became a dangling one. It crashed in the
	// test that walks all of them, which is the only place that looks up enough
	// of them to reallocate.
	static const std::vector<Area> s_components = [] {
		std::vector<Area> v;
		v.reserve(std::size(kComponentScopes));
		for (const char* c : kComponentScopes)
			v.push_back({ c, "editor-components", "Component Reference", c });
		return v;
	}();

	const std::size_t slash = key.find('/');
	if (slash != std::string_view::npos)
	{
		const std::string_view scope = key.substr(0, slash);
		for (const Area& a : s_components)
			if (scope == a.group) return &a;
	}
	return nullptr;
}

std::string referenceTopic(std::string_view key)
{
	const Area* a = areaOf(key);
	if (!a) return {};
	// The key IS the anchor: it is already unique, already stable, and already
	// what the call site names. Only the slash has to go — it separates page
	// from section in a topic.
	std::string anchor(key);
	std::replace(anchor.begin(), anchor.end(), '/', '.');
	return std::string(a->page) + "#" + anchor;
}

int          entryCount()          { return static_cast<int>(std::size(kEntries)); }
const Entry& entryAt(int i)        { return kEntries[i]; }
int          areaCount()           { return static_cast<int>(std::size(kAreas)); }
const Area&  areaAt(int i)         { return kAreas[i]; }
int          panelTopicCount()     { return static_cast<int>(std::size(kPanelTopics)); }
const PanelTopic& panelTopicAt(int i) { return kPanelTopics[i]; }

} // namespace HE::Ed::Help
