#pragma once
#include <Diagnostics/HardwareInfo.h>   // HE::GpuInfo (GetAdapterInfo)
#include "Renderer/GpuDrivenCaps.h"   // HE::GpuDrivenCaps (GetGpuDrivenCaps)
#include "Types/Defines.h"
#include "Types/Enums.h" // HE::RenderPath
#include "Types/UUID.h"
#include "DebugDraw/DebugDraw.h"
#include "Renderer/EnvironmentSettings.h" // IRenderer::EnvironmentSettings (aliased below)
#include "Renderer/UIRenderObject.h"     // RenderWidgetThumbnail takes UI draw quads
#include "Renderer/WaterRipples.h"       // SetWaterRipples: the rings the water material reads
#include "Renderer/LandscapeRenderFrame.h" // SetLandscapeProvider: the world-scale landscape's per-frame data
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>   // worldPreviewProjection (below)
#include <cmath>
#include <functional>
#include <memory>
#include <vector>
#include <cstdint>

namespace HE { class Window; }
class HorizonWorld;
class ContentManager;

// ─── EditorCameraOverride ───────────────────────────────────────────────────
// When active, the RenderExtractor uses this camera instead of scanning the
// scene for a CameraComponent. The editor owns the orbit/fly state and pushes
// the resulting view matrix here every frame; the projection is rebuilt by the
// extractor with the backend's current aspect ratio so it always matches the
// viewport size exactly.
// The tile landscape's ground in the passes besides the scene's (IRenderer::Capabilities::landscapePassMask).
constexpr uint32_t kLandscapePassShadow   = 1u << 0;   // casts into the cascades and the local shadow layers
constexpr uint32_t kLandscapePassGi       = 1u << 1;   // GI: the pre-pass (takes ray-traced shadows) and the ray structure (casts them)
constexpr uint32_t kLandscapePassSsao     = 1u << 2;   // ambient occlusion sees the ground
constexpr uint32_t kLandscapePassVelocity = 1u << 3;   // TAA / motion blur velocity
constexpr uint32_t kLandscapePassGBuffer  = 1u << 4;   // drawn into the G-buffer on a deferred frame (not forward on top of it)
constexpr uint32_t kLandscapePassAll      = 31u;

struct EditorCameraOverride
{
    bool      active       = false;
    glm::mat4 view         = glm::mat4(1.0f);
    glm::vec3 position     = glm::vec3(0.0f);
    float     fovDegrees   = 60.0f;
    float     nearPlane    = 0.1f;
    float     farPlane     = 5000.0f;
    bool      orthographic = false;
    // Half the visible height of an orthographic view, world units (the width
    // follows the viewport's aspect). Only read when `orthographic` is set.
    float     orthoHalfHeight = 5.0f;
    // Whether the extractor adds the editor's icon billboards (one camera-facing
    // quad per light / camera / audio source) to the scene. Only read while
    // `active`; the editor's Show flags switch it off, a headless dump and the
    // asset viewports leave it on. Travels here rather than as renderer state
    // because the same override feeds the panel's own pick extract, and the
    // picker must see exactly the quads the frame drew.
    bool      editorIcons  = true;
    // RenderSceneImage only: the picture is the materials' own output, untouched. An unlit material's colour
    // comes back byte for byte (no tonemap, gamma, bloom, SSAO, AA, depth of field, reflections or GI), which
    // is what a baker needs when it photographs a material's albedo or a data view. Forward path only.
    bool      rawOutput    = false;
    // With rawOutput: the colour is written sRGB-encoded (the exact curve), for a picture that becomes an sRGB
    // texture. Without it the 8 bits hold the linear value, which is what data views (normals, roughness) want.
    bool      rawSrgb      = false;
    // RenderSceneImage only (Runtime Virtual Textures, Thema 333): >= 0 sends the finished picture, on the GPU and
    // without a readback, into slice `rvtSlot` of layer `rvtLayer` of the pool CreateRvtPool made. The picture must be
    // exactly the pool's page size; `rgba` stays empty and the call returns true. Layer 0 is read as sRGB (use rawSrgb),
    // layers 1 and 2 as plain data.
    int       rvtSlot      = -1;
    int       rvtLayer     = 0;
    // With rvtSlot >= 0: draw every object of the world with this material (null = the objects' own). The page of a virtual
    // texture is one world seen three times, once per layer view; with the material here instead of written into the
    // world's components, the three views extract the same scene and the renderer walks it once (the extractor's
    // beginFrame reuse). It also keeps a far-LOD stand-in material (the baked far landscape) out of a page.
    HE::UUID  rvtMaterial;
    // With rvtSlot >= 0: the page is the TILE landscape's (SetLandscapeProvider), whose ground is then drawn with rvtMaterial.
    // False: a page of meshes, and the tile ground stays out of it.
    // With rvtSlot < 0 (Capabilities::landscapeGroundImage): the tile ground drawn with rvtMaterial into the image RenderSceneImage
    // reads back, never from the far image or the virtual texture: the far image is baked from this (the editor's LandscapeFarBake).
    bool      rvtTileGround = false;
};

// ─── WorldPreviewEnv ────────────────────────────────────────────────────────
// What the sky does in a RenderWorldPreview. Off by default: the class editor's
// viewport wants a neutral gray studio, where a sunset would only be a coloured
// cast over the thing being authored. A mesh viewer wants the opposite — you
// look at a mesh to judge how it CATCHES light, and one flat headlight answers
// that badly.
struct WorldPreviewEnv
{
    bool  sky           = false;   // the scene's procedural sky + a sun at `timeOfDay`
    float timeOfDay     = 0.5f;    // 0..1 — 0.25 sunrise, 0.5 noon, 0.75 sunset, 0/1 midnight
    float cloudCoverage = 0.35f;   // feeds the same overcast dimming the scene uses
    bool  grid          = true;    // ground plane + grid + origin marker
};

// ─── World-preview projection ───────────────────────────────────────────────
// THE projection every RenderWorldPreview builds, and the one its caller has to
// be able to rebuild: the panel draws gizmos, collider outlines and its picking
// ray in the same space the backend just rendered in, and a second, subtly
// different copy of this rule puts the handles next to the object instead of on
// it. One function, called by the backends and by the editor.
//
// The clamp is the part that is not just glm::perspective. `fovDegrees` is a
// VERTICAL angle, so on a wide pane the horizontal angle is the one that grows:
// a scene camera's 60° vertical becomes 100° horizontal at 3:1, and a ~100°
// lens is a wide-angle lens — straight edges near the border stretch, and the
// stretch slides across the object as the camera moves, which is exactly the
// "the view is curved" an asset viewport gets reported for. Capping the
// HORIZONTAL angle (and letting the vertical one narrow to keep it) is the
// standard Hor+ rule; below the cap nothing changes at all.
//
// Narrowing is safe for culling: the drawn frustum only ever SHRINKS against
// the one the extractor culls with, so nothing visible can be culled away.
constexpr float kWorldPreviewMaxHorizontalFov = 75.0f;

inline float worldPreviewVerticalFov(float fovDegrees, float aspect)
{
    constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
    if (!(aspect > 0.0f)) return fovDegrees;
    const float maxTanX = std::tan(kWorldPreviewMaxHorizontalFov * 0.5f * kDeg2Rad);
    const float tanY    = std::tan(fovDegrees * 0.5f * kDeg2Rad);
    if (tanY * aspect <= maxTanX) return fovDegrees;   // the pane is not wide enough to matter
    return 2.0f * std::atan(maxTanX / aspect) / kDeg2Rad;
}

inline glm::mat4 worldPreviewProjection(const EditorCameraOverride& camera, float aspect)
{
    // An orthographic camera (a secondary Top / Front / Side viewport) uses the
    // SAME rule the scene extractor culls with — the near plane a whole far
    // distance behind the camera, see RenderExtractor::extractCamera — because
    // the preview's own extract runs with this override and drops what the
    // drawn matrix would not show. The Hor+ cap is a lens thing and does not
    // apply: parallel rays do not stretch at the border.
    if (camera.orthographic)
    {
        const float oh = camera.orthoHalfHeight;
        return glm::ortho(-aspect * oh, aspect * oh, -oh, oh,
                          -camera.farPlane, camera.farPlane);
    }
    return glm::perspective(
        glm::radians(worldPreviewVerticalFov(camera.fovDegrees, aspect)),
        aspect, camera.nearPlane, camera.farPlane);
}

// One fully-resolved particle for RenderParticlePreview — position/size/color/
// alpha already interpolated over the particle's lifetime by the caller (the
// Particle Graph Editor, which owns the live scratch simulation via
// ParticleSystem::stepPool). The renderer just draws camera-facing billboards.
struct ParticlePreviewInstance
{
    glm::vec3 position;
    float     size  = 0.0f;
    glm::vec3 color = glm::vec3(1.0f);
    float     alpha = 1.0f;
};

// Which asset an IRenderer::RenderAssetThumbnail call is being asked to draw.
// Deliberately a small closed set rather than "any AssetType": a thumbnail needs
// a geometric/shaded representation, which only these three have.
enum class ThumbnailKind
{
    Material     = 0, // the material on a unit sphere
    StaticMesh   = 1, // the mesh itself, camera auto-framed on its bounds
    SkeletalMesh = 2, // the mesh in bind pose (no clip evaluated)
};

// ─── Anti-aliasing method (docs/anti-aliasing-plan.md) ──────────────────────
// The values are PERSISTED in the project config ("AntiAliasing"), so the
// numbering is frozen — append, never renumber. A backend that cannot do a mode
// falls back to the best one it has (see IRenderer::Capabilities), which is why
// the enum is ordered by increasing requirements rather than by quality.
namespace HE
{
enum class AAMethod : int
{
    Off     = 0, // straight blit — the post chain still runs, nothing is smoothed
    FXAA    = 1, // Lottes 3x3 luma edge blend (default; what the engine always did)
    SMAA    = 2, // edge detect + pattern classification + coverage blend
    TAA     = 3, // jittered projection + velocity reprojection + history
    MetalFX = 4, // MTLFXTemporalScaler (Apple Silicon) — TAA quality from the OS
    FSR     = 5, // AMD FSR (FidelityFX API: FSR 3.1.x, FSR 4 on RDNA 4), D3D12 / Vulkan; the SDK's runtime DLLs
                 // (docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md)
    DLSS    = 6, // NVIDIA DLSS Super Resolution / DLAA (RTX) through NVIDIA Streamline, D3D12 / Vulkan / D3D11 (supportsDLSS)
    XeSS    = 7, // Intel XeSS Super Resolution, D3D12 / Vulkan (supportsXeSS)
};

// ─── Viewport view mode ──────────────────────────────────────────────────────
// How the scene is DRAWN, as opposed to where it is looked at from (that is the
// camera). Lit is the game's image; everything else is a way of seeing one
// aspect of it on its own. A renderer-wide flag rather than a camera property:
// it is about the pass setup (fill mode, shading, which target the resolve
// shows), and it applies to whatever camera drives the frame, so a wireframe
// view stays a wireframe view while the scene plays.
//   Unlit      — base colour only: no lights, no shadow, no ambient, no fog.
//                The way to see what a texture actually holds.
//   Wireframe  — triangle edges, unlit. Sky and particles stay as they are.
//   GBuffer*   — one G-buffer attachment straight to the screen. Deferred path
//                only: the forward path has no G-buffer, so a backend that is
//                forward this frame draws Lit instead (see resolveViewMode).
//   RvtDebug   — the Runtime Virtual Texture page map (RVT 2.0 step 5): the scene is
//                drawn unlit and a landscape read from pages shows each page by its
//                mip, with page borders and marks for stale / fallback / missing
//                pages. Not a pass: the lookup in RvtLookup.h reads the same table
//                and branches on heLight.viewMode.y. A landscape without RVT is just
//                shown unlit.
//   Clusters   — every triangle drawn from a cluster DAG (gpu-driven step 12) in its
//                cluster's colour, on top of the lit image; what is not drawn as
//                clusters keeps its lit look. ClusterLod colours by DAG level instead
//                (0 = source triangles green, 1 yellow, 2 orange, 3 red, 4 pink, 5 magenta,
//                6 purple, 7 and coarser blue).
//                A pass after the scene on Metal and Vulkan, with cluster LOD on; GL and
//                D3D draw no clusters and show Lit.
// Append-only: the values travel through the headless dump knobs.
enum class ViewMode : int
{
    Lit                   = 0,
    Unlit                 = 1,
    Wireframe             = 2,
    GBufferBaseColor      = 3,
    GBufferNormal         = 4,
    GBufferRoughSpecMetal = 5, // r = roughness, g = specular, b = metallic
    GBufferEmissive       = 6,
    RvtDebug              = 7,
    Clusters              = 8,
    ClusterLod            = 9,
};
constexpr int kViewModeCount = 10;

inline bool viewModeIsGBuffer(ViewMode m)
{
    return m >= ViewMode::GBufferBaseColor && m <= ViewMode::GBufferEmissive;
}

// Which G-buffer attachment a mode shows, as the resolve shader's debug index
// (HeResolve.depthParams.w): 1 BaseColor, 2 Normal, 3 Rough/Spec/Metal,
// 4 Emissive — 0 for every mode that is not a G-buffer view.
inline int viewModeGBufferIndex(ViewMode m)
{
    return viewModeIsGBuffer(m)
        ? static_cast<int>(m) - static_cast<int>(ViewMode::GBufferBaseColor) + 1 : 0;
}

// The one place the fallback lives: a G-buffer view without a G-buffer is Lit.
// `deferred` = the backend is actually rendering the deferred path this frame
// (its own decision, after the capability gate — not what was requested).
inline ViewMode resolveViewMode(ViewMode requested, bool deferred)
{
    const int v = static_cast<int>(requested);
    if (v < 0 || v >= kViewModeCount) return ViewMode::Lit;
    if (viewModeIsGBuffer(requested) && !deferred) return ViewMode::Lit;
    return requested;
}

inline const char* viewModeName(ViewMode m)
{
    switch (m)
    {
    case ViewMode::Lit:                   return "Lit";
    case ViewMode::Unlit:                 return "Unlit";
    case ViewMode::Wireframe:             return "Wireframe";
    case ViewMode::GBufferBaseColor:      return "Base Color";
    case ViewMode::GBufferNormal:         return "Normals";
    case ViewMode::GBufferRoughSpecMetal: return "Rough / Spec / Metal";
    case ViewMode::GBufferEmissive:       return "Emissive";
    case ViewMode::RvtDebug:              return "Virtual Texture";
    case ViewMode::Clusters:              return "Clusters";
    case ViewMode::ClusterLod:            return "Cluster LOD";
    }
    return "Lit";
}
} // namespace HE

// ─── IRenderer ────────────────────────────────────────────────────────────────
// Pure interface — lives in HorizonCore so Application can hold a renderer
// without creating a circular dependency with HorizonRendering.
// Backends are implemented in HorizonRendering and chosen via RendererFactory.

class HE_API IRenderer
{
public:
    struct Capabilities
    {
        bool supportsShadows        = false;
        bool supportsPostProcessing = false;
        bool supportsHDR            = false;
        // GPU-simulated weather particles. True only on backends that implement
        // the GPU precipitation path; the editor greys out the toggle when false.
        // OpenGL (transform feedback, core in 4.1) and Metal (compute kernel)
        // report true; D3D11/D3D12/Vulkan report false and stay on the CPU pool.
        bool supportsGpuParticles   = false;
        // Ray-traced DDGI (dynamic diffuse global illumination). Metal-only, and
        // only when the device + OS actually support GPU ray tracing (checked once
        // at Initialize() — see MetalRenderer::QueryRaytracingSupport). False on
        // every other backend; the editor greys out the GI toggle when false and
        // the backend keeps rendering CSM shadows + AO/ambient as today.
        bool supportsGlobalIllumination = false;
        // Deferred render path (G-buffer + fullscreen lighting resolve, see
        // docs/deferred-renderer-plan.md). Metal, OpenGL, D3D11, D3D12 and
        // Vulkan when built with the shader cross-compiler (the resolve shader is
        // generated from the shared lighting preamble at runtime); the editor
        // greys out the Render Path combo when false and the backend stays
        // forward regardless of SetRenderPath. What each backend's deferred
        // frame does and does not run (decals, SSR, AO) is plan §10.3/§10.12.
        bool supportsDeferredRendering = false;
        // RenderSceneImage honours EditorCameraOverride::rawOutput / rawSrgb: the picture is the materials' own
        // colour, no tonemap, bloom, AA or other post. The far-landscape bake needs it (Thema 228).
        bool supportsRawCapture = false;
        // The tile landscape's far data can change without the landscape being another one: the backend looks at
        // LandscapeRenderStatic::coarseRevision and makes its coarse images (and far image) again, of whatever size they
        // now are, while the tile atlas and the slot table stay. With it a render window that moves, and a brush stroke,
        // never send the near ground back to the far levels. False = the application has to announce such a change as a
        // new landscape (LandscapeRuntime::setWindowKeepsAtlas), which empties the atlas once.
        bool landscapeCoarseRevision = false;
        // The tile landscape is drawn with LandscapeRenderFrame::materialId (the material's fragment, weights from the tile atlas),
        // so the ground is lit, shadowed and fogged like every other surface. false: the fixed layer blend, whatever the frame names.
        bool landscapeMaterial = false;
        // ... and the ground is in the backend's other geometry passes as well: it casts into the shadow maps, is in the GI
        // pre-pass and the ray structure, in the SSAO and velocity passes, and in the G-buffer on a deferred frame. Without it
        // the ground receives (shadows of meshes, fog, the lighting) but does not cast, occlude or report motion.
        bool landscapePasses = false;
        // Which of those passes the backend has, one bit each (kLandscapePass*): a backend that is part of the way there says
        // so here and leaves landscapePasses false until it has them all. landscapePasses true means every bit.
        uint32_t landscapePassMask = 0;
        // SetRvtTileGround / EditorCameraOverride::rvtTileGround work: the tile landscape's ground can be painted into virtual
        // texture pages and drawn from them. Without it the ground is computed in place.
        bool landscapeRvt = false;
        // SetRvtTileGroundFar works: a second, coarser volume is read around the first. Without it the ground beyond the first
        // volume is computed in place.
        bool landscapeRvtFarTier = false;
        // The tile landscape's patches with LandscapeRenderPatch::skirt are drawn with their skirts (LandscapeRenderStatic::
        // skirtIndices), in every pass that draws the ground. Only then may the owner turn LandscapeRuntime::setReliefLod on.
        bool landscapeSkirts = false;
        // EditorCameraOverride::rvtTileGround with rvtSlot < 0 works: the tile ground's material (a layer view) is read back from
        // RenderSceneImage, the far image is baked from it. Without it the far image is painted from the layer weights.
        bool landscapeGroundImage = false;
        // CreateRvtPool / EditorCameraOverride::rvtSlot work: the backend can hold the page pool of the Runtime
        // Virtual Textures and fill a slice of it from RenderSceneImage (Thema 333). False = the landscape keeps
        // running its material directly.
        bool supportsRvt = false;
        // Screen-space reflections (docs/ssr-plan.md, docs/ssr-cross-backend-
        // plan.md). Metal (in the deferred tile path: lag-free, from the stored
        // G-buffer), OpenGL and D3D11/D3D12/Vulkan (forward trace against last
        // frame's HDR; the D3D/Vulkan deferred frame composites the same trace
        // in the resolve, GL's deferred frame runs none).
        // The editor greys out the SSR toggle when false.
        bool supportsScreenSpaceReflections = false;
        // Ray-traced GI reflections (docs/gi-reflections-plan.md): specular rays
        // against the GI acceleration structure, hit-shaded from the DDGI probe
        // field. Metal composites them UNDER SSR (filling its off-screen gaps)
        // in the deferred tile path and needs hardware ray tracing; OpenGL
        // (§10, GL 4.3+ = Windows/Linux) composites in the shading pass itself,
        // so BOTH render paths work there and there is no SSR to sit under.
        bool supportsGIReflections = false;
        // Temporal anti-aliasing (docs/anti-aliasing-plan.md, A2+A3): needs a
        // velocity buffer and a jittered projection, so a backend reports this
        // only once it writes both. Off/FXAA/SMAA work everywhere and are not
        // gated. The editor greys out the TAA entry in the AA combo when false
        // and the backend falls back to SMAA.
        bool supportsTemporalAA = false;
        // MetalFX temporal scaling (A5). Metal on Apple Silicon with a macOS
        // that has MTLFXTemporalScaler; implies supportsTemporalAA (same inputs).
        bool supportsMetalFX = false;
        // AMD FSR upscaling / native AA: the FSR runtime DLLs loaded and a context made for this device. Implies
        // supportsTemporalAA (the same jitter and velocity feed it).
        bool supportsFSR = false;
        // NVIDIA DLSS (D3D12 / Vulkan through Streamline, RTX GPUs; D3D11 at native size) / Intel XeSS (D3D12 / Vulkan,
        // SM 6.4 DP4a or Intel XMX) super resolution; the
        // editor lists an unsupported one greyed out.
        bool supportsDLSS = false;
        bool supportsXeSS = false;
        // AntiAliasingSettings::renderScale sizes the scene targets (render below the window, upscale after). Off =
        // the backend ignores it and renders at the viewport size; the editor greys the slider, Rendering.<Tech>.Upscaling.availableModes
        // answers NativeAA only.
        bool supportsRenderScale = false;
        // Frame generation: the most frames shown per rendered one (2 = one generated in between). 1 = none.
        // maxFrameGeneration is FSR's (with FSR as the upscaler) or Metal's MetalFX interpolation (with MetalFX; macOS 26),
        // maxFrameGenerationDLSS NVIDIA DLSS-G's (with DLSS; more than 2x on GPUs with multi frame generation).
        int  maxFrameGeneration = 1;
        int  maxFrameGenerationDLSS = 1;
        int  maxFrameGenerationXeSS = 1;   // Intel XeSS-FG's (with XeSS; D3D12; 2x on non-Intel GPUs)
        // NVIDIA dynamic multi frame generation (DLSS-G's eDynamic: the multiplier follows the display rate, up to the
        // chosen one; SetFrameGenerationDynamic).
        bool dynamicFrameGenerationDLSS = false;
        // NVIDIA Reflex low latency (D3D12 / Vulkan with Streamline on an NVIDIA GPU; SetLowLatencyMode).
        bool supportsReflex = false;
        // AMD Anti-Lag 2 (D3D11 / D3D12 / Vulkan on an AMD GPU whose driver offers it; SetLowLatencyMode >= 1 = on).
        bool supportsAntiLag = false;
        // Intel XeLL on its own, without XeSS frame generation (D3D12 on an Intel GPU; SetLowLatencyMode >= 1 = on).
        bool supportsXeLL = false;
        // A second window with its own widget tree (docs/he-apps-plan.md §13.3).
        // Reported by the backends that actually DRAW into one: Software (its own
        // SDL surface per window) and Metal (a layer per window). OpenGL, Vulkan
        // and D3D leave it false — their RenderWindow either clears black or
        // redraws the scene, and a window that opens onto that is worse than a
        // window that refuses to open. `window.open` refuses in one place from
        // this flag rather than each backend inventing its own excuse.
        bool supportsSecondaryWindows = false;
        // Volumetric fog (Thema 225, docs/volumetric-fog-plan.md): the froxel-grid
        // Inject/Integrate/Apply passes, vs. the analytic height-fog formula every
        // backend already has. False everywhere until a backend implements it
        // (Metal/OpenGL/Vulkan/D3D11/D3D12 — plan steps 3-6); Software stays false,
        // it draws no 3D. The extractor (RenderWorld.h's FogVolumeData) gates
        // `enabled` on this, and the editor greys out fogMode's volumetric choice
        // when false — a scene authored with fogMode=1 still loads and plays, it
        // just renders with the analytic fallback on a backend without this.
        bool supportsVolumetricFog = false;
    };

    // Overlay callback: called by the backend at the correct point inside the
    // active render pass / command list so an overlay (e.g. ImGui) can inject
    // its draw calls without the renderer knowing about the overlay library.
    // context is a backend-specific pointer (cmdList for D3D12, VkCommandBuffer*
    // for Vulkan, nullptr for OpenGL/D3D11 which read state from globals).
    using OverlayCallback = std::function<void(void* context)>;

    virtual ~IRenderer() = default;

    // Called once after the primary window is open.
    virtual void Initialize(HE::Window* window) = 0;
    virtual void Shutdown()                     = 0;
    // Called every frame for the primary window.
    virtual void Render()                        = 0;
    virtual Capabilities GetCapabilities() const = 0;
    // The GPU this renderer runs on (name, vendor, driver, video memory, API), filled by Initialize().
    // Empty before that. The application hands it to HE::setGpuInfo so scripts and the editor's
    // Hardware page can show it (Thema 337).
    HE::GpuInfo GetAdapterInfo() const { return m_adapterInfo; }
    // What the device offers a GPU-driven frame (indirect draws, bindless, 64-bit atomics, mesh shaders; Thema 384),
    // from real queries in Initialize(). All false before that and on the Software backend.
    HE::GpuDrivenCaps GetGpuDrivenCaps() const { return m_gpuDriven; }

    // Why GI reflections cannot run although Capabilities::supportsGIReflections says the
    // backend has them: the pipelines are built on the first GI frame, so a driver that
    // refuses them (or a package without their shaders) is only known afterwards. Empty
    // while everything is fine or not yet tried. The settings panel shows it under the
    // checkbox; before, the switch simply did nothing.
    virtual std::string GIReflectionsInactiveReason() const { return {}; }

    // Blocks until the primary window can take another frame (Metal: acquires
    // the next drawable). Application::Run calls it at the top of the frame,
    // BEFORE input is polled — so the wait for a free swapchain image lands in
    // front of the input sample instead of between it and the GPU, and the
    // input a frame shows is as young as the pipeline allows. Must be
    // idempotent: a frame that ends up not presenting (event-driven mode)
    // keeps what it acquired for the next one. Default: nothing, the backend
    // keeps waiting inside Render()/Present as before.
    virtual void WaitForFrame() {}

    // ── Profiler GPU stats ─────────────────────────────────────────────────
    // Per-frame GPU timing + counters, pulled by the EngineProfiler when a
    // capture is recording (never on the hot path otherwise). GPU times are
    // measured with backend timer queries and are typically 1–N frames behind
    // the CPU; the profiler attributes them to the frame it reads them on.
    // `name` pointers are static string literals owned by the backend.
    //   gpuFrameMs < 0  → GPU timing unavailable on this backend/driver.
    //   passes          → per-pass breakdown (Shadow / SSAO / Scene=Sky+Clouds /
    //                     Bloom / Tonemap / …) — the cost breakdown that matters.
    //   approx = true → a draw-boundary interval inside one render encoder (an
    //   intra-"Scene" element split). Tile-deferred fragment work on TBDR GPUs
    //   makes such sub-encoder deltas approximate, not exact — the profiler marks
    //   them so they are never read as authoritative pass costs.
    struct GpuPassTime { const char* name = ""; double ms = 0.0; bool approx = false; };
    struct FrameGpuStats
    {
        double                   gpuFrameMs = -1.0;
        std::vector<GpuPassTime> passes;
        uint32_t drawCalls = 0, triangles = 0, visibleObjects = 0, totalObjects = 0;
        // Objects the occlusion culler removed from the frustum-visible set this
        // frame (0 when it is off). visibleObjects already excludes them.
        uint32_t occlusionCulled = 0;
        // Images the display gets per rendered frame: 2 while frame generation shows a generated one in between
        // (Metal's MetalFX interpolation), else 1. The stats card shows the rate that follows from it.
        uint32_t framesShown = 1;
        double   vramUsedMB = 0.0, vramBudgetMB = 0.0;
        // Which GPU-timing path actually produced `passes` this frame (a static
        // literal): "detailed" (one cmdbuf/pass, serialized, exclusive+additive),
        // "counter" (stage-boundary spans — overlap on TBDR), "whole-frame" (no
        // per-pass), or "" (none). Recorded so a dump says what RAN, not what was
        // requested — the request flag can't catch an engage bug.
        const char* gpuTimingMode = "";
    };
    virtual FrameGpuStats GetFrameGpuStats() const { return {}; }

    // ── Multi-window support (optional – backends may override) ────────────
    // Attach a secondary window so the renderer can create an additional
    // swap-chain / framebuffer for it.  Called once after the window is open.
    virtual void AttachWindow(HE::Window* /*window*/)  {}
    // Detach and destroy the swap-chain for the given secondary window.
    virtual void DetachWindow(HE::Window* /*window*/)  {}
    // Present / render a single secondary window.  Called once per frame
    // after Render() has run for the primary window.
    virtual void RenderWindow(HE::Window* /*window*/)  {}

    // Optional overlay injection — set once after Initialize(), before first Render().
    void SetOverlayCallback(OverlayCallback cb) { m_overlayCallback = std::move(cb); }

    // Scene to render. Set by Application whenever the active world changes.
    // Opaque to HorizonCore — only HorizonRendering's RenderExtractor reads it.
    virtual void SetWorld(HorizonWorld* world) { m_world = world; }

    // Asset source for resolving mesh/texture UUIDs to CPU data. Set once by
    // Application before the first Render(). Backends upload on first sight.
    virtual void SetContentManager(ContentManager* cm) { m_contentManager = cm; }

    // Enable or disable vertical synchronisation.
    // Backends recreate swapchains or change swap intervals as needed.
    virtual void SetVSync(bool enabled) { (void)enabled; }

    // ── Editor camera override ─────────────────────────────────────────────
    // Set by the editor each frame so the scene view is driven by the orbit/
    // fly camera rather than a scene CameraComponent. Cleared (active=false)
    // returns control to the scene camera. Read by the backends when they
    // call the RenderExtractor.
    virtual void SetEditorCamera(const EditorCameraOverride& cam) { m_editorCamera = cam; }
    const EditorCameraOverride& GetEditorCamera() const { return m_editorCamera; }

    // ── Bloom / post-process settings ──────────────────────────────────────
    // Pushed by the editor from its preferences. Backends that implement bloom
    // (GL, Metal) honour it; others ignore it. Defaults match the built-in
    // always-on behaviour.
    struct BloomSettings
    {
        bool  enabled   = true;
        float threshold = 1.0f;   // luminance above which pixels bloom
        float intensity = 0.6f;   // how strongly the blurred bloom is added back
    };
    virtual void SetBloomSettings(const BloomSettings& /*settings*/) {}

    // ── Anti-aliasing (docs/anti-aliasing-plan.md) ─────────────────────────
    // Pushed by the editor from its preferences and by the packaged game's
    // GlobalState read, like bloom/SSAO. Every backend has SOME final post pass
    // (the one that moves the tonemapped LDR image into the output target), so
    // "Off" is that pass running a straight blit — never a skipped pass, which
    // would leave the output target unwritten.
    //
    // `method` holds an AAMethod. A backend that lacks the requested mode falls
    // back to the best it has (TAA/MetalFX → SMAA → FXAA), so a config written on
    // a Metal machine still opens on a D3D11 one.
    struct AntiAliasingSettings
    {
        int   method    = static_cast<int>(HE::AAMethod::FXAA);
        // Post-resolve sharpen, temporal modes only (TAA prints softer than the
        // spatial filters by construction). 0 = none.
        float sharpness = 0.35f;
        // Render-resolution multiplier (A4). < 1 renders smaller and upscales
        // (TAA becomes TAAU), > 1 is supersampling. 1 = off, and off means the
        // scene targets are exactly the viewport size, as before.
        float renderScale = 1.0f;
        // Specular-/normal-map anti-aliasing (A6): widen the roughness by the
        // normal variance inside the pixel so glancing highlights stop crawling.
        // Independent of `method` — it fixes shading aliasing, which no edge
        // filter can see. Off = byte-identical to the feature not existing.
        bool  specularAA         = true;
        float specularAAStrength = 1.0f;  // 0 … 2, scales the variance term
    };
    virtual void SetAntiAliasingSettings(const AntiAliasingSettings& /*settings*/) {}
    // Frame generation (Capabilities::maxFrameGeneration): frames shown per rendered one, 1 = off. Only the packaged
    // game's swapchain generates (the editor viewport is no swapchain), and only with FSR (D3D12 / Vulkan), DLSS or
    // MetalFX (Metal, with the display's sync on) as the AA method.
    virtual void SetFrameGeneration(int /*multiplier*/) {}
    // NVIDIA Reflex low latency (Capabilities::supportsReflex): 0 off, 1 on, 2 on + boost. With DLSS frame generation the
    // backend keeps it at least on (NVIDIA requires it).
    virtual void SetLowLatencyMode(int /*mode*/) {}

    // The one place the fallback chain lives, so five backends cannot disagree
    // about what "TAA on a machine without TAA" means. `caps` is normally the
    // backend's own GetCapabilities().
    static HE::AAMethod ResolveAAMethod(int requested, const Capabilities& caps)
    {
        if (requested < 0 || requested > static_cast<int>(HE::AAMethod::XeSS))
            return HE::AAMethod::FXAA;
        HE::AAMethod m = static_cast<HE::AAMethod>(requested);
        // A vendor upscaler that is not there becomes the one that runs on every GPU, then the chain below.
        if (m == HE::AAMethod::DLSS    && !caps.supportsDLSS)        m = HE::AAMethod::FSR;
        if (m == HE::AAMethod::XeSS    && !caps.supportsXeSS)        m = HE::AAMethod::FSR;
        if (m == HE::AAMethod::FSR     && !caps.supportsFSR)         m = caps.supportsMetalFX ? HE::AAMethod::MetalFX : HE::AAMethod::TAA;
        if (m == HE::AAMethod::MetalFX && !caps.supportsMetalFX)     m = HE::AAMethod::TAA;
        if (m == HE::AAMethod::TAA     && !caps.supportsTemporalAA)  m = HE::AAMethod::SMAA;
        return m;
    }

    // One axis of the scene's render size for an upscaler: the display axis times the scale, rounded, never 0. The scale
    // is clamped to [1/4, 1] — an upscaler renders smaller, never larger (supersampling is not an upscaler's job).
    static uint32_t UpscaleRenderSize(uint32_t display, float scale)
    {
        const float s = scale > 0.25f ? (scale < 1.0f ? scale : 1.0f) : 0.25f;   // NaN lands on 1/4 too
        const uint32_t r = static_cast<uint32_t>(static_cast<float>(display) * s + 0.5f);
        return r > display ? display : (r > 0u ? r : 1u);
    }
    // The texture mip bias while FSR upscales (AMD's formula, super-resolution-upscaler.md "Mipmap biasing"):
    // log2(render / display) - 1, e.g. -2 at Performance (half per axis), -1 at native AA.
    static float UpscaleMipBias(uint32_t renderW, uint32_t displayW)
    {
        if (!renderW || !displayW) return 0.0f;
        return std::log2(static_cast<float>(renderW) / static_cast<float>(displayW)) - 1.0f;
    }

    // ── SSAO (screen-space ambient occlusion) ───────────────────────────────
    // Pushed by the editor from its preferences. Backends that implement SSAO
    // (GL, Metal) honour it; others ignore it. When enabled, a view-space depth
    // pre-pass feeds a hemisphere-kernel occlusion estimate that darkens only the
    // image-based ambient term (contact shadows in crevices), leaving the direct
    // lighting untouched. Disabled = zero cost (the pre-pass is skipped) and the
    // image is identical to before.
    struct SSAOSettings
    {
        bool  enabled   = true;
        float radius    = 0.5f;  // hemisphere sampling radius in view-space units
        float intensity = 1.0f;  // 0 = no darkening … 1 = full occlusion
        int   method    = 0;     // AO method: 0 = SSAO, 1 = HBAO, 2 = GTAO (planned)
    };
    virtual void SetSSAOSettings(const SSAOSettings& /*settings*/) {}

    // ── Directional-light shadows (cascaded shadow maps) ─────────────────────
    // Pushed every frame from the PROJECT's settings (ProjectShadowSettings —
    // the editor reads them off the open project, the packaged game off the
    // ProjectSettings.json shipped next to project.hcfg). Defaults are the
    // constants the extractor and the CSM shaders have always used, so a
    // backend that is never pushed draws exactly what it drew.
    // Honoured by every backend that renders cascades (OpenGL, Metal, D3D11, D3D12, Vulkan): distance /
    // cascadeCount / splitLambda / resolution go to their RenderExtractor, a
    // resolution change reallocates the cascade depth array, and the bias pair
    // reaches the shaders as a uniform:
    //   bias = clamp(slopeBias * tan(acos(N·L)), minBias, 0.02) * (cascade + 1)
    // The single-map backends (D3D11/D3D12/Vulkan) ignore it.
    struct ShadowSettings
    {
        float distance     = 250.0f;  // metres of shadow coverage from the camera
        int   cascadeCount = 3;       // 1..3 (what every cascade consumer is built for)
        int   resolution   = 2048;    // texels per cascade edge
        float splitLambda  = 0.5f;    // 0 = uniform cascade splits, 1 = logarithmic
        float slopeBias    = 0.0008f;
        float minBias      = 0.0002f;
    };
    virtual void SetShadowSettings(const ShadowSettings& /*settings*/) {}

    // ── Global Illumination (ray-traced DDGI) ───────────────────────────────
    // Pushed every frame by the editor's preferences and by the packaged game
    // (see GameApplication's GlobalState config read, mirroring GpuParticles).
    // Only the Metal backend implements this (Capabilities::supportsGlobalIllumination
    // gates it); other backends silently ignore it and keep CSM shadows + AO. When
    // enabled on a supported device, GI COMPLETELY REPLACES both CSM shadows and
    // AO/ambient with one ray-traced pipeline: shadowRays rays/pixel toward the
    // dominant directional light (soft, temporally accumulated) plus DDGI probes
    // sampled for indirect diffuse. Disabled = zero cost and the image is
    // byte-identical to GI never having existed.
    struct GISettings
    {
        bool  enabled             = false;
        float indirectIntensity  = 1.0f;   // multiplier on probe-sampled indirect diffuse
        float lightRadius        = 0.5f;   // degrees — sun angular radius, drives shadow penumbra softness
        int   raysPerProbe       = 128;    // rays traced per probe on the frame it's updated
        int   probeBudgetPerFrame = 256;   // probes relit per frame (round-robin over the grid)
        // Shadow mask (docs/gi-shadow-restflackern-1spp-2026-10-03.md): sun rays
        // per pixel, the temporal history weight and the edge-aware a-trous
        // filter. Defaults are the shipped chain; HE_GI_REFERENCE renders 256 /
        // 0.98 / no filter as the converged reference the others are measured by.
        int   shadowRays         = 2;      // 1-256; every extra ray costs a full trace on the SW path
        float shadowHistory      = 0.9f;   // 0-0.98
        bool  shadowFilter       = true;   // false = the accumulated mask unfiltered (reference captures)
        // Preferences tier (0 Low / 1 Medium / 2 High) → rays: 1 / 2 / 4.
        static int shadowRaysForQuality(int tier) { return 1 << (tier < 0 ? 0 : tier > 2 ? 2 : tier); }
    };
    virtual void SetGISettings(const GISettings& /*settings*/) {}

    // ── Screen-space reflections (docs/ssr-plan.md) ────────────────────────
    // Pushed by the editor's preferences / the packaged game's GlobalState read.
    // v1 effective only on Metal in the deferred path (Capabilities::
    // supportsScreenSpaceReflections gates the UI); other backends ignore it and
    // metallic surfaces keep reflecting the sky cubemap only. Disabled = the
    // image is byte-identical to SSR never having existed.
    struct SSRSettings
    {
        bool  enabled      = false;
        float intensity    = 1.0f;   // 0…1 mix against the sky cubemap
        float maxRoughness = 0.6f;   // above this no SSR (smooth fade toward it)
        float maxDistance  = 30.0f;  // world-space ray length
        float thickness    = 0.5f;   // depth-buffer thickness assumption
        int   quality      = 1;      // 0 = 16 steps, 1 = 32, 2 = 64
    };
    virtual void SetSSRSettings(const SSRSettings& /*settings*/) {}

    // ── Occlusion culling (CPU software depth buffer) ───────────────────────
    // Pushed like SSR/GI. Objects whose whole bounding box sits behind opaque,
    // nearer geometry are dropped after the frustum cull, before sorting and
    // drawing — on the CPU, from the mesh data the ContentManager holds, for
    // THIS frame's camera (no GPU-query latency, no pop-in). Conservative by
    // construction: the image with it on is identical to the image with it
    // off, only the draw/visible counts drop (FrameGpuStats::occlusionCulled).
    // Implemented by the OpenGL and Metal backends (HorizonRendering::
    // OcclusionCuller); Vulkan uses it for the GPU Hi-Z of HE_GPU_CULL=1 only;
    // the others ignore it for now. Off by default.
    struct OcclusionCullingSettings
    {
        bool enabled = false;
    };
    virtual void SetOcclusionCullingSettings(const OcclusionCullingSettings& /*settings*/) {}

    // ── Depth of field (post-process) ────────────────────────────────────────
    // Pushed like bloom/SSAO. A camera-lens blur on the HDR image BEFORE bloom
    // and tonemapping: the scene depth becomes a per-pixel circle of confusion
    // (CoC), the image is blurred at half resolution by a separable, CoC-weighted
    // gather (near objects spill over the sharp background, the blurred
    // background never bleeds over a sharp foreground), and the composite lerps
    // sharp ↔ blurred by that CoC. The parameters are artist-facing, not
    // millimetres of sensor:
    //   focusDistance — metres from the camera to the plane in focus
    //   focusRange    — width (metres) of the fully sharp band around that
    //                   plane; the blur ramps to full over the same distance
    //                   again on either side
    //   aperture      — f-number: f/1.4 is the widest blur, f/22 next to none
    //                   (max blur radius scales with 1/aperture)
    // Implemented by the OpenGL and Metal backends; the others ignore it. Off by
    // default, and off = the image is byte-identical to the pass not existing.
    struct DepthOfFieldSettings
    {
        bool  enabled       = false;
        float focusDistance = 10.0f;
        float focusRange    = 4.0f;
        float aperture      = 2.8f;
    };
    virtual void SetDepthOfFieldSettings(const DepthOfFieldSettings& /*settings*/) {}

    // ── Motion blur (post-process) ───────────────────────────────────────────
    // Pushed like DoF. CAMERA motion blur on the HDR image after DoF and before
    // bloom/tonemap: every pixel's world position is rebuilt from the scene
    // depth, reprojected with the previous frame's view-projection, and the
    // image is smeared along that screen-space delta. Objects moving through a
    // still camera do NOT blur — per-object velocity is a follow-up, not this
    // pass. Parameters:
    //   intensity — shutter as a fraction of the frame interval: 0.5 = the
    //               classic 180° shutter, 1 = the full frame's motion, 0 = off
    //   maxBlur   — cap on the smear length in pixels at 720p (scales with the
    //               target height), so a camera cut is one bad-ish frame and
    //               not a full-screen wipe
    // Implemented by every GPU backend (D3D11 / D3D12 / Vulkan since the port of
    // GL's two passes; HorizonRendering/MotionBlurShared.h holds the shared
    // reprojection); the software renderer ignores it. Off by
    // default, and off (or a camera that did not move) = the image is
    // byte-identical to the pass not existing.
    struct MotionBlurSettings
    {
        bool  enabled   = false;
        float intensity = 0.5f;
        float maxBlur   = 24.0f;
    };
    virtual void SetMotionBlurSettings(const MotionBlurSettings& /*settings*/) {}

    // ── Ray-traced GI reflections (docs/gi-reflections-plan.md) ─────────────
    // Pushed like SSR/GI. One specular ray per (half-res) pixel against the GI
    // acceleration structure; hits are shaded from the sun + the DDGI probe
    // field, so reflections stay consistent with the diffuse GI. Where SSR also
    // runs they sit UNDER it: the screen-space trace wins where it has a
    // confident hit, the traced result fills its off-screen gaps.
    // Metal: deferred tile mode + hardware RT. OpenGL 4.3+ (Windows/Linux):
    // the software BVH the diffuse GI already builds, composited in the shading
    // pass, so BOTH render paths work and there is no SSR to sit under.
    // Capabilities::supportsGIReflections gates the UI. Disabled = image
    // byte-identical to the feature never having existed.
    struct GIReflectionSettings
    {
        bool  enabled      = false;
        float intensity    = 1.0f;   // 0…1 mix against the sky cubemap
        float maxRoughness = 0.6f;   // above this no traced reflections (smooth fade)
        float maxDistance  = 200.0f; // world-space ray length
        // Ray bounces (1–4): mirror-like surfaces seen IN a reflection reflect
        // onward instead of flattening to their base colour. Each extra bounce
        // costs one more trace + sun-occlusion ray on the affected pixels only.
        // Metal only — the OpenGL kernel traces a single segment and ignores
        // this rather than pretending to honour it.
        int   bounces      = 1;
        // The tier sets RAYS per pixel and the trace RESOLUTION:
        //   0 Low    1 ray  @ 1/4 screen
        //   1 Medium 2 rays @ 1/2
        //   2 High   4 rays @ full
        // (OpenGL varies rays only — its reflection targets live at the shared
        // GI prepass resolution; see the gap note in OpenGLRenderer's DrawScene.)
        int   quality      = 1;
        // Post-trace blur. It exists to stand in for what the trace did NOT
        // sample — the pixels a lower resolution skipped and the part of the
        // glossy lobe the rays missed — so its width shrinks as the tier rises.
        // Switchable because "is the blur what I am looking at?" turned out to
        // be the question worth answering directly: with this off, what remains
        // is the raw trace at the tier's resolution and ray count, and any
        // remaining softness has a different cause.
        bool  blur         = true;
    };
    virtual void SetGIReflectionSettings(const GIReflectionSettings& /*settings*/) {}

    // ── Quality levels for asset detail (HE::QualityPreset, ProjectSettings.h) ─
    // The levels the presets carry that no single effect above owns: 0 Low,
    // 1 Medium, 2 High, and High is the full detail every backend drew before this
    // existed. Pushed every frame from the same place as the other settings, so a
    // preset change at run time lands on the next frame. The base class keeps the
    // value (GetQualitySettings); a backend that acts on a level overrides this and
    // calls the base. One that does not simply ignores it — see
    // docs/engine-quality-settings-2026-11-05.md for which acts on what.
    struct QualitySettings
    {
        // Low/Medium clamp the sampler's most detailed mip level (see
        // TextureMinLodForQuality). A texture cooked with a single level has no
        // coarser one to fall back to and does not change.
        int textureQuality  = 2;
        // 0 Low, 1 Medium, 2 High. Reaches every graph material as the Quality Level
        // node (a lane of the lighting block, HE::FillMaterialWind) and shortens the
        // engine's own noise loops at Low and Medium; High is the full quality every
        // material had before.
        int materialQuality = 2;
        // GPU-driven rendering (topic 384): GPU culling and indirect draws in every pass, cluster LOD, cluster
        // streaming, GPU foliage. Metal and Vulkan; GL and D3D keep the CPU path whatever this says.
        bool  gpuDriven = false;
        // Geometry detail: the screen error in pixels a cluster cut may have (1 = no visible simplification).
        float geometryDetailPx = 1.0f;
    };
    // What a backend draws with, the setting with the witnesses' environment on top (read once): HE_GPU_CULL=0/1,
    // HE_CLUSTER_LOD=0/1 (only with GPU culling) and HE_CLUSTER_ERROR_PX override the pushed values.
    bool  GpuCullWanted() const;
    bool  ClusterLodWanted() const;
    float ClusterErrorPx() const;
    // Stores the settings; the base class also publishes materialQuality for the
    // shared lighting fill (MaterialQualityLevel), so a backend that overrides this
    // must call it.
    virtual void SetQualitySettings(const QualitySettings& s);
    // The material quality the lighting fill writes into the Lighting block's
    // quality lane (0 Low .. 2 High). Process-wide, like the setting itself.
    static int MaterialQualityLevel();
    const QualitySettings& GetQualitySettings() const { return m_quality; }
    // The finest mip level a sampler may use at this texture quality: 2 / 1 / 0
    // for Low / Medium / High, anything else counts as High.
    static float TextureMinLodForQuality(int textureQuality)
    {
        return textureQuality == 0 ? 2.0f : textureQuality == 1 ? 1.0f : 0.0f;
    }

    // ── Render path (Forward | Deferred) ────────────────────────────────────
    // Pushed by the editor's preferences / the packaged game's GlobalState read,
    // like SetGISettings. Backends without deferred support (Capabilities::
    // supportsDeferredRendering == false) ignore it and stay forward. Takes
    // effect at the start of the next frame — never mid-frame.
    virtual void SetRenderPath(HE::RenderPath path) { m_renderPath = path; }
    HE::RenderPath GetRenderPath() const { return m_renderPath; }

    // Debug: tint each lit fragment by its shadow cascade index (every CSM
    // backend: Metal, OpenGL, D3D11, D3D12, Vulkan) so the cascade split
    // placement can be verified visually. No-op on the software renderer.
    virtual void SetShadowDebug(bool /*on*/) {}

    // ── View mode (Lit | Unlit | Wireframe | G-buffer views) ─────────────────
    // Pushed by the editor's viewport every frame, like the render path. The
    // packaged game never calls it and stays Lit. Honoured by the backends
    // that draw the scene's shading (OpenGL, Metal); D3D11/D3D12/Vulkan ignore
    // it for now, as they do the render path. The G-buffer views depend on the
    // deferred path being active THIS frame — a backend resolves the request
    // through HE::resolveViewMode with its own path decision, so a G-buffer
    // view asked of a forward frame is drawn Lit rather than black.
    virtual void SetViewMode(HE::ViewMode mode) { m_viewMode = mode; }
    HE::ViewMode GetViewMode() const { return m_viewMode; }

    // ── Environment / day-night cycle ───────────────────────────────────────
    // The ~60-field sky / day-night / weather-appearance block. It lives in its
    // own header (Renderer/EnvironmentSettings.h) because of its size; the alias
    // keeps every existing `IRenderer::EnvironmentSettings` spelling valid.
    using EnvironmentSettings = ::EnvironmentSettings;
    // A backend that cannot draw the 3D volumetric clouds (cloudMode 1) correctly — no full cross-compiled
    // sky, or no clouds-over-geometry pass to composite them — keeps the sky dome: the scene's cloudMode is
    // clamped to 0 here, every frame it is pushed, and the editor greys the Render Mode switch out
    // (Supports3DClouds). The scene data keeps its 1, so the same scene still gets 3D clouds on a backend
    // that has them.
    virtual void SetEnvironmentSettings(const EnvironmentSettings& e)
    {
        m_environment = e;
        if (m_environment.cloudMode == 1 && !Supports3DClouds()) m_environment.cloudMode = 0;
    }
    const EnvironmentSettings& GetEnvironment() const { return m_environment; }
    // Whether this backend draws the 3D volumetric clouds (cloudMode 1). Only knowable after the sky
    // pipeline is built, so it reads false-until-ready on backends that compile it at startup.
    virtual bool Supports3DClouds() const { return true; }

    // ── GPU weather particles (transform-feedback precipitation) ────────────
    // Pushed every frame by the scene tick. When `enabled`, the backend owns the
    // rain/snow simulation entirely: a fixed camera-following pool lives in GPU
    // buffers, is integrated + recycled by a transform-feedback pass, and drawn as
    // vertex-pulled billboards — the CPU precipitation pool is skipped. `enabled`
    // is false (idle/clear) whenever the toggle is off or the backend can't do it.
    struct GpuParticleParams
    {
        bool      enabled     = false;
        bool      isSnow      = false;
        int       count       = 0;       // pool size (cap); buffers resize on change
        float     dt          = 0.0f;    // sim step this frame
        float     time        = 0.0f;    // monotonically rising clock (sway / respawn hash)
        glm::vec3 cameraPos   = glm::vec3(0.0f);
        glm::vec3 windVec     = glm::vec3(0.0f);
        float     coverage    = 0.0f;    // 0..1 fraction of the pool kept alive (curPrecip)
        float     fallSpeed   = 18.0f;
        float     lifeSpan    = 5.0f;
        float     groundLevel = 0.0f;    // flat collision plane for the GPU path
        float     boxHalf     = 16.0f;   // horizontal half-extent of the spawn volume
        float     boxTop      = 24.0f;   // spawn height above the camera
    };
    virtual void SetGpuParticleParams(const GpuParticleParams& /*p*/) {}

    // ── Offscreen viewport (editor scene view) ────────────────────────────
    // When a non-zero size is set, the scene is rendered into an offscreen
    // target instead of the window and GetViewportTexture() returns it as an
    // ImGui-compatible texture handle (GL: GLuint cast; Metal: id<MTLTexture>).
    // Pass 0×0 to return to direct-to-window rendering.
    virtual void  SetViewportSize(uint32_t /*width*/, uint32_t /*height*/) {}
    // Whether the offscreen viewport (SetViewportSize) is on screen this frame. False = nobody looks at it (another editor tab
    // in front, the viewport window hidden): the backend may skip the scene's GPU work and keep the last image; the world goes
    // on ticking as usual. Set every frame before Render(); a backend that ignores it renders as before.
    virtual void  SetSceneVisible(bool /*visible*/) {}
    virtual void* GetViewportTexture() { return m_viewportImGuiHandle; }

    // Called by the platform layer (editor) after it has registered the viewport
    // texture with the ImGui GPU backend (D3D12: D3D12_GPU_DESCRIPTOR_HANDLE.ptr
    // packed into void*; Vulkan: VkDescriptorSet; others: unused).
    void SetViewportImGuiHandle(void* handle) { m_viewportImGuiHandle = handle; }

    // ── Offscreen capture (headless screenshot / validation / thumbnails) ───
    // Read the most recently rendered offscreen viewport color target back into
    // CPU memory as tightly-packed RGBA8, top row first (y-down). Returns false
    // if there is no offscreen target or the backend cannot read it back.
    virtual bool  CaptureViewport(std::vector<uint8_t>& /*rgba*/,
                                  uint32_t& /*width*/, uint32_t& /*height*/) { return false; }

    // ── One still image of the scene, from a camera that is not the viewport's ─
    // Render the current world ONCE from `camera` at exactly `width`×`height`
    // and read the result back as tightly-packed RGBA8, top row first — without
    // presenting anything to the window and without leaving the live viewport
    // looking any different afterwards. This is what an MCP client's
    // `scene_screenshot` is built on: the editor keeps its own camera and its
    // own target, the client gets a picture from wherever it asked.
    //
    // What it is NOT: a second render context. The frame goes through the same
    // intermediate targets (HDR, G-buffer, TAA history) the viewport uses, so
    // they are resized to the request and back on the next real frame, and any
    // temporal history is one frame of somebody else's camera — the viewport
    // reconverges over the following frame. Acceptable for a still on request;
    // not a path to call every frame.
    //
    // Backends that do not implement it return false and leave `rgba` alone —
    // the caller reports "unsupported on this backend" rather than guessing.
    virtual bool  RenderSceneImage(const EditorCameraOverride& /*camera*/,
                                   uint32_t /*width*/, uint32_t /*height*/,
                                   std::vector<uint8_t>& /*rgba*/) { return false; }

    // ── Runtime Virtual Texture page pool (Thema 333, docs/rvt-design-2026-11-04.md) ──
    // Three texture arrays of `slots` slices, each pagePx x pagePx RGBA8: layer 0 BaseColor (sRGB), layer 1 world
    // normal x 0.5 + 0.5, layer 2 R = AO, G = roughness: the three unlit views of the Auto Landscape material.
    // Slices are filled with RenderSceneImage and EditorCameraOverride::rvtSlot. Creating again replaces the pool.
    // False (and nothing created) when the backend cannot (Capabilities::supportsRvt).
    virtual bool CreateRvtPool(uint32_t /*slots*/, uint32_t /*pagePx*/) { return false; }
    virtual void DestroyRvtPool() {}
    // More pages in the pool made by CreateRvtPool, keeping every page that is in it (slots only grow, at most 2048). The
    // driver asks for it while the view wants more pages than fit (RvtLandscape). False: the backend's pool is fixed in size.
    virtual bool GrowRvtPoolSlots(uint32_t /*slots*/) { return false; }
    // Page renders (RenderSceneImage with rvtSlot >= 0) the GPU has not finished yet. The driver paints no new page while
    // too many are queued: they only wait behind each other, and a full queue blocks the frame. 0 = not tracked.
    virtual uint32_t RvtPageRendersInFlight() const { return 0; }
    // Reads one slice back (a witness or a debug view; not for per-frame use). `rgba` = pagePx * pagePx * 4 bytes,
    // row 0 first. False when there is no pool or the slice is out of range.
    virtual bool ReadbackRvtSlot(int /*layer*/, uint32_t /*slot*/, std::vector<uint8_t>& /*rgba*/) { return false; }
    // The page table the landscape shader reads (Thema 333 step 3): one R32_UINT texture with a mip chain, mip m being
    // (side >> m)^2 entries row-major (y * side + x), exactly what rvt::RvtManager::pageTable() returns per mip, each entry
    // `slot | effectiveMip << 24` or 0xFFFFFFFF. `mips[0]` is the finest, its side a power of two. Upload again whenever
    // RvtManager::tableVersion changes; a different shape recreates the texture. False without a pool or on a bad shape.
    // One table per VOLUME, named by the consumer material that reads it: a draw whose material is that consumer gets that
    // table bound, so a landscape cut into tiles (one volume each, all in the one pool) draws every tile from its own.
    virtual bool SetRvtPageTable(const HE::UUID& /*consumerMaterial*/, const std::vector<std::vector<uint32_t>>& /*mips*/) { return false; }
    // The same table after a few pages came or went: `mips` is the WHOLE table again (borrowed for the call), `roots` say which
    // of it changed since the last Set/Update for this consumer: the entry (mip, x, y) and every entry under it at the finer
    // mips, nothing else. A backend then touches those entries only. False: this backend (or this table: not set yet, another
    // shape) cannot, and the caller sets the whole table with SetRvtPageTable.
    struct RvtTableRoot { uint8_t mip = 0; uint16_t x = 0, y = 0; };
    virtual bool UpdateRvtPageTable(const HE::UUID& /*consumerMaterial*/, const std::vector<const std::vector<uint32_t>*>& /*mips*/,
                                    const std::vector<RvtTableRoot>& /*roots*/) { return false; }
    // Reads the table back the same way (a witness).
    virtual bool ReadbackRvtPageTable(const HE::UUID& /*consumerMaterial*/, std::vector<std::vector<uint32_t>>& /*mips*/) { return false; }
    // The tile landscape's ground (SetLandscapeProvider): its patches that lie wholly inside the absolute XZ rectangle are drawn
    // with `consumerMaterial` (which reads the pool through the table SetRvtPageTable gave it), the others with the ground's own
    // material as before. Null `consumerMaterial` = off. A backend without it draws the whole ground with its own material.
    // `nativeNearM` > 0: patches closer to the camera than this (horizontally, to the patch's square) keep the ground's own
    // material too (the native near view: up close the material itself is sharper than any page; the driver passes the distance
    // at which a mip-0 texel is a pixel, so the change of material is where both are equally sharp).
    virtual void SetRvtTileGround(const HE::UUID& /*consumerMaterial*/, const glm::dvec2& /*minXZ*/, const glm::dvec2& /*maxXZ*/,
                                  float /*nativeNearM*/ = 0.0f) {}
    // A second, coarser tier around the first (Capabilities::landscapeRvtFarTier): patches that are not drawn with the first
    // consumer and lie wholly inside THIS rectangle are drawn with `consumerMaterial` (its own table and volume). Null = off.
    // A backend without it draws them with the ground's own material, as before the tier existed.
    virtual void SetRvtTileGroundFar(const HE::UUID& /*consumerMaterial*/, const glm::dvec2& /*minXZ*/, const glm::dvec2& /*maxXZ*/) {}
    // The pages the lookup's feedback reported since the last call (keys of RvtLookup.h's rvtFeedbackKey, unordered, may repeat),
    // appended to `keys`. False = the backend has no feedback (the driver then serves the camera square alone).
    virtual bool ReadRvtFeedback(std::vector<uint32_t>& /*keys*/) { return false; }
    // Takes one volume out: its table and its swap go, the pool and the other volumes stay (DestroyRvtPool drops everything).
    virtual void ReleaseRvtConsumer(const HE::UUID& /*consumerMaterial*/) {}
    // The pages of one tick are painted between BeginRvtPages(pagePx) and EndRvtPages(): a backend whose page is the general
    // RenderSceneImage frame (a viewport-sized set set aside and rebuilt around every call, post-FX repaired at the live size
    // afterwards) keeps ONE page-size set across the whole bracket and gives the live viewport back once, at the end. The
    // result of every page is the same inside or outside a bracket (witness: HE_DUMP_RVTTEST part 1b). No-ops
    // by default (D3D11 has a lean page pass of its own, OpenGL's per-call set is cheap).
    virtual void BeginRvtPages(uint32_t /*pagePx*/) {}
    virtual void EndRvtPages() {}
    // Which of the four channels (bit 0 R .. bit 3 A) of pool layer `layer` the backend keeps. A backend that packs a layer into fewer
    // channels (Metal: normal as x and z in RG8, the surface as R and G; the shader rebuilds the rest) says so, ReadbackRvtSlot returns
    // those channels in their place and zero elsewhere, and a witness compares only what exists. Default: all four.
    virtual uint32_t RvtLayerChannels(int /*layer*/) const { return 0xFu; }

    // ── Material hot-reload ────────────────────────────────────────────────
    // Drop any GPU state the backend cached for this material (e.g. uploaded
    // base-color textures) so the next frame re-resolves it from the
    // ContentManager. Called by the editor after a material asset is edited or
    // re-assigned. No-op on backends that do not honour MaterialComponent yet.
    virtual void InvalidateMaterial(const HE::UUID& /*materialId*/) {}

    // ── Material pipeline warm-up ──────────────────────────────────────────
    // Build (cross-compile + link/PSO) the node-graph material pipelines for
    // these materials AHEAD of their first draw, so the first frame that shows a
    // custom material doesn't hitch on a synchronous glslang/SPIRV-Cross + pipeline
    // build inside the encoder loop. Call after a scene loads (editor + packaged
    // game). Materials without a custom shader are skipped; already-built
    // pipelines are a cheap cache hit. No-op on backends that build eagerly.
    virtual void WarmupMaterials(const std::vector<HE::UUID>& /*materialIds*/) {}
    // Upload these static meshes (and their detail levels) ahead of their first draw.
    // Scene open only, behind the splash: the streaming polls keep their time budget and
    // leave meshes to their first draw. Ids that are not resident meshes are skipped.
    virtual void WarmupMeshes(const std::vector<HE::UUID>& /*meshIds*/) {}

    // ── Background shader builds ───────────────────────────────────────────
    // A backend that compiles material pipelines off the render thread (Metal)
    // does not draw an object whose pipeline is still compiling; it appears when
    // the build lands. `pending` is how many builds are still running, `total`
    // how many were started since the queue was last empty (so a progress bar
    // reads total - pending of total). Both 0 on a backend that builds
    // synchronously, which is the default.
    struct ShaderBuildStatus { int pending = 0; int total = 0; };
    // Collects the builds that finished since the last call and reports the
    // state. Main thread. Cheap enough for once per frame, and the loop of a
    // startup step ("Compiling shaders 3/8") that waits for pending == 0.
    virtual ShaderBuildStatus PumpShaderBuilds() { return {}; }

    // ── Material preview ───────────────────────────────────────────────────
    // Render a single primitive shaded with material `materialId` into a small
    // dedicated offscreen target and return an ImGui-compatible texture handle
    // for ImGui::Image (GL: GLuint cast; Metal: id<MTLTexture>). `size` is the
    // square edge in pixels. An orbit camera frames the mesh: `yaw`/`pitch` are
    // radians, `dist` the camera distance. `shape` picks the preview primitive:
    // 0 = sphere, 1 = cube, 2 = plane (double-sided quad). The background is left
    // transparent (alpha 0) so the editor can composite it over its own backdrop.
    // Returns nullptr on backends without a preview path or on failure — the
    // editor then shows a placeholder. Independent of the main viewport target.
    //
    // `meshId` overrides `shape` with a STATIC MESH asset (any project or engine
    // mesh — the Material Editor lets the author pick one), auto-framed on its
    // bounds so `dist` means the same thing for a teapot as for the unit sphere.
    // A mesh that is not loaded/uploadable falls back to `shape`, so a caller
    // never has to pre-check: the preview shows the primitive instead. The CALLER
    // owns getting the asset into the ContentManager (the editor streams it
    // asynchronously and shows progress) — this does no blocking disk I/O.
    //
    // `timeSeconds` is the clock the material's Time input (and Panner / Wind
    // Sway / the engine water's waves) reads. Negative = a frozen still, the
    // default: Time is 0 and there is no wind, so the same call always draws the
    // same picture (what the Content Browser thumbnails rely on). Zero or more =
    // a live preview at that engine time, with the scene's wind
    // (EnvironmentSettings) riding along like it does in the viewport, so the
    // Material Editor can step it every frame and a water or wind-sway material
    // moves the way it will in the scene.
    virtual void* RenderMaterialPreview(class ContentManager& /*cm*/, const HE::UUID& /*materialId*/,
                                        uint32_t /*size*/, float /*yaw*/, float /*pitch*/, float /*dist*/,
                                        int /*shape*/ = 0, const HE::UUID& /*meshId*/ = HE::UUID{},
                                        float /*timeSeconds*/ = -1.0f)
    { return nullptr; }

    // Whether this backend draws a graph material's Displacement pin with GPU
    // tessellation (Thema 207). False = the fallback: the pin has no effect and
    // the material draws exactly like its unconnected twin. The Material Editor
    // asks this to say so next to the pin, instead of a flat preview that looks
    // like a broken graph.
    virtual bool SupportsTessellation() const { return false; }

    // ── Skeletal mesh preview ──────────────────────────────────────────────
    // Render a skeletal mesh (skinned with `boneMatrices`, or the bind pose if
    // empty) into a small dedicated offscreen target — same conventions as
    // RenderMaterialPreview (ImGui-compatible handle, transparent background,
    // orbit camera via yaw/pitch/dist, independent of the main viewport).
    // `boneMatrices` is one mat4 per joint (see AnimationPreview::evaluateClipPose
    // in HE_Scene, which the Skeletal Mesh Editor uses to turn a clip + scrub
    // time into this array — the renderer never evaluates animation itself).
    // `showSkeleton` overlays joint markers + parent-child bone lines drawn
    // directly into this preview target (independent of the main viewport's
    // DebugDrawBuffer). Returns nullptr on backends without a preview path.
    // width/height in pixels — the target matches the panel's pane, so the
    // preview fills it edge to edge instead of sitting as a square in a strip
    // of dead space (the projection takes its aspect from the same numbers).
    //
    // `outViewProj` (optional) reports the view-projection this preview was
    // drawn with. It exists so a caller can put its OWN overlay on top — a
    // collider outline, a camera boom — in the same space, without rebuilding
    // the framing. That framing depends on the mesh's GPU-side bounds, which
    // only the renderer has; a caller recomputing it would drift the moment the
    // rule here changed, and the drift would look like a wrong collider rather
    // than a wrong camera. Left untouched on backends without a preview path.
    virtual void* RenderSkeletalPreview(class ContentManager& /*cm*/, const HE::UUID& /*meshId*/,
                                        const std::vector<glm::mat4>& /*boneMatrices*/,
                                        uint32_t /*width*/, uint32_t /*height*/,
                                        float /*yaw*/, float /*pitch*/, float /*dist*/,
                                        bool /*showSkeleton*/ = true,
                                        glm::mat4* /*outViewProj*/ = nullptr)
    { return nullptr; }

    // ── World preview ──────────────────────────────────────────────────────
    // Render an ARBITRARY `HorizonWorld` into a dedicated offscreen target —
    // the only preview path here that takes a world instead of a single asset.
    // The Class Editor's viewport needs it: a character is a mesh AND colliders
    // AND a camera boom AND whatever else hangs under its root, and no per-asset
    // path can show that assembly. The caller owns the world (the editor builds
    // a scratch one from the class's component blob); this only reads it.
    //
    // Deliberate differences from the per-asset previews above:
    //  • the background is an opaque GRAY with a ground plane and a grid, not
    //    transparent — this is a scene view in the sense of Unreal's character
    //    viewport, and a floating mesh with no ground reads as scale-less.
    //  • the caller supplies the CAMERA outright, as the same
    //    EditorCameraOverride the scene view uses, instead of an orbit triple.
    //    An asset viewport that navigates like the Scene window — fly, orbit,
    //    pan — has a full camera pose to hand over, and inventing a second,
    //    weaker camera description here would only mean converting back and
    //    forth. The projection is built from its fov/near/far and this call's
    //    aspect, so it always matches the target exactly.
    //  • the backdrop — ground, grid, origin marker — is laid out around
    //    `origin`, the SUBJECT's own origin (a class preview passes its root
    //    entity's position, normally zero), so the marked origin is the one
    //    every component transform is relative to rather than an unrelated
    //    world zero. Nothing auto-frames on the content's bounds: the extractor
    //    deliberately leaves bounds invalid for meshes that are not resident
    //    yet, so an auto-fit would jump around while assets stream in.
    //  • lighting is the previews' fixed headlight, not the world's lights — a
    //    class blob normally contains no light at all, and "your character is
    //    black" would be the wrong lesson to teach. `env.sky` swaps that
    //    headlight for a sky dome and a sun at `env.timeOfDay`, which is what a
    //    MESH viewer wants: you look at a mesh to judge how it catches light.
    //
    // ONE target per SLOT and backend. Slot 0 is the asset tabs' — those are
    // exclusive (ImGui never executes an inactive tab's content), so one target
    // serves all of them. The editor's secondary Scene viewports are NOT
    // exclusive: three of them can be docked side by side and all draw in the
    // same frame, and with a single target every ImGui::Image would show
    // whichever one rendered last. They take slots 1..kWorldPreviewSlots-1.
    // A slot out of range is clamped to the last one.
    //
    // `outViewProj` reports the view-projection used, so the caller can put its
    // own overlay (origin marker, collider outlines, camera boom) on top in the
    // same space — same contract as RenderSkeletalPreview; it is GL clip space
    // (depth -1..1) on every backend, whatever the backend drew with. Returns
    // nullptr on backends without a world-preview path (the Software one).
    // D3D12 and Vulkan return the ImGui handle their registrar built, so there
    // it is also nullptr when no registrar is installed.
    static constexpr uint32_t kWorldPreviewSlots = 4;
    virtual void* RenderWorldPreview(class ContentManager& /*cm*/, HorizonWorld& /*world*/,
                                     uint32_t /*width*/, uint32_t /*height*/,
                                     const EditorCameraOverride& /*camera*/,
                                     const glm::vec3& /*origin*/ = glm::vec3(0.0f),
                                     const WorldPreviewEnv& /*env*/ = {},
                                     glm::mat4* /*outViewProj*/ = nullptr,
                                     uint32_t /*slot*/ = 0)
    { return nullptr; }

    // ── Particle system preview ────────────────────────────────────────────
    // Render a live-simulated particle pool into a small dedicated offscreen
    // target — same conventions as RenderMaterialPreview/RenderSkeletalPreview.
    // The Particle Graph Editor owns the actual simulation (ParticleSystem::
    // stepPool, HE_Scene, has no business living in the renderer) and hands
    // over one fully-resolved instance per live particle each frame; the mesh
    // is typically the default billboard quad unless the graph's Emitter
    // Output references one. Camera auto-frames around the particles' bounds
    // (yaw/pitch orbit, dist scales that bound — same as RenderSkeletalPreview,
    // since a cloud's extent varies wildly with velocity/gravity, unlike
    // Material's fixed-size primitives).
    virtual void* RenderParticlePreview(class ContentManager& /*cm*/, const HE::UUID& /*meshId*/,
                                        const HE::UUID& /*materialId*/,
                                        const std::vector<ParticlePreviewInstance>& /*particles*/,
                                        uint32_t /*size*/, float /*yaw*/, float /*pitch*/, float /*dist*/)
    { return nullptr; }

    // ── Asset thumbnails ───────────────────────────────────────────────────
    // Render `assetId` into a PRIVATE offscreen target and read it back as
    // tightly packed, top-down RGBA8 (`size`×`size`×4 bytes, transparent where
    // nothing was drawn). Unlike the Render*Preview calls above this returns
    // pixels rather than a GPU handle, so the caller can cache the result on
    // disk and re-upload it as a plain texture — the Content Browser draws one
    // thumbnail per asset and must not re-render them every frame. It also uses
    // a target of its own: sharing the interactive preview's would overwrite
    // whatever the Material Editor is currently showing.
    //
    // Synchronous (renders and waits), so the caller has to budget how many it
    // asks for per frame. Returns false on backends without a thumbnail path,
    // or when the asset cannot be resolved.
    virtual bool RenderAssetThumbnail(class ContentManager& /*cm*/, ThumbnailKind /*kind*/,
                                      const HE::UUID& /*assetId*/, uint32_t /*size*/,
                                      std::vector<uint8_t>& /*outRgba8*/)
    { return false; }

    // Same, for a particle system: it has no single asset to point at — a tile is
    // a snapshot of a SIMULATED pool, which the caller steps (ParticleSystem::
    // stepPool lives in HE_Scene; the renderer never simulates) and hands over
    // already resolved, exactly as for RenderParticlePreview. Reads back to
    // top-down RGBA8 like RenderAssetThumbnail; the target is private to the
    // thumbnail path, not the interactive particle preview's.
    virtual bool RenderParticleThumbnail(class ContentManager& /*cm*/,
                                         const HE::UUID& /*materialId*/,
                                         const std::vector<ParticlePreviewInstance>& /*particles*/,
                                         uint32_t /*size*/, std::vector<uint8_t>& /*outRgba8*/)
    { return false; }

    // Same, for a UI widget: the caller instantiates the widget and extracts its
    // draw quads (WidgetManager, HE_Scene), then hands them over — the renderer
    // knows how to draw UIRenderObjects but nothing about widget assets. `size`
    // is the tile edge; the quads must already be laid out for a square viewport
    // of that many pixels, since UI layout is resolution-dependent.
    // ── UI preview ─────────────────────────────────────────────────────────
    // Draw a list of UI quads (what HE::uiEmitElement / WidgetManager::extract
    // produce) into a dedicated offscreen target of width x height pixels,
    // cleared to the opaque `clear` colour, and return its ImGui handle. It is
    // the SAME UI pass the game frame draws its widgets with — materials,
    // fonts, Pixelated, clipping and all — which is the point: the widget
    // designer shows the renderer's picture rather than an ImGui imitation.
    // Opaque on purpose: a transparent target composited a second time by
    // ImGui puts dark fringes on every translucent edge.
    //
    // Same handle conventions as RenderWorldPreview (OpenGL's is bottom-up, the
    // caller flips V) and the same slot rule: one target per slot, so two
    // designers docked side by side in one frame take two slots. nullptr = no
    // such path on this backend; the caller draws its own approximation.
    static constexpr uint32_t kUIPreviewSlots = 4;

    // The same on the CPU: the quads drawn into `outRgba8` (width x height,
    // top-down, cleared to `clear`, alpha included) exactly as this backend draws a
    // frame. Only the Software backend has it — it is how the widget designer
    // shows an application that SHIPS on the software renderer its real
    // picture (its materials run on the CPU, as in the app). `animated`
    // (optional) is set when a material in it reads Time or Backdrop, so the
    // same quads can come out differently next frame. false = not a CPU backend.
    virtual bool RasterizeUI(const std::vector<UIRenderObject>& /*uiObjects*/,
                             uint32_t /*width*/, uint32_t /*height*/,
                             const glm::vec4& /*clear*/, std::vector<uint8_t>& /*outRgba8*/,
                             bool* /*animated*/ = nullptr)
    { return false; }
    virtual void* RenderUIPreview(const std::vector<UIRenderObject>& /*uiObjects*/,
                                  uint32_t /*width*/, uint32_t /*height*/,
                                  const glm::vec4& /*clear*/, uint32_t /*slot*/ = 0)
    { return nullptr; }
    // RenderUIPreview's pass READ BACK, for the MCP tool widget_screenshot: the
    // quads drawn by the game frame's own UI pass into a target of exactly
    // width x height, returned in `rgba` as RGBA8, top-down. On entry `rgba` is
    // either empty (the target is cleared to `clear`, alpha included) or
    // width*height*4 bytes of the picture BEHIND the UI — the scene, which the
    // pass then draws over the way a game frame does. The UI pipelines blend
    // "over", so over a transparent clear the colour comes back premultiplied.
    // false = no such path on this backend (the caller falls back to Software).
    virtual bool RenderUIImage(const std::vector<UIRenderObject>& /*uiObjects*/,
                               uint32_t /*width*/, uint32_t /*height*/,
                               const glm::vec4& /*clear*/, std::vector<uint8_t>& /*rgba*/)
    { return false; }

    virtual bool RenderWidgetThumbnail(const std::vector<UIRenderObject>& /*uiObjects*/,
                                       uint32_t /*size*/, std::vector<uint8_t>& /*outRgba8*/)
    { return false; }

    // Drop cached GPU buffers for a mesh so ResolveMesh re-uploads from the
    // ContentManager next frame. Call after replaceStaticMesh so sculpt/edit
    // changes are not masked by the renderer's VBO cache.
    virtual void InvalidateMesh(const HE::UUID& /*meshId*/) {}

    // Same for a texture: drop the cached GPU texture so it re-uploads from the
    // ContentManager. Call after replaceTexture — e.g. the landscape weightmap,
    // which is rewritten in place on every paint stroke and would otherwise stay
    // frozen at whatever the first upload captured.
    virtual void InvalidateTexture(const HE::UUID& /*textureId*/) {}

    // ── ImGui texture helpers ──────────────────────────────────────────────
    // Upload raw RGBA8 pixel data and return a backend-specific texture handle
    // that can be cast to ImTextureID at the call site.
    // Returns nullptr on failure or if the backend does not support it.
    virtual void* CreateImGuiTexture(const void* rgba8Pixels, int width, int height);
    // Release a texture previously created with CreateImGuiTexture.
    virtual void  DestroyImGuiTexture(void* handle);

    // ── ImGui texture registrar (D3D12 / Vulkan) ───────────────────────────
    // The renderer DLL does not link ImGui, so backends whose ImTextureID is an
    // ImGui-owned object (D3D12: a GPU SRV descriptor in ImGui's heap; Vulkan: a
    // VkDescriptorSet from ImGui_ImplVulkan_AddTexture) cannot build the handle
    // themselves. The editor installs this callback after ImGui is initialized;
    // the backend creates+uploads the GPU texture and then calls the registrar to
    // turn its native handle into an ImGui ImTextureID.
    //   D3D12:  a = ID3D12Resource*,  b = nullptr for a new ImGui heap slot, or
    //           a handle this registrar returned earlier: the new resource's
    //           SRV is written into THAT slot and the same handle comes back
    //           (a resized world-preview target; ImGui's heap has 64 slots and
    //           no free path from here). The caller has made sure the GPU no
    //           longer reads the old view.
    //   Vulkan: a = VkImageView,      b = VkSampler. (A resized preview target
    //           rewrites its descriptor set itself — vkUpdateDescriptorSets.)
    void SetImGuiTextureRegistrar(std::function<void*(void*, void*)> fn) { m_imguiTexRegistrar = std::move(fn); }

    // ── Night-sky moon texture (optional) ──────────────────────────────────
    // Pushed once by the app. The backend uploads the RGBA8, tightly-packed
    // pixels and samples them on the moon disk in the procedural night sky.
    // Passing nullptr or a zero size leaves the moon as a plain disk.
    virtual void  SetMoonTexture(const void* /*rgba8Pixels*/, int /*width*/, int /*height*/) {}

    // ── Debug line overlay (editor gizmos / visualisations) ────────────────
    // Uploaded every frame from the editor's DebugDrawBuffer. The backend
    // draws them as world-space line segments on top of the opaque scene but
    // before post-process so they participate in tonemap. Passing an empty
    // vector is a no-op / clears any previously submitted lines.
    virtual void SetDebugLines(const std::vector<DebugLine>& /*lines*/) {}

    // ── Post chain on the swapchain path (the packaged game) ───────────────
    // A backend whose post chain (HDR, bloom, tonemap, AA, TAA, SSR) lives only
    // in the offscreen viewport frame cannot tell a game from an editor that has
    // not sized its viewport yet: both have no viewport request. The game says
    // so here — every frame, so this only stores a flag; Render() does the work.
    // true = run the viewport frame at the back buffer's size and present its
    // result; false (default) = draw the scene straight into the back buffer.
    // OpenGL and Metal attach their chain to whatever target is bound and ignore
    // it. Declared last so every vtable slot before it stays where it was.
    virtual void SetSwapchainPostProcessing(bool /*enabled*/) {}

    // ── Water disturbances (the rings on the water surface) ────────────────
    // The live rings the water physics raised where a body went in or out of the
    // surface, pushed every frame by the application loop (the scene's
    // HE::water::RippleField::pack, Renderer/WaterRipples.h). Every graph material
    // sees them through the Lighting ABI (HE::FillMaterialWater at the fill sites);
    // the Water Ripple node reads them. Default: none — a frame that never calls
    // this draws the water exactly as it always did. Plain storage, not virtual: no
    // backend overrides it, and a new virtual would move the vtable slots of
    // everything declared after it. The member sits after every other one.
    void SetWaterRipples(const WaterRippleBlock& w) { m_waterRipples = w; }
    const WaterRippleBlock& GetWaterRipples() const { return m_waterRipples; }

    // ── World-scale landscape (Thema 326) ──────────────────────────────────
    // The application's LandscapeRuntime, as a callback: once per main scene frame
    // the backend calls it with the view-projection it is about to use (origin-
    // relative world to ITS clip space) and whether its clip depth is 0..1, and
    // gets the patches to draw plus the image uploads
    // to execute BEFORE drawing (LandscapeRenderFrame.h). Executing a frame it
    // asked for is the backend's duty: the runtime counts uploads as done. Empty
    // (the default) = no landscape. Only the main scene pass asks, never a preview
    // or a thumbnail. Plain storage, not virtual, for the reason SetWaterRipples
    // gives; the member sits after every other one.
    void SetLandscapeProvider(HE::LandscapeProvider p) { m_landscapeProvider = std::move(p); }
    const HE::LandscapeProvider& GetLandscapeProvider() const { return m_landscapeProvider; }

    // ── Dynamic frame generation (Capabilities::dynamicFrameGenerationDLSS) ──
    // On: DLSS-G picks the multiplier per frame to meet the display's rate, SetFrameGeneration's being the most it may
    // use (1 = off stays off). Pushed by the game every frame. Plain storage, not virtual, for the reason
    // SetWaterRipples gives; the member sits after every other one.
    void SetFrameGenerationDynamic(bool on) { m_frameGenDynamic = on; }
    bool GetFrameGenerationDynamic() const { return m_frameGenDynamic; }

    // ── Latency: the point right before a frame polls input ───────────────────
    // Application's loop calls LatencyInputPoint() just before it polls events; a backend with a latency reducer that
    // wants that point (AMD Anti-Lag 2: "just before the input is polled") installs its hook once. Not virtual, for the
    // reason SetWaterRipples gives; the member sits after every other one.
    void LatencyInputPoint() { if (m_latencyInputPoint) m_latencyInputPoint(); }
    void SetLatencyInputPointHook(std::function<void()> hook) { m_latencyInputPoint = std::move(hook); }

protected:
    OverlayCallback      m_overlayCallback;
    HE::RenderPath       m_renderPath           = HE::RenderPath::Forward;
    QualitySettings      m_quality;
    HE::GpuInfo          m_adapterInfo;   // set by each backend's Initialize
    HE::GpuDrivenCaps    m_gpuDriven;     // likewise
    HE::ViewMode         m_viewMode             = HE::ViewMode::Lit;
    HorizonWorld*        m_world                = nullptr;
    ContentManager*      m_contentManager       = nullptr;
    EditorCameraOverride m_editorCamera;
    EnvironmentSettings  m_environment;
    // Viewport texture handle registered by the editor with the ImGui GPU backend.
    // OpenGL/D3D11 override GetViewportTexture() and ignore this field; D3D12 and
    // Vulkan return it so the editor can control descriptor lifetime.
    void*                m_viewportImGuiHandle  = nullptr;
    // Editor-installed callback that converts a backend native texture handle into
    // an ImGui ImTextureID. See SetImGuiTextureRegistrar above. Null on backends
    // (OpenGL/D3D11) that build the handle directly inside CreateImGuiTexture.
    std::function<void*(void*, void*)> m_imguiTexRegistrar;
    // Last: appended after every older member so their offsets stay where they were.
    WaterRippleBlock     m_waterRipples;
    HE::LandscapeProvider m_landscapeProvider;
    bool                 m_frameGenDynamic = false;
    std::function<void()> m_latencyInputPoint;
};
