#pragma once
#include "Types/Defines.h"
#include "Types/UUID.h"
#include "Types/Enums.h"
#include "../SlotMap.h"
#include "Assets.h"
#include "ContentManager/DefaultAssets.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <unordered_set>
#include <vector>
#include <unordered_map>
#include "JobSystem/JobSystem.h"

// Forward-declares
template<typename T> class AssetRef;
namespace HAsset { class Reader; }
class HpakReader;

namespace HE {

// How a background load is planned in the job system (JobSystem.h). What a plain
// loadAssetAsync(path/uuid, callback) gets is exactly these defaults.
struct AsyncLoadOptions
{
	// Streaming is background work by default: it never queues ahead of a frame's
	// parallel_for helpers, and occupies at most the pool's Low cap of workers.
	// Something a user is actively waiting for (a preview) may ask for Normal.
	JobPriority priority = JobPriority::Low;
	// Lets the requester drop the load again — a zone unloaded, a level replaced,
	// a chunk the camera has left. Several requests for the same asset share ONE
	// job, so the job is dropped only once EVERY requester's token is cancelled;
	// a request without a token (the none token) keeps it alive for good.
	CancelToken cancel;
};

} // namespace HE

class HE_API ContentManager
{
public:
	// Defined in the .cpp: ContentManager owns std::unique_ptr<HpakReader> mounts,
	// so its special members must be instantiated where HpakReader is complete.
	ContentManager();
	explicit ContentManager(std::string contentPath);
	~ContentManager();

	HE::UUID loadAsset(const std::string& relativePath);
	bool unloadAsset(HE::UUID id);
	bool isLoaded(HE::UUID id) const;
	bool isLoaded(const std::string& relativePath) const;
	// The UUID a content-relative path already resolves to, or a zero UUID when
	// nothing here knows it. A pure LOOKUP: unlike loadAsset(path) — which
	// answers the same question for a resident asset but reads the disk for one
	// that is not — this never registers anything, so a caller asking "what is
	// this?" cannot accidentally load it. That is what lets the scripting API
	// unload or type-name an asset by the only handle a script has, its path.
	HE::UUID idForPath(const std::string& relativePath) const;
	// The other direction: the content-relative path ("Engine/…" for an engine
	// default) an asset UUID is known under, or empty when nothing here knows it.
	// The disk registry first (scanContentDirectory — every loose asset, loaded
	// or not), then what was loaded or saved since that scan, which only the
	// path index holds. Also a pure lookup; a linear scan over the loaded ones,
	// so a caller asking every frame caches the answer. For the editor's
	// task-board chips, which address an asset by UUID and jump to its file.
	// Whether an unloaded `id` can come back: a mounted pak supplies it, or the content walk found its file. False for
	// a runtime-registered asset (registerStaticMesh…), which exists in memory and nowhere else.
	// The non-blocking twins of resolveMaterialRef / resolveTextureRef: the asset when it is resident, else null with
	// an async load started. `pending` says whether it is on its way (false: no pak or file knows it, or its load
	// failed once; it is not asked again). For callers on the frame's path that can wait a frame.
	const MaterialAsset* peekMaterialRef(HE::UUID bakedId, const std::string& path, bool* pending = nullptr)
	{ return getMaterial(residentOrRequest(bakedId, path, pending)); }
	const TextureAsset*  peekTextureRef(HE::UUID bakedId, const std::string& path, bool* pending = nullptr)
	{ return getTexture(residentOrRequest(bakedId, path, pending)); }
	HE::UUID residentOrRequest(HE::UUID bakedId, const std::string& path, bool* pending = nullptr);
	bool canReload(HE::UUID id) const { return m_pakResidency.count(id) != 0 || m_diskRegistry.count(id) != 0; }
	// How big the asset's stored form is, without loading it: the pak entry's decoded size or the loose file's.
	// 0 when canReload(id) is false. Remembered until contentEpoch() moves, so it may be asked every frame. Main thread.
	uint64_t storedBytes(HE::UUID id) const;
	std::string pathForId(HE::UUID id) const
	{
		if (id == HE::UUID{}) return {};
		if (const auto d = m_diskRegistry.find(id); d != m_diskRegistry.end()) return d->second;
		for (const auto& [path, uuid] : m_pathToUUID)
			if (uuid == id) return path;
		return {};
	}
	// The UUIDs of every loose asset of THIS project — the registry plus what was
	// loaded or saved since the last scan, without the shipped "Engine/…"
	// defaults every project has. What a collaboration session compares on join
	// to tell two copies of one project from two projects that share a manifest
	// id, and what it resolves a peer's asset id against. Unordered; a pure
	// lookup that loads nothing.
	std::vector<HE::UUID> projectAssetIds() const
	{
		std::vector<HE::UUID> out;
		out.reserve(m_diskRegistry.size() + m_pathToUUID.size());
		const auto own = [](const std::string& p) { return p.rfind("Engine/", 0) != 0; };
		for (const auto& [id, path] : m_diskRegistry)
			if (own(path)) out.push_back(id);
		for (const auto& [path, id] : m_pathToUUID)
			if (own(path) && !m_diskRegistry.count(id)) out.push_back(id);
		return out;
	}
	bool saveAsset(RuntimeAsset& asset);
	// Re-reads the detail levels of a loaded static mesh from its file and registers
	// them — after a tool rewrote the file's levels (AutoLod::generate) — without
	// reloading the mesh itself. False when the mesh is not loaded or its file has
	// none (the old ones are then forgotten).
	bool refreshMeshLods(HE::UUID baseId);
	// The static mesh a detail level is kept inside (CHUNK_MLDI), or a zero UUID for
	// anything that is not such a level. Known once the base is loaded, or for a
	// loose file once the disk scan has read its level index.
	HE::UUID lodBaseOf(HE::UUID levelId) const
	{
		const auto it = m_lodBase.find(levelId);
		return it != m_lodBase.end() ? it->second : HE::UUID{};
	}
	// The same bytes saveAsset() would write, written to `fullPath` instead —
	// the editor's crash-recovery copy of an asset tab (AssetAutosave). It is a
	// COPY, not a save: no onAssetSaved notification (a collaboration session
	// must never publish a timer's snapshot as an edit), no path resolution,
	// and the asset's own file is not touched. An asset without a UUID gets one,
	// so META is never written without; the editor hands in a COPY of the live
	// asset, so this never changes the one the ContentManager holds.
	bool writeAssetTo(RuntimeAsset& asset, const std::string& fullPath) const;

	// A counter that moves whenever files may have appeared under the content
	// root: every successful saveAsset, every scanContentDirectory() (which the
	// editor runs after each content refresh — an import, a file copied in, a
	// pull, the periodic external-change poll) and every noteContentChanged().
	// For readers that
	// remember a path as "not there" so they do not retry it every frame
	// (RenderExtractor's section materials) and for the file index below: when
	// it moved, they forget and look once more. Never goes back, starts at 0.
	uint64_t contentEpoch() const { return m_contentEpoch; }
	void     noteContentChanged() { ++m_contentEpoch; }
	// A counter that moves whenever a static mesh or a material may have changed in memory: loaded,
	// registered, replaced, unloaded, or handed out writable (getStaticMeshMutable / getMaterialMutable).
	// RenderExtractor keeps the objects it built while this stands still (gpu-driven step 4).
	uint64_t meshMaterialRevision() const { return m_meshMaterialRevision; }

	// ── Loose-file index (the editor's asset pickers) ─────────────────────
	// One file on disk: its stem (what a picker shows), the path a reference
	// stores (content-relative, "Engine/<rest>" for the engine content root —
	// what loadAsset takes) and its size, the only thing a picker can say about
	// an asset's weight before loading it.
	struct AssetFileEntry
	{
		std::string   label;
		std::string   path;
		std::uint64_t bytes = 0;
	};
	using AssetFileList = std::shared_ptr<const std::vector<AssetFileEntry>>;

	// Every loose .hasset of `type`: the content root's first, then the engine
	// content root's, each in directory-walk order (a project override of an
	// engine asset is listed once per root). ONE header-only walk sorts every
	// file of both roots into its type, and the result stands until
	// contentEpoch() moves or a root changes. The editor used to walk both trees
	// and open every .hasset for each open dropdown, every frame — and the
	// widget palette, which is always open (EDT-901..1801).
	//
	// So it is as fresh as the last epoch bump, which is as fresh as the Content
	// Browser. Code that wrote files behind the manager's back and has to see
	// them NOW (a rename sweep, an export) calls noteContentChanged() first. The
	// list is a snapshot: it survives a rebuild and any loadAsset, so holding it
	// across a call that loads is fine. Main thread only (no locking), like
	// every other editor-facing query here.
	AssetFileList assetFiles(HE::AssetType type) const;
	// Every .hescene under the PROJECT root (the content root's parent) as a
	// project-relative path ("Content/Levels/A.hescene") — the key the exporter
	// packs a scene under. Sorted by path, bytes left 0; same cache rules.
	AssetFileList sceneFiles() const;

	// Fired after saveAsset() has written the file, with (relativePath, fullPath).
	// A pure notification: ContentManager knows nothing about who listens or why.
	// The editor uses it to publish authored-asset changes to a collaboration
	// session — which works uniformly for every asset type precisely because they
	// all funnel through this one write.
	void setOnAssetSaved(std::function<void(const std::string&, const std::string&)> fn)
	{
		m_onAssetSaved = std::move(fn);
	}

	// Fired on the main thread for every static mesh read from a file (or reloaded), before it is registered: it may complete the
	// asset, must not keep the reference and load nothing. The editor finds the meshes without a cluster DAG by it, and
	// gives them the kept one (ClusterDagUpgrade).
	void setOnStaticMeshLoaded(std::function<void(StaticMeshAsset&)> fn) { m_onStaticMeshLoaded = std::move(fn); }

	// Typed lookup of a loaded asset. Returns nullptr when the UUID is unknown
	// or refers to an asset of a different type.
	//
	// ── THE POINTER IS ONLY GOOD UNTIL THE NEXT LOAD ─────────────────────────
	// Assets live in a SlotMap, whose storage is a dense std::vector: registering
	// one (loadAsset of something not yet known, discoverAssets, importing,
	// saving a NEW asset, mounting a pak) can reallocate the pool and move every
	// asset in it, and unloading one swap-and-pops a DIFFERENT asset into the
	// freed slot. Every pointer these getters ever returned is invalid
	// afterwards — and so is any std::string, blob or json owned by the asset,
	// which is the half that gets missed: passing `a->path` as a const reference
	// into a function that loads leaves that reference dangling inside the call
	// it was handed to.
	//
	// So: copy what you need out of the asset before doing anything else, or
	// re-fetch by UUID after. Do not hold one of these across a call unless you
	// have checked that the callee cannot touch the content manager — several of
	// them do so several layers down (resolveClassAsset loads a class's whole
	// ancestor chain).
	const StaticMeshAsset*     getStaticMesh(HE::UUID id) const;
	const SkeletalMeshAsset*   getSkeletalMesh(HE::UUID id) const;
	// Mutable for the mesh editors' material slots: the loaded mesh IS the edit
	// buffer (same reasoning as getMaterialMutable), a slot assigned there is
	// what the renderer draws next frame, and saveAsset() persists it.
	StaticMeshAsset*           getStaticMeshMutable(HE::UUID id);
	// For a texture that is rewritten in place every frame (the landscape's trail clipmap): the caller edits `data` and
	// tells the renderer with IRenderer::InvalidateTexture, no new asset and no copy.
	TextureAsset*              getTextureMutable(HE::UUID id);

	// ── CPU pixel copies of uploaded textures (the shipped game's RAM) ──────────────────
	// A texture asset keeps its bytes (`data`) after the renderer has copied them into a GPU
	// texture, so a game holds every texture twice. Block-compressed bytes (ASTC/BC) are not
	// readable on the CPU anyway, so once a backend has uploaded them nothing needs them.
	// Off by default (the editor, the exporter and the tools read pixels); the game turns it on.
	void setReleaseCpuPixelsAfterUpload(bool on) { m_releaseCpuPixels = on; }
	// Called by a backend right after it uploaded `id`. Frees `data` of a block-compressed
	// texture that came out of a mounted pak (so the bytes can be read back) and that no CPU
	// code reads: not RGBA8 (terrain weights, trails, widgets read those) and not an array
	// without baked slice means (the GI landscape colours read those). True when freed.
	bool releaseCpuPixels(HE::UUID id);
	// Brings the bytes of a released texture back from the pak, for a second upload (the same
	// asset used as a UI image and a material texture, a cache that was flushed). Returns the
	// asset, or null when it is not loaded. A no-op for a texture that still has its bytes.
	const TextureAsset*        restoreCpuPixels(HE::UUID id);
	SkeletalMeshAsset*         getSkeletalMeshMutable(HE::UUID id);
	const TextureAsset*        getTexture(HE::UUID id) const;
	const MaterialAsset*       getMaterial(HE::UUID id) const;
	const AudioAsset*          getAudio(HE::UUID id) const;
	// Mutable for the Audio Editor: a clip's edits (AudioAsset::edit — trim, curve,
	// bus, EQ) are edited on the loaded asset, so what the tab shows is what a voice
	// started from it plays, and saveAsset() persists them. The samples are never
	// written through this; the edits are a description applied on the way out.
	AudioAsset*                getAudioMutable(HE::UUID id);
	const FontAsset*           getFont(HE::UUID id) const;
	const ScriptAsset*         getScript(HE::UUID id) const;
	const MaterialFunctionAsset* getMaterialFunction(HE::UUID id) const;
	MaterialFunctionAsset*     getMaterialFunctionMutable(HE::UUID id);
	const UIWidgetAsset*       getWidget(HE::UUID id) const;
	UIWidgetAsset*             getWidgetMutable(HE::UUID id);
	const HorizonCodeClassAsset* getHorizonCodeClass(HE::UUID id) const;
	HorizonCodeClassAsset*       getHorizonCodeClassMutable(HE::UUID id);
	const InputActionAsset*        getInputAction(HE::UUID id) const;
	InputActionAsset*              getInputActionMutable(HE::UUID id);
	const InputMappingContextAsset* getInputMappingContext(HE::UUID id) const;
	InputMappingContextAsset*       getInputMappingContextMutable(HE::UUID id);
	const ParticleGraphAsset*  getParticleGraph(HE::UUID id) const;
	ParticleGraphAsset*        getParticleGraphMutable(HE::UUID id);
	const AnimatorStateMachineAsset* getAnimatorStateMachine(HE::UUID id) const;
	AnimatorStateMachineAsset*       getAnimatorStateMachineMutable(HE::UUID id);
	const ShaderAsset*         getShader(HE::UUID id) const;
	const PrefabAsset*         getPrefab(HE::UUID id) const;
	const AnimationClipAsset*  getAnimationClip(HE::UUID id) const;
	// Mutable for the same reason materials and graphs are: the editor's notify
	// timeline edits the loaded clip in place and persists it with saveAsset().
	// The loaded asset IS the edit buffer, so a notify moved on the timeline is
	// already what the animators fire against — no copy to keep in step.
	AnimationClipAsset*        getAnimationClipMutable(HE::UUID id);
	const PropertyAnimClipAsset* getPropertyAnimClip(HE::UUID id) const;
	// Same contract as the animation clip above: the Sequencer edits the loaded
	// asset in place, so what it shows is what the Property Animator plays.
	PropertyAnimClipAsset*       getPropertyAnimClipMutable(HE::UUID id);
	// A cinematic Sequence, parsed once at load. Mutable for the property clip's
	// reason: the editor edits the loaded asset and persists it with saveAsset().
	const SequenceAsset*         getSequence(HE::UUID id) const;
	SequenceAsset*               getSequenceMutable(HE::UUID id);
	// A foliage rule set for a landscape, parsed once at load. Mutable for the same
	// reason as the sequence: an editor edits the loaded document in place.
	const LandscapeFoliageLayerAsset* getLandscapeFoliageLayer(HE::UUID id) const;
	LandscapeFoliageLayerAsset*       getLandscapeFoliageLayerMutable(HE::UUID id);
	const ThemeAsset*            getTheme(HE::UUID id) const;
	ThemeAsset*                  getThemeMutable(HE::UUID id);
	const BoneMaskAsset*         getBoneMask(HE::UUID id) const;
	BoneMaskAsset*               getBoneMaskMutable(HE::UUID id);
	const CameraShakeAsset*      getCameraShake(HE::UUID id) const;
	CameraShakeAsset*            getCameraShakeMutable(HE::UUID id);
	const BlendSpaceAsset*     getBlendSpace(HE::UUID id) const;
	BlendSpaceAsset*             getBlendSpaceMutable(HE::UUID id);
	const SaveGameTemplateAsset* getSaveGameTemplate(HE::UUID id) const;
	SaveGameTemplateAsset*       getSaveGameTemplateMutable(HE::UUID id);
	const StructTypeAsset*     getStructType(HE::UUID id) const;
	StructTypeAsset*           getStructTypeMutable(HE::UUID id);
	const EnumTypeAsset*       getEnumType(HE::UUID id) const;
	EnumTypeAsset*             getEnumTypeMutable(HE::UUID id);

	// ── Dual-mode reference resolution (used by the renderer backends) ─────────
	// Resolve an asset→asset reference that carries a pack-time baked UUID and/or
	// an editor path. Packed builds have the UUID (path strings are dropped at pack
	// time); loose editor content has only the path. Prefers the UUID: ensures the
	// asset is resident (on-demand from a mounted pak — usually a no-op because the
	// streaming closure already loaded it) and returns it. Falls back to the path
	// via loadAsset(). Returns nullptr when neither resolves. MAIN-THREAD ONLY.
	const MaterialAsset* resolveMaterialRef(HE::UUID bakedId, const std::string& path);
	const TextureAsset*  resolveTextureRef (HE::UUID bakedId, const std::string& path);

	// Mutable access to a loaded material, for in-editor editing. Edits are
	// visible immediately to any renderer sharing this manager; persist them to
	// disk with saveAsset(). Returns nullptr when the UUID is not a material.
	MaterialAsset*           getMaterialMutable(HE::UUID id);

	// Set a node-graph material parameter BY NAME at runtime (the scripting entry
	// point). Writes up to `count` (1..4) floats into the parameter's HeParams vec4
	// slot in shaderParamData; the renderer uploads it next frame — no recompile.
	// Returns false if the UUID is not a material or the name is not an exposed
	// parameter. `name` is matched against MaterialAsset::graphParamNames.
	bool setMaterialParam(HE::UUID id, const std::string& name, const float* values, int count);
	// Reads a parameter's current vec4 (missing components → 0). Returns false on
	// unknown material/param; on success writes 4 floats to `out`.
	bool getMaterialParam(HE::UUID id, const std::string& name, float out[4]) const;

	// ── Runtime (in-memory) assets ─────────────────────────────────────────
	// Register a runtime-generated asset that has no .hasset file on disk:
	// procedural meshes (e.g. terrain), generated/default textures, fallback or
	// editor-created materials. Mints a UUID if the asset has none, indexes it
	// exactly like a loaded asset (so getStaticMesh()/the renderer resolve it by
	// UUID), and returns that UUID. A non-empty asset.path is also registered in
	// the path index — use a "mem://"-style virtual path to avoid clashing with
	// real files. The asset is moved in; persist it later with saveAsset() if a
	// real file is wanted.
	HE::UUID registerStaticMesh(StaticMeshAsset asset);
	HE::UUID registerSkeletalMesh(SkeletalMeshAsset asset);
	HE::UUID registerTexture(TextureAsset asset);
	HE::UUID registerMaterial(MaterialAsset asset);

	// ── Material instances ────────────────────────────────────────────────
	// Re-derive an instance's effective state from its parent material: copies the
	// parent's generated shader (same hash → same cached pipeline, no recompile) and
	// param layout, keeping the instance's own values for slots listed in
	// instanceOverriddenParams. Static-switch overrides instead REGENERATE the shader
	// from the parent's graph with the override map (a distinct permutation). Called
	// automatically when an instance loads; call again after editing the parent.
	void syncMaterialInstance(HE::UUID instanceId);

	// Regenerate a BASE material's baked GLSL from its node graph (load-time codegen
	// refresh — old assets pick up shader-library upgrades; param values kept by name).
	void regenerateMaterialFromGraph(HE::UUID materialId);
	// The RVT switch flipped (matSetRvtEnabled): regenerate every LOADED base material whose graph has an RVT Write / RVT Read node,
	// and sync the instances of those, so the shader in memory is the one the new switch makes. Returns how many were regenerated.
	size_t regenerateRvtMaterials();
	// Sync every LOADED instance whose parentMaterialPath == parentRelPath (live
	// master→variants propagation while editing).
	void syncMaterialInstancesOf(const std::string& parentRelPath);
	HE::UUID registerPrefab(PrefabAsset asset);
	HE::UUID registerAudio(AudioAsset asset);
	HE::UUID registerScript(ScriptAsset asset);
	HE::UUID registerMaterialFunction(MaterialFunctionAsset asset);
	HE::UUID registerWidget(UIWidgetAsset asset);
	HE::UUID registerHorizonCodeClass(HorizonCodeClassAsset asset);
	HE::UUID registerInputAction(InputActionAsset asset);
	HE::UUID registerInputMappingContext(InputMappingContextAsset asset);
	HE::UUID registerAnimationClip(AnimationClipAsset asset);
	HE::UUID registerPropertyAnimClip(PropertyAnimClipAsset asset);
	HE::UUID registerSequence(SequenceAsset asset);
	HE::UUID registerLandscapeFoliageLayer(LandscapeFoliageLayerAsset asset);
	HE::UUID registerParticleGraph(ParticleGraphAsset asset);
	HE::UUID registerAnimatorStateMachine(AnimatorStateMachineAsset asset);
	HE::UUID registerStructType(StructTypeAsset asset);
	HE::UUID registerEnumType(EnumTypeAsset asset);
	HE::UUID registerSaveGameTemplate(SaveGameTemplateAsset asset);
	HE::UUID registerTheme(ThemeAsset asset);
	HE::UUID registerBoneMask(BoneMaskAsset asset);
	HE::UUID registerCameraShake(CameraShakeAsset asset);
	HE::UUID registerBlendSpace(BlendSpaceAsset asset);

	// Replace a registered asset's payload in place, keeping its UUID so existing
	// references stay valid (e.g. regenerating a procedural terrain mesh after a
	// parameter change). Returns false when the UUID is not a registered asset of
	// the requested type. The original identity (id/name/path) is preserved.
	bool replaceStaticMesh(HE::UUID id, StaticMeshAsset asset);
	bool replaceTexture(HE::UUID id, TextureAsset asset);
	bool replaceMaterial(HE::UUID id, MaterialAsset asset);
	// The prefab's payload after a push-to-prefab from a placed instance: the
	// file was rewritten and the in-memory copy has to say the same, or the next
	// sync (and the next drop) would read the blob from before the push.
	bool replacePrefab(HE::UUID id, PrefabAsset asset);

	// ── Move / rename (editor) ─────────────────────────────────────────────
	// An asset — or, with `folder = true`, a whole directory — has just been moved
	// on disk from `oldRelativePath` to `newRelativePath` (both content-relative,
	// an "Engine/…" prefix included). Assets reference each other by PATH here
	// (mesh→material, material→textures/parent, graphs→classes/widgets/scenes,
	// input mappings→actions), so without this every one of those references would
	// dangle after the move; the UUID references scene components store are
	// unaffected either way.
	//
	// Rewrites every referencing .hasset under the content root — including the
	// moved asset's OWN embedded META path, which is what the packer builds its
	// path→UUID map from — plus the project manifest's startup scene, and re-keys
	// the in-memory path indices. Loaded copies of the rewritten files refresh
	// through the ordinary pollHotReload() tick. Returns the number of files
	// rewritten (0 = nothing referenced it).
	size_t retargetAssetReferences(const std::string& oldRelativePath,
	                               const std::string& newRelativePath,
	                               bool folder = false);

	// The same work, split in two, because the halves have different costs and
	// different threading rules — and a collaboration session needs them apart:
	// every peer has to retarget an approved rename, and doing the whole thing
	// inline would stop a frame for as long as it takes to walk a large project.
	//
	// ON DISK: rewrite every referencing file under the content root and the
	// project manifest. Touches no member state, reads only the content root, so
	// it is safe on a worker thread — and it is the expensive half.
	size_t retargetAssetReferencesOnDisk(const std::string& oldRelativePath,
	                                     const std::string& newRelativePath,
	                                     bool folder = false) const;

	// One move, for the batch below.
	struct MoveSpec
	{
		std::string oldRelativePath;
		std::string newRelativePath;
		bool        folder = false;
	};
	// SEVERAL moves in ONE walk. The single-pair version above walks the entire
	// content tree, reading every asset that mentions the path — so dragging
	// forty assets into a folder used to mean forty full walks of the same tree,
	// each one re-reading the same files. The rewrite machinery already takes a
	// LIST of substitutions (HE::AssetRefs::Rule), so the walk is the only thing
	// that was being repeated.
	//
	// First-match-wins per stored value, which is what independent moves need.
	// CHAINED moves (A→B and B→C in the same batch) are therefore NOT equivalent
	// to applying them in order, and the caller must not batch those together —
	// see the guard in the editor's retarget queue.
	size_t retargetAssetReferencesOnDisk(const std::vector<MoveSpec>& moves) const;
	// IN MEMORY: re-key the path indices and the `path` every loaded asset
	// carries. Cheap, and MAIN THREAD ONLY — these maps have no lock and the
	// rest of the editor reads them every frame. Call it first: until it has
	// run, loadAsset() of the new path would register a second copy of the same
	// UUID and saveAsset() would write back to the vacated location.
	void retargetAssetReferencesInMemory(const std::string& oldRelativePath,
	                                     const std::string& newRelativePath,
	                                     bool folder = false);

	// Check all disk-backed assets for file changes and reload any that have
	// been modified since the last load. Returns the UUIDs of reloaded assets
	// (same UUIDs — existing references remain valid). Virtual mem:// paths are
	// silently skipped. Safe to call every frame from the editor tick.
	std::vector<HE::UUID> pollHotReload();

	// LEGACY EAGER LOADER, kept for tools and tests — the shipped runtime does not
	// call it (GameApplication mounts the pak, see mountPak() below). Enumerates the
	// whole archive up front and parses + registers every entry's raw .hasset blob
	// exactly like loadAsset() would. Already-loaded UUIDs are skipped. Pass a
	// 32-byte key if the pak was encrypted; nullptr for unencrypted. Returns true
	// when the file was opened; individual entry parse failures are silently skipped.
	// NOT interchangeable with mountPak(): that one parses nothing until first
	// access, so anything that needs assets resident immediately wants this.
	bool loadPak(const std::string& path, const uint8_t key[32] = nullptr);

	// ── On-demand pak mounting (streaming) ─────────────────────────────────────
	// Mount a .hpak WITHOUT parsing its entries: the archive is kept open and a
	// UUID→entry residency index is built, so assets load lazily on first access
	// (acquireXxx / ensureResident) instead of all up front. Mounting is an overlay
	// stack — a later mount SHADOWS an earlier one for the same UUID (patch/DLC/mod
	// semantics) and contributes new UUIDs as additions. The pak's two reserved
	// index entries are read here as well, so that path → UUID (loadAsset by path)
	// and UUID → AssetType (enumerateIds/discoverAssets) answer for pak content
	// before any of it is loaded; both are best-effort and an older pak without
	// them just contributes less. Pass a 32-byte key for an encrypted pak.
	// Returns true when the archive opened.
	bool mountPak(const std::string& path, const uint8_t key[32] = nullptr);

	// Mount every .hpak in `dir` as an overlay (mods/patches/DLC) on top of the
	// already-mounted base pak. Archives are mounted in alphabetical filename
	// order, so a later name deterministically shadows an earlier one, and all
	// of them shadow the base (same UUID = replacement, new UUID = addition —
	// including the packed startup scene). Mod paks are expected unencrypted.
	// Returns the number of archives mounted; 0 when the directory is missing.
	size_t mountPakOverlays(const std::filesystem::path& dir);

	// ── Disk asset registry (UUID → path, loose content) ──────────────────────
	// Scan the content root recursively for .hasset files and index their META
	// (UUID, path) pairs WITHOUT loading the assets (only chunk headers + the META
	// chunk are read; payload chunks are skipped). Afterwards ensureResident() and
	// loadAssetAsync(UUID) can resolve UUID references from loose content — this is
	// what lets scene references (mesh/material component UUIDs) resolve after an
	// editor restart or scene reload without a bulk preload. Also indexes the
	// engine content root (keys prefixed "Engine/"), so scenes referencing a
	// built-in mesh/material by UUID resolve on reload instead of falling back to
	// the default cube. Call after setContentRoot(); rescans replace the previous
	// registry. Returns entry count.
	size_t scanContentDirectory();

	// Ensure the asset is resident, loading it from the highest-priority mounted
	// pak that provides it — or, failing that, from the disk registry (loose
	// content, see scanContentDirectory). MAIN-THREAD ONLY (mutates the SlotMaps —
	// never call during rendering). Returns true if the asset is resident afterwards.
	bool ensureResident(HE::UUID id);

	// Number of currently mounted archives.
	size_t mountedPakCount() const { return m_mounts.size(); }

	// Path and TOC hash of every mounted archive, in mount order. The integrity
	// manifest (Integrity/IntegrityProbe.h) identifies a pak by its tocHash —
	// already verified at open(), and it covers every entry's content hash —
	// so a 2 GB archive never has to be read a second time.
	struct MountedPakId {
		std::string path;
		uint64_t    tocHash = 0;
	};
	std::vector<MountedPakId> mountedPakIds() const;

	// Parse a raw .hasset blob from memory and register it by its embedded UUID.
	// Returns the UUID on success, an empty UUID on parse failure.
	HE::UUID loadAssetFromMemory(const std::vector<uint8_t>& hassetData);

	// Async streaming — submit a background I/O job that reads the file on a
	// worker thread; call pollAsyncResults() each frame to register completed
	// assets and fire callbacks on the main thread (safe, no locking needed on
	// the SlotMaps). If the asset is already loaded the callback fires immediately
	// with the existing UUID; duplicate in-flight requests for the same path are
	// coalesced into one job (only the first callback fires — subsequent callers
	// should use pollAsyncResults' return value or check isLoaded themselves).
	void     loadAssetAsync(const std::string& relativePath,
	                        std::function<void(HE::UUID)> callback = {});
	// Async-load an asset by UUID from a mounted pak (see mountPak): the worker
	// reads + decodes the entry off-thread, pollAsyncResults() registers it on the
	// main thread. Fires the callback immediately if already resident; the callback
	// gets an empty UUID if the id is in no mount. Duplicate in-flight requests for
	// the same UUID are coalesced.
	void     loadAssetAsync(HE::UUID id, std::function<void(HE::UUID)> callback = {});
	// The same two, planned by `options` (priority, cancellation). A load that is
	// dropped because every requester cancelled reports like a failed one: the
	// callback gets an empty UUID from pollAsyncResults(). Cancellation is checked
	// before the job starts and, for a loose file, between its 4 MiB read blocks;
	// a pak entry is read in one piece once started. A request that joins a
	// load already in flight cannot raise its priority (it is already queued).
	// An asset's baked dependencies (expandFrontier) inherit the requesters of the
	// asset that pulled them in, so they are dropped together with it.
	void     loadAssetAsync(const std::string& relativePath,
	                        std::function<void(HE::UUID)> callback,
	                        const HE::AsyncLoadOptions& options);
	void     loadAssetAsync(HE::UUID id, std::function<void(HE::UUID)> callback,
	                        const HE::AsyncLoadOptions& options);

	// ── Remote (SFTP-backed) EngineContent assets ──────────────────────────────
	// Registers `id` as resolvable via `materialize` instead of any local root —
	// for an EngineContent asset the manifest (HE::Cs::EngineContentManifest,
	// HE_ContentSync) knows about but that has not been downloaded to this
	// machine yet. A no-op if `id` is already loaded or already resolvable some
	// other way (a real local/override file always wins).
	//
	// `materialize` is invoked AT MOST ONCE — the first time `id` is requested
	// via loadAssetAsync() and found nowhere else — with a completion callback it
	// must call exactly once: true once relativePath actually exists on disk
	// (ContentManager then loads it the normal way), false on failure. HOW
	// materialize does its work — network, thread, timing — is entirely up to
	// the caller; ContentManager places no requirement on it beyond "call the
	// completion callback exactly once, from any thread" (the completion is
	// marshalled back to the main thread internally, same as every other async
	// arrival — see pollAsyncResults()).
	//
	// Deliberately NOT consulted by ensureResident(): materializing a remote
	// asset is a network operation, and ensureResident is synchronous/main-thread
	// by contract (freezing the Editor on a network call would defeat the whole
	// point). ensureResident() kicks off the same materialization via
	// loadAssetAsync() and returns false immediately, exactly as it already does
	// for any other not-yet-loaded UUID.
	void registerRemoteAsset(HE::UUID id, std::string relativePath,
	                          std::function<void(std::function<void(bool)>)> materialize);

	// Forget that a UUID is backed by a file on disk. The counterpart to the
	// download side of registerRemoteAsset(): when the local copy of an
	// EngineContent asset is REMOVED, the disk registry still maps its UUID to
	// the (now missing) relative path, and every resolution route consults that
	// registry FIRST — so ensureResident() would keep trying to load a file that
	// is gone and registerRemoteAsset() would refuse to restore the download
	// route ("already resolvable some other way"). Returns true when an entry was
	// removed. Cheap and targeted: the alternative is scanContentDirectory(),
	// which rebuilds all three roots to drop one key. Main thread only, like the
	// rest of the registry.
	bool forgetDiskAsset(HE::UUID id);

	// Kick off async background loads for every mounted-but-not-yet-resident asset
	// (stream a whole pak without blocking startup). Drain via pollAsyncResults().
	// UUIDs in `exclude` are skipped (e.g. the packed startup scene, which is not a
	// parseable asset). Returns the number of load jobs submitted.
	size_t   streamMountedAssets(const std::unordered_set<HE::UUID>& exclude = {});

	// Read the raw (decoded) bytes of a mounted entry WITHOUT parsing/registering
	// it as an asset — for non-asset payloads packed into the .hpak, e.g. the
	// binary startup scene. Empty vector if the UUID is in no mount or read fails.
	std::vector<uint8_t> readMountedEntry(HE::UUID id);
	// The same read, packed up for a worker: the returned function opens its own
	// reader over the mount's table of contents (the mount's reader is not
	// thread-safe) and may run on any thread, after this ContentManager is gone
	// too. Empty function if the UUID is in no mount. Used by HE::CellStreamer.
	std::function<std::vector<uint8_t>()> detachedMountedEntryReader(HE::UUID id) const;
	// Drain completed async jobs and register each asset + fire callbacks.
	// Call once per frame from the main/game thread. Registration (parse + insert)
	// runs here on the main thread, so `maxRegistrations` caps how many assets are
	// processed per call — pass a small budget while streaming so a burst of
	// simultaneously-finished loads is spread across frames instead of freezing one.
	// The rest stay queued for the next call. Default: unlimited (drain everything).
	// Returns the UUIDs of assets registered this call.
	std::vector<HE::UUID> pollAsyncResults(size_t maxRegistrations = SIZE_MAX);
	// The same with a main-thread time budget on top: a count alone lets sixteen
	// small materials and sixteen large meshes cost the same frame, so this also
	// stops once `budgetMs` milliseconds have gone into parsing and registering.
	// At least one result is handled per call, so one asset slower than the whole
	// budget still gets through. budgetMs <= 0 means no time limit.
	std::vector<HE::UUID> pollAsyncResults(size_t maxRegistrations, double budgetMs);
	// True while a background job for this relative path is in flight.
	bool isAsyncPending(const std::string& relativePath) const;
	// Whether an async load of `id` is on its way (a pak entry or a file the content walk knows). For the extractor:
	// an entity whose mesh is still coming draws nothing, not the placeholder cube of a mesh that is missing.
	bool isLoadPending(HE::UUID id) const;
	// How many background loads are in flight right now, across all paths. Cheap
	// (one lock + a set size) and called once per frame by the profiler: a frame
	// that hitches while this is non-zero is a streaming stall, not a render cost.
	size_t asyncInFlightCount() const;
	// Up to `max` of the loads in flight, by their coalesce key (a relative path,
	// or pak://… for a load by UUID), sorted — for the editor's streaming view.
	std::vector<std::string> asyncInFlightPaths(size_t max) const;
	// What pollAsyncResults has handled since the manager was made, and what its
	// last call cost the main thread. Main thread only, like pollAsyncResults.
	struct AsyncPollStats
	{
		uint64_t registered = 0;    // loads that ended in a registered asset
		uint64_t failed     = 0;    // loads that ended without one
		uint64_t dropped    = 0;    // cancelled loads nobody asked for again
		uint64_t restarted  = 0;    // cancelled loads somebody asked for again
		double   lastPollMs = 0.0;  // main-thread time of the last call
		size_t   lastPollHandled = 0;   // results it took off the queue
		size_t   lastPollLeft    = 0;   // results it left for the next call (budget)
	};
	const AsyncPollStats& asyncPollStats() const { return m_asyncPollStats; }
	// Decoded bytes of finished async loads that pollAsyncResults has not taken yet.
	std::uint64_t asyncBacklogBytes() const { return m_asyncSink->backlogBytes.load(std::memory_order_relaxed); }
	// Live read progress of an in-flight job: bytes read so far and the file's total
	// size (0 until the worker has opened the file). False when nothing is in flight
	// for that path — so a caller can drive a real progress bar for a big asset and
	// stop drawing it the moment the load lands. Only the DISK READ is measured; the
	// parse + GPU upload happen in pollAsyncResults on the main thread.
	bool asyncProgress(const std::string& relativePath,
	                   std::uint64_t& bytesRead, std::uint64_t& bytesTotal) const;

	const std::string& contentRoot() const { return m_contentRoot; }
	// Point the manager at a different content directory (e.g. when the
	// editor opens a project). Previously loaded assets stay registered.
	// Point the manager at a project's Content folder. Changing it FORGETS
	// everything the previous project had loaded — see forgetProjectContent()
	// for why that is not optional. Setting the same root again is a no-op, so
	// re-opening the project that is already open costs nothing.
	void setContentRoot(std::string root);

	// The engine-wide default-content root (EditorDeps/EngineContent, next to
	// the editor executable — NOT project-specific). Empty when unset (e.g. in
	// the packaged Game, which has no EditorDeps at all).
	const std::string& engineContentRoot() const { return m_engineContentRoot; }
	void setEngineContentRoot(std::string root) { m_engineContentRoot = std::move(root); }

	// Reserved-namespace path resolution: any relative path starting with the
	// literal prefix "Engine/" addresses the engine content root instead of
	// the project's Content root (mirrors Unreal's /Engine/ vs /Game/). This
	// is the ONE place that decides which root a relative path resolves
	// against — every loose-file read/write in this class, and every editor
	// panel that turns an absolute path into a storable relative one, must
	// go through these two functions so "Engine/..." paths round-trip.
	// Engine defaults are read-only from a project's perspective: reads here
	// prefer a per-project override (Content/Engine/<rest>) when one exists,
	// else fall back to the shared default.
	std::string resolveAbsolutePath(const std::string& relativePath) const;
	std::string toContentRelativePath(const std::string& absolutePath) const;

	// Where saveAsset() should WRITE a given relative path — distinct from
	// resolveAbsolutePath's read-side override-preference. Normal mode always
	// targets the per-project override for "Engine/..." paths (the shared
	// default is never touched by a plain Save); isEngineContentDevMode()
	// makes this target the shared default directly instead, for building out
	// the engine's own default-asset library with the same graph editors.
	std::string resolveSavePath(const std::string& relativePath) const;
	static bool isEngineContentDevMode();

	// Classify an ABSOLUTE disk path: is it the shared engine default, or a
	// per-project override of one (Content/Engine/...)? Used by the editor to
	// decide what Content-Browser mutation UI (rename/delete/create/"Revert
	// to Default") to offer for a given item.
	bool isEngineDefaultPath(const std::string& absolutePath) const;
	bool isEngineOverridePath(const std::string& absolutePath) const;

	// ── Pin-based ref-counted access ──────────────────────────────────────
	// Returns a handle that keeps the asset pinned in memory for as long as it
	// is alive (RAII). unloadAsset() returns false while any handle is alive,
	// preventing use-after-free in the renderer and enabling safe LRU eviction.
	// The handle is null (operator bool() == false) when the UUID is unknown.
	AssetRef<StaticMeshAsset>    acquireStaticMesh(HE::UUID id);
	AssetRef<SkeletalMeshAsset>  acquireSkeletalMesh(HE::UUID id);
	AssetRef<TextureAsset>       acquireTexture(HE::UUID id);
	AssetRef<MaterialAsset>      acquireMaterial(HE::UUID id);
	AssetRef<AudioAsset>         acquireAudio(HE::UUID id);
	AssetRef<ScriptAsset>        acquireScript(HE::UUID id);
	AssetRef<ShaderAsset>        acquireShader(HE::UUID id);
	AssetRef<PrefabAsset>        acquirePrefab(HE::UUID id);
	AssetRef<AnimationClipAsset>      acquireAnimationClip(HE::UUID id);
	AssetRef<PropertyAnimClipAsset>   acquirePropertyAnimClip(HE::UUID id);
	AssetRef<SequenceAsset>           acquireSequence(HE::UUID id);

	// Pin bookkeeping — called by AssetRef; do not call directly.
	void pinAsset(HE::UUID id);
	void unpinAsset(HE::UUID id);
	bool isPinned(HE::UUID id) const;

	// ── Asset enumeration ──────────────────────────────────────────────────
	// Returns the UUIDs of all currently loaded/registered assets.
	std::vector<HE::UUID> enumerateIds() const;
	// Returns only UUIDs of assets of the given type — including assets that are
	// merely MOUNTED (a pak's asset type index names their type before they load),
	// which do not answer to any getXxx() accessor yet. Use discoverAssets() when
	// the assets themselves are wanted, not just their identities.
	std::vector<HE::UUID> enumerateIds(HE::AssetType type) const;
	// enumerateIds(type) plus a loose-content walk (header sniff → loadAsset):
	// every asset of `type` the manager can currently discover, each one made
	// resident. The walk covers the editor and dev builds; in a packaged build the
	// assets come from the mounted pak's asset type index and are loaded here, so
	// what a caller gets back is usable through the getXxx() accessors.
	std::vector<HE::UUID> discoverAssets(HE::AssetType type);
	// Total number of loaded/registered assets (all types).
	size_t assetCount() const { return m_handleToUUID.size(); }
	// Returns the AssetType for a loaded, registered or mounted UUID, or Unknown
	// if none of those knows it.
	HE::AssetType assetType(HE::UUID id) const;

private:
	std::function<void(const std::string&, const std::string&)> m_onAssetSaved;
	std::function<void(StaticMeshAsset&)>                       m_onStaticMeshLoaded;

	// Opens the file at `path` and reads the HAsset header out of it — this hits
	// the disk, it is not an accessor for already-loaded state (that is
	// assetType(UUID) above). Unknown when the file is missing or not an HAsset.
	HE::AssetType sniffAssetTypeFromFile(const std::string& path) const;
	void          initDefaultAssets();

	// Registers the detail levels a static mesh carries in its file (CHUNK_MLOD)
	// as StaticMeshAssets of their own UUIDs, drawing with the base's material
	// slots by index. Re-registering replaces them in place. A no-op for a mesh
	// without levels and for one loaded from a pak (its levels are entries there).
	void          registerMeshLods(HE::UUID baseId);

	// scanContentDirectory() worker: index one root's .hasset META into
	// m_diskRegistry, keys prefixed with pathPrefix ("" for content, "Engine/"
	// for the engine defaults).
	void          scanDirInto(const std::string& root, const std::string& pathPrefix);

	// Shared indexing for runtime asset registration / in-place replacement.
	// Defined in the .cpp; only instantiated by the typed wrappers above.
	template<typename T>
	HE::UUID registerRuntimeAsset(SlotMap<T>& map, T asset, HE::AssetType type);
	template<typename T>
	bool     replaceRuntimeAsset(SlotMap<T>& map, HE::UUID id, T asset);

	// Shared parser called by loadAsset (sync) and pollAsyncResults (main-thread
	// drain). reader must already be opened; fullPath is only used for mtime.
	HE::UUID parseAndRegisterAsset(const std::string& relativePath,
	                                const std::string& fullPath,
	                                HAsset::Reader&    reader,
	                                StaticMeshAsset*   preParsedMesh = nullptr);   // a load worker's parse of the body

	// Reference-graph frontier: enqueue a just-registered asset's baked UUID
	// dependencies (mesh→material, material→textures) for async streaming. Called
	// from pollAsyncResults on the main thread. No-op for loose assets.
	struct LoadRequester;
	void expandFrontier(HE::UUID id, const LoadRequester& requester);

	// ── Async streaming state ─────────────────────────────────────────────────
	struct AsyncResult {
		std::string                    relativePath;   // or the pak:// coalesce key
		std::string                    fullPath;
		std::vector<uint8_t>           fileBytes;   // populated on background thread
		// The same bytes already split into chunks on the worker (fileBytes is
		// then empty): the split is a full copy of the asset, and the main thread
		// that pollAsyncResults runs on should not pay it.
		std::shared_ptr<HAsset::Reader> asset;
		// A static mesh's body, parsed on the worker from `asset` (null for other types).
		std::shared_ptr<StaticMeshAsset> mesh;
		std::function<void(HE::UUID)>  callback;
		bool                           failed = false;
		// Dropped because nobody wanted it any more — either before the job
		// started (JobDesc::onCancelled) or between read blocks. Not a failure:
		// pollAsyncResults checks whether someone asked again meanwhile.
		bool                           cancelled = false;
		HE::UUID                       pakId{};       // pak loads: what to relaunch
		// Size of the decoded asset, counted in AsyncSink::backlogBytes from the
		// moment the worker queues the result until the main thread takes it.
		std::uint64_t                  bytes = 0;
	};

	// Who asked for a load: their cancel tokens, or `pinned` when one of them
	// cannot cancel. The priority is the highest anyone asked for, used when a
	// dropped load has to be started again.
	struct LoadRequester {
		std::vector<HE::CancelToken> tokens;
		bool                         pinned   = false;
		HE::JobPriority              priority = HE::JobPriority::Low;
		static LoadRequester from(const HE::AsyncLoadOptions& options);
	};
	// Everyone interested in ONE in-flight load (one coalesce key). Shared with
	// the job, whose stale() check runs on a worker — hence its own mutex. The
	// load is stale once no requester is left: not pinned, and every token
	// cancelled. Not sticky: a new requester joining revives it.
	struct LoadInterest {
		mutable std::mutex m;
		LoadRequester      who;
		// The queued jobs of this load (set by launchPathLoad/launchPakLoad: one for
		// a file, the read and the decode for a pak entry), so a requester that asks
		// for more urgency than the load was queued with can move them up
		// (join → JobHandle::promote) instead of leaving them in the Low lane behind
		// the cap. A job holds this interest and this holds the jobs; the cycle ends
		// when they finish and drop their callables.
		std::vector<HE::JobHandle> jobs;
		void          join(const LoadRequester& r);
		bool          stale() const;
		LoadRequester snapshot() const;
	};
	// Coalesce key → interest. Main thread only, like the rest of the registry.
	std::unordered_map<std::string, std::shared_ptr<LoadInterest>> m_loadInterest;

	void loadPathAsync(const std::string& relativePath, std::function<void(HE::UUID)> callback,
	                   const LoadRequester& requester);
	void loadUuidAsync(HE::UUID id, std::function<void(HE::UUID)> callback,
	                   const LoadRequester& requester);
	void launchPathLoad(const std::string& relativePath, const std::string& fullPath,
	                    std::function<void(HE::UUID)> callback,
	                    std::shared_ptr<LoadInterest> interest);
	// False when `id` is in no mount any more.
	// ── Remote references ───────────────────────────────────────────────────────
	// Asks for the download of the remote-only EngineContent asset behind `path` if there is
	// one and no local file (real, override or cached) already answers it. Cheap and
	// idempotent — the download itself is coalesced. True when `path` is, or has just
	// become, a pending remote asset. Main thread.
	bool requestRemotePath(const std::string& path);
	// Every asset a freshly registered one points at — by path and by baked id — gets its
	// download kicked now instead of when something first draws with it: a material pulls
	// its textures, texture arrays, parent, shader and node-graph functions; a mesh its
	// materials. No-op while nothing is remote (every packaged game, every offline editor).
	void prefetchRemoteReferences(HE::UUID id);
	// A material regenerates its GLSL from its graph on load; a graph that calls a function
	// not on this machine yet must not bake the "missing function" placeholder into it. False
	// (and the downloads requested) while a called function is still remote.
	bool graphFunctionsReady(const std::string& nodeGraphJson);

	bool launchPakLoad(HE::UUID id, const std::string& coalesceKey,
	                   std::function<void(HE::UUID)> callback,
	                   std::shared_ptr<LoadInterest> interest);

	mutable std::mutex              m_pendingMutex;
	std::unordered_set<std::string> m_pendingPaths;  // in-flight relative paths
	// Live byte counter of an in-flight disk read, shared with its worker (same
	// lifetime rule as the sink below: the job owns a reference, so a late worker
	// never writes into a dead manager). Lets a caller show REAL progress for a
	// multi-hundred-megabyte asset instead of a guess — see asyncProgress().
	struct AsyncProgress {
		std::atomic<std::uint64_t> bytesRead{ 0 };
		std::atomic<std::uint64_t> bytesTotal{ 0 };
	};
	std::unordered_map<std::string, std::shared_ptr<AsyncProgress>> m_pendingProgress;
	AsyncPollStats m_asyncPollStats;

	// Where finished jobs drop their results. Deliberately NOT a plain member: a job
	// is submitted fire-and-forget, so it can still be queued (or mid-read) when this
	// ContentManager is destroyed — play-mode stop, a closed project, or simply a test
	// that submits and never drains. The worker used to lock this->m_resultsMutex and
	// push into this->m_asyncResults after the owner was gone, i.e. write a string, a
	// vector and a std::function straight into freed memory. On glibc that shreds the
	// allocator's tcache metadata and aborts an unrelated malloc much later
	// ("malloc(): unaligned tcache chunk detected"), which is close to undebuggable
	// from the crash site.
	// Sharing the sink by shared_ptr means a late worker writes into a live object; the
	// sink dies with the last job instead of with the owner. The lambdas therefore
	// capture the sink, never `this` — keep it that way.
	struct AsyncSink {
		std::mutex              mutex;
		std::queue<AsyncResult> results;   // ready to register (drained on main thread)
		// Bytes of decoded assets sitting in `results`. The workers outrun the main
		// thread's few milliseconds a frame, so without a bound a jump across the
		// world queues every requested asset's bytes in RAM at once; a Low job that
		// would start while this is over kAsyncBacklogBytes waits (awaitBacklogRoom).
		std::atomic<std::uint64_t> backlogBytes{ 0 };
		std::condition_variable    drained;   // notified under `mutex` when the main thread takes results
	};
	std::shared_ptr<AsyncSink> m_asyncSink = std::make_shared<AsyncSink>();

	static void pushAsyncResult(AsyncSink& sink, AsyncResult&& result);
	static void awaitBacklogRoom(AsyncSink& sink, const LoadInterest& interest);

	// ── Remote (SFTP-backed) EngineContent assets — see registerRemoteAsset() ──
	struct RemoteAssetEntry {
		std::string relativePath;
		std::function<void(std::function<void(bool)>)> materialize;
	};
	std::unordered_map<HE::UUID, RemoteAssetEntry> m_remoteAssets;
	// The same entries by PATH ("Engine/Textures/…"): a reference stored as a path — a
	// material's texture, parent, function; a mesh's material — is resolved by
	// loadAsset(path), which has no UUID to look a remote entry up by. Kept in step with
	// m_remoteAssets (added by registerRemoteAsset, dropped when the download lands).
	std::unordered_map<std::string, HE::UUID> m_remoteByPath;
	// Paths whose download just landed, so the arrival can re-sync the material instances
	// that were waiting on them as their parent (see pollAsyncResults).
	std::unordered_set<std::string> m_remoteArrived;

	struct PendingRemoteReady {
		HE::UUID                      id;
		std::string                   relativePath;
		std::string                   coalesceKey;   // erased from m_pendingPaths on drain
		bool                          success = false;
		std::function<void(HE::UUID)> callback;
	};
	// Same shared_ptr-sink discipline as AsyncSink above, and for the identical
	// reason: `materialize`'s completion callback can fire long after this
	// ContentManager is gone (a network download outlives a closed project), so
	// it must never capture `this`. The sink outlives it; drained on the main
	// thread by pollAsyncResults(), which is where m_remoteAssets/m_diskRegistry
	// actually get mutated.
	struct RemoteReadySink {
		std::mutex                     mutex;
		std::vector<PendingRemoteReady> ready;
	};
	std::shared_ptr<RemoteReadySink> m_remoteReadySink = std::make_shared<RemoteReadySink>();

	std::string m_contentRoot;
	std::string m_engineContentRoot;

	SlotMap<StaticMeshAsset>    m_staticMeshAssets;
	SlotMap<SkeletalMeshAsset>  m_skeletalMeshAssets;
	SlotMap<TextureAsset>       m_textureAssets;
	SlotMap<MaterialAsset>      m_materialAssets;
	SlotMap<SceneAsset>         m_sceneAssets;
	SlotMap<ScriptAsset>        m_scriptAssets;
	SlotMap<MaterialFunctionAsset> m_materialFunctionAssets;
	SlotMap<UIWidgetAsset>      m_widgetAssets;
	SlotMap<HorizonCodeClassAsset> m_hcClassAssets;
	SlotMap<InputActionAsset>        m_inputActionAssets;
	SlotMap<InputMappingContextAsset> m_inputMappingAssets;
	SlotMap<ParticleGraphAsset>      m_particleGraphAssets;
	SlotMap<AnimatorStateMachineAsset> m_animatorStateMachineAssets;
	SlotMap<AudioAsset>         m_audioAssets;
	SlotMap<FontAsset>          m_fontAssets;
	SlotMap<ShaderAsset>        m_shaderAssets;
	SlotMap<PrefabAsset>        m_prefabAssets;
	SlotMap<AnimationClipAsset>      m_animClipAssets;
	SlotMap<PropertyAnimClipAsset>   m_propAnimClipAssets;
	SlotMap<StructTypeAsset>         m_structTypeAssets;
	SlotMap<EnumTypeAsset>           m_enumTypeAssets;
	SlotMap<SaveGameTemplateAsset>   m_saveTemplateAssets;
	SlotMap<ThemeAsset>              m_themeAssets;
	SlotMap<BoneMaskAsset>           m_boneMaskAssets;
	SlotMap<BlendSpaceAsset>         m_blendSpaceAssets;
	SlotMap<SequenceAsset>           m_sequenceAssets;
	SlotMap<LandscapeFoliageLayerAsset> m_landscapeFoliageLayerAssets;
	SlotMap<CameraShakeAsset>        m_cameraShakeAssets;

	// The ONE list of every SlotMap above. A new pool goes here as well, nowhere
	// else: unloadAsset, forgetProjectContent and retargetAssetReferencesInMemory
	// all walk the pools through it. They used to keep three hand-written copies,
	// and each copy missed different types — unloadAsset returned false for
	// struct/enum/save-template/theme (so hot reload could never replace them),
	// a project switch kept the old theme/bone-mask/blend-space pools, and a
	// rename left six types with their old `path` (CORE-201).
	// anyPool stops at the first visitor that returns true.
	template<typename F>
	bool anyPool(F&& f)
	{
		return f(m_staticMeshAssets)       || f(m_skeletalMeshAssets)  ||
		       f(m_textureAssets)          || f(m_materialAssets)      ||
		       f(m_sceneAssets)            || f(m_scriptAssets)        ||
		       f(m_materialFunctionAssets) || f(m_widgetAssets)        ||
		       f(m_hcClassAssets)          || f(m_inputActionAssets)   ||
		       f(m_inputMappingAssets)     || f(m_particleGraphAssets) ||
		       f(m_animatorStateMachineAssets) ||
		       f(m_audioAssets)            || f(m_fontAssets)          ||
		       f(m_shaderAssets)           || f(m_prefabAssets)        ||
		       f(m_animClipAssets)         || f(m_propAnimClipAssets)  ||
		       f(m_structTypeAssets)       || f(m_enumTypeAssets)      ||
		       f(m_saveTemplateAssets)     || f(m_themeAssets)         ||
		       f(m_boneMaskAssets)         || f(m_blendSpaceAssets)    ||
		       f(m_sequenceAssets)         || f(m_landscapeFoliageLayerAssets) ||
		       f(m_cameraShakeAssets);
	}
	template<typename F>
	void forEachPool(F&& f)
	{
		anyPool([&](auto& pool) { f(pool); return false; });
	}

	// ── Mounted paks (on-demand streaming) ─────────────────────────────────────
	struct MountedPak {
		std::unique_ptr<HpakReader> reader;   // main-thread synchronous reads (ensureResident)
		std::string                 path;     // reopened per async job (worker-thread reads)
		std::array<uint8_t, 32>     key{};
		bool                        encrypted = false;
	};
	std::vector<MountedPak>                       m_mounts;        // overlay stack (later = higher priority)
	std::unordered_map<HE::UUID, size_t>          m_pakResidency;  // UUID → index into m_mounts
	bool                                          m_releaseCpuPixels = false;   // see releaseCpuPixels
	std::unordered_set<HE::UUID>                  m_pixelsReleased;             // textures whose `data` was freed
	std::unordered_set<std::string>               m_peekMissing;   // residentOrRequest: paths whose load failed
	std::unordered_set<HE::UUID>                  m_peekMissingIds;
	std::vector<AsyncResult>                      m_meshesWaiting;   // pollAsyncResults: meshes whose material/texture are on their way
	bool meshDepsReady(const AsyncResult& r);
	HE::UUID residentOrRequest(HE::UUID bakedId, const std::string& path, bool* pending, const LoadRequester& who);
	std::unordered_map<HE::UUID, std::string>     m_diskRegistry;  // UUID → relative path (loose content)
	// Content-relative path → UUID for assets that live ONLY in a mounted pak,
	// loaded from each pak's __asset_index__ at mount. Lets loadAsset("<path>")
	// resolve a pak asset that no UUID reference closure reached (e.g. a widget a
	// HorizonCode script creates by path). Later mounts overwrite (overlay).
	std::unordered_map<std::string, HE::UUID>     m_pakPathIndex;
	// Detail level UUID → the static mesh whose file holds it (lodBaseOf).
	std::unordered_map<HE::UUID, HE::UUID>        m_lodBase;
	// Reverse of the above (UUID → addressed path), filled from the same
	// __asset_index__ entries. loadAssetFromMemory() uses it to register a
	// streamed-by-UUID asset into m_pathToUUID under its ADDRESSED path
	// ("Engine/Materials/Foo.hasset") instead of its raw embedded META path
	// ("Materials/Foo.hasset" for an engine default — see HpakWriter's
	// metaInNamespace comment). Without it, the first UUID-only load of an
	// engine asset (the normal case: a MaterialComponent/mesh-section reference
	// in a packed game never names a path) poisoned m_pathToUUID under the bare
	// name, which could then hijack a project asset addressed by that same
	// relative path.
	std::unordered_map<HE::UUID, std::string>     m_pakIdToAddressedPath;

	std::unordered_map<HE::UUID, SlotHandle>                              m_handleToUUID;
	// UUID → type. Two origins: loading an asset adds its type, and mounting a pak
	// adds the type of everything the pak's __asset_types__ names — so this map is
	// a superset of m_handleToUUID, and an entry here does NOT imply the asset is
	// loaded. That is the point: discoverAssets has to find a packaged game's
	// startup classes BEFORE anything is loaded. unloadAsset only drops entries
	// that came from a load (see the m_pakResidency guard there).
	std::unordered_map<HE::UUID, HE::AssetType>                          m_assetTypeIndex;
	std::unordered_map<std::string, HE::UUID>                            m_pathToUUID;
	std::unordered_map<std::string, std::filesystem::file_time_type>     m_pathMtime;      // disk mtime at last load
	uint64_t                                                             m_contentEpoch = 0; // see contentEpoch()
	mutable std::unordered_map<HE::UUID, uint64_t>                       m_storedBytes;      // see storedBytes()
	mutable uint64_t                                                     m_storedBytesEpoch = 0;
	uint64_t                                                             m_meshMaterialRevision = 0; // see meshMaterialRevision()
	// assetFiles()/sceneFiles() caches, built lazily by const queries. A fresh
	// manager starts at epoch 0, so "never built" has to be a different value.
	struct FileIndex
	{
		uint64_t    epoch = ~0ull;
		std::string contentRoot, engineRoot;
		std::unordered_map<uint16_t, AssetFileList> byType;   // assetFiles
		AssetFileList                               scenes;   // sceneFiles
	};
	mutable FileIndex m_assetFileIndex;
	mutable FileIndex m_sceneFileIndex;
	std::unordered_map<HE::UUID, int>                                    m_pinCounts;      // active AssetRef handles per asset

	// Drop everything that belonged to the project we were pointing at, then
	// re-seed the built-ins. Called only from setContentRoot, and only when the
	// root actually changed.
	//
	// It exists because the path→UUID map is keyed by the CONTENT-RELATIVE path,
	// and two projects made from the same template share every one of those keys.
	// Without this, opening a second project left the first project's entries in
	// place: loadAsset("Gameplay/PlayerCharacter.hasset") found one, returned the
	// OLD project's UUID, and handed back the OLD project's data — with the new
	// project's file sitting unread on disk. The content browser listed the new
	// project's files and showed the old project's contents.
	//
	// The engine-content side is deliberately kept: m_remoteAssets and the async
	// sinks are shared across projects and outlive one, and the rescan that
	// follows re-registers the Engine/ tree anyway.
	void forgetProjectContent();
};

// ─────────────────────────────────────────────────────────────────────────────
// AssetRef<T> — RAII pin handle returned by ContentManager::acquireXxx()
//
// Calling acquireXxx() increments an internal pin counter; the counter
// decrements when the last AssetRef for that UUID is destroyed. While any
// AssetRef is alive, ContentManager::unloadAsset() returns false for that
// UUID, preventing use-after-free. The raw pointer is guaranteed stable for
// the lifetime of the handle (as long as the ContentManager outlives it).
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class AssetRef {
public:
    AssetRef() = default;

    // Internal constructor — called by ContentManager::acquireXxx().
    // Pins the asset only when ptr is non-null (null means UUID not found).
    AssetRef(ContentManager* cm, HE::UUID id, const T* ptr)
        : m_cm(ptr ? cm : nullptr), m_id(id), m_ptr(ptr)
    {
        if (m_cm) m_cm->pinAsset(m_id);
    }

    AssetRef(const AssetRef& o)
        : m_cm(o.m_cm), m_id(o.m_id), m_ptr(o.m_ptr)
    {
        if (m_cm) m_cm->pinAsset(m_id);
    }

    AssetRef(AssetRef&& o) noexcept
        : m_cm(o.m_cm), m_id(o.m_id), m_ptr(o.m_ptr)
    {
        o.m_cm  = nullptr;
        o.m_ptr = nullptr;
    }

    ~AssetRef() { reset(); }

    AssetRef& operator=(AssetRef o) noexcept
    {
        std::swap(m_cm,  o.m_cm);
        std::swap(m_id,  o.m_id);
        std::swap(m_ptr, o.m_ptr);
        return *this;
    }

    void reset()
    {
        if (m_cm) m_cm->unpinAsset(m_id);
        m_cm  = nullptr;
        m_ptr = nullptr;
    }

    const T*  get()          const { return m_ptr; }
    const T*  operator->()   const { return m_ptr; }
    const T&  operator*()    const { return *m_ptr; }
    explicit  operator bool() const { return m_ptr != nullptr; }
    HE::UUID  id()           const { return m_id; }

private:
    ContentManager* m_cm  = nullptr;
    HE::UUID        m_id  = {};
    const T*        m_ptr = nullptr;
};

// Inline definitions of acquireXxx — placed here so AssetRef<T> is complete.
// Each ensures the asset is resident first (loading it on demand from a mounted
// pak if needed), then pins it. Safe on the main thread; do not call while drawing.
inline AssetRef<StaticMeshAsset>    ContentManager::acquireStaticMesh(HE::UUID id)    { ensureResident(id); return { this, id, getStaticMesh(id) }; }
inline AssetRef<SkeletalMeshAsset>  ContentManager::acquireSkeletalMesh(HE::UUID id)  { ensureResident(id); return { this, id, getSkeletalMesh(id) }; }
inline AssetRef<TextureAsset>       ContentManager::acquireTexture(HE::UUID id)       { ensureResident(id); return { this, id, getTexture(id) }; }
inline AssetRef<MaterialAsset>      ContentManager::acquireMaterial(HE::UUID id)      { ensureResident(id); return { this, id, getMaterial(id) }; }
inline AssetRef<AudioAsset>         ContentManager::acquireAudio(HE::UUID id)         { ensureResident(id); return { this, id, getAudio(id) }; }
inline AssetRef<ScriptAsset>        ContentManager::acquireScript(HE::UUID id)        { ensureResident(id); return { this, id, getScript(id) }; }
inline AssetRef<ShaderAsset>        ContentManager::acquireShader(HE::UUID id)        { ensureResident(id); return { this, id, getShader(id) }; }
inline AssetRef<PrefabAsset>        ContentManager::acquirePrefab(HE::UUID id)        { ensureResident(id); return { this, id, getPrefab(id) }; }
inline AssetRef<AnimationClipAsset>      ContentManager::acquireAnimationClip(HE::UUID id)     { ensureResident(id); return { this, id, getAnimationClip(id) }; }
inline AssetRef<PropertyAnimClipAsset>   ContentManager::acquirePropertyAnimClip(HE::UUID id)  { ensureResident(id); return { this, id, getPropertyAnimClip(id) }; }
inline AssetRef<SequenceAsset>           ContentManager::acquireSequence(HE::UUID id)          { ensureResident(id); return { this, id, getSequence(id) }; }