#pragma once
#include <entt/entt.hpp>
#include <glm/vec3.hpp>
#include <string>
#include <unordered_map>
#include <HorizonCode/HorizonCode.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include "Components/NameComponent.h"
#include "Components/HierarchyComponent.h"
#include "Components/EntityIdComponent.h"
#include <UIWidget/WidgetManager.h>

namespace HE { class LandscapeRuntime; }

using Entity = entt::entity;

class HorizonWorld {
public:
	HorizonWorld();
	~HorizonWorld() = default;
	// The id index below listens to this world's own registry through delegates
	// that point back at `this`: a copy would share them and a move would leave
	// them pointing at the world it came from. Neither was ever possible (the
	// registry and the script runtime are not copyable); now it is also said.
	HorizonWorld(const HorizonWorld&)            = delete;
	HorizonWorld& operator=(const HorizonWorld&) = delete;
	HorizonWorld(HorizonWorld&&)                 = delete;
	HorizonWorld& operator=(HorizonWorld&&)      = delete;

	Entity rootEntity() const { return m_rootEntity; }

	Entity createEntity(const std::string& name = "Entity");

	// ── Stable entity identity ───────────────────────────────────────────────
	// Every entity carries an EntityIdComponent minted at creation. These are the
	// accessors for it; see the component header for why handles are not enough.
	//
	// A default-constructed UUID (both halves zero) means "no id", which only
	// happens for an invalid handle — generate() never produces it, since it
	// always sets the RFC 4122 version and variant bits.
	HE::UUID entityId(Entity entity) const;
	// The entity carrying `id`, or entt::null. O(1): the world keeps an index of
	// every EntityIdComponent, fed by the registry's own signals (construct,
	// update, destroy) rather than by its callers, so it holds however the id got
	// there — createEntity, setEntityId, a scene load, a collab peer's blob, a test
	// that emplaces the component itself. That makes it cheap enough for the
	// per-frame lookups (rope, camera rig, IK, joints, sequencer) and for asking
	// "is this id taken" once per entity of a cell that is being loaded.
	//
	// The one thing it cannot see is a write straight into the component
	// (`registry.get<EntityIdComponent>(e).id = x`): that fires no signal. Write
	// through setEntityId, or registry.patch / replace / emplace_or_replace, which do.
	// Two entities holding one id (a damaged merge) both stay findable: the lookup
	// answers with one of them, and with the other once that one is gone.
	Entity   findByEntityId(const HE::UUID& id) const;
	// Moves whenever any entity's id is set, replaced or removed — fed by the
	// same signals as the index above, so with the same reach. For a cache of
	// "no entity has an id like this" (CollabController's net-id misses): it
	// stays valid exactly as long as this number does.
	uint64_t entityIdRevision() const { return m_entityIdRevision; }
	// Replace an entity's identity. Used by scene loading to restore the value
	// from the file — deliberately NOT used by prefab instantiation, which keeps
	// the freshly minted id so one prefab inserted twice yields two identities.
	void     setEntityId(Entity entity, const HE::UUID& id);
	// Destroys the entity and its entire subtree.
	void   destroyEntity(Entity entity);
	void   renameEntity(Entity entity, const std::string& newName);

	// Moves `entity` under `newParent`. Fails (returns false) when the move
	// would create a cycle, target the root itself, or parent is invalid.
	bool   reparentEntity(Entity entity, Entity newParent);
	// ── Sibling order ────────────────────────────────────────────────────────
	// HierarchyComponent::children IS the order the Outliner lists a parent's
	// children in, and the order they are written to the scene file in; until
	// now the only thing that decided it was creation order (reparentEntity
	// appends). These two edit it in place. Both mark the hierarchy dirty and
	// return whether anything moved.
	//   moveChild: shift `entity` `delta` places among its siblings (-1 = one
	//   up, +1 = one down), clamped at the ends. False for the root, a built-in
	//   or an entity with no parent.
	//   sortChildrenByName: this parent's DIRECT children, A→Z by name, case-
	//   insensitively; ties keep their order. Deeper levels are untouched —
	//   what the user asked to sort is the list under one row.
	bool   moveChild(Entity entity, int delta);
	//   placeNextTo: `entity` becomes a sibling of `target`, directly before it
	//   (or after, `after = true`) — a drop on the edge of an Outliner row.
	//   Reparents when the parents differ. False (nothing changed) for the
	//   root, a built-in, an entity dropped next to itself, a target with no
	//   parent, or a move that would make a cycle.
	bool   placeNextTo(Entity entity, Entity target, bool after);
	bool   sortChildrenByName(Entity parent);
	// Destroys every entity except the root (used by scene load / play-mode
	// restore).
	void   clear();
	// True when `ancestor` appears on `entity`'s parent chain (or is equal).
	bool   isAncestorOf(Entity ancestor, Entity entity) const;

	// ── Floating origin (Thema 153) ──────────────────────────────────────────
	// Where this world's 0,0,0 sits in the absolute world, in metres. Double, so
	// a game hundreds of kilometres out still adds up exactly. Zero until
	// HE::shiftWorldOrigin (FloatingOrigin.h) moves the world back towards the
	// camera; transforms, bodies and particles are all relative to it, so the
	// absolute position of a root child is its position plus this. clear() puts
	// it back at zero.
	const glm::dvec3& origin() const { return m_origin; }
	void setOrigin(const glm::dvec3& origin) { m_origin = origin; }

	// ── World-scale landscape (Thema 326) ────────────────────────────────────
	// The application's HE::LandscapeRuntime, if the scene streams one (null otherwise); not owned,
	// not touched by clear() — the application sets it once per frame (GameApplication/EditorApplication),
	// whatever HorizonWorld clear() does to the rest. The render extractor reads it to put the resident
	// tiles' height clipmap into RenderWorld::heightfields.
	const HE::LandscapeRuntime* landscapeRuntime() const { return m_landscapeRuntime; }
	void setLandscapeRuntime(const HE::LandscapeRuntime* runtime) { m_landscapeRuntime = runtime; }

	// ── Cell streaming (Thema 153) ───────────────────────────────────────────
	// The scene file's "cells" object, kept verbatim (HE::CellManifest reads it):
	// a scene split by scripts/split_scene_cells.py loads its cells by distance
	// in the game (HE::CellStreamer). Empty for a scene without cells. Written
	// back when the scene is saved; clear() drops it.
	const std::string& cellManifestJson() const { return m_cellManifestJson; }
	void setCellManifestJson(std::string json) { m_cellManifestJson = std::move(json); }
	// The "streaming" object of a scene file that IS a streaming cell (HE::CellSplit
	// writes it into every cell, HE::CellStreamer reads it off the parsed file): its
	// format version, which tells the game the ids in the file are stable and are to
	// be kept on load. Carried by the world for the same reason as the manifest above:
	// the export packs every project scene by loading it into a world and saving that
	// to memory, and a key the world does not hold is gone from the pak — the shipped
	// game would then load every cell with fresh ids. Empty for a scene that is not a
	// cell. Written back when the scene is saved; clear() drops it. An additive load
	// never sets it: a cell grafted into the game's world is not the game's world.
	const std::string& cellHeadJson() const { return m_cellHeadJson; }
	void setCellHeadJson(std::string json) { m_cellHeadJson = std::move(json); }

	bool isHierarchyDirty()  const { return m_hierarchyDirty; }
	void clearHierarchyDirty()     { m_hierarchyDirty = false; }
	void markHierarchyDirty()      { m_hierarchyDirty = true;  }

	// ── Structure epoch (Thema 164, for Thema 162) ───────────────────────────
	// ONE counter that moves whenever the SET of entities, their PARENTS or the
	// ORDER of siblings changes: createEntity, destroyEntity, reparentEntity,
	// moveChild, placeNextTo, sortChildrenByName, clear, and the scene loaders after
	// they rebuilt the links. Whoever caches what a walk of the world produced (the
	// extractor's per-frame copy, a retained render world) compares the number it saw
	// with this one: equal means the walk would find the same entities in the same
	// places, different means it would not. A cell streamed in or out
	// (HE::CellStreamer) moves it, so it is also how a cache learns that a load
	// happened between two reads that were meant to see one world.
	//
	// What it does NOT cover, on purpose: component VALUES (a moved transform, a
	// changed material), and a component added to or removed from a live entity (a
	// script can give an existing entity a mesh). A cache that needs those has to
	// watch them itself. It is also not markHierarchyDirty(): that one is set by hand
	// by the loaders and the editor and cleared by the Outliner, so it cannot answer
	// "did anything change since I last looked" for a second reader.
	//
	// Not zero-initialised for a reason: a fresh world starts at 1, so a cache that
	// initialises its remembered value to 0 never matches by accident.
	uint64_t structureEpoch() const { return m_structureEpoch; }
	// For code that rewires the hierarchy itself rather than through the methods
	// above (the scene loaders' rebuildHierarchy, an additive load grafting its
	// roots). Costs one increment.
	void     noteStructureChanged() { ++m_structureEpoch; }

	// Built-in entities (the root and the environment sun/moon lights) cannot be
	// deleted or have arbitrary components managed; they belong to the World.
	bool isBuiltin(Entity entity) const;
	// Ensures the hidden, built-in sun + moon directional lights exist as children
	// of the Sky entity (creating them if missing) — or, when the scene has no Sky
	// entity, destroys any stray lights. Idempotent; called from addSky() and after
	// scene load (the lights are never serialised, so they are recreated). Also
	// repairs scenes that accumulated ORDINARY "Sun"/"Moon" copies under the Sky
	// (see the .cpp) by adopting one per role and deleting the rest.
	void ensureEnvironmentLights();
	// Copies the Sky's authored sun/moon colour + brightness onto the built-in
	// lights' LightComponent so the component data matches the Sky panel instead of
	// showing a stale default. Cheap; call it once per frame alongside the
	// environment push (the renderer reads the environment directly either way).
	void syncEnvironmentLights();
	// Logs a warning when the scene carries more than one Sky or Weather entity.
	// The extras are inert (every consumer takes the first), but they are authored
	// data — the user removes them in the Outliner, the engine does not guess.
	void warnOnDuplicateEnvironmentEntities() const;
	// Deletes engine-generated entities that a scene file should never have
	// contained: the single landscape's chunks and water sheets, which came back
	// from disk as plain mesh entities. Called by the scene loader.
	void purgeOrphanedGeneratedEntities();

	// ── Sky & Weather scene entities ───────────────────────────────────────────
	// Sky (EnvironmentComponent) and Weather (WeatherComponent) are ordinary,
	// deletable scene entities — added/removed via the editor's Environment window
	// (View menu) and visible in the Outliner. There is at most one of each. A bare
	// world has neither: the Game/Simulation project templates seed them, everything
	// else starts empty.
	//   * environmentEntity() / weatherEntity(): the entity carrying the component,
	//     or entt::null when the scene has none (scans the registry).
	//   * addSky() creates the "Sky" entity (+ the built-in sun/moon child lights)
	//     if absent and returns it; removeSky() destroys it (and its lights).
	//     addWeather()/removeWeather() do the same for the "Weather" entity.
	Entity environmentEntity() const;
	Entity weatherEntity() const;
	Entity addSky();
	void   removeSky();
	Entity addWeather();
	void   removeWeather();
	// Legacy scenes serialised Environment/Weather on the World root; move them onto
	// dedicated "Sky"/"Weather" entities so every scene uses the same model. Called
	// by the scene loader after applying components. No-op when nothing is on root.
	void   migrateLegacyRootEnvironment();

	// Template helpers — must stay in header
	void addComponent(Entity entity, auto&& component)
	{
		m_registry.emplace<std::decay_t<decltype(component)>>(entity, std::forward<decltype(component)>(component));
	}
	bool hasComponent(Entity entity, auto&& componentType)
	{
		return m_registry.all_of<std::decay_t<decltype(componentType)>>(entity);
	}
	void removeComponent(Entity entity, auto&& componentType)
	{
		m_registry.remove<std::decay_t<decltype(componentType)>>(entity);
	}

	entt::registry& registry() { return m_registry; }

	// Live UI widgets (UMG-style) — NOT entities; they exist outside the scene
	// graph and render directly. By default a world owns its widgets (clear()
	// drops them: PIE stop / scene load discards play-created widgets). The game
	// injects an APP-LEVEL WidgetManager (setWidgetManager) so the GameInstance's
	// UI lives above any single world and survives scene switches; an external WM
	// is never cleared by the world.
	WidgetManager& widgets() { return m_widgetsPtr ? *m_widgetsPtr : m_ownWidgets; }
	void setWidgetManager(WidgetManager* wm)
	{ m_widgetsPtr = wm; if (m_widgetsPtr) m_widgetsPtr->setRuntime(&scripts());
	  else m_ownWidgets.setRuntime(&scripts()); }

	// The central HorizonCode interpreter widgets and the level script run on.
	// By default a world owns its own, but the application injects an app-wide
	// runtime (setScriptRuntime, right after construction) so the GameInstance
	// and its state survive scene switches and can be referenced from any scene.
	HorizonCode::Runtime&       scripts()       { return m_scriptsPtr ? *m_scriptsPtr : m_ownScripts; }
	const HorizonCode::Runtime& scripts() const { return m_scriptsPtr ? *m_scriptsPtr : m_ownScripts; }
	void setScriptRuntime(HorizonCode::Runtime* r)
	{ m_scriptsPtr = r; widgets().setRuntime(&scripts()); }

	// ── Level script ─────────────────────────────────────────────────────────
	// One HorizonCode graph per level (like Unreal's Level Blueprint): intrinsic
	// to the scene, authored in the Level Script editor, serialized with the
	// scene. It reacts to world events — "OnLevelLoaded" fires once when the
	// level starts (play-in-editor / game runtime), "OnLevelUnloaded" once when
	// it ends. Not tied to any entity; holds its own persistent variable store.
	HorizonCode::Graph&       levelScript()       { return m_levelScript; }
	const HorizonCode::Graph& levelScript() const { return m_levelScript; }
	// JSON accessors used by the scene serializer (empty when the graph has no
	// nodes, so empty level scripts don't clutter the scene file).
	std::string levelScriptJson() const;
	void        setLevelScriptJson(const std::string& json);
	// The scene's compiled-class key ("level:<uuid>", levelScriptKeyForUuid).
	// Set by the game runtime after loading a packed scene; when the process's
	// CompiledClassTable has an entry for it, fireLevelLoaded runs the COMPILED
	// level script instead of interpreting m_levelScript. Empty (loose-scene
	// dev runs, a scene that was never saved) → always interpreted, and the
	// instance is registered under kUnkeyedLevelScript instead.
	void setLevelScriptKey(std::string key) { m_levelScriptKey = std::move(key); }
	const std::string& levelScriptKey() const { return m_levelScriptKey; }
	// The class key the level script runs under when nobody set one. NOT
	// empty, on purpose: the key is what the editor's trace files hits,
	// breakpoints and console→node reveals under (HcExecTrace::tabKeyFor maps
	// every "level:…" to the one Level Script tab), and an instance registered
	// under "" was invisible to all of it — a breakpoint set on the level
	// script never matched, its nodes never lit up. The compiled lookup is
	// still only tried for a key somebody set.
	static constexpr const char* kUnkeyedLevelScript = "level:untitled";

	// Run the level graph's "OnLevelLoaded" / "OnLevelUnloaded" events. Loaded
	// seeds the variable store from the graph defaults and marks the level
	// running; Unloaded is a no-op unless the level is running, so it fires
	// exactly once per load regardless of which teardown path triggers it
	// (PIE stop, scene switch, runtime shutdown). clear() calls Unloaded.
	void fireLevelLoaded();
	void fireLevelUnloaded();
	// The running level script's Tick. For native classes: Engine::World::LevelScript
	// has onTick and a new C++ level script comes with one. Beside EntityHost::tick.
	void tickLevelScript(float dt);
	bool isLevelRunning() const { return m_levelRunning; }
	// The running level script's instance, for events that address the level
	// after OnLevelLoaded (OnCheatDetected, plan §5.4). 0 while no level runs.
	HorizonCode::InstanceId levelScriptInstance() const
	{ return m_levelRunning ? m_levelInstance : 0; }
	// Live level-script variable store (seeded at load, mutated by Set nodes).
	// Read-only view for tooling/tests; backed by the runtime instance.
	const std::unordered_map<std::string, HorizonCode::Value>& levelVariables() const
	{ return scripts().variablesOf(m_levelInstance); }


private:
	// Destroy an entire subtree (children first), ignoring the built-in guard — the
	// caller has already vetted the top-level entity. Lets removeSky() take its
	// hidden sun/moon child lights down with it.
	void destroyRecursive(Entity entity);

	// Force-create the core component pools so they belong to this module, not a
	// hot-loaded native game-logic dylib (which would dangle them on unload). Called
	// once from the constructor. See the .cpp for the full rationale.
	void reserveComponentStorage();

	// ── The id index (findByEntityId) ─────────────────────────────────────────
	// Declared BEFORE m_registry on purpose: members go in reverse order, so the
	// registry is torn down while the index it still reports to is alive.
	//   m_idIndex    id → holder. A multimap because two holders of one id is a
	//                state a damaged scene can reach, and the second must not
	//                disappear from the index when the first one is destroyed.
	//   m_idIndexed  entity → the id it is indexed under. The update signal fires
	//                AFTER the write and carries only the new value, so the old
	//                key can only be found here.
	std::unordered_multimap<HE::UUID, Entity> m_idIndex;
	std::unordered_map<Entity, HE::UUID>      m_idIndexed;
	uint64_t                                  m_entityIdRevision = 1;
	// Connected to the registry's construct / update / destroy signals of
	// EntityIdComponent in the constructor.
	void onEntityIdSet(entt::registry& registry, Entity entity);
	void onEntityIdDestroyed(entt::registry& registry, Entity entity);
	void unindexEntityId(Entity entity);

	entt::registry m_registry;
	Entity         m_rootEntity     = entt::null;
	bool           m_hierarchyDirty = true;
	uint64_t       m_structureEpoch = 1;
	glm::dvec3     m_origin{ 0.0 };
	const HE::LandscapeRuntime* m_landscapeRuntime = nullptr;
	std::string    m_cellManifestJson;
	std::string    m_cellHeadJson;
	// Declared before the widget managers so it outlives them (they point at it).
	HorizonCode::Runtime  m_ownScripts;          // used unless an app runtime is injected
	HorizonCode::Runtime* m_scriptsPtr = nullptr;
	WidgetManager         m_ownWidgets;          // used unless an app-level WM is injected
	WidgetManager*        m_widgetsPtr = nullptr; // set → app-level UI (persists across worlds)

	// The level script's authored source graph (edited + serialized). At load a
	// copy is registered in m_scripts as m_levelInstance (the running instance).
	HorizonCode::Graph      m_levelScript;
	HorizonCode::InstanceId m_levelInstance = 0;
	bool                    m_levelRunning  = false;
	std::string             m_levelScriptKey;   // compiled lookup key (packaged builds)
};
