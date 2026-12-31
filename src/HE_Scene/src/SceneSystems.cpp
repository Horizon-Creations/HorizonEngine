#include "HorizonScene/SceneSystems.h"
#include <algorithm>
#include "HorizonScene/TrailSystem.h"
#include "HorizonScene/AnimationSystem.h"
#include "HorizonScene/AnimationBlendSystem.h"
#include "HorizonScene/AnimationStateMachineSystem.h"
#include "HorizonScene/PropertyAnimationSystem.h"
#include "HorizonScene/SequenceSystem.h"
#include "HorizonScene/NavigationSystem.h"
#include "HorizonScene/MovementSystem.h"
#include "HorizonScene/WeatherSystem.h"
#include "HorizonScene/EnvironmentPush.h"
#include "HorizonScene/ParticleSystem.h"
#include "HorizonScene/RopeTrailSystem.h"
#include "HorizonScene/LODSystem.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/Components/WeatherComponent.h"
#include "HorizonScene/Components/EnvironmentComponent.h"
#include "HorizonScene/Components/MeshComponent.h"
#include "HorizonScene/Components/MaterialComponent.h"
#include "HorizonScene/Components/SkeletalMeshComponent.h"
#include "HorizonScene/Components/ScriptComponent.h"
#include "HorizonScene/Components/FoliageComponent.h"
#include "HorizonScene/Components/ParticleSystemComponent.h"
#include "HorizonScene/Components/AnimatorComponent.h"
#include "HorizonScene/Components/AnimatorBlendComponent.h"
#include "HorizonScene/Components/AnimationLayerComponent.h"
#include "HorizonScene/Components/AnimatorStateMachineComponent.h"
#include "HorizonScene/Components/PropertyAnimatorComponent.h"
#include "HorizonScene/Components/SequencePlayerComponent.h"
#include "HorizonScene/Components/AudioSourceComponent.h"
#include "HorizonScene/Components/UIImageComponent.h"
#include "HorizonScene/Components/TerrainComponent.h"
#include "HorizonScene/Components/LODComponent.h"
#include "HorizonScene/Components/RopeComponent.h"
#include "HorizonScene/Components/TrailComponent.h"
#include "HorizonScene/Components/WaterObstacleComponent.h"
#include "HorizonScene/Components/LightComponent.h"
#include "HorizonScene/Components/RigidBodyComponent.h"
#include "RootMotionApply.h"
#include "PoseFinalize.h"
#include "ContentManager/ContentManager.h"
#include "Sequence/SequenceJson.h"
#include "Renderer/IRenderer.h"
#include "Diagnostics/Log.h"
#include "Diagnostics/Profiler.h"
#include "Diagnostics/EngineProfiler.h"
#include <chrono>
#include <cmath>
#include <unordered_set>

namespace {
// Pool cap comes from the WeatherComponent budget if present, else a default.
// The default is the same for rain and snow: this used to read
// `isSnow ? 20000 : 20000`, i.e. a per-precipitation-type default was planned
// but never implemented — 20000 is simply the editor's Max Rain/Max Snow slider
// ceiling. Don't guess a smaller snow number here; it would silently change how
// a scene *without* a WeatherComponent renders snow.
constexpr int kDefaultPrecipCap = 20000;
int getWeatherPrecipCap(const WeatherComponent* wc, bool isSnow)
{
    const int cap = !wc ? kDefaultPrecipCap : isSnow ? wc->maxSnowParticles : wc->maxRainParticles;
    // The VFX quality thins the weather like every emitter (ParticleSystem::density).
    return static_cast<int>(std::lround(static_cast<float>(std::max(0, cap)) * ParticleSystem::density()));
}

// Build the GPU precipitation parameters from the EnvironmentComponent (the single
// source of truth for rain/snow, whether set by a weather preset or by hand). Pushed
// every frame so the renderer reliably idles when `active` is false — no leftover pool.
// `weather` is the scene's WeatherComponent (tickWorld looks it up once for every
// caller this frame), or nullptr if the scene has none.
void pushGpuParticleParams(HorizonWorld& world, IRenderer* renderer,
                           const glm::vec3& cameraPos, float dt, bool active, float time,
                           const WeatherComponent* weather)
{
    IRenderer::GpuParticleParams gp;
    auto& reg = world.registry();
    const Entity envEntity = world.environmentEntity();
    const EnvironmentComponent* env = (envEntity == entt::null)
        ? nullptr : reg.try_get<EnvironmentComponent>(envEntity);
    const float rain = env ? env->rainAmount : 0.0f;
    const float snow = env ? env->snowAmount : 0.0f;
    const float amount = std::max(rain, snow);
    if (active && env && amount > 0.001f)
    {
        const bool  isSnow = (snow > rain);
        const float wr     = glm::radians(env->windDirection);
        const float fall   = isSnow ? 2.0f : 18.0f;
        const float boxTop = 24.0f;
        const int   cap    = getWeatherPrecipCap(weather, isSnow);
        gp.enabled     = true;
        gp.isSnow      = isSnow;
        gp.count       = cap;
        gp.dt          = dt;
        gp.time        = time;
        gp.cameraPos   = cameraPos;
        gp.windVec     = glm::vec3(std::sin(wr), 0.0f, -std::cos(wr)) * (env->windSpeed);
        gp.coverage    = amount;
        gp.fallSpeed   = fall;
        gp.lifeSpan    = (boxTop + 60.0f) / fall;
        gp.groundLevel = 0.0f;
        gp.boxHalf     = 16.0f;
        gp.boxTop      = boxTop;
    }
    renderer->SetGpuParticleParams(gp);   // gp.enabled == false → renderer idles / clears
}
} // namespace

void SceneSystems::tickWorld(HorizonWorld& world, ContentManager& cm, IRenderer* renderer,
                             const glm::vec3& cameraPos, float dt, const PhysicsWorld* physics,
                             bool gpuParticles)
{
    // The whole world tick in one budget. The profiler breaks it down per
    // system; this line is what makes a stall show up in the log of a run
    // nobody was profiling.
    HE_LOG_SLOW_SCOPE(Scene, 16.0, "SceneSystems::tickWorld");

    // A landscape of the old single kind (a TerrainComponent entity) has no runtime
    // any more: the editor converts the scene to a tile landscape when it is opened.
    // A world that still holds one gets no ground, and has to say so once.
    {
        static const HorizonWorld* s_warned = nullptr;
        if (s_warned != &world && !world.registry().view<TerrainComponent>().empty())
        {
            s_warned = &world;
            HE_LOG_ERROR(Scene, "%s", "This scene holds a landscape of the old single kind, which is no longer "
                                      "drawn. Open the scene in the editor (it is converted to a tile landscape) and save it.");
        }
    }
    // Movement turns this frame's intent into character motion. Gameplay side,
    // like navigation — it must land before physics steps and long before the
    // animation phase reads the result.
    { HE_PROFILE_SCOPE_N("Movement");              MovementSystem::update(world,
        const_cast<PhysicsWorld*>(physics), dt); }
    // Navigation steers characters, so it belongs on the gameplay side of the
    // frame — ahead of the animation phase, like physics and scripts, and after
    // Movement, which means navigation wins on an entity that carries both.
    //
    // The PhysicsWorld is not optional here even though the parameter has a
    // default: without it every agent falls back to writing its transform, which
    // leaves its collider at the spawn point, and NavAgentComponent::autoStart
    // never fires — the two halves of the "nothing moves in a packaged game"
    // report. const_cast for the same reason Terrain and Movement need one above.
    { HE_PROFILE_SCOPE_N("Navigation");            NavigationSystem::update(world, dt,
        const_cast<PhysicsWorld*>(physics)); }
    { HE_PROFILE_SCOPE_N("Weather");               WeatherSystem::update(world, dt, cameraPos, physics, gpuParticles); } // env clouds/fog/wind + precip
    // The season's fade, next to the weather: both run in the editor and in the game.
    if (const Entity sky = world.environmentEntity(); sky != entt::null)
        if (auto* env = world.registry().try_get<EnvironmentComponent>(sky)) HE::tickSeason(*env, dt);
    // Searched once for the whole tick: pushGpuParticleParams below and
    // pushProfilerSceneCounters at the end both need the scene's WeatherComponent
    // (if any) and used to each run this same view().each() search themselves.
    const WeatherComponent* weather = nullptr;
    for (auto [e, wc] : world.registry().view<WeatherComponent>().each()) { weather = &wc; break; }
    // The trodden snow and sand heal with this weather, and the landscape reads them back through a texture.
    { HE_PROFILE_SCOPE_N("Trails");              TrailSystem::update(world, cm, renderer, cameraPos, dt, weather); }
    if (renderer)
    {
        HE_PROFILE_SCOPE_N("GpuParticleParams");
        // Always push (active=gpuParticles) so the GPU pool reliably stops when the
        // toggle is off or precip hits zero. Clock for the respawn hash: weatherTime
        // when a WeatherComponent exists, else a steady fallback from the frame time.
        const float clock = weather ? weather->weatherTime : 0.0f;
        pushGpuParticleParams(world, renderer, cameraPos, dt, gpuParticles, clock, weather);
    }
    { HE_PROFILE_SCOPE_N("ParticleSystem"); ParticleSystem::update(world, cm, dt, physics); } // entity-bound emitters only — precipitation is WeatherSystem's own pool
    // Effect geometry like the particles above it, and ahead of LOD for the same
    // reason everything else is: LOD swaps meshes, and nothing that produces one
    // should run after it.
    { HE_PROFILE_SCOPE_N("RopeTrail");      RopeTrailSystem::update(world, cm, renderer, cameraPos, dt); }
    { HE_PROFILE_SCOPE_N("LODBind");        LODSystem::bindAssetLevels(world, cm); }
    {
        HE_PROFILE_SCOPE_N("LOD");
        // The wall clock, not dt: a paused or slowed game still walks its camera, and a level is held in real seconds.
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        for (const HE::UUID& id : LODSystem::update(world, cameraPos, cm, now))
            if (renderer) renderer->InvalidateMesh(id);
    }

    pushProfilerSceneCounters(world, cm, gpuParticles, weather);
}

// Scene-side profiler counters. The renderer can answer draws/tris/visible, but
// nothing downstream knows how many entities, lights or live particles produced
// them — and HE_Core (where the profiler lives) must not include HE_Scene, so the
// numbers are pushed from here, the one place that holds the world.
//
// Cost: entt storage sizes are O(1); only the particle total walks the emitters,
// of which there are a handful. Skipped entirely unless a capture is recording or
// the editor's live HUD is open, so an unprofiled frame pays one bool check.
void SceneSystems::pushProfilerSceneCounters(HorizonWorld& world, ContentManager& cm,
                                             bool gpuParticles, const WeatherComponent* weather)
{
    EngineProfiler& prof = EngineProfiler::instance();
    if (!prof.isRecording() && !prof.liveEnabled()) return;

    auto& reg = world.registry();
    ProfSceneCounters c;
    c.entities     = static_cast<uint32_t>(reg.storage<entt::entity>().in_use());
    c.lights       = static_cast<uint32_t>(reg.view<LightComponent>().size());
    c.emitters     = static_cast<uint32_t>(reg.view<ParticleSystemComponent>().size());
    c.rigidBodies  = static_cast<uint32_t>(reg.view<RigidBodyComponent>().size());
    c.audioSources = static_cast<uint32_t>(reg.view<AudioSourceComponent>().size());
    c.scripts      = static_cast<uint32_t>(reg.view<ScriptComponent>().size());
    for (auto [e, ps] : reg.view<ParticleSystemComponent>().each())
        c.particles += static_cast<uint32_t>(ps.particles.size());

    // GPU precipitation is a fixed pool, not a simulated count: report the cap that
    // is actually resident this frame, and 0 when the pool is idle — reporting the
    // configured maximum while nothing rains would read as 20k particles of cost.
    if (gpuParticles)
    {
        const Entity envEntity = world.environmentEntity();
        const EnvironmentComponent* env = (envEntity == entt::null)
            ? nullptr : reg.try_get<EnvironmentComponent>(envEntity);
        const float amount = env ? std::max(env->rainAmount, env->snowAmount) : 0.0f;
        if (env && amount > 0.001f)
        {
            const bool isSnow = env->snowAmount > env->rainAmount;
            c.gpuParticles = static_cast<uint32_t>(getWeatherPrecipCap(weather, isSnow));
        }
    }

    c.streamingInFlight = static_cast<uint32_t>(cm.asyncInFlightCount());
    prof.setSceneCounters(c);
}

void SceneSystems::tickAnimation(HorizonWorld& world, ContentManager& cm, float dt,
                                 AnimatorHost* sync, HE::RootMotionContext* rootMotion,
                                 HE::NotifyQueue* notifies, HE::SequenceContext* sequences)
{
    HE_LOG_SLOW_SCOPE(Scene, 16.0, "SceneSystems::tickAnimation");

    // Root motion brackets the drivers: one delta per entity per frame goes in,
    // and a character nobody drove this frame gets its horizontal velocity handed
    // back at the end (see RootMotionComponent::wroteVelocity).
    HE::rootMotionBeginFrame(world);
    // Same bracket, same reason, one stage later: the layer stack runs at the end
    // of whichever driver got there first, and must not run a second time for a
    // second driver on the same entity.
    HE::poseBeginFrame(world);

    // Cinematic sequences bracket the other drivers (SequenceSystem.h): the
    // clock, events and sound first, together with the claim on every skeleton a
    // sequence poses, which the three skeletal drivers below then skip …
    { HE_PROFILE_SCOPE_N("SequenceBegin");         SequenceSystem::begin(world, cm, dt, sequences, notifies); }

    // Order within the phase is unchanged: the three skeletal drivers all write
    // SkeletalMeshComponent::boneMatrices, so the last one wins on an entity
    // that carries more than one of them (which nothing stops today).
    { HE_PROFILE_SCOPE_N("Animation");             AnimationSystem::update(world, cm, dt, rootMotion, notifies); }
    { HE_PROFILE_SCOPE_N("AnimationBlend");        AnimationBlendSystem::update(world, cm, dt, rootMotion, notifies); }
    { HE_PROFILE_SCOPE_N("AnimationStateMachine"); AnimationStateMachineSystem::update(world, cm, dt, sync, rootMotion, notifies); }
    { HE_PROFILE_SCOPE_N("PropertyAnimation");     PropertyAnimationSystem::update(world, cm, dt); }

    // … and the writes last, so a sequence wins over a Property Animator on the
    // same target, and its skeletons are posed on top of the transforms it set.
    { HE_PROFILE_SCOPE_N("SequenceApply");         SequenceSystem::apply(world, cm, dt, sequences, notifies); }

    HE::rootMotionEndFrame(world, rootMotion);
    HE::poseEndFrame(world);
}

namespace {

// One list of "which component field names an asset", for both the whole world
// and a subset — two copies would drift the first time a component is added.
// `loadedBy` (null = every ref): leave out the LOD levels it loads by distance.
template<typename Keep>
std::vector<HE::UUID> collectAssetRefsWhere(HorizonWorld& world, Keep keep, const ContentManager* loadedBy = nullptr)
{
    std::vector<HE::UUID> out;
    auto& reg = world.registry();
    // Each asset once, in first-seen order: 10 000 meshes sharing a material
    // named it 10 000 times, and every caller (preload, streaming, the packer)
    // then asked the ContentManager 10 000 times.
    std::unordered_set<HE::UUID> seen;
    auto add = [&](HE::UUID id) { if (id != HE::UUID{} && seen.insert(id).second) out.push_back(id); };

    auto byDistance = [&](const LODComponent* lod, const HE::UUID& id)
        { return loadedBy && lod && LODSystem::isStreamedLevel(*lod, id, *loadedBy); };

    // An entity's mesh id is the level it draws at the moment.
    for (auto [e, c] : reg.view<MeshComponent>().each())
        if (keep(e) && !byDistance(reg.try_get<LODComponent>(e), c.meshAssetId)) add(c.meshAssetId);
    for (auto [e, c] : reg.view<MaterialComponent>().each())        if (keep(e)) add(c.materialAssetId);
    for (auto [e, c] : reg.view<SkeletalMeshComponent>().each())    if (keep(e)) add(c.meshAssetId);
    for (auto [e, c] : reg.view<ScriptComponent>().each())          if (keep(e)) add(c.scriptAssetId);
    for (auto [e, c] : reg.view<FoliageComponent>().each())         if (keep(e)) for (const FoliageLayer& l : c.layers)
    {
        add(l.meshAssetId); add(l.materialAssetId);
        for (const FoliageLod& d : l.lods) { add(d.meshAssetId); add(d.materialAssetId); }   // the far levels ship too
    }
    for (auto [e, c] : reg.view<ParticleSystemComponent>().each())  if (keep(e)) add(c.particleAssetId);
    for (auto [e, c] : reg.view<AnimatorComponent>().each())        if (keep(e)) add(c.clipAssetId);
    for (auto [e, c] : reg.view<AnimatorBlendComponent>().each())   if (keep(e)) { add(c.clipAId); add(c.clipBId); }
    // Every layer's clip, its additive reference clip and its mask. What is not
    // listed here is not packed, and a layer whose mask did not travel would go
    // from "upper body only" to "affects nothing" in the packaged build.
    for (auto [e, c] : reg.view<AnimationLayerComponent>().each())
        if (keep(e))
            for (const auto& l : c.layers)
                { add(l.clipId); add(l.blendSpaceId); add(l.maskId); add(l.additiveRefClipId); }
    for (auto [e, c] : reg.view<PropertyAnimatorComponent>().each()) if (keep(e)) add(c.clipId);
    // The sequence only: what it plays (clips, sounds) is its OWN dependency and
    // follows it — ContentManager::expandFrontier when streaming, the second pass
    // in preloadAssetRefs when not. Looking into it here would need the asset
    // loaded before the list that decides what to load is even made.
    for (auto [e, c] : reg.view<SequencePlayerComponent>().each())  if (keep(e)) add(c.sequenceId);
    for (auto [e, c] : reg.view<AudioSourceComponent>().each())     if (keep(e)) add(c.assetId);
    for (auto [e, c] : reg.view<UIImageComponent>().each())         if (keep(e)) add(c.materialAssetId);
    for (auto [e, c] : reg.view<TerrainComponent>().each())         if (keep(e)) add(c.heightmapTexture);
    // A landscape's water material, when it has water to draw (its Static Switch variants are made from it at run time).
    for (auto [e, c] : reg.view<TerrainComponent>().each())         if (keep(e) && !c.water.bodies.empty()) add(c.water.material);
    // …and the particle graphs of its falls, when it has a stream that can fall.
    for (auto [e, c] : reg.view<TerrainComponent>().each())
        if (keep(e) && std::any_of(c.water.bodies.begin(), c.water.bodies.end(), [](const HE::water::Body& b) { return b.stream; }))
            { add(c.water.fallCurtain); add(c.water.fallDrops); add(c.water.fallMist); }
    // Only the MATERIAL of a rope or a trail. RopeComponent::runtimeMeshId is
    // the UUID of a procedural mesh that exists in memory and nowhere else — put
    // it in here and the packer would go looking for a file that was never written.
    for (auto [e, c] : reg.view<RopeComponent>().each())            if (keep(e)) add(c.materialAssetId);
    for (auto [e, c] : reg.view<TrailComponent>().each())           if (keep(e)) add(c.materialAssetId);
    for (auto [e, c] : reg.view<WaterObstacleComponent>().each())   if (keep(e)) add(c.foamMaterial);
    // The weather's OWN sounds, the slots that are set. A null slot plays the
    // EngineContent default (WeatherAudio::soundFor) and is deliberately not listed:
    // the exporter ships the whole engine content folder in the pak, WeatherAudio
    // loads the default with ensureResident when the weather first needs it, and a
    // project without that folder would otherwise log a missing-asset error for a
    // sound it never asked for on every scene load.
    for (auto [e, c] : reg.view<WeatherComponent>().each())
    {
        if (!keep(e)) continue;
        add(c.thunderSound);
        add(c.rainSound);
        add(c.windSound);
        add(c.snowSound);
        add(c.stormSound);
    }
    for (auto [e, c] : reg.view<LODComponent>().each())
        if (keep(e)) for (const auto& lvl : c.levels) if (!byDistance(&c, lvl.meshId)) add(lvl.meshId);
    for (auto [e, c] : reg.view<AnimatorStateMachineComponent>().each()) if (keep(e)) add(c.stateMachineAssetId);

    return out;
}

} // namespace

std::vector<HE::UUID> SceneSystems::collectAssetRefs(HorizonWorld& world)
{
    return collectAssetRefsWhere(world, [](entt::entity) { return true; });
}

std::vector<HE::UUID> SceneSystems::collectAssetRefs(HorizonWorld& world,
                                                     const std::vector<uint32_t>& onlyEntities)
{
    const std::unordered_set<uint32_t> only(onlyEntities.begin(), onlyEntities.end());
    return collectAssetRefsWhere(world, [&](entt::entity e) {
        return only.count(static_cast<uint32_t>(e)) > 0;
    });
}

std::vector<HE::UUID> SceneSystems::collectLoadRefs(HorizonWorld& world, const ContentManager& cm)
{
    return collectAssetRefsWhere(world, [](entt::entity) { return true; }, &cm);
}

std::vector<HE::UUID> SceneSystems::collectLoadRefs(HorizonWorld& world, const ContentManager& cm,
                                                    const std::vector<uint32_t>& onlyEntities)
{
    const std::unordered_set<uint32_t> only(onlyEntities.begin(), onlyEntities.end());
    return collectAssetRefsWhere(world, [&](entt::entity e) {
        return only.count(static_cast<uint32_t>(e)) > 0;
    }, &cm);
}

size_t SceneSystems::releaseUnusedMeshes(HorizonWorld& world, ContentManager& cm, IRenderer* renderer,
                                         const std::vector<HE::UUID>& candidates)
{
    std::unordered_set<HE::UUID> used;
    for (const HE::UUID& id : collectLoadRefs(world, cm)) used.insert(id);
    for (auto [e, mc] : world.registry().view<MeshComponent>().each()) used.insert(mc.meshAssetId);
    std::vector<HE::UUID> gone;
    size_t   released = 0;
    uint64_t bytes    = 0;
    for (const HE::UUID& id : candidates)
        if (!used.count(id) && LODSystem::unloadMesh(cm, id, gone)) { ++released; bytes += cm.storedBytes(id); }
    if (renderer)
        for (const HE::UUID& id : gone) renderer->InvalidateMesh(id);
    if (released) HE_LOG_INFO(Asset, "Released %zu unused mesh(es), %llu MB on disk", released, static_cast<unsigned long long>(bytes >> 20));
    return released;
}

size_t SceneSystems::preloadAssetRefs(HorizonWorld& world, ContentManager& cm)
{
    HE_LOG_SLOW_SCOPE(Asset, 500.0, "SceneSystems::preloadAssetRefs");

    std::vector<HE::UUID> refs = collectLoadRefs(world, cm);

    // A sequence's clips and sounds are nobody's component field, so the list
    // above cannot name them; they are added once the sequence itself is in.
    // Copied out before the loop below loads anything: a getSequence pointer
    // dies with the next load (ContentManager's pools are dense vectors).
    {
        std::vector<HE::UUID> inner;
        for (auto [e, c] : world.registry().view<SequencePlayerComponent>().each())
            if (cm.ensureResident(c.sequenceId))
                if (const SequenceAsset* seq = cm.getSequence(c.sequenceId))
                    HE::sequenceAssetRefs(*seq, inner);
        refs.insert(refs.end(), inner.begin(), inner.end());
    }

    size_t resolved = 0;
    for (HE::UUID id : refs)
    {
        if (cm.ensureResident(id))
        {
            ++resolved;
            continue;
        }
        // In a packaged build this is the difference between "the level looks
        // wrong" and knowing exactly which asset never made it into the .hpak.
        HE_LOG_ERROR(Asset, "Scene references asset %016llx%016llx which cannot be resolved "
                            "— it is missing from the content root or the package",
                     static_cast<unsigned long long>(id.hi),
                     static_cast<unsigned long long>(id.lo));
    }
    if (resolved == refs.size())
        HE_LOG_INFO(Asset, "Preloaded %zu scene asset reference(s)", resolved);
    else
        HE_LOG_WARN(Asset, "Preloaded %zu of %zu scene asset reference(s) — %zu missing",
                    resolved, refs.size(), refs.size() - resolved);
    return resolved;
}
