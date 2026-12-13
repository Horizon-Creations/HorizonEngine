#pragma once
#include "../HE_RENDERING_API.h"
#include <Renderer/IRenderer.h>   // EditorCameraOverride, EnvironmentSettings
#include "HorizonRendering/RenderConstants.h"   // kShadowMapResolution
#include "HorizonRendering/FogVolume.h"          // FogVolumeData (Thema 225)
#include <algorithm>
#include <cstdint>
#include <memory>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/mat4x4.hpp>
#include <Types/UUID.h>
#include <Math/AABB.h>
#include <string>
#include <unordered_set>

class HorizonWorld;
class RenderWorld;
class ContentManager;
struct EditorCameraOverride;
struct UnderwaterCameraData;

namespace HE
{

struct FoliageLodMemory;   // FoliageExtract.h: the foliage level hysteresis of one view
struct WaterFoamMemory;    // RenderExtractor.cpp: the water obstacles' foam bands, kept while nothing under them moved

// ─── Cascaded-shadow-map fit (free functions so they are directly testable) ──
// The maths the extractor's cascade loop is built from. Kept out of the
// extractor itself because it is pure geometry: no ECS, no RenderWorld, no
// frame state — feed it a camera frustum and it hands back the cascade fit.

// Bounding sphere of one camera-frustum slice, in camera space: the centre sits
// `centerDistance` along the camera forward axis and the sphere has `radius`.
struct CascadeSphere
{
    float centerDistance = 0.0f;
    float radius         = 0.0f;
};

// Sphere through the slice's near + far corner rings, centre on the view axis.
// The result depends ONLY on fov/aspect/splits, never on the camera pose, so the
// radius — and with it the cascade's texel size — is constant frame-to-frame,
// which is what keeps the shadows from swimming. The radius is additionally
// quantised (1/16 unit) so small fov/aspect drift cannot wobble the texel
// quantum. tanHalfFovX/Y come from the projection matrix (1/P[0][0], 1/P[1][1]).
HE_RENDERING_API CascadeSphere fitCascadeSphere(float nearD, float farD,
                                                float tanHalfFovX, float tanHalfFovY);

// Practical split scheme: blends the logarithmic and the uniform split series by
// `lambda` (0 = uniform, 1 = logarithmic). Writes cascadeCount + 1 view-space
// distances into outSplits, with outSplits[0] = camNear and
// outSplits[cascadeCount] = shadowFar.
HE_RENDERING_API void computeCascadeSplits(float camNear, float shadowFar, int cascadeCount,
                                           float lambda, float* outSplits);

// Sub-texel NDC shift that anchors the shadow texel grid to the world: it moves
// the projection so the (fixed) world origin lands on a whole shadow texel.
// Add the result to lightProj[3][0] / lightProj[3][1]. Without it the shadow
// edges crawl as the cascade centre rides along with the camera.
// `fraction`: put the origin that far past a whole texel instead (the floating origin's own offset from the grid, so the
// grid stays on the ABSOLUTE origin across a shift).
HE_RENDERING_API glm::vec2 cascadeTexelSnapOffset(const glm::mat4& lightViewProj,
                                                  float shadowMapRes, glm::vec2 fraction = glm::vec2(0.0f));

// The environment a WORLD PREVIEW renders under: a default Sky at `timeOfDay`
// with `cloudCoverage`, built through the very map the editor and the packaged
// game use (EnvironmentComponent → makeEnvironmentSettings). Hand-assembling
// the settings inside a backend would be a fourth copy of "what does a default
// sky look like" and would drift from the Sky panel's defaults.
//
// Lives here rather than in the backends because only HorizonRendering links
// HorizonScene — a backend static lib sees neither the component nor the map.
HE_RENDERING_API IRenderer::EnvironmentSettings makeWorldPreviewEnvironment(float timeOfDay,
                                                                           float cloudCoverage);

// Editor icon billboards (lights, cameras, audio sources — the extractor's
// extractEditorIcons phase): the icon's height as a fraction of the viewport
// height, held constant over distance. 0.05 is ~36 px on a 720 px viewport,
// about what Unreal draws its sprites at.
inline constexpr float kEditorIconScreenFraction = 0.05f;

// True for the material of one of those icon billboards — the way to tell an
// icon quad in RenderWorld::objects from a mesh the entity actually draws. The
// picker wants the quads (a click on the lamp symbol selects the lamp); the
// F-key framing must NOT measure them, or a light whose only "geometry" is a
// symbol sized in screen fractions frames to a few centimetres.
HE_RENDERING_API bool isEditorIconMaterial(const UUID& materialId);

// How far `cameraPos` sits under a water surface, straight from the flat body LEVEL
// WaterIndex resolves (HorizonScene/WaterQuery.h) — never the wave-displaced height.
// The water material shades its waves on top of a geometrically flat mesh (mat_gen's
// waterMaterial(): the wave trains only ever feed pixel-shading nodes — fresnel, foam,
// the normal perturbation — never a vertex/world-position offset), so the flat level is
// exactly where the lens draws the waterline; no wave phase or clock needs to travel
// here for this to be exact.
//
// Several overlapping bodies: WaterIndex::surfaceAt's own rule decides (the highest
// surface wins) — the same rule the water physics itself queries by. Dry outside
// [bed, surface level]: below the water's own bed (inside solid ground or a cave
// under the sheet), being under a surface whose floor is also below you is not
// "underwater" either; above the surface (flying, a dock, a boat on top of the
// body) there is simply no water at the camera's own position to be in.
//
// Stateless — called fresh every extract(), nothing carried from one frame to the next,
// so a camera resting exactly on the waterline, or crossing it within a single frame,
// reads correctly immediately with no hysteresis and no special-casing.
//
// Also resolves the post pass's tint/density (Thema 185 Schritt 2) from the body's own
// UnderwaterFogParams (WaterField.h) — see UnderwaterCameraData's comment for the split
// between what is resolved here (a per-frame scalar, the camera's own depth) and what
// the pass still computes per pixel (the view-ray's segment length inside the body).
//
// WATER TESSELLATION. A landscape whose water has tessellation on (Field::tessellation)
// draws the surface as real, moving geometry, so the flat level is no longer where the lens
// meets it: with `waveClock` >= 0 (the render clock the material's Time node runs on, the
// same seconds the shaders get) the surface under the camera is level + water::tessellatedHeight
// there, and surfaceY / signedDepth / wet follow it. The caller's clock is what makes the
// formula (shared with the material, HE_Core/Physics/WaterWaves.h) land on the drawn surface.
// -1 (the default, and what every test that predates this passes) = the flat level.
HE_RENDERING_API UnderwaterCameraData queryUnderwaterCamera(HorizonWorld& world,
                                                             const glm::vec3& cameraPos,
                                                             double waveClock = -1.0);

// Whether the running backend draws a landscape's water tessellated (IRenderer::SupportsTessellation):
// the backends tell it once they know. Without it the underwater camera query keeps the surface a
// flat plane, because that is what the screen shows. Default: no (Metal, Software).
HE_RENDERING_API void setWaterTessellationAvailable(bool available);
HE_RENDERING_API bool waterTessellationAvailable();

// The caustic net's waterline fade-in (Thema 185 Schritt 3): the body's causticsIntensity
// is multiplied by this smoothstep of the camera's depth below the surface — 0 on the
// line (and above it), 1 from kCausticsFadeInDepth metres down, continuous in between,
// so the net eases in over the first half metre of a dive instead of popping on at the
// waterline. Pure function of the argument; no state.
inline constexpr float kCausticsFadeInDepth = 0.5f;
HE_RENDERING_API float causticsFadeIn(float signedDepth);

// A camera in shallow water (wading, a fly camera on the sand under a few centimetres of lake) is not
// "under water" to the eye: the whole view would turn into the underwater fog, sky included. The
// underwater look (fog, tint, caustics) is therefore scaled by smoothstep(0, kUnderwaterShallowFull,
// the water's depth over the ground at the camera): nothing in ankle-deep water, full from this many
// metres on (a bit above eye height).
inline constexpr float kUnderwaterShallowFull = 1.5f;
HE_RENDERING_API float underwaterShallowFactor(float waterDepthAtCamera);

// The fog's waterline band (Thema 185 Schritt 5): a DRY camera up to kFogDryBandFull
// metres above a body's surface still gets that body's fog density (times this factor,
// 1 in the band, smoothstep down to 0 at kFogDryBandEnd), wet stays false. The pass
// then fogs, per pixel, only where the near plane has sliced the water sheet off (the
// pixel's own near-plane point already lies below the surface plane): the floor that
// shows bare there gets the segment from the plane crossing to the pixel, the way it
// does from a hair below the line. Without that, it showed bright and unfogged at
// +0.5 cm and fully fogged at -0.5 cm — the waterline pop (109 of 255 on every backend,
// docs/underwater-acceptance-2026-10-12.md). Everywhere else nothing changes: the
// translucent water surface is NOT in the depth buffer the pass reads, so fogging every
// pixel below the plane would tint the whole lake seen from above. The per-pixel test
// alone confines the effect to about one near distance above the surface (about twice
// that on D3D and Metal, which rasterise GL's projection into a [0,1] clip); the band
// is the cost gate that keeps the pass off for every other dry frame. 1 for
// signedDepth >= 0.
inline constexpr float kFogDryBandFull = 0.5f;
inline constexpr float kFogDryBandEnd  = 1.0f;
HE_RENDERING_API float fogWaterlineBand(float signedDepth);

// Volumetric fog (Thema 225, plan §2.2): reads the world's EnvironmentComponent
// (first Sky entity, like line ~299's puddleAmount walk — a world without one
// keeps FogVolumeData's defaults, i.e. disabled), converts it through the same
// EnvironmentSettings mapping the renderer push uses (HE::makeEnvironmentSettings),
// and resolves `enabled` via HE::MakeFogVolumeData (FogVolume.h) against the three
// things the component alone cannot know: backend capability, whether the camera
// is underwater this frame, and the render target's aspect ratio. shadowDistance
// clamps the volume's reach to the directional-shadow cascades it will sample.
//
// NOT called from RenderExtractor::extract() yet (plan step 2: host side only,
// no backend reads FogVolumeData) — a standalone function so it is unit-testable
// without a live HorizonWorld/registry walk. Wiring it into extract() and giving
// backends a way to report cameraUnderwater/aspect there is plan step 3+.
HE_RENDERING_API FogVolumeData ExtractFogVolumeData(HorizonWorld& world,
                                                    bool  backendSupportsVolumetricFog,
                                                    bool  cameraUnderwater,
                                                    float aspectWidthOverHeight,
                                                    float shadowDistance);

} // namespace HE

// Reads the ECS world each frame and fills a RenderWorld snapshot.
// This is the ONLY class in HorizonRendering that touches HorizonScene —
// it is compiled into the HorizonRendering DLL; backends only see the
// resulting RenderWorld.
class HE_RENDERING_API RenderExtractor {
public:
    // User-declared and DEFINED IN THE .CPP, never `= default` here. Every
    // backend static lib is compiled with HE_RENDERING_BUILD_DLL (it is linked
    // into the DLL), and MSVC emits the implicit special members of a dllexport
    // class as an exported definition in every such TU. The moment the
    // destructor went non-trivial (m_sectionMaterialMissing) D3D11Renderer.obj
    // and D3D12Renderer.obj each carried their own ctor/dtor, and the editor,
    // which links those libs next to the DLL's import lib, failed with LNK2005.
    // Out-of-line there is exactly one definition, inside HorizonRendering.
    RenderExtractor();
    ~RenderExtractor();
    // The set member makes the implicit copies non-trivial too, so they would
    // hit the same trap the first time a backend copied an extractor. Nobody
    // does; a deleted function emits nothing.
    RenderExtractor(const RenderExtractor&)            = delete;
    RenderExtractor& operator=(const RenderExtractor&) = delete;

    // aspectRatio is needed to build the camera projection matrix and comes
    // from the backend's current swapchain size.
    // editorCam, when non-null and active, overrides the scene camera (used by
    // the editor scene view); its projection is built with aspectRatio so it
    // always matches the viewport. An ACTIVE override also switches on the
    // editor icons (unless its `editorIcons` is off — the viewport's Show
    // flag): one camera-facing quad per light / camera / audio source in
    // outWorld.objects (kEditorIcon*MaterialId), so the scene view can draw
    // and pick entities that have no mesh. Inactive/null = none, which is what
    // play mode and the packaged game get.
    void extract(HorizonWorld& world, RenderWorld& outWorld, float aspectRatio,
                 const EditorCameraOverride* editorCam = nullptr);

    // Only the camera of extract(): outWorld.camera's position, view and
    // projection, exactly as extract() would set them — the same code, so a
    // gizmo or a picking ray drawn from it cannot drift from the picture.
    // Everything else in outWorld is left as it was. Without an active editor
    // camera the scene camera's matrix is read, so transforms are propagated
    // first, as extract() does; the editor camera needs nothing from the world.
    // The editor's Scene window calls this every frame and extract() only when
    // something asks about the objects (Thema 153, Schritt 6).
    void extractCameraOnly(HorizonWorld& world, RenderWorld& outWorld, float aspectRatio,
                           const EditorCameraOverride* editorCam = nullptr);

    // ── Reuse within one frame ──────────────────────────────────────────────
    // A backend that extracts once per pass (Metal: shadow, SSAO, G-buffer,
    // scene — every one of them re-extracts so its draw set and cascade fit
    // match the others; Vulkan: cascades, decal depth, GI, SSAO, scene) walked
    // the whole registry that many times a frame: ~26 ms per walk at 50k
    // entities, 4–5× per frame
    // (docs/world-streaming-baseline-2026-10-06.md §3.2, §5 point 1).
    //
    // Between beginFrame() and endFrame() the world does not change, so the
    // first extract() walks it and the second and later ones find that walk
    // where it was left: IN the RenderWorld the caller passed. Nothing is
    // copied — a copy of the result costs ~14 % of the walk that made it, and
    // used to be paid once for the snapshot and once per reuse
    // (docs/render-extractor-shadow-pass-plan.md §6). That holds as long as
    // every input is the same: the world and HorizonWorld::structureEpoch
    // (a cell streamed in or out, a spawn, a destroy or a reparent between two
    // passes makes the next one walk again), the editor camera (by value),
    // day-night, shadow settings, the content manager and its epoch — and the
    // caller hands in the SAME RenderWorld. Another RenderWorld is another
    // consumer and gets its own walk. The aspect ratio may differ (the SSAO
    // pass extracts at half resolution, rounded): then only what depends on it
    // — the projection, the cascade fit and the local shadow layers — is
    // recomputed in place, exactly as the full walk would, from the scene box
    // of the walk's own fit. Outside a frame (no beginFrame, or after
    // endFrame) nothing is reused, so a caller that never opts in behaves as
    // before.
    //
    // What a pass may do to the RenderWorld between two extracts is what every
    // backend already does after one: replace a bound by the real mesh bound
    // (RenderObject::refineWorldBounds), resolve the material scalars. Both
    // write the same value every time, so the next pass reads what it would
    // have computed itself. A pass that clears, resizes or reassigns what the
    // walk produced is caught (FrameShape) and costs the frame one more walk;
    // an edit in place that is not idempotent is not caught.
    //
    // The world must not be edited between the two calls; that is the whole
    // contract. The renderer's frame encode is the place where that holds.
    // One half of it is checked rather than trusted: which entities exist and
    // where they hang (structureEpoch) is part of the key. Component VALUES
    // are not: a moved transform or a changed material between two extracts
    // of one frame is still not seen.
    void beginFrame();
    void endFrame();

    // RAII for the two above — an EncodeFrame with early returns stays closed.
    class FrameScope
    {
    public:
        explicit FrameScope(RenderExtractor& x) : m_x(x) { m_x.beginFrame(); }
        ~FrameScope() { m_x.endFrame(); }
        FrameScope(const FrameScope&)            = delete;
        FrameScope& operator=(const FrameScope&) = delete;
    private:
        RenderExtractor& m_x;
    };

    // How many extract() calls walked the registry and how many were answered
    // from the frame copy, since construction. For tests and the profiler.
    uint64_t fullExtractCount() const   { return m_fullExtracts; }
    uint64_t reusedExtractCount() const { return m_reusedExtracts; }

    // Populate outWorld.uiObjects from UISystem::extract.
    // Called after extract() when viewport pixel dimensions are known.
    //
    // windowId picks the window whose widgets are wanted; 0 is the main one.
    // The ENTITY ui (a world-space canvas on a component) is only ever the main
    // window's — it belongs to the scene being played, and a tool window that
    // is not looking at the scene has no business drawing its health bar.
    void extractUI(HorizonWorld& world, float vpWidth, float vpHeight, RenderWorld& outWorld,
                   uint32_t windowId = 0);

    // Optional: when set, mesh renderables get each mesh's real object-space AABB
    // (looked up by asset UUID) as their cull bounds — less overdraw / popping and
    // a tighter shadow-frustum fit. When a mesh isn't resident yet or carries no
    // usable bounds the world bounds are left INVALID (= never culled) rather than
    // proxied by a unit cube, so a large mesh can't disappear while in view; the
    // backend fills in the real bounds once it resolves the asset.
    // Called every frame by the backends with the same manager; a DIFFERENT one
    // (another project's content) forgets which section-material paths were
    // missing, since they are missing from a content root that no longer
    // applies — and so does the same one once its contentEpoch() moved (a
    // save, an import, a refresh: the missing file may be there now).
    // Out of line: ContentManager is only forward-declared here.
    void setContentManager(ContentManager* cm);

    // Day-night cycle: when enabled, the extractor drives the sun from the time
    // of day (0..1: 0.25 sunrise, 0.5 noon, 0.75 sunset, 0/1 midnight) instead of
    // the scene light's authored direction — it rotates the first directional
    // light (so shading + shadows follow), adds a second moon light on the
    // opposite arc, and fades each out as its luminary sets. Sun/moon colour and
    // brightness are caller-supplied. Render-time only; the scene ECS is never
    // modified.
    void setDayNight(bool enabled, float timeOfDay,
                     const glm::vec3& sunColor, float sunIntensity,
                     const glm::vec3& moonColor, float moonIntensity,
                     float cloudCoverage)
    {
        m_dayNight       = enabled;
        m_timeOfDay      = timeOfDay;
        m_sunColor       = sunColor;
        m_sunIntensity   = sunIntensity;
        m_moonColor      = moonColor;
        m_moonIntensity  = moonIntensity;
        m_cloudCoverage  = cloudCoverage;
        m_sunTilt        = 0.45f;
        m_seasonLight    = glm::vec3(1.0f);
    }
    // The scene's own sky: the same, plus what the season does to the sun (the arc's lean and
    // the hue its light keeps on geometry). Previews use the overload above and stay summer.
    void setDayNight(const IRenderer::EnvironmentSettings& env)
    {
        setDayNight(env.dayNightCycle, env.timeOfDay, env.sunColor, env.sunIntensity,
                    env.moonColor, env.moonIntensity, env.cloudCoverage);
        m_sunTilt     = env.sunTilt;
        m_seasonLight = env.seasonLight;
    }

    // Directional-light shadow fit (IRenderer::ShadowSettings, pushed by the
    // backends that render cascades): how far from the camera shadows reach,
    // how many cascades slice that range, how the splits are blended between
    // uniform and logarithmic, and the map resolution the texel snap is done
    // against. `resolution` MUST be the size the backend actually allocated,
    // or the snap lands between texels and the shadow edges crawl again. The
    // defaults are the constants this extractor always used, so a backend that
    // never calls this fits its cascades exactly as before.
    void setShadowSettings(float distance, int cascadeCount, float splitLambda, int resolution)
    {
        m_shadowDistance = std::max(distance, 1.0f);
        m_cascadeCount   = std::clamp(cascadeCount, 1, 3);
        m_splitLambda    = std::clamp(splitLambda, 0.0f, 1.0f);
        m_shadowMapRes   = std::max(resolution, 1);
    }

    // Static meshes the cooking analysis cleared are extracted from a flat block
    // (HorizonScene/CookedStatic.h) instead of rebuilt from the registry each walk.
    // Off by default (HE_COOK_STATIC=1 turns it on at construction; a world loaded from a scene
    // exported with the project's cooking setting on asks for it itself, CookedStatic::enabled): the block is a
    // read-only mirror, and a value written to a cooked entity is not seen until
    // un-cooking exists. Needs no FrameKey field: the block follows the structure
    // epoch and the content epoch the key already holds, and a reused walk reads no row.
    void setCookStatic(bool on) { m_cookStatic = on; }

    // The static mesh objects are kept in the RenderWorld across frames and only the entities whose
    // inputs changed are rebuilt (RenderWorld::dirtyObjects). Inputs are compared, not signalled: the
    // transform, the mesh, material and LOD components, and ContentManager::meshMaterialRevision for
    // the assets. HE_EXTRACT_INCREMENTAL=0 turns it off (every walk rebuilds all), HE_EXTRACT_VERIFY=1
    // runs the full walk beside it every frame and logs every object that differs.
    void setIncremental(bool on) { m_incremental = on; }
    bool incremental() const     { return m_incremental; }
    bool verify() const          { return m_verify; }
    void setVerify(bool on)      { m_verify = on; }
    // Objects the verify walk found different from the kept ones, since construction.
    uint64_t verifyMismatchCount() const { return m_verifyMismatches; }

    // Whether the backend implements the volumetric fog passes (IRenderer::Capabilities::
    // supportsVolumetricFog). The walk's RenderWorld::fogVolume.enabled is gated on it, so a
    // backend that never calls this (default false) keeps the analytic fog everywhere.
    void setVolumetricFogCapable(bool capable) { m_fogCapable = capable; }

    // Whether the backend draws RenderWorld::particleBatches (the instanced round sprite of a
    // ParticleGraph, GL, Metal and Vulkan). A backend that never calls this (default false) gets every
    // particle as a billboard RenderObject instead, which its mesh path already draws.
    void setParticleSpritesCapable(bool capable) { m_particleSpritesCapable = capable; }

private:
    bool m_cookStatic = false;
    bool m_incremental = true;
    bool m_verify      = false;
    uint64_t m_verifyMismatches = 0;

    // Overwrites the extracted sun/moon directional lights (and out.ambient /
    // out.sunDirection) from the day-night state pushed via setDayNight.
    // A member because that state lives on the extractor; every other extract()
    // phase is a free function in the .cpp, since none of them need `this`.
    void applyDayNight(RenderWorld& out) const;

    ContentManager* m_contentManager = nullptr;
    // Section material references of loose assets are PATHS (the UUID is only
    // baked at pack time); a draw needs the UUID. A resident material is answered
    // by the ContentManager's own path index every frame (a lookup, never a
    // load), so nothing here can go stale against it. What IS remembered is the
    // failure: a path whose .hasset was not there when first seen, so it is not
    // retried — and logged — every frame. Forgotten when the ContentManager
    // says files may have appeared (contentEpoch, see setContentManager), so a
    // material that appears on disk AFTER first sight is picked up without a
    // restart: one more lookup per missing path per content change. Baked
    // UUIDs never come through.
    std::unordered_set<std::string> m_sectionMaterialMissing;
    uint64_t                        m_sectionMaterialEpoch = 0;
    // Which detail level each foliage plant was drawn with last time: an extractor is
    // one view (the scene view, a preview), and the hysteresis is the view's.
    std::unique_ptr<HE::FoliageLodMemory> m_foliageLod;
    // The foam band of each water obstacle as last built, and what it was built from: a band is built again only
    // when its obstacle, its settings or the water under it changed (the build asks the water ~250 times).
    std::unique_ptr<HE::WaterFoamMemory> m_waterFoam;
    // setShadowSettings() state; defaults = the historical fit constants.
    float     m_shadowDistance = 250.0f;
    bool      m_fogCapable     = false; // setVolumetricFogCapable
    bool      m_particleSpritesCapable = false; // setParticleSpritesCapable
    int       m_cascadeCount   = 3;
    float     m_splitLambda    = 0.5f;
    int       m_shadowMapRes   = HE::kShadowMapResolution;
    bool      m_dayNight       = false;
    float     m_timeOfDay      = 0.5f;
    glm::vec3 m_sunColor       = glm::vec3(1.0f, 0.97f, 0.90f);
    float     m_sunIntensity   = 2.2f;
    glm::vec3 m_moonColor      = glm::vec3(0.55f, 0.65f, 0.95f);
    float     m_moonIntensity  = 0.66f;
    float     m_cloudCoverage  = 0.5f;
    float     m_sunTilt        = 0.45f;            // EnvironmentSettings::sunTilt
    glm::vec3 m_seasonLight    = glm::vec3(1.0f);  // EnvironmentSettings::seasonLight

    // ── Frame reuse (beginFrame/endFrame) ───────────────────────────────────
    // Everything extract() reads besides the registry, captured when the walk
    // was done. A later call reuses the walk only if all of it matches.
    struct FrameKey
    {
        const HorizonWorld*  world = nullptr;
        // HorizonWorld::structureEpoch() (Thema 164, plan 7.2): which entities
        // exist, their parents and the order of siblings. Not component values.
        uint64_t             structureEpoch = 0;
        bool                 hasEditorCam = false;
        EditorCameraOverride editorCam{};
        ContentManager*      contentManager = nullptr;
        uint64_t             materialEpoch  = 0;
        float                shadowDistance = 0.0f;
        int                  cascadeCount   = 0;
        float                splitLambda    = 0.0f;
        int                  shadowMapRes   = 0;
        bool                 dayNight       = false;
        float                timeOfDay      = 0.0f;
        glm::vec3            sunColor{ 0.0f };
        float                sunIntensity   = 0.0f;
        glm::vec3            moonColor{ 0.0f };
        float                moonIntensity  = 0.0f;
        float                cloudCoverage  = 0.0f;
        float                sunTilt        = 0.0f;
        glm::vec3            seasonLight{ 0.0f };
        // The Environment's wind, which the water material's wave knobs follow
        // (water::windTrain): a wind change re-walks the frame.
        bool                 windOn         = false;
        float                windDirection  = 0.0f;
        float                windSpeed      = 0.0f;
    };
    // What the walk's RenderWorld looked like when the walk ended: its object
    // array and how many of everything it holds. A caller that cleared,
    // resized or reassigned it since no longer holds the walk (anything but the
    // in-place edits described at beginFrame()), and extract() sees it here.
    struct FrameShape
    {
        const void* objects        = nullptr;
        size_t      objectCount    = 0;
        size_t      skinnedCount   = 0;
        size_t      blockCount     = 0;
        size_t      lightCount     = 0;
        size_t      decalCount     = 0;
        size_t      particleCount  = 0;
        size_t      ribbonCount    = 0;
        size_t      landscapeCount = 0;
    };
    FrameKey makeFrameKey(const HorizonWorld& world, const EditorCameraOverride* editorCam) const;
    static bool sameFrameKey(const FrameKey& a, const FrameKey& b);
    static FrameShape frameShapeOf(const RenderWorld& w);
    static bool sameFrameShape(const FrameShape& a, const FrameShape& b);

    bool               m_frameArmed     = false;   // inside beginFrame/endFrame
    bool               m_frameCached    = false;   // *m_frameOut holds a full walk
    float              m_frameAspect    = 0.0f;    // the aspect it holds right now
    FrameKey           m_frameKey{};
    FrameShape         m_frameShape{};
    const RenderWorld* m_frameOut       = nullptr; // the caller's RenderWorld the walk went into
    // The one input of the cascade fit that does not depend on the aspect: the
    // union of the shadow-relevant object bounds as the walk seeded them. Kept
    // so the aspect-dependent tail can be rerun in place after the backends
    // refined those bounds, and still land on what a full walk would have.
    HE::AABB           m_frameShadowBox{};
    bool               m_frameShadowBoxKnown = false;
    uint64_t           m_fullExtracts   = 0;
    uint64_t           m_reusedExtracts = 0;
};
