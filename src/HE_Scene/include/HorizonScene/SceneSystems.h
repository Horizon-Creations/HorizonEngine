#pragma once
#include <glm/glm.hpp>
#include <cstdint>
#include <vector>
#include <Types/UUID.h>

class HorizonWorld;
class ContentManager;
class IRenderer;
class PhysicsWorld;
class AnimatorHost;
struct WeatherComponent;
namespace HE {
struct RootMotionContext;
struct SequenceContext;
// Declared, not included: the definition lives in AnimationNotify.h and this
// header is on every application's include path. The alias must stay spelled
// the same in both places, which is why it is one line and not a class.
struct AnimationNotifyEvent;
using NotifyQueue = std::vector<AnimationNotifyEvent>;
}

namespace SceneSystems
{
    // Collect every asset UUID referenced by the world's components (mesh, material,
    // skeletal mesh, script, foliage, particles, animation clips, audio, UI image,
    // terrain heightmap, weather sound, LOD levels, state-machine states, the
    // sequence of a Sequence Player — not what is inside it). Used by
    // the game runtime as the SEED for reference-graph streaming: only these roots
    // (and their baked transitive dependencies) are streamed, so unused assets in
    // the pak are never loaded. Duplicates are fine — the loader coalesces.
    std::vector<HE::UUID> collectAssetRefs(HorizonWorld& world);
    // The same, limited to the given entities (ids as entt::entity values) — what
    // an additively loaded zone brings in, so its streaming can be cancelled with
    // the zone without taking the rest of the world's assets along.
    std::vector<HE::UUID> collectAssetRefs(HorizonWorld& world, const std::vector<uint32_t>& onlyEntities);

    // What of collectAssetRefs has to be loaded with the scene: all of it but the
    // LOD levels that load by distance (LODSystem::isStreamedLevel). For loading only;
    // what an export packs or a cell release compares is collectAssetRefs.
    std::vector<HE::UUID> collectLoadRefs(HorizonWorld& world, const ContentManager& cm);
    std::vector<HE::UUID> collectLoadRefs(HorizonWorld& world, const ContentManager& cm,
                                          const std::vector<uint32_t>& onlyEntities);

    // Synchronously make every asset the scene needs at once resident (collectLoadRefs →
    // ContentManager::ensureResident, which resolves from mounted paks or the disk
    // registry). Used by the editor after a scene load so mesh/material component
    // UUIDs render immediately after a reload/restart. Returns how many resolved.
    size_t preloadAssetRefs(HorizonWorld& world, ContentManager& cm);

    // Unloads the static meshes among `candidates` that `world` does not name any more, and
    // lets the renderer (may be null) drop its copies. Static meshes only: a material or a
    // texture may still be named by a staying mesh's own sections, which the reference walk
    // does not see. Pinned, built-in and runtime-made ones stay (LODSystem::unloadMesh), and a
    // streamed LOD level the world only names as such goes: it is asked for again when it is near.
    // Returns how many went.
    size_t releaseUnusedMeshes(HorizonWorld& world, ContentManager& cm, IRenderer* renderer,
                               const std::vector<HE::UUID>& candidates);

    // ── The frame, in two phases ─────────────────────────────────────────────
    // These used to be one `tick`. They are split because ANIMATION HAS TO RUN
    // AFTER GAMEPLAY: a state machine reads values that gameplay code produced
    // this frame (speed, grounded, …), so running it first means it animates
    // last frame's world. The editor did exactly that — its single tick sat at
    // the TOP of the frame, before physics, before scripts — while the game ran
    // the same call at the BOTTOM. A preview that ticks in a different order
    // than the shipped game is not a preview.
    //
    // Both apps now run: gameplay → tickWorld → tickAnimation → extraction.
    // tickAnimation must stay ahead of extraction, which consumes the bone
    // matrices; moving it later only trades one frame of lag for another.

    // The world's own systems: terrain regen, navigation, weather, particles,
    // foliage and LOD. Not gated on play mode — the editor previews these while
    // authoring, which is the point of them.
    //
    // physics (optional) enables real precipitation collision via the weather
    // system's ground-height grid (downward raycasts); nullptr falls back to a
    // flat ground plane. gpuParticles = the resolved "GPU weather particles"
    // setting (toggle AND backend support). When true the CPU precipitation pool
    // is skipped and the renderer is handed the emission parameters instead.
    void tickWorld(HorizonWorld& world, ContentManager& cm, IRenderer* renderer,
                   const glm::vec3& cameraPos, float dt, const PhysicsWorld* physics = nullptr,
                   bool gpuParticles = false);

    // Everything that poses a skeleton or drives a property: clip playback,
    // two-clip blend, the animator state machine, property animation. Also not
    // gated on play mode — an authored clip animates in the editor viewport.
    //
    // `sync` carries the state machines' sync graphs. It is passed down rather
    // than ticked separately because each graph must fire immediately before the
    // transitions it feeds; see AnimationStateMachineSystem::update. nullptr
    // outside a play session, where those graphs deliberately do not run.
    //
    // `rootMotion` is gated the same way and for a sharper reason: this phase is
    // NOT gated on play mode, so root motion running while authoring would walk
    // the entity across the scene — and that would be SAVED. Extraction and the
    // root lock happen either way, so the pose an author sees is the pose the game
    // produces; only the moving is gated. A play session passes a context holding
    // the PhysicsWorld (needed for the character-controller mode).
    // `notifies` is the third gate of the same shape, and its null case is the
    // sharpest of the three: nullptr means the timeline events are not evaluated
    // AT ALL. The systems never learn whether anything is playing — they collect
    // when handed somewhere to collect into, and the queue therefore cannot grow
    // without bound in an editor where nobody drains it. Whoever passes one
    // drains it immediately after this call; see AnimationNotifySystem.
    // `sequences` is the fourth gate: nullptr means no SequencePlayerComponent
    // advances, writes or sounds (SequenceSystem.h) — a cutscene running in the
    // editor's edit world would move its actors there, and that would be saved.
    // A play session passes one holding the AudioEngine.
    void tickAnimation(HorizonWorld& world, ContentManager& cm, float dt,
                       AnimatorHost* sync = nullptr,
                       HE::RootMotionContext* rootMotion = nullptr,
                       HE::NotifyQueue* notifies = nullptr,
                       HE::SequenceContext* sequences = nullptr);

    // Publish scene-side counters (entities, lights, live particles, rigid bodies,
    // audio sources, scripts, in-flight streaming) to the EngineProfiler. Called at
    // the end of tickWorld; exposed so an app that drives systems itself can still
    // fill the dump. No-op unless a capture is recording or the live HUD is open.
    //
    // It lives here rather than in the frame loop because HE_Core holds the profiler
    // but must not include HE_Scene, and only this side has the registry.
    //
    // `weather` is the scene's WeatherComponent if the caller already looked one up
    // (tickWorld does, once, for the whole tick) — nullptr means "none", not "unknown";
    // a caller that has not looked it up gets the same gpuParticles cap as a scene
    // without a WeatherComponent.
    void pushProfilerSceneCounters(HorizonWorld& world, ContentManager& cm,
                                   bool gpuParticles = false,
                                   const WeatherComponent* weather = nullptr);
}
