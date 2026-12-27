#include "Backends/D3D11/D3D11Renderer.h"
#include "Backends/Streamline/StreamlineDlss.h"   // NVIDIA DLSS through Streamline (AAMethod::DLSS, native size)
#include "Backends/AntiLag/AntiLag2.h"            // AMD Anti-Lag 2 (low latency on Radeon)
#include <Window/Window.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/TextureArrayBuild.h> // texture-array payload layout (Thema 158)
#include <ContentManager/TextureBlockDecode.h> // CPU BC1/BC3/BC4/BC5 expand when the device cannot sample them
#include <HorizonRendering/RenderWorld.h>
#include <HorizonRendering/RvtTilePatches.h>   // the tile ground's patches a virtual texture's consumer serves
#include <HorizonRendering/GiCasterRange.h>
#include <HorizonRendering/GiHeightfield.h>
#include <HorizonRendering/UnderwaterCausticsShared.h> // shared wave trains for the caustic pass
#include <HorizonRendering/UnderwaterSurfaceShared.h>  // the tessellated surface height for the post passes
#include <Renderer/UIRenderObject.h>
#include <Renderer/UIFont.h>
#include <Diagnostics/EngineProfiler.h>
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/FrameCull.h>
#include <HorizonRendering/ShadowCache.h>      // the kept sun cascades (gpu-driven step 15)
#include <HorizonRendering/GpuScene.h>         // the GPU's copy of the static objects, and the mesh -> material lookup (step 26)
#include <HorizonRendering/GeometryPool.h>     // one vertex + one index buffer for every static mesh (step 26)
#include <HorizonRendering/GpuCullBuckets.h>   // the buckets a GPU cull draws (step 26)
#include <HorizonRendering/ClusterArena.h>     // cluster LOD: the DAGs' arena and the select's tables (step 46)
#include <ContentManager/ClusterMesh.h>        // HE::clusterLodActive
#include <numeric>
#include <span>
#include <unordered_set>
#include <HorizonRendering/FrustumCuller.h>
#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/MaterialScalars.h>
#include <HorizonRendering/RenderGraph.h>
#include <HorizonRendering/CommandBuffer.h>
#include <Math/AABB.h>
#include <Types/UUID.h>
#include <HorizonRendering/GiBvh.h>          // GI: CPU BLAS (shared with GL/Vulkan/Metal-SW)
#include <HorizonRendering/GiBlasStore.h>    // GI: per-mesh BLAS cache in the concatenated arrays
#include <HorizonRendering/GiInstanceSurface.h> // GI reflections: a hit's albedo / emissive (all backends)
#include <HorizonRendering/GiLandscape.h>       // GI reflections: painted / auto landscape at a hit (all backends)
#include <HorizonRendering/GIProbeGrid.h>    // GI: probe-grid fit + refit policy (all backends)
#include <HorizonRendering/GIJitter.h>       // GI: wrapped cone-jitter frame index (all backends)
#include <HorizonRendering/GIReflectionTier.h> // GI reflections: rays/blur reach per quality tier (all backends)
#include <ContentManager/DefaultAssets.h>    // GI: default-cube occluder fallback
#include <material/MaterialShaderLibrary.h> // A4: shared cross-backend material shader layer (unguarded, like Vulkan/D3D12)
#include <MaterialGraph/MaterialGraph.h>     // kMatMaxGraphTextures (heTexP0..3)
#include <MaterialGraph/RvtLookup.h>        // kRvtTableBinding (t40..t43), kRvtAlbedoColdBinding (t44..t46)
#include <ContentManager/BlockEncode.h>     // RVT cold pages: BC7 encode on a worker thread (Thema 333 step 9)
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
// ── Cross-backend renderer helpers (audit 1a) ────────────────────────────────
// Each of these replaced a private copy that every backend carried; the copies
// were byte-identical by contract (the GPU reads the packed bytes positionally),
// so the shared versions are what keeps GL == Metal == Vulkan == D3D.
#include <HorizonRendering/SkyNoise3D.h>      // CPU sky/cloud noise volume bake
#include <HorizonRendering/SsaoKernel.h>      // SSAO sample kernel + rotation noise
#include <HorizonRendering/SkyFrameParams.h>  // HE::BuildSkyFrameParams (folds in the cloud wind vector)
#include <HorizonRendering/CloudDeck.h>      // which transparent draws lie behind the 3D cloud deck
#include <HorizonRendering/MotionBlurShared.h> // HE::motionBlurReproject / motionBlurParams
#include <HorizonRendering/SkyShaderSource.h> // the GL sky, cross-compiled for the sky pass
#include <HorizonRendering/SkyEnvBake.h>      // shared CPU sky bake (graph materials' heSkyEnv)
#include <JobSystem/JobSystem.h>              // parallel_for for that bake
#include <glm/gtc/packing.hpp>                // packHalf1x16 (RGBA16F cube upload)
#if defined(HE_HAVE_SHADERC)
#include "ShaderCompiler.h"                   // he::shaderc::compileHlslPinned (sky pass)
#endif
#include <HorizonRendering/LightPacking.h>    // GPU light window + shadow-mask lights
#include <HorizonRendering/ClipSpace.h>       // GL depth (-1..1) → D3D depth (0..1)
#include <HorizonRendering/WorldPreviewGrid.h> // RenderWorldPreview: grid, background, dump
#include <HorizonRendering/WorldPreviewFrame.h> // RenderWorldPreview: camera, snapshot, light
#include <HorizonRendering/RenderConstants.h> // shadow-map size, GPU timer ring depth
#include <HorizonRendering/TemporalAA.h>      // TAA jitter sequence + jittered matrix (shared with D3D12/Vulkan)
#include <HorizonRendering/GraphTextureMisses.h> // graph-texture misses forgotten per content epoch
#include <Diagnostics/Profiler.h>             // HE_PROFILE_SCOPE_N — GI accel split of Render()
#include <Renderer/GpuPassTimeline.h>         // per-pass GPU timing: GpuPassScope
#include "Backends/D3D_Shared/HlslSources.h"  // HLSL byte-identical to the D3D12 backend
#include "Backends/D3D_Shared/ClusterSelectHlsl.h"
#include "Backends/D3D_Shared/D3DStartupTiming.h" // [startup] phase/compile timing (Thema 196)
#include "Backends/D3D_Shared/DxgiAdapterLog.h"   // names the GPU in the log
#include "Backends/D3D_Shared/Fsr1Hlsl.h"         // FSR 1 (EASU + RCAS): render scale
#include "Backends/D3D_Shared/UIMaterialD3D.h"    // a material on a UI quad, shared with D3D12 (Thema 342)
#include "Backends/D3D11/D3D11MaterialBindings.h" // A4: heLandscapeWeights t14/s0 per draw, shared with he_tests (Thema 57)
#include "Backends/D3D11/D3D11Landscape.h"        // the world-scale landscape (Thema 326)
#include <SDL3/SDL.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_4.h>   // IDXGIAdapter3::QueryVideoMemoryInfo (HE_RVT_MEMLOG)
#include <wrl/client.h>
#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <functional>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <memory>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <Diagnostics/Logger.h>

using Microsoft::WRL::ComPtr;
// Every FXC call below goes through the stopwatch (D3DStartupTiming.h).
using HE::d3dtiming::timedD3DCompile;

// [blind] added D3D11 sky+IBL+debuglines parity

// ─── Shader sources ─────────────────────────────────────────────────────────
// Everything that is byte-identical to the D3D12 backend — the sky colour
// function, the sky VS, debug lines, the skinned VS, SSAO/HBAO/GTAO, the
// fullscreen-triangle VS + tonemap, and all five GI stages — now lives in
// Backends/D3D_Shared/HlslSources.h. That header also spells out why the HLSL
// that is still embedded below is NOT shared (different resource bindings, a
// feature the other backend has and this one does not). Pulled in unqualified
// so the compile sites further down read exactly as they did before.
using namespace HE::hlsl;
// An instanced vertex shader's index into t3 on D3D11: a per-instance attribute (vertex buffer 3 holds 0, 1, 2, ...), because
// SV_InstanceID leaves the draw's start instance out and the GPU's indirect draws name their first slot there (gpu-driven step 46).
static const std::string kPosHLSL11    = std::string("#define HE_INSTANCE_ID INSTANCEIX\n") + kSSAOPosHLSL;
static const std::string kGiGBufHLSL11 = std::string("#define HE_INSTANCE_ID INSTANCEIX\n") + kGiGBufHLSL;

// ─── Sky background pass HLSL (FALLBACK) ────────────────────────────────────
// The sky pass normally runs the GL sky cross-compiled through he::shaderc
// (HorizonRendering/SkyShaderSource.h, see createSkyPipeline). This older,
// reduced sky — gradient atmosphere, 2D aurora, no nebula/cirrus/god rays — is
// only what a build without the cross-compiler, or a failed compile, draws.
// PSSky: reconstruct world ray from inv(viewProj), evaluate sky + effects.
// Prepend kSkyFuncHLSL when compiling so skyColor() is in scope.
static const char* kSkyPSHLSL = R"HLSL(
cbuffer SkyEnv : register(b0)
{
    float4x4 uInvViewProj;
    float3   uSunDir;       float  uTimeOfDay;
    float3   uSunColor;     float  uCloudCoverage;
    float3   uWind;         float  uTime;
    float3   uAuroraColor;  float  uAurora;
    float    uMilkyWay;     float  uFlash; int uHasMoonTex; float _skyPad;
};
Texture2D    uMoonTex   : register(t0);
SamplerState uSkyLinear : register(s0);
Texture3D    uNoise      : register(t1);
SamplerState uSkyWrap    : register(s1);

// ── Hash / noise (pure math) ─────────────────────────────────────────────────
float starHash(float3 p)
{
    p = frac(p * 0.1031f); p += dot(p, p.zyx + 31.32f);
    return frac((p.x + p.y) * p.z);
}
// Trilinear value noise sampled from the precomputed uNoise volume (.r channel
// holds starHash at the integer lattice). Pre-smoothstepping the fractional
// coordinate reproduces the old smoothstep interpolation via the hardware linear
// filter; +0.5 lands integer lattice points on texel centres. The 1/256 is the
// tile PERIOD in world units (independent of the texel resolution kNoiseN).
float starNoise3(float3 p)
{
    float3 f = frac(p);
    float3 q = floor(p) + f * f * (3.0f - 2.0f * f) + 0.5f;
    return uNoise.SampleLevel(uSkyWrap, q * (1.0f / 256.0f), 0).r;
}
float starFbm3(float3 p, int oct)
{
    float v=0.0f, a=0.5f;
    for (int i=0;i<oct;++i){v+=a*starNoise3(p);p*=2.03f;a*=0.5f;}
    return v;
}
float cloudHash(float2 p)
{
    p=frac(p*float2(127.1f,311.7f)); p+=dot(p,p+34.56f); return frac(p.x*p.y);
}
float cloudNoise(float2 p)
{
    float2 i=floor(p),f=frac(p),u=f*f*(3.0f-2.0f*f);
    return lerp(lerp(cloudHash(i),cloudHash(i+float2(1,0)),u.x),
                lerp(cloudHash(i+float2(0,1)),cloudHash(i+float2(1,1)),u.x),u.y);
}
float cloudFbm(float2 p)
{
    float v=0.0f,a=0.5f;
    for(int i=0;i<5;++i){v+=a*cloudNoise(p);p*=2.02f;a*=0.5f;}
    return v;
}

// ── Celestial rotation ────────────────────────────────────────────────────────
float3 celestialDir(float3 dir, float tod)
{
    float a=tod*6.2831853f;
    float3 axis=normalize(float3(0.22f,0.92f,0.32f));
    float c=cos(a),s=sin(a);
    return dir*c+cross(axis,dir)*s+axis*dot(axis,dir)*(1.0f-c);
}
float galacticBand(float3 cd)
{
    float3 gN=normalize(float3(0.46f,0.52f,-0.72f));
    float d=dot(normalize(cd),gN); return exp(-d*d*7.0f);
}

// ── Star field ────────────────────────────────────────────────────────────────
float3 starField(float3 dir, float3 cdir, float3 sunDir, float t, float mw)
{
    float night=1.0f-smoothstep(-0.10f,0.10f,clamp(sunDir.y,-0.2f,1.0f));
    if(night<=0.0f||dir.y<=0.0f) return (float3)0;
    float band=galacticBand(cdir), mwc=clamp(mw,0.0f,1.0f);
    float thresh=lerp(0.92f,lerp(0.86f,0.72f,mwc),band);
    float3 p=cdir*70.0f, cell=floor(p);
    float present=starHash(cell);
    if(present<thresh) return (float3)0;
    float3 sp=float3(starHash(cell+1.7f),starHash(cell+4.3f),starHash(cell+8.9f));
    float d=length(frac(p)-sp);
    float sizeH=starHash(cell+5.7f), big=sizeH*sizeH*sizeH;
    float radius=lerp(0.05f,0.17f,big);
    float core=smoothstep(radius,0.0f,d); core*=core;
    float halo=smoothstep(radius*3.0f,radius,d)*(big*big)*0.35f;
    float shape=core+halo;
    float mag=(0.4f+0.6f*smoothstep(thresh,1.0f,present))*lerp(0.7f,2.7f,big);
    float twPhase=starHash(cell+23.5f)*6.2831f, twFreq=2.0f+4.0f*starHash(cell+47.1f);
    float tw=0.7f+0.3f*sin(t*twFreq+twPhase);
    float horizon=smoothstep(0.0f,0.15f,dir.y);
    float3 tint=lerp(float3(0.80f,0.88f,1.0f),float3(1.0f,0.93f,0.82f),starHash(cell+12.1f));
    float bandDim=lerp(1.6f,lerp(0.9f,1.5f,mwc),band);
    return tint*(shape*mag*tw*horizon*night*bandDim);
}

// ── Aurora ────────────────────────────────────────────────────────────────────
float3 aurora(float3 dir, float3 sunDir, float t, float intensity, float3 auroraCol)
{
    if(intensity<=0.0f) return (float3)0;
    float night=1.0f-smoothstep(-0.10f,0.10f,clamp(sunDir.y,-0.2f,1.0f));
    if(night<=0.0f||dir.y<=0.04f) return (float3)0;
    float2 P=dir.xz/(dir.y+0.45f);
    float along=P.x, across=P.y;
    float wave=0.40f*sin(along*0.7f+t*0.15f)+0.30f*cloudFbm(float2(along*0.35f-t*0.04f,3.0f));
    float phase=across*0.30f+wave;
    float f=abs(frac(phase)-0.5f);
    float ribbon=smoothstep(0.10f,0.45f,f);
    float stri=cloudFbm(float2(along*6.0f+t*0.25f,across*1.2f));
    float curtain=ribbon*(0.45f+0.55f*smoothstep(0.30f,0.80f,stri));
    float patches=0.65f+0.35f*smoothstep(0.25f,0.85f,cloudFbm(float2(along*0.45f+t*0.03f,across*0.4f+9.0f)));
    float hcol=smoothstep(0.05f,0.60f,dir.y);
    float3 bCol=auroraCol*float3(0.60f,0.15f,0.90f), tCol=auroraCol*float3(0.30f,0.90f,0.70f);
    float3 col=lerp(lerp(bCol,auroraCol,smoothstep(0.0f,0.5f,hcol)),tCol,smoothstep(0.5f,1.0f,hcol));
    float fade=smoothstep(0.03f,0.16f,dir.y)*(1.0f-smoothstep(0.78f,1.0f,dir.y));
    return col*(curtain*patches*fade*intensity*night*5.0f);
}

// ── Moon disk ─────────────────────────────────────────────────────────────────
float3 moonDisk(float3 dir, float3 sunDir)
{
    float day=smoothstep(-0.10f,0.10f,clamp(sunDir.y,-0.2f,1.0f)), night=1.0f-day;
    if(night<=0.0f) return (float3)0;
    float3 moonDir2=normalize(float3(-sunDir.x,-sunDir.y,sunDir.z));
    if(dot(dir,moonDir2)<=0.0f) return (float3)0;
    float3 right=normalize(cross(float3(0,1,0),moonDir2)), up=cross(moonDir2,right);
    const float kR=0.030f;
    float2 q=float2(dot(dir,right),dot(dir,up))/kR;
    float r=length(q); if(r>1.0f) return (float3)0;
    float tex=uHasMoonTex?uMoonTex.Sample(uSkyLinear,q*0.5f+0.5f).r:1.0f;
    float limb=sqrt(max(1.0f-r*r,0.0f)), edge=smoothstep(1.0f,0.90f,r);
    return float3(0.92f,0.94f,1.00f)*(tex*limb*edge*3.0f*night);
}

// ── Volumetric cloud layer (3D noise-volume slab raymarch) ────────────────────
// Cloud slab heights (arbitrary world units in the sky-ray hemisphere model).
// Taller slab than a thin sheet so the billows read as towering cumuli.
static const float kCloudBase  = 1.0f;
static const float kCloudTop   = 2.6f;
static const float kCloudScale = 1.2f;    // spatial frequency of the cloud field
// Worley (cellular) lookup from the noise volume's G channel — bright at the cell
// feature points. fBm of it is the billowy cumulus shape. The bake already tiles,
// so a plain trilinear fetch is enough (Worley is C0-smooth).
float worleyNoise3(float3 p)
{
    return uNoise.SampleLevel(uSkyWrap, p * (1.0f / 256.0f), 0).g;
}
float worleyFbm(float3 p)
{
    return worleyNoise3(p)        * 0.625f
         + worleyNoise3(p * 2.03f) * 0.25f
         + worleyNoise3(p * 4.06f) * 0.125f;
}
// Henyey-Greenstein phase: forward-biased scattering so the cloud edges facing the
// sun glow (the golden sunset rim / silver lining). g>0 peaks toward the light.
float hgPhase(float cosT, float g)
{
    float g2 = g * g;
    return (1.0f - g2) / (12.566371f * pow(max(1.0f + g2 - 2.0f * g * cosT, 1e-4f), 1.5f));
}
// Rounded vertical density taper so the slab reads as puffy bodies, not a sheet.
float cloudHeightGrad(float y)
{
    float hf = clamp((y - kCloudBase) / (kCloudTop - kCloudBase), 0.0f, 1.0f);
    return smoothstep(0.0f, 0.25f, hf) * (1.0f - smoothstep(0.6f, 1.0f, hf));
}
// Full density at a world point: billowy Worley (the cauliflower shape) over a
// large-scale perlin coverage field, thresholded by the coverage slider and shaped
// by the slab height. The slab-height taper is a pure analytic function of pos.y,
// so test it FIRST and bail with zero texture fetches when outside the slab.
float cloudDensity(float3 pos, float time, float coverage, float3 wind)
{
    float hgrad = cloudHeightGrad(pos.y);
    if (hgrad <= 0.0f) return 0.0f;                                // outside slab → no fetches
    float3 p      = pos * kCloudScale + wind * time;
    float  morph  = time * 0.030f;                                 // slow forming/dissolving
    float  perlin = starFbm3(p + float3(0.0f, morph, 0.0f), 4);    // large-scale coverage
    float  billow = worleyFbm(p * 0.9f + float3(morph, 0.0f, 0.0f)); // fine cauliflower detail
    float  base   = perlin * 0.5f + billow * 0.55f;
    float  lo     = lerp(0.70f, 0.22f, clamp(coverage, 0.0f, 1.0f));
    return smoothstep(lo, lo + 0.13f, base) * hgrad;
}
// Density for the sun light-march. Slightly fewer octaves than the view density
// (shadows are lower-frequency); the slab-height test bails with zero fetches when
// the sun-ward sample steps out of the slab.
float cloudShadowDensity(float3 pos, float time, float coverage, float3 wind)
{
    float hgrad = cloudHeightGrad(pos.y);
    if (hgrad <= 0.0f) return 0.0f;
    float3 p      = pos * kCloudScale + wind * time;
    float  morph  = time * 0.030f;
    float  perlin = starFbm3(p + float3(0.0f, morph, 0.0f), 3);
    float  billow = worleyNoise3(p * 0.9f + float3(morph, 0.0f, 0.0f)) * 0.7f
                  + worleyNoise3(p * 1.8f) * 0.3f;
    float  base   = perlin * 0.5f + billow * 0.55f;
    float  lo     = lerp(0.70f, 0.22f, clamp(coverage, 0.0f, 1.0f));
    return smoothstep(lo, lo + 0.13f, base) * hgrad;
}
float3 applyClouds(float3 baseSky, float3 dir, float3 sunDir, float t,
                   float coverage, float3 sunColor, float3 wind)
{
    if(coverage <= 0.0f) return baseSky;          // clear sky → skip the whole raymarch
    dir    = normalize(dir);
    sunDir = normalize(sunDir);
    if(dir.y < 0.02f) return baseSky;             // no clouds at/below the horizon

    // March the view ray through the cloud slab between base and top heights.
    // A deterministic per-ray offset breaks up otherwise coherent sample planes
    // that show up as visible horizontal cloud layers near grazing view angles.
    float s0 = kCloudBase / max(dir.y, 1e-3f);
    float s1 = kCloudTop  / max(dir.y, 1e-3f);
    const int N = 16;
    float ds = (s1 - s0) / float(N);
    float jitter = cloudHash(dir.xz * 173.3f + float2(dir.y * 37.1f, dir.y * 19.7f));

    // Day/night/dusk drive the cloud colour (independent of the drift clock).
    float sunY = clamp(sunDir.y, -0.2f, 1.0f);
    float day  = smoothstep(-0.10f, 0.10f, sunY);
    float dusk = smoothstep(-0.06f, 0.05f, sunY) * (1.0f - smoothstep(0.05f, 0.28f, sunY));

    // Forward-scatter phase (view vs. sun) — constant along the ray, so compute once.
    float costh = max(dot(dir, sunDir), 0.0f);
    float phase = lerp(hgPhase(costh, 0.6f), hgPhase(costh, -0.3f), 0.25f);

    float T = 1.0f;                                 // transmittance along the view ray
    float3 L = (float3)0;                           // accumulated in-scattered colour
    for(int i = 0; i < N; ++i)
    {
        float s   = s0 + (float(i) + jitter) * ds;
        float3 pos = dir * s;
        float dens = cloudDensity(pos, t, coverage, wind);
        if(dens > 0.001f)
        {
            // Light-march toward the sun: Beer's-law self-shadowing (3 steps for a
            // smooth shadow gradient; fewer steps undersample and flicker).
            float shadow = 0.0f;
            for(int j = 1; j <= 3; ++j)
                shadow += cloudShadowDensity(pos + sunDir * (float(j) * 0.25f), t, coverage, wind);
            float sun    = exp(-shadow * 1.7f);
            float powder = 1.0f - exp(-dens * 3.0f); // dark soft edges (powder effect)
            float lit    = sun * powder;

            // Higher-contrast shading: dark cool shaded base, sun-coloured lit tops.
            float3 dayCol   = lerp(float3(0.17f, 0.20f, 0.29f), sunColor * 1.12f, lit);
            float3 nightCol = lerp(float3(0.015f, 0.018f, 0.035f), float3(0.26f, 0.29f, 0.45f), lit);
            float3 cloudCol = lerp(nightCol, dayCol, day);
            float3 duskTop  = sunColor * float3(1.25f, 0.55f, 0.28f);
            cloudCol = lerp(cloudCol, duskTop, dusk * lit * 0.9f);
            // Moonlit silver: moon rises on the opposite arc from the sun.
            float3 cMoonDir = normalize(float3(-sunDir.x, -sunDir.y, sunDir.z));
            float  cMoonUp  = clamp((cMoonDir.y + 0.10f) / 0.25f, 0.0f, 1.0f);
            cloudCol += float3(0.20f, 0.22f, 0.38f) * lit * cMoonUp * (1.0f - day) * 0.25f;
            // Forward-scatter glow: Henyey-Greenstein-weighted direct sunlight makes
            // the sun-facing edges flare gold (the silver lining), strongest when
            // looking toward the sun and where the cloud isn't self-shadowed.
            cloudCol += sunColor * (phase * sun * 0.9f * max(day, dusk));
            // Cheap vertical depth: tops catch the light (bright crown), the base
            // sits in self-shadow (darker, cooler) — fakes the volumetric
            // "cauliflower" relief from just the sample's height in the slab.
            float hTone = smoothstep(kCloudBase, kCloudTop, pos.y);
            cloudCol *= lerp(0.5f, 1.15f, hTone);
            cloudCol += float3(0.07f, 0.10f, 0.17f) * ((1.0f - hTone) * day * 0.25f);

            float opticalDepth = dens * ds * 7.0f;
            float a = 1.0f - exp(-opticalDepth);
            L += T * a * cloudCol;
            T *= 1.0f - a;
            if(T < 0.02f) break;
        }
    }

    // Fade the whole cloud layer out into the horizon haze.
    float horizon = smoothstep(0.02f, 0.16f, dir.y);
    T = 1.0f - (1.0f - T) * horizon;
    L *= horizon;
    return baseSky * T + L;
}

struct SkyVSOut { float4 pos : SV_POSITION; float2 ndc : TEXCOORD0; };
float4 PSSky(SkyVSOut i) : SV_TARGET
{
    // Reconstruct world-space ray. D3D NDC z in [0,1]: 0=near, 1=far.
    float4 wp1=mul(uInvViewProj,float4(i.ndc,1.0f,1.0f)); // far
    float4 wp0=mul(uInvViewProj,float4(i.ndc,0.0f,1.0f)); // near
    // Normalize: applyClouds/starField/aurora/moonDisk all assume unit-length dir.
    // Without this, ds is scaled by the far-plane distance making cloud opacity ~0.
    float3 dir=normalize(wp1.xyz/wp1.w - wp0.xyz/wp0.w);
    float3 col=skyColor(dir,uSunDir);
    float nightF=1.0f-smoothstep(-0.10f,0.10f,clamp(normalize(uSunDir).y,-0.2f,1.0f));
    if(nightF>0.0f)
    {
        float3 cdir=celestialDir(dir,uTimeOfDay);
        col+=starField(dir,cdir,uSunDir,uTime,uMilkyWay);
        col+=aurora(dir,uSunDir,uTime,uAurora,uAuroraColor);
        col+=moonDisk(dir,uSunDir);
    }
    col=applyClouds(col,dir,uSunDir,uTime,uCloudCoverage,uSunColor,uWind);
    col+=uFlash*float3(0.85f,0.90f,1.0f);
    return float4(col,1.0f);
}
)HLSL";

// ─── Embedded HLSL ──────────────────────────────────────────────────────────
// Same unlit Blinn-Phong as the GL/Metal backends. Matrices come straight from
// glm (column-major); HLSL's default cbuffer matrix packing is column_major, so
// mul(M, v) reproduces the GLSL `uMVP * vec4(pos,1)` without transposing.
static const char* kSceneHLSL = R"HLSL(
cbuffer PerObject : register(b0)
{
    float4x4 uMVP;
    float4x4 uModel;
    float4   uColor;    // rgb = base color, a = hasTexture (0/1)
    // x = metallic, y = roughness, z = opacity,
    // w = 1 when the object IGNORES shadows (MeshComponent::receivesShadow ==
    //     false). Inverted on purpose: every zero-initialised PerObjectCB fill
    //     (shadow pass, GI G-buffer, previews) then keeps shadowing.
    float4   uPBR;
};
cbuffer PerFrame : register(b1)
{
    float4   uCameraPos;        // xyz
    int4     uLightCount;       // x = count
    float4   uLightPos[8];      // xyz pos,  w type (0 dir / 1 point / 2 spot)
    float4   uLightDir[8];      // xyz dir,  w cos(spot half angle)
    float4   uLightColor[8];    // rgb,      w intensity
    float4   uLightParams[8];   // x range
    // Cascaded shadow maps (mirrors GL's uCascadeVP/uCascadeSplits and Metal's
    // SceneUniforms): per-cascade light view-proj in D3D clip (kD3DClipFix
    // pre-applied on the CPU), the planar view-space far distance of each
    // cascade (w = cascade count) and the camera forward the cascade pick
    // measures that distance along. uShadowBias = project ShadowSettings
    // receiver bias (x = slope-scaled factor, y = minimum).
    float4x4 uCascadeVP[3];
    float4   uCascadeSplits;
    float4   uCameraFwd;        // xyz = world forward, w = 1 / shadow map size
    float4   uShadowBias;
    int4     uShadowEnabled;    // x = 0/1, y = 1 → tint fragments by cascade (debug),
                                 // z = 1 → Unlit/Wireframe view (heLitP's twin below)
    float4   uSunDir;           // xyz = sun direction toward sky, w unused
    float4   uFog;              // x = fogDensity, y = fogHeightFalloff
    float4   uViewport;        // x=width, y=height, z=ssaoEnabled (0/1)
    float4   uGIParams;        // x = GI enabled (0/1), y = indirect intensity, w = albedo mip bias (FSR 1, else 0)
    float4   uGIGridOrigin;    // xyz = probe grid origin, w = spacing
    float4   uGIGridCounts;    // xyz = probe counts, w = probesPerRow
    // Forward SSR (docs/ssr-cross-backend-plan.md C5): x = 1 → a trace ran this
    // frame and uSSRFwd holds it, y = intensity, z = max roughness, w = 0. The
    // same four lanes heLitP reads out of Lighting::ssr — must stay in step with
    // PerFrameCB, which is memcpy'd into this cbuffer whole.
    float4   uSSRParams;
    // Local (point/spot) shadow atlas (mirrors Metal's SceneUniforms::
    // localShadowVP / GL's uLocalShadowVP): one light view-proj per atlas layer
    // in D3D clip (kD3DClipFix pre-applied), 16 layers = spot 1 / point 6
    // cube faces. uLightParams[i].y is the light's base layer (-1 = casts no
    // local shadow). uLocalShadowParams.x = 1 / atlas size.
    float4x4 uLocalShadowVP[16];
    float4   uLocalShadowParams;
    // Clustered lighting (plan P7 on the forward path, HE::BuildClusterLights):
    // x/y/z = cluster grid dims (x == 0 → clustering off, the 8-light window
    // then carries point/spot lights too), w = gridZ / log(far / near).
    // uClusterCamFwd.xyz = camera forward the depth slice is measured along,
    // w = the grid's near plane. Appended last — the cbuffer is memcpy'd whole.
    float4   uClusterParams;
    float4   uClusterCamFwd;
    // rgb = RenderWorld::ambient, the flat never-black floor GL/Metal add as
    // `+ ambient * diffuseColor`. Read ONLY in the GI branch below (Thema 159):
    // the probes bounce actual lights only, so without it a GI-mask shadow
    // band went black where GL shows grey. The non-GI branch keeps its
    // documented drift (GI off stays bit-identical). Appended last.
    float4   uAmbient;
};

Texture2D    uTexture   : register(t0);
// Directional CSM depth array — one slice per cascade, sampled through the
// dedicated point/clamp shadow sampler on s3 (a PCF tap must read ONE texel's
// depth, and the wrap sampler on s0 would pull the opposite edge in).
Texture2DArray uShadowMap : register(t1);
Texture2D    uAO        : register(t2);
Texture2D    uGIShadow  : register(t4); // half-res ray-traced sun-shadow mask
Texture2D    uGIIrr     : register(t5); // DDGI irradiance atlas (RGBA16F)
Texture2D    uGIVis     : register(t6); // DDGI visibility atlas (RG16F)
Texture2D    uGILocal   : register(t7); // half-res local-light visibility mask (1 channel per light, first 4)
// Half-res screen-space reflection trace (rgb = reflected radiance, a =
// confidence). t16 on purpose: the low SRV registers are all spoken for
// (t0..t7 here and in the graph materials, t8..t13 the pinned SSR pass block,
// t14/t15 the decals) and D3D11 has 128 SRV slots — only samplers (16) and
// constant buffers (14) are scarce, which is why this one shares uGISampler.
Texture2D    uSSRFwd    : register(t16);
// Local (point/spot) shadow atlas — 16-layer depth array, sampled through the
// same point/clamp sampler (s3) as the cascades. t17: next free register after
// the SSR result; the D3D12 scene shader uses the same one (shared contract).
Texture2DArray uLocalShadowMap : register(t17);
// Clustered lighting lists (HE::BuildClusterLights in LightPacking.h): 4 float4
// per light (posType / dirCos / colourIntensity / {range, atlas layer + 1,
// GI mask channel + 1, 0}), one {offset, count} per cluster, and the flat
// index list. t18..t20: the next free registers after the local atlas; the
// D3D12 scene shader uses the same ones (shared contract). Read only when
// uClusterParams.x > 0 — the buffers are bound whenever that is the case.
StructuredBuffer<float4> uClusterLights : register(t18);
StructuredBuffer<uint2>  uClusterGrid   : register(t19);
StructuredBuffer<uint>   uClusterIdx    : register(t20);
SamplerState uSampler   : register(s0);
SamplerState uAOSampler : register(s1);
SamplerState uGISampler : register(s2); // linear clamp (mask upsample + atlases)
SamplerState uShadowSampler : register(s3); // point clamp (CSM depth array)

// Signed-octahedral mapping (direction → texel UV) — must match the probe
// kernel's octDecode and the GL/Metal implementations byte-for-byte.
float2 giOctEncode(float3 n)
{
    float2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
    float2 signP = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return (n.z <= 0.0) ? ((1.0 - abs(p.yx)) * signP) : p;
}

static const int GI_PROBE_OCT = 8; // must match the host's kGIProbeOctSize

// DDGI probe sampling — trilinear over the 8 surrounding probes × soft
// backface × Chebyshev visibility. Direct port of the GL/Metal version.
float3 sampleDDGIIrradiance(float3 P, float3 N)
{
    int gx = int(uGIGridCounts.x), gy = int(uGIGridCounts.y), gz = int(uGIGridCounts.z);
    if (gx <= 0 || gy <= 0 || gz <= 0) return float3(0, 0, 0);
    int probesPerRow = max(1, int(uGIGridCounts.w));
    int probeRows    = int(ceil(float(gx * gy * gz) / float(probesPerRow)));
    float2 atlasSizeTexels = float2(probesPerRow, probeRows) * float(GI_PROBE_OCT);
    float spacing = max(uGIGridOrigin.w, 1e-4);

    float3 gridSpace = (P - uGIGridOrigin.xyz) / spacing;
    float3 base      = floor(gridSpace);
    float3 fracP     = gridSpace - base;

    float3 sumColor  = float3(0, 0, 0);
    float  sumWeight = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        float3 offs = float3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        float3 cell = base + offs;
        if (any(cell < 0.0) || cell.x >= float(gx) || cell.y >= float(gy) || cell.z >= float(gz))
            continue;
        int probeIndex = int(cell.x) + int(cell.y) * gx + int(cell.z) * gx * gy;

        float3 trilinear = lerp(1.0 - fracP, fracP, offs);
        float weight = trilinear.x * trilinear.y * trilinear.z;
        if (weight <= 1e-5) continue;

        float3 probePos   = uGIGridOrigin.xyz + cell * spacing;
        float3 toProbe    = probePos - P;
        float  dist       = max(length(toProbe), 1e-4);
        float3 dirToProbe = toProbe / dist;

        weight *= max(0.05, dot(N, dirToProbe) * 0.5 + 0.5);

        float2 tileOrigin = float2(probeIndex % probesPerRow,
                                   probeIndex / probesPerRow) * float(GI_PROBE_OCT);

        float2 visUV = (tileOrigin + (giOctEncode(-dirToProbe) * 0.5 + 0.5) * float(GI_PROBE_OCT)) / atlasSizeTexels;
        float2 visSample = uGIVis.SampleLevel(uGISampler, visUV, 0).rg;
        float mean = visSample.x, mean2 = visSample.y;
        float variance = abs(mean2 - mean * mean);
        float chebyshev = 1.0;
        if (dist > mean)
        {
            float dd = dist - mean;
            chebyshev = variance / (variance + dd * dd);
            chebyshev = chebyshev * chebyshev * chebyshev;
        }
        weight *= max(chebyshev, 0.05);

        float2 irrUV = (tileOrigin + (giOctEncode(N) * 0.5 + 0.5) * float(GI_PROBE_OCT)) / atlasSizeTexels;
        sumColor  += uGIIrr.SampleLevel(uGISampler, irrUV, 0).rgb * weight;
        sumWeight += weight;
    }
    return sumColor / max(sumWeight, 1e-4);
}

struct VSIn  { float3 pos : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD0; };
struct VSOut { float4 clip : SV_POSITION; float3 worldPos : TEXCOORD0; float3 normal : TEXCOORD1; float2 uv : TEXCOORD2; };

VSOut VSMain(VSIn i)
{
    VSOut o;
    o.worldPos = mul(uModel, float4(i.pos, 1.0)).xyz;
    o.normal   = mul((float3x3)uModel, i.normal);
    o.uv       = i.uv;
    o.clip     = mul(uMVP, float4(i.pos, 1.0));
    return o;
}
// Instanced geometry (A3): one DrawIndexedInstanced replaces the per-instance draw
// loop. Per-instance mvp + model live in a structured buffer at t3, indexed by
// INSTANCEIX (SV_InstanceID + the draw's start instance), filled by the CPU exactly like uploadObject (same column-major glm
// bytes as the PerObject cbuffer → identical mul() math). uColor/uPBR stay in the
// shared PerObject cbuffer (batch-constant). Reuses PSMain.
struct InstXform { float4x4 mvp; float4x4 model; };
StructuredBuffer<InstXform> gInstances : register(t3);
VSOut VSMainInstanced(VSIn i, uint iid : INSTANCEIX)
{
    InstXform x = gInstances[iid];
    VSOut o;
    o.worldPos = mul(x.model, float4(i.pos, 1.0)).xyz;
    o.normal   = mul((float3x3)x.model, i.normal);
    o.uv       = i.uv;
    o.clip     = mul(x.mvp, float4(i.pos, 1.0));
    return o;
}

// Depth-only vertex shader for the shadow pass: uMVP carries lightVP * model.
float4 VSDepth(VSIn i) : SV_POSITION
{
    return mul(uMVP, float4(i.pos, 1.0));
}
// Instanced twin for a run of same-mesh shadow casters: one DrawIndexedInstanced
// per run. The CPU fills gInstances (t3) with {lightClip * model, model}, the
// same product VSDepth gets through uMVP, so the depth map does not change.
float4 VSDepthInstanced(VSIn i, uint iid : INSTANCEIX) : SV_POSITION
{
    return mul(gInstances[iid].mvp, float4(i.pos, 1.0));
}

// Cascaded shadows — the HLSL twin of Metal's shadowFactor() (same top-left
// texture origin and [0,1] clip depth) and GL's computeShadow(): pick the first
// cascade whose far distance covers the fragment (by PLANAR camera-forward
// distance, the same measure the extractor split the cascades with — euclidean
// distance would push screen-edge pixels into a too-coarse cascade), project
// into that cascade's light clip, normal-offset + slope-scaled bias scaled by
// cascade, 3×3 PCF over its slice of the depth array. outCascade returns the
// chosen index for the debug tint.
float shadowFactor(float3 worldPos, float3 N, float3 L, out int outCascade)
{
    outCascade = 0;
    if (uShadowEnabled.x == 0) return 1.0;
    float viewDist = dot(worldPos - uCameraPos.xyz, uCameraFwd.xyz);
    int count = int(uCascadeSplits.w);
    int c = (count > 0) ? count - 1 : 0;
    if      (count > 0 && viewDist < uCascadeSplits.x) c = 0;
    else if (count > 1 && viewDist < uCascadeSplits.y) c = 1;
    else if (count > 2 && viewDist < uCascadeSplits.z) c = 2;
    c = clamp(c, 0, 2);
    outCascade = c;

    // Normal-offset bias scaled by cascade — coarser (farther) cascades have
    // larger texels and need a bigger offset to avoid acne.
    float4 lp = mul(uCascadeVP[c], float4(worldPos + N * (0.06 * float(c + 1)), 1.0));
    float3 p  = lp.xyz / lp.w;                            // z already [0,1] (D3D clip)
    float2 uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5); // top-left origin
    float  texel = uCameraFwd.w;                          // 1 / shadow map size
    // Reject one texel inside the border so the 3×3 kernel never reads outside
    // this cascade (clamped neighbour texels → edge fringes).
    if (p.z > 1.0 || any(uv < texel) || any(uv > 1.0 - texel)) return 1.0;
    float ndl  = saturate(dot(N, L));
    float bias = clamp(uShadowBias.x * tan(acos(ndl)), uShadowBias.y, 0.02) * float(c + 1);
    float vis = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            float cd = uShadowMap.Sample(uShadowSampler,
                                         float3(uv + float2(x, y) * texel, float(c))).r;
            vis += (p.z - bias > cd) ? 0.0 : 1.0;
        }
    // No direct-light floor in shadow (GL/Metal agree): ambient + IBL already
    // provide the indirect minimum; a floor bleeds sun colour into shadow.
    return vis / 9.0;
}

// Point/spot shadow lookup in the local shadow atlas — the HLSL twin of Metal's
// localShadowFactor(). Spot lights project into their single perspective
// layer; point lights first pick the cube face from the fragment→light
// vector's major axis (faces stored as 6 consecutive array layers, +X −X +Y
// −Y +Z −Z), then project into that face's layer. Same 3×3 PCF and
// normal-offset bias family as the directional CSM above; the receiver bias
// is fixed (the project ShadowSettings pair tunes the cascades only, as on
// Metal/GL). Takes the light EXPLICITLY (position + type, decoded atlas base
// layer with -1 = none) so the 8-light window and the cluster lists share it
// — the twin of the preamble's heClusterShadow.
float localShadowFactor(float4 posType, int base, float3 worldPos, float3 N)
{
    // uLocalShadowParams.y = atlas rendered + bound this frame. First gate on
    // purpose: a zero-initialised PerFrame fill has lightParams.y = 0, which
    // would otherwise read as "layer 0" and sample an unbound atlas as black.
    if (uLocalShadowParams.y < 0.5) return 1.0;
    if (base < 0) return 1.0;
    int layer = base;
    if (int(posType.w) == 1) // point: major-axis cube-face pick
    {
        float3 d = worldPos - posType.xyz;
        float3 a = abs(d);
        int face;
        if      (a.x >= a.y && a.x >= a.z) face = (d.x > 0.0) ? 0 : 1;
        else if (a.y >= a.z)               face = (d.y > 0.0) ? 2 : 3;
        else                               face = (d.z > 0.0) ? 4 : 5;
        layer = base + face;
    }
    float3 toL = normalize(posType.xyz - worldPos);
    float  ndl = saturate(dot(N, toL));
    float4 lp = mul(uLocalShadowVP[layer], float4(worldPos + N * 0.02, 1.0));
    if (lp.w <= 0.0) return 1.0;                          // behind the light's near plane
    float3 p  = lp.xyz / lp.w;                            // z in [0,1] (D3D clip)
    float2 uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5); // top-left origin
    float  texel = uLocalShadowParams.x;                  // 1 / atlas size
    if (p.z > 1.0 || p.z < 0.0 || any(uv < texel) || any(uv > 1.0 - texel)) return 1.0;
    float bias = clamp(0.0015 * tan(acos(ndl)), 0.0006, 0.01);
    float vis = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            float cd = uLocalShadowMap.Sample(uShadowSampler,
                                              float3(uv + float2(x, y) * texel, float(layer))).r;
            vis += (p.z - bias > cd) ? 0.0 : 1.0;
        }
    return vis / 9.0;
}

// Cook-Torrance PBR helpers.
static const float PI11 = 3.14159265;
float D_GGX(float NdH, float a2) { float d = NdH*NdH*(a2-1.0)+1.0; return a2/(PI11*d*d+1e-6); }
float G_Schlick(float NdX, float k) { return NdX/(NdX*(1.0-k)+k); }
float3 F_Schlick(float VdH, float3 F0) { return F0+(1.0-F0)*pow(1.0-VdH, 5.0); }
float3 BRDF(float3 L, float3 V, float3 N, float3 base, float metallic, float roughness)
{
    float a   = roughness*roughness;
    float a2  = a*a;
    float k   = (roughness+1.0); k = k*k/8.0;
    float3 H  = normalize(L+V);
    float NdL = max(dot(N,L),0.0);
    float NdV = max(dot(N,V),0.0001);
    float NdH = max(dot(N,H),0.0);
    float VdH = max(dot(V,H),0.0);
    float3 F0 = lerp(float3(0.04,0.04,0.04), base, metallic);
    float3 F  = F_Schlick(VdH, F0);
    float  D  = D_GGX(NdH, a2);
    float  G  = G_Schlick(NdV,k)*G_Schlick(NdL,k);
    float3 spec = D*F*G / max(4.0*NdV*NdL, 1e-6);
    float3 kd = (1.0-F)*(1.0-metallic);
    return (kd*base/PI11 + spec)*NdL;
}

float4 PSMain(VSOut i) : SV_TARGET
{
    float3 base = (uColor.a > 0.5) ? uTexture.SampleBias(uSampler, i.uv, uGIParams.w).rgb : uColor.rgb;
    // Unlit view mode: the material's base colour and nothing else — before
    // any lighting, shadow or weather term. Twin of GL's uUnlit/Metal's
    // scene.unlit; heLitP in MaterialShaderLibrary.cpp covers graph materials
    // and the deferred resolve the same way.
    if (uShadowEnabled.z != 0)
        return float4(base, uPBR.z);
    float  met  = uPBR.x, rough = max(uPBR.y, 0.04);
    float3 N    = normalize(i.normal);

    // Flat-shade fallback for a scene without any light. With clustering on
    // the window holds directional lights only, so a night scene of point
    // lights has uLightCount.x == 0 and still must NOT land here — the CPU
    // zeroes uClusterParams.x when there is no light at all.
    if (uLightCount.x == 0 && uClusterParams.x < 0.5)
    {
        float3 L    = normalize(float3(0.5, 0.8, 0.6));
        float  diff = 0.35 + 0.65 * max(dot(N, L), 0.0);
        return float4(base * diff, uPBR.z);
    }

    float3 V      = normalize(uCameraPos.xyz - i.worldPos);
    // IBL ambient: sample sky in surface normal and reflection direction.
    float3 Nup    = normalize(float3(N.x, max(N.y, 0.1f), N.z));
    float3 Rrough = normalize(lerp(reflect(-V, N), N, rough));
    float3 F0     = lerp(float3(0.04f,0.04f,0.04f), base, met);
    float3 kd     = (1.0f - F0) * (1.0f - met);
    float3 ambDiff = skyColor(Nup,    uSunDir.xyz) * base * kd;
    // FORWARD reflection cascade (sky → SSR). SYNC: this is the heLitP twin in
    // MaterialShaderLibrary.cpp and the same stage GL's kUnlitFS, Metal's
    // fragmentMain and Vulkan's scene.frag carry — a graph material next to a
    // built-in one must mix the sources identically, or the same mirror changes
    // appearance with the material type. There is no ray-traced-GI-reflection
    // stage between the two here: D3D11 has none, and its gate would be a
    // constant zero. The trace carries no per-pixel roughness (the half-res
    // pre-pass has no material data), so the roughness fade lives HERE, with the
    // exact shading value. No `f` suffixes on the two constants below — the
    // cross-copy drift test in tests/test_culling.cpp matches this text.
    float3 envSpec = skyColor(Rrough, uSunDir.xyz);
    if (uSSRParams.x > 0.5)
    {
        float4 sr   = uSSRFwd.SampleLevel(uGISampler, i.clip.xy / uViewport.xy, 0);
        float fade = 1.0 - smoothstep(uSSRParams.z * 0.7, uSSRParams.z, rough);
        envSpec = lerp(envSpec, sr.rgb, sr.a * uSSRParams.y * fade);
    }
    // Fresnel (Schlick, roughness-aware — same term as heLitP, ssr-plan P4).
    float  NdV = saturate(dot(N, V));
    float3 fresnelSpec = F0
        + (max(float3(1.0f - rough, 1.0f - rough, 1.0f - rough), F0) - F0) * pow(1.0f - NdV, 5.0f);
    float3 ambSpec = envSpec * fresnelSpec;
    float ao = (uViewport.z > 0.5f) ? uAO.SampleLevel(uAOSampler, i.clip.xy / uViewport.xy, 0).r : 1.0f;
    // GI replaces the AO-gated IBL diffuse with probe-grid indirect (spec IBL
    // stays in both branches) — mirrors the GL/Metal gi.enabled branch.
    float3 result;
    if (uGIParams.x > 0.5f)
        result = sampleDDGIIrradiance(i.worldPos, N) * base * kd * uGIParams.y
               + ambSpec * (1.0f - 0.6f * rough) + uAmbient.rgb * base * (1.0f - met);
    else
        result = ao * (ambDiff * 0.35f + ambSpec * (1.0f - 0.6f * rough));

    int giLocalIdx = 0; // counter over non-directional lights → local-mask channel
    int dbgCascade = 0; // cascade chosen by the directional shadow (debug tint)
    for (int li = 0; li < uLightCount.x; ++li)
    {
        int   type  = (int)uLightPos[li].w;
        float3 L;
        float atten = 1.0;
        if (type == 0)
        {
            L = normalize(-uLightDir[li].xyz);
        }
        else
        {
            float3 d    = uLightPos[li].xyz - i.worldPos;
            float  dist = max(length(d), 1e-4);
            L = d / dist;
            float range = max(uLightParams[li].x, 1e-4);
            atten = saturate(1.0 - dist / range);
            atten *= atten;
            if (type == 2)
            {
                float c       = dot(-L, normalize(uLightDir[li].xyz));
                float cosCone = uLightDir[li].w;
                atten *= smoothstep(cosCone, lerp(cosCone, 1.0, 0.2), c);
            }
        }
        // Directional lights: ray-traced screen-space mask when GI is on
        // (replaces the cascade array entirely), else the CSM lookup. An
        // if/else rather than a ternary so the `out` cascade index is written
        // only on the shadow-map branch (mirrors GL).
        float sh = 1.0;
        if (type == 0)
        {
            if (uGIParams.x > 0.5f) sh = uGIShadow.SampleLevel(uGISampler, i.clip.xy / uViewport.xy, 0).r;
            else                    sh = shadowFactor(i.worldPos, N, L, dbgCascade);
        }
        else
        {
            // Local (point/spot) lights: shadow-mapped when the light casts
            // shadows (uLightParams.y = atlas base layer, set by the extractor).
            // When GI is active the ray-traced hard mask (first 4 local lights)
            // is combined in via min() — the map covers lights the mask can't.
            // Mirrors Metal/GL.
            sh = localShadowFactor(uLightPos[li], int(uLightParams[li].y), i.worldPos, N);
            if (uGIParams.x > 0.5f && giLocalIdx < 4)
                sh = min(sh, uGILocal.SampleLevel(uGISampler, i.clip.xy / uViewport.xy, 0)[giLocalIdx]);
            giLocalIdx++;
        }
        // "Receives Shadow" off: the object is lit as if nothing occluded it.
        // After BOTH branches so it covers the shadow map and the GI masks alike.
        if (uPBR.w > 0.5f) sh = 1.0;
        result += BRDF(L, V, N, base, met, rough) * uLightColor[li].rgb * uLightColor[li].w * atten * sh;
    }
    // Clustered point/spot lights (plan P7 on the forward path): the fragment
    // picks its screen tile × log-depth slice and shades only that cluster's
    // list — the same attenuation, shadow and BRDF as the window loop above,
    // so HE_FORWARD_CLUSTER=0 (window carries everything) is a byte-for-byte
    // A/B of the first 8 lights. Mirrors heClusterLighting in the deferred
    // resolve (MaterialShaderLibrary.cpp), including the GI mask channel
    // carried in params.z.
    if (uClusterParams.x > 0.5)
    {
        float  nearZ = max(uClusterCamFwd.w, 1e-4);
        float  viewZ = max(dot(i.worldPos - uCameraPos.xyz, uClusterCamFwd.xyz), nearZ);
        int    gx = int(uClusterParams.x), gy = int(uClusterParams.y), gz = int(uClusterParams.z);
        float2 cuv = i.clip.xy / uViewport.xy; // top-left origin, like the CPU scatter
        int    cx = clamp(int(cuv.x * float(gx)), 0, gx - 1);
        int    cy = clamp(int(cuv.y * float(gy)), 0, gy - 1);
        int    cz = clamp(int(log(viewZ / nearZ) * uClusterParams.w), 0, gz - 1);
        uint2  cell = uClusterGrid[(cz * gy + cy) * gx + cx];
        [loop] for (uint k = 0; k < cell.y; ++k)
        {
            uint   ci      = uClusterIdx[cell.x + k] * 4u;
            float4 posType = uClusterLights[ci + 0u];
            float4 dirCos  = uClusterLights[ci + 1u];
            float4 colInt  = uClusterLights[ci + 2u];
            float4 params  = uClusterLights[ci + 3u];
            float3 d    = posType.xyz - i.worldPos;
            float  dist = max(length(d), 1e-4);
            float3 L    = d / dist;
            float  range = max(params.x, 1e-4);
            float  atten = saturate(1.0 - dist / range);
            atten *= atten;
            if (posType.w > 1.5) // spot cone
            {
                float c       = dot(-L, normalize(dirCos.xyz));
                float cosCone = dirCos.w;
                atten *= smoothstep(cosCone, lerp(cosCone, 1.0, 0.2), c);
            }
            if (atten <= 0.0) continue;
            // params.y = atlas base layer + 1 (0 = none), params.z = GI local
            // mask channel + 1 (0 = none; assigned with the window's exact
            // first-4 scan, so the light keeps the channel the mask rendered).
            float sh = localShadowFactor(posType, int(params.y) - 1, i.worldPos, N);
            int   mc = int(params.z) - 1;
            if (uGIParams.x > 0.5f && mc >= 0)
                sh = min(sh, uGILocal.SampleLevel(uGISampler, i.clip.xy / uViewport.xy, 0)[mc]);
            if (uPBR.w > 0.5f) sh = 1.0;
            result += BRDF(L, V, N, base, met, rough) * colInt.rgb * colInt.w * atten * sh;
        }
    }
    // Atmospheric fog
    if (uFog.x > 0.0f) {
        float3 ray = i.worldPos - uCameraPos.xyz;
        float dist = max(length(ray), 1e-4f);
        float k = uFog.y * ray.y;
        float ta = abs(k) > 1e-4f ? (1.0f - exp(-k)) / k : 1.0f;
        float opt = uFog.x * dist * exp(-uFog.y * uCameraPos.y) * ta;
        float f = 1.0f - exp(-opt);
        float3 fogCol = skyColor(ray/dist, uSunDir.xyz);
        result = lerp(result, fogCol, clamp(f, 0.0f, 1.0f));
    }
    // Debug: tint each fragment by its shadow cascade (red / green / blue /
    // yellow) so the cascade split placement is verifiable at a glance.
    // Mirrors GL and Metal (IRenderer::SetShadowDebug).
    if (uShadowEnabled.y != 0 && uShadowEnabled.x != 0)
    {
        const float3 tint[4] = { float3(1.0, 0.4, 0.4), float3(0.4, 1.0, 0.4),
                                 float3(0.4, 0.6, 1.0), float3(1.0, 1.0, 0.4) };
        result *= tint[min(dbgCascade, 3)];
    }
    return float4(result, uPBR.z);
}

// ─── Deferred G-buffer (built-in materials, Thema 150) ──────────────────────
// Writes surface ATTRIBUTES instead of shading them; the fullscreen resolve
// (MaterialShaderLibrary::deferredResolve → heLitP) lights them once per
// visible pixel. GL's kGBufFS / Metal's gbufferMain with D3D11's own inputs:
// the PerObject cbuffer and VSOut above, so VSMain and VSMainInstanced feed it
// unchanged. Base colour by GL's and Metal's rule (texture × uColor; the draw
// passes 1.0 / 0.55 for a mesh without a material, see drawDC) — PSMain lets the
// texture replace uColor instead. Specular 0.5 = the dielectric F0 0.04 PSMain uses,
// emissive 0, material AO 1. A named entry, not `main` — the validator maps
// `main` to ps_5_0 by default and this file compiles every entry by name.
struct GBufOut
{
    float4 gb0 : SV_Target0; // rgb BaseColor, a Metallic   (R8G8B8A8_UNORM_SRGB)
    float4 gb1 : SV_Target1; // rg oct Normal, b Roughness, a Specular (RGBA16F)
    float4 gb2 : SV_Target2; // rgb Emissive, a Material-AO  (RGBA16F)
};
GBufOut GBufPS(VSOut i)
{
    GBufOut o;
    float3 base = (uColor.a > 0.5) ? uTexture.SampleBias(uSampler, i.uv, uGIParams.w).rgb * uColor.rgb : uColor.rgb;
    float3 N    = normalize(i.normal);
    o.gb0 = float4(base, saturate(uPBR.x));
    o.gb1 = float4(giOctEncode(N) * 0.5 + 0.5, saturate(uPBR.y), 0.5);
    o.gb2 = float4(0.0, 0.0, 0.0, 1.0);
    return o;
}
)HLSL";

// ─── PostProcess HLSL ───────────────────────────────────────────────────────
// kFSTriangleVS + kTonemapHLSL moved to D3D_Shared/HlslSources.h (byte-identical
// to D3D12's). FXAA and the two bloom passes stay here: the D3D12 copies declare
// an extra `Texture2D _dummy : register(t1)` for their root signature.

// AA = Off (docs/anti-aliasing-plan.md). The resolve pass is what fills the
// viewport target, so it always draws — with this passthrough instead of FXAA.
static const char* kAABlitHLSL = R"HLSL(
Texture2D    uScene : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0) { float2 uRcpFrame; float2 _pad; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target {
    return float4(uScene.Sample(uSamp, i.uv).rgb, 1);
}
)HLSL";

// SMAA-style spatial AA (docs/anti-aliasing-plan.md, A1) — the HLSL twin of the
// GL kSmaaFS / Metal smaaFragment. Find the span the pixel's boundary belongs
// to, classify both ends, derive the coverage analytically from the position
// inside the span, blend perpendicular. Orthogonal (L/Z/U) patterns only — no
// AreaTex, hence no diagonals and no corner rounding. Keep in step with the GL
// version: the three are meant to produce the same image.
static const char* kSmaaHLSL = R"HLSL(
Texture2D    uScene : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0) { float2 uRcpFrame; float2 _pad; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
static const float kEdgeMin     = 1.0/24.0;
static const float kEdgeRel     = 1.0/8.0;
// 8 single-texel steps, then double steps: 32 texels of reach. Reach decides
// whether shallow edges get antialiased at all — see the GL twin.
static const int   kFineSteps   = 8;
static const int   kSearchIters = 20;
float luma(float3 c) { return dot(c, float3(0.299,0.587,0.114)); }
float lumaAt(float2 uv) { return luma(uScene.Sample(uSamp, uv).rgb); }
float smaaSearch(float2 uv, float2 along, float2 across, float thr,
                 out bool ended, out float outerLuma)
{
    ended = false; outerLuma = 0.0;
    float dist = 0.0;
    for (int i = 0; i < kSearchIters; ++i)
    {
        float st = (i < kFineSteps) ? 1.0 : 2.0;
        dist += st;
        float2 p = uv + along * dist;
        float  a = lumaAt(p);
        float  b = lumaAt(p + across);
        if (abs(a - b) < thr) { ended = true; outerLuma = a; return dist - st; }
    }
    return dist;
}
float smaaCover(float t, float y1, float y2, bool split)
{
    float f = split ? ((t < 0.5) ? lerp(y1, 0.0, t * 2.0) : lerp(0.0, y2, (t - 0.5) * 2.0))
                    : lerp(y1, y2, t);
    return max(0.0, -f);
}
float smaaWeight(float2 uv, float2 along, float2 across, float lumaP, float lumaO, float thr)
{
    bool  e1, e2;
    float o1, o2;
    float d1 = smaaSearch(uv, -along, across, thr, e1, o1);
    float d2 = smaaSearch(uv,  along, across, thr, e2, o2);
    float len = d1 + d2 + 1.0;
    float t   = (d1 + 0.5) / len;
    float y1  = e1 ? (abs(o1 - lumaO) < abs(o1 - lumaP) ? -0.5 : 0.5) : 0.0;
    float y2  = e2 ? (abs(o2 - lumaO) < abs(o2 - lumaP) ? -0.5 : 0.5) : 0.0;
    bool  split = (e1 && e2 && y1 == y2);
    // Quadrature across the pixel, not one sample at its centre — see the GL twin.
    float dt = 0.25 / len;
    return 0.5 * (smaaCover(clamp(t - dt, 0.0, 1.0), y1, y2, split)
                + smaaCover(clamp(t + dt, 0.0, 1.0), y1, y2, split));
}
float4 main(In i) : SV_Target {
    float2 rcp = uRcpFrame;
    float3 C  = uScene.Sample(uSamp, i.uv).rgb;
    float  lC = luma(C);
    float  lW = lumaAt(i.uv + float2(-rcp.x, 0.0));
    float  lE = lumaAt(i.uv + float2( rcp.x, 0.0));
    float  lN = lumaAt(i.uv + float2(0.0, -rcp.y));
    float  lS = lumaAt(i.uv + float2(0.0,  rcp.y));
    float lMax = max(lC, max(max(lW, lE), max(lN, lS)));
    float lMin = min(lC, min(min(lW, lE), min(lN, lS)));
    float thr  = max(kEdgeMin, lMax * kEdgeRel);
    if (lMax - lMin < thr) return float4(C, 1);
    float edgeH = abs(lN - 2.0 * lC + lS);
    float edgeV = abs(lW - 2.0 * lC + lE);
    float wA = 0.0, wB = 0.0;
    float2 offA, offB;
    if (edgeH >= edgeV)
    {
        offA = float2(0.0, -rcp.y); offB = float2(0.0, rcp.y);
        if (abs(lC - lN) >= thr) wA = smaaWeight(i.uv, float2(rcp.x, 0.0), offA, lC, lN, thr);
        if (abs(lC - lS) >= thr) wB = smaaWeight(i.uv, float2(rcp.x, 0.0), offB, lC, lS, thr);
    }
    else
    {
        offA = float2(-rcp.x, 0.0); offB = float2(rcp.x, 0.0);
        if (abs(lC - lW) >= thr) wA = smaaWeight(i.uv, float2(0.0, rcp.y), offA, lC, lW, thr);
        if (abs(lC - lE) >= thr) wB = smaaWeight(i.uv, float2(0.0, rcp.y), offB, lC, lE, thr);
    }
    float sum = wA + wB;
    if (sum > 1.0) { wA /= sum; wB /= sum; sum = 1.0; }
    float3 outC = C * (1.0 - sum)
                + wA * uScene.Sample(uSamp, i.uv + offA).rgb
                + wB * uScene.Sample(uSamp, i.uv + offB).rgb;
    return float4(outC, 1);
}
)HLSL";

// Lottes FXAA — classic 3x3 neighbourhood edge blend, run on the
// tonemapped LDR image (t0).  cbuffer b0: { rcpFrame.xy }.
static const char* kFxaaHLSL = R"HLSL(
Texture2D    uScene : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0) { float2 uRcpFrame; float2 _pad; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float luma(float3 c) { return dot(c, float3(0.299,0.587,0.114)); }
float4 main(In i) : SV_Target {
    const float EMIN=1.0/24.0, EMAX=1.0/8.0, SMAX=8.0;
    float3 M  = uScene.Sample(uSamp, i.uv).rgb;
    float  lM = luma(M);
    float  lNW= luma(uScene.Sample(uSamp, i.uv+float2(-1,-1)*uRcpFrame).rgb);
    float  lNE= luma(uScene.Sample(uSamp, i.uv+float2( 1,-1)*uRcpFrame).rgb);
    float  lSW= luma(uScene.Sample(uSamp, i.uv+float2(-1, 1)*uRcpFrame).rgb);
    float  lSE= luma(uScene.Sample(uSamp, i.uv+float2( 1, 1)*uRcpFrame).rgb);
    float  lMin=min(lM,min(min(lNW,lNE),min(lSW,lSE)));
    float  lMax=max(lM,max(max(lNW,lNE),max(lSW,lSE)));
    float  rng =lMax-lMin;
    if (rng < max(EMIN, lMax*EMAX)) return float4(M,1);
    float2 dir; dir.x=-((lNW+lNE)-(lSW+lSE)); dir.y=(lNW+lSW)-(lNE+lSE);
    float  dr=max((lNW+lNE+lSW+lSE)*0.25*(1.0/8.0),1.0/128.0);
    float  rdr=1.0/(min(abs(dir.x),abs(dir.y))+dr);
    dir=clamp(dir*rdr,-SMAX,SMAX)*uRcpFrame;
    float3 A=0.5*(uScene.Sample(uSamp,i.uv+dir*(1.0/3.0-0.5)).rgb
                 +uScene.Sample(uSamp,i.uv+dir*(2.0/3.0-0.5)).rgb);
    float3 B=A*0.5+0.25*(uScene.Sample(uSamp,i.uv+dir*-0.5).rgb
                         +uScene.Sample(uSamp,i.uv+dir* 0.5).rgb);
    float  lB=luma(B);
    return (lB<lMin||lB>lMax)?float4(A,1):float4(B,1);
}
)HLSL";

// Bloom bright-pass: soft-knee threshold, feeds the blur chain (t0 = HDR).
// cbuffer b0: { threshold, knee }.
static const char* kBloomBrightHLSL = R"HLSL(
Texture2D    uHDR  : register(t0);
SamplerState uSamp : register(s0);
cbuffer CB : register(b0) { float uThreshold; float uKnee; float2 _pad; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target {
    float3 c=uHDR.Sample(uSamp,i.uv).rgb;
    float  br=max(c.r,max(c.g,c.b));
    float  s=clamp(br-uThreshold+uKnee,0.0,2.0*uKnee);
    s=(s*s)/(4.0*uKnee+1e-4);
    float contrib=max(s,br-uThreshold)/max(br,1e-4);
    return float4(c*contrib,1.0);
}
)HLSL";

// Separable 9-tap Gaussian blur.  cbuffer b0: { texel.xy, horizontal }.
// Run as paired H/V passes (ping-pong) for an approximate 2D Gaussian.
static const char* kBloomBlurHLSL = R"HLSL(
Texture2D    uImage : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0) { float uTexelX; float uTexelY; int uHoriz; float _pad; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target {
    static const float w[5]={0.227027,0.1945946,0.1216216,0.054054,0.016216};
    float2 d=(uHoriz==1)?float2(uTexelX,0):float2(0,uTexelY);
    float3 r=uImage.Sample(uSamp,i.uv).rgb*w[0];
    [unroll] for(int k=1;k<5;++k){
        r+=uImage.Sample(uSamp,i.uv+d*k).rgb*w[k];
        r+=uImage.Sample(uSamp,i.uv-d*k).rgb*w[k];
    }
    return float4(r,1.0);
}
)HLSL";

// ─── 2D UI canvas HLSL ──────────────────────────────────────────────────────
// Generates a screen-space quad from SV_VertexID (0-3, TRIANGLESTRIP).
// cbuffer layout: see UICB below, 176 bytes.  uUVRect = {u0, v0, u1, v1} into
// the font atlas (glyph quads) or the image (textured quads); uMode: 0 = solid
// color, 1 = font-atlas glyph (alpha from the atlas R channel), 2 = textured
// quad (image x tint).  Mirrors kUIVS/kUIFS on the GL backend,
// including the "Schicht 0" shape (corner radii, border, gradient, soft edge,
// inner shadow): the pixel shader below is kUIFS line for line, so a widget
// looks the same on both.
static const char* kUIHLSL = R"HLSL(
cbuffer UICB : register(b0) {
    float4 uRect;      // xy = top-left in pixels, zw = size in pixels
    float4 uColor;     // rgba
    float4 uUVRect;    // glyph atlas UVs: xy = min, zw = max
    float2 uViewport;  // w, h in pixels
    float  uMode;      // 0 = solid quad, 1 = font-atlas glyph, 2 = textured quad
    float  _upad;
    float4 uRotation;  // { angle(radians), pivotX, pivotY, unused }
    float4 uCornerRadius;  // px per corner: TL, TR, BR, BL
    float4 uBorderColor;
    float4 uGradientColor;
    float4 uInnerColor;
    float4 uStyle0;    // x = border width px, y = gradient on, z = gradient angle deg, w = radial
    float4 uStyle1;    // x = blur px (drop shadow), y = inner shadow blur px, zw unused
};
Texture2D    uFontAtlas : register(t0);
SamplerState uSamp      : register(s0);
struct UIOut { float4 clip : SV_POSITION; float2 uv : TEXCOORD0; float2 local : TEXCOORD1; };
UIOut UIVSMain(uint vid : SV_VertexID)
{
    static const float2 c[4] = { float2(0,0), float2(1,0), float2(0,1), float2(1,1) };
    float2 uv = c[vid];
    float2 sp = uRect.xy + uv * uRect.zw;
    if (uRotation.x != 0.0f)
    {
        float sa = sin(uRotation.x), ca = cos(uRotation.x);
        float2 d = sp - uRotation.yz;
        sp = uRotation.yz + float2(d.x * ca - d.y * sa, d.x * sa + d.y * ca);
    }
    UIOut o;
    o.clip = float4(sp.x / uViewport.x * 2.0f - 1.0f,
                    1.0f - sp.y / uViewport.y * 2.0f,
                    0.0f, 1.0f);
    o.uv = lerp(uUVRect.xy, uUVRect.zw, uv);
    o.local = uv;      // 0..1 across the quad (for the rounded-rect SDF)
    return o;
}
// One rounded box, four radii (TL, TR, BR, BL); `p` relative to the centre, y
// down. Same function as heRoundedBoxSDF in kUIFS / the Metal path.
float heRoundedBoxSDF(float2 p, float2 halfSz, float4 radii)
{
    float r = (p.x > 0.0f) ? ((p.y > 0.0f) ? radii.z : radii.y)
                           : ((p.y > 0.0f) ? radii.w : radii.x);
    r = min(r, min(halfSz.x, halfSz.y));
    float2 q = abs(p) - (halfSz - r);
    return length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - r;
}
float heMaxRadius(float4 radii) { return max(max(radii.x, radii.y), max(radii.z, radii.w)); }
// uMode: 0 = solid colour, 1 = font-atlas glyph (alpha from .r), 2 = textured
// quad (RGBA, tinted by uColor). Modes 1 and 2 share t0: a glyph run binds the
// atlas there, an image its own texture.
float4 UIPSMain(UIOut i) : SV_TARGET
{
    if (uMode > 0.5f && uMode < 1.5f)
        return float4(uColor.rgb, uColor.a * uFontAtlas.Sample(uSamp, i.uv).r);
    if (uMode > 1.5f)
    {
        float4 t = uFontAtlas.Sample(uSamp, i.uv);
        float4 c = float4(uColor.rgb * t.rgb, uColor.a * t.a);
        if (heMaxRadius(uCornerRadius) <= 0.0f) return c;
        // A rounded image is the solid path's SDF applied to the sampled alpha.
        float dd = heRoundedBoxSDF((i.local - 0.5f) * uRect.zw, uRect.zw * 0.5f, uCornerRadius);
        return float4(c.rgb, c.a * saturate(0.5f - dd));
    }
    float4 fill = uColor;
    if (uStyle0.y > 0.5f)
    {
        float t;
        if (uStyle0.w > 0.5f)
        {
            // Radial: centre out to the farthest corner, in pixels.
            float2 dpx = (i.local - 0.5f) * uRect.zw;
            t = saturate(length(dpx) / max(1e-4f, length(uRect.zw * 0.5f)));
        }
        else
        {
            float a = uStyle0.z * 0.017453292f;
            float2 dir = float2(sin(a), cos(a));
            t = saturate(dot(i.local - 0.5f, dir) + 0.5f);
        }
        fill = lerp(uColor, uGradientColor, t);
    }
    const float borderW = uStyle0.x, blurPx = uStyle1.x, innerBlur = uStyle1.y;
    if (heMaxRadius(uCornerRadius) <= 0.0f && borderW <= 0.0f &&
        blurPx <= 0.0f && innerBlur <= 0.0f) return fill;
    // A blurred quad IS a drop shadow: the producer grew the rect by the blur.
    float2 halfsz = uRect.zw * 0.5f - blurPx;
    float d = heRoundedBoxSDF((i.local - 0.5f) * uRect.zw, halfsz, uCornerRadius);
    float cov = (blurPx > 0.0f) ? (1.0f - smoothstep(-blurPx, blurPx, d))
                                : saturate(0.5f - d);
    if (blurPx > 0.0f) return float4(fill.rgb, fill.a * cov);
    if (innerBlur > 0.0f)
    {
        float t = 1.0f - smoothstep(0.0f, innerBlur, -d);
        float ia = uInnerColor.a * saturate(t);
        fill = float4(lerp(fill.rgb, uInnerColor.rgb, ia), fill.a);
    }
    if (borderW <= 0.0f) return float4(fill.rgb, fill.a * cov);
    float inner = saturate(0.5f - (d + borderW));
    float3 rgb  = lerp(uBorderColor.rgb, fill.rgb, inner);
    float  al   = lerp(uBorderColor.a, fill.a, inner);
    return float4(rgb, al * cov);
}
)HLSL";

namespace
{
    // GPU mesh uploaded on first sight, mirroring the GL/Metal backends.
    struct GpuMesh
    {
        ComPtr<ID3D11Buffer>             vbuf;
        ComPtr<ID3D11Buffer>             ibuf;
        UINT                             indexCount = 0;
        ComPtr<ID3D11ShaderResourceView> texture; // base color, null = none
        HE::AABB                         localBounds;
        // A static mesh lives in the geometry pool (step 26): vbuf / ibuf are the pool's two buffers and the mesh starts at these
        // byte offsets, which every IASet call below passes. A mesh with its own buffers (the cube, a ribbon) has 0 and 0.
        UINT                             vbOffset = 0, ibOffset = 0;
        HE::GeometryPool::Range          geo;     // its pool range, to give back; !valid() = not pooled

        // The two bind calls of every draw of this mesh: the input layout's slot 0 and the index buffer.
        void bind(ID3D11DeviceContext* ctx) const
        {
            const UINT stride = 8 * sizeof(float);
            ctx->IASetVertexBuffers(0, 1, vbuf.GetAddressOf(), &stride, &vbOffset);
            ctx->IASetIndexBuffer(ibuf.Get(), DXGI_FORMAT_R32_UINT, ibOffset);
        }
    };

    // The index range a DrawCall covers on the mesh it ends up drawing — the
    // D3D11 twin of GL's/Metal's DrawIndexRange. A whole-mesh draw (indexCount
    // 0 — every one-section mesh, every draw before sections existed) spans
    // the buffer; a section draw takes its own [offset, count), CLAMPED to the
    // buffer: the draw loops substitute the default cube when the real mesh is
    // not resident yet, and a range taken from the real asset must not read
    // past the cube's index buffer. `start` is in INDICES, which is what
    // DrawIndexed's StartIndexLocation takes (GL wants a byte pointer, Metal a
    // byte offset — this is the one place the three differ).
    struct D3D11IndexRange { UINT count; UINT start; };
    static inline D3D11IndexRange DrawIndexRange(const DrawCall& dc, UINT meshIndexCount)
    {
        if (dc.indexCount == 0) return { meshIndexCount, 0u };
        const UINT off = std::min<UINT>(dc.indexOffset, meshIndexCount);
        const UINT cnt = std::min<UINT>(dc.indexCount, meshIndexCount - off);
        return { cnt, off };
    }

    // GPU resources for a skinned/skeletal mesh.
    // Three vertex buffers: interleaved pos+norm+uv (slot 0), bone IDs (slot 1), bone weights (slot 2).
    struct GpuSkeletalMesh
    {
        ComPtr<ID3D11Buffer>             vb;         // interleaved pos(12)+norm(12)+uv(8) = 32 bytes/vertex
        ComPtr<ID3D11Buffer>             boneIdVb;   // uint4 per vertex (16 bytes)
        ComPtr<ID3D11Buffer>             boneWgtVb;  // float4 per vertex (16 bytes)
        ComPtr<ID3D11Buffer>             ib;
        ComPtr<ID3D11ShaderResourceView> srv;        // albedo texture (may be null)
        int                              indexCount  = 0;
    };

    // Constant-buffer layouts must match the HLSL cbuffers exactly (16-byte rules).
    struct PerObjectCB
    {
        glm::mat4 mvp;
        glm::mat4 model;
        glm::vec4 color;   // rgb + hasTexture in .a
        glm::vec4 pbr;     // x=metallic, y=roughness, z=opacity
    };
    struct PerFrameCB
    {
        glm::vec4  cameraPos;
        glm::ivec4 lightCount;
        glm::vec4  lightPos[8];
        glm::vec4  lightDir[8];
        glm::vec4  lightColor[8];
        glm::vec4  lightParams[8];
        glm::mat4  cascadeVP[3];    // per-cascade light view-proj (D3D clip pre-applied)
        glm::vec4  cascadeSplits;   // xyz = planar view-space far distances, w = count
        glm::vec4  cameraFwd;       // xyz = world forward, w = 1 / shadow map size
        glm::vec4  shadowBias;      // x = slope-scaled factor, y = minimum
        glm::ivec4 shadowEnabled;   // x = 0/1, y = cascade debug tint, z = Unlit/Wireframe view
        glm::vec4  sunDir;   // xyz = sun direction
        glm::vec4  fog;      // x=fogDensity, y=fogHeightFalloff
        glm::vec4  viewport; // x=W, y=H, z=ssaoEnabled
        glm::vec4  giParams;     // x = GI enabled (0/1), y = indirect intensity
        glm::vec4  giGridOrigin; // xyz = probe grid origin, w = spacing
        glm::vec4  giGridCounts; // xyz = probe counts, w = probesPerRow
        glm::vec4  ssrParams;    // x = SSR gate, y = intensity, z = max roughness
        // Local (point/spot) shadow atlas: per-layer light view-proj (D3D clip
        // pre-applied), x = 1 / atlas size. Appended last — the cbuffer is
        // memcpy'd whole and the HLSL PerFrame block mirrors this order.
        glm::mat4  localShadowVP[16];
        glm::vec4  localShadowParams;
        // Clustered lighting: x/y/z = grid dims (0 = off), w = slice scale;
        // camFwd.xyz = depth axis, w = near (HE::ClusterLightBuild). Appended
        // last — the HLSL PerFrame block mirrors this order.
        glm::vec4  clusterParams;
        glm::vec4  clusterCamFwd;
        // rgb = RenderWorld::ambient, read only by the GI branch of the
        // built-in shader (Thema 159). Appended last — mirrors uAmbient.
        glm::vec4  ambient;
    };

    struct SkyCB {
        glm::mat4 invViewProj;
        glm::vec3 sunDir;    float timeOfDay;
        glm::vec3 sunColor;  float cloudCoverage;
        glm::vec3 wind;      float time;
        glm::vec3 auroraColor; float aurora;
        float milkyWay;      float flash; int hasMoonTex; float _pad;
    };
}

struct D3D11RendererImpl
{
    struct RvtColdWork;   // Thema 333 step 9, defined near D3D11Renderer::CreateRvtPool
    // Not reached via DestroyRvtPool() alone: the renderer's own destructor just drops this struct, and a raw rvtWork
    // would leave encode jobs on the pool that still write into it.
    ~D3D11RendererImpl();

    ComPtr<ID3D11Device>           device;
    ComPtr<IDXGIAdapter3>          adapter3;   // this process's video memory and the OS budget (GetFrameGpuStats)
    ComPtr<ID3D11DeviceContext>    context;
    ComPtr<IDXGISwapChain>         swapchain;
    // AMD Anti-Lag 2 on an AMD adapter (SetLowLatencyMode >= 1); its sleep runs at IRenderer::LatencyInputPoint.
    HE::AntiLag2                   antiLag;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> depthSRV; // C1: the same depth, readable (decals)
    ComPtr<ID3D11Texture2D>        depthTex;
    bool vsync = true;
    int  width = 0, height = 0;
    HWND hwnd = nullptr;                     // swapchain's output window, polled for its client size
    int  resizeFailedW = 0, resizeFailedH = 0; // last size ResizeBuffers refused — not retried every frame

    // ── Scene pipeline ──────────────────────────────────────────────────────
    ComPtr<ID3D11VertexShader>   vs;
    ComPtr<ID3D11VertexShader>       vsInstanced; // A3: instanced geometry VS (reads t3 structured buffer)
    ComPtr<ID3D11Buffer>             instanceSB;  // A3: per-instance {mvp,model}, dynamic structured buffer
    ComPtr<ID3D11ShaderResourceView> instanceSRV; // A3: SRV over instanceSB, bound at VS t3
    static constexpr UINT k_maxInstances = 65536; // instance-buffer capacity (A3)
    static constexpr UINT k_instStride   = 128;   // bytes per instance = 2 × float4x4 (mvp, model)
    static constexpr UINT k_instanceIdSlot = 3;   // vertex buffer slot of m_instIds: INSTANCEIX of the instanced vertex shaders
    // Clustered lighting (plan P7 on the forward path): three dynamic structured
    // buffers refilled per frame from HE::BuildClusterLights, bound at PS
    // t18/t19/t20 for the built-in scene shader. Sized once from the
    // LightPacking caps (256 lights × 4 float4, 3456 cells, 65536 indices).
    ComPtr<ID3D11Buffer>             clusterLightSB, clusterGridSB, clusterIdxSB;
    ComPtr<ID3D11ShaderResourceView> clusterLightSRV, clusterGridSRV, clusterIdxSRV;
    bool forwardClustered = true;  // HE_FORWARD_CLUSTER=0 → 8-light window A/B guard
    bool clusterCapWarned = false; // one log line when the caps drop lights
    // The same lists as RAW buffers on t24..t26 for graph materials
    // (fragmentClustered's ByteAddressBuffers, Thema 117) — a second set because
    // a D3D11 buffer cannot be structured and raw at once (D3D11MaterialBindings.h).
    // Same byte sizes as the structured set, refilled from the same build.
    ComPtr<ID3D11Buffer>             clusterLightRaw, clusterGridRaw, clusterIdxRaw;
    ComPtr<ID3D11ShaderResourceView> clusterLightRawSRV, clusterGridRawSRV, clusterIdxRawSRV;
    // Graph materials cross-compile fragmentClustered when the raw lists exist
    // and HE_FORWARD_CLUSTER is not 0. Both are settled before
    // createMaterialResources() sets m_matReady, i.e. before any material shader.
    bool matClustered() const { return forwardClustered && clusterLightRawSRV; }
    ComPtr<ID3D11PixelShader>    ps;
    ComPtr<ID3D11InputLayout>    inputLayout;
    ComPtr<ID3D11Buffer>         perObjectCB;
    ComPtr<ID3D11Buffer>         perFrameCB;
    ComPtr<ID3D11SamplerState>   sampler;
    // Texture quality (Thema 324/336): `sampler` (scene slot 0), m_matSampler (graph-material
    // textures) and decalTexSampler start at mip level `textureMinLod`; samplerFull is the
    // unclamped copy of the scene sampler for asset previews, which keep full detail.
    ComPtr<ID3D11SamplerState>   samplerFull;
    float                        textureMinLod = 0.0f;
    ComPtr<ID3D11DepthStencilState> depthState;           // camera passes: reversed-Z, GREATER (Thema 384 Schritt 3)
    ComPtr<ID3D11DepthStencilState> depthReadOnlyState; // transparent pass: test but no write
    ComPtr<ID3D11DepthStencilState> shadowDepthState;    // shadow maps keep the standard depth: LESS, cleared to 1
    ComPtr<ID3D11BlendState>        alphaBlendState;    // SRC_ALPHA / INV_SRC_ALPHA
    ComPtr<ID3D11RasterizerState>   rasterState;
    ComPtr<ID3D11ShaderResourceView> dummyTexture; // 1x1 white, for untextured meshes
    // 1x1x1 white Texture2DArray SRV: what a sampler2DArray heTexP slot (Texture Array
    // Sample, Thema 158) gets when its texture is missing -- a Texture2D SRV there
    // would be a dimension mismatch the runtime reads as zero.
    ComPtr<ID3D11ShaderResourceView> dummyArrayTexture;

    // ── A4: node-graph material shaders ──────────────────────────────────────
    // Graph materials (Material-Node editor) render through per-material VS/PS the engine
    // builds at draw time from MaterialShaderLibrary HLSL (SPIRV-Cross). Unlike D3D12/Vulkan
    // there is NO PSO / pipeline object: blend + depth + render-target format are separate
    // D3D11 states set at draw time, so a graph material's VS/PS/InputLayout are identical
    // for opaque/transparent/HDR — the draw path simply inherits the pass's blend + depth.
    // Compiled in regardless of HE_HAVE_SHADERC: without the cross-compiler the shaders
    // come from the pak's precompiled variants (MaterialShaderVariant), and a material
    // that has neither falls back to the built-in path. Canonical SPIRV-Cross HLSL register mapping
    // (shader_model=50, binding→register, verified for D3D12):
    //   b0 HeLighting(PS) | b1 U(VS) | b3 HeParams(PS) | b8/b9 HeLighting/HeParams(WPO VS)
    //   t2 heTex0, t4..t7 heTexP0..3 (+ SamplerState s2, s4..s7, linear-wrap).
    //   t14 heLandscapeWeights + SamplerState s0 (linear-CLAMP), per draw, see
    //   D3D11MaterialBindings.h — s0 is ALSO the built-in pass's albedo sampler
    //   and goes back to it after every material draw.
    //   t15/s15 heSkyEnv (the cube below) + t16 heAO, per draw — t16 is the
    //   built-in pass's forward SSR result and goes back to it (Thema 126).
    //   t24..t26 ByteAddressBuffers (fragmentClustered's cluster lists): the
    //   raw twins above, bound once per fill in uploadClusters (Thema 117).
    HE::MaterialShaderLibrary m_matShaderLib; // unguarded member (like Vulkan/D3D12)
    struct MatShaders {
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader>  ps;
        ComPtr<ID3D11InputLayout>  il;
        // Displacement pin (Thema 207): both set → the draw binds them and draws
        // 3-control-point patches; null → the plain VS/PS pair (the fallback).
        ComPtr<ID3D11HullShader>   hs;
        ComPtr<ID3D11DomainShader> ds;
    };
    // GL's scheme (OpenGLRenderer::foldDisplacement): with tessellation (feature level
    // 11_0, HE_TESSELLATION not 0) the material's displacement body is folded into the
    // shader hash right after resolveShaders and filed under the folded hash, where
    // GetOrBuildMaterialShaders picks it up. Without it the key stays the unconnected
    // pin's — same shaders, same draw.
    bool m_tessSupported = false;
    std::unordered_map<uint64_t, std::string> m_tessDispByKey;
    void foldDisplacement(const ContentManager& cm, const HE::UUID& materialId, uint64_t& hash)
    {
        if (!m_tessSupported) return;
        const MaterialAsset* ma = cm.getMaterial(materialId);
        if (!ma || ma->customShaderDispGlsl.empty()) return;
        hash ^= std::hash<std::string>{}(ma->customShaderDispGlsl) * 0xC2B2AE3D27D4EB4FULL;
        m_tessDispByKey.try_emplace(hash, ma->customShaderDispGlsl);
    }
    std::unordered_map<uint64_t, MatShaders> m_materialShaders; // key = shader hash (opaque + blended share one entry)
    // The shader key of a graph material, remembered per material (Thema 333): resolveShaders copies the material's whole
    // fragment source and hashes it, per draw. For the Auto Landscape graph that is the bulk of a chunk's draw cost
    // (0.087 ms of 0.22 ms for four chunks in an RVT page view), to learn a number that only changes when the source does.
    // The source CAN change under a stable address and size (the Material Editor assigns the new text into the same string
    // and does not call InvalidateMaterial), so an entry is trusted only
    //  * within the DrawScene call that made it (`serial`): a material is hashed once per frame instead of once per draw, or
    //  * for the page pass (`longLived`), whose view materials belong to the baker and are never edited in place.
    // On top of that the strings must still sit where and as long as they did, and InvalidateMaterial drops the entry.
    struct MatKeyEntry { uint64_t hash = 0; const char* f = nullptr; size_t fn = 0; const char* v = nullptr; size_t vn = 0;
                         const char* d = nullptr; size_t dn = 0; uint64_t serial = 0; bool longLived = false;
                         bool usesRvt = false; };   // the fragment reads the RVT table/pool (heRvtTable): t40..t43 are bound for it
    uint64_t drawSceneSerial = 0;
    bool     rvtPagePass = false;
    std::unordered_map<HE::UUID, MatKeyEntry> matKeyCache;
    static bool matKeyMatches(const MatKeyEntry& e, const MaterialAsset& m)
    {
        return e.f == m.customShaderFragGlsl.data() && e.fn == m.customShaderFragGlsl.size()
            && e.v == m.customShaderVertGlsl.data() && e.vn == m.customShaderVertGlsl.size()
            && e.d == m.customShaderDispGlsl.data() && e.dn == m.customShaderDispGlsl.size();
    }
    // The model matrix per instance (64 B, vertex buffer 1, TEXCOORD4..7) for a graph
    // material's instanced twin (Thema 182, 2f). Its own buffer: instanceSB is a
    // structured buffer, which D3D11 does not let double as a vertex buffer. Dynamic,
    // k_maxInstances deep, refilled per batch with MAP_WRITE_DISCARD; made on first use.
    ComPtr<ID3D11Buffer>       m_matInstVB;
    bool                       m_matInstVBFailed = false;
    ID3D11Buffer* ensureMatInstVB()
    {
        if (m_matInstVB || m_matInstVBFailed) return m_matInstVB.Get();
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth      = k_maxInstances * static_cast<UINT>(sizeof(glm::mat4));
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateBuffer(&bd, nullptr, &m_matInstVB)))
        {
            m_matInstVBFailed = true;
            HE_LOG_WARN(RHI, "%s", "D3D11Renderer: no instance buffer for graph materials, their batches draw per instance");
        }
        return m_matInstVB.Get();
    }
    ComPtr<ID3D11Buffer>       m_matLightCB;  // HeLighting (full Lighting struct) — b0 PS / b8 WPO VS, filled once/frame
    ComPtr<ID3D11Buffer>       m_matObjCB;    // U (176 B)         — b1 VS,          filled per draw
    ComPtr<ID3D11Buffer>       m_matParamCB;  // HeParams (256 B)  — b3 PS / b9 WPO VS, filled per draw
    ComPtr<ID3D11SamplerState> m_matSampler;  // linear-wrap, bound at s2 + s4..s7
    ComPtr<ID3D11SamplerState> m_matWeightSampler; // linear-clamp, bound at s0 for the draw (heLandscapeWeights)
    // Image-based-ambient sky cube for graph materials (heSkyEnv, t15/s15 per
    // draw, D3D11MaterialBindings.h): the SAME HE::BuildSkyEnvFaceRow bake GL,
    // Metal and Vulkan sample, re-baked on the CPU when the sun moves
    // (updateSkyEnvCube). RGBA16F like Vulkan's. m_skyEnvValid gates
    // heLight.fog.z — the cube's colour also feeds heApplyFog.
    static constexpr int k_skyEnvFace = 128; // GL/Metal/Vulkan face size
    ComPtr<ID3D11Texture2D>          m_skyEnvTex;
    ComPtr<ID3D11ShaderResourceView> m_skyEnvSRV;
    bool      m_skyEnvValid  = false; // the cube holds a bake (fog.z may be raised)
    glm::vec3 m_skyEnvSunDir = glm::vec3(0.0f);
    bool m_matReady      = false; // true once createMaterialResources() succeeded
    bool m_matHlslLogged = false; // one-time dump of generated HLSL for HW verify
    // createMaterialResources() + GetOrBuildMaterialShaders() are defined inline below.

    // A material on a UI quad (renderUIPass, D3D_Shared/UIMaterialD3D.h): the fragment paired with uiVertex.
    // Keyed by fragment hash; a null vs is a cached failure and the quad draws plain.
    struct UIMatShaders { ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps; bool backdrop = false; };
    std::unordered_map<uint64_t, UIMatShaders> m_uiMaterialShaders;
    std::string m_uiMatFrag; // resolveFragment copies the whole shader text: reused, so a frame allocates none
    // What one UI pass needs of each material it meets, taken once however many quads wear it (cleared per pass).
    struct UIMatEntry
    {
        HE::UUID                  id;
        const UIMatShaders*       sh = nullptr;
        ID3D11ShaderResourceView* texP[HE::kMatMaxGraphTextures] = {};
        float                     params[HE::kMatParamFloats] = {};
    };
    std::vector<UIMatEntry> m_uiMatPass;
    ComPtr<ID3D11Buffer>    m_matUICB; // HeUI — b8 PS, filled per UI quad
    // heBackdrop (t9): what the UI pass has drawn so far, with a mip chain — the blur radius picks a level.
    ComPtr<ID3D11Texture2D>          m_uiBackdrop;
    ComPtr<ID3D11ShaderResourceView> m_uiBackdropSRV;
    int                              m_uiBackdropW = 0, m_uiBackdropH = 0;

    // ── Screen-space decals (forward) ───────────────────────────────────────
    // docs/decals-cross-backend-plan.md §6b. D3D11 has no G-buffer, so a decal is
    // not composited into a base-colour attachment like on Metal/GL — it samples
    // the scene depth, rebuilds the world position, clips it against the projector
    // box and blends the SELF-SHADED result into the already-lit colour target.
    // Registers are pinned by the shader library into D3D11's bindable range:
    //   b13 HeDecal | t14/s14 heDecalTex | t15/s15 heGBDepth
    // (raw binding 23/19/22 would land past the 14 CB / 16 sampler slot limits).
    ComPtr<ID3D11VertexShader>       decalVS;
    ComPtr<ID3D11PixelShader>        decalPS;
    // The deferred frame's variant (Thema 150 S5): decalFragmentSampled, the
    // unshaded colour blended into GB0 before the resolve lights it — GL's
    // deferred decal. Same registers as decalPS. Null → the deferred frame
    // keeps the forward decal over the resolve (logged once).
    ComPtr<ID3D11PixelShader>        decalGBufPS;
    ComPtr<ID3D11Buffer>             decalCB;         // DecalUniforms, WRITE_DISCARD per decal
    ComPtr<ID3D11SamplerState>       decalTexSampler; // s14: linear wrap
    ComPtr<ID3D11SamplerState>       decalDepthSampler; // s15: POINT clamp — uv is texel-exact,
                                                        // and linear filtering of a depth format
                                                        // is optional hardware support
    ComPtr<ID3D11RasterizerState>    decalRast;       // cull FRONT: the camera may sit in the box
    ComPtr<ID3D11DepthStencilState>  decalNoDepth;    // no test, no write — the box decides
    ComPtr<ID3D11BlendState>         decalBlend;      // SrcAlpha/InvSrcAlpha, write mask RGB
    std::unordered_map<HE::UUID, ComPtr<ID3D11ShaderResourceView>> decalTexCache;
    bool decalReady  = false; // resources built
    bool decalFailed = false; // build failed once — never retried per frame

    // Node-graph project textures (MaterialAsset::graphTextureIds/Paths → heTexP0..3, the
    // Texture Sample nodes), keyed exactly like GL's ResolveGraphTexture: "hi:lo" for a
    // packed UUID, the path for a loose editor asset. Null is cached too (unloadable →
    // white default, no per-frame retry). InvalidateTexture drops the UUID key so an
    // edited texture re-uploads; a path-keyed loose asset is not hot-reloaded (same as GL).
    std::unordered_map<std::string, ComPtr<ID3D11ShaderResourceView>> graphTexCache;
    uint64_t graphTexMissEpoch = 0; // contentEpoch its null misses were taken at (HE::forgetGraphTextureMisses)
    // UI quad images (Image widget, textured Panel/Border/Button): same keys, but
    // uploaded UNORM even for an sRGB-flagged asset (see resolveUITexture).
    std::unordered_map<std::string, ComPtr<ID3D11ShaderResourceView>> uiTexCache;
    std::vector<HE::UUID> pendingTexInval;
    static std::string graphTexKey(const HE::UUID& id, const std::string& path)
    {
        return id != HE::UUID{} ? (std::to_string(id.hi) + ":" + std::to_string(id.lo)) : path;
    }

    // ── Cascaded shadow maps ────────────────────────────────────────────────
    // One R32 depth ARRAY, kCsmCascades slices (one per cascade), a DSV per
    // slice for the depth pass and one array SRV the scene shader picks a slice
    // from. Mirrors GL's GL_TEXTURE_2D_ARRAY / Metal's texture2d_array. The
    // cascade count MUST match the scene shader's uCascadeVP[3] and stay ≤
    // ShadowData::kMaxCascades; the extractor fits the project's count (1..3).
    static constexpr int kCsmCascades = 3;
    ComPtr<ID3D11VertexShader>       depthVS;    // depth-only pass
    ComPtr<ID3D11VertexShader>       depthVSInstanced; // same, one draw per same-mesh run (reads t3)
    ComPtr<ID3D11Texture2D>          shadowTex;
    ComPtr<ID3D11DepthStencilView>   shadowDSV[kCsmCascades];
    ComPtr<ID3D11ShaderResourceView> shadowSRV;
    ComPtr<ID3D11SamplerState>       shadowSampler;     // point clamp, s3 (PCF taps)
    ComPtr<ID3D11RasterizerState>    shadowRasterState; // depth bias for the caster pass
    int shadowSize = HE::kShadowMapResolution;
    // Project ShadowSettings (IRenderer::SetShadowSettings): distance /
    // cascade count / split lambda go to the extractor, the bias pair to the
    // scene shader, a resolution change re-creates the array at the top of
    // the next frame (shadowSizeDirty) — never from the setter, which may
    // land between passes.
    IRenderer::ShadowSettings shadowSettings;
    bool shadowSizeDirty = false;
    bool debugShadowCascades = false;
    // Per-cascade caster cull/sort scratch (NOT m_visible/m_sortedIndices —
    // those hold the camera cull the geometry pass consumes).
    std::vector<ShadowViewCpu>   shadowViews;

    // Kept sun cascades (gpu-driven step 15, HE_SHADOW_CACHE=0: every cascade drawn every frame; the other backends' scheme,
    // docs/gpu-driven-step15-shadow-cache-2026-12-13.md). D3D11 cannot copy or clear PART of a depth map
    // (CopySubresourceRegion takes a depth-stencil subresource only whole, ClearDepthStencilView has no rects), so a
    // rect is drawn: shadowBlit, a triangle over the rect that writes the source's depth, or the far value.
    // shadowStaticTex holds the static casters alone; the final map is that copied in, then the moving casters over it.
    // shadowScratchTex: the one layer a kept map moves through (a resource cannot be read and written at once).
    ComPtr<ID3D11Texture2D>          shadowStaticTex, shadowScratchTex;
    ComPtr<ID3D11DepthStencilView>   shadowStaticDSV[kCsmCascades], shadowScratchDSV;
    ComPtr<ID3D11ShaderResourceView> shadowStaticSRV, shadowScratchSRV;
    ComPtr<ID3D11VertexShader>       shadowBlitVS;
    ComPtr<ID3D11PixelShader>        shadowBlitPS;
    ComPtr<ID3D11Buffer>             shadowBlitCB;
    ComPtr<ID3D11DepthStencilState>  shadowBlitDSS;   // ALWAYS + write
    HE::ShadowPageCache            shadowCache;
    uint64_t                       shadowCacheEpoch = 0;   // bumped by what changes a caster's look under the cache (mesh, material, texture)
    uint64_t                       shadowCacheTiles = 0;   // the tile landscape's uploads: a changed tile redraws the ground
    glm::vec3                      shadowCacheCam{};
    // One depth view of the shadow pass: a whole layer, or in a kept cascade's pass 1 (static casters) / 2 (copy, moving
    // casters) the layer or one rect of it (`keep`: the rest of the layer stays). pass 0: not kept.
    struct ShadowViewKind { int layer; int pass; HE::ShadowPageCache::Rect r; bool keep; };
    std::vector<ShadowViewKind>    shadowKinds;

    // ── Local (point/spot) shadow atlas ─────────────────────────────────────
    // Same depth-array pattern as the cascades, independent of the directional
    // light: ShadowData::kMaxLocalShadowLayers layers (spot = 1, point = 6
    // cube faces), a DSV per layer, one array SRV on t17. Fixed 1024² per
    // view like Metal/GL — not part of the project ShadowSettings.
    static constexpr int kLocalShadowLayers = ShadowData::kMaxLocalShadowLayers;
    static constexpr int kLocalShadowSize   = 1024;
    ComPtr<ID3D11Texture2D>          localShadowTex;
    ComPtr<ID3D11DepthStencilView>   localShadowDSV[kLocalShadowLayers];
    ComPtr<ID3D11ShaderResourceView> localShadowSRV;

    bool createLocalShadowArray()
    {
        localShadowSRV.Reset();
        for (auto& dsv : localShadowDSV) dsv.Reset();
        localShadowTex.Reset();
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = sd.Height = static_cast<UINT>(kLocalShadowSize);
        sd.MipLevels = 1; sd.ArraySize = kLocalShadowLayers;
        sd.Format = DXGI_FORMAT_R32_TYPELESS;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_DEFAULT;
        sd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&sd, nullptr, &localShadowTex)))
        {
            HE_LOG_ERROR(RHI, "D3D11Renderer: local shadow atlas %dx%dx%d creation failed",
                         kLocalShadowSize, kLocalShadowSize, kLocalShadowLayers);
            return false;
        }
        for (int v = 0; v < kLocalShadowLayers; ++v)
        {
            D3D11_DEPTH_STENCIL_VIEW_DESC dvd{};
            dvd.Format                         = DXGI_FORMAT_D32_FLOAT;
            dvd.ViewDimension                  = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            dvd.Texture2DArray.FirstArraySlice = static_cast<UINT>(v);
            dvd.Texture2DArray.ArraySize       = 1;
            device->CreateDepthStencilView(localShadowTex.Get(), &dvd, &localShadowDSV[v]);
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
        svd.Format                         = DXGI_FORMAT_R32_FLOAT;
        svd.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        svd.Texture2DArray.MipLevels       = 1;
        svd.Texture2DArray.FirstArraySlice = 0;
        svd.Texture2DArray.ArraySize       = kLocalShadowLayers;
        device->CreateShaderResourceView(localShadowTex.Get(), &svd, &localShadowSRV);
        return localShadowSRV != nullptr;
    }

    // (Re)creates the cascade depth array at `shadowSize` (initial build and
    // the resolution swap). R32_TYPELESS so the same texture is both a depth
    // target (D32_FLOAT DSV per slice) and an SRV (R32_FLOAT array view).
    // Returns false when the device refused it; the old views are dropped
    // first, so a failure leaves the shadows off (`shadows` gates on the SRV).
    bool createShadowArray()
    {
        shadowSRV.Reset();
        for (auto& dsv : shadowDSV) dsv.Reset();
        shadowTex.Reset();
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = sd.Height = static_cast<UINT>(shadowSize);
        sd.MipLevels = 1; sd.ArraySize = kCsmCascades;
        sd.Format = DXGI_FORMAT_R32_TYPELESS;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_DEFAULT;
        sd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&sd, nullptr, &shadowTex)))
        {
            HE_LOG_ERROR(RHI, "D3D11Renderer: cascade shadow array %dx%dx%d creation failed",
                         shadowSize, shadowSize, kCsmCascades);
            return false;
        }
        for (int c = 0; c < kCsmCascades; ++c)
        {
            D3D11_DEPTH_STENCIL_VIEW_DESC dvd{};
            dvd.Format                         = DXGI_FORMAT_D32_FLOAT;
            dvd.ViewDimension                  = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            dvd.Texture2DArray.FirstArraySlice = static_cast<UINT>(c);
            dvd.Texture2DArray.ArraySize       = 1;
            device->CreateDepthStencilView(shadowTex.Get(), &dvd, &shadowDSV[c]);
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
        svd.Format                         = DXGI_FORMAT_R32_FLOAT;
        svd.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        svd.Texture2DArray.MipLevels       = 1;
        svd.Texture2DArray.FirstArraySlice = 0;
        svd.Texture2DArray.ArraySize       = kCsmCascades;
        device->CreateShaderResourceView(shadowTex.Get(), &svd, &shadowSRV);
        // The kept cascades' second array (the static casters alone) and the scratch layer; a refusal only takes the
        // cache out (it gates on shadowStaticTex).
        shadowCache.reset();
        shadowStaticTex.Reset(); shadowStaticSRV.Reset();
        shadowScratchTex.Reset(); shadowScratchSRV.Reset(); shadowScratchDSV.Reset();
        for (auto& dsv : shadowStaticDSV) dsv.Reset();
        bool cacheReady = createShadowBlit() && SUCCEEDED(device->CreateTexture2D(&sd, nullptr, &shadowStaticTex))
                       && SUCCEEDED(device->CreateShaderResourceView(shadowStaticTex.Get(), &svd, &shadowStaticSRV));
        for (int c = 0; cacheReady && c < kCsmCascades; ++c)
        {
            D3D11_DEPTH_STENCIL_VIEW_DESC dvd{};
            dvd.Format                         = DXGI_FORMAT_D32_FLOAT;
            dvd.ViewDimension                  = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            dvd.Texture2DArray.FirstArraySlice = static_cast<UINT>(c);
            dvd.Texture2DArray.ArraySize       = 1;
            cacheReady = SUCCEEDED(device->CreateDepthStencilView(shadowStaticTex.Get(), &dvd, &shadowStaticDSV[c]));
        }
        sd.ArraySize = 1;
        svd.Texture2DArray.ArraySize = 1;
        D3D11_DEPTH_STENCIL_VIEW_DESC scratch{};
        scratch.Format                   = DXGI_FORMAT_D32_FLOAT;
        scratch.ViewDimension            = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        scratch.Texture2DArray.ArraySize = 1;
        cacheReady = cacheReady && SUCCEEDED(device->CreateTexture2D(&sd, nullptr, &shadowScratchTex))
                  && SUCCEEDED(device->CreateDepthStencilView(shadowScratchTex.Get(), &scratch, &shadowScratchDSV))
                  && SUCCEEDED(device->CreateShaderResourceView(shadowScratchTex.Get(), &svd, &shadowScratchSRV));
        if (!cacheReady) shadowStaticTex.Reset();
        return shadowSRV != nullptr;
    }

    // shadowBlit's pipeline, once: a fullscreen triangle at the far depth (what a clear writes) and a pixel shader that
    // writes another map's depth over it. The viewport is the rect.
    bool createShadowBlit()
    {
        if (shadowBlitPS) return true;
        static const char* kHLSL = R"(
float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    return float4(float((id << 1) & 2) * 2.0 - 1.0, 1.0 - float(id & 2) * 2.0, 1.0, 1.0);
}
Texture2DArray<float> src : register(t0);
cbuffer ShadowBlitCB : register(b0) { int2 offset; int slice; int pad; };
float PSMain(float4 pos : SV_Position) : SV_Depth { return src.Load(int4(int2(pos.xy) + offset, slice, 0)); }
)";
        ComPtr<ID3DBlob> vsBlob, psBlob, err;
        if (FAILED(timedD3DCompile(kHLSL, strlen(kHLSL), "shadowBlitVS", nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsBlob, &err))
            || FAILED(timedD3DCompile(kHLSL, strlen(kHLSL), "shadowBlitPS", nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psBlob, &err)))
        {
            HE_LOG_ERROR(RHI, "D3D11Renderer: shadow rect copy shader failed, shadow cache off: %s",
                         err ? static_cast<const char*>(err->GetBufferPointer()) : "");
            return false;
        }
        D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = TRUE; dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dsd.DepthFunc = D3D11_COMPARISON_ALWAYS;
        return SUCCEEDED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &shadowBlitVS))
            && SUCCEEDED(device->CreateBuffer(&cbd, nullptr, &shadowBlitCB))
            && SUCCEEDED(device->CreateDepthStencilState(&dsd, &shadowBlitDSS))
            && SUCCEEDED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &shadowBlitPS));
    }

    // Draws rect `r` of `dsv`: the depth of `src`'s layer `slice` at (x + dx, y + dy), or with no `src` the cleared (far)
    // value. Leaves its own shaders and states bound; the caller puts the depth pass's back.
    void shadowBlit(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, ID3D11ShaderResourceView* src, int slice,
                    const HE::ShadowPageCache::Rect& r, int dx, int dy)
    {
        const D3D11_VIEWPORT vp{ float(r.x0), float(r.y0), float(r.x1 - r.x0), float(r.y1 - r.y0), 0.0f, 1.0f };
        ID3D11RenderTargetView* noRTV = nullptr;
        ctx->OMSetRenderTargets(1, &noRTV, dsv);
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rasterState.Get());   // no bias, no culling
        ctx->OMSetDepthStencilState(shadowBlitDSS.Get(), 0);
        ctx->VSSetShader(shadowBlitVS.Get(), nullptr, 0);
        ctx->PSSetShader(src ? shadowBlitPS.Get() : nullptr, nullptr, 0);
        if (src)
        {
            const int cb[4] = { dx, dy, slice, 0 };
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(shadowBlitCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
            {
                std::memcpy(m.pData, cb, sizeof(cb));
                ctx->Unmap(shadowBlitCB.Get(), 0);
            }
            ctx->PSSetConstantBuffers(0, 1, shadowBlitCB.GetAddressOf());
            ctx->PSSetShaderResources(0, 1, &src);
        }
        ctx->Draw(3, 0);
        if (src) { ID3D11ShaderResourceView* none = nullptr; ctx->PSSetShaderResources(0, 1, &none); }
    }

    // ── Viewport offscreen render target ────────────────────────────────────
    ComPtr<ID3D11Texture2D>          viewportTex;
    // Runtime Virtual Texture page pool (Thema 333): three RGBA8 arrays, one per view of the landscape material
    // (BaseColor sRGB, normal, AO + roughness). Typeless, so a UNORM viewport picture copies in and the sampling
    // view decides sRGB or not.
    ComPtr<ID3D11Texture2D>          rvtPool[3];
    ComPtr<ID3D11ShaderResourceView> rvtPoolSRV[3];
    uint32_t                         rvtSlots = 0;       // the pool the manager hands slots out of (the ceiling)
    uint32_t                         rvtAlloc = 0;       // slices the arrays hold now: they start small and grow with the pages in use
    uint32_t                         rvtPagePx = 0;
    // The one target every page is drawn into (made with the pool, page-sized, kept): colour typeless with a linear and
    // an sRGB view (layer 0 is sRGB, so the hardware encodes), and its depth.
    ComPtr<ID3D11Texture2D>          rvtPageTex;
    ComPtr<ID3D11RenderTargetView>   rvtPageRTV[2];     // [0] UNORM, [1] UNORM_SRGB
    ComPtr<ID3D11ShaderResourceView> rvtPageSRV;        // UNORM view of rvtPageTex, read by the RG8 pack pass only
    ComPtr<ID3D11Texture2D>          rvtPageDepth;
    // HE_RVT_PACK (Thema 333 step 10, counterpart of Metal 6k): the normal and surface layers hold x/z resp. AO/roughness
    // in two channels (R8G8_UNORM) instead of four — a page can't get there with CopySubresourceRegion (the format
    // changes), so a tiny fullscreen pass reads rvtPageSRV and writes the two kept channels into the pool slice.
    bool                             rvtPack = false;
    bool                             rvtPackTried = false;  // the pack pipeline failed to build once: do not retry every page
    ComPtr<ID3D11VertexShader>       rvtPackVS;
    ComPtr<ID3D11PixelShader>        rvtPackPS;
    ComPtr<ID3D11Buffer>             rvtPackCB;             // { uint mode; } 1 = normal (R,B), 2 = surface (R,G)
    ComPtr<ID3D11RasterizerState>    rvtPackRS;             // cull none (triangle winding not asserted either way)
    // The page tables the landscape shader reads, one per volume, keyed by the consumer material that reads it: R32_UINT,
    // mip m = (side >> m)^2 entries (SetRvtPageTable). `src` is the manager's own form (what ReadbackRvtPageTable hands
    // back to the witness); `tex`/`srv` are rewritten per slot (uploadRvtTable, Thema 333 step 9) to say hot slice or
    // cold bit + slot, which is what the shader actually reads.
    struct RvtTable
    {
        ComPtr<ID3D11Texture2D>          tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        uint32_t                         side = 0, mips = 0;
        std::vector<std::vector<uint32_t>> src;
        uint64_t                            stateVer = 0;
        std::vector<uint32_t>               mapped;   // uploadRvtTable's rewrite of the largest mip, kept: a 100 km table's is 16 MB
    };
    std::unordered_map<HE::UUID, RvtTable> rvtTables;
    // ── Cold pages (Thema 333 step 9, counterpart of Metal 6j): a page not repainted for HE_RVT_COLD_AFTER real frames is
    // read back from its hot slice, BC7-encoded on a worker thread and kept in a second, slot-indexed array set; its hot
    // slice goes back to the free list. The manager's slot is no longer the same as a hot array index.
    ComPtr<ID3D11Texture2D>          rvtCold[3];       // BC7_UNORM_SRGB (albedo) / BC7_UNORM (normal, surface), slice = slot
    ComPtr<ID3D11ShaderResourceView> rvtColdSRV[3];
    uint32_t                         rvtColdAlloc = 0;
    std::vector<int32_t>             rvtSlotHot;       // per manager slot: its hot slice, or -1
    std::vector<uint8_t>             rvtSlotCold;      // per manager slot: resident in the cold arrays
    std::vector<uint8_t>             rvtSlotBusy;      // a readback or encode of this slot is in flight
    std::vector<uint32_t>            rvtSlotVer;       // bumped on every (re)paint; an encode of an older version is dropped
    std::vector<uint64_t>            rvtSlotPainted;   // rvtRealFrames at the slot's last paint
    std::vector<uint32_t>            rvtHotFree;       // hot slices not in use
    uint64_t                         rvtStateVer   = 1; // bumped when a slot's temperature or hot slice changes
    uint64_t                         rvtRealFrames = 0;
    bool                             rvtColdOn     = false; // HE_RVT_COLD on and bc7enc built into this binary
    RvtColdWork* rvtWork = nullptr;                         // the encode jobs and the readbacks in flight (defined below)
    ComPtr<ID3D11DepthStencilView>   rvtPageDSV;
    ComPtr<ID3D11ShaderResourceView> rvtPageDepthSRV;
    ComPtr<ID3D11RenderTargetView>   viewportRTV;
    ComPtr<ID3D11ShaderResourceView> viewportSRV;
    ComPtr<ID3D11Texture2D>          viewportDepth;
    ComPtr<ID3D11DepthStencilView>   viewportDSV;
    ComPtr<ID3D11ShaderResourceView> viewportDepthSRV; // C1, as depthSRV above
    // SRVs replaced by a viewport resize. The editor asks SetViewportSize and
    // then GetViewportTexture in the same ImGui frame, so this frame's draw list
    // still holds the OLD raw SRV pointer when Render() rebuilds the target;
    // releasing it there let ImGui_ImplDX11_RenderDrawData bind a freed view
    // (random crash in the NVIDIA driver thread on resize). Kept until the next
    // Render(), whose draw list was built against the new one — GL's
    // m_retiredTextures, minus the frame count: D3D11 keeps bound views alive.
    std::vector<ComPtr<ID3D11ShaderResourceView>> retiredViewportSRVs;
    uint32_t viewportW    = 0;
    uint32_t viewportH    = 0;
    uint32_t viewportReqW = 0;
    uint32_t viewportReqH = 0;
    // SetSwapchainPostProcessing: the game asks for the post chain on the
    // swapchain path. gameViewport = the viewport pair above is the game's
    // (back-buffer sized), not an editor request — dropped when the game stops
    // asking, or the leftover pair would send Render() down the editor branch.
    bool     swapchainPostFx = false;
    bool     gameViewport    = false;

    // ── HDR scene color (RGBA16F) — geometry renders here ───────────────────
    ComPtr<ID3D11Texture2D>          hdrTex;
    ComPtr<ID3D11RenderTargetView>   hdrRTV;
    ComPtr<ID3D11ShaderResourceView> hdrSRV;

    // ── Bloom ping-pong (RGBA16F, half-res) ──────────────────────────────────
    ComPtr<ID3D11Texture2D>          bloomTex[2];
    ComPtr<ID3D11RenderTargetView>   bloomRTV[2];
    ComPtr<ID3D11ShaderResourceView> bloomSRV[2];

    // ── LDR intermediate (RGBA8) — tonemap output / FXAA input ──────────────
    ComPtr<ID3D11Texture2D>          ldrTex;
    ComPtr<ID3D11RenderTargetView>   ldrRTV;
    ComPtr<ID3D11ShaderResourceView> ldrSRV;

    // ── PostFX shaders & state ────────────────────────────────────────────────
    ComPtr<ID3D11VertexShader>      fsVS;
    ComPtr<ID3D11PixelShader>       tonemapPS;
    ComPtr<ID3D11PixelShader>       fxaaPS;
    ComPtr<ID3D11PixelShader>       smaaPS;     // AA = SMAA
    ComPtr<ID3D11PixelShader>       aaBlitPS;   // AA = Off passthrough
    ComPtr<ID3D11PixelShader>       bloomBrightPS;
    ComPtr<ID3D11PixelShader>       bloomBlurPS;
    ComPtr<ID3D11SamplerState>      linearSampler;
    ComPtr<ID3D11DepthStencilState> noDepthDSS;
    ComPtr<ID3D11RasterizerState>   fsRastState;
    ComPtr<ID3D11Buffer>            postFxCB;
    bool postFxReady     = false;
    float exposure       = 1.0f;

    // ── Render scale through AMD FSR 1 (Fsr1Hlsl.h; D3D11 has no temporal upscaler, DLSS here is DLAA) ──────────
    // Below a scale of 1 the scene, its depth AND the whole post chain run at sceneW x sceneH (createViewportRT); the AA
    // pass writes fsr1In, EASU scales it into fsr1Mid at the viewport size, RCAS sharpens that into viewportTex, the UI
    // follows at the viewport size. sceneW/H = viewportW/H otherwise (and in a still, and while DLSS runs): no extra pass.
    // texBias: the frame's texture mip bias, log2(render / display) while FSR 1 upscales (uGIParams.w / HE_TEX_BIAS).
    float    renderScale = 1.0f;   // AntiAliasingSettings::renderScale, as asked
    uint32_t sceneW = 0, sceneH = 0;
    bool     stillFrame = false;   // RenderSceneImage: a picture at exactly the asked size
    float    texBias = 0.0f;
    ComPtr<ID3D11PixelShader>        fsr1EasuPS, fsr1RcasPS;
    ComPtr<ID3D11Buffer>             fsr1CB;   // 4 x uint4 (HE::Fsr1)
    ComPtr<ID3D11Texture2D>          fsr1InTex, fsr1MidTex;
    ComPtr<ID3D11RenderTargetView>   fsr1InRTV, fsr1MidRTV;
    ComPtr<ID3D11ShaderResourceView> fsr1InSRV, fsr1MidSRV;
    uint32_t fsr1Logged[4] = {};   // the sizes last logged (one line per size change)
    bool fsr1Ready() const { return fsr1EasuPS && fsr1RcasPS && fsr1CB; }
    uint32_t sceneSizeFor(uint32_t v) const
    {
        const bool up = fsr1Ready() && postFxReady && !stillFrame && !dlssFrame() && renderScale < 1.0f;
        return up ? IRenderer::UpscaleRenderSize(v, renderScale) : v;
    }
    bool sceneScaled() const { return sceneW != viewportW || sceneH != viewportH; }

    // ── Underwater fog (Thema 185 Schritt 2) — alpha-blended onto hdrRTV,
    // no ping-pong target (see HlslSources.h's kUnderwaterFogHLSL comment).
    ComPtr<ID3D11PixelShader>       underwaterFogPS;
    ComPtr<ID3D11Buffer>            underwaterFogCB;
    ComPtr<ID3D11BlendState>        underwaterFogBlendState;
    bool underwaterFogReady = false;

    // ── Camera motion blur (IRenderer::MotionBlurSettings; kMbVelocityHLSL / kMbBlurHLSL) ──
    // Velocity (RG16F, px) from the depth and the two cameras, then the smear into mbTex, copied back over hdrTex so the
    // bloom and the tonemap read the blurred image. mbPrevViewProj moves with every REAL frame (Render()), on or off, so
    // switching it on never measures against an old camera; a still (RenderSceneImage, an RVT page) neither runs it nor
    // moves it (mbRealFrame).
    ComPtr<ID3D11PixelShader>        mbVelocityPS, mbBlurPS;
    ComPtr<ID3D11Buffer>             mbCB;
    ComPtr<ID3D11Texture2D>          mbVelTex, mbTex;
    ComPtr<ID3D11RenderTargetView>   mbVelRTV, mbRTV;
    ComPtr<ID3D11ShaderResourceView> mbVelSRV;
    uint32_t  mbW = 0, mbH = 0;
    bool      mbReady = false, mbEnabled = false, mbHasPrev = false, mbRealFrame = false;
    float     mbIntensity = 0.5f, mbMaxBlur = 24.0f;
    glm::mat4 mbPrevViewProj{ 1.0f };

    // ── Volumetric fog (Thema 225 step 8, docs/volumetric-fog-d3d-acceptance-2026-11-06.md) ──
    // Inject/Integrate (compute, giShadowCS's pattern) + Apply (fullscreen fragment, the
    // underwater pass' DSV-unbind/EncodeDecals trick) + a dedicated small HeLighting fill
    // (fogLightCB) — the scene's own fill zeroes the CSM on GI frames, fog wants it always.
    ComPtr<ID3D11ComputeShader>      fogInjectCS;
    ComPtr<ID3D11ComputeShader>      fogIntegrateCS;
    ComPtr<ID3D11PixelShader>        fogApplyPS;
    ComPtr<ID3D11BlendState>         fogApplyBlendState; // ONE, SRC_ALPHA (plan §6: Lv + Tv*Lf over dst)
    ComPtr<ID3D11Buffer>             fogVolCB;    // HeFogVol, FogVolumeConstants (288 B) → b1 Inject / b0 Integrate+Apply
    ComPtr<ID3D11Buffer>             fogLightCB;  // HeLighting, Inject only → b0
    ComPtr<ID3D11SamplerState>       fogLinearClamp; // sky env / history (Inject) + integrated volume (Apply)
    ComPtr<ID3D11Texture3D>          fogInjectTex[2];   // ping-pong: [cur] = Inject output, [1-cur] = history
    ComPtr<ID3D11ShaderResourceView> fogInjectSRV[2];
    ComPtr<ID3D11UnorderedAccessView> fogInjectUAV[2];
    ComPtr<ID3D11Texture3D>          fogIntegratedTex;
    ComPtr<ID3D11ShaderResourceView> fogIntegratedSRV;
    ComPtr<ID3D11UnorderedAccessView> fogIntegratedUAV;
    ComPtr<ID3D11Texture3D>          fogDummyTex3D;   // 1x1x1 black: material t34 fallback when the volume is off
    ComPtr<ID3D11ShaderResourceView> fogDummySRV3D;
    bool      fogPipelinesTried = false;
    bool      fogPipelinesOk    = false;
    glm::ivec3 fogGridAlloc     = glm::ivec3(0);
    int       fogHist           = 0;     // which of fogInjectTex[] holds this frame's Inject output
    bool      fogHistValid      = false;
    double    fogLastTime       = 0.0;
    uint32_t  fogFrameIndex     = 0;
    glm::vec3 fogNoiseOffset    = glm::vec3(0.0f);
    float     fogNoiseTime      = 0.0f;
    glm::mat4 fogPrevViewProj   { 1.0f };
    glm::vec3 fogPrevCam        { 0.0f };
    float     fogPrevFocal      = 0.0f;
    bool      m_fogFrameActive  = false; // this frame's Apply/material reads are valid
    HE::FogVolumeData m_fogFrame{};
    glm::mat4 m_fogViewProj     { 1.0f }; // unjittered world->clip, y-flip pre-baked (lit.fogViewProj)
    // ── Underwater caustics (Thema 185 Schritt 3) — a second fullscreen pass on the same
    // target with the fog's blend state (rgb = light the lines gain, alpha = share the cells
    // between them lose, Thema 205), drawn first.
    ComPtr<ID3D11PixelShader>       underwaterCausticsPS;
    ComPtr<ID3D11Buffer>            underwaterCausticsCB;
    bool underwaterCausticsReady = false;

    // ── Sky pipeline ──────────────────────────────────────────────────────
    ComPtr<ID3D11VertexShader>       skyVS;
    ComPtr<ID3D11PixelShader>        skyPS;
    ComPtr<ID3D11Buffer>             skyCB;
    ComPtr<ID3D11Texture2D>          moonTex2D;
    ComPtr<ID3D11ShaderResourceView> moonSRV;
    ComPtr<ID3D11Texture3D>          noiseTex3D;
    ComPtr<ID3D11ShaderResourceView> noiseSRV;
    ComPtr<ID3D11SamplerState>       skyNoiseSampler;
    bool skyReady = false;
    // True when skyPS is the GL sky cross-compiled through he::shaderc (skyCB is
    // then a whole HE::SkyFrameParams); false on the kSkyPSHLSL fallback (SkyCB).
    bool skyFullModel = false;
    // Clouds over the opaque geometry (cloudMode 1): the geo variant of the same GL sky
    // (BuildSkyFragmentGLSL450(true)) marches the slab up to each opaque pixel and outputs
    // (L, T); skyGeoBlend lays it over the lit scene (rgb = L + dst * T). Needs skyFullModel.
    ComPtr<ID3D11PixelShader>        skyGeoPS;
    ComPtr<ID3D11BlendState>         skyGeoBlend;
    // ── World-scale landscape (Thema 326, step 2 part B) ──────────────────
    // DrawScene asks the application's provider (IRenderer::SetLandscapeProvider) once per scene frame, executes the frame's uploads at
    // once and keeps the frame until the opaque pass draws it. Not in the G-buffer: no shadows, SSAO or GI.
    D3D11Landscape           landscape;
    bool                     landscapeFailed = false;   // init failed once: not tried again
    bool                     landscapeFrameLive = false; // landscapeFrame belongs to the scene frame in progress
    HE::UUID                 landscapeMaterialLoadTried;  // the ground's material was asked for by its path, once
    HE::LandscapeRenderFrame landscapeFrame;
    // ── Debug line pipeline ───────────────────────────────────────────────
    ComPtr<ID3D11VertexShader>  debugVS;
    ComPtr<ID3D11PixelShader>   debugPS;
    ComPtr<ID3D11Buffer>        debugVB;
    ComPtr<ID3D11Buffer>        debugCB;
    ComPtr<ID3D11InputLayout>   debugIL;
    bool debugReady = false;
    std::vector<DebugLine> m_debugLines;

    // ── World preview (RenderWorldPreview) ───────────────────────────────
    // One target set per slot, as on GL/Metal: the asset tabs share slot 0,
    // each secondary Scene viewport has its own, because several of them draw
    // in the same frame and ImGui samples every one of them later. HDR colour
    // (the sky and a sun at 2.2 run past 1.0) resolved through the scene's
    // tonemap into the RGBA8 texture ImGui shows. The vertex side is the
    // scene's own (vs / skinnedVS); only the two small pixel shaders and the
    // light cbuffer are the preview's.
    struct WorldPreviewTarget
    {
        ComPtr<ID3D11Texture2D>          hdrTex, ldrTex, depthTex;
        ComPtr<ID3D11RenderTargetView>   hdrRTV, ldrRTV;
        ComPtr<ID3D11ShaderResourceView> hdrSRV, ldrSRV;
        ComPtr<ID3D11DepthStencilView>   dsv;
        int w = 0, h = 0;
    };
    WorldPreviewTarget worldPreview[IRenderer::kWorldPreviewSlots];
    ComPtr<ID3D11PixelShader> previewMeshPS, previewSkinnedPS;
    ComPtr<ID3D11Buffer>      previewLightCB;
    bool previewReady  = false;
    bool previewFailed = false; // compile failed once — not retried per call

    // ── Motion trails (RenderWorld::ribbonBatches) ────────────────────────
    // A ribbon needs neither a shader nor a pass of its own: it arrives as CPU
    // geometry in the ordinary cooked layout (pos3 + norm3 + uv2), so it goes
    // into a dynamic buffer pair and is then handed to drawDC as a perfectly
    // normal blended DrawCall — same PBR path, same graph-material shaders, same
    // sort (docs/rope-trail-plan.md §6.2). One pool slot per band; MAP_WRITE_DISCARD
    // does the versioning, so re-uploading a slot mid-frame is safe.
    std::vector<ComPtr<ID3D11Buffer>> ribbonVB;
    std::vector<ComPtr<ID3D11Buffer>> ribbonIB;
    // Fill `out` with the pool slot's buffers after uploading the band into it.
    // False = the buffers could not be created; the caller skips the band.
    bool uploadRibbon(ID3D11DeviceContext* ctx, size_t index,
                      const std::vector<float>& verts,
                      const std::vector<uint32_t>& indices, GpuMesh& out)
    {
        if (!ctx || verts.empty() || indices.empty()) return false;
        if (ribbonVB.size() <= index) { ribbonVB.resize(index + 1); ribbonIB.resize(index + 1); }

        auto ensure = [&](UINT needed, UINT bindFlag, ComPtr<ID3D11Buffer>& buf) -> bool {
            D3D11_BUFFER_DESC existing{};
            if (buf) buf->GetDesc(&existing);
            if (buf && existing.ByteWidth >= needed) return true;
            buf.Reset();
            D3D11_BUFFER_DESC bd{};
            // Round up so a trail that grows a point per frame does not reallocate
            // every frame while it fills up.
            bd.ByteWidth      = (needed + 0xFFFu) & ~0xFFFu;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = bindFlag;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&bd, nullptr, &buf);
            return buf != nullptr;
        };
        const UINT vbytes = static_cast<UINT>(verts.size()   * sizeof(float));
        const UINT ibytes = static_cast<UINT>(indices.size() * sizeof(uint32_t));
        if (!ensure(vbytes, D3D11_BIND_VERTEX_BUFFER, ribbonVB[index])) return false;
        if (!ensure(ibytes, D3D11_BIND_INDEX_BUFFER,  ribbonIB[index])) return false;

        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(ribbonVB[index].Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
        std::memcpy(m.pData, verts.data(), vbytes);
        ctx->Unmap(ribbonVB[index].Get(), 0);
        if (FAILED(ctx->Map(ribbonIB[index].Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
        std::memcpy(m.pData, indices.data(), ibytes);
        ctx->Unmap(ribbonIB[index].Get(), 0);

        out = GpuMesh{};
        out.vbuf       = ribbonVB[index];
        out.ibuf       = ribbonIB[index];
        out.indexCount = static_cast<UINT>(indices.size());
        return true;
    }

    float m_wallTime = 0.0f;
    float bloomStrength  = 0.25f;
    float bloomThreshold = 1.0f;
    float bloomKnee      = 0.1f;
    bool  bloomEnabled   = true;
    // EditorCameraOverride::rawOutput for the frame RenderSceneImage draws: the tonemap writes the HDR colour
    // clamped (sRGB-encoded with rawSrgb) instead of exposure + ACES + gamma.
    bool  rawCapture     = false;
    bool  rawSrgb        = false;
    // Anti-aliasing method in force, already resolved against this backend's
    // capabilities (docs/anti-aliasing-plan.md). Off runs aaBlitPS instead of
    // fxaaPS — the pass itself always draws, it is what fills viewportRTV.
    HE::AAMethod aaMethod = HE::AAMethod::FXAA;
    // Post-resolve sharpen of the temporal mode (AntiAliasingSettings::sharpness).
    float aaSharpness = 0.35f;
    // NVIDIA DLSS (StreamlineDlss.h) at the viewport size (DLAA: D3D11 has no render scale): TAA's jitter, velocity and
    // the scene depth, dispatched on hdrTex after the fog and before motion blur (D3D12's place); dlssOut (RGBA16F +
    // UAV, hdrTex's format) is copied back over hdrTex. dlssHistory: the previous frame was a DLSS frame of this size.
    ComPtr<ID3D11Texture2D> dlssOut;
    uint32_t dlssFrameIndex = 0;
    bool     dlssHistory = false;
    bool dlssFrame() const { return aaMethod == HE::AAMethod::DLSS && HE::StreamlineDlss::instance().available(); }

    // ── Temporal AA (docs/anti-aliasing-plan.md A2/A3) ───────────────────────
    // GL's RenderVelocity/RenderTaa, one for one: a positions-only velocity pass
    // over the opaque objects (depth-tested LESS_EQUAL against the scene depth,
    // no write), a resolve on the tonemapped LDR image into a ping-pong RGBA8
    // history, and the sharpen in the AA-resolve slot. All three shaders are
    // optional: a compile failure leaves them null, GetCapabilities then reports
    // no temporal AA and ResolveAAMethod falls back to SMAA.
    ComPtr<ID3D11VertexShader>       taaVelocityVS;
    ComPtr<ID3D11PixelShader>        taaVelocityPS, taaResolvePS, taaSharpenPS;
    ComPtr<ID3D11Buffer>             taaVelocityCB;     // HE::TaaVelocityConstants
    ComPtr<ID3D11PixelShader>        taaStaticVelPS;    // kTaaStaticVelHLSL: the velocity of what stands still, from the depth
    ComPtr<ID3D11Buffer>             taaStaticVelCB;    // {now, prev}
    ComPtr<ID3D11DepthStencilState>  taaVelocityDSS;    // GREATER_EQUAL (reversed-Z), no depth write
    ComPtr<ID3D11Texture2D>          taaVelocityTex;    // RG16F, uvNow - uvPrev
    ComPtr<ID3D11RenderTargetView>   taaVelocityRTV;
    ComPtr<ID3D11ShaderResourceView> taaVelocitySRV;
    ComPtr<ID3D11Texture2D>          taaHistoryTex[2];  // RGBA8, ping-pong
    ComPtr<ID3D11RenderTargetView>   taaHistoryRTV[2];
    ComPtr<ID3D11ShaderResourceView> taaHistorySRV[2];
    uint32_t  taaW = 0, taaH = 0;
    int       taaHistoryCur   = 0;
    bool      taaHistoryValid = false;
    uint32_t  taaFrameIndex   = 0;
    glm::vec2 taaJitter{ 0.0f };
    // Set by the caller of DrawScene: true only when this frame runs the post
    // chain that resolves the jitter (DrawViewportFrame's HDR path). The
    // swapchain path has no LDR image and no AA slot — jittering it would shake
    // the image by a subpixel every frame with nothing to average it out.
    bool      taaFrame = false;
    glm::mat4 taaPrevViewProj{ 1.0f };
    glm::dvec3 taaPrevOrigin{ 0.0 };     // the floating origin taaPrevViewProj was built for (HE::taaPrevViewProjAt)
    bool       taaPrevOriginKnown = false;
    HE::ReprojectionOrigin m_reprojOrigin;   // after the walk: SSR, GI, fog, motion blur follow a floating-origin shift
    std::unordered_map<uint32_t, glm::mat4> taaPrevTransforms, taaCurTransforms;

    bool taaReady() const
    {
        return taaVelocityVS && taaVelocityPS && taaResolvePS && taaSharpenPS
            && taaVelocityCB && taaVelocityDSS;
    }

    void destroyTaaTargets()
    {
        taaVelocityRTV.Reset(); taaVelocitySRV.Reset(); taaVelocityTex.Reset();
        for (int i = 0; i < 2; ++i)
        { taaHistoryRTV[i].Reset(); taaHistorySRV[i].Reset(); taaHistoryTex[i].Reset(); }
        taaW = taaH = 0;
        taaHistoryValid = false;
        taaPrevTransforms.clear();
        taaCurTransforms.clear();
    }

    // Targets follow the scene size. A fresh history is garbage, not history:
    // the first frame after a (re)create shows the current frame only.
    bool ensureTaaTargets(uint32_t w, uint32_t h)
    {
        w = std::max(1u, w); h = std::max(1u, h);
        if (taaHistoryTex[0] && taaW == w && taaH == h) return true;
        destroyTaaTargets();
        auto makeRT = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& t,
                          ComPtr<ID3D11RenderTargetView>& rtv,
                          ComPtr<ID3D11ShaderResourceView>& srv) -> bool
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w; td.Height = h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &t))) return false;
            device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
            device->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return rtv && srv;
        };
        const bool ok = makeRT(DXGI_FORMAT_R16G16_FLOAT, taaVelocityTex, taaVelocityRTV, taaVelocitySRV)
                     && makeRT(DXGI_FORMAT_R8G8B8A8_UNORM, taaHistoryTex[0], taaHistoryRTV[0], taaHistorySRV[0])
                     && makeRT(DXGI_FORMAT_R8G8B8A8_UNORM, taaHistoryTex[1], taaHistoryRTV[1], taaHistorySRV[1]);
        if (!ok)
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: TAA targets could not be created");
            destroyTaaTargets();
            return false;
        }
        taaW = w; taaH = h;
        taaHistoryCur   = 0;
        taaHistoryValid = false;
        return true;
    }

    // Screen-space motion of the opaque geometry: for every visible object,
    // where its vertices are now vs. where they were last frame (camera AND
    // object motion). Runs right after the opaque + skinned draws, against the
    // depth they left in the bound DSV, so only visible surfaces report; sky,
    // skinned meshes and the blended tail keep the clear's zero, exactly as on
    // GL. `vpJit` must be the scene draws' own matrix — the GREATER_EQUAL (reversed-Z) test only
    // holds if the velocity raster reproduces their depth, so the product is
    // formed in the same order (vpJit * transform). Restores the target, depth
    // state, shaders and b0 the scene pass had.
    void renderTaaVelocity(ID3D11DeviceContext* ctx, const glm::mat4& vpClean,
                           const glm::mat4& vpJit, ContentManager* cm)
    {
        if (!taaVelocityRTV) return;
        ComPtr<ID3D11RenderTargetView> savedRTV;
        ComPtr<ID3D11DepthStencilView> savedDSV;
        ctx->OMGetRenderTargets(1, savedRTV.GetAddressOf(), savedDSV.GetAddressOf());
        if (!savedDSV) return;

        // Cleared to zero ("did not move") by DrawViewportFrame, before DrawScene
        // — which returns early on an empty scene, and the resolve must not
        // then read last frame's motion.
        ID3D11RenderTargetView* velRTV = taaVelocityRTV.Get();
        ctx->OMSetRenderTargets(1, &velRTV, savedDSV.Get());
        ctx->OMSetDepthStencilState(taaVelocityDSS.Get(), 0);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        // Last frame's matrix for what this frame places (the ground, a cluster's plants, a first-seen object): across a
        // floating-origin hop it takes the origin's step (HE::taaPrevViewProjAt). A remembered model keeps taaPrevViewProj.
        const glm::dvec3 originNow = m_renderWorld.worldOrigin;
        const glm::mat4 prevHere = taaPrevOriginKnown ? HE::taaPrevViewProjAt(taaPrevViewProj, originNow, taaPrevOrigin) : taaPrevViewProj;
        // What stands still first, from the depth (D3D12 does the same): what moves of itself draws over it below, and plants and
        // unmoved objects need no draw. It needs the depth as a texture: the viewport's, else every object draws as before.
        D3D11_MAPPED_SUBRESOURCE sm{};
        const bool staticVel = staticVelocityOn() && taaStaticVelPS && taaStaticVelCB && viewportDepthSRV && savedDSV.Get() == viewportDSV.Get()
                            && SUCCEEDED(ctx->Map(taaStaticVelCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &sm));
        if (staticVel)
        {
            const glm::mat4 sv[2] = { HE::motionBlurReproject(vpClean, vpJit), HE::motionBlurReproject(prevHere, vpJit) };
            std::memcpy(sm.pData, sv, sizeof(sv));
            ctx->Unmap(taaStaticVelCB.Get(), 0);
            ComPtr<ID3D11RasterizerState> savedRS;
            ctx->RSGetState(&savedRS);
            ComPtr<ID3D11ShaderResourceView> savedT0;
            ctx->PSGetShaderResources(0, 1, &savedT0);
            ComPtr<ID3D11Buffer> savedB0;
            ctx->PSGetConstantBuffers(0, 1, &savedB0);
            ctx->OMSetRenderTargets(1, &velRTV, nullptr);
            ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
            ctx->RSSetState(fsRastState.Get());
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(fsVS.Get(), nullptr, 0);
            ctx->PSSetShader(taaStaticVelPS.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, taaStaticVelCB.GetAddressOf());
            ctx->PSSetShaderResources(0, 1, viewportDepthSRV.GetAddressOf());
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(0, 1, savedT0.GetAddressOf());
            ctx->PSSetConstantBuffers(0, 1, savedB0.GetAddressOf());
            ctx->RSSetState(savedRS.Get());
            ctx->OMSetRenderTargets(1, &velRTV, savedDSV.Get());
            ctx->OMSetDepthStencilState(taaVelocityDSS.Get(), 0);
        }
        // The tile landscape's ground stands still; the camera's own motion is its velocity. Before the meshes: the pass
        // writes no depth, so what stands on the ground overwrites it (vkls::velocityClip). Puts back what it sets.
        if (landscapeFrameLive && HE::landscapeD3dPassesOn() && HE::landscapePassesOn())
            landscape.drawVelocity(ctx, landscapeFrame, vpJit, vpClean, prevHere);
        ctx->IASetInputLayout(inputLayout.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(taaVelocityVS.Get(), nullptr, 0);
        ctx->PSSetShader(taaVelocityPS.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, taaVelocityCB.GetAddressOf());

        taaCurTransforms.clear();
        for (const uint32_t idx : m_sortedIndices)
        {
            const RenderObject& obj = m_renderWorld.objects[idx];
            const GpuMesh* mesh = resolveMesh(obj.meshAssetId, cm);
            if (!mesh || !mesh->vbuf || !mesh->ibuf || mesh->indexCount == 0) continue;

            // A foliage cluster stands for a bucket of plants: draw every one of them,
            // static (previous pose = this pose, so the velocity is the camera's own
            // motion), as GL and Metal do (Thema 182, 2f). The entity-keyed history
            // below holds ONE pose per entity, which a cluster must not use: every
            // plant of a layer shares the terrain's id.
            if (obj.isCluster())
            {
                if (staticVel) continue;
                mesh->bind(ctx);
                m_renderWorld.forEachInstance(obj, [&](const glm::mat4& model) {
                    HE::TaaVelocityConstants c;
                    c.mvpJitter = vpJit * model;
                    c.mvpNow    = vpClean * model;
                    c.mvpPrev   = prevHere * model;
                    D3D11_MAPPED_SUBRESOURCE m{};
                    if (FAILED(ctx->Map(taaVelocityCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
                    std::memcpy(m.pData, &c, sizeof(c));
                    ctx->Unmap(taaVelocityCB.Get(), 0);
                    ctx->DrawIndexed(mesh->indexCount, 0, 0);
                });
                continue;
            }

            // An object seen for the first time reports no motion — its
            // "previous" position is where it is now.
            const auto it = taaPrevTransforms.find(obj.entityId);
            const bool known = it != taaPrevTransforms.end();
            taaCurTransforms[obj.entityId] = obj.transform;
            if (staticVel && (!known || it->second == obj.transform)) continue;   // the static velocity measured it already

            HE::TaaVelocityConstants c;
            c.mvpJitter = vpJit * obj.transform;
            c.mvpNow    = vpClean * obj.transform;
            c.mvpPrev   = known ? taaPrevViewProj * it->second : prevHere * obj.transform;
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(ctx->Map(taaVelocityCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
            std::memcpy(m.pData, &c, sizeof(c));
            ctx->Unmap(taaVelocityCB.Get(), 0);
            mesh->bind(ctx);
            ctx->DrawIndexed(mesh->indexCount, 0, 0);
        }
        // The GPU cull's objects are not in the list above: those that moved draw here with the geometry the camera drew. The cull
        // multiplies the matrices on the GPU, so the depths differ in the last bits: a hair nearer (2 mm at 100 m, reversed-Z).
        if (m_camGpuOn)
        {
            glm::mat4 nearer(1.0f); nearer[2][2] = 1.0f + 2e-5f;
            const CullSite11& site = m_cameraGpu;
            for (const uint32_t idx : m_gpuScene.movedObjects())
            {
                if (idx >= site.b.bucketOf.size() || site.b.bucketOf[idx] >= site.b.buckets) continue;
                const RenderObject& obj = m_renderWorld.objects[idx];
                HE::TaaVelocityConstants c;
                c.mvpJitter = nearer * (vpJit * obj.transform);
                c.mvpNow    = vpClean * obj.transform;
                c.mvpPrev   = prevHere * m_gpuScene.prevModel(idx);
                D3D11_MAPPED_SUBRESOURCE m{};
                if (FAILED(ctx->Map(taaVelocityCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
                std::memcpy(m.pData, &c, sizeof(c));
                ctx->Unmap(taaVelocityCB.Get(), 0);
                if (site.clu.on && site.clu.T.drawsBucket(site.b.bucketOf[idx])) { drawObjectCut(ctx, site.clu, idx); continue; }
                const GpuMesh* mesh = resolveMesh(obj.meshAssetId, cm);
                if (!mesh || !mesh->vbuf || !mesh->ibuf || mesh->indexCount == 0) continue;
                mesh->bind(ctx);
                ctx->DrawIndexed(mesh->indexCount, 0, 0);
            }
        }

        // Advance the history HERE, at the end of the one pass that consumed
        // it, so a frame is never compared against itself.
        taaPrevViewProj = vpClean;
        taaPrevOrigin = originNow;
        taaPrevOriginKnown = true;
        taaPrevTransforms.swap(taaCurTransforms);

        ID3D11RenderTargetView* rtv = savedRTV.Get();
        ctx->OMSetRenderTargets(1, &rtv, savedDSV.Get());
        ctx->OMSetDepthStencilState(depthState.Get(), 0);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, perObjectCB.GetAddressOf());
    }

    // ── SSAO pipeline ──────────────────────────────────────────────────────
    // Position prepass
    ComPtr<ID3D11VertexShader>       ssaoPosVS;
    ComPtr<ID3D11VertexShader>       ssaoPosVSInstanced; // VSPosInstanced: {mvp, modelView} per instance at t3
    ComPtr<ID3D11PixelShader>        ssaoPosPS;
    ComPtr<ID3D11Buffer>             ssaoPosPerObjCB;   // { mat4 posMVP; mat4 posModelView; }
    // SSAO passes
    ComPtr<ID3D11PixelShader>        ssaoPS;
    ComPtr<ID3D11PixelShader>        ssaoBlurPS;
    ComPtr<ID3D11Buffer>             ssaoCB;            // SSAOCB (kernel + params)
    ComPtr<ID3D11Buffer>             ssaoBlurCB;        // BlurCB { texelX, texelY, pad }
    // Render targets
    ComPtr<ID3D11Texture2D>          ssaoPosTex;        // RGBA16F view-space positions
    ComPtr<ID3D11RenderTargetView>   ssaoPosRTV;
    ComPtr<ID3D11ShaderResourceView> ssaoPosSRV;
    ComPtr<ID3D11Texture2D>          ssaoPosDepth;      // separate depth for position prepass
    ComPtr<ID3D11DepthStencilView>   ssaoPosDepthDSV;
    static constexpr DXGI_FORMAT     kSsaoPosDepthFormat = DXGI_FORMAT_D32_FLOAT; // not D16, see createSSAOTargets
    ComPtr<ID3D11Texture2D>          ssaoTex;           // R8 AO output
    ComPtr<ID3D11RenderTargetView>   ssaoRTV;
    ComPtr<ID3D11ShaderResourceView> ssaoSRV;
    ComPtr<ID3D11Texture2D>          ssaoBlurTex;       // R8 blurred AO
    ComPtr<ID3D11RenderTargetView>   ssaoBlurRTV;
    ComPtr<ID3D11ShaderResourceView> ssaoBlurSRV;
    // Resources
    ComPtr<ID3D11Texture2D>          ssaoNoiseTex;      // 4x4 RGBA32F rotation noise
    ComPtr<ID3D11ShaderResourceView> ssaoNoiseSRV;
    // ── Reflection MRT pre-pass (forward SSR, plan §3.2 way (a) / C2) ───────
    // Two extra attachments hung off the SSAO position pre-pass, so the trace
    // sees exactly the format it would read out of GB1/GBDepth in a deferred
    // path. Attachment 0 stays the view-space position the occlusion stage
    // already consumes — the shared pre-pass fragment writes the identical
    // vec4(vViewPos, 1.0) there, so pass 2 never notices which shader drew it.
    // Created lazily on the first SSR frame, torn down with the SSAO targets.
    ComPtr<ID3D11Texture2D>          reflAttrTex;  // RGBA16F: rg oct normal, b roughness (= 0)
    ComPtr<ID3D11RenderTargetView>   reflAttrRTV;
    ComPtr<ID3D11ShaderResourceView> reflAttrSRV;
    ComPtr<ID3D11Texture2D>          reflNdcTex;   // R32F: NDC depth, gbufferMain convention
    ComPtr<ID3D11RenderTargetView>   reflNdcRTV;
    ComPtr<ID3D11ShaderResourceView> reflNdcSRV;
    ComPtr<ID3D11VertexShader>       reflPrepassVS;
    ComPtr<ID3D11PixelShader>        reflPrepassPS;
    ComPtr<ID3D11InputLayout>        reflPrepassIL; // TEXCOORD0/1 — NOT the scene's POSITION/NORMAL
    ComPtr<ID3D11VertexShader>       reflPrepassVSInstanced;   // the model from per-instance vertices: the GPU cull's buckets
    ComPtr<ID3D11InputLayout>        reflPrepassInstIL;
    ComPtr<ID3D11Buffer>             reflPrepassCB; // U { mat4 mvp, modelView, model } = 192 B
    bool reflPrepassReady  = false;
    bool reflPrepassFailed = false;
    ComPtr<ID3D11Texture2D>          whiteTex;          // 1x1 white, AO fallback when disabled
    ComPtr<ID3D11ShaderResourceView> whiteSRV;
    ComPtr<ID3D11SamplerState>       pointSampler;      // POINT + WRAP for SSAO noise + pos
    // Settings
    float ssaoRadius    = 0.5f;
    float ssaoBias      = 0.025f;
    float ssaoIntensity = 1.5f;
    bool  ssaoEnabled   = true;
    int   ssaoMethod    = 0;
    bool  ssaoReady     = false;
    int   ssaoW         = 0;
    int   ssaoH         = 0;

    // ── Screen-space reflections, forward path (plan checkpoint C) ──────────
    // The D3D11 twin of OpenGLRenderer::RenderForwardSSR and Metal's
    // EncodeForwardSSR, built from the SAME shared shaders (ssrTrace / ssrBlur),
    // pinned into D3D11's bindable register range by kSSRHlslPins:
    //   b12 HeSSRTrace/HeSSRBlur | t8/s8 colour-or-input | t9/s9 GB1
    //   t11/s11 depth | t12/s12 hist radiance | t13/s13 hist position
    // There is no composite pass (§2.2: no G-buffer here) and no wide/rough-mix
    // stage (the forward path has none on Metal or GL either, and the pre-pass
    // writes roughness = 0) — the scene shader samples ONE reflection texture.
    ComPtr<ID3D11PixelShader>        ssrTracePS;
    ComPtr<ID3D11PixelShader>        ssrBlurPS;
    ComPtr<ID3D11Buffer>             ssrTraceCB;   // SSRTraceUniforms (336 B) → b12
    ComPtr<ID3D11Buffer>             ssrBlurCB;    // SSRBlurUniforms  (16 B)  → b12
    ComPtr<ID3D11SamplerState>       ssrPointClamp;  // GB1/depth/history position
    ComPtr<ID3D11SamplerState>       ssrLinearClamp; // scene colour, blur input
    // Half-res ping-pong. hist[2] is the temporal pair the trace reads and
    // writes (radiance + receiver world position, two attachments in one draw);
    // ping/refl are the separable blur chain's two ends.
    ComPtr<ID3D11Texture2D>          ssrHistRadTex[2], ssrHistPosTex[2];
    ComPtr<ID3D11RenderTargetView>   ssrHistRadRTV[2], ssrHistPosRTV[2];
    ComPtr<ID3D11ShaderResourceView> ssrHistRadSRV[2], ssrHistPosSRV[2];
    ComPtr<ID3D11Texture2D>          ssrPingTex, ssrReflTex;
    ComPtr<ID3D11RenderTargetView>   ssrPingRTV, ssrReflRTV;
    ComPtr<ID3D11ShaderResourceView> ssrPingSRV, ssrReflSRV;
    // Full-res copy of the PREVIOUS frame's finished HDR colour — the forward
    // path's radiance source (one frame of content lag, Option A of
    // docs/ssr-plan.md §2). Lives with the HDR target so a resize can never
    // leave the two disagreeing.
    ComPtr<ID3D11Texture2D>          ssrColorHistTex;
    ComPtr<ID3D11ShaderResourceView> ssrColorHistSRV;
    bool      ssrColorHistValid = false;
    int       ssrW = 0, ssrH = 0;
    int       ssrHistIdx   = 0;
    bool      ssrHistValid = false;
    float     ssrFrameSeed = 0.0f;
    glm::mat4 ssrPrevViewProj{1.0f};
    bool  ssrReady        = false;
    bool  ssrFailed       = false;
    bool  ssrEnabled      = false;
    float ssrIntensity    = 1.0f;
    float ssrMaxRoughness = 0.6f;
    float ssrMaxDistance  = 30.0f;
    float ssrThickness    = 0.5f;
    int   ssrQuality      = 1;

    // ── Skinned mesh pipeline ─────────────────────────────────────────────────
    ComPtr<ID3D11VertexShader> skinnedVS;
    ComPtr<ID3D11InputLayout>  skinnedLayout;
    ComPtr<ID3D11Buffer>       bonesCB;
    std::unordered_map<HE::UUID, GpuSkeletalMesh> skeletalMeshCache;

    // ── UI canvas pipeline ────────────────────────────────────────────────────
    ComPtr<ID3D11VertexShader>      uiVS;
    ComPtr<ID3D11PixelShader>       uiPS;
    ComPtr<ID3D11Buffer>            uiCB;       // 64 bytes: rect(16)+color(16)+uvRect(16)+viewport(8)+mode(4)+pad(4)
    ComPtr<ID3D11BlendState>        uiBlend;    // alpha blend
    ComPtr<ID3D11DepthStencilState> uiDepth;    // depth test off
    ComPtr<ID3D11SamplerState>      uiSampler;  // linear + clamp, for the font atlas
    // Scissor is a RASTERIZER property in D3D11, so clipping needs a state of
    // its own (cull none like every other 2D pass, scissor on). Bound only while
    // a clipped run is being drawn; the pass restores whatever was set before.
    ComPtr<ID3D11RasterizerState>   uiScissorRast;
    // R8 font atlases uploaded lazily from UIFontCache (key 0 = shared default
    // font). Atlas bitmaps are immutable once baked, so a one-time upload per
    // key is safe; failed bakes are NOT cached so a late-baking font still lands.
    struct UIFontAtlas { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11ShaderResourceView> srv; };
    std::unordered_map<uint32_t, UIFontAtlas> uiFontAtlases;

    // The atlas SRV for a font key, uploaded on first use. Falls back to the 1x1
    // white dummy (glyphs render as solid boxes) so the pass never binds null.
    ID3D11ShaderResourceView* uiFontAtlasSRV(uint32_t key)
    {
        if (auto it = uiFontAtlases.find(key); it != uiFontAtlases.end())
            return it->second.srv.Get();
        const HE::BakedUIFont* f = (key == 0) ? &HE::sharedUIFont() : HE::UIFontCache::find(key);
        if (!f || !f->ok || f->pixels.empty())
            return dummyTexture.Get();

        D3D11_TEXTURE2D_DESC td{};
        td.Width  = static_cast<UINT>(f->atlasW);
        td.Height = static_cast<UINT>(f->atlasH);
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage     = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA srd{};
        srd.pSysMem     = f->pixels.data();
        srd.SysMemPitch = static_cast<UINT>(f->atlasW); // R8 = 1 byte/texel

        UIFontAtlas a;
        if (FAILED(device->CreateTexture2D(&td, &srd, &a.tex)) ||
            FAILED(device->CreateShaderResourceView(a.tex.Get(), nullptr, &a.srv)))
            return dummyTexture.Get();
        ID3D11ShaderResourceView* raw = a.srv.Get();
        uiFontAtlases.emplace(key, std::move(a));
        return raw;
    }

    // ── Profiler GPU timing (whole-frame) ─────────────────────────────────────
    // One D3D11_QUERY_TIMESTAMP pair inside a TIMESTAMP_DISJOINT per frame, kept
    // in a small ring so a slot is only read back HE::kGpuTimerRing frames after
    // it was issued — GetData(flags=0) at that age never blocks in practice, and
    // a not-yet-ready slot is dropped rather than stalling the pipeline. Queries
    // are only issued while the profiler is recording / live (never on the hot
    // path otherwise, mirroring the GL backend). The ring DEPTH is shared with
    // GL/Vulkan; the payload below is D3D11-specific (a DISJOINT query per slot,
    // which nobody else has — see gpuTimerReap's disjoint-frame rejection).
    //
    // Per-pass timing: between tsStart and tsEnd the frame's passes write timestamp
    // marks (GpuPassScope, GpuPassTimeline), one query each, created on first use
    // and kept per slot; the reap turns the marks into FrameGpuStats::passes.
    struct GpuTimerSlot
    {
        ComPtr<ID3D11Query> disjoint, tsStart, tsEnd;
        std::vector<ComPtr<ID3D11Query>> marks;
        GpuPassTimeline timeline;
        bool pending = false; // issued, result not consumed yet
    };
    GpuTimerSlot gpuSlots[HE::kGpuTimerRing];
    uint64_t gpuFrameIdx     = 0;
    int      gpuCurSlot      = -1;
    bool     gpuTimerInit    = false;
    bool     gpuTimingActive = false;
    bool     gpuWasActive    = false;
    bool     gpuDetailed     = false;
    IRenderer::FrameGpuStats lastGpuStats;
    // CPU counters merged into GetFrameGpuStats (scene draws only, like GL:
    // instanced batches count per instance drawn, tris scaled accordingly).
    struct FrameCounters { uint32_t draws = 0, tris = 0, visible = 0, total = 0; };
    FrameCounters counters;

    void gpuTimerReap(GpuTimerSlot& slot, bool block)
    {
        if (!slot.pending) return;
        HE_PROFILE_SCOPE_N("GpuTimerReap");   // blocking in a detailed capture: the CPU waits for the GPU here
        if (block) context->Flush(); // make sure the queries can complete
        auto fetch = [&](ID3D11Query* q, void* out, UINT size) -> bool
        {
            HRESULT hr = context->GetData(q, out, size, 0);
            while (block && hr == S_FALSE)
                hr = context->GetData(q, out, size, 0);
            return hr == S_OK;
        };
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        UINT64 t0 = 0, t1 = 0;
        if (!fetch(slot.disjoint.Get(), &dj, sizeof(dj)) ||
            !fetch(slot.tsStart.Get(),  &t0, sizeof(t0)) ||
            !fetch(slot.tsEnd.Get(),    &t1, sizeof(t1)))
        {
            slot.pending = false; // slot is about to be reused — drop the sample
            return;
        }
        slot.pending = false;
        // Disjoint frames (clock change / power event) yield garbage deltas —
        // keep the previous reading rather than publishing one.
        if (dj.Disjoint || dj.Frequency == 0 || t1 < t0) return;
        lastGpuStats.gpuFrameMs    = static_cast<double>(t1 - t0) * 1000.0
                                   / static_cast<double>(dj.Frequency);
        lastGpuStats.passes.clear();
        lastGpuStats.gpuTimingMode = "whole-frame";
        // The passes' marks, all or nothing: one that is not ready leaves the frame
        // at whole-frame timing rather than a breakdown with a hole in it.
        const uint32_t n = slot.timeline.used();
        if (n > 1 && n <= slot.marks.size())
        {
            uint64_t ticks[GpuPassTimeline::kMaxTimestamps];
            bool all = true;
            for (uint32_t i = 0; i < n && all; ++i)
                all = fetch(slot.marks[i].Get(), &ticks[i], sizeof(uint64_t));
            if (all)
            {
                slot.timeline.toPasses(ticks, static_cast<double>(dj.Frequency), lastGpuStats.passes);
                lastGpuStats.gpuTimingMode = "d3d11-ts";
            }
        }
    }

    // The mark query behind timeline index `i` of the current slot, written now.
    bool gpuMark(uint32_t i)
    {
        GpuTimerSlot& slot = gpuSlots[gpuCurSlot];
        while (slot.marks.size() <= i)
        {
            const D3D11_QUERY_DESC tq{ D3D11_QUERY_TIMESTAMP, 0 };
            ComPtr<ID3D11Query> q;
            if (FAILED(device->CreateQuery(&tq, &q))) return false;
            slot.marks.push_back(std::move(q));
        }
        context->End(slot.marks[i].Get());
        return true;
    }
    // GpuPassScope's two calls (GpuPassScopeT): the scope times its pass when the profiler
    // is capturing, else both are no-ops.
    bool gpuPassBegin(const char* name)
    {
        if (!gpuTimingActive || gpuCurSlot < 0 || !GpuPassTimeline::envEnabled()) return false;
        uint32_t i = 0;
        if (!gpuSlots[gpuCurSlot].timeline.push(name, i)) return false;
        return gpuMark(i);
    }
    void gpuPassEnd()
    {
        uint32_t i = 0;
        if (gpuCurSlot >= 0 && gpuSlots[gpuCurSlot].timeline.pop(i)) gpuMark(i);
    }
    using GpuPassScope = GpuPassScopeT<D3D11RendererImpl>;

    void gpuTimerBeginFrame()
    {
        // Latch the profiler decision once per frame so Begin/EndFrame agree
        // (a mid-frame toggle can never unbalance a Begin/End pair).
        EngineProfiler& prof = EngineProfiler::instance();
        const bool rec  = prof.isRecording();
        const bool live = prof.liveEnabled();
        gpuTimingActive = device && (rec || live);
        // Same-frame reap (one Flush + spin) for detailed / single-frame capture:
        // the profiler reads that frame's stats immediately, so the async ring
        // would attribute a different frame's GPU time to it (mirrors GL's glFinish).
        gpuDetailed = gpuTimingActive && rec
                   && (prof.detailedGpuCapture() || prof.isSingleFrameCapture());
        const bool freshActivation = gpuTimingActive && !gpuWasActive;
        gpuWasActive = gpuTimingActive;
        gpuCurSlot   = -1;
        if (!gpuTimingActive) return;

        if (!gpuTimerInit)
        {
            const D3D11_QUERY_DESC dq{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
            const D3D11_QUERY_DESC tq{ D3D11_QUERY_TIMESTAMP, 0 };
            bool ok = true;
            for (GpuTimerSlot& s : gpuSlots)
                ok = ok && SUCCEEDED(device->CreateQuery(&dq, &s.disjoint))
                        && SUCCEEDED(device->CreateQuery(&tq, &s.tsStart))
                        && SUCCEEDED(device->CreateQuery(&tq, &s.tsEnd));
            if (!ok)
            {
                for (GpuTimerSlot& s : gpuSlots) s = GpuTimerSlot{};
                gpuTimingActive = false; // GetFrameGpuStats keeps gpuFrameMs = -1
                return;
            }
            gpuTimerInit = true;
        }
        // On (re)activation, drop stale in-flight slots so the profiler shows
        // "no data yet" (gpuFrameMs = -1) instead of cross-session numbers.
        if (freshActivation)
        {
            for (GpuTimerSlot& s : gpuSlots) s.pending = false;
            lastGpuStats = IRenderer::FrameGpuStats{};
        }

        const int idx = static_cast<int>(gpuFrameIdx % HE::kGpuTimerRing);
        GpuTimerSlot& slot = gpuSlots[idx];
        gpuTimerReap(slot, /*block=*/false); // issued HE::kGpuTimerRing frames ago
        gpuCurSlot = idx;
        slot.timeline.reset();
        context->Begin(slot.disjoint.Get());
        context->End(slot.tsStart.Get()); // timestamps have no Begin, only End
        gpuMark(slot.timeline.start());
    }

    void gpuTimerEndFrame()
    {
        if (!gpuTimingActive || gpuCurSlot < 0) { ++gpuFrameIdx; return; }
        GpuTimerSlot& slot = gpuSlots[gpuCurSlot];
        gpuMark(slot.timeline.finish());
        context->End(slot.tsEnd.Get());
        context->End(slot.disjoint.Get());
        slot.pending = true;
        if (gpuDetailed)
            gpuTimerReap(slot, /*block=*/true);
        gpuCurSlot = -1;
        ++gpuFrameIdx;
    }

    void gpuTimerShutdown()
    {
        for (GpuTimerSlot& s : gpuSlots) s = GpuTimerSlot{};
        gpuTimerInit = false;
        gpuWasActive = false;
        lastGpuStats = IRenderer::FrameGpuStats{};
    }

    void createHDRTargets(uint32_t w, uint32_t h)
    {
        hdrRTV.Reset(); hdrSRV.Reset(); hdrTex.Reset();
        bloomRTV[0].Reset(); bloomSRV[0].Reset(); bloomTex[0].Reset();
        bloomRTV[1].Reset(); bloomSRV[1].Reset(); bloomTex[1].Reset();
        ldrRTV.Reset(); ldrSRV.Reset(); ldrTex.Reset();

        auto makeRT = [&](DXGI_FORMAT fmt, uint32_t tw, uint32_t th,
                          ComPtr<ID3D11Texture2D>& t,
                          ComPtr<ID3D11RenderTargetView>& rtv,
                          ComPtr<ID3D11ShaderResourceView>& srv) -> bool
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = tw; td.Height = th;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &t))) return false;
            device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
            device->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return rtv && srv;
        };

        makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, hdrTex, hdrRTV, hdrSRV);
        const uint32_t bw = std::max(1u, w / 2), bh = std::max(1u, h / 2);
        for (int i = 0; i < 2; ++i)
            makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, bw, bh, bloomTex[i], bloomRTV[i], bloomSRV[i]);
        makeRT(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, ldrTex, ldrRTV, ldrSRV);
        // FSR 1: w x h is the scene size; below the viewport's, the AA output and EASU's get targets of their own.
        fsr1InRTV.Reset(); fsr1InSRV.Reset(); fsr1InTex.Reset();
        fsr1MidRTV.Reset(); fsr1MidSRV.Reset(); fsr1MidTex.Reset();
        if (w != viewportW || h != viewportH)
        {
            makeRT(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, fsr1InTex, fsr1InRTV, fsr1InSRV);
            makeRT(DXGI_FORMAT_R8G8B8A8_UNORM, viewportW, viewportH, fsr1MidTex, fsr1MidRTV, fsr1MidSRV);
        }
        createSSAOTargets((int)w, (int)h);

        // Forward SSR's radiance source: a full-res copy of the PREVIOUS frame's
        // hdrTex. Built here, with the target it copies, so the two can never
        // disagree about size or format after a resize — and the "valid" flag
        // drops with them, because the first frame at a new size has no history.
        ssrColorHistSRV.Reset(); ssrColorHistTex.Reset();
        ssrColorHistValid = false;
        if (hdrTex)
        {
            D3D11_TEXTURE2D_DESC td{};
            hdrTex->GetDesc(&td);
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE; // CopyResource target, never an RTV
            if (SUCCEEDED(device->CreateTexture2D(&td, nullptr, &ssrColorHistTex)))
                device->CreateShaderResourceView(ssrColorHistTex.Get(), nullptr, &ssrColorHistSRV);
        }
        destroySSRTargets(); // half-res ping-pong follows the new size lazily
    }

    bool createSSAOPipeline()
    {
        // Compile position prepass VS+PS
        {
            ComPtr<ID3DBlob> vsBlob, psBlob, err;
            if (FAILED(timedD3DCompile(kSSAOPosHLSL, strlen(kSSAOPosHLSL), nullptr, nullptr, nullptr,
                                  "VSPos", "vs_5_0", 0, 0, &vsBlob, &err))) {
                if (err) OutputDebugStringA((char*)err->GetBufferPointer());
                return false;
            }
            if (FAILED(timedD3DCompile(kSSAOPosHLSL, strlen(kSSAOPosHLSL), nullptr, nullptr, nullptr,
                                  "PSPos", "ps_5_0", 0, 0, &psBlob, &err))) {
                if (err) OutputDebugStringA((char*)err->GetBufferPointer());
                return false;
            }
            device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &ssaoPosVS);
            device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ssaoPosPS);
            // Instanced twin for GeometryPass batches. Optional: without it every
            // batch loops through VSPos, so a failure is logged, not returned.
            ComPtr<ID3DBlob> ivsBlob;
            if (SUCCEEDED(timedD3DCompile(kPosHLSL11.c_str(), kPosHLSL11.size(), nullptr, nullptr, nullptr,
                                     "VSPosInstanced", "vs_5_0", 0, 0, &ivsBlob, &err)))
                device->CreateVertexShader(ivsBlob->GetBufferPointer(), ivsBlob->GetBufferSize(),
                                           nullptr, &ssaoPosVSInstanced);
            else
                HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: VSPosInstanced compile failed: ")
                    + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
            // Per-object CB for position prepass: { mat4 posMVP; mat4 posModelView; }
            D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 128; cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&cbd, nullptr, &ssaoPosPerObjCB);
        }
        // Compile SSAO main PS
        {
            ComPtr<ID3DBlob> blob, err;
            if (FAILED(timedD3DCompile(kSSAOHLSL, strlen(kSSAOHLSL), nullptr, nullptr, nullptr,
                                  "SSAOMain", "ps_5_0", 0, 0, &blob, &err))) {
                if (err) OutputDebugStringA((char*)err->GetBufferPointer());
                return false;
            }
            device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ssaoPS);
        }
        // Compile SSAO blur PS
        {
            ComPtr<ID3DBlob> blob, err;
            if (FAILED(timedD3DCompile(kSSAOBlurHLSL, strlen(kSSAOBlurHLSL), nullptr, nullptr, nullptr,
                                  "SSAOBlurMain", "ps_5_0", 0, 0, &blob, &err))) {
                if (err) OutputDebugStringA((char*)err->GetBufferPointer());
                return false;
            }
            device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ssaoBlurPS);
        }
        // SSAO CB: { float4x4 proj; float4 noiseScale; float4 params; float4 kernel[32]; }
        // = 64 + 16 + 16 + 32*16 = 608 bytes, must be multiple of 16 -> 608 OK
        {
            D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 608; cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&cbd, nullptr, &ssaoCB);
        }
        // Blur CB: { float2 texel; float2 pad; }
        {
            D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DYNAMIC;
            cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&cbd, nullptr, &ssaoBlurCB);
        }
        // Point sampler with WRAP (for noise tiling)
        {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            device->CreateSamplerState(&sd, &pointSampler);
        }
        // 4x4 rotation noise texture (RGBA32F, WRAP)
        {
            std::vector<glm::vec3> noiseData = HE::BuildSSAONoise(HE::kSsaoNoiseCount);
            // Expand to RGBA32F
            std::vector<float> rgba(16 * 4);
            for (int i = 0; i < 16; ++i) {
                rgba[i*4+0] = noiseData[i].x;
                rgba[i*4+1] = noiseData[i].y;
                rgba[i*4+2] = noiseData[i].z;
                rgba[i*4+3] = 0.0f;
            }
            D3D11_TEXTURE2D_DESC td{};
            td.Width = td.Height = 4; td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = rgba.data(); init.SysMemPitch = 4 * 4 * sizeof(float);
            device->CreateTexture2D(&td, &init, &ssaoNoiseTex);
            device->CreateShaderResourceView(ssaoNoiseTex.Get(), nullptr, &ssaoNoiseSRV);
        }
        // 1x1 white texture (AO fallback when SSAO disabled)
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8_UNORM; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            uint8_t white = 255;
            D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = &white; init.SysMemPitch = 1;
            device->CreateTexture2D(&td, &init, &whiteTex);
            device->CreateShaderResourceView(whiteTex.Get(), nullptr, &whiteSRV);
        }
        ssaoReady = ssaoPosVS && ssaoPosPS && ssaoPS && ssaoBlurPS && ssaoCB && ssaoBlurCB
                    && pointSampler && ssaoNoiseSRV && whiteSRV && ssaoPosPerObjCB;
        return ssaoReady;
    }

    void createSSAOTargets(int w, int h)
    {
        ssaoPosRTV.Reset(); ssaoPosSRV.Reset(); ssaoPosTex.Reset();
        ssaoPosDepthDSV.Reset(); ssaoPosDepth.Reset();
        ssaoRTV.Reset(); ssaoSRV.Reset(); ssaoTex.Reset();
        ssaoBlurRTV.Reset(); ssaoBlurSRV.Reset(); ssaoBlurTex.Reset();
        // The reflection attachments share this pre-pass's size and depth, so
        // they die with it and are rebuilt by the next SSR frame (C2).
        reflAttrRTV.Reset(); reflAttrSRV.Reset(); reflAttrTex.Reset();
        reflNdcRTV.Reset();  reflNdcSRV.Reset();  reflNdcTex.Reset();

        auto makeRT = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& t,
                          ComPtr<ID3D11RenderTargetView>& rtv,
                          ComPtr<ID3D11ShaderResourceView>& srv) -> bool {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = (UINT)w; td.Height = (UINT)h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &t))) return false;
            device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
            device->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return rtv && srv;
        };
        makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, ssaoPosTex, ssaoPosRTV, ssaoPosSRV);
        makeRT(DXGI_FORMAT_R8_UNORM,           ssaoTex,    ssaoRTV,    ssaoSRV);
        makeRT(DXGI_FORMAT_R8_UNORM,           ssaoBlurTex, ssaoBlurRTV, ssaoBlurSRV);

        // Depth buffer for position prepass (and the reflection MRT pre-pass,
        // which binds the same DSV). D32 like the GI G-buffer (Thema 182 step 6,
        // decision 110): as D16 a depth step is z^2/6554 m at near 0.1 (0.4 m at
        // 50 m), so at 50-90 m a plant and the ground rounded to one value and
        // the draw order decided which landed in the position target.
        {
            D3D11_TEXTURE2D_DESC dd{};
            dd.Width = (UINT)w; dd.Height = (UINT)h;
            dd.MipLevels = dd.ArraySize = 1;
            dd.Format = kSsaoPosDepthFormat; dd.SampleDesc.Count = 1;
            dd.Usage = D3D11_USAGE_DEFAULT;
            dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            device->CreateTexture2D(&dd, nullptr, &ssaoPosDepth);
            device->CreateDepthStencilView(ssaoPosDepth.Get(), nullptr, &ssaoPosDepthDSV);
        }
        ssaoW = w; ssaoH = h;
    }

    // The two extra pre-pass attachments (plan C2). Separate from
    // createSSAOTargets because a project that never switches SSR on must not
    // pay for them, and because they must be rebuilt whenever the SSAO pass is
    // resized — createSSAOTargets drops them, this puts them back.
    bool ensureReflTargets(int w, int h)
    {
        if (reflAttrSRV && reflNdcSRV) return true;
        reflAttrRTV.Reset(); reflAttrSRV.Reset(); reflAttrTex.Reset();
        reflNdcRTV.Reset();  reflNdcSRV.Reset();  reflNdcTex.Reset();
        auto makeRT = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& t,
                          ComPtr<ID3D11RenderTargetView>& rtv,
                          ComPtr<ID3D11ShaderResourceView>& srv) -> bool {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = (UINT)w; td.Height = (UINT)h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &t))) return false;
            device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
            device->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return rtv && srv;
        };
        // RGBA16F because the oct normal needs the precision (the trace decodes
        // it), R32F because the NDC depth is compared against ray-marched depths
        // — an 8-bit or half copy of either shows as reflections drifting.
        const bool ok = makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, reflAttrTex, reflAttrRTV, reflAttrSRV)
                      & makeRT(DXGI_FORMAT_R32_FLOAT,          reflNdcTex,  reflNdcRTV,  reflNdcSRV);
        if (!ok)
        {
            reflAttrRTV.Reset(); reflAttrSRV.Reset(); reflAttrTex.Reset();
            reflNdcRTV.Reset();  reflNdcSRV.Reset();  reflNdcTex.Reset();
            HE_LOG_WARN(RHI, "%s", "D3D11Renderer: reflection pre-pass targets failed");
        }
        return ok;
    }

    // Returns the SRV that the scene shader should bind as t2 (AO texture).
    // One instanced draw for a depth-only batch (a shadow caster run, an SSAO or
    // GI pre-pass batch): the run's {A, B} matrix pairs from fill(model, pair) go into
    // instanceSB — the scene pass's 128-byte buffer — and instVS reads them at
    // t3 by SV_InstanceID. Every caller writes the products its per-object loop
    // puts into a constant buffer, so the instanced frame is the loop's frame.
    // Afterwards restoreVS is bound again and t3 is unbound (instanceSB is
    // re-Mapped by the next batch). false = nothing drawn (no twin shader, no
    // buffer, too many instances, HE_DEPTH_INSTANCING=0): the caller loops.
    template <class Fill>
    bool drawDepthInstanced(ID3D11DeviceContext* ctx, ID3D11VertexShader* instVS,
                            ID3D11VertexShader* restoreVS, UINT indexCount, UINT startIndex,
                            const InstanceRun& run, Fill&& fill)
    {
        static_assert(k_instStride == 2 * sizeof(glm::mat4), "instance stride must be two mat4");
        const UINT count = run.size();
        if (!instVS || !instanceSB || !instanceSRV || count < 2 || count > k_maxInstances
            || !RenderSorter::depthInstancingEnabled())
            return false;
        D3D11_MAPPED_SUBRESOURCE im{};
        if (FAILED(ctx->Map(instanceSB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &im))) return false;
        auto* dst = static_cast<uint8_t*>(im.pData);
        RenderSorter::fillInstancePairs(dst, run, fill);
        ctx->Unmap(instanceSB.Get(), 0);
        ctx->VSSetShader(instVS, nullptr, 0);
        bindInstanceIds(ctx);
        ctx->VSSetShaderResources(3, 1, instanceSRV.GetAddressOf());
        ctx->DrawIndexedInstanced(indexCount, count, startIndex, 0, 0);
        ctx->VSSetShader(restoreVS, nullptr, 0);
        ID3D11ShaderResourceView* nullSRV = nullptr;
        ctx->VSSetShaderResources(3, 1, &nullSRV);
        return true;
    }

    ID3D11ShaderResourceView* runSSAO(ID3D11DeviceContext* ctx,
                                      const std::vector<const DrawCall*>& opaqueDCs,
                                      const glm::mat4& viewProj, const glm::mat4& view,
                                      const glm::mat4& proj,
                                      int w, int h,
                                      const std::function<const GpuMesh*(HE::UUID)>& resolveMeshFn,
                                      const GpuMesh& fallbackMesh,
                                      ID3D11InputLayout* il,
                                      ID3D11DepthStencilState* depthSt,
                                      ID3D11RasterizerState* rasterSt,
                                      bool reflMrt = false, bool aoWanted = true,
                                      const std::function<void(bool mrt)>& drawGround = {})
    {
        GpuPassScope _passTimer(this, "SSAO");
        // `reflMrt` and `aoWanted` are SEPARATE gates (plan C2, the same shape
        // GL and Vulkan grew). SSR needs pass 1 on frames where SSAO is off or
        // the GI probes replaced it, and it needs it with three attachments
        // instead of one; the occlusion and blur stages then simply do not run,
        // and the caller keeps its white AO fallback.
        if (!ssaoReady || !ssaoPosRTV || !ssaoRTV || !ssaoBlurRTV) return whiteSRV.Get();
        if (ssaoW != w || ssaoH != h) createSSAOTargets(w, h);
        if (reflMrt && !(reflPrepassReady && ensureReflTargets(w, h))) reflMrt = false;
        if (!reflMrt && !aoWanted) return whiteSRV.Get();

        D3D11_VIEWPORT vp{}; vp.Width = float(w); vp.Height = float(h); vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);

        // ── Pass 1: Position prepass ──────────────────────────────────────────
        {
            ID3D11ShaderResourceView* nullSrv = nullptr;
            ctx->PSSetShaderResources(2, 1, &nullSrv);
            float clear[4] = {0,0,0,0};
            if (reflMrt)
            {
                // Attachment 0 is still ssaoPosRTV and the shared pre-pass
                // fragment writes exactly what ssao_pos.frag writes into it, so
                // pass 2 below cannot tell which shader ran.
                ID3D11RenderTargetView* rtvs[3] = { ssaoPosRTV.Get(), reflAttrRTV.Get(),
                                                    reflNdcRTV.Get() };
                ctx->OMSetRenderTargets(3, rtvs, ssaoPosDepthDSV.Get());
                for (ID3D11RenderTargetView* r : rtvs) ctx->ClearRenderTargetView(r, clear);
            }
            else
            {
                ctx->OMSetRenderTargets(1, ssaoPosRTV.GetAddressOf(), ssaoPosDepthDSV.Get());
                ctx->ClearRenderTargetView(ssaoPosRTV.Get(), clear);
            }
            ctx->ClearDepthStencilView(ssaoPosDepthDSV.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);   // reversed-Z far (the reflNdc clear above is far too)
            // The shared pre-pass VS is cross-compiled GLSL, so its inputs are
            // TEXCOORD0/1 and it needs its own input layout — the same split the
            // graph-material path makes for the same reason.
            ctx->IASetInputLayout(reflMrt ? reflPrepassIL.Get() : il);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(reflMrt ? reflPrepassVS.Get() : ssaoPosVS.Get(), nullptr, 0);
            ctx->PSSetShader(reflMrt ? reflPrepassPS.Get() : ssaoPosPS.Get(), nullptr, 0);
            ctx->OMSetDepthStencilState(depthSt, 0);
            ctx->RSSetState(rasterSt);
            ID3D11Buffer* posCB = reflMrt ? reflPrepassCB.Get() : ssaoPosPerObjCB.Get();
            // b1: the pre-pass's U block (binding 1, unpinned). VS b1 is the
            // scene's perFrameCB, re-bound by the scene setup block after SSAO.
            if (reflMrt) ctx->VSSetConstantBuffers(1, 1, &posCB);
            else         ctx->VSSetConstantBuffers(0, 1, &posCB);

            for (const DrawCall* dc : opaqueDCs) {
                // A bucket of the camera cull (planCameraGpu): {mvp, modelView} each; the reflection pre-pass, whose instanced VS
                // reads the model as attributes, takes the scene view's slots as vertices.
                if (dc->gpuArgs >= 0)
                {
                    const uint32_t b = static_cast<uint32_t>(dc->gpuArgs);
                    if (!reflMrt)
                    {
                        drawCullBucket(ctx, m_cameraGpu, m_camAoView, b, dc->sectionIndex, ssaoPosVSInstanced.Get(), ssaoPosVS.Get());
                        continue;
                    }
                    const glm::mat4 u[2] = { viewProj, view };
                    static_assert(sizeof(u) == sizeof(HE::MaterialShaderLibrary::ReflPrepassInstUniforms));
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (FAILED(ctx->Map(posCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) continue;
                    std::memcpy(mapped.pData, u, sizeof(u));
                    ctx->Unmap(posCB, 0);
                    ctx->IASetInputLayout(reflPrepassInstIL.Get());
                    ctx->VSSetShader(reflPrepassVSInstanced.Get(), nullptr, 0);
                    drawBuckets(ctx, m_cameraGpu, 0, 0, b, 1, dc->sectionIndex, /*twin=*/true);
                    ctx->VSSetShader(reflPrepassVS.Get(), nullptr, 0);
                    ctx->IASetInputLayout(reflPrepassIL.Get());
                    continue;
                }
                const GpuMesh* mesh = resolveMeshFn(dc->meshAssetId);
                const GpuMesh& m = mesh ? *mesh : fallbackMesh;
                if (!m.vbuf || !m.ibuf) continue;
                m.bind(ctx);
                // Section draw → its own slice of the index buffer; whole-mesh
                // draw → all of it. The list carries one DC per slot, so the
                // slices together cover the mesh exactly once.
                const D3D11IndexRange range = DrawIndexRange(*dc, m.indexCount);

                auto drawWithTransform = [&](const glm::mat4& modelMat) {
                    // Three matrices for the MRT pre-pass (it also needs `model`
                    // for the world normal), two for the position-only one; the
                    // first two are the same bytes in both layouts.
                    struct { glm::mat4 mvp, modelView, model; } pcb;
                    pcb.mvp       = viewProj * modelMat;
                    pcb.modelView = view     * modelMat;
                    pcb.model     = modelMat;
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(ctx->Map(posCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                        std::memcpy(mapped.pData, &pcb,
                                    reflMrt ? sizeof(pcb) : sizeof(glm::mat4) * 2);
                        ctx->Unmap(posCB, 0);
                    }
                    ctx->DrawIndexed(range.count, range.start, 0);
                };

                // A GeometryPass batch (instanceTotal() > 1 ⇔ run > 1) is
                // one instanced draw on the position-only path, with the loop's
                // {mvp, modelView} per instance. The MRT reflection pre-pass
                // keeps the loop: its VS is the library's cross-compiled GLSL,
                // whose instanced variant reads the model as vertex attributes,
                // not from a structured buffer.
                const InstanceRun inst = dc->instanceRun();
                if (!reflMrt && drawDepthInstanced(ctx, ssaoPosVSInstanced.Get(), ssaoPosVS.Get(),
                        range.count, range.start, inst,
                        [&](const glm::mat4& m, glm::mat4* pair) {
                            pair[0] = viewProj * m;
                            pair[1] = view     * m;
                        }))
                {
                    static bool loggedOnce = false; // the runtime witness on Windows
                    if (!loggedOnce)
                    {
                        loggedOnce = true;
                        HE_LOG_INFO(RHI, "D3D11Renderer: SSAO pre-pass instanced (first batch: %u instances)",
                                    static_cast<unsigned>(inst.size()));
                    }
                    continue;
                }
                if (inst.size())
                    inst.forEach(drawWithTransform);
                else
                    drawWithTransform(dc->transform);
            }
            // The tile landscape's ground (Thema 326), into the position-only target or, with its three-target stage, into the
            // reflection pre-pass.
            if (drawGround) drawGround(reflMrt);
        }

        // Unbind the pre-pass RTVs so they can be read as SRVs. One null at slot
        // 0 clears slots 1..7 too, so this covers the MRT case as well.
        { ID3D11RenderTargetView* n = nullptr; ctx->OMSetRenderTargets(1, &n, nullptr); }

        // SSR-only frame: the occlusion and blur stages have nothing to do, and
        // the caller's `aoSRV != whiteSRV` check must keep reporting "no AO".
        if (!aoWanted) return whiteSRV.Get();

        // ── Pass 2: SSAO ──────────────────────────────────────────────────────
        {
            ctx->OMSetRenderTargets(1, ssaoRTV.GetAddressOf(), nullptr);
            float clear[4] = {1,1,1,1};
            ctx->ClearRenderTargetView(ssaoRTV.Get(), clear);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(fsVS.Get(), nullptr, 0);
            ctx->PSSetShader(ssaoPS.Get(), nullptr, 0);
            ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
            ctx->RSSetState(fsRastState.Get());
            ctx->PSSetSamplers(0, 1, pointSampler.GetAddressOf());

            // Build and upload SSAO CB
            struct SSAOCBData {
                glm::mat4  proj;         // 64 bytes
                glm::vec4  noiseScale;   // 16 bytes
                glm::vec4  params;       // 16 bytes
                glm::vec4  kernel[32];   // 512 bytes = 608 total
            } cb{};
            cb.proj       = proj;
            cb.noiseScale = glm::vec4(float(w) / 4.0f, float(h) / 4.0f, 0, 0);
            cb.params     = glm::vec4(ssaoRadius, ssaoBias, ssaoIntensity, float(ssaoMethod));
            std::vector<glm::vec3> kernel = HE::BuildSSAOKernel(HE::kSsaoKernelSize);
            for (int i = 0; i < 32; ++i) cb.kernel[i] = glm::vec4(kernel[i], 0);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(ssaoCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                std::memcpy(mapped.pData, &cb, sizeof(cb));
                ctx->Unmap(ssaoCB.Get(), 0);
            }
            ctx->PSSetConstantBuffers(0, 1, ssaoCB.GetAddressOf());
            ID3D11ShaderResourceView* srvs[2] = { ssaoPosSRV.Get(), ssaoNoiseSRV.Get() };
            ctx->PSSetShaderResources(0, 2, srvs);
            ctx->Draw(3, 0);
            { ID3D11RenderTargetView* n = nullptr; ctx->OMSetRenderTargets(1, &n, nullptr); }
            ID3D11ShaderResourceView* nullSrvs[2] = {};
            ctx->PSSetShaderResources(0, 2, nullSrvs);
        }

        // ── Pass 3: Blur ──────────────────────────────────────────────────────
        {
            ctx->OMSetRenderTargets(1, ssaoBlurRTV.GetAddressOf(), nullptr);
            ctx->PSSetShader(ssaoBlurPS.Get(), nullptr, 0);
            // Upload blur texel size
            struct { glm::vec2 texel; glm::vec2 pad; } blurCb{};
            blurCb.texel = glm::vec2(1.0f / float(w), 1.0f / float(h));
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(ssaoBlurCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                std::memcpy(mapped.pData, &blurCb, sizeof(blurCb));
                ctx->Unmap(ssaoBlurCB.Get(), 0);
            }
            ctx->PSSetConstantBuffers(0, 1, ssaoBlurCB.GetAddressOf());
            ID3D11ShaderResourceView* srv = ssaoSRV.Get();
            ctx->PSSetShaderResources(0, 1, &srv);
            ctx->Draw(3, 0);
            { ID3D11RenderTargetView* n = nullptr; ctx->OMSetRenderTargets(1, &n, nullptr); }
            ID3D11ShaderResourceView* nullSrv = nullptr;
            ctx->PSSetShaderResources(0, 1, &nullSrv);
        }

        return ssaoBlurSRV.Get();
    }

    // ─── Reflection pre-pass pipeline (forward SSR, plan C2) ────────────────
    // One shader for every backend (MaterialShaderLibrary reflPrepassVertex /
    // reflPrepassFragment) so the encoding the trace decodes cannot drift.
    // Built lazily on the first SSR frame; a failure is remembered and SSR then
    // simply never runs.
    bool EnsureReflPrepassPipeline()
    {
#if !defined(HE_HAVE_SHADERC)
        return false;
#else
        if (reflPrepassReady)  return true;
        if (reflPrepassFailed) return false;
        reflPrepassFailed = true; // cleared only on full success below

        using Backend = HE::MaterialShaderLibrary::Backend;
        const HE::MaterialShaderLibrary::Compiled& vc = m_matShaderLib.reflPrepassVertex(Backend::HLSL);
        const HE::MaterialShaderLibrary::Compiled& fc = m_matShaderLib.reflPrepassFragment(Backend::HLSL);
        if (!vc.ok || !fc.ok || vc.source.empty() || fc.source.empty())
        {
            HE_LOG_WARN(RHI, "%s", "D3D11Renderer: reflection pre-pass cross-compile failed");
            return false;
        }
        ComPtr<ID3DBlob> vsb, psb, err;
        // SPIRV-Cross emits the GLSL-sourced entry point as `main`.
        if (FAILED(timedD3DCompile(vc.source.c_str(), vc.source.size(), "reflPrepassVS", nullptr, nullptr,
                              "main", "vs_5_0", 0, 0, &vsb, &err)))
        {
            HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: refl pre-pass VS compile failed: ")
                + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
            return false;
        }
        if (FAILED(timedD3DCompile(fc.source.c_str(), fc.source.size(), "reflPrepassPS", nullptr, nullptr,
                              "main", "ps_5_0", 0, 0, &psb, &err)))
        {
            HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: refl pre-pass PS compile failed: ")
                + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
            return false;
        }
        if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &reflPrepassVS)) ||
            FAILED(device->CreatePixelShader (psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &reflPrepassPS)))
            return false;
        // TEXCOORD0/1, not POSITION/NORMAL: the cross-compiler names GLSL vertex
        // inputs by location (see GetOrBuildMaterialShaders). Same interleaved
        // 32-byte pos/normal/uv buffer the scene meshes use; the UV is unread.
        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        if (FAILED(device->CreateInputLayout(layout, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(),
                                             &reflPrepassIL)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: refl pre-pass input layout creation failed");
            return false;
        }
        // The GPU cull's buckets (planCameraGpu): the model per instance; without it the camera stays on the CPU while SSR runs.
        const HE::MaterialShaderLibrary::Compiled& ic = m_matShaderLib.reflPrepassVertexInstanced(Backend::HLSL);
        const D3D11_INPUT_ELEMENT_DESC instLayout[] = {
            layout[0], layout[1],
            { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 7, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        ComPtr<ID3DBlob> ivsb;
        if (!ic.ok || FAILED(timedD3DCompile(ic.source.c_str(), ic.source.size(), "reflPrepassInstVS", nullptr, nullptr, "main", "vs_5_0", 0, 0, &ivsb, &err))
            || FAILED(device->CreateInputLayout(instLayout, 6, ivsb->GetBufferPointer(), ivsb->GetBufferSize(), &reflPrepassInstIL))
            || FAILED(device->CreateVertexShader(ivsb->GetBufferPointer(), ivsb->GetBufferSize(), nullptr, &reflPrepassVSInstanced)))
            HE_LOG_WARN(RHI, "%s", "D3D11Renderer: no instanced reflection pre-pass, the GPU cull leaves SSR frames to the CPU");
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = (static_cast<UINT>(sizeof(HE::MaterialShaderLibrary::ReflPrepassUniforms)) + 15u) & ~15u;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device->CreateBuffer(&bd, nullptr, &reflPrepassCB))) return false;
        }
        reflPrepassFailed = false;
        reflPrepassReady  = true;
        return true;
#endif
    }

    // ─── Forward screen-space reflections (plan C1/C3/C4) ───────────────────
    bool EnsureSSRPipelines()
    {
#if !defined(HE_HAVE_SHADERC)
        return false;
#else
        if (ssrReady)  return true;
        if (ssrFailed) return false;
        ssrFailed = true;
        if (!fsVS) return false; // the fullscreen VS lives with the PostFX resources

        using Backend = HE::MaterialShaderLibrary::Backend;
        const HE::MaterialShaderLibrary::Compiled& tc = m_matShaderLib.ssrTrace(Backend::HLSL);
        const HE::MaterialShaderLibrary::Compiled& bc = m_matShaderLib.ssrBlur(Backend::HLSL);
        if (!tc.ok || !bc.ok || tc.source.empty() || bc.source.empty())
        {
            HE_LOG_WARN(RHI, "%s", "D3D11Renderer: SSR shader cross-compile failed");
            return false;
        }
        auto makePS = [&](const std::string& src, const char* name,
                          ComPtr<ID3D11PixelShader>& out) -> bool {
            ComPtr<ID3DBlob> blob, err;
            if (FAILED(timedD3DCompile(src.c_str(), src.size(), name, nullptr, nullptr,
                                  "main", "ps_5_0", 0, 0, &blob, &err)))
            {
                // A log line holds 512 bytes and fxc lists its warnings first:
                // start at the first error, or the warnings push it off the end
                // (the trace's X3511 stayed invisible behind three X3570s).
                std::string msg = err ? static_cast<const char*>(err->GetBufferPointer()) : "";
                if (const size_t e = msg.find("error X"); e != std::string::npos)
                {
                    const size_t ls = msg.rfind('\n', e);
                    msg.erase(0, ls == std::string::npos ? 0 : ls + 1);
                }
                HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: SSR ") + name
                    + " compile failed: " + msg).c_str());
                return false;
            }
            return SUCCEEDED(device->CreatePixelShader(blob->GetBufferPointer(),
                                                       blob->GetBufferSize(), nullptr, &out));
        };
        if (!makePS(tc.source, "ssrTracePS", ssrTracePS)) return false;
        if (!makePS(bc.source, "ssrBlurPS",  ssrBlurPS))  return false;

        auto makeCB = [&](size_t bytes, ComPtr<ID3D11Buffer>& out) -> bool {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (static_cast<UINT>(bytes) + 15u) & ~15u;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &out));
        };
        if (!makeCB(sizeof(HE::MaterialShaderLibrary::SSRTraceUniforms), ssrTraceCB)) return false;
        if (!makeCB(sizeof(HE::MaterialShaderLibrary::SSRBlurUniforms),  ssrBlurCB))  return false;

        // CLAMP, not the SSAO noise sampler's WRAP: a ray that walks off the
        // screen must fetch the edge texel, not the opposite edge — wrapping
        // turns an off-screen miss into a confident hit somewhere else entirely.
        {
            D3D11_SAMPLER_DESC sd{};
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            if (FAILED(device->CreateSamplerState(&sd, &ssrPointClamp))) return false;
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            if (FAILED(device->CreateSamplerState(&sd, &ssrLinearClamp))) return false;
        }
        ssrFailed = false;
        ssrReady  = true;
        HE_LOG_INFO(RHI, "%s", "D3D11Renderer: screen-space reflection pipeline created");
        return true;
#endif
    }

    void destroySSRTargets()
    {
        for (int i = 0; i < 2; ++i)
        {
            ssrHistRadRTV[i].Reset(); ssrHistRadSRV[i].Reset(); ssrHistRadTex[i].Reset();
            ssrHistPosRTV[i].Reset(); ssrHistPosSRV[i].Reset(); ssrHistPosTex[i].Reset();
        }
        ssrPingRTV.Reset(); ssrPingSRV.Reset(); ssrPingTex.Reset();
        ssrReflRTV.Reset(); ssrReflSRV.Reset(); ssrReflTex.Reset();
        ssrW = ssrH = 0;
        ssrHistValid = false;
    }

    // Half-resolution RGBA16F ping-pong, the same set Metal's EnsureSSRTarget
    // and GL's EnsureSSRTargets build. NOT the colour history — that one lives
    // with the HDR target and outlives a resize of these.
    bool createSSRTargets(int w, int h)
    {
        if (ssrHistRadRTV[0] && w == ssrW && h == ssrH) return true;
        destroySSRTargets();
        auto makeRT = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& t,
                          ComPtr<ID3D11RenderTargetView>& rtv,
                          ComPtr<ID3D11ShaderResourceView>& srv) -> bool {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = (UINT)w; td.Height = (UINT)h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &t))) return false;
            device->CreateRenderTargetView(t.Get(), nullptr, &rtv);
            device->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return rtv && srv;
        };
        bool ok = true;
        for (int i = 0; i < 2; ++i)
        {
            ok &= makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, ssrHistRadTex[i], ssrHistRadRTV[i], ssrHistRadSRV[i]);
            ok &= makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, ssrHistPosTex[i], ssrHistPosRTV[i], ssrHistPosSRV[i]);
        }
        ok &= makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, ssrPingTex, ssrPingRTV, ssrPingSRV);
        ok &= makeRT(DXGI_FORMAT_R16G16B16A16_FLOAT, ssrReflTex, ssrReflRTV, ssrReflSRV);
        if (!ok)
        {
            destroySSRTargets();
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: SSR target creation failed");
            return false;
        }
        ssrW = w; ssrH = h;
        // Frame 1 has no history: the pair is undefined until the trace has
        // written it once, so the blend factor stays 0 until then.
        ssrHistIdx   = 0;
        ssrHistValid = false;
        return true;
    }

    // Full-res copy of the finished HDR frame (opaque + sky + transparency),
    // taken at the end of the scene pass. NEXT frame's trace reprojects its hits
    // into it — the one frame of content lag is the accepted forward trade.
    void captureSSRColorHistory()
    {
        if (!ssrColorHistTex || !hdrTex) return;
        context->CopyResource(ssrColorHistTex.Get(), hdrTex.Get());
        ssrColorHistValid = true;
    }

    // Trace + blur chain. Returns the SRV the scene shader samples as uSSRFwd,
    // or null when SSR could not run this frame. The caller has already put the
    // scene render target aside; this leaves nothing bound.
    ID3D11ShaderResourceView* RenderForwardSSR(ID3D11DeviceContext* ctx, int pw, int ph,
                                               const glm::mat4& viewProj, const glm::mat4& view)
    {
#if !defined(HE_HAVE_SHADERC)
        (void)ctx; (void)pw; (void)ph; (void)viewProj; (void)view;
        return nullptr;
#else
        if (!ssrReady || !reflAttrSRV || !reflNdcSRV) return nullptr;
        if (!ssrColorHistSRV || !ssrColorHistValid)   return nullptr; // frame 1 seeds the copy
        const int tw = std::max(1, pw / 2), th = std::max(1, ph / 2);
        if (!createSSRTargets(tw, th)) return nullptr;

        const glm::vec3 camFwd = -glm::normalize(glm::vec3(glm::inverse(view)[2]));
        const int curIdx  = ssrHistIdx;
        const int prevIdx = 1 - curIdx;

        D3D11_VIEWPORT vp{}; vp.Width = float(tw); vp.Height = float(th); vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(fsVS.Get(), nullptr, 0);
        ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
        ctx->RSSetState(fsRastState.Get());
        // The trace blends against its own history INSIDE the shader; a blend
        // state left over from the transparent pass would blend it twice.
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);

        // ── 1. Trace (MRT: blended radiance + receiver position) ────────────
        {
            const bool temporal = ssrQuality >= 2;
            float hist = 0.0f;
            if (temporal && ssrHistValid)
            {
                // Camera-motion damping, the same measure Metal and GL take: a
                // moved view means the un-reprojected reflection CONTENT is stale.
                float delta = 0.0f;
                for (int c = 0; c < 4; ++c)
                    for (int r = 0; r < 4; ++r)
                        delta = std::max(delta, std::abs(viewProj[c][r] - ssrPrevViewProj[c][r]));
                hist = delta > 1e-5f ? 0.55f : 0.85f;
            }
            ssrFrameSeed += 1.0f;

            HE::MaterialShaderLibrary::SSRTraceUniforms tu;
            const glm::mat4 ivp = glm::inverse(viewProj);
            std::memcpy(tu.viewProj,     glm::value_ptr(viewProj),        16 * sizeof(float));
            std::memcpy(tu.invViewProj,  glm::value_ptr(ivp),             16 * sizeof(float));
            std::memcpy(tu.prevViewProj, glm::value_ptr(ssrPrevViewProj), 16 * sizeof(float));
            tu.cfg2[0] = ssrFrameSeed;
            tu.cfg2[1] = hist;
            tu.cfg2[2] = 1.0f; // forward: colour from the previous frame's copy
            tu.cfg2[3] = temporal ? 1.0f : 0.0f;
            tu.camPos[0] = m_renderWorld.camera.position.x;
            tu.camPos[1] = m_renderWorld.camera.position.y;
            tu.camPos[2] = m_renderWorld.camera.position.z;
            tu.camFwd[0] = camFwd.x; tu.camFwd[1] = camFwd.y; tu.camFwd[2] = camFwd.z;
            tu.cfg[0] = ssrMaxDistance;
            tu.cfg[1] = ssrThickness;
            tu.cfg[2] = ssrMaxRoughness;
            tu.cfg[3] = static_cast<float>(ssrQuality <= 0 ? 16 : ssrQuality == 1 ? 32 : 64);
            // D3D conventions, identical to Metal's and to what the decal pass
            // already derives (docs/ssr-cross-backend-plan.md §1.4):
            // SV_Position.y counts from the TOP while NDC y points up → sign -1;
            // depth is 0..1 in both the texture and NDC → scale 1, bias 0.
            tu.conv[0] = -1.0f;
            tu.conv[1] =  1.0f;
            tu.conv[2] =  0.0f;
            tu.conv[3] =  0.1f;
            tu.vp[0] = static_cast<float>(tw);
            tu.vp[1] = static_cast<float>(th);
            D3D11_MAPPED_SUBRESOURCE md{};
            if (SUCCEEDED(ctx->Map(ssrTraceCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &md)))
            {
                std::memcpy(md.pData, &tu, sizeof(tu));
                ctx->Unmap(ssrTraceCB.Get(), 0);
            }
            // Render targets FIRST, resources second — the previous frame's
            // history pair is bound as SRVs here and as RTVs next frame, and
            // D3D11 resolves that overlap by silently unbinding one of them.
            ID3D11RenderTargetView* rtvs[2] = { ssrHistRadRTV[curIdx].Get(),
                                                ssrHistPosRTV[curIdx].Get() };
            ctx->OMSetRenderTargets(2, rtvs, nullptr);
            ctx->PSSetShader(ssrTracePS.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(12, 1, ssrTraceCB.GetAddressOf()); // b12 HeSSRTrace
            ID3D11ShaderResourceView* srvs[6] = {
                ssrColorHistSRV.Get(),      // t8  heSceneColor (prev frame HDR)
                reflAttrSRV.Get(),          // t9  heGB1
                nullptr,                    // t10 unused by the trace
                reflNdcSRV.Get(),           // t11 heGBDepth
                ssrHistRadSRV[prevIdx].Get(),// t12 heSSRHistRad
                ssrHistPosSRV[prevIdx].Get()};//t13 heSSRHistPos
            ctx->PSSetShaderResources(8, 6, srvs);
            // The radiance history is point-sampled from the temporal tier
            // upward; at quality 0 the very same texture is what the scene
            // shader upsamples to full screen, and POINT would show there as
            // half-res stair-steps in the mirror. GB1, the depth and the
            // receiver positions are ALWAYS point — a lerped oct normal or a
            // lerped NDC depth decodes to nonsense at every silhouette.
            ID3D11SamplerState* histSamp = ssrQuality >= 2 ? ssrPointClamp.Get()
                                                           : ssrLinearClamp.Get();
            ID3D11SamplerState* samps[6] = {
                ssrLinearClamp.Get(), ssrPointClamp.Get(), ssrPointClamp.Get(),
                ssrPointClamp.Get(),  histSamp,            ssrPointClamp.Get() };
            ctx->PSSetSamplers(8, 6, samps);
            ctx->Draw(3, 0);
            ++counters.draws;

            ID3D11RenderTargetView* nulls[2] = { nullptr, nullptr };
            ctx->OMSetRenderTargets(2, nulls, nullptr);
            ssrHistIdx      = prevIdx;
            ssrHistValid    = true;
            ssrPrevViewProj = viewProj;
        }

        ID3D11ShaderResourceView* result = ssrHistRadSRV[curIdx].Get();

        // ── 2. Blur chain — the same tier policy as Metal's forward variant.
        // No wide / roughness-mix stage: the forward path has none there either
        // (that shader serves the GI reflections), and the pre-pass carries no
        // roughness, so there would be nothing to lerp against.
        if (ssrQuality >= 1)
        {
            ctx->PSSetShader(ssrBlurPS.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(12, 1, ssrBlurCB.GetAddressOf()); // b12 HeSSRBlur
            ctx->PSSetSamplers(8, 1, ssrLinearClamp.GetAddressOf());    // s8 heSSRIn
            auto blurPass = [&](ID3D11ShaderResourceView* src, ID3D11RenderTargetView* dst,
                                float dx, float dy)
            {
                HE::MaterialShaderLibrary::SSRBlurUniforms bu;
                bu.dir[0] = dx;
                bu.dir[1] = dy;
                bu.dir[2] = 1.0f / static_cast<float>(tw);
                bu.dir[3] = 1.0f / static_cast<float>(th);
                D3D11_MAPPED_SUBRESOURCE bm{};
                if (SUCCEEDED(ctx->Map(ssrBlurCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &bm)))
                {
                    std::memcpy(bm.pData, &bu, sizeof(bu));
                    ctx->Unmap(ssrBlurCB.Get(), 0);
                }
                // Target on, THEN the source — the chain reads what it wrote one
                // step earlier, so the order is what keeps the ping-pong legal.
                ctx->OMSetRenderTargets(1, &dst, nullptr);
                ctx->PSSetShaderResources(8, 1, &src);
                ctx->Draw(3, 0);
                ++counters.draws;
                ID3D11RenderTargetView* n = nullptr;
                ctx->OMSetRenderTargets(1, &n, nullptr);
                ID3D11ShaderResourceView* ns = nullptr;
                ctx->PSSetShaderResources(8, 1, &ns);
            };
            const float sx = 1.0f / static_cast<float>(tw);
            const float sy = 1.0f / static_cast<float>(th);
            blurPass(result,           ssrPingRTV.Get(), sx,   0.0f);
            blurPass(ssrPingSRV.Get(), ssrReflRTV.Get(), 0.0f, sy);
            if (ssrQuality == 1)
            {
                blurPass(ssrReflSRV.Get(), ssrPingRTV.Get(), sx,   0.0f);
                blurPass(ssrPingSRV.Get(), ssrReflRTV.Get(), 0.0f, sy);
            }
            result = ssrReflSRV.Get();
        }

        // Leave the pass's whole register block clear: `result` goes back on as
        // t16 for the scene shader, and t8..t13 must not still name a texture
        // that becomes a render target again next frame.
        ID3D11ShaderResourceView* nulls6[6] = {};
        ctx->PSSetShaderResources(8, 6, nulls6);
        D3D11_VIEWPORT full{}; full.Width = float(pw); full.Height = float(ph); full.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &full);
        return result;
#endif
    }

    // ─── Ray-traced GI (software BVH) — D3D11 port of the GL-4.3 compute GI ──
    // CPU-built per-mesh BLASes (HE::GiBvh, unit-tested in test_gi_bvh.cpp)
    // concatenated into structured buffers + a flat per-frame instance array;
    // compute shadow rays + DDGI probe gather, temporal + blur as fullscreen
    // pixel passes. Mirrors OpenGLRenderer's kGi* stages 1:1.
    using GIBlasRange = HE::GiBlasRange;
    struct GIInstanceGpu // must match the HLSL GiInst layout (raw structured buffer)
    {
        glm::mat4 invTransform;
        glm::vec4 baseColor;
        // emissiveRG / emissiveB: the hit's emissive as packed halves (r,g and b,0) for the GI-reflection
        // kernel — the former pad words, so the struct stays 96 bytes (same as D3D12). Only filled in
        // giReflInstancesCpu, the reflection-only copy; giInstancesCpu (shadow/probe) keeps obj.baseColor.
        int32_t   nodeOffset = 0, triOffset = 0, emissiveRG = 0, emissiveB = 0;
    };
    // Painted / auto landscape for the reflection kernel — HE::GiLandscape (GiLandscape.h); the HLSL's GiLand,
    // 224 bytes (kGiReflCSHLSL, shared with D3D12). Same contract and cap (HE::kGiMaxLandscapes) as the GL and
    // Metal paths. rvtA/rvtB stay zero here (D3D11 does not build the RVT table — Thema "GI-Reflexionen auf
    // Windows nachziehen", step 3 ports D3D12/Vulkan only); kept only so this mirror's byte layout matches the
    // shared HLSL text D3D11 also compiles, not read by this backend's draws.
    struct GILandGpu
    {
        glm::mat4 worldToLocal{1.0f};
        glm::vec4 cfg{0.0f};   // xy = 1/size, z = uvTiling, w = layer count (< 0 = auto)
        glm::vec4 layer[4]{};
        glm::vec4 autoWet{0.0f}, autoSlope{0.0f}, autoSnow{0.0f};
        glm::vec4 rvtA{0.0f}, rvtB{0.0f};
    };
    static_assert(sizeof(GILandGpu) == 224, "HLSL GiLand is 224 bytes");
    static constexpr int   kGIProbeOctSize     = 8;

    bool  giSupported          = true;  // FL 11.0 guarantees CS 5.0; compile failure clears it
    bool  giEnabled            = false;
    bool  giPipelinesBuilt     = false;
    float giIndirectIntensity  = 1.0f;
    float giLightRadius        = 0.5f;  // degrees, shadow-ray cone
    int   giShadowRays         = 2;     // sun rays per pixel (GISettings::shadowRays)
    float giShadowHistoryWeight      = 0.9f;  // temporal history weight of the shadow mask
    bool  giShadowFilter       = true;  // edge-aware a-trous on the mask (false = unfiltered copy)
    int   giProbeBudgetPerFrame = 256;

    ComPtr<ID3D11VertexShader>  giGBufVS;
    ComPtr<ID3D11VertexShader>  giGBufVSInstanced; // GiGBufVSInstanced: {mvp, model} per instance at t3
    ComPtr<ID3D11PixelShader>   giGBufPS;
    ComPtr<ID3D11ComputeShader> giShadowCS;
    ComPtr<ID3D11ComputeShader> giProbeCS;
    ComPtr<ID3D11PixelShader>   giTemporalPS;
    ComPtr<ID3D11PixelShader>   giAtrousPS;
    ComPtr<ID3D11Buffer>        giShadowCB, giCountCB, giTemporalCB, giAtrousCB, giProbeCB;
    ComPtr<ID3D11SamplerState>  giLinearClamp;

    HE::GiBlasStore                giBlas;   // per-mesh BLASes, concatenated (GiBlasStore.h)
    std::vector<GIInstanceGpu>     giInstancesCpu;
    std::vector<GIInstanceGpu>     giReflInstancesCpu;   // same order; graph-material colour folded in (reflections only)
    int  giInstanceCount = 0;
    // The landscape's height field for the shadow kernel (kGiHeightfieldHLSL): with it, the shadow kernel's
    // instance list leaves the terrain chunks out and the field answers for them. HE_GI_HEIGHTFIELD=0 = off.
    ComPtr<ID3D11Texture2D>          giHfTex;
    ComPtr<ID3D11ShaderResourceView> giHfSRV;
    ComPtr<ID3D11Buffer>             giHfCB;
    uint64_t giHfVersion = 0, giHfKey = ~0ull;
    int      giHfTopLevel = 0;
    float    giHfMaxH = 0.0f;
    bool     giHfActive = false;
    std::vector<GIInstanceGpu>       giShadowInstancesCpu;   // the sun-shadow kernel's list (shadowFilter)
    int  giShadowInstanceCount = 0;
    ComPtr<ID3D11Buffer>             giShadowInstanceSB;
    ComPtr<ID3D11ShaderResourceView> giShadowInstanceSRV;
    ComPtr<ID3D11Buffer>             giNodeSB, giTriSB, giInstanceSB, giReflInstanceSB, giLandSB;
    ComPtr<ID3D11ShaderResourceView> giNodeSRV, giTriSRV, giInstanceSRV, giReflInstanceSRV, giLandSRV;
    ID3D11ShaderResourceView*        giLandWeightSRV[4] = {};   // the table's weightmaps (owned by graphTexCache), this frame
    size_t giNodeCap = 0, giTriCap = 0;   // node/tri buffer capacities in elements

    int giShadowW = 0, giShadowH = 0;
    ComPtr<ID3D11Texture2D> giGBufPosTex, giGBufNormTex, giGBufDepth, giRawTex,
                            giHistTex[2], giResultTex, giFilterTmpTex;
    ComPtr<ID3D11RenderTargetView>    giGBufPosRTV, giGBufNormRTV, giHistRTV[2], giResultRTV, giFilterTmpRTV;
    ComPtr<ID3D11DepthStencilView>    giGBufDSV;
    ComPtr<ID3D11ShaderResourceView>  giGBufPosSRV, giGBufNormSRV, giRawSRV,
                                      giHistSRV[2], giResultSRV, giFilterTmpSRV; // tmp: between the a-trous iterations
    ComPtr<ID3D11UnorderedAccessView> giRawUAV;
    ComPtr<ID3D11Texture2D>           giLocalMaskTex; // RGBA16F per-pixel local-light visibility
    ComPtr<ID3D11ShaderResourceView>  giLocalMaskSRV;
    ComPtr<ID3D11UnorderedAccessView> giLocalMaskUAV;
    int       giHistIdx     = 0;
    bool      giHistValid   = false;
    glm::mat4 giPrevViewProj{ 1.0f };
    float     giFrameSeed   = 0.0f;

    glm::vec3  giGridOrigin{ 0.0f };
    glm::ivec3 giGridCounts{ 0 };
    float giProbeSpacing = HE::kGIProbeMinSpacing; // metres; grows with the scene (GIProbeGrid.h)
    int  giProbeCount = 0, giProbesPerRow = 0, giProbeCursor = 0;
    bool giProbeGridBuilt = false;
    HE::GIProbeGridTracker giGridTrack; // when to re-check the fit (GIProbeGrid.h)
    ComPtr<ID3D11Texture2D>           giIrrTex, giVisTex, giIrrPrevTex, giVisPrevTex;
    ComPtr<ID3D11ShaderResourceView>  giIrrSRV, giVisSRV, giIrrPrevSRV, giVisPrevSRV;
    ComPtr<ID3D11UnorderedAccessView> giIrrUAV, giVisUAV;

    // ── GI reflections (GIReflectionSettings, pushed by SetGIReflectionSettings) ──
    bool  giReflEnabled        = false;
    float giReflIntensity      = 1.0f;
    float giReflMaxRoughness   = 0.6f;
    float giReflMaxDistance    = 200.0f;
    int   giReflQuality        = 1;
    bool  giReflBlurEnabled    = true;
    bool  giReflPipesTried     = false;  // one compile attempt per session
    bool  giReflReady          = false;  // giReflSRV holds this frame's result
    float giReflFrameSeed      = 0.0f;
    ComPtr<ID3D11ComputeShader> giReflCS;      // GiReflCS, giComputeRS-equivalent bind set
    ComPtr<ID3D11PixelShader>   giReflBlurPS;  // fullscreen RGBA16F
    ComPtr<ID3D11PixelShader>   giReflMixPS;   // fullscreen RGBA16F
    ComPtr<ID3D11Buffer>        giReflCB;      // GiReflCB, b0 of GiReflCS
    ComPtr<ID3D11Buffer>        giReflBlurCB;  // b0 of the blur PS
    ComPtr<ID3D11Buffer>        giReflMixCB;   // b0 of the mix PS
    ComPtr<ID3D11Texture2D>           giReflRawTex, giReflPingTex, giReflBlurTex, giReflTex;
    ComPtr<ID3D11ShaderResourceView>  giReflRawSRV, giReflPingSRV, giReflBlurSRV, giReflSRV;
    ComPtr<ID3D11RenderTargetView>    giReflPingRTV, giReflBlurRTV, giReflRTV;
    ComPtr<ID3D11UnorderedAccessView> giReflRawUAV;
    int giReflW = 0, giReflH = 0;

    HE::GiBvhRefitCache giBvhCache;   // a re-stitched / sculpted mesh refits its tree instead of rebuilding it
    HE::GiBvh BuildGIBvh(ContentManager* cm, const HE::UUID& meshId)
    {
        HE_PROFILE_SCOPE_N("D3D11::GiBuildBlas");
        HE::GiBvh bvh;
        if (!cm) return bvh;
        const StaticMeshAsset* asset = cm->getStaticMesh(meshId);
        if (!asset || asset->indices.empty()) return bvh;
        meshStreamCounters().blasBuilds.fetch_add(1, std::memory_order_relaxed);
        meshStreamCounters().blasTris.fetch_add(asset->indices.size() / 3, std::memory_order_relaxed);

        // Same two layouts resolveMesh uploads: cooked = interleaved 8-float
        // (position at offset 0), loose = tightly packed 3-float positions.
        if (asset->cooked && !asset->interleaved.empty())
            bvh = giBvhCache.build(meshId, asset->interleaved.data(), asset->vertexCount, 8,
                                 asset->indices.data(), asset->indices.size());
        else if (!asset->vertices.empty())
            bvh = giBvhCache.build(meshId, asset->vertices.data(), asset->vertices.size() / 3, 3,
                                 asset->indices.data(), asset->indices.size());
        return bvh;
    }

    // One of the store's two arrays into its structured buffer (`cap`
    // elements, DEFAULT usage). Between rewrites only the tail [from, n) is
    // new: UpdateSubresource of just that byte range. A rewrite (compaction
    // moved every range) or growth makes a fresh buffer with headroom; the
    // runtime keeps the old one alive for work already submitted.
    template <class T>
    void uploadGiBlasSB(ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv,
                        size_t& cap, const std::vector<T>& src, size_t from)
    {
        const size_t n = src.size();
        if (n == 0) return; // no instance points into it
        if (!buf || !srv || from == 0 || n > cap)
        {
            buf.Reset(); srv.Reset();
            cap = n + n / 2;
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth           = static_cast<UINT>(cap * sizeof(T));
            bd.Usage               = D3D11_USAGE_DEFAULT;
            bd.BindFlags           = D3D11_BIND_SHADER_RESOURCE;
            bd.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            bd.StructureByteStride = sizeof(T);
            if (FAILED(device->CreateBuffer(&bd, nullptr, &buf))) { buf.Reset(); cap = 0; return; }
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format              = DXGI_FORMAT_UNKNOWN; // required for structured SRVs
            sd.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
            sd.Buffer.FirstElement = 0;
            sd.Buffer.NumElements  = static_cast<UINT>(cap);
            if (FAILED(device->CreateShaderResourceView(buf.Get(), &sd, &srv))) { buf.Reset(); cap = 0; return; }
            from = 0;
        }
        const D3D11_BOX box{ static_cast<UINT>(from * sizeof(T)), 0, 0,
                             static_cast<UINT>(n * sizeof(T)), 1, 1 };
        if (box.right > box.left)
            context->UpdateSubresource(buf.Get(), 0, &box, src.data() + from, 0, 0);
    }

    // Upload the height field (R32_FLOAT, a conservative max pyramid in the mips) when it is new or rebuilt.
    // Returns false when it cannot be used (the shadow kernel then keeps the chunk meshes).
    bool ensureGiHeightfield(const GiHeightfield& hf)
    {
        HE_PROFILE_SCOPE_N("D3D11::GiHeightfield");
        if (!hf.data || hf.res < 8 || hf.data->size() < size_t(hf.res) * hf.res) return false;
        if (giHfTex && giHfVersion == hf.version && giHfKey == hf.key) return true;
        const HE::GiHeightPyramid pyr = HE::BuildGiHeightPyramid(hf);   // GiHeightfield.h
        if (pyr.levels.empty()) return false;
        const int res = static_cast<int>(hf.res);
        const std::vector<std::vector<float>>& lv = pyr.levels;
        const std::vector<int>& dim = pyr.dims;
        const float maxH = pyr.maxHeight;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = static_cast<UINT>(res);
        td.MipLevels = static_cast<UINT>(lv.size()); td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::vector<D3D11_SUBRESOURCE_DATA> init(lv.size());
        for (size_t k = 0; k < lv.size(); ++k)
        { init[k].pSysMem = lv[k].data(); init[k].SysMemPitch = static_cast<UINT>(dim[k] * sizeof(float)); }
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(device->CreateTexture2D(&td, init.data(), &tex)) ||
            FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv)))
            return false;
        giHfTex = tex; giHfSRV = srv;
        giHfVersion = hf.version; giHfKey = hf.key;
        giHfTopLevel = static_cast<int>(lv.size()) - 1;
        giHfMaxH = maxH;
        if (!giHfCB)
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = 96; bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device->CreateBuffer(&bd, nullptr, &giHfCB))) { giHfTex.Reset(); giHfSRV.Reset(); return false; }
        }
        HE_LOG_INFO(RHI, "D3D11Renderer: GI height field %dx%d, %zu mips, max height %.2f", res, res, lv.size(), maxH);
        return true;
    }

    void updateGiAccel(ContentManager* cm, const RenderWorld& rw)
    {
        HE_PROFILE_SCOPE_N("D3D11::GiUpdateAccel");
        giInstanceCount = 0;
        // GI reflections (Thema 191 step 2) run with the diffuse GI off: they
        // trace the same accel structure, so it must be built whenever either
        // switch is on (mirrors D3D12's updateGiAccel).
        if (!(giEnabled || giReflEnabled) || !giSupported) return;

        // Before any instance reads an offset: a compaction moves the ranges.
        if (giBlas.compactIfWasteful())
            HE_LOG_INFO(RHI, "D3D11Renderer: GI BLAS store compacted (%zu meshes, %zu triangles)",
                        giBlas.entries(), giBlas.tris().size());

        // Same caster filter as the shadow pass: castsShadow only, thinned by distance (GiCasterRange.h) —
        // rays go in arbitrary directions, an off-screen caster still occludes.
        giInstancesCpu.clear();
        giReflInstancesCpu.clear();
        // Landscape table for the reflection kernel: an entry (and its weightmap) per terrain the extractor found,
        // so a hit reads the paint / the slope and height instead of one flat colour for the whole terrain.
        // `landRemap` maps the extractor's index to the table's (-1 = left out: over the cap, or its weightmap is
        // not resident yet; it keeps the flat colour).
        std::vector<GILandGpu> lands;
        std::vector<int>       landRemap(rw.landscapes.size(), -1);
        for (ID3D11ShaderResourceView*& v : giLandWeightSRV) v = nullptr;
        if (giReflEnabled)
            for (size_t i = 0; i < rw.landscapes.size(); ++i)
            {
                if (static_cast<int>(lands.size()) >= HE::kGiMaxLandscapes) break;
                const HE::GiLandscape& ls = rw.landscapes[i];
                const bool autoLand = ls.layerCount == HE::kGiLandAuto;
                ID3D11ShaderResourceView* wm = dummyTexture.Get();   // an auto entry has no weightmap: never sampled
                if (!autoLand)
                {
                    wm = resolveGraphTexture(ls.weightmapId, {}, cm);
                    if (!wm) continue;
                }
                GILandGpu g;
                g.worldToLocal = ls.worldToLocal;
                g.cfg = glm::vec4(ls.invSize.x, ls.invSize.y, ls.uvTiling, static_cast<float>(ls.layerCount));
                for (int k = 0; k < 4; ++k) g.layer[k] = ls.layerColor[k];
                g.autoWet   = ls.autoWet;
                g.autoSlope = ls.autoSlope;
                g.autoSnow  = ls.autoSnow;
                landRemap[i] = static_cast<int>(lands.size());
                giLandWeightSRV[lands.size()] = wm;
                lands.push_back(g);
            }
        auto resolveRange = [&](const HE::UUID& id) -> GIBlasRange
        {
            if (const GIBlasRange* r = giBlas.find(id)) return *r;
            return giBlas.add(id, BuildGIBvh(cm, id));
        };
        // HE_GI_LOG_INSTANCES=N: same one-shot instance-colour log as Vulkan's.
        static const int s_giLogAt = [] {
            const char* v = std::getenv("HE_GI_LOG_INSTANCES");
            return v && *v ? std::atoi(v) : 0;
        }();
        static int s_giLogCall = 0;
        const bool logInst = s_giLogAt > 0 && ++s_giLogCall == s_giLogAt;
        const HE::GiCasterFilter casterFilter = HE::GiCasterFilter::For(rw, giReflEnabled);   // GiCasterRange.h
        // The sun-shadow kernel has its own instance list, so it is thinned by distance even while reflections
        // keep the far scene in the list the probes and mirrors walk.
        const HE::GiCasterFilter shadowFilter = HE::GiCasterFilter::For(rw, false);
        static const bool s_hfOn = [] { const char* v = std::getenv("HE_GI_HEIGHTFIELD"); return !(v && v[0] == '0'); }();
        const GiHeightfield* gHf = (s_hfOn && rw.heightfields.size() == 1) ? &rw.heightfields[0] : nullptr;
        giHfActive = gHf && ensureGiHeightfield(*gHf);
        giShadowInstancesCpu.clear();
        for (const RenderObject& obj : rw.objects)
        {
            // A foliage cluster is one plant's transform with a whole bucket's box: not a GI occluder.
            if (!obj.castsShadow || obj.isCluster() || !(casterFilter.keeps(obj) || shadowFilter.keeps(obj))) continue;
            // Default-cube fallback — entities without a resolvable mesh RENDER
            // as the default cube, so they must occlude as one too.
            GIBlasRange range = resolveRange(obj.meshAssetId);
            if (!range.valid) range = resolveRange(HE::kDefaultCubeMeshId);
            if (!range.valid) continue;
            GIInstanceGpu inst;
            inst.invTransform = glm::inverse(obj.transform);
            inst.baseColor    = glm::vec4(obj.baseColor, 1.0f);
            inst.nodeOffset   = range.nodeOffset;
            inst.triOffset    = range.triOffset;
            if (casterFilter.keeps(obj)) giInstancesCpu.push_back(inst);
            if (shadowFilter.keeps(obj)) giShadowInstancesCpu.push_back(inst);
            if (!casterFilter.keeps(obj)) continue;
            if (giReflEnabled)
            {
                // The shared per-instance surface (HE::giInstanceSurface): a graph material's folded
                // BaseColor / Emissive (an auto landscape's ground colour) instead of the mesh's own colour,
                // which is plain white for every material and made each of them reflect white. Reflection
                // buffer only: giInstancesCpu keeps obj.baseColor, so the GI-only image does not change
                // when reflections are toggled (as on D3D12 and Vulkan).
                const HE::GiInstanceSurface surf = HE::giInstanceSurface(obj, cm, &rw.landscapes);
                GIInstanceGpu reflInst = inst;
                // .a = the landscape table index + 1 (0 = none); the kernel never reads it as an alpha.
                const int landSlot = (obj.landscapeIndex >= 0 && obj.landscapeIndex < static_cast<int32_t>(landRemap.size()))
                                         ? landRemap[static_cast<size_t>(obj.landscapeIndex)] : -1;
                reflInst.baseColor  = glm::vec4(surf.albedo, static_cast<float>(landSlot + 1));
                reflInst.emissiveRG = static_cast<int32_t>(glm::packHalf2x16(glm::vec2(surf.emissive.r, surf.emissive.g)));
                reflInst.emissiveB  = static_cast<int32_t>(glm::packHalf2x16(glm::vec2(surf.emissive.b, 0.0f)));
                giReflInstancesCpu.push_back(reflInst);
            }
            if (logInst)
                HE_LOG_INFO(RHI, "D3D11Renderer: GI instance %zu pos (%.2f, %.2f, %.2f) mat %016llx "
                            "baseColor (%.3f, %.3f, %.3f)", giInstancesCpu.size() - 1,
                            obj.transform[3].x, obj.transform[3].y, obj.transform[3].z,
                            static_cast<unsigned long long>(obj.materialAssetId.lo),
                            inst.baseColor.r, inst.baseColor.g, inst.baseColor.b);
        }
        giInstanceCount = static_cast<int>(giInstancesCpu.size());
        meshStreamCounters().giInstances.store(static_cast<uint32_t>(giInstanceCount), std::memory_order_relaxed);
        if (giInstanceCount == 0) return;

        auto makeSB = [&](const void* data, UINT count, UINT strideBytes,
                          ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv)
        {
            buf.Reset(); srv.Reset();
            if (count == 0) return;
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth           = count * strideBytes;
            bd.Usage               = D3D11_USAGE_IMMUTABLE;
            bd.BindFlags           = D3D11_BIND_SHADER_RESOURCE;
            bd.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            bd.StructureByteStride = strideBytes;
            D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = data;
            if (FAILED(device->CreateBuffer(&bd, &init, &buf))) return;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format              = DXGI_FORMAT_UNKNOWN; // required for structured SRVs
            sd.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
            sd.Buffer.FirstElement = 0;
            sd.Buffer.NumElements  = count;
            device->CreateShaderResourceView(buf.Get(), &sd, &srv);
        };
        // Nodes/tris only when a BLAS was appended (or a compaction moved them),
        // see uploadGiBlasSB; instances every frame (transforms move; counts are
        // small → IMMUTABLE re-create is fine).
        if (giBlas.dirty())
        {
            HE_PROFILE_SCOPE_N("D3D11::GiUploadBlas");
            uploadGiBlasSB(giNodeSB, giNodeSRV, giNodeCap, giBlas.nodes(), giBlas.uploadFromNodes());
            uploadGiBlasSB(giTriSB,  giTriSRV,  giTriCap,  giBlas.tris(),  giBlas.uploadFromTris());
            giBlas.markUploaded();
        }
        makeSB(giInstancesCpu.data(), static_cast<UINT>(giInstancesCpu.size()),
               sizeof(GIInstanceGpu), giInstanceSB, giInstanceSRV);
        if (giShadowInstancesCpu.size() != giInstancesCpu.size())
        {
            // Never an empty buffer; the count says how many are real.
            const GIInstanceGpu dummy{};
            giShadowInstanceCount = static_cast<int>(giShadowInstancesCpu.size());
            makeSB(giShadowInstancesCpu.empty() ? &dummy : giShadowInstancesCpu.data(),
                   static_cast<UINT>(std::max<size_t>(giShadowInstancesCpu.size(), 1)),
                   sizeof(GIInstanceGpu), giShadowInstanceSB, giShadowInstanceSRV);
        }
        else { giShadowInstanceCount = giInstanceCount; giShadowInstanceSB.Reset(); giShadowInstanceSRV.Reset(); }
        if (giReflEnabled)
            makeSB(giReflInstancesCpu.data(), static_cast<UINT>(giReflInstancesCpu.size()),
                   sizeof(GIInstanceGpu), giReflInstanceSB, giReflInstanceSRV);
        else { giReflInstanceSB.Reset(); giReflInstanceSRV.Reset(); }
        if (giReflEnabled)
        {
            // Never an empty buffer: the kernel gates every read on the table's size and the instance's index.
            const GILandGpu dummy{};
            makeSB(lands.empty() ? &dummy : lands.data(), static_cast<UINT>(std::max<size_t>(lands.size(), 1)),
                   sizeof(GILandGpu), giLandSB, giLandSRV);
        }
        else { giLandSB.Reset(); giLandSRV.Reset(); }
        if (!giNodeSRV || !giTriSRV || !giInstanceSRV) giInstanceCount = 0;
    }

    void destroyGiAccel()
    {
        HE_PROFILE_SCOPE_N("D3D11::GiDropAccel");
        giNodeSB.Reset(); giTriSB.Reset(); giInstanceSB.Reset(); giReflInstanceSB.Reset(); giLandSB.Reset();
        giNodeSRV.Reset(); giTriSRV.Reset(); giInstanceSRV.Reset(); giReflInstanceSRV.Reset(); giLandSRV.Reset();
        for (ID3D11ShaderResourceView*& v : giLandWeightSRV) v = nullptr;
        giNodeCap = giTriCap = 0;
        giBlas.clear();
        giInstancesCpu.clear();
        giInstanceCount = 0;
        giHfTex.Reset(); giHfSRV.Reset(); giHfVersion = 0; giHfKey = ~0ull; giHfActive = false;
        giShadowInstancesCpu.clear(); giShadowInstanceSB.Reset(); giShadowInstanceSRV.Reset(); giShadowInstanceCount = 0;
    }

    // Builds the GI pipelines. Called eagerly from Initialize (so the compile cost
    // and any failure land before the first frame and before GetCapabilities() is
    // read); the call in runGiShadow remains as an idempotent safety net. A compile
    // failure logs + disables GI for the session (blind-port safety), like GL.
    void createGiPipelines()
    {
        if (giPipelinesBuilt) return;
        giPipelinesBuilt = true; // one attempt per session, success or not

        UINT flags = 0;
#if defined(_DEBUG)
        flags |= D3DCOMPILE_DEBUG;
#endif
        auto compile = [&](const std::string& src, const char* entry, const char* profile,
                           ComPtr<ID3DBlob>& blob) -> bool
        {
            ComPtr<ID3DBlob> err;
            if (FAILED(timedD3DCompile(src.c_str(), src.size(), "gi", nullptr, nullptr,
                                  entry, profile, flags, 0, &blob, &err)))
            {
                HE_LOG_ERROR(RHI, "%s",
                    (std::string("D3D11Renderer: GI shader compile failed (") + entry + "): "
                     + (err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown")).c_str());
                return false;
            }
            return true;
        };
        auto makeCB = [&](UINT bytes, ComPtr<ID3D11Buffer>& cb) -> bool
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (bytes + 15u) & ~15u;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &cb));
        };

        bool ok = true;
        ComPtr<ID3DBlob> b;
        if (ok && (ok = compile(kGiGBufHLSL, "GiGBufVS", "vs_5_0", b)))
            ok = SUCCEEDED(device->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giGBufVS));
        if (ok && (ok = compile(kGiGBufHLSL, "GiGBufPS", "ps_5_0", b)))
            ok = SUCCEEDED(device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giGBufPS));
        // Instanced G-buffer twin for GeometryPass batches. Optional, and kept
        // out of `ok` on purpose: a failure here must not take GI down with it —
        // every batch then loops through giGBufVS.
        if (ok && compile(kGiGBufHLSL11, "GiGBufVSInstanced", "vs_5_0", b))
            device->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giGBufVSInstanced);
        if (ok && (ok = compile(std::string(kGiTraversalHLSL) + kGiHeightfieldHLSL + kGiShadowCSHLSL, "GiShadowCS", "cs_5_0", b)))
            ok = SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giShadowCS));
        if (ok && (ok = compile(std::string(kGiTraversalHLSL) + kGiProbeCSHLSL, "GiProbeCS", "cs_5_0", b)))
            ok = SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giProbeCS));
        if (ok && (ok = compile(kGiTemporalHLSL, "main", "ps_5_0", b)))
            ok = SUCCEEDED(device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giTemporalPS));
        if (ok && (ok = compile(kGiAtrousHLSL, "main", "ps_5_0", b)))
            ok = SUCCEEDED(device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giAtrousPS));

        ok = ok && makeCB(7 * 16, giShadowCB) // sunDirRadius + frame + localPosRange[4] + localExtra
                && makeCB(16, giCountCB)
                && makeCB(2 * sizeof(glm::mat4) + 16, giTemporalCB)
                && makeCB(32, giAtrousCB) // HE::GIShadowAtrousStep + texel size
                && makeCB(6 * 16 + 3 * 8 * 16, giProbeCB);
        if (ok)
        {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD   = D3D11_FLOAT32_MAX;
            ok = SUCCEEDED(device->CreateSamplerState(&sd, &giLinearClamp));
        }

        if (!ok)
        {
            HE_LOG_ERROR(RHI, "%s",
                        "D3D11Renderer: GI pipeline build failed — GI disabled");
            giGBufVS.Reset(); giGBufVSInstanced.Reset(); giGBufPS.Reset(); giShadowCS.Reset(); giProbeCS.Reset();
            giTemporalPS.Reset(); giAtrousPS.Reset();
            giSupported = false;
            return;
        }
        HE_LOG_INFO(RHI, "%s",
                    "D3D11Renderer: GI pipelines built (compute ray tracing active)");
    }

    void ensureGiShadowTargets(int w, int h)
    {
        w = std::max(1, w); h = std::max(1, h);
        if (giGBufPosTex && w == giShadowW && h == giShadowH) return;
        giShadowW = w; giShadowH = h;
        giHistValid = false; // fresh targets → no usable history

        auto makeTex = [&](DXGI_FORMAT fmt, UINT bind,
                           ComPtr<ID3D11Texture2D>& t,
                           ComPtr<ID3D11RenderTargetView>* rtv,
                           ComPtr<ID3D11ShaderResourceView>* srv,
                           ComPtr<ID3D11UnorderedAccessView>* uav) -> bool
        {
            t.Reset();
            if (rtv) rtv->Reset();
            if (srv) srv->Reset();
            if (uav) uav->Reset();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = (UINT)w; td.Height = (UINT)h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = bind;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &t))) return false;
            if (rtv && FAILED(device->CreateRenderTargetView(t.Get(), nullptr, rtv->GetAddressOf()))) return false;
            if (srv && FAILED(device->CreateShaderResourceView(t.Get(), nullptr, srv->GetAddressOf()))) return false;
            if (uav && FAILED(device->CreateUnorderedAccessView(t.Get(), nullptr, uav->GetAddressOf()))) return false;
            return true;
        };

        // Position = the shadow-ray ORIGIN (pos + N*0.05), stored as the
        // ABSOLUTE world position, so fp32: as RGBA16F its ULP passes the 5 cm
        // normal offset at |coord| >= ~100 m and surfaces self-shadow in height
        // bands (Thema 159). Consumers Load/point-sample it; normals stay 16F.
        bool ok = makeTex(DXGI_FORMAT_R32G32B32A32_FLOAT,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                          giGBufPosTex, &giGBufPosRTV, &giGBufPosSRV, nullptr)
               && makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                          giGBufNormTex, &giGBufNormRTV, &giGBufNormSRV, nullptr)
               && makeTex(DXGI_FORMAT_R16_FLOAT,
                          D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                          giRawTex, nullptr, &giRawSRV, &giRawUAV)
               // Per-pixel local (point/spot) light visibility (1 channel per
               // light, first 4). Deterministic hard rays → no temporal/blur;
               // the scene shader samples it directly at t7.
               && makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT,
                          D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                          giLocalMaskTex, nullptr, &giLocalMaskSRV, &giLocalMaskUAV)
               && makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                          giHistTex[0], &giHistRTV[0], &giHistSRV[0], nullptr)
               && makeTex(DXGI_FORMAT_R16G16B16A16_FLOAT,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                          giHistTex[1], &giHistRTV[1], &giHistSRV[1], nullptr)
               && makeTex(DXGI_FORMAT_R16_FLOAT,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                          giResultTex, &giResultRTV, &giResultSRV, nullptr)
               && makeTex(DXGI_FORMAT_R16_FLOAT,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                          giFilterTmpTex, &giFilterTmpRTV, &giFilterTmpSRV, nullptr);
        // Depth buffer for the G-buffer prepass. D32 like Vulkan/Metal (Thema
        // 204, defect B): as D16 a depth step is z^2/6554 m at near 0.1 (1.5 m
        // at 100 m), so the chunk skirts won the depth test against the
        // neighbour chunk and the stored ray origin sat under the terrain:
        // dark dashes on every chunk seam beyond ~100 m.
        giGBufDSV.Reset(); giGBufDepth.Reset();
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = (UINT)w; dd.Height = (UINT)h;
        dd.MipLevels = dd.ArraySize = 1;
        dd.Format = DXGI_FORMAT_D32_FLOAT; dd.SampleDesc.Count = 1;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ok = ok && SUCCEEDED(device->CreateTexture2D(&dd, nullptr, &giGBufDepth))
                && SUCCEEDED(device->CreateDepthStencilView(giGBufDepth.Get(), nullptr, &giGBufDSV));
        if (!ok)
        {
            giGBufPosTex.Reset();
            giShadowW = giShadowH = 0;
        }
    }

    // Probe-grid fit over the scene AABB (GIProbeGrid.h: the spacing grows so
    // the whole scene — a 100 m terrain included — fits the probe budget).
    // worldBounds are refreshed from the real mesh bounds in DrawScene before
    // this runs. Once built, the fit is only re-checked when the scene's
    // geometry changed (signature or an InvalidateMesh), and replaced when the
    // scene left it.
    void ensureGiProbeGrid(const RenderWorld& rw)
    {
        if (rw.objects.empty()) return;
        const uint64_t sig = HE::GIProbeSceneSignature(rw.objects);
        if (giGridTrack.canSkip(giProbeGridBuilt, sig)) return;

        int unresolved = 0;
        const HE::AABB sceneBox = HE::GIProbeSceneBounds(rw.objects, &unresolved);
        if (!sceneBox.isValid()) return;
        if (!giGridTrack.shouldEvaluate(giProbeGridBuilt, sig, unresolved)) return;

        if (giProbeGridBuilt)
        {
            HE::GIProbeGridFit current;
            current.origin = giGridOrigin; current.counts = giGridCounts; current.spacing = giProbeSpacing;
            if (!HE::GIProbeGridNeedsRefit(current, sceneBox)) return;
            destroyGiProbeAtlas(); // new counts → new atlas; probes re-converge
        }
        const HE::GIProbeGridFit fit = HE::FitGIProbeGrid(sceneBox);
        if (!fit.valid()) return;

        giGridCounts   = fit.counts;
        giGridOrigin   = fit.origin;
        giProbeSpacing = fit.spacing;
        giProbeCount   = fit.probeCount();
        giProbesPerRow = std::min(giProbeCount, 32);
        giProbeCursor  = 0;
        giProbeGridBuilt = true;
        HE_LOG_INFO(RHI, "%s",
                    ("D3D11Renderer: GI probe grid " + std::to_string(giGridCounts.x) + "x"
                     + std::to_string(giGridCounts.y) + "x" + std::to_string(giGridCounts.z)
                     + " (" + std::to_string(giProbeCount) + " probes), spacing "
                     + std::to_string(giProbeSpacing)).c_str());
    }

    // The atlases alone (a refit changes their size). The immediate context
    // keeps its own references to anything still bound, so plain Reset is safe.
    void destroyGiProbeAtlas()
    {
        giIrrTex.Reset(); giVisTex.Reset(); giIrrPrevTex.Reset(); giVisPrevTex.Reset();
        giIrrSRV.Reset(); giVisSRV.Reset(); giIrrPrevSRV.Reset(); giVisPrevSRV.Reset();
        giIrrUAV.Reset(); giVisUAV.Reset();
        giProbeGridBuilt = false;
        giProbeCount = 0;
        giProbeCursor = 0;
    }

    void ensureGiProbeAtlas()
    {
        if (giIrrTex || giProbeCount <= 0) return;
        const int rows = (giProbeCount + giProbesPerRow - 1) / giProbesPerRow;
        const int w = giProbesPerRow * kGIProbeOctSize;
        const int h = rows * kGIProbeOctSize;

        // Zero-initialised: the probe kernel EMA-blends against the previous
        // value, so undefined contents would poison the first update round.
        auto makeAtlas = [&](DXGI_FORMAT fmt, UINT texelBytes, UINT bind,
                             ComPtr<ID3D11Texture2D>& t,
                             ComPtr<ID3D11ShaderResourceView>& srv,
                             ComPtr<ID3D11UnorderedAccessView>* uav) -> bool
        {
            std::vector<uint8_t> zeros(static_cast<size_t>(w) * h * texelBytes, 0);
            D3D11_TEXTURE2D_DESC td{};
            td.Width = (UINT)w; td.Height = (UINT)h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = bind;
            D3D11_SUBRESOURCE_DATA init{};
            init.pSysMem = zeros.data();
            init.SysMemPitch = (UINT)w * texelBytes;
            if (FAILED(device->CreateTexture2D(&td, &init, &t))) return false;
            if (FAILED(device->CreateShaderResourceView(t.Get(), nullptr, &srv))) return false;
            if (uav && FAILED(device->CreateUnorderedAccessView(t.Get(), nullptr, uav->GetAddressOf()))) return false;
            return true;
        };
        const bool ok =
               makeAtlas(DXGI_FORMAT_R16G16B16A16_FLOAT, 8,
                         D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                         giIrrTex, giIrrSRV, &giIrrUAV)
            && makeAtlas(DXGI_FORMAT_R16G16_FLOAT, 4,
                         D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                         giVisTex, giVisSRV, &giVisUAV)
            // SRV-only copies of the previous frame (typed UAV loads of these
            // formats are an optional 11.3 cap → the kernel reads SRVs instead).
            && makeAtlas(DXGI_FORMAT_R16G16B16A16_FLOAT, 8, D3D11_BIND_SHADER_RESOURCE,
                         giIrrPrevTex, giIrrPrevSRV, nullptr)
            && makeAtlas(DXGI_FORMAT_R16G16_FLOAT, 4, D3D11_BIND_SHADER_RESOURCE,
                         giVisPrevTex, giVisPrevSRV, nullptr);
        if (!ok)
        {
            giIrrTex.Reset(); giVisTex.Reset(); giIrrPrevTex.Reset(); giVisPrevTex.Reset();
            giIrrSRV.Reset(); giVisSRV.Reset(); giIrrPrevSRV.Reset(); giVisPrevSRV.Reset();
            giIrrUAV.Reset(); giVisUAV.Reset();
        }
    }

    void destroyGiTargets()
    {
        giGBufPosTex.Reset(); giGBufNormTex.Reset(); giGBufDepth.Reset(); giRawTex.Reset();
        giGBufPosRTV.Reset(); giGBufNormRTV.Reset(); giGBufDSV.Reset();
        giGBufPosSRV.Reset(); giGBufNormSRV.Reset(); giRawSRV.Reset(); giRawUAV.Reset();
        giLocalMaskTex.Reset(); giLocalMaskSRV.Reset(); giLocalMaskUAV.Reset();
        for (int i = 0; i < 2; ++i)
        { giHistTex[i].Reset(); giHistRTV[i].Reset(); giHistSRV[i].Reset(); }
        giResultTex.Reset(); giResultRTV.Reset(); giResultSRV.Reset();
        giFilterTmpTex.Reset(); giFilterTmpRTV.Reset(); giFilterTmpSRV.Reset();
        giShadowW = giShadowH = 0;
        giHistValid = false;
        destroyGiProbeAtlas();
        // GI reflections (Thema 191 step 2): sized off giShadowW/H, so a
        // reset here must drop them too, or ensureGiReflTargets' size check
        // against the fresh 0/0 would wrongly skip a rebuild.
        giReflRawTex.Reset(); giReflPingTex.Reset(); giReflBlurTex.Reset(); giReflTex.Reset();
        giReflRawSRV.Reset(); giReflPingSRV.Reset(); giReflBlurSRV.Reset(); giReflSRV.Reset();
        giReflPingRTV.Reset(); giReflBlurRTV.Reset(); giReflRTV.Reset(); giReflRawUAV.Reset();
        giReflW = giReflH = 0;
        giReflReady = false;
    }

    // The 4-stage shadow-mask pipeline (G-buffer → compute rays → temporal →
    // blur). Returns the SRV the scene shader binds at t4 (null on failure).
    ID3D11ShaderResourceView* runGiShadow(ID3D11DeviceContext* ctx,
                                          const std::vector<const DrawCall*>& opaqueDCs,
                                          const glm::mat4& viewProj, int w, int h,
                                          const RenderWorld& rw,
                                          const std::function<const GpuMesh*(HE::UUID)>& resolveMeshFn,
                                          const GpuMesh& fallbackMesh,
                                          ID3D11InputLayout* il,
                                          ID3D11DepthStencilState* depthSt,
                                          ID3D11RasterizerState* rasterSt,
                                          bool maskPasses = true,
                                          const std::function<void()>& drawGround = {})
    {
        GpuPassScope _passTimer(this, "GIShadow");
        createGiPipelines();
        if (!giGBufVS || !giShadowCS || !giTemporalPS || !giAtrousPS) return nullptr;
        ensureGiShadowTargets(w, h);
        if (!giGBufPosTex) return nullptr;

        D3D11_VIEWPORT vp{}; vp.Width = float(giShadowW); vp.Height = float(giShadowH); vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);

        // ── 1. World-space G-buffer (position + normal MRT, half-res). Same
        // draw set + camera as the scene pass (the aspect/misalign lesson).
        {
            ID3D11ShaderResourceView* nullSrvs[4] = {};
            ctx->PSSetShaderResources(4, 4, nullSrvs); // t4-t7 may still hold last frame's GI (t7 = local mask, next bound as UAV)
            ID3D11RenderTargetView* rtvs[2] = { giGBufPosRTV.Get(), giGBufNormRTV.Get() };
            ctx->OMSetRenderTargets(2, rtvs, giGBufDSV.Get());
            const float clear[4] = { 0, 0, 0, 0 }; // a = 0 → background
            ctx->ClearRenderTargetView(giGBufPosRTV.Get(), clear);
            ctx->ClearRenderTargetView(giGBufNormRTV.Get(), clear);
            ctx->ClearDepthStencilView(giGBufDSV.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);   // reversed-Z far
            ctx->IASetInputLayout(il);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(giGBufVS.Get(), nullptr, 0);
            ctx->PSSetShader(giGBufPS.Get(), nullptr, 0);
            ctx->OMSetDepthStencilState(depthSt, 0);
            ctx->RSSetState(rasterSt);
            ctx->VSSetConstantBuffers(0, 1, perObjectCB.GetAddressOf());
            // GiGBufPS also reads this cbuffer (uPBR, the receiver's
            // metallic/roughness it packs into pos.a/norm.a) — bind it
            // explicitly rather than relying on whatever a previous pass left
            // on PS b0.
            ctx->PSSetConstantBuffers(0, 1, perObjectCB.GetAddressOf());

            for (const DrawCall* dc : opaqueDCs)
            {
                if (!dc->contributesAO) continue; // precip/particles don't shade the mask
                if (dc->gpuArgs >= 0)   // a bucket of the camera cull: {mvp, model} per instance, the batch's roughness in the constants
                {
                    PerObjectCB o{};
                    o.pbr = glm::vec4(dc->metallic, dc->roughness, 0.0f, 0.0f);
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (FAILED(ctx->Map(perObjectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) continue;
                    std::memcpy(mapped.pData, &o, sizeof(o));
                    ctx->Unmap(perObjectCB.Get(), 0);
                    drawCullBucket(ctx, m_cameraGpu, m_camCleanView, static_cast<uint32_t>(dc->gpuArgs), dc->sectionIndex,
                                   giGBufVSInstanced.Get(), giGBufVS.Get());
                    continue;
                }
                const GpuMesh* mesh = resolveMeshFn(dc->meshAssetId);
                const GpuMesh& m = mesh ? *mesh : fallbackMesh;
                if (!m.vbuf || !m.ibuf) continue;
                m.bind(ctx);
                const D3D11IndexRange range = DrawIndexRange(*dc, m.indexCount); // section or whole
                auto drawOne = [&](const glm::mat4& t)
                {
                    PerObjectCB o{};
                    o.mvp = viewProj * t; o.model = t;
                    // Receiver roughness/metallic for GiGBufPS (pos.a = 1 +
                    // metallic, norm.a = roughness) — what runGiReflections'
                    // trace gates on. Left zero before Thema 191 step 2.
                    o.pbr = glm::vec4(dc->metallic, dc->roughness, 0.0f, 0.0f);
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(ctx->Map(perObjectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
                    {
                        std::memcpy(mapped.pData, &o, sizeof(o));
                        ctx->Unmap(perObjectCB.Get(), 0);
                    }
                    ctx->DrawIndexed(range.count, range.start, 0);
                };
                // A GeometryPass batch is one instanced draw with the loop's
                // {mvp, model} per instance (same bytes as PerObjectCB's head).
                // The instanced VS takes mvp/model off the instance buffer, not
                // PerObject — but GiGBufPS still reads uPBR off cbuffer b0, and
                // a batch is one material, so the whole batch's roughness/
                // metallic goes in here once, same as drawOne's per-instance set.
                const InstanceRun inst = dc->instanceRun();
                if (inst.size())
                {
                    PerObjectCB o{};
                    o.pbr = glm::vec4(dc->metallic, dc->roughness, 0.0f, 0.0f);
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(ctx->Map(perObjectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
                    {
                        std::memcpy(mapped.pData, &o, sizeof(o));
                        ctx->Unmap(perObjectCB.Get(), 0);
                    }
                }
                if (drawDepthInstanced(ctx, giGBufVSInstanced.Get(), giGBufVS.Get(),
                        range.count, range.start, inst,
                        [&](const glm::mat4& m, glm::mat4* pair) {
                            pair[0] = viewProj * m;
                            pair[1] = m;
                        }))
                {
                    static bool loggedOnce = false;
                    if (!loggedOnce)
                    {
                        loggedOnce = true;
                        HE_LOG_INFO(RHI, "D3D11Renderer: GI pre-pass instanced (first batch: %u instances)",
                                    static_cast<unsigned>(inst.size()));
                    }
                    continue;
                }
                if (inst.size())
                    inst.forEach(drawOne);
                else
                    drawOne(dc->transform);
            }
            // The tile landscape's ground (Thema 326): its pixels get a position and a normal, so the shadow rays below
            // start from them and the ground takes the ray-traced sun shadow like any mesh.
            if (drawGround) drawGround();
            ID3D11RenderTargetView* nulls[2] = {};
            ctx->OMSetRenderTargets(2, nulls, nullptr);
        }
        if (!maskPasses) return giGBufPosSRV.Get(); // reflections only: the prepass is all they need

        // ── 2. Shadow rays (compute, 1 cone-jittered ray/pixel vs the BVH) ──
        {
            glm::vec3 towardLight, lightColorIntensity;
            rw.dominantDirectionalLight(towardLight, lightColorIntensity);
            giFrameSeed = HE::NextGIJitterSeed(giFrameSeed); // wraps: GIJitter.h
            struct { glm::vec4 sunDirRadius, frame, localPosRange[4], localExtra; } scb{};
            scb.sunDirRadius = glm::vec4(towardLight, glm::radians(giLightRadius));
            scb.frame        = glm::vec4(giFrameSeed, float(giShadowW), float(giShadowH), 0.0f);
            // First 4 local (point/spot) lights of the same 8-light window the
            // scene shader iterates — PSMain counts non-directional lights in
            // the SAME order to index the mask channels, so count every
            // type != 0 light exactly like its loop does, fill the first 4.
            {
                static_assert(HE::kMaxMaskedLocalLights == 4, "scb.localPosRange holds 4 lights");
                const HE::PackedLocalShadowLights local = HE::BuildMaskedLocalLights(rw);
                for (int i = 0; i < HE::kMaxMaskedLocalLights; ++i)
                    scb.localPosRange[i] = local.posRange[i];
                scb.localExtra = glm::vec4(float(local.count), float(giShadowRays), 0.0f, 0.0f);
            }
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(giShadowCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            { std::memcpy(mapped.pData, &scb, sizeof(scb)); ctx->Unmap(giShadowCB.Get(), 0); }
            // The kernel's instance list: without the terrain chunks while the height field stands in for them.
            // The height field does not need a list of its own: the tile landscape's clipmap has no chunk meshes to leave out,
            // so its two lists are the same one and `sep` is false (with `sep` in this condition the clipmap never occluded).
            const bool sep = giShadowInstanceSRV != nullptr;
            const bool hf  = giHfActive && giHfSRV && giHfCB && !rw.heightfields.empty();
            glm::ivec4 cnt(sep ? giShadowInstanceCount : giInstanceCount, 0, 0, 0);
            if (SUCCEEDED(ctx->Map(giCountCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            { std::memcpy(mapped.pData, &cnt, sizeof(cnt)); ctx->Unmap(giCountCB.Get(), 0); }
            if (hf)
            {
                struct { glm::mat4 worldToLocal; glm::vec4 p, p2; } hcb{};
                const GiHeightfield& h0 = rw.heightfields[0];
                hcb.worldToLocal = h0.worldToLocal;
                hcb.p  = glm::vec4(1.0f / std::max(h0.size.x, 1e-4f), 1.0f / std::max(h0.size.y, 1e-4f),
                                   float(h0.res - 1), 1.0f);
                hcb.p2 = glm::vec4(float(giHfTopLevel), giHfMaxH, 0.0f, 512.0f);
                if (SUCCEEDED(ctx->Map(giHfCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
                { std::memcpy(mapped.pData, &hcb, sizeof(hcb)); ctx->Unmap(giHfCB.Get(), 0); }
            }

            ctx->CSSetShader(giShadowCS.Get(), nullptr, 0);
            ID3D11ShaderResourceView* srvs[6] = { giGBufPosSRV.Get(), giGBufNormSRV.Get(),
                                                  giNodeSRV.Get(), giTriSRV.Get(),
                                                  sep ? giShadowInstanceSRV.Get() : giInstanceSRV.Get(),
                                                  hf ? giHfSRV.Get() : nullptr };
            ctx->CSSetShaderResources(0, 6, srvs);
            ID3D11Buffer* cbs[3] = { giShadowCB.Get(), giCountCB.Get(), hf ? giHfCB.Get() : nullptr };
            ctx->CSSetConstantBuffers(0, 3, cbs);
            ID3D11UnorderedAccessView* uavs[2] = { giRawUAV.Get(), giLocalMaskUAV.Get() };
            ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
            ctx->Dispatch((UINT)((giShadowW + 7) / 8), (UINT)((giShadowH + 7) / 8), 1);
            ID3D11UnorderedAccessView* nullUavs[2] = {};
            ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
            ID3D11ShaderResourceView* nullSrvs[6] = {};
            ctx->CSSetShaderResources(0, 6, nullSrvs);
            ctx->CSSetShader(nullptr, nullptr, 0);
        }

        // ── 3. Temporal accumulation (fullscreen, ping-pong history) ────────
        const int curIdx = giHistIdx, prevIdx = 1 - curIdx;
        {
            ctx->OMSetRenderTargets(1, giHistRTV[curIdx].GetAddressOf(), nullptr);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(fsVS.Get(), nullptr, 0);
            ctx->PSSetShader(giTemporalPS.Get(), nullptr, 0);
            ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
            ctx->RSSetState(fsRastState.Get());
            ctx->PSSetSamplers(0, 1, pointSampler.GetAddressOf());
            struct { glm::mat4 prevViewProj, curViewProj; glm::vec4 params; } tcb{};
            tcb.prevViewProj = giPrevViewProj;
            tcb.curViewProj  = viewProj; // becomes giPrevViewProj below (motion-vector reprojection)
            tcb.params = glm::vec4(giHistValid ? giShadowHistoryWeight : 0.0f,
                                   float(giShadowW), float(giShadowH), 0.0f);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(giTemporalCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            { std::memcpy(mapped.pData, &tcb, sizeof(tcb)); ctx->Unmap(giTemporalCB.Get(), 0); }
            ctx->PSSetConstantBuffers(0, 1, giTemporalCB.GetAddressOf());
            ID3D11ShaderResourceView* srvs[3] = { giGBufPosSRV.Get(), giRawSRV.Get(),
                                                  giHistSRV[prevIdx].Get() };
            ctx->PSSetShaderResources(0, 3, srvs);
            ctx->Draw(3, 0);
            ID3D11RenderTargetView* n = nullptr;
            ctx->OMSetRenderTargets(1, &n, nullptr);
            ID3D11ShaderResourceView* nullSrvs[3] = {};
            ctx->PSSetShaderResources(0, 3, nullSrvs);
        }
        giHistValid    = true;
        giHistIdx      = prevIdx;
        giPrevViewProj = viewProj; // for NEXT frame's reprojection

        // ── 4. Edge-aware a-trous → the mask the scene shader samples ───────
        // Iteration 0: history[cur].a → scratch (hole 1); iteration 1:
        // scratch.r → result (hole 2). With the filter off both are copies.
        static_assert(HE::kGIShadowAtrousIterations == 2, "scratch → result ping assumes two iterations");
        ctx->PSSetShader(giAtrousPS.Get(), nullptr, 0);
        for (int it = 0; it < HE::kGIShadowAtrousIterations; ++it)
        {
            ctx->OMSetRenderTargets(1, it == 0 ? giFilterTmpRTV.GetAddressOf() : giResultRTV.GetAddressOf(), nullptr);
            struct { HE::GIShadowAtrousStep step; glm::vec4 texel; } acb{};
            acb.step  = HE::GIShadowAtrousParams(it, giShadowFilter, giShadowHistoryWeight, giShadowRays);
            acb.texel = glm::vec4(1.0f / float(giShadowW), 1.0f / float(giShadowH), 0.0f, 0.0f);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(giAtrousCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            { std::memcpy(mapped.pData, &acb, sizeof(acb)); ctx->Unmap(giAtrousCB.Get(), 0); }
            ctx->PSSetConstantBuffers(0, 1, giAtrousCB.GetAddressOf());
            ID3D11ShaderResourceView* srvs[3] = { it == 0 ? giHistSRV[curIdx].Get() : giFilterTmpSRV.Get(),
                                                  giGBufPosSRV.Get(), giGBufNormSRV.Get() };
            ctx->PSSetShaderResources(0, 3, srvs);
            ctx->Draw(3, 0);
            // Unbind before the scratch target flips from RTV to SRV (and the
            // result to the scene's t4).
            ID3D11RenderTargetView* n = nullptr;
            ctx->OMSetRenderTargets(1, &n, nullptr);
            ID3D11ShaderResourceView* nullSrvs[3] = {};
            ctx->PSSetShaderResources(0, 3, nullSrvs);
        }
        return giResultSRV.Get();
    }

    void dispatchGiProbeUpdate(ID3D11DeviceContext* ctx, const RenderWorld& rw)
    {
        GpuPassScope _passTimer(this, "GIProbes");
        if (!giProbeCS || giInstanceCount == 0) return;
        ensureGiProbeGrid(rw);
        if (!giProbeGridBuilt) return;
        ensureGiProbeAtlas();
        if (!giIrrUAV || !giVisUAV) return;

        const int budget = std::min(giProbeBudgetPerFrame > 0 ? giProbeBudgetPerFrame : 1,
                                    giProbeCount);

        // Previous-frame values travel as SRV copies (no typed UAV loads on
        // baseline 11.0); texels outside this batch keep their values in the
        // canonical atlases since the kernel never writes them.
        ctx->CopyResource(giIrrPrevTex.Get(), giIrrTex.Get());
        ctx->CopyResource(giVisPrevTex.Get(), giVisTex.Get());

        struct GiProbeCBData
        {
            glm::vec4 gridOrigin, gridCounts, rayParams, sunDirRadius, sunColor, skyAmbient;
            glm::vec4 lightPosRange[8], lightColorType[8], lightDirCos[8];
        } pcb{};
        pcb.gridOrigin = glm::vec4(giGridOrigin, giProbeSpacing);
        pcb.gridCounts = glm::vec4(glm::vec3(giGridCounts), float(giProbesPerRow));
        const float maxDist = glm::length(glm::vec3(giGridCounts) * giProbeSpacing) + giProbeSpacing;
        pcb.rayParams = glm::vec4(maxDist, 0.92f, float(giProbeCursor), float(budget));
        glm::vec3 towardLight, lightColorIntensity;
        rw.dominantDirectionalLight(towardLight, lightColorIntensity);
        static_assert(HE::kMaxLightWindow == 8, "pcb light arrays hold 8 entries");
        const HE::PackedLightArray lights = HE::BuildPackedLightArray(rw);
        for (int i = 0; i < HE::kMaxLightWindow; ++i)
        {
            pcb.lightPosRange[i]  = lights.posRange[i];
            pcb.lightColorType[i] = lights.colorType[i];
            pcb.lightDirCos[i]    = lights.dirCos[i];
        }
        pcb.sunDirRadius = glm::vec4(towardLight, float(lights.count));
        pcb.sunColor     = glm::vec4(lightColorIntensity, 0.0f);
        pcb.skyAmbient   = glm::vec4(rw.ambient, 0.0f);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(giProbeCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        { std::memcpy(mapped.pData, &pcb, sizeof(pcb)); ctx->Unmap(giProbeCB.Get(), 0); }
        glm::ivec4 cnt(giInstanceCount, 0, 0, 0);
        if (SUCCEEDED(ctx->Map(giCountCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        { std::memcpy(mapped.pData, &cnt, sizeof(cnt)); ctx->Unmap(giCountCB.Get(), 0); }

        ctx->CSSetShader(giProbeCS.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srvs[7] = { nullptr, nullptr,
                                              giNodeSRV.Get(), giTriSRV.Get(), giInstanceSRV.Get(),
                                              giIrrPrevSRV.Get(), giVisPrevSRV.Get() };
        ctx->CSSetShaderResources(0, 7, srvs);
        ID3D11Buffer* cbs[2] = { giProbeCB.Get(), giCountCB.Get() };
        ctx->CSSetConstantBuffers(0, 2, cbs);
        ID3D11UnorderedAccessView* uavs[2] = { giIrrUAV.Get(), giVisUAV.Get() };
        ctx->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        ctx->Dispatch((UINT)budget, 1, 1);
        ID3D11UnorderedAccessView* nullUavs[2] = {};
        ctx->CSSetUnorderedAccessViews(0, 2, nullUavs, nullptr);
        ID3D11ShaderResourceView* nullSrvs[7] = {};
        ctx->CSSetShaderResources(0, 7, nullSrvs);
        ctx->CSSetShader(nullptr, nullptr, 0);

        giProbeCursor = (giProbeCursor + budget) % giProbeCount;
    }

    // The trace's cbuffer (b0 of kGiReflCSHLSL); field order IS the HLSL's.
    struct GiReflCBData
    {
        glm::vec4 camPos, sunDir, sunColor, ambient, gridOrigin, gridCounts, reflParams, frame, rays;
        glm::vec4 lightPosRange[8], lightColorType[8], lightDirCos[8];
    };

    // Builds the GI-reflection pipelines (compiled lazily on the first
    // reflection frame, mirrors D3D12). A compile failure logs + leaves the
    // pass off for the session; it does NOT clear giSupported (the diffuse
    // GI path may still work).
    void createGiReflPipelines()
    {
        if (giReflPipesTried) return;
        giReflPipesTried = true;

        UINT flags = 0;
#if defined(_DEBUG)
        flags |= D3DCOMPILE_DEBUG;
#endif
        auto compile = [&](const std::string& src, const char* entry, const char* profile,
                           ComPtr<ID3DBlob>& blob) -> bool
        {
            ComPtr<ID3DBlob> err;
            if (FAILED(timedD3DCompile(src.c_str(), src.size(), "gi_refl", nullptr, nullptr,
                                  entry, profile, flags, 0, &blob, &err)))
            {
                HE_LOG_ERROR(RHI, "%s",
                    (std::string("D3D11Renderer: GI reflection shader compile failed (") + entry + "): "
                     + (err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown")).c_str());
                return false;
            }
            return true;
        };
        auto makeCB = [&](UINT bytes, ComPtr<ID3D11Buffer>& cb) -> bool
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (bytes + 15u) & ~15u;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &cb));
        };

        bool ok = true;
        ComPtr<ID3DBlob> b;
        if (ok && (ok = compile(std::string(kGiTraversalHLSL) + kGiReflCSHLSL, "GiReflCS", "cs_5_0", b)))
            ok = SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giReflCS));
        if (ok && (ok = compile(kGiReflBlurHLSL, "main", "ps_5_0", b)))
            ok = SUCCEEDED(device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giReflBlurPS));
        if (ok && (ok = compile(kGiReflMixHLSL, "main", "ps_5_0", b)))
            ok = SUCCEEDED(device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &giReflMixPS));

        ok = ok && makeCB(static_cast<UINT>(sizeof(GiReflCBData)), giReflCB)
                && makeCB(16, giReflBlurCB)
                && makeCB(16, giReflMixCB);

        if (!ok)
        {
            HE_LOG_ERROR(RHI, "%s",
                        "D3D11Renderer: GI reflection pipeline build failed — reflections disabled");
            giReflCS.Reset(); giReflBlurPS.Reset(); giReflMixPS.Reset();
            giReflCB.Reset(); giReflBlurCB.Reset(); giReflMixCB.Reset();
            return;
        }
        HE_LOG_INFO(RHI, "%s", "D3D11Renderer: GI reflection pipelines built");
    }

    // Result chain at the prepass' size (half-res, same as the shadow mask).
    // Rebuilt whenever ensureGiShadowTargets recreated the prepass (it resets
    // giShadowW/H, which resets this through the size check below).
    void ensureGiReflTargets()
    {
        if (giReflRawTex && giReflW == giShadowW && giReflH == giShadowH) return;
        if (!giGBufPosTex || !giGBufNormTex) return;
        giReflRawTex.Reset(); giReflPingTex.Reset(); giReflBlurTex.Reset(); giReflTex.Reset();
        giReflRawSRV.Reset(); giReflPingSRV.Reset(); giReflBlurSRV.Reset(); giReflSRV.Reset();
        giReflPingRTV.Reset(); giReflBlurRTV.Reset(); giReflRTV.Reset(); giReflRawUAV.Reset();
        giReflW = giShadowW; giReflH = giShadowH;
        giReflReady = false;

        auto makeTex = [&](UINT bind, ComPtr<ID3D11Texture2D>& t,
                           ComPtr<ID3D11RenderTargetView>* rtv,
                           ComPtr<ID3D11ShaderResourceView>* srv,
                           ComPtr<ID3D11UnorderedAccessView>* uav) -> bool
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = static_cast<UINT>(giReflW); td.Height = static_cast<UINT>(giReflH);
            td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = bind;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &t))) return false;
            if (rtv && FAILED(device->CreateRenderTargetView(t.Get(), nullptr, rtv->GetAddressOf()))) return false;
            if (srv && FAILED(device->CreateShaderResourceView(t.Get(), nullptr, srv->GetAddressOf()))) return false;
            if (uav && FAILED(device->CreateUnorderedAccessView(t.Get(), nullptr, uav->GetAddressOf()))) return false;
            return true;
        };
        const bool ok = makeTex(D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                                giReflRawTex, nullptr, &giReflRawSRV, &giReflRawUAV)
                     && makeTex(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                                giReflPingTex, &giReflPingRTV, &giReflPingSRV, nullptr)
                     && makeTex(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                                giReflBlurTex, &giReflBlurRTV, &giReflBlurSRV, nullptr)
                     && makeTex(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                                giReflTex, &giReflRTV, &giReflSRV, nullptr);
        if (!ok)
        {
            giReflRawTex.Reset(); giReflPingTex.Reset(); giReflBlurTex.Reset(); giReflTex.Reset();
            giReflRawSRV.Reset(); giReflPingSRV.Reset(); giReflBlurSRV.Reset(); giReflSRV.Reset();
            giReflPingRTV.Reset(); giReflBlurRTV.Reset(); giReflRTV.Reset(); giReflRawUAV.Reset();
            giReflW = giReflH = 0;
        }
    }

    // Trace + blur + roughness mix. Needs the prepass (pos/norm from
    // runGiShadow, maskPasses=false is enough) and the BVH buffers; the probe
    // atlases only when `probesValid` (the diffuse GI ran this frame, so they
    // hold data). Returns giReflSRV (the frame's result, for heGIReflFwd t32),
    // or null when the pass did not run.
    ID3D11ShaderResourceView* runGiReflections(ID3D11DeviceContext* ctx, const RenderWorld& rw,
                                               bool probesValid)
    {
        GpuPassScope _passTimer(this, "GIRefl");
        createGiReflPipelines();
        if (!giReflCS || !giReflBlurPS || !giReflMixPS || !giReflCB || !giReflBlurCB || !giReflMixCB)
            return nullptr;
        ensureGiReflTargets();
        if (!giReflRawTex || !giNodeSRV || !giTriSRV || !giInstanceSRV || giInstanceCount == 0)
            return nullptr;

        const HE::GIReflTier tier = HE::giReflTierFor(giReflQuality, giReflBlurEnabled);

        // ── 1. Trace ─────────────────────────────────────────────────────────
        {
            GiReflCBData cb{};
            glm::vec3 towardLight, lightColorIntensity;
            rw.dominantDirectionalLight(towardLight, lightColorIntensity);
            static_assert(HE::kMaxLightWindow == 8, "cb light arrays hold 8 entries");
            const HE::PackedLightArray lights = HE::BuildPackedLightArray(rw);
            for (int i = 0; i < HE::kMaxLightWindow; ++i)
            {
                cb.lightPosRange[i]  = lights.posRange[i];
                cb.lightColorType[i] = lights.colorType[i];
                cb.lightDirCos[i]    = lights.dirCos[i];
            }
            giReflFrameSeed = HE::NextGIJitterSeed(giReflFrameSeed); // wraps: GIJitter.h
            const bool atlasesValid = probesValid && giIrrTex && giVisTex;
            cb.camPos     = glm::vec4(rw.camera.position, 0.0f);
            cb.sunDir     = glm::vec4(towardLight, static_cast<float>(lights.count));
            cb.sunColor   = glm::vec4(lightColorIntensity, 0.0f);
            cb.ambient    = glm::vec4(rw.ambient, 0.0f);
            cb.gridOrigin = glm::vec4(giGridOrigin, giProbeSpacing);
            cb.gridCounts = glm::vec4(glm::vec3(giGridCounts), static_cast<float>(giProbesPerRow));
            cb.reflParams = glm::vec4(giReflMaxDistance, giReflMaxRoughness, giIndirectIntensity,
                                      atlasesValid ? 1.0f : 0.0f);
            // frame.w gates the glossy cone: derived from the ray count, not
            // from the tier, exactly as the GL/D3D12 port does.
            cb.frame      = glm::vec4(giReflFrameSeed, static_cast<float>(giReflW),
                                      static_cast<float>(giReflH), tier.rays > 1 ? 1.0f : 0.0f);
            cb.rays       = glm::vec4(static_cast<float>(tier.rays), 0.0f, 0.0f, 0.0f);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(giReflCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            { std::memcpy(mapped.pData, &cb, sizeof(cb)); ctx->Unmap(giReflCB.Get(), 0); }
            // The count CB is also written by the shadow/probe dispatches (same
            // value); a reflection-only frame (diffuse GI off) has neither.
            const glm::ivec4 cnt(giInstanceCount, 0, 0, 0);
            if (SUCCEEDED(ctx->Map(giCountCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            { std::memcpy(mapped.pData, &cnt, sizeof(cnt)); ctx->Unmap(giCountCB.Get(), 0); }

            ctx->CSSetShader(giReflCS.Get(), nullptr, 0);
            ID3D11ShaderResourceView* atlasIrr = atlasesValid ? giIrrSRV.Get() : nullptr;
            ID3D11ShaderResourceView* atlasVis = atlasesValid ? giVisSRV.Get() : nullptr;
            // The reflection kernel reads the reflection-only instance copy (graph-material colours).
            // t7 = the landscape table, t8..t11 its weightmaps (the white dummy behind them: every slot a valid SRV).
            ID3D11ShaderResourceView* srvs[12] = { giGBufPosSRV.Get(), giGBufNormSRV.Get(),
                                                   giNodeSRV.Get(), giTriSRV.Get(),
                                                   giReflInstanceSRV ? giReflInstanceSRV.Get() : giInstanceSRV.Get(),
                                                   atlasIrr, atlasVis,
                                                   giLandSRV.Get(),
                                                   giLandWeightSRV[0] ? giLandWeightSRV[0] : dummyTexture.Get(),
                                                   giLandWeightSRV[1] ? giLandWeightSRV[1] : dummyTexture.Get(),
                                                   giLandWeightSRV[2] ? giLandWeightSRV[2] : dummyTexture.Get(),
                                                   giLandWeightSRV[3] ? giLandWeightSRV[3] : dummyTexture.Get() };
            ctx->CSSetShaderResources(0, 12, srvs);
            ID3D11Buffer* cbs[2] = { giReflCB.Get(), giCountCB.Get() };
            ctx->CSSetConstantBuffers(0, 2, cbs);
            ID3D11UnorderedAccessView* uavs[1] = { giReflRawUAV.Get() };
            ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
            ID3D11SamplerState* linSamp = giLinearClamp.Get();
            ctx->CSSetSamplers(1, 1, &linSamp);
            ctx->Dispatch(static_cast<UINT>((giReflW + 7) / 8), static_cast<UINT>((giReflH + 7) / 8), 1);
            ID3D11UnorderedAccessView* nullUavs[1] = {};
            ctx->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
            ID3D11ShaderResourceView* nullSrvs[12] = {};
            ctx->CSSetShaderResources(0, 12, nullSrvs);
            ctx->CSSetShader(nullptr, nullptr, 0);
        }

        // ── 2. Separable confidence-weighted blur (an a-trous chain) + mix ───
        D3D11_VIEWPORT vp{}; vp.Width = float(giReflW); vp.Height = float(giReflH); vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(fsVS.Get(), nullptr, 0);
        ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
        ctx->RSSetState(fsRastState.Get());
        ID3D11SamplerState* fsLinSamp = giLinearClamp.Get();
        ctx->PSSetSamplers(1, 1, &fsLinSamp);

        auto drawFs = [&](ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, ID3D11Buffer* cb,
                          ID3D11ShaderResourceView* const* srvs, UINT nSrvs, float x, float y)
        {
            const glm::vec4 v(x, y, 0.0f, 0.0f);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            { std::memcpy(mapped.pData, &v, sizeof(v)); ctx->Unmap(cb, 0); }
            ctx->OMSetRenderTargets(1, &rtv, nullptr);
            ctx->PSSetShader(ps, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &cb);
            ctx->PSSetShaderResources(0, nSrvs, srvs);
            ctx->Draw(3, 0);
            ID3D11ShaderResourceView* nulls[3] = {};
            ctx->PSSetShaderResources(0, nSrvs, nulls);
            ID3D11RenderTargetView* n = nullptr;
            ctx->OMSetRenderTargets(1, &n, nullptr);
        };

        const bool blur = giReflBlurEnabled;
        if (blur)
        {
            // Reach measured against the half-resolution trace (resDivUsed = 2,
            // the shared prepass resolution — the GL gap the plan documents),
            // strides scaled to land on it exactly (GIReflectionTier.h).
            const HE::GIReflBlurReach br = HE::giReflBlurReachFor(giReflMaxRoughness, tier.rays, 2);
            for (int lvl = 0; lvl < br.levels; ++lvl)
            {
                const float stride = br.unit * std::exp2(static_cast<float>(lvl));
                const float tx = stride / static_cast<float>(std::max(1, giReflW));
                const float ty = stride / static_cast<float>(std::max(1, giReflH));
                // H: the previous level's result (raw at level 0) -> ping.
                ID3D11ShaderResourceView* hSrv[1] = { lvl == 0 ? giReflRawSRV.Get() : giReflBlurSRV.Get() };
                drawFs(giReflBlurPS.Get(), giReflPingRTV.Get(), giReflBlurCB.Get(), hSrv, 1, tx, 0.0f);
                // V: ping -> blur.
                ID3D11ShaderResourceView* vSrv[1] = { giReflPingSRV.Get() };
                drawFs(giReflBlurPS.Get(), giReflBlurRTV.Get(), giReflBlurCB.Get(), vSrv, 1, 0.0f, ty);
            }
        }
        // Mix the SHARP trace back in per pixel by roughness so a mirror stays
        // a mirror (floor 0.35 = the half-resolution floor, as the GL/D3D12
        // port). With the blur off this is a plain copy: the "blurred" input
        // is the raw trace.
        ID3D11ShaderResourceView* mixSrvs[3] = { giReflRawSRV.Get(),
                                                 blur ? giReflBlurSRV.Get() : giReflRawSRV.Get(),
                                                 giGBufNormSRV.Get() };
        drawFs(giReflMixPS.Get(), giReflRTV.Get(), giReflMixCB.Get(), mixSrvs, 3, 0.35f, 0.0f);

        ID3D11SamplerState* nullSamp = nullptr;
        ctx->PSSetSamplers(1, 1, &nullSamp);
        giReflReady = true;
        return giReflSRV.Get();
    }

    bool createPostFX()
    {
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        auto compile = [&](const char* src, const char* entry, const char* profile,
                           ComPtr<ID3DBlob>& out) -> bool
        {
            ComPtr<ID3DBlob> err;
            if (FAILED(timedD3DCompile(src, strlen(src), entry, nullptr, nullptr,
                                  entry, profile, flags, 0, &out, &err)))
            {
                HE_LOG_ERROR(RHI, "%s",
                    (std::string("D3D11 PostFX '") + entry + "' failed: "
                     + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?")).c_str());
                return false;
            }
            return true;
        };
        ComPtr<ID3DBlob> vsB, tmB, fxB, brB, blB, btB, smB, uwB;
        if (!compile(kFSTriangleVS,   "main", "vs_5_0", vsB)) return false;
        if (!compile(kTonemapHLSL,    "main", "ps_5_0", tmB)) return false;
        if (!compile(kFxaaHLSL,       "main", "ps_5_0", fxB)) return false;
        if (!compile(kSmaaHLSL,       "main", "ps_5_0", smB)) return false;
        if (!compile(kAABlitHLSL,     "main", "ps_5_0", btB)) return false;
        if (!compile(kBloomBrightHLSL,"main", "ps_5_0", brB)) return false;
        if (!compile(kBloomBlurHLSL,  "main", "ps_5_0", blB)) return false;
        const std::string fogSrc = HE::withUnderwaterSurface(kUnderwaterFogHLSL, HE::SurfaceLang::HLSL);
        const bool underwaterCompiled = compile(fogSrc.c_str(), "main", "ps_5_0", uwB);
        ComPtr<ID3DBlob> mbvB, mbbB;   // motion blur: optional, a failure only switches it off
        const bool mbCompiled = compile(kMbVelocityHLSL, "main", "ps_5_0", mbvB) && compile(kMbBlurHLSL, "main", "ps_5_0", mbbB);
        ComPtr<ID3DBlob> ucB;
        std::string causticsSrc = HE::withUnderwaterSurface(kUnderwaterCausticsHLSL, HE::SurfaceLang::HLSL);
        causticsSrc.replace(causticsSrc.find("@TRAINS@"), 8, HE::causticsWaveTrainsList());
        const bool causticsCompiled = compile(causticsSrc.c_str(), "main", "ps_5_0", ucB);

        device->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &fsVS);
        device->CreatePixelShader (tmB->GetBufferPointer(), tmB->GetBufferSize(), nullptr, &tonemapPS);
        device->CreatePixelShader (fxB->GetBufferPointer(), fxB->GetBufferSize(), nullptr, &fxaaPS);
        device->CreatePixelShader (smB->GetBufferPointer(), smB->GetBufferSize(), nullptr, &smaaPS);
        device->CreatePixelShader (btB->GetBufferPointer(), btB->GetBufferSize(), nullptr, &aaBlitPS);
        device->CreatePixelShader (brB->GetBufferPointer(), brB->GetBufferSize(), nullptr, &bloomBrightPS);
        device->CreatePixelShader (blB->GetBufferPointer(), blB->GetBufferSize(), nullptr, &bloomBlurPS);
        if (underwaterCompiled)
            device->CreatePixelShader(uwB->GetBufferPointer(), uwB->GetBufferSize(), nullptr, &underwaterFogPS);
        if (causticsCompiled)
            device->CreatePixelShader(ucB->GetBufferPointer(), ucB->GetBufferSize(), nullptr, &underwaterCausticsPS);

        { D3D11_SAMPLER_DESC sd{};
          sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
          sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
          sd.MaxLOD = D3D11_FLOAT32_MAX;
          device->CreateSamplerState(&sd, &linearSampler); }

        { D3D11_DEPTH_STENCIL_DESC ds{};
          ds.DepthEnable = FALSE;
          device->CreateDepthStencilState(&ds, &noDepthDSS); }

        { D3D11_RASTERIZER_DESC rd{};
          rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE;
          device->CreateRasterizerState(&rd, &fsRastState); }

        { D3D11_BUFFER_DESC bd{};
          bd.ByteWidth = 16u; bd.Usage = D3D11_USAGE_DYNAMIC;
          bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
          device->CreateBuffer(&bd, nullptr, &postFxCB); }

        { D3D11_BUFFER_DESC bd{};
          bd.ByteWidth = 144u; bd.Usage = D3D11_USAGE_DYNAMIC;   // mat4 + 5 x float4, see kUnderwaterFogHLSL
          bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
          device->CreateBuffer(&bd, nullptr, &underwaterFogCB); }
        { D3D11_BLEND_DESC bd{};
          D3D11_RENDER_TARGET_BLEND_DESC& rt = bd.RenderTarget[0];
          rt.BlendEnable = TRUE;
          // Shader output is premultiplied (rgb = tint * fogAmount, a = fogAmount):
          // dst' = src*1 + dst*(1 - fogAmount) = mix(dst, tint, fogAmount) in one draw.
          rt.SrcBlend = D3D11_BLEND_ONE;       rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
          rt.SrcBlendAlpha = D3D11_BLEND_ONE;  rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
          rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
          rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
          device->CreateBlendState(&bd, &underwaterFogBlendState); }
        underwaterFogReady = underwaterCompiled && underwaterFogPS && underwaterFogCB
                           && underwaterFogBlendState && fsVS && noDepthDSS && fsRastState;
        { D3D11_BUFFER_DESC bd{};
          bd.ByteWidth = 176u; bd.Usage = D3D11_USAGE_DYNAMIC;   // mat4 + 7 x float4, see kUnderwaterCausticsHLSL
          bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
          device->CreateBuffer(&bd, nullptr, &underwaterCausticsCB); }
        underwaterCausticsReady = causticsCompiled && underwaterCausticsPS && underwaterCausticsCB
                                && underwaterFogBlendState && fsVS && noDepthDSS && fsRastState;
        if (mbCompiled)
        {
            device->CreatePixelShader(mbvB->GetBufferPointer(), mbvB->GetBufferSize(), nullptr, &mbVelocityPS);
            device->CreatePixelShader(mbbB->GetBufferPointer(), mbbB->GetBufferSize(), nullptr, &mbBlurPS);
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = 96u; bd.Usage = D3D11_USAGE_DYNAMIC;   // mat4 + 2 x float4, see kMbVelocityHLSL
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&bd, nullptr, &mbCB);
        }
        mbReady = mbVelocityPS && mbBlurPS && mbCB && fsVS && noDepthDSS && fsRastState;
        if (!mbReady) HE_LOG_WARN(RHI, "%s", "D3D11Renderer: motion blur unavailable (its shaders did not build)");

        // AMD FSR 1 (Fsr1Hlsl.h), AMD's headers through the include handler. Optional: without it there is no render
        // scale (sceneSizeFor, supportsRenderScale).
        {
            HE::hlsl::Fsr1Include inc;
            ComPtr<ID3DBlob> easuB, rcasB, err;
            auto compileFsr1 = [&](const char* src, ComPtr<ID3DBlob>& out) -> bool {
                if (SUCCEEDED(timedD3DCompile(src, strlen(src), "fsr1", nullptr, &inc, "main", "ps_5_0", flags, 0, &out, &err)))
                    return true;
                HE_LOG_ERROR(RHI, "D3D11Renderer: FSR 1 shader failed: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                return false;
            };
            if (compileFsr1(kFsr1EasuHLSL, easuB) && compileFsr1(kFsr1RcasHLSL, rcasB))
            {
                device->CreatePixelShader(easuB->GetBufferPointer(), easuB->GetBufferSize(), nullptr, &fsr1EasuPS);
                device->CreatePixelShader(rcasB->GetBufferPointer(), rcasB->GetBufferSize(), nullptr, &fsr1RcasPS);
                D3D11_BUFFER_DESC bd{};
                bd.ByteWidth = 64u; bd.Usage = D3D11_USAGE_DYNAMIC;   // con0..con3
                bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                device->CreateBuffer(&bd, nullptr, &fsr1CB);
            }
            if (!fsr1Ready()) HE_LOG_WARN(RHI, "%s", "D3D11Renderer: FSR 1 unavailable (no render scale)");
        }

        postFxReady = fsVS && tonemapPS && fxaaPS && smaaPS && aaBlitPS && bloomBrightPS && bloomBlurPS
                   && linearSampler && noDepthDSS && fsRastState && postFxCB;
        if (postFxReady) createTaaPipeline();
        return postFxReady;
    }

    // TAA (A2/A3): optional on top of the post chain. A failed compile logs
    // (through `compile` above's twin) and leaves taaReady() false — the AA
    // combo then greys TAA out and a saved TAA setting resolves to SMAA.
    void createTaaPipeline()
    {
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        auto compile = [&](const char* src, const char* entry, const char* profile,
                           ComPtr<ID3DBlob>& out) -> bool
        {
            ComPtr<ID3DBlob> err;
            if (FAILED(timedD3DCompile(src, strlen(src), entry, nullptr, nullptr,
                                  entry, profile, flags, 0, &out, &err)))
            {
                HE_LOG_ERROR(RHI, "D3D11Renderer: TAA shader '%s' failed: %s", entry,
                             err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                return false;
            }
            return true;
        };
        ComPtr<ID3DBlob> velVS, velPS, resPS, shpPS;
        if (!compile(kTaaVelocityHLSL, "VSVelocity", "vs_5_0", velVS)
         || !compile(kTaaVelocityHLSL, "PSVelocity", "ps_5_0", velPS)
         || !compile(kTaaResolveHLSL,  "main",       "ps_5_0", resPS)
         || !compile(kTaaSharpenHLSL,  "main",       "ps_5_0", shpPS))
            return;
        device->CreateVertexShader(velVS->GetBufferPointer(), velVS->GetBufferSize(), nullptr, &taaVelocityVS);
        device->CreatePixelShader (velPS->GetBufferPointer(), velPS->GetBufferSize(), nullptr, &taaVelocityPS);
        device->CreatePixelShader (resPS->GetBufferPointer(), resPS->GetBufferSize(), nullptr, &taaResolvePS);
        device->CreatePixelShader (shpPS->GetBufferPointer(), shpPS->GetBufferSize(), nullptr, &taaSharpenPS);

        { D3D11_BUFFER_DESC bd{};
          bd.ByteWidth = sizeof(HE::TaaVelocityConstants); bd.Usage = D3D11_USAGE_DYNAMIC;
          bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
          device->CreateBuffer(&bd, nullptr, &taaVelocityCB);
          // The static velocity is optional: without it every object draws its own, and the GPU cull leaves TAA frames to the CPU.
          ComPtr<ID3DBlob> svPS;
          bd.ByteWidth = 2 * sizeof(glm::mat4);
          if (compile(kTaaStaticVelHLSL, "main", "ps_5_0", svPS) && SUCCEEDED(device->CreateBuffer(&bd, nullptr, &taaStaticVelCB)))
              device->CreatePixelShader(svPS->GetBufferPointer(), svPS->GetBufferSize(), nullptr, &taaStaticVelPS); }

        // Test against the scene depth, never write it: the sky and the blended
        // tail after the velocity pass still test against the opaque depth.
        { D3D11_DEPTH_STENCIL_DESC ds{};
          ds.DepthEnable    = TRUE;
          ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
          ds.DepthFunc      = D3D11_COMPARISON_GREATER_EQUAL;   // reversed-Z
          device->CreateDepthStencilState(&ds, &taaVelocityDSS); }
    }

    void updatePostFxCB(const float (&data)[4])
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(context->Map(postFxCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        { std::memcpy(m.pData, data, 16); context->Unmap(postFxCB.Get(), 0); }
    }

    // Bright-pass + 10-pass ping-pong blur.  Returns the SRV of the bloom result
    // (bloomTex[0]) or dummyTexture if bloom resources are missing.
    ID3D11ShaderResourceView* runBloom(uint32_t bw, uint32_t bh)
    {
        GpuPassScope _passTimer(this, "Bloom");
        if (!bloomBrightPS || !bloomBlurPS || !bloomTex[0]) return dummyTexture.Get();
        auto* ctx = context.Get();

        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(fsVS.Get(), nullptr, 0);
        ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
        ctx->RSSetState(fsRastState.Get());
        ctx->PSSetSamplers(0, 1, linearSampler.GetAddressOf());
        ctx->VSSetConstantBuffers(0, 1, postFxCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, postFxCB.GetAddressOf());
        D3D11_VIEWPORT bvp{}; bvp.Width = float(bw); bvp.Height = float(bh); bvp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &bvp);

        // Bright pass: hdrSRV → bloomTex[0]
        { const float cb[4] = { bloomThreshold, bloomKnee, 0, 0 };
          updatePostFxCB(cb);
          ctx->OMSetRenderTargets(1, bloomRTV[0].GetAddressOf(), nullptr);
          ctx->PSSetShader(bloomBrightPS.Get(), nullptr, 0);
          ID3D11ShaderResourceView* s = hdrSRV.Get();
          ctx->PSSetShaderResources(0, 1, &s);
          ctx->Draw(3, 0); }
        { ID3D11RenderTargetView* n = nullptr; ctx->OMSetRenderTargets(1, &n, nullptr); }

        // 10 ping-pong Gaussian blur passes (5H + 5V); result lands in bloomTex[0].
        ctx->PSSetShader(bloomBlurPS.Get(), nullptr, 0);
        const float tw = 1.0f / float(bw), th = 1.0f / float(bh);
        bool horiz = true;
        for (int p = 0; p < 10; ++p)
        {
            const int dst = horiz ? 1 : 0, src = horiz ? 0 : 1;
            const float cb[4] = { tw, th, horiz ? 1.0f : 0.0f, 0.0f };
            updatePostFxCB(cb);
            ctx->OMSetRenderTargets(1, bloomRTV[dst].GetAddressOf(), nullptr);
            ID3D11ShaderResourceView* s = bloomSRV[src].Get();
            ctx->PSSetShaderResources(0, 1, &s);
            ctx->Draw(3, 0);
            { ID3D11RenderTargetView* n = nullptr; ctx->OMSetRenderTargets(1, &n, nullptr); }
            horiz = !horiz;
        }
        return bloomSRV[0].Get();
    }

    void createViewportRT(uint32_t w, uint32_t h)
    {
        if (viewportSRV) retiredViewportSRVs.push_back(std::move(viewportSRV));
        viewportRTV.Reset(); viewportSRV.Reset(); viewportTex.Reset();
        viewportDSV.Reset(); viewportDepth.Reset();

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage    = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &viewportTex))) return;
        device->CreateRenderTargetView(viewportTex.Get(), nullptr, &viewportRTV);
        device->CreateShaderResourceView(viewportTex.Get(), nullptr, &viewportSRV);

        // Typeless + DSV/SRV pair, same reason as createDepth (C1). At the scene size (smaller below a render scale of 1).
        viewportDSV.Reset();
        viewportDepthSRV.Reset();
        const uint32_t sw = sceneSizeFor(w), sh = sceneSizeFor(h);
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = sw; dd.Height = sh;
        dd.MipLevels = dd.ArraySize = 1;
        dd.Format = DXGI_FORMAT_R24G8_TYPELESS;
        dd.SampleDesc.Count = 1;
        dd.Usage    = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&dd, nullptr, &viewportDepth))) return;
        createDepthViews(viewportDepth.Get(), viewportDSV, viewportDepthSRV);

        viewportW = w;
        viewportH = h;
        sceneW = sw;
        sceneH = sh;
        createHDRTargets(sw, sh);
    }

    GpuMesh cube;

    RenderExtractor m_extractor;
    RenderWorld     m_renderWorld;
    // The camera's raster matrices (Thema 384 Schritt 3): reversed-Z (near 1, far 0), NDC y up like GL (HE::reversedZProjection).
    // Every camera pass draws with these and tests GREATER; whatever rebuilds a position from the depth inverts them.
    glm::mat4 CameraRasterProj() const { return HE::reversedZProjection(m_renderWorld.camera.projection); }
    glm::mat4 CameraRasterViewProj() const { return CameraRasterProj() * m_renderWorld.camera.view; }
    FrustumCuller   m_culler;
    RenderSorter    m_sorter;
    RenderGraph     m_renderGraph;
    CommandBuffer   m_cmds;
    std::vector<uint8_t>  m_visible;
    FrameCull             m_frameCull;   // refined bounds of the frame's walk, shared by every cull below
    std::vector<uint32_t> m_sortedIndices;
    std::unordered_map<HE::UUID, GpuMesh> meshCache;

    // ── MaterialComponent override + hot-reload (A2) ─────────────────────────
    // Override-material base-color textures cached by material UUID (parallel to the mesh's
    // baked texture): a draw's dc.materialAssetId, when its material is loaded, wins over the
    // mesh's baked texture — mirrors GL/Metal. srv==null caches the "loaded, no texture" result
    // (flat) so it isn't re-resolved every frame. Editor edits push UUIDs to the pending lists,
    // drained at DrawScene top; dropping the ComPtr is GPU-safe (the D3D11 runtime defers the
    // release until the GPU is done), so no manual retire is needed unlike D3D12/Vulkan.
    struct MaterialTex { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11ShaderResourceView> srv; };
    std::unordered_map<HE::UUID, MaterialTex> materialTexCache;
    std::vector<HE::UUID> pendingMatInval;
    std::vector<HE::UUID> pendingMeshInval;
    std::vector<HE::UUID> pendingMatWarmup; // WarmupMaterials queue → drainMaterialWarmup()

    void createRTV()
    {
        ComPtr<ID3D11Texture2D> bb;
        swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                             reinterpret_cast<void**>(bb.GetAddressOf()));
        device->CreateRenderTargetView(bb.Get(), nullptr, &rtv);
    }

    // Keep the swapchain at the window's client size. Without this the back
    // buffer, its RTV and the swapchain-path depth stayed at the Initialize
    // size forever: DXGI stretched them over the resized window while ImGui
    // laid itself out for the new DisplaySize (shrunk into a corner when the
    // window got smaller). Same check as D3D12Renderer: D3D has no VK_ERROR_OUT_OF_DATE_KHR,
    // so Render() asks every frame. Returns true on a resize.
    bool resizeSwapchainIfNeeded()
    {
        if (!swapchain || !hwnd) return false;
        RECT rc{};
        if (!GetClientRect(hwnd, &rc)) return false;
        const int w = static_cast<int>(rc.right - rc.left);
        const int h = static_cast<int>(rc.bottom - rc.top);
        // Minimised windows report 0x0, which is no legal buffer size: keep the
        // old buffers and pick the real size up once the window is restored.
        if (w <= 0 || h <= 0 || (w == width && h == height)) return false;
        if (w == resizeFailedW && h == resizeFailedH) return false;

        // ResizeBuffers fails with DXGI_ERROR_INVALID_CALL while anything still
        // references the back buffer: the RTV is left bound on the immediate
        // context by last frame's overlay, and D3D11 destroys released views
        // lazily — unbind, drop our reference, then flush.
        context->OMSetRenderTargets(0, nullptr, nullptr);
        rtv.Reset();
        context->Flush();
        const HRESULT hr = swapchain->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h),
                                                    DXGI_FORMAT_UNKNOWN, 0);
        // The old buffer survives a failed resize: re-view it either way, so a
        // refused size never leaves the next frame without a render target.
        createRTV();
        if (FAILED(hr))
        {
            resizeFailedW = w; resizeFailedH = h;
            HE_LOG_ERROR(RHI, "D3D11Renderer: ResizeBuffers(%dx%d) failed hr=0x%08X — keeping %dx%d",
                         w, h, static_cast<unsigned>(hr), width, height);
            return false;
        }

        width = w; height = h;
        resizeFailedW = resizeFailedH = 0;
        createDepth(w, h);   // the swapchain path draws the scene against it
        DXGI_SWAP_CHAIN_DESC d{};
        swapchain->GetDesc(&d);
        HE_LOG_INFO(RHI, "D3D11Renderer: swapchain resized to %ux%u (client %dx%d)",
                    d.BufferDesc.Width, d.BufferDesc.Height, w, h);
        return true;
    }

    // Checkpoint C1 of docs/decals-cross-backend-plan.md: the scene depth has to be
    // readable as a texture, not just writable as a depth target — the screen-space
    // decal pass reconstructs world positions from it. A DEPTH format cannot carry an
    // SRV, so the resource is TYPELESS and the two views name the concrete formats
    // (the shadow map two functions down has done exactly this all along). Precision
    // and stencil are unchanged: the same 24-bit depth + 8-bit stencil bits, only
    // reachable from a pixel shader now.
    void createDepth(int w, int h)
    {
        dsv.Reset();
        depthSRV.Reset();
        depthTex.Reset();
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width            = static_cast<UINT>(w);
        dd.Height           = static_cast<UINT>(h);
        dd.MipLevels        = 1;
        dd.ArraySize        = 1;
        dd.Format           = DXGI_FORMAT_R24G8_TYPELESS;
        dd.SampleDesc.Count = 1;
        dd.Usage            = D3D11_USAGE_DEFAULT;
        dd.BindFlags        = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&dd, nullptr, &depthTex))) return;
        createDepthViews(depthTex.Get(), dsv, depthSRV);
    }

    // The DSV/SRV pair over a typeless R24G8 depth resource. A typeless resource
    // REJECTS a null view desc, so both descs are explicit.
    void createDepthViews(ID3D11Texture2D* tex,
                          ComPtr<ID3D11DepthStencilView>&   outDSV,
                          ComPtr<ID3D11ShaderResourceView>& outSRV)
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC dvd{};
        dvd.Format        = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        device->CreateDepthStencilView(tex, &dvd, &outDSV);

        D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
        svd.Format              = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; // depth in .r, 0..1
        svd.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
        svd.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(tex, &svd, &outSRV);
    }

    bool createPipeline()
    {
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        ComPtr<ID3DBlob> vsBlob, psBlob, err;
        const std::string sceneSource = std::string(kSkyFuncHLSL) + kSceneHLSL;
        if (FAILED(timedD3DCompile(sceneSource.c_str(), sceneSource.size(), "scene", nullptr, nullptr,
                              "VSMain", "vs_5_0", flags, 0, &vsBlob, &err)))
        {
            HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: VS compile failed: ")
                + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
            return false;
        }
        if (FAILED(timedD3DCompile(sceneSource.c_str(), sceneSource.size(), "scene", nullptr, nullptr,
                              "PSMain", "ps_5_0", flags, 0, &psBlob, &err)))
        {
            HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: PS compile failed: ")
                + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
            return false;
        }
        device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs);
        device->CreatePixelShader (psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps);

        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "INSTANCEIX", 0, DXGI_FORMAT_R32_UINT, k_instanceIdSlot, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        // Made against the instanced twin's inputs below, the plain shaders' and one more.
        ComPtr<ID3DBlob> ivsBlob;
        const bool instOk = SUCCEEDED(timedD3DCompile(sceneSource.c_str(), sceneSource.size(), "scene", nullptr, nullptr,
                                                      "VSMainInstanced", "vs_5_0", flags, 0, &ivsBlob, &err));
        ID3DBlob* ilBlob = instOk ? ivsBlob.Get() : vsBlob.Get();
        device->CreateInputLayout(layout, instOk ? 4 : 3, ilBlob->GetBufferPointer(), ilBlob->GetBufferSize(), &inputLayout);

        // Depth-only vertex shader for the shadow pass.
        ComPtr<ID3DBlob> dvsBlob;
        if (SUCCEEDED(timedD3DCompile(sceneSource.c_str(), sceneSource.size(), "scene", nullptr, nullptr,
                                 "VSDepth", "vs_5_0", flags, 0, &dvsBlob, &err)))
            device->CreateVertexShader(dvsBlob->GetBufferPointer(), dvsBlob->GetBufferSize(), nullptr, &depthVS);
        // Its instanced twin (one draw per same-mesh caster run, reads t3 like
        // VSMainInstanced). Optional: without it every run loops through VSDepth.
        ComPtr<ID3DBlob> divsBlob;
        if (SUCCEEDED(timedD3DCompile(sceneSource.c_str(), sceneSource.size(), "scene", nullptr, nullptr,
                                 "VSDepthInstanced", "vs_5_0", flags, 0, &divsBlob, &err)))
            device->CreateVertexShader(divsBlob->GetBufferPointer(), divsBlob->GetBufferSize(),
                                       nullptr, &depthVSInstanced);
        else
            HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: VSDepthInstanced compile failed: ")
                + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());

        // Instanced geometry VS (A3) + the per-instance {mvp,model} structured buffer
        // it reads at t3 (dynamic, refilled per instanced batch via MAP_WRITE_DISCARD).
        if (instOk)
        {
            device->CreateVertexShader(ivsBlob->GetBufferPointer(), ivsBlob->GetBufferSize(), nullptr, &vsInstanced);
            ensureInstanceIds(k_maxInstances);
            D3D11_BUFFER_DESC ibd{};
            ibd.ByteWidth           = k_maxInstances * k_instStride;
            ibd.Usage               = D3D11_USAGE_DYNAMIC;
            ibd.BindFlags           = D3D11_BIND_SHADER_RESOURCE;
            ibd.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
            ibd.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            ibd.StructureByteStride = k_instStride;
            if (SUCCEEDED(device->CreateBuffer(&ibd, nullptr, &instanceSB)))
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC isd{};
                isd.Format              = DXGI_FORMAT_UNKNOWN; // required for a structured-buffer SRV
                isd.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
                isd.Buffer.FirstElement = 0;
                isd.Buffer.NumElements  = k_maxInstances;
                device->CreateShaderResourceView(instanceSB.Get(), &isd, &instanceSRV);
            }
        }
        else
        {
            HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: VSMainInstanced compile "
                "failed: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
        }

        // Clustered-lighting lists (t18..t20): dynamic structured buffers at the
        // LightPacking caps, refilled per frame with MAP_WRITE_DISCARD like the
        // instance buffer above. All three or none — the scene shader reads
        // them together whenever uClusterParams.x > 0.
        {
            auto makeSB = [&](UINT elements, UINT stride, ComPtr<ID3D11Buffer>& sb,
                              ComPtr<ID3D11ShaderResourceView>& srv) -> bool
            {
                D3D11_BUFFER_DESC bd{};
                bd.ByteWidth           = elements * stride;
                bd.Usage               = D3D11_USAGE_DYNAMIC;
                bd.BindFlags           = D3D11_BIND_SHADER_RESOURCE;
                bd.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
                bd.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                bd.StructureByteStride = stride;
                if (FAILED(device->CreateBuffer(&bd, nullptr, &sb))) return false;
                D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
                sd.Format              = DXGI_FORMAT_UNKNOWN;
                sd.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
                sd.Buffer.FirstElement = 0;
                sd.Buffer.NumElements  = elements;
                return SUCCEEDED(device->CreateShaderResourceView(sb.Get(), &sd, &srv));
            };
            const bool ok =
                makeSB(static_cast<UINT>(HE::kMaxClusteredLights) * 4u, sizeof(glm::vec4),
                       clusterLightSB, clusterLightSRV)
             && makeSB(static_cast<UINT>(HE::kClusterCount), sizeof(glm::uvec2),
                       clusterGridSB, clusterGridSRV)
             && makeSB(static_cast<UINT>(HE::kMaxClusterIndices), sizeof(uint32_t),
                       clusterIdxSB, clusterIdxSRV);
            if (!ok)
            {
                clusterLightSRV.Reset(); clusterGridSRV.Reset(); clusterIdxSRV.Reset();
                forwardClustered = false;
                HE_LOG_WARN(RHI, "%s", "D3D11Renderer: cluster light buffers failed — "
                                       "staying on the 8-light window");
            }
            // The raw twins for graph materials (t24..t26). All three or none;
            // without them graph materials keep the window variant (fragment()).
            if (ok)
            {
                const bool rawOk =
                    HE::d3d11mat::CreateClusterRawBuffer(device.Get(),
                        static_cast<UINT>(HE::kMaxClusteredLights) * 4u * sizeof(glm::vec4),
                        &clusterLightRaw, &clusterLightRawSRV)
                 && HE::d3d11mat::CreateClusterRawBuffer(device.Get(),
                        static_cast<UINT>(HE::kClusterCount) * sizeof(glm::uvec2),
                        &clusterGridRaw, &clusterGridRawSRV)
                 && HE::d3d11mat::CreateClusterRawBuffer(device.Get(),
                        static_cast<UINT>(HE::kMaxClusterIndices) * sizeof(uint32_t),
                        &clusterIdxRaw, &clusterIdxRawSRV);
                if (!rawOk)
                {
                    clusterLightRawSRV.Reset(); clusterGridRawSRV.Reset(); clusterIdxRawSRV.Reset();
                    HE_LOG_WARN(RHI, "%s", "D3D11Renderer: raw cluster light buffers failed — "
                                           "graph materials stay on the 8-light window");
                }
            }
            // HE_FORWARD_CLUSTER=0 keeps the mixed 8-light window (A/B guard,
            // the forward twin of Metal's HE_DEFERRED_CLUSTER).
            if (const char* cl = std::getenv("HE_FORWARD_CLUSTER"); cl && *cl && std::atoi(cl) == 0)
                forwardClustered = false;
        }

        // Cascade shadow-map array (kCsmCascades slices) + the state the two
        // shadow stages need: a point/clamp sampler for the PCF taps and a
        // rasterizer with depth bias for the caster pass (GL: glPolygonOffset
        // (2, 4); Metal: setDepthBias — D3D11 had none, so single-map acne
        // was masked only by the old, much larger receiver bias).
        createShadowArray();
        // Local (point/spot) shadow atlas — fixed size, built once. Rendering
        // gates on the SRV, so a failure just leaves local shadows off.
        createLocalShadowArray();
        {
            D3D11_SAMPLER_DESC ssd{};
            ssd.Filter         = D3D11_FILTER_MIN_MAG_MIP_POINT;
            ssd.AddressU = ssd.AddressV = ssd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            ssd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            ssd.MaxLOD         = D3D11_FLOAT32_MAX;
            device->CreateSamplerState(&ssd, &shadowSampler);

            D3D11_RASTERIZER_DESC srd{};
            srd.FillMode             = D3D11_FILL_SOLID;
            srd.CullMode             = D3D11_CULL_NONE; // as the scene state: winding is not guaranteed
            srd.DepthClipEnable      = TRUE;
            srd.DepthBias            = 4;
            srd.SlopeScaledDepthBias = 2.0f;
            srd.DepthBiasClamp       = 0.0f;
            device->CreateRasterizerState(&srd, &shadowRasterState);
        }

        auto makeCB = [&](UINT bytes, ComPtr<ID3D11Buffer>& out)
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (bytes + 15u) & ~15u; // 16-byte multiple
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&bd, nullptr, &out);
        };
        makeCB(sizeof(PerObjectCB), perObjectCB);
        makeCB(sizeof(PerFrameCB),  perFrameCB);

        D3D11_SAMPLER_DESC sd{};
        sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxLOD   = D3D11_FLOAT32_MAX;
        device->CreateSamplerState(&sd, &samplerFull);
        sd.MinLOD   = textureMinLod;
        device->CreateSamplerState(&sd, &sampler);

        // Reversed-Z: every camera pass rasterises with HE::reversedZProjection (near 1, far 0), clears the depth to 0 and
        // so tests GREATER. The shadow maps are not camera passes: standard 0..1 (kD3DClipFix), LESS, cleared to 1.
        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable    = TRUE;
        dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        dsd.DepthFunc      = D3D11_COMPARISON_LESS;
        device->CreateDepthStencilState(&dsd, &shadowDepthState);
        dsd.DepthFunc      = D3D11_COMPARISON_GREATER;
        device->CreateDepthStencilState(&dsd, &depthState);

        { D3D11_DEPTH_STENCIL_DESC ro = dsd;
          ro.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
          device->CreateDepthStencilState(&ro, &depthReadOnlyState); }

        { D3D11_BLEND_DESC bd{};
          auto& rt = bd.RenderTarget[0];
          rt.BlendEnable    = TRUE;
          rt.SrcBlend       = D3D11_BLEND_SRC_ALPHA;
          rt.DestBlend      = D3D11_BLEND_INV_SRC_ALPHA;
          rt.BlendOp        = D3D11_BLEND_OP_ADD;
          rt.SrcBlendAlpha  = D3D11_BLEND_ONE;
          rt.DestBlendAlpha = D3D11_BLEND_ZERO;
          rt.BlendOpAlpha   = D3D11_BLEND_OP_ADD;
          rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
          device->CreateBlendState(&bd, &alphaBlendState); }

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE; // meshes aren't guaranteed a consistent winding
        rd.DepthClipEnable = TRUE;
        device->CreateRasterizerState(&rd, &rasterState);

        // 1×1 white fallback texture so the sampler always has something bound.
        {
            const uint32_t white = 0xFFFFFFFFu;
            D3D11_TEXTURE2D_DESC td{};
            td.Width = td.Height = 1; td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA srd{}; srd.pSysMem = &white; srd.SysMemPitch = 4;
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(device->CreateTexture2D(&td, &srd, &tex)))
            {
                device->CreateShaderResourceView(tex.Get(), nullptr, &dummyTexture);
                // The same white texel, viewed as a one-slice array.
                D3D11_SHADER_RESOURCE_VIEW_DESC ad{};
                ad.Format = td.Format;
                ad.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
                ad.Texture2DArray.MipLevels = 1;
                ad.Texture2DArray.ArraySize = 1;
                device->CreateShaderResourceView(tex.Get(), &ad, &dummyArrayTexture);
            }
        }
        // Each sub-step timed on its own ([startup] D3D11 phase=…, Thema 196).
        using HE::d3dtiming::Phase;
        { Phase t("D3D11", "createPostFX");            createPostFX(); }
        { Phase t("D3D11", "createSSAOPipeline");      createSSAOPipeline(); }
        { Phase t("D3D11", "createSkyPipeline");       createSkyPipeline(); }
        { Phase t("D3D11", "createDebugLinePipeline"); createDebugLinePipeline(); }
        { Phase t("D3D11", "createSkinnedPipeline");   createSkinnedPipeline(); }
        { Phase t("D3D11", "createUIPipeline");        createUIPipeline(); }
        { Phase t("D3D11", "createMaterialResources"); createMaterialResources(); } // A4: node-graph material CBs + sampler
        // GI up front rather than on the first GI draw. Two reasons: the shader
        // compile is the expensive part and belongs in init, not in a frame; and
        // a compile failure here clears giSupported BEFORE GetCapabilities() is
        // first read, so the editor's GI toggle reflects reality from the start.
        // Idempotent (giPipelinesBuilt), so the lazy call in runGiShadow is a no-op.
        { Phase t("D3D11", "createGiPipelines");       createGiPipelines(); }
        // The deferred path likewise (Thema 150): supportsDeferredRendering must be
        // true before the editor first asks, and only if the resolve really built.
        { Phase t("D3D11", "createDeferredPipelines"); createDeferredPipelines(); }
        return vs && ps && inputLayout && perObjectCB && perFrameCB && sampler;
    }

    void uploadBuffers(GpuMesh& mesh, const std::vector<float>& interleaved,
                       const std::vector<uint32_t>& indices)
    {
        meshStreamCounters().meshUploads.fetch_add(1, std::memory_order_relaxed);
        meshStreamCounters().meshUploadBytes.fetch_add(
            interleaved.size() * sizeof(float) + indices.size() * sizeof(uint32_t), std::memory_order_relaxed);
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = static_cast<UINT>(interleaved.size() * sizeof(float));
        vbd.Usage     = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vinit{}; vinit.pSysMem = interleaved.data();
        device->CreateBuffer(&vbd, &vinit, &mesh.vbuf);

        D3D11_BUFFER_DESC ibd{};
        ibd.ByteWidth = static_cast<UINT>(indices.size() * sizeof(uint32_t));
        ibd.Usage     = D3D11_USAGE_IMMUTABLE;
        ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA iinit{}; iinit.pSysMem = indices.data();
        device->CreateBuffer(&ibd, &iinit, &mesh.ibuf);

        mesh.indexCount = static_cast<UINT>(indices.size());
    }

    void createCube()
    {
        // pos3 + normal3 + uv2, matching the shared interleaved layout.
        static const float v[] = {
             0.5f,-0.5f,-0.5f, 1,0,0, 0,0,   0.5f, 0.5f,-0.5f, 1,0,0, 0,0,   0.5f, 0.5f, 0.5f, 1,0,0, 0,0,   0.5f,-0.5f, 0.5f, 1,0,0, 0,0,
            -0.5f,-0.5f, 0.5f,-1,0,0, 0,0,  -0.5f, 0.5f, 0.5f,-1,0,0, 0,0,  -0.5f, 0.5f,-0.5f,-1,0,0, 0,0,  -0.5f,-0.5f,-0.5f,-1,0,0, 0,0,
            -0.5f, 0.5f,-0.5f, 0,1,0, 0,0,  -0.5f, 0.5f, 0.5f, 0,1,0, 0,0,   0.5f, 0.5f, 0.5f, 0,1,0, 0,0,   0.5f, 0.5f,-0.5f, 0,1,0, 0,0,
            -0.5f,-0.5f, 0.5f, 0,-1,0,0,0,  -0.5f,-0.5f,-0.5f, 0,-1,0,0,0,   0.5f,-0.5f,-0.5f, 0,-1,0,0,0,   0.5f,-0.5f, 0.5f, 0,-1,0,0,0,
            -0.5f,-0.5f, 0.5f, 0,0,1, 0,0,   0.5f,-0.5f, 0.5f, 0,0,1, 0,0,   0.5f, 0.5f, 0.5f, 0,0,1, 0,0,  -0.5f, 0.5f, 0.5f, 0,0,1, 0,0,
             0.5f,-0.5f,-0.5f, 0,0,-1,0,0,  -0.5f,-0.5f,-0.5f, 0,0,-1,0,0,  -0.5f, 0.5f,-0.5f, 0,0,-1,0,0,   0.5f, 0.5f,-0.5f, 0,0,-1,0,0,
        };
        static const uint32_t idx[] = {
             0, 2, 1,  0, 3, 2,    4, 6, 5,  4, 7, 6,
             8,10, 9,  8,11,10,   12,14,13, 12,15,14,
            16,18,17, 16,19,18,   20,22,21, 20,23,22,
        };
        std::vector<float>    verts(v, v + sizeof(v) / sizeof(float));
        std::vector<uint32_t> indices(idx, idx + sizeof(idx) / sizeof(uint32_t));
        uploadBuffers(cube, verts, indices);
        cube.localBounds.expand({ -0.5f, -0.5f, -0.5f });
        cube.localBounds.expand({  0.5f,  0.5f,  0.5f });
    }

    // Create an immutable base-color texture + SRV from a cooked TextureAsset — RGBA8
    // or a block format (BC7/BC3/BC1/BC4/BC5) — with its full pre-baked mip chain (one immutable
    // subresource per level). Returns a null SRV when the asset is unusable or this
    // device can't sample the shipped format (→ flat). Shared by every base-color
    // upload site (static/skeletal mesh, override material). Block formats need no
    // runtime mip generation; the cook baked every level.
    //
    // TextureAsset::srgb (the importer's colour-vs-data decision) selects the
    // _SRGB twin of each DXGI format: the sampler then decodes to linear, so colour
    // textures shade in linear light and only the tonemap's gamma encode re-curves
    // them. The twins share block/byte layout, so pitch math and the support check
    // are unchanged; the null SRV desc below inherits the resource format.
    //
    // asArray (Thema 158) = a Texture2DArray SRV for a sampler2DArray heTexP slot: every
    // slice of a texture-array asset (RGBA8 or a block format, HE::buildTextureArray layout -- slice-major,
    // which IS D3D's subresource order), or a plain 2D asset as one slice. An array
    // asset WITHOUT asArray reads its leading bytes, i.e. slice 0, as a 2D texture.
    // honourSrgb = false uploads an sRGB-flagged texture UNORM anyway (bytes sampled
    // as they are): the UI pass wants that, see resolveUITexture.
    ComPtr<ID3D11ShaderResourceView> createAlbedoSRV(const TextureAsset* tex, bool asArray = false,
                                                     bool honourSrgb = true)
    {
        ComPtr<ID3D11ShaderResourceView> srv;
        if (!tex || tex->data.empty() || tex->channels != 4 || tex->width == 0 || tex->height == 0)
            return srv;
        const UINT layers = asArray ? std::max<UINT>(1, tex->layers) : 1;
        if (layers > 1 && !HE::textureArrayPayloadValid(*tex)) return srv;

        const bool srgb = tex->srgb && honourSrgb;
        DXGI_FORMAT fmt; bool isBlock;
        switch (tex->format)
        {
        case TextureFormat::RGBA8: fmt = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM; isBlock = false; break;
        case TextureFormat::BC7:   fmt = srgb ? DXGI_FORMAT_BC7_UNORM_SRGB      : DXGI_FORMAT_BC7_UNORM;      isBlock = true;  break;
        case TextureFormat::BC3:   fmt = srgb ? DXGI_FORMAT_BC3_UNORM_SRGB      : DXGI_FORMAT_BC3_UNORM;      isBlock = true;  break;
        case TextureFormat::BC1:   fmt = srgb ? DXGI_FORMAT_BC1_UNORM_SRGB      : DXGI_FORMAT_BC1_UNORM;      isBlock = true;  break;
        // BC4 / BC5 have no sRGB twin: they carry data (single channel, normal XY).
        case TextureFormat::BC4:   fmt = DXGI_FORMAT_BC4_UNORM; isBlock = true; break;
        case TextureFormat::BC5:   fmt = DXGI_FORMAT_BC5_UNORM; isBlock = true; break;
        default: return srv; // ASTC / unknown → D3D can't sample it
        }
        // BC is core on FL11, but stay defensive: skip if the driver can't sample it.
        // A format the CPU can expand (BC1/BC3/BC4/BC5) is uploaded as RGBA8 instead.
        if (isBlock)
        {
            UINT sup = 0;
            if (FAILED(device->CheckFormatSupport(fmt, &sup)) ||
                !(sup & D3D11_FORMAT_SUPPORT_TEXTURE2D))
            {
                TextureAsset rgba;
                if (!HE::textureFormatCpuDecodable(tex->format) || !HE::decodeTextureToRGBA8(*tex, rgba))
                    return srv;
                HE_LOG_WARN(RHI, "D3D11Renderer: device can't sample %s textures; uploading them as RGBA8",
                            textureFormatName(tex->format));
                return createAlbedoSRV(&rgba, asArray, honourSrgb);
            }
        }

        const UINT mips = tex->mipLevels > 0 ? tex->mipLevels : 1;
        // One immutable subresource per mip (level 0 first), per slice (D3D order:
        // subresource = mip + slice * mips). Row pitch: block formats are
        // blocks-per-row × the block size (8 B BC1/BC4, 16 B otherwise); RGBA8 is
        // width × 4 B. The slices of an array are stored back to back, each with its chain.
        const UINT blockBytes = textureFormatBlockBytes(tex->format);
        std::vector<D3D11_SUBRESOURCE_DATA> srd(static_cast<size_t>(mips) * layers);
        size_t off = 0;
        for (UINT s = 0; s < layers; ++s)
        {
            UINT lw = static_cast<UINT>(tex->width), lh = static_cast<UINT>(tex->height);
            for (UINT l = 0; l < mips; ++l)
            {
                const UINT rowPitch = isBlock ? ((lw + 3) / 4) * blockBytes : lw * 4;
                const size_t bytes  = textureLevelBytes(tex->format, lw, lh);
                if (off + bytes > tex->data.size()) return {}; // truncated payload
                D3D11_SUBRESOURCE_DATA& d = srd[static_cast<size_t>(s) * mips + l];
                d.pSysMem          = tex->data.data() + off;
                d.SysMemPitch      = rowPitch;
                d.SysMemSlicePitch = 0;
                off += bytes; lw = lw > 1 ? (lw >> 1) : 1; lh = lh > 1 ? (lh >> 1) : 1;
            }
        }

        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(tex->width); td.Height = static_cast<UINT>(tex->height);
        td.MipLevels = mips; td.ArraySize = layers;
        td.Format = fmt; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> t;
        if (SUCCEEDED(device->CreateTexture2D(&td, srd.data(), &t)))
        {
            if (asArray)
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
                vd.Format = fmt;
                vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
                vd.Texture2DArray.MipLevels = mips;
                vd.Texture2DArray.ArraySize = layers;
                device->CreateShaderResourceView(t.Get(), &vd, &srv);
            }
            else
                device->CreateShaderResourceView(t.Get(), nullptr, &srv);
        }
        return srv;
    }

    // The upload every call site goes through: brings back bytes an earlier upload released,
    // uploads, and lets the content manager free a block-compressed texture's CPU copy (the
    // shipped game holds each texture once; see ContentManager::releaseCpuPixels). The
    // texture is IMMUTABLE and CreateTexture2D copies the initial data before it returns, so
    // the bytes are dead weight the moment an SRV came back.
    ComPtr<ID3D11ShaderResourceView> createAlbedoSRVReleasing(ContentManager* cm, const TextureAsset* tex,
                                                              bool asArray = false, bool honourSrgb = true)
    {
        if (cm && tex && tex->data.empty()) tex = cm->restoreCpuPixels(tex->id);
        ComPtr<ID3D11ShaderResourceView> srv = createAlbedoSRV(tex, asArray, honourSrgb);
        if (cm && tex && srv) cm->releaseCpuPixels(tex->id);
        return srv;
    }

    // Resolve an OVERRIDE material's base-color texture (dc.materialAssetId), cached by material
    // UUID. Returns true iff the material asset is loaded (outSrv is its SRV, or null when the
    // override material has no texture → flat, NOT the baked texture — exactly like GL); false
    // only while the material asset isn't loaded (retry next frame). Mirrors GL's
    // ResolveMaterialTexture: getMaterial + cache even the no-texture result.
    bool resolveMaterialOverride(const HE::UUID& materialId, ContentManager* cm,
                                 ID3D11ShaderResourceView*& outSrv)
    {
        outSrv = nullptr;
        if (materialId == HE::UUID{} || !cm) return false;
        if (auto it = materialTexCache.find(materialId); it != materialTexCache.end())
        { outSrv = it->second.srv.Get(); return true; }
        const MaterialAsset* mat = cm->getMaterial(materialId);
        if (!mat) return false; // not loaded yet — retry next frame without caching
        MaterialTex entry;
        const HE::UUID    texId0   = mat->textureIds.empty()   ? HE::UUID{}    : mat->textureIds[0];
        const std::string texPath0 = mat->texturePaths.empty() ? std::string{} : mat->texturePaths[0];
        // RGBA8 + cooked BC7/BC3 with the pre-baked mip chain (skips a block format
        // this device can't sample).
        entry.srv = createAlbedoSRVReleasing(cm, cm->resolveTextureRef(texId0, texPath0));
        outSrv = entry.srv.Get(); // null when the override material has no usable texture
        materialTexCache.emplace(materialId, std::move(entry));
        return true;
    }

    // ── A4: node-graph material resources ────────────────────────────────────
    // Three dynamic constant buffers (HeLighting 64 B, U 176 B, HeParams 256 B) filled via
    // Map(WRITE_DISCARD) exactly like the built-in perObject/perFrame CBs, plus a linear-wrap
    // sampler for heTex0 + heTexP0..3. No PSO/root-sig — D3D11 sets shaders/CBs/SRVs/samplers
    // individually. Always compiled in: the shaders come either from the pak's
    // precompiled variants or from the runtime cross-compile, and only the second one
    // needs HE_HAVE_SHADERC (ShaderCompilerStub.cpp explains the flavour split).
    void createMaterialResources()
    {
        auto makeCB = [&](UINT bytes, ComPtr<ID3D11Buffer>& out) -> bool {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (bytes + 15u) & ~15u; // 16-byte multiple (64/176/256 already aligned)
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &out));
        };
        // Create all three unconditionally (no short-circuit), then AND the results.
        // Sized to the FULL Lighting struct — this was 64 (the v1 sun-only block)
        // while the fill memcpy'd sizeof(Lighting), overflowing the mapped
        // allocation ever since the v2 8-light window landed.
        const bool cbLight = makeCB(sizeof(HE::MaterialShaderLibrary::Lighting), m_matLightCB);
        const bool cbObj   = makeCB(176, m_matObjCB);   // U
        const bool cbParam = makeCB(HE::kMatParamBytes, m_matParamCB); // HeParams
        const bool cbUI    = makeCB(sizeof(HE::d3dui::HeUIBlock), m_matUICB); // HeUI (UI quads)
        D3D11_SAMPLER_DESC sd{};
        sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.MaxLOD   = D3D11_FLOAT32_MAX;
        sd.MinLOD   = textureMinLod;
        const bool sampOk = SUCCEEDED(device->CreateSamplerState(&sd, &m_matSampler));
        // The weightmap's own sampler (linear-clamp, s0 during the draw). Not
        // giLinearClamp: that one only exists once the GI path initialised.
        const D3D11_SAMPLER_DESC wsd = HE::d3d11mat::WeightmapSamplerDesc();
        const bool wSampOk = SUCCEEDED(device->CreateSamplerState(&wsd, &m_matWeightSampler));
        m_matReady = cbLight && cbObj && cbParam && cbUI && sampOk && wSampOk;
        Logger::LogTo(HE::Log::Cat::RHI, m_matReady ? Logger::LogLevel::Info : Logger::LogLevel::Error,
            m_matReady ? "D3D11Renderer: A4 material resources created"
                       : "D3D11Renderer: A4 material resource allocation failed");

        // The sky cube for heSkyEnv (Thema 126). Optional: without it graph
        // materials keep fog.z = 0 — flat ambient, no specular IBL, no fog,
        // exactly the state before the cube existed — so a failure does not
        // touch m_matReady. Filled by the first updateSkyEnvCube.
        const D3D11_TEXTURE2D_DESC td = HE::d3d11mat::SkyEnvCubeDesc(static_cast<UINT>(k_skyEnvFace));
        const D3D11_SHADER_RESOURCE_VIEW_DESC cv = HE::d3d11mat::SkyEnvCubeSrvDesc();
        if (FAILED(device->CreateTexture2D(&td, nullptr, &m_skyEnvTex)) ||
            FAILED(device->CreateShaderResourceView(m_skyEnvTex.Get(), &cv, &m_skyEnvSRV)))
        {
            HE_LOG_WARN(RHI, "%s", "D3D11Renderer: sky environment cube unavailable — graph materials keep flat ambient");
            m_skyEnvSRV.Reset();
            m_skyEnvTex.Reset();
        }
        m_skyEnvValid = false;
    }

    // Re-bake the heSkyEnv cube when the sun moved — GL's UpdateSkyEnvCube with
    // the same 2e-3 dead-band (≈0.11°, invisible on a low-frequency ambient
    // cube, but it halves the rebuild rate under day-night auto-advance). The
    // bake is the shared row function, parallel over (face, row) like
    // GL/Metal/Vulkan; the upload is one UpdateSubresource per face. Runs on
    // the immediate context before the frame's first material draw, so no
    // draw of this frame can see a half-written cube.
    void updateSkyEnvCube(ID3D11DeviceContext* ctx, const glm::vec3& sunDir)
    {
        if (!m_skyEnvTex) return;
        if (m_skyEnvValid && glm::distance(sunDir, m_skyEnvSunDir) < 2.0e-3f) return;

        constexpr int N = k_skyEnvFace;
        std::vector<float> px(static_cast<size_t>(N) * N * 6 * 4);
        parallel_for(static_cast<size_t>(6) * N, [&](size_t idx)
        {
            const int f = static_cast<int>(idx / N);
            const int t = static_cast<int>(idx % N);
            HE::BuildSkyEnvFaceRow(N, f, t, sunDir, &px[((static_cast<size_t>(f) * N + t) * N) * 4]);
        }, "SkyEnvBake", 1);
        std::vector<uint16_t> half(px.size());
        for (size_t i = 0; i < px.size(); ++i)
            half[i] = glm::packHalf1x16(px[i]);

        // Face order and texel layout go in unchanged (UploadSkyEnvCube; the
        // WARP orientation case in test_material_graph.cpp samples it back).
        HE::d3d11mat::UploadSkyEnvCube(ctx, m_skyEnvTex.Get(), static_cast<UINT>(N), half.data());
        m_skyEnvSunDir = sunDir;
        m_skyEnvValid  = true;
    }

    // Displacement (Thema 207): the hull + domain shells for one body, FXC hs_5_0 /
    // ds_5_0. Cross-compiled even next to a baked pair (a pak carries no
    // tessellation stages yet), so without shaderc the material draws untessellated.
    // Any failure leaves both null and logs once per shader set — the fallback,
    // never a missing draw.
    void buildTessStages(const std::string& disp, UINT cflags, MatShaders& sh)
    {
        using Backend = HE::MaterialShaderLibrary::Backend;
        const uint64_t dh = std::hash<std::string>{}(disp);
        const HE::MaterialShaderLibrary::Compiled& hc = m_matShaderLib.tessControl(dh, disp, Backend::HLSL);
        const HE::MaterialShaderLibrary::Compiled& dc = m_matShaderLib.tessEval(dh, disp, Backend::HLSL);
        std::string why = hc.log + dc.log;
        ComPtr<ID3DBlob> hsb, dsb, err;
        if (hc.ok && dc.ok)
        {
            if (FAILED(D3DCompile(hc.source.c_str(), hc.source.size(), "matHS", nullptr, nullptr,
                                  HE::MaterialShaderLibrary::kHlslHullEntry, "hs_5_0", cflags, 0, &hsb, &err)))
                why += std::string("hs_5_0: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "");
            else if (FAILED(D3DCompile(dc.source.c_str(), dc.source.size(), "matDS", nullptr, nullptr,
                                       HE::MaterialShaderLibrary::kHlslDomainEntry, "ds_5_0", cflags, 0, &dsb, &err)))
                why += std::string("ds_5_0: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "");
            else if (FAILED(device->CreateHullShader(hsb->GetBufferPointer(), hsb->GetBufferSize(), nullptr, &sh.hs))
                  || FAILED(device->CreateDomainShader(dsb->GetBufferPointer(), dsb->GetBufferSize(), nullptr, &sh.ds)))
                why += "shader-object creation failed";
        }
        if (sh.hs && sh.ds)
        {
            HE_LOG_INFO(RHI, "%s", "D3D11Renderer: built a tessellated material shader set (Displacement pin)");
            return;
        }
        sh.hs.Reset(); sh.ds.Reset();
        HE_LOG_WARN(RHI, "%s", ("D3D11Renderer: displacement stages failed, drawing the material "
                                "untessellated\n" + why).c_str());
    }

    // Build (or fetch from cache) the per-material VS + PS + input layout from the
    // MaterialShaderLibrary HLSL. Cached by the shader hash ALONE: D3D11 shader objects
    // bake neither blend nor depth state (the enclosing pass binds those), so the opaque
    // and the blended draw of one material are the same VS/PS. `transparent` stays in
    // the signature for parity with the D3D12/Vulkan GetOrBuild* (whose PSOs DO bake it),
    // but mixing it into the key here compiled every material a second time through FXC
    // the moment one entity carried a tint alpha or a material instance went translucent.
    // Returns nullptr (and caches the miss so it never retries per-draw) on any failure.
    // `precompiled` (the pak's baked HLSL for this backend, MaterialShaderLibrary::
    // precompiledFor) wins over the runtime cross-compile — same split as GL's
    // GetOrBuildMaterialProgram and Metal's GetOrBuildMaterialPipeline, and the only
    // source of shaders in a flavour built without glslang.
    // `gbuffer` (Thema 150): `frag` is the material's G-BUFFER tail
    // (resolveGBufferShaders). Own key space — the cache is keyed by hash alone,
    // and a G-buffer shader handed out as a forward one would write attributes
    // into the lit colour (GL leans on the differing source hash, plan §10.7
    // #4). Cross-compiled only, and never the clustered variant: the pak bakes
    // no G-buffer HLSL, and its forward variant would write LIT colour into GB0
    // — plausible-looking and wrong.
    MatShaders* GetOrBuildMaterialShaders(uint64_t hash, const std::string& frag,
                                          const std::string& vertBody,
                                          const MaterialShaderVariant* precompiled,
                                          bool transparent, bool gbuffer = false, bool instanced = false)
    {
        (void)transparent; // blend/depth are pass state on D3D11, not shader state
        // Displacement: foldDisplacement filed the body under this hash (before the salt).
        const std::string* disp = nullptr;
        if (m_tessSupported)
            if (auto it = m_tessDispByKey.find(hash); it != m_tessDispByKey.end()) disp = &it->second;
        if (gbuffer) precompiled = nullptr;
        // `instanced` (Thema 182, 2f): the twin with the material's instanced vertex
        // (customVertexInstanced / standardVertexInstanced) that draws a GeometryPass
        // batch in ONE call, the model per instance at TEXCOORD4..7 from m_matInstVB
        // on vertex buffer 1. Its own key: the PLAIN vertex behind the instanced input
        // layout would draw every instance on one spot. The fragment is the plain one,
        // so the library's fragment caches keep `hash`. The pak bakes no instanced
        // vertex: no twin, the caller loops (as on GL).
        if (instanced && precompiled) return nullptr;
        const uint64_t key = (gbuffer ? (hash ^ 0x6742756666657231ULL) : hash)
                           ^ (instanced ? 0x1D57A9CEDB0B1E55ULL : 0ULL);
        if (auto it = m_materialShaders.find(key); it != m_materialShaders.end())
            return it->second.vs ? &it->second : nullptr; // null vs == cached miss

        using Backend = HE::MaterialShaderLibrary::Backend;
        UINT cflags = 0;
#ifdef _DEBUG
        cflags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        // SPIRV-Cross emits the GLSL-sourced entry point as `main` (not VSMain/PSMain).
        ComPtr<ID3DBlob> vsb, psb;
        auto compilePair = [&](const std::string& vsSrc, const std::string& psSrc, const char* origin) -> bool {
            ComPtr<ID3DBlob> cerr;
            vsb.Reset(); psb.Reset();
            if (FAILED(timedD3DCompile(vsSrc.c_str(), vsSrc.size(), "matVS", nullptr, nullptr,
                                  "main", "vs_5_0", cflags, 0, &vsb, &cerr)))
            {
                HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: A4 material VS compile failed (") + origin + "): "
                    + (cerr ? static_cast<const char*>(cerr->GetBufferPointer()) : "")).c_str());
                return false;
            }
            if (FAILED(timedD3DCompile(psSrc.c_str(), psSrc.size(), "matPS", nullptr, nullptr,
                                  "main", "ps_5_0", cflags, 0, &psb, &cerr)))
            {
                HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: A4 material PS compile failed (") + origin + "): "
                    + (cerr ? static_cast<const char*>(cerr->GetBufferPointer()) : "")).c_str());
                return false;
            }
            if (!m_matHlslLogged)
            {
                m_matHlslLogged = true;
                // Only on request (HE_DUMP_MATERIAL_HLSL=1): two whole shaders in every launch's log buried the lines that matter.
                if (const char* dump = std::getenv("HE_DUMP_MATERIAL_HLSL"); dump && dump[0] == '1')
                {
                    HE_LOG_INFO(RHI, "%s", (std::string("D3D11 A4 material VS HLSL:\n") + vsSrc).c_str());
                    HE_LOG_INFO(RHI, "%s", (std::string("D3D11 A4 material PS HLSL:\n") + psSrc).c_str());
                }
            }
            return true;
        };

        // The baked variant first. A variant that FXC rejects (a pak exported before the
        // HLSL sampler pins of 5e52d64e, say) is not the end: fall through to the runtime
        // cross-compile, which is what rendered that pak before variants were consumed
        // here at all. Only when both roads are closed is the miss cached.
        // The baked clustered twin (Thema 117) goes before the baked plain pair, under
        // the same matClustered() rule as the cross-compiled one below: only then are
        // t24..t26 bound and the gate open.
        bool built = false;
        if (precompiled && matClustered() && !precompiled->fragmentClustered.empty())
        {
            const std::string& vsSrc = precompiled->vertexClustered.empty()
                ? precompiled->vertex : precompiled->vertexClustered;
            if (!vsSrc.empty())
                built = compilePair(vsSrc, precompiled->fragmentClustered, "baked variant, clustered");
            if (!built)
                HE_LOG_WARN(RHI, "%s", "D3D11Renderer: A4 baked clustered material variant rejected — "
                    "trying the baked 8-light window variant");
        }
        if (!built && precompiled && !precompiled->vertex.empty() && !precompiled->fragment.empty())
        {
            built = compilePair(precompiled->vertex, precompiled->fragment, "baked variant");
            if (!built)
                HE_LOG_WARN(RHI, "%s", "D3D11Renderer: A4 baked material variant rejected — cross-compiling instead");
        }
        if (!built)
        {
            const uint64_t vh = vertBody.empty() ? 0 : std::hash<std::string>{}(vertBody);
            const HE::MaterialShaderLibrary::Compiled& vc = instanced
                ? (vertBody.empty() ? m_matShaderLib.standardVertexInstanced(Backend::HLSL)
                                    : m_matShaderLib.customVertexInstanced(vh, vertBody, Backend::HLSL))
                : (vertBody.empty() ? m_matShaderLib.standardVertex(Backend::HLSL)
                                    : m_matShaderLib.customVertex(vh, vertBody, Backend::HLSL));
            // Clustered heLitP first (Thema 117): point/spot lights from the
            // t24..t26 cluster lists instead of the 8-light window. A variant
            // that does not cross-compile or that FXC rejects falls back to the
            // window variant below — the material still renders, with 8 lights.
            if (!gbuffer && matClustered() && vc.ok && !vc.source.empty())
            {
                const HE::MaterialShaderLibrary::Compiled& cc =
                    m_matShaderLib.fragmentClustered(hash, frag, Backend::HLSL);
                if (cc.ok && !cc.source.empty())
                    built = compilePair(vc.source, cc.source, "cross-compiled, clustered");
                if (!built)
                    HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: A4 clustered material variant failed — "
                        "using the 8-light window variant: ") + cc.log).c_str());
            }
            if (!built)
            {
                const HE::MaterialShaderLibrary::Compiled& fc = m_matShaderLib.fragment(hash, frag, Backend::HLSL);
                if (!vc.ok || !fc.ok || vc.source.empty() || fc.source.empty())
                {
                    HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: A4 material shader cross-compile failed: ")
                        + vc.log + " " + fc.log).c_str());
                    m_materialShaders.emplace(key, MatShaders{});
                    return nullptr;
                }
                built = compilePair(vc.source, fc.source, "cross-compiled");
            }
        }
        if (!built)
        {
            m_materialShaders.emplace(key, MatShaders{});
            return nullptr;
        }

        MatShaders sh;
        if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &sh.vs)) ||
            FAILED(device->CreatePixelShader (psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &sh.ps)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: A4 material shader-object creation failed");
            m_materialShaders.emplace(key, MatShaders{});
            return nullptr;
        }

        // IMPORTANT: SPIRV-Cross names GLSL vertex inputs by location as TEXCOORD{location}
        // (no remap_vertex_attributes registered in ShaderCompiler.cpp), so the material input
        // layout uses TEXCOORD0/1/2 — NOT the scene's POSITION/NORMAL/TEXCOORD. Same interleaved
        // 32-B pos/normal/uv vertex buffer the scene meshes use. The instanced twin adds
        // the model (locations 4..7 = TEXCOORD4..7) per instance from vertex buffer 1.
        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "TEXCOORD", 7, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        if (FAILED(device->CreateInputLayout(layout, instanced ? 7 : 3,
                                             vsb->GetBufferPointer(), vsb->GetBufferSize(), &sh.il)))
        {
            HE_LOG_ERROR(RHI, "%s", instanced
                ? "D3D11Renderer: A4 instanced material input layout creation failed, its batches draw per instance"
                : "D3D11Renderer: A4 material input layout creation failed");
            m_materialShaders.emplace(key, MatShaders{});
            return nullptr;
        }
        if (disp) buildTessStages(*disp, cflags, sh);
        if (instanced)
            HE_LOG_INFO(RHI, "%s", gbuffer
                ? "D3D11Renderer: built an INSTANCED G-buffer material twin (one draw per batch)"
                : "D3D11Renderer: built an INSTANCED material twin (one draw per batch)");
        return &m_materialShaders.emplace(key, std::move(sh)).first->second;
    }

    // The tile landscape's variant of a material (Thema 326): the landscape's vertex stage (the grid from SV_VertexID, heights from
    // the tile atlas) with the material's fragment, its layer weights read from the tile weight pages. No input layout, no
    // tessellation stages. Its own key in the same cache; a miss is remembered like any other (the ground keeps its fixed blend).
    // `gbuffer`: `frag` is the material's G-buffer tail (resolveGBufferShaders), for the deferred pass; its own key, never clustered.
    MatShaders* GetOrBuildLandscapeMaterialShaders(uint64_t hash, const std::string& frag, bool gbuffer = false)
    {
        const uint64_t key = hash ^ (gbuffer ? 0x7A11E56B0FFE2000ULL : 0x7A11E51A2D5C0610ULL);
        if (auto it = m_materialShaders.find(key); it != m_materialShaders.end())
            return it->second.vs ? &it->second : nullptr;
        using Backend = HE::MaterialShaderLibrary::Backend;
        UINT cflags = 0;
#ifdef _DEBUG
        cflags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        MatShaders sh;
        const HE::MaterialShaderLibrary::Compiled& vc = m_matShaderLib.landscapeVertex(Backend::HLSL);
        ComPtr<ID3DBlob> vsb, psb, cerr;
        std::string why = vc.log;
        bool built = vc.ok && !vc.source.empty()
            && SUCCEEDED(timedD3DCompile(vc.source.c_str(), vc.source.size(), "landscapeMatVS", nullptr, nullptr,
                                         "main", "vs_5_0", cflags, 0, &vsb, &cerr));
        if (!built && cerr) why += static_cast<const char*>(cerr->GetBufferPointer());
        // Clustered first, like a mesh draw of the material; the 8-light window variant when that one does not build.
        for (int pass = (matClustered() && !gbuffer) ? 0 : 1; built && pass < 2 && !psb; ++pass)
        {
            const HE::MaterialShaderLibrary::Compiled& fc = m_matShaderLib.landscapeFragment(key, frag, Backend::HLSL, /*clustered=*/pass == 0);
            cerr.Reset();
            if (!fc.ok || fc.source.empty()
                || FAILED(timedD3DCompile(fc.source.c_str(), fc.source.size(), "landscapeMatPS", nullptr, nullptr,
                                          "main", "ps_5_0", cflags, 0, &psb, &cerr)))
            {
                why += fc.log;
                if (cerr) why += static_cast<const char*>(cerr->GetBufferPointer());
                psb.Reset();
            }
        }
        built = built && psb
            && SUCCEEDED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &sh.vs))
            && SUCCEEDED(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &sh.ps));
        if (!built)
        {
            HE_LOG_WARN(RHI, "D3D11Renderer: the landscape keeps its fixed blend, its material's variant did not build: %s", why.c_str());
            m_materialShaders.emplace(key, MatShaders{});
            return nullptr;
        }
        HE_LOG_INFO(RHI, "%s", "D3D11Renderer: built a material's tile landscape variant");
        return &m_materialShaders.emplace(key, std::move(sh)).first->second;
    }

    // ── Screen-space decals ─────────────────────────────────────────────────
    // Build the decal shaders + fixed state once, lazily (like GL's
    // EnsureDecalProgram / Vulkan's EnsureDecalPipelines): a project without a
    // single DecalComponent never pays for it, and a failure is remembered so the
    // frame loop does not retry a D3DCompile per frame.
    bool EnsureDecalPipeline()
    {
#if !defined(HE_HAVE_SHADERC)
        return false;
#else
        if (decalReady)  return true;
        if (decalFailed) return false;
        decalFailed = true; // cleared only on full success below

        using Backend = HE::MaterialShaderLibrary::Backend;
        const HE::MaterialShaderLibrary::Compiled& vc = m_matShaderLib.decalVertex(Backend::HLSL);
        // The FORWARD variant, not the sampled one: with no G-buffer the decal has
        // to bring its own lighting (one directional + ambient, no shadows, no
        // point lights). That is the documented optical deviation of the three
        // forward backends — docs/decals-cross-backend-plan.md §6.
        const HE::MaterialShaderLibrary::Compiled& fc = m_matShaderLib.decalFragmentForward(Backend::HLSL);
        if (!vc.ok || !fc.ok || vc.source.empty() || fc.source.empty())
        {
            HE_LOG_WARN(RHI, "%s", "D3D11Renderer: decal shader cross-compile failed");
            return false;
        }

        UINT cflags = 0;
#ifdef _DEBUG
        cflags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        ComPtr<ID3DBlob> vsb, psb, cerr;
        if (FAILED(timedD3DCompile(vc.source.c_str(), vc.source.size(), "decalVS", nullptr, nullptr,
                              "main", "vs_5_0", cflags, 0, &vsb, &cerr)))
        {
            HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: decal VS compile failed: ")
                + (cerr ? static_cast<const char*>(cerr->GetBufferPointer()) : "")).c_str());
            return false;
        }
        if (FAILED(timedD3DCompile(fc.source.c_str(), fc.source.size(), "decalPS", nullptr, nullptr,
                              "main", "ps_5_0", cflags, 0, &psb, &cerr)))
        {
            HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: decal PS compile failed: ")
                + (cerr ? static_cast<const char*>(cerr->GetBufferPointer()) : "")).c_str());
            return false;
        }
        if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &decalVS)) ||
            FAILED(device->CreatePixelShader (psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &decalPS)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: decal shader-object creation failed");
            return false;
        }
        {   // The deferred variant. Optional: a failure costs the deferred frame
            // its lit decal, not the forward one.
            const HE::MaterialShaderLibrary::Compiled& gc = m_matShaderLib.decalFragmentSampled(Backend::HLSL);
            ComPtr<ID3DBlob> gsb, gerr;
            if (!gc.ok || gc.source.empty()
                || FAILED(timedD3DCompile(gc.source.c_str(), gc.source.size(), "decalGBufPS", nullptr, nullptr,
                                     "main", "ps_5_0", cflags, 0, &gsb, &gerr))
                || FAILED(device->CreatePixelShader(gsb->GetBufferPointer(), gsb->GetBufferSize(),
                                                    nullptr, &decalGBufPS)))
            {
                decalGBufPS.Reset();
                HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: deferred decal PS unavailable, "
                    "deferred frames draw the forward decal: ")
                    + (gerr ? static_cast<const char*>(gerr->GetBufferPointer()) : "")).c_str());
            }
        }

        {   // 368 B = 4 mat4 + 7 vec4; already a 16-byte multiple.
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (static_cast<UINT>(sizeof(HE::MaterialShaderLibrary::DecalUniforms)) + 15u) & ~15u;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device->CreateBuffer(&bd, nullptr, &decalCB))) return false;
        }
        {   // The projected decal texture: wrapped like every other albedo sampler.
            D3D11_SAMPLER_DESC sd{};
            sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
            sd.MaxLOD   = D3D11_FLOAT32_MAX;
            sd.MinLOD   = textureMinLod;
            if (FAILED(device->CreateSamplerState(&sd, &decalTexSampler))) return false;
        }
        {   // The depth: point + clamp. uv = SV_Position.xy / viewport is texel-exact,
            // and filtering a depth format is not guaranteed by the hardware.
            D3D11_SAMPLER_DESC sd{};
            sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD   = D3D11_FLOAT32_MAX;
            if (FAILED(device->CreateSamplerState(&sd, &decalDepthSampler))) return false;
        }
        {   // FRONT faces culled so the projector still draws with the camera inside
            // the box. FrontCounterClockwise stays FALSE: D3D's window origin is top
            // left like Metal's, so its clockwise-is-front default picks the same
            // triangles GL picks with GL_CCW (plan §3 A5 / §6a).
            // DepthClipEnable must be set EXPLICITLY — the zero-initialised desc
            // means "off", the opposite of the GL/Vulkan default.
            D3D11_RASTERIZER_DESC rd{};
            rd.FillMode              = D3D11_FILL_SOLID;
            rd.CullMode              = D3D11_CULL_FRONT;
            rd.FrontCounterClockwise = FALSE;
            rd.DepthClipEnable       = TRUE;
            if (FAILED(device->CreateRasterizerState(&rd, &decalRast))) return false;
        }
        {   D3D11_DEPTH_STENCIL_DESC ds{};
            ds.DepthEnable = FALSE; // the box-space clip decides, not the z-test
            if (FAILED(device->CreateDepthStencilState(&ds, &decalNoDepth))) return false;
        }
        {   // Write mask RGB, NOT ALL: in the editor viewport the target's alpha is
            // what ImGui composites with — same reason Vulkan masks it.
            D3D11_BLEND_DESC bd{};
            auto& rt = bd.RenderTarget[0];
            rt.BlendEnable    = TRUE;
            rt.SrcBlend       = D3D11_BLEND_SRC_ALPHA;
            rt.DestBlend      = D3D11_BLEND_INV_SRC_ALPHA;
            rt.BlendOp        = D3D11_BLEND_OP_ADD;
            rt.SrcBlendAlpha  = D3D11_BLEND_ONE;
            rt.DestBlendAlpha = D3D11_BLEND_ZERO;
            rt.BlendOpAlpha   = D3D11_BLEND_OP_ADD;
            rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED
                                     | D3D11_COLOR_WRITE_ENABLE_GREEN
                                     | D3D11_COLOR_WRITE_ENABLE_BLUE;
            if (FAILED(device->CreateBlendState(&bd, &decalBlend))) return false;
        }

        decalFailed = false;
        decalReady  = true;
        HE_LOG_INFO(RHI, "%s", "D3D11Renderer: screen-space decal pipeline created");
        return true;
#endif
    }

    // DecalData::textureId is a TEXTURE uuid, not a material uuid, so the albedo /
    // override caches cannot serve it. Null = untextured (the shader's hasTexture
    // flag stays 0 and the white default is bound so the sampler is never dangling).
    // Like Vulkan: keyed by texture uuid, and NOT hot-reloaded — InvalidateMaterial
    // carries material uuids, so an edited decal texture stays stale until restart.
    ID3D11ShaderResourceView* resolveDecalTexture(const HE::UUID& textureId, ContentManager* cm)
    {
        if (textureId == HE::UUID{} || !cm) return nullptr;
        if (auto it = decalTexCache.find(textureId); it != decalTexCache.end())
            return it->second.Get();
        ComPtr<ID3D11ShaderResourceView> srv = createAlbedoSRVReleasing(cm, cm->resolveTextureRef(textureId, {}));
        ID3D11ShaderResourceView* raw = srv.Get(); // cached even when null: no per-frame retry
        decalTexCache.emplace(textureId, std::move(srv));
        return raw;
    }

    // A graph material's project texture for one heTexP slot. resolveTextureRef LOADS a
    // loose asset synchronously, which can move every ContentManager pointer the caller
    // holds — callers snapshot the slot list first and re-fetch the material afterwards.
    //
    // `array` = a sampler2DArray slot (HE::matGlslTextureArrayMask): a Texture2DArray
    // SRV under its own "#arr" key -- the same asset can be 2D in one material and an
    // array in another. Null → the caller binds dummyArrayTexture.
    ID3D11ShaderResourceView* resolveGraphTexture(const HE::UUID& id, const std::string& path,
                                                  ContentManager* cm, bool array = false)
    {
        std::string key = graphTexKey(id, path);
        if (key.empty() || !cm) return nullptr;
        if (array) key += "#arr";
        // A miss is cached (no file open per frame) until files may have appeared: an
        // EngineContent download landing after this first ask (Thema 210, mirrors GL).
        HE::forgetGraphTextureMisses(graphTexCache, graphTexMissEpoch, cm->contentEpoch(),
                                     [](const ComPtr<ID3D11ShaderResourceView>& srv) { return srv.Get() == nullptr; });
        if (auto it = graphTexCache.find(key); it != graphTexCache.end())
            return it->second.Get();
        // RGBA8 + cooked BC7/BC3 with the pre-baked mip chain (skips a block format
        // this device can't sample → null → white default).
        ComPtr<ID3D11ShaderResourceView> srv = createAlbedoSRVReleasing(cm, cm->resolveTextureRef(id, path), array);
        ID3D11ShaderResourceView* raw = srv.Get();
        graphTexCache.emplace(key, std::move(srv));
        return raw;
    }

    // heTexP0..3 of a graph material: its project textures, the white dummy (an array slot, Texture Array Sample of
    // Thema 158: the white ARRAY dummy) where a slot is empty or unloadable. The slot list is snapshotted BEFORE any
    // resolve: a resolve may load, and a load can move the material asset out from under a held pointer.
    void graphTextureSlots(const HE::UUID& materialId, ContentManager* cm,
                           ID3D11ShaderResourceView* (&out)[HE::kMatMaxGraphTextures])
    {
        HE::UUID    gIds[HE::kMatMaxGraphTextures]{};
        std::string gPaths[HE::kMatMaxGraphTextures];
        size_t   nTex    = 0;
        uint32_t arrMask = 0;
        std::fill(std::begin(out), std::end(out), dummyTexture.Get());
        if (const MaterialAsset* ma = cm->getMaterial(materialId))
        {
            arrMask = HE::matGlslTextureArrayMask(ma->customShaderFragGlsl);
            for (int i = 0; i < HE::kMatMaxGraphTextures; ++i)
                if ((arrMask >> i) & 1u) out[i] = dummyArrayTexture.Get();
            nTex = std::min<size_t>(HE::kMatMaxGraphTextures,
                std::max(ma->graphTexturePaths.size(), ma->graphTextureIds.size()));
            for (size_t i = 0; i < nTex; ++i)
            {
                if (i < ma->graphTextureIds.size())   gIds[i]   = ma->graphTextureIds[i];
                if (i < ma->graphTexturePaths.size()) gPaths[i] = ma->graphTexturePaths[i];
            }
        }
        for (size_t i = 0; i < nTex; ++i)
            if (ID3D11ShaderResourceView* srv = resolveGraphTexture(gIds[i], gPaths[i], cm, (arrMask >> i) & 1u))
                out[i] = srv;
    }

    // The shader pair of a material on a UI quad, or null (no custom shader, or it did not build): draw plain.
    const UIMatShaders* uiMaterialShaders(const HE::UUID& materialId, ContentManager& cm)
    {
        uint64_t hash = 0;
        if (!m_matShaderLib.resolveFragment(cm, materialId, hash, m_uiMatFrag)) return nullptr;
        if (auto it = m_uiMaterialShaders.find(hash); it != m_uiMaterialShaders.end())
            return it->second.vs ? &it->second : nullptr;
        UIMatShaders& sh = m_uiMaterialShaders[hash]; // success or failure: no retry per frame
        ComPtr<ID3DBlob> vsb, psb;
        if (!HE::d3dui::compile(m_matShaderLib,
                HE::MaterialShaderLibrary::precompiledFor(cm.getMaterial(materialId), HE::RendererBackend::D3D11),
                hash, m_uiMatFrag, "D3D11Renderer", vsb, psb))
            return nullptr;
        if (FAILED(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &sh.vs)) ||
            FAILED(device->CreatePixelShader (psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &sh.ps)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: UI material shader creation failed, the quad draws plain");
            sh = {};
            return nullptr;
        }
        // Read off the source, as GL does: the one thing a graph, an instance and a packed build share.
        sh.backdrop = m_uiMatFrag.find("heBackdrop") != std::string::npos;
        return &sh;
    }

    // This pass's entry for a material, made on the first quad that wears it (m_uiMatPass is cleared per pass).
    // Valid until the next call.
    const UIMatEntry& uiMaterialEntry(const HE::UUID& materialId, ContentManager* cm)
    {
        for (const UIMatEntry& e : m_uiMatPass)
            if (e.id == materialId) return e;
        UIMatEntry& e = m_uiMatPass.emplace_back();
        e.id = materialId;
        e.sh = uiMaterialShaders(materialId, *cm);
        if (!e.sh) return e;
        graphTextureSlots(materialId, cm, e.texP);
        // After the textures: their loads may have moved the asset.
        if (const MaterialAsset* ma = cm->getMaterial(materialId); ma && !ma->shaderParamData.empty())
            std::memcpy(e.params, ma->shaderParamData.data(),
                        std::min(ma->shaderParamData.size(), size_t(HE::kMatParamFloats)) * sizeof(float));
        return e;
    }

    // The image of a UI quad — D3D11's ResolveUITexture. Its own cache, uploaded
    // WITHOUT the sRGB decode: UI colours are sRGB numbers end to end (the UI pass
    // writes an UNORM target), so an _SRGB view would come out linear-decoded and
    // too dark (Thema 107). Not shared with graphTexCache on purpose: a material
    // samples the same asset in linear light, which is right there. A miss is
    // cached as null → the quad draws its tint, no per-frame retry.
    ID3D11ShaderResourceView* resolveUITexture(const HE::UUID& id, ContentManager* cm)
    {
        const std::string key = graphTexKey(id, {});
        if (key.empty() || !cm) return nullptr;
        if (auto it = uiTexCache.find(key); it != uiTexCache.end())
            return it->second.Get();
        ComPtr<ID3D11ShaderResourceView> srv =
            createAlbedoSRVReleasing(cm, cm->resolveTextureRef(id, {}), /*asArray=*/false, /*honourSrgb=*/false);
        ID3D11ShaderResourceView* raw = srv.Get();
        uiTexCache.emplace(key, std::move(srv));
        return raw;
    }

    // Texture quality: Low / Medium keep the world's samplers off the finest one or two mip
    // levels (MetalRenderer::ApplyTextureQuality, VulkanRenderer::applyTextureQuality). D3D11
    // sampler states are immutable, so a change re-creates the three of them from their own
    // description; the draws bind them from these ComPtrs every frame, so nothing is cached
    // anywhere else. A texture with a single level is unaffected.
    void applyTextureQuality(float minLod)
    {
        textureMinLod = minLod;
        if (!device) return;
        bool changed = false;
        auto remake = [&](ComPtr<ID3D11SamplerState>& st)
        {
            if (!st) return;
            D3D11_SAMPLER_DESC d{};
            st->GetDesc(&d);
            if (d.MinLOD == minLod) return;
            d.MinLOD = minLod;
            ComPtr<ID3D11SamplerState> next;
            if (SUCCEEDED(device->CreateSamplerState(&d, &next))) { st = next; changed = true; }
        };
        remake(sampler); remake(m_matSampler); remake(decalTexSampler);
        if (changed)
            HE_LOG_INFO(RHI, "D3D11Renderer: texture quality - world and material samplers start at mip level %.0f", minLod);
    }

    // ─── Volumetric fog (Thema 225 step 8) ──────────────────────────────────────
    // Built once, EAGERLY (like the sky/decal pipelines): MakeFogVolumeData's
    // `enabled` gate depends on setVolumetricFogCapable being truthful BEFORE the
    // first fog-enabled frame ever calls RenderFogVolume. Inject/Integrate are the
    // SAME GLSL-450 kernels Metal/GL/Vulkan run (FogVolumeShaderSource.h), cross-
    // compiled to HLSL SM 5.0 via the fresh register block the step 6 doc fixed
    // (b0 HeLighting, b1 HeFogVol, t0..t5, u0 for Inject; b0 HeFogVol, t0, u0 for
    // Integrate; b0 HeFogVol, t0..t2 for Apply — docs/volumetric-fog-d3d-acceptance-2026-11-06.md).
    bool EnsureFogVolumePipelines()
    {
        if (fogPipelinesTried) return fogPipelinesOk;
        fogPipelinesTried = true;
#if !defined(HE_HAVE_SHADERC)
        return false;
#else
        using Backend = HE::MaterialShaderLibrary::Backend;
        const HE::MaterialShaderLibrary::Compiled& fi = m_matShaderLib.fogInject(Backend::HLSL);
        const HE::MaterialShaderLibrary::Compiled& fg = m_matShaderLib.fogIntegrate(Backend::HLSL);
        const HE::MaterialShaderLibrary::Compiled& fa = m_matShaderLib.fogApply(Backend::HLSL);
        if (!fi.ok || !fg.ok || !fa.ok)
        {
            HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: volumetric fog HLSL cross-compile failed: ")
                + (!fi.ok ? fi.log : !fg.ok ? fg.log : fa.log)).c_str());
            return false;
        }
        auto compile = [&](const std::string& src, const char* entry, const char* profile, ComPtr<ID3DBlob>& b) -> bool
        {
            ComPtr<ID3DBlob> err;
            if (FAILED(timedD3DCompile(src.c_str(), src.size(), "fog", nullptr, nullptr,
                                       entry, profile, startupCompileFlags(), 0, &b, &err)))
            {
                HE_LOG_ERROR(RHI, "%s",
                    (std::string("D3D11Renderer: fog shader compile failed (") + entry + "): "
                     + (err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown")).c_str());
                return false;
            }
            return true;
        };
        bool ok = true;
        ComPtr<ID3DBlob> b;
        if (ok && (ok = compile(fi.source, "main", "cs_5_0", b)))
            ok = SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &fogInjectCS));
        if (ok && (ok = compile(fg.source, "main", "cs_5_0", b)))
            ok = SUCCEEDED(device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &fogIntegrateCS));
        if (ok && (ok = compile(fa.source, "main", "ps_5_0", b)))
            ok = SUCCEEDED(device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &fogApplyPS));
        auto makeCB = [&](UINT bytes, ComPtr<ID3D11Buffer>& cb) -> bool
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (bytes + 15u) & ~15u;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &cb));
        };
        ok = ok && makeCB(sizeof(HE::FogVolumeConstants), fogVolCB)
                && makeCB(sizeof(HE::MaterialShaderLibrary::Lighting), fogLightCB);
        if (ok)
        {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxLOD   = D3D11_FLOAT32_MAX;
            ok = SUCCEEDED(device->CreateSamplerState(&sd, &fogLinearClamp));
        }
        if (ok)
        {
            // Shader output is NOT premultiplied the underwater pass' way: rgb = the
            // volume's own scattered radiance + far-field contribution (already correct
            // to ADD), a = combined transmittance (what survives OF THE SCENE BEHIND).
            // dst' = src*1 + dst*a — plan §6's "Lv + Tv*Lf over dst".
            D3D11_BLEND_DESC bd{};
            D3D11_RENDER_TARGET_BLEND_DESC& rt = bd.RenderTarget[0];
            rt.BlendEnable = TRUE;
            rt.SrcBlend = D3D11_BLEND_ONE;       rt.DestBlend = D3D11_BLEND_SRC_ALPHA;
            rt.SrcBlendAlpha = D3D11_BLEND_ONE;  rt.DestBlendAlpha = D3D11_BLEND_SRC_ALPHA;
            rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            ok = SUCCEEDED(device->CreateBlendState(&bd, &fogApplyBlendState));
        }
        if (ok)
        {
            // 1x1x1 black: the material draw's t34 fallback whenever the volume is
            // off this frame (fogVol.x stays 0, so heApplyFog/heApplyFogT never
            // actually read it — this only exists so D3D11 never samples an unbound
            // register, and so D3D12's PSO validation has something to bind later).
            const uint16_t black[4] = { 0, 0, 0, 0 };
            D3D11_TEXTURE3D_DESC td{};
            td.Width = td.Height = td.Depth = 1;
            td.MipLevels = 1;
            td.Format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.Usage     = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{ black, 4 * sizeof(uint16_t), 4 * sizeof(uint16_t) };
            ok = SUCCEEDED(device->CreateTexture3D(&td, &init, &fogDummyTex3D))
              && SUCCEEDED(device->CreateShaderResourceView(fogDummyTex3D.Get(), nullptr, &fogDummySRV3D));
        }
        if (!ok)
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: volumetric fog pipeline build failed — analytic fog stays active");
            fogInjectCS.Reset(); fogIntegrateCS.Reset(); fogApplyPS.Reset(); fogApplyBlendState.Reset();
            fogVolCB.Reset(); fogLightCB.Reset(); fogLinearClamp.Reset();
            fogDummyTex3D.Reset(); fogDummySRV3D.Reset();
            return false;
        }
        fogPipelinesOk = true;
        HE_LOG_INFO(RHI, "%s", "D3D11Renderer: volumetric fog pipelines built (Inject/Integrate/Apply, HLSL SM 5.0)");
        return true;
#endif
    }

    void destroyFogVolumeTargets()
    {
        for (int i = 0; i < 2; ++i) { fogInjectTex[i].Reset(); fogInjectSRV[i].Reset(); fogInjectUAV[i].Reset(); }
        fogIntegratedTex.Reset(); fogIntegratedSRV.Reset(); fogIntegratedUAV.Reset();
        fogGridAlloc = glm::ivec3(0);
        fogHistValid = false;
    }

    bool ensureFogVolumeTargets(const glm::ivec3& grid)
    {
        if (fogIntegratedTex && grid == fogGridAlloc) return true;
        destroyFogVolumeTargets();
        auto make3D = [&](ComPtr<ID3D11Texture3D>& tex, ComPtr<ID3D11ShaderResourceView>& srv,
                          ComPtr<ID3D11UnorderedAccessView>& uav) -> bool
        {
            D3D11_TEXTURE3D_DESC td{};
            td.Width = static_cast<UINT>(grid.x); td.Height = static_cast<UINT>(grid.y); td.Depth = static_cast<UINT>(grid.z);
            td.MipLevels = 1;
            td.Format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.Usage     = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(device->CreateTexture3D(&td, nullptr, &tex))) return false;
            if (FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv))) return false;
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format        = td.Format;
            ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
            ud.Texture3D.WSize = td.Depth;
            return SUCCEEDED(device->CreateUnorderedAccessView(tex.Get(), &ud, &uav));
        };
        const bool ok = make3D(fogInjectTex[0], fogInjectSRV[0], fogInjectUAV[0])
                      && make3D(fogInjectTex[1], fogInjectSRV[1], fogInjectUAV[1])
                      && make3D(fogIntegratedTex, fogIntegratedSRV, fogIntegratedUAV);
        if (!ok) { destroyFogVolumeTargets(); return false; }
        fogGridAlloc = grid;
        fogHistValid = false; // fresh textures: no usable history
        return true;
    }

    // Inject + Integrate, dispatched after the shadow passes and the sky cube bake,
    // before the opaque geometry (so fillMatLight's lit.fogVol fill below sees this
    // frame's result). Mirrors VulkanRenderer::encodeFogVolume; builds its OWN small
    // HeLighting fill (fogLightCB) because the scene's own fill (fillMatLight) zeroes
    // the CSM on GI frames and fog wants real sun shadows regardless of GI state.
    void RenderFogVolume(ID3D11DeviceContext* ctx, const IRenderer::EnvironmentSettings& env,
                         bool shadows, int nCascades,
                         const glm::mat4 cascadeClip[D3D11RendererImpl::kCsmCascades],
                         const glm::vec4& cascadeSplits, bool localShadows, int nLocalLayers,
                         const glm::mat4 localClip[D3D11RendererImpl::kLocalShadowLayers],
                         const glm::vec3& camFwd)
    {
        m_fogFrameActive = false;
#if defined(HE_HAVE_SHADERC)
        if (!fogPipelinesOk || !m_renderWorld.fogVolume.enabled) return;
        const HE::FogVolumeData fd = m_renderWorld.fogVolume;
        if (!ensureFogVolumeTargets(fd.grid)) return;

        static const char* s_pinned = std::getenv("HE_SKY_TIME");
        const bool   pinned = s_pinned && *s_pinned;
        // D3D11's own wall clock (m_wallTime = SDL_GetTicks(), the sky's convention),
        // not std::chrono — HE_SKY_TIME pins it to a fixed 60 Hz step for captures.
        const double now    = pinned ? (fogFrameIndex / 60.0) : static_cast<double>(SDL_GetTicks()) / 1000.0;
        float dt = (fogLastTime > 0.0 || pinned) ? static_cast<float>(now - fogLastTime) : 0.0f;
        if (pinned && fogFrameIndex == 0) dt = 0.0f;
        fogLastTime = now;
        const CameraData& cam = m_renderWorld.camera;
        // Reversed-Z, like the scene depth the Apply pass inverts with it (x/y and w, all the froxels use, are the same either way).
        const glm::mat4 viewProj    = CameraRasterViewProj();
        const glm::mat4 invViewProj = glm::inverse(viewProj);
        const float focal = cam.projection[1][1];
        const bool historyOk = fogHistValid && dt > 0.0f && dt < 0.5f
                            && glm::distance(cam.position, fogPrevCam) < 10.0f
                            && std::abs(focal - fogPrevFocal) < 1e-4f * std::max(1.0f, std::abs(focal));
        const float rad = glm::radians(env.windDirection);
        fogNoiseOffset += glm::vec3(std::sin(rad), 0.0f, -std::cos(rad)) * std::max(env.windSpeed, 0.0f) * dt * 0.5f;
        fogNoiseTime   += dt;

        HE::FogVolumeTemporalState ts;
        ts.jitter01     = HE::fogJitter(fogFrameIndex);
        ts.historyAlpha = historyOk ? HE::fogHistoryAlpha(dt) : 1.0f;
        ts.historyValid = historyOk;
        ts.frameIndex   = fogFrameIndex;
        ts.noiseOffset  = fogNoiseOffset;
        ts.noiseTime    = fogNoiseTime;
        const HE::FogVolumeConstants fc = HE::FillFogVolumeConstants(
            fd, invViewProj, fogPrevViewProj, cam.position, camFwd, ts, 0.0f);
        D3D11_MAPPED_SUBRESOURCE mv{};
        if (SUCCEEDED(ctx->Map(fogVolCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mv)))
        { std::memcpy(mv.pData, &fc, sizeof(fc)); ctx->Unmap(fogVolCB.Get(), 0); }

        // Its own HeLighting: real sun + CSM/local shadows regardless of GI state
        // (see the method comment), the sky colour for the ambient in-scatter term.
        {
            HE::MaterialShaderLibrary::Lighting lit{};
            glm::vec3 sunDir, sunColor;
            m_renderWorld.dominantDirectionalLight(sunDir, sunColor);
            lit.sunDir[0] = sunDir.x; lit.sunDir[1] = sunDir.y; lit.sunDir[2] = sunDir.z;
            lit.sunColor[0] = sunColor.r; lit.sunColor[1] = sunColor.g; lit.sunColor[2] = sunColor.b;
            HE::FillMaterialLightWindow(m_renderWorld, lit, localShadows);
            if (localShadows)
            {
                glm::mat4 lsFlipY(1.0f); lsFlipY[1][1] = -1.0f;
                for (int v = 0; v < nLocalLayers; ++v)
                {
                    const glm::mat4 m = lsFlipY * localClip[v];
                    std::memcpy(lit.localShadowVP[v], &m[0][0], 16 * sizeof(float));
                }
            }
            if (shadows)
            {
                glm::mat4 uvFlipY(1.0f); uvFlipY[1][1] = -1.0f;
                for (int c = 0; c < nCascades; ++c)
                {
                    const glm::mat4 m = uvFlipY * cascadeClip[c];
                    std::memcpy(lit.csmVP[c], &m[0][0], 16 * sizeof(float));
                }
                lit.csmSplits[0] = cascadeSplits.x; lit.csmSplits[1] = cascadeSplits.y;
                lit.csmSplits[2] = cascadeSplits.z; lit.csmSplits[3] = cascadeSplits.w;
                lit.camFwd[0] = camFwd.x; lit.camFwd[1] = camFwd.y; lit.camFwd[2] = camFwd.z;
                lit.shadowBias[0] = shadowSettings.slopeBias;
                lit.shadowBias[1] = shadowSettings.minBias;
            }
            lit.fog[2] = m_skyEnvValid ? 1.0f : 0.0f;
            lit.ambient[0] = m_renderWorld.ambient.r; lit.ambient[1] = m_renderWorld.ambient.g; lit.ambient[2] = m_renderWorld.ambient.b;
            lit.camPos[0] = cam.position.x; lit.camPos[1] = cam.position.y; lit.camPos[2] = cam.position.z;
            D3D11_MAPPED_SUBRESOURCE ml{};
            if (SUCCEEDED(ctx->Map(fogLightCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ml)))
            { std::memcpy(ml.pData, &lit, sizeof(lit)); ctx->Unmap(fogLightCB.Get(), 0); }
        }

        const int cur = 1 - fogHist;
        ID3D11ShaderResourceView* csmSrv_   = shadows      ? shadowSRV.Get()      : whiteSRV.Get();
        ID3D11ShaderResourceView* localSrv_ = localShadows ? localShadowSRV.Get() : whiteSRV.Get();
        ID3D11ShaderResourceView* skySrv_   = m_skyEnvValid ? m_skyEnvSRV.Get()   : whiteSRV.Get();
        ID3D11SamplerState* shadowSamp_ = shadowSampler ? shadowSampler.Get() : pointSampler.Get();

        ctx->CSSetShader(fogInjectCS.Get(), nullptr, 0);
        ID3D11ShaderResourceView* injSrvs[6] = {
            csmSrv_, localSrv_, skySrv_, whiteSRV.Get(), noiseSRV.Get(), fogInjectSRV[fogHist].Get() };
        ctx->CSSetShaderResources(0, 6, injSrvs);
        ID3D11SamplerState* injSamps[6] = {
            shadowSamp_, shadowSamp_, fogLinearClamp.Get(), pointSampler.Get(), skyNoiseSampler.Get(), fogLinearClamp.Get() };
        ctx->CSSetSamplers(0, 6, injSamps);
        ID3D11Buffer* injCBs[2] = { fogLightCB.Get(), fogVolCB.Get() };
        ctx->CSSetConstantBuffers(0, 2, injCBs);
        ID3D11UnorderedAccessView* injUav[1] = { fogInjectUAV[cur].Get() };
        ctx->CSSetUnorderedAccessViews(0, 1, injUav, nullptr);
        ctx->Dispatch((static_cast<UINT>(fd.grid.x) + 7u) / 8u, (static_cast<UINT>(fd.grid.y) + 7u) / 8u,
                     (static_cast<UINT>(fd.grid.z) + 3u) / 4u);
        ID3D11UnorderedAccessView* nullUav1[1] = {};
        ctx->CSSetUnorderedAccessViews(0, 1, nullUav1, nullptr);
        ID3D11ShaderResourceView* nullSrvs6[6] = {};
        ctx->CSSetShaderResources(0, 6, nullSrvs6);

        ctx->CSSetShader(fogIntegrateCS.Get(), nullptr, 0);
        ID3D11ShaderResourceView* intSrv[1] = { fogInjectSRV[cur].Get() };
        ctx->CSSetShaderResources(0, 1, intSrv);
        ID3D11Buffer* intCB[1] = { fogVolCB.Get() };
        ctx->CSSetConstantBuffers(0, 1, intCB);
        ID3D11UnorderedAccessView* intUav[1] = { fogIntegratedUAV.Get() };
        ctx->CSSetUnorderedAccessViews(0, 1, intUav, nullptr);
        ctx->Dispatch((static_cast<UINT>(fd.grid.x) + 7u) / 8u, (static_cast<UINT>(fd.grid.y) + 7u) / 8u, 1u);
        ID3D11UnorderedAccessView* nullUav2[1] = {};
        ctx->CSSetUnorderedAccessViews(0, 1, nullUav2, nullptr);
        ID3D11ShaderResourceView* nullSrv1[1] = {};
        ctx->CSSetShaderResources(0, 1, nullSrv1);
        ctx->CSSetShader(nullptr, nullptr, 0);

        fogHist         = cur;
        fogHistValid    = true;
        fogPrevViewProj = viewProj;
        fogPrevCam      = cam.position;
        fogPrevFocal    = focal;
        ++fogFrameIndex;
        m_fogFrame        = fd;
        glm::mat4 flipY(1.0f); flipY[1][1] = -1.0f;
        m_fogViewProj      = flipY * viewProj;
        m_fogFrameActive   = true;
        static bool s_fogLogged = false; // the runtime witness (HE_DUMP_FOGTEST: required at fogMode 1, forbidden at 0)
        if (!s_fogLogged)
        {
            s_fogLogged = true;
            HE_LOG_INFO(RHI, "D3D11Renderer: volumetric fog frame (grid %dx%dx%d, range %.0f m, %s)",
                       fd.grid.x, fd.grid.y, fd.grid.z, fd.distance, fd.parity ? "parity" : "full");
        }
#else
        (void)ctx; (void)shadows; (void)nCascades; (void)cascadeClip; (void)cascadeSplits;
        (void)localShadows; (void)nLocalLayers; (void)localClip; (void)camFwd;
#endif
    }

    // Apply: full-screen pass onto the scene colour target between Decals and the
    // transparent draws (DrawScene's own boundary). Mirrors EncodeDecals' DSV-
    // unbind trick (the depth SRV goes on only once the DSV is off the OM) and
    // the underwater fog pass' blend state (ONE, SRC_ALPHA — additive radiance,
    // multiplicative on the rest of the scene via alpha).
    void RenderFogApply(ID3D11DeviceContext* ctx, int width, int height)
    {
#if defined(HE_HAVE_SHADERC)
        if (!m_fogFrameActive || !fogApplyPS || !fogIntegratedSRV) return;
        ComPtr<ID3D11RenderTargetView> curRTV;
        ComPtr<ID3D11DepthStencilView> curDSV;
        ctx->OMGetRenderTargets(1, curRTV.GetAddressOf(), curDSV.GetAddressOf());
        if (!curRTV || !curDSV) return;
        ID3D11ShaderResourceView* depthRead =
              (curDSV.Get() == dsv.Get())         ? depthSRV.Get()
            : (curDSV.Get() == viewportDSV.Get()) ? viewportDepthSRV.Get()
                                                  : nullptr;
        if (!depthRead) return;

        ID3D11RenderTargetView* rtvOnly = curRTV.Get();
        ctx->OMSetRenderTargets(1, &rtvOnly, nullptr); // release the depth FIRST (EncodeDecals' rule)

        ID3D11ShaderResourceView* srvs[3] = { fogIntegratedSRV.Get(),
            m_skyEnvValid ? m_skyEnvSRV.Get() : whiteSRV.Get(), depthRead };
        ctx->PSSetShaderResources(0, 3, srvs);
        ID3D11SamplerState* samps[2] = { fogLinearClamp.Get(), fogLinearClamp.Get() };
        ctx->PSSetSamplers(0, 2, samps);
        ctx->PSSetConstantBuffers(0, 1, fogVolCB.GetAddressOf());

        ctx->VSSetShader(fsVS.Get(), nullptr, 0);
        ctx->PSSetShader(fogApplyPS.Get(), nullptr, 0);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
        ctx->RSSetState(fsRastState.Get());
        ctx->OMSetBlendState(fogApplyBlendState.Get(), nullptr, 0xFFFFFFFFu);
        D3D11_VIEWPORT vp{}; vp.Width = static_cast<float>(width); vp.Height = static_cast<float>(height); vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->Draw(3, 0);

        ID3D11ShaderResourceView* nullSrvs3[3] = {};
        ctx->PSSetShaderResources(0, 3, nullSrvs3);
        ID3D11SamplerState* nullSamps2[2] = {};
        ctx->PSSetSamplers(0, 2, nullSamps2);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        ID3D11RenderTargetView* restoreRTV = curRTV.Get();
        ctx->OMSetRenderTargets(1, &restoreRTV, curDSV.Get());

        // EncodeDecals (just before this pass) left the built-in forward pipeline
        // bound; put it straight back so the transparent draw loop that follows
        // (or, on a frame with none, whatever runs next) finds the state it expects.
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->IASetInputLayout(inputLayout.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->RSSetState(rasterState.Get());
        ctx->OMSetDepthStencilState(depthState.Get(), 0);
#else
        (void)ctx; (void)width; (void)height;
#endif
    }

    // Draw every decal of the frame into the currently bound colour target, between
    // the opaque and the transparent geometry — the same slot at which Metal and GL
    // put theirs into the G-buffer.
    //
    // THE ORDER BELOW IS THE WHOLE TRICK. D3D11 refuses to have one resource bound
    // as a depth-stencil view and as a shader resource at the same time, and it
    // resolves the conflict SILENTLY by unbinding one of them (the debug layer only
    // warns). So the DSV comes off the output merger BEFORE the depth SRV goes on,
    // and back on only after the SRV is gone. Get that backwards and the pass draws
    // nothing, with no error anywhere.
    //
    // intoGBuffer (deferred frame, Thema 150 S5): called right after the G-buffer
    // pass, with GB0..2 + the scene depth on the output merger. The bound RT0 IS
    // GB0, so the same code blends the UNSHADED decal colour into GB0.rgb (an
    // _SRGB view: the blend happens in linear, like GL's FRAMEBUFFER_SRGB and
    // Metal's sRGB attachment) and the resolve lights it. The RGB write mask
    // keeps GB0.a (metallic); GB1/GB2 are not bound and keep the surface's.
    void EncodeDecals(ID3D11DeviceContext* ctx, const glm::mat4& viewProj,
                      int width, int height, ContentManager* cm, bool intoGBuffer = false)
    {
        GpuPassScope _passTimer(this, "Decals");
#if !defined(HE_HAVE_SHADERC)
        (void)ctx; (void)viewProj; (void)width; (void)height; (void)cm; (void)intoGBuffer;
#else
        if (m_renderWorld.decals.empty()) return;
        if (!EnsureDecalPipeline()) return;
        if (intoGBuffer && !decalGBufPS) return;

        ComPtr<ID3D11RenderTargetView> curRTV;
        ComPtr<ID3D11DepthStencilView> curDSV;
        ctx->OMGetRenderTargets(1, curRTV.GetAddressOf(), curDSV.GetAddressOf());
        if (!curRTV || !curDSV) return; // not inside a scene pass

        // The SRV that reads what this pass has been writing depth into.
        ID3D11ShaderResourceView* depthRead =
              (curDSV.Get() == dsv.Get())         ? depthSRV.Get()
            : (curDSV.Get() == viewportDSV.Get()) ? viewportDepthSRV.Get()
                                                  : nullptr;
        if (!depthRead) return;

        const glm::mat4 invViewProj = glm::inverse(viewProj);
        // The forward variant shades itself, from the same source the material
        // HeLighting fill uses: the DOMINANT directional light, not the sky sun.
        glm::vec3 sunDir(0.0f), sunColor(0.0f);
        m_renderWorld.dominantDirectionalLight(sunDir, sunColor);

        ID3D11RenderTargetView* rtvOnly = curRTV.Get();
        ctx->OMSetRenderTargets(1, &rtvOnly, nullptr); // release the depth FIRST
        ID3D11ShaderResourceView* depthSrvs[1] = { depthRead };
        ctx->PSSetShaderResources(15, 1, depthSrvs);   // t15 heGBDepth

        ctx->VSSetShader(decalVS.Get(), nullptr, 0);
        ctx->PSSetShader(intoGBuffer ? decalGBufPS.Get() : decalPS.Get(), nullptr, 0);
        ctx->IASetInputLayout(nullptr);                 // buffer-less 36-vertex cube
        ID3D11Buffer* noVB = nullptr; UINT zeroStride = 0, zeroOffset = 0;
        ctx->IASetVertexBuffers(0, 1, &noVB, &zeroStride, &zeroOffset);
        ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->RSSetState(decalRast.Get());
        ctx->OMSetDepthStencilState(decalNoDepth.Get(), 0);
        ctx->OMSetBlendState(decalBlend.Get(), nullptr, 0xFFFFFFFF);
        ID3D11SamplerState* samplers[2] = { decalTexSampler.Get(), decalDepthSampler.Get() };
        ctx->PSSetSamplers(14, 2, samplers);            // s14 texture, s15 depth

        for (const DecalData& dcl : m_renderWorld.decals)
        {
            HE::MaterialShaderLibrary::DecalUniforms du;
            const glm::mat4 invModel = glm::inverse(dcl.transform);
            std::memcpy(du.viewProj,    &viewProj[0][0],      16 * sizeof(float));
            std::memcpy(du.model,       &dcl.transform[0][0], 16 * sizeof(float));
            std::memcpy(du.invModel,    &invModel[0][0],      16 * sizeof(float));
            std::memcpy(du.invViewProj, &invViewProj[0][0],   16 * sizeof(float));
            du.color[0] = dcl.color.r; du.color[1] = dcl.color.g;
            du.color[2] = dcl.color.b; du.color[3] = dcl.color.a;
            ID3D11ShaderResourceView* tex = resolveDecalTexture(dcl.textureId, cm);
            du.params[0] = tex ? 1.0f : 0.0f;
            // D3D conventions, identical to Metal's: SV_Position.y counts from the
            // TOP while NDC y points UP, so uv.y = 0 maps to clip.y = +1 → sign -1;
            // depth is already 0..1 in both the texture and NDC → scale 1, bias 0.
            // (Vulkan: +1/1/0 — its NDC y points down. GL: +1/2/-1 — its NDC z is
            // -1..1.)
            du.params[1] = -1.0f;
            du.params[2] =  1.0f;
            du.params[3] =  0.0f;
            du.vp[0] = static_cast<float>(width);
            du.vp[1] = static_cast<float>(height);
            du.sunDir[0]   = sunDir.x;   du.sunDir[1]   = sunDir.y;   du.sunDir[2]   = sunDir.z;
            du.sunColor[0] = sunColor.r; du.sunColor[1] = sunColor.g; du.sunColor[2] = sunColor.b;
            du.ambient[0]  = m_renderWorld.ambient.r;
            du.ambient[1]  = m_renderWorld.ambient.g;
            du.ambient[2]  = m_renderWorld.ambient.b;
            du.camPos[0]   = m_renderWorld.camera.position.x;
            du.camPos[1]   = m_renderWorld.camera.position.y;
            du.camPos[2]   = m_renderWorld.camera.position.z;

            D3D11_MAPPED_SUBRESOURCE md{};
            if (FAILED(ctx->Map(decalCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &md))) continue;
            std::memcpy(md.pData, &du, sizeof(du));
            ctx->Unmap(decalCB.Get(), 0);
            ctx->VSSetConstantBuffers(13, 1, decalCB.GetAddressOf()); // b13 HeDecal, both stages
            ctx->PSSetConstantBuffers(13, 1, decalCB.GetAddressOf());

            // The shader references heDecalTex unconditionally, so an untextured
            // decal still needs something bound — the 1×1 white default, which the
            // hasTexture flag then makes a no-op.
            ID3D11ShaderResourceView* texSrv = tex ? tex : dummyTexture.Get();
            ctx->PSSetShaderResources(14, 1, &texSrv); // t14 heDecalTex

            ctx->Draw(36, 0);
            ++counters.draws;
            counters.tris += 12;
        }

        // Unbind t14/t15 BEFORE the depth goes back on the output merger.
        ID3D11ShaderResourceView* nulls2[2] = { nullptr, nullptr };
        ctx->PSSetShaderResources(14, 2, nulls2);
        ID3D11RenderTargetView* restoreRTV = curRTV.Get();
        ctx->OMSetRenderTargets(1, &restoreRTV, curDSV.Get());

        // Restore everything the pass clobbered for the transparent draws that
        // follow: shaders, input layout, raster/depth/blend state. Constant buffer
        // slot b13 and t14/t15 are the decal pass's own — nothing else in this
        // renderer binds them, which is exactly why the shader library pins them
        // there.
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->IASetInputLayout(inputLayout.Get());
        ctx->RSSetState(rasterState.Get());
        ctx->OMSetDepthStencilState(depthState.Get(), 0);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
#endif
    }

    // ── Deferred render path (Thema 150, docs/deferred-renderer-plan.md §10) ──
    // GL's / Metal-two-pass structure on D3D11: the opaque geometry goes into a
    // three-target G-buffer (§3: GB0 R8G8B8A8_UNORM_SRGB base + metallic, GB1
    // RGBA16F oct normal + roughness + specular, GB2 RGBA16F emissive + AO) and
    // into the scene depth, which is ALREADY typeless with a DSV and an SRV
    // (createDepthViews) — no depth copy, the decal pass's DSV-off/SRV-on order
    // instead. The fullscreen resolve is MaterialShaderLibrary::deferredResolve
    // [Clustered](HLSL): the SAME heLitP graph materials shade with, so no
    // second lighting implementation lives here. Its registers are the
    // kHlslResolve* contract (b4, t27..t30 / s2,s4,s5,s6) on top of the
    // material pin table. No tile/single-pass variant: D3D has no framebuffer
    // fetch (§10.6).
    ComPtr<ID3D11Texture2D>          gbTex[3];
    ComPtr<ID3D11RenderTargetView>   gbRTV[3];
    ComPtr<ID3D11ShaderResourceView> gbSRV[3];
    uint32_t gbW = 0, gbH = 0;
    bool     gbFailed = false;                     // one log line for a failed allocation
    ComPtr<ID3D11PixelShader>  gbufferPS;          // GBufPS (kSceneHLSL), built-in materials
    ComPtr<ID3D11VertexShader> resolveVS;          // fullscreenVertex(HLSL), no varyings
    ComPtr<ID3D11PixelShader>  resolvePS;          // deferredResolve(HLSL), 8-light window
    ComPtr<ID3D11PixelShader>  resolveClusteredPS; // deferredResolveClustered(HLSL), optional
    ComPtr<ID3D11Buffer>       resolveCB;          // ResolveUniforms → b4
    ComPtr<ID3D11Buffer>       resolveLightCB;     // the resolve draw's OWN HeLighting → b0
    ComPtr<ID3D11SamplerState> gbPointClamp;       // G-buffer + depth: uv is texel-exact
    // Built once in createPipeline, like the GI kernels: the editor reads
    // supportsDeferredRendering at startup (EditorApplication applies the saved
    // RenderPath only when it is true), so a lazy first-frame build would leave
    // a saved "Deferred" forward without a word.
    bool deferredReady = false;

    bool createDeferredPipelines()
    {
        deferredReady = false;
#if !defined(HE_HAVE_SHADERC)
        // The resolve is cross-compiled at runtime (like the decal pass); a
        // flavour without the compiler keeps the capability off.
        return false;
#else
        if (!device || !postFxReady || !m_matReady) return false;
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        auto compile = [&](const std::string& src, const char* name, const char* entry,
                           const char* profile, ComPtr<ID3DBlob>& out,
                           const char* consequence = "the deferred path stays off") -> bool
        {
            ComPtr<ID3DBlob> err;
            if (SUCCEEDED(timedD3DCompile(src.c_str(), src.size(), name, nullptr, nullptr,
                                     entry, profile, flags, 0, &out, &err)))
                return true;
            HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: deferred ") + name + " compile failed — "
                + consequence + ": " + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
            return false;
        };
        using Backend = HE::MaterialShaderLibrary::Backend;
        ComPtr<ID3DBlob> gbBlob, vsBlob, psBlob;
        const std::string sceneSource = std::string(kSkyFuncHLSL) + kSceneHLSL;
        const HE::MaterialShaderLibrary::Compiled& vc = m_matShaderLib.fullscreenVertex(Backend::HLSL);
        const HE::MaterialShaderLibrary::Compiled& rc = m_matShaderLib.deferredResolve(Backend::HLSL);
        if (!vc.ok || !rc.ok || vc.source.empty() || rc.source.empty())
        {
            HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: deferred resolve cross-compile failed — "
                "the deferred path stays off: ") + vc.log + " " + rc.log).c_str());
            return false;
        }
        if (!compile(sceneSource, "GBufPS", "GBufPS", "ps_5_0", gbBlob)
            || !compile(vc.source, "resolveVS", "main", "vs_5_0", vsBlob)
            || !compile(rc.source, "resolvePS", "main", "ps_5_0", psBlob))
            return false;
        if (FAILED(device->CreatePixelShader(gbBlob->GetBufferPointer(), gbBlob->GetBufferSize(), nullptr, &gbufferPS))
            || FAILED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &resolveVS))
            || FAILED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &resolvePS)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: deferred shader-object creation failed");
            return false;
        }
        // The clustered resolve only where the raw cluster lists exist (the
        // same rule as the clustered graph materials). A failure costs the
        // clustering, not the path: the window resolve still lights 8 lights.
        if (matClustered())
        {
            const HE::MaterialShaderLibrary::Compiled& cc = m_matShaderLib.deferredResolveClustered(Backend::HLSL);
            ComPtr<ID3DBlob> ccBlob;
            if (!cc.ok || cc.source.empty())
                HE_LOG_WARN(RHI, "%s", (std::string("D3D11Renderer: clustered resolve cross-compile failed — "
                    "deferred keeps the 8-light window: ") + cc.log).c_str());
            else if (compile(cc.source, "resolveClusteredPS", "main", "ps_5_0", ccBlob,
                             "deferred keeps the 8-light window"))
                device->CreatePixelShader(ccBlob->GetBufferPointer(), ccBlob->GetBufferSize(), nullptr,
                                          &resolveClusteredPS);
        }
        auto makeCB = [&](UINT bytes, ComPtr<ID3D11Buffer>& out) -> bool {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth      = (bytes + 15u) & ~15u;
            bd.Usage          = D3D11_USAGE_DYNAMIC;
            bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            return SUCCEEDED(device->CreateBuffer(&bd, nullptr, &out));
        };
        D3D11_SAMPLER_DESC sd{};
        sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD   = D3D11_FLOAT32_MAX;
        if (!makeCB(sizeof(HE::MaterialShaderLibrary::ResolveUniforms), resolveCB)
            || !makeCB(sizeof(HE::MaterialShaderLibrary::Lighting), resolveLightCB)
            || FAILED(device->CreateSamplerState(&sd, &gbPointClamp)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: deferred resource allocation failed");
            return false;
        }
        deferredReady = true;
        HE_LOG_INFO(RHI, "D3D11Renderer: deferred path ready (G-buffer + %s resolve)",
                    resolveClusteredPS ? "clustered" : "8-light window");
        return true;
#endif
    }

    // The G-buffer at the scene's size, rebuilt when it changes. Lazy (first
    // deferred frame) — a forward-only session never allocates it.
    bool ensureGBufferTargets(uint32_t w, uint32_t h)
    {
        if (gbRTV[0] && gbW == w && gbH == h) return true;
        for (int i = 0; i < 3; ++i) { gbRTV[i].Reset(); gbSRV[i].Reset(); gbTex[i].Reset(); }
        gbW = gbH = 0;
        if (w == 0 || h == 0) return false;
        const DXGI_FORMAT fmts[3] = { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                                      DXGI_FORMAT_R16G16B16A16_FLOAT,
                                      DXGI_FORMAT_R16G16B16A16_FLOAT };
        for (int i = 0; i < 3; ++i)
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w; td.Height = h;
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmts[i]; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &gbTex[i]))
                || FAILED(device->CreateRenderTargetView(gbTex[i].Get(), nullptr, &gbRTV[i]))
                || FAILED(device->CreateShaderResourceView(gbTex[i].Get(), nullptr, &gbSRV[i])))
            {
                for (int k = 0; k < 3; ++k) { gbRTV[k].Reset(); gbSRV[k].Reset(); gbTex[k].Reset(); }
                if (!gbFailed)
                {
                    gbFailed = true;
                    HE_LOG_ERROR(RHI, "D3D11Renderer: G-buffer allocation failed (%ux%u) — frame stays forward", w, h);
                }
                return false;
            }
        }
        gbW = w; gbH = h;
        return true;
    }

    // Drain the editor's material/mesh hot-reload requests at DrawScene top. Dropping the ComPtr
    // is GPU-safe (the D3D11 runtime keeps the resource alive until pending GPU work finishes),
    // so the entry can be erased immediately; the mesh/material re-resolves next frame.
    void processPendingInvalidations()
    {
        for (const HE::UUID& id : pendingMatInval)
        {
            materialTexCache.erase(id);
            matKeyCache.erase(id);
        }
        pendingMatInval.clear();
        for (const HE::UUID& id : pendingTexInval)
        {
            std::string key = graphTexKey(id, {});
            graphTexCache.erase(key);
            graphTexCache.erase(key + "#arr"); // its texture-array upload
            uiTexCache.erase(key);
        }
        pendingTexInval.clear();
        meshStreamCounters().meshInvalidations.fetch_add(
            static_cast<uint32_t>(pendingMeshInval.size()), std::memory_order_relaxed);
        for (const HE::UUID& id : pendingMeshInval)
        {
            if (const auto it = meshCache.find(id); it != meshCache.end())
            {
                m_geoPool.release(it->second.geo, 1);   // back in the pool after the next DrawScene's tick; the context orders the reuse after the draws
                m_gpuScene.invalidateMesh(id);
                meshCache.erase(it);
            }
            skeletalMeshCache.erase(id);
            // Just this mesh's BLAS: its range turns into dead space and it
            // rebuilds lazily. Dropping the whole cache here cost every BVH of
            // the scene per re-stitched terrain chunk (Thema 221, GiBlasStore.h).
            giBlas.erase(id);
        }
        // A rebuilt mesh (sculpt, terrain LOD/tessellation) can change the scene
        // box without changing which objects exist → re-check the probe grid fit.
        if (!pendingMeshInval.empty()) giGridTrack.meshRebuilt = true;
        // A freed buffer stays in the driver's cache on D3D11 (see the RVT pool growth): a batch of dropped meshes, e.g. the RVT scratch
        // landscape letting go of its chunks (Thema 333), only returns its video memory after a Trim. A single sculpted chunk is not worth
        // the ~16 ms it takes.
        const bool bigBatch = pendingMeshInval.size() >= 32;
        pendingMeshInval.clear();
        if (bigBatch)
        {
            context->Flush();
            ComPtr<IDXGIDevice3> dxgi3;
            if (SUCCEEDED(device.As(&dxgi3))) dxgi3->Trim();
        }
    }

    // Build the queued materials' VS/PS ahead of their first draw (WarmupMaterials).
    // Runs at DrawScene top so the FXC round lands before the loop below would pay it
    // per draw. A material instance shares its master's hash, so a whole family warms
    // on the first id; the rest are cache hits. The D3D11 cache is keyed by hash alone
    // (blend/depth are pass state), so one build covers opaque AND blended draws.
    // Built-in-PBR materials resolve no shader and are skipped.
    // `deferred`: the frame renders the deferred path — warm each material's
    // G-buffer variant too, so the first deferred frame does not hitch on its
    // cross-compile (GL's WarmupMaterials rule).
    void drainMaterialWarmup(ContentManager* cm, bool deferred = false)
    {
        if (pendingMatWarmup.empty()) return;
        if (!m_matReady || !cm) { pendingMatWarmup.clear(); return; }
        std::vector<HE::UUID> ids;
        ids.swap(pendingMatWarmup);
        int built = 0;
        for (const HE::UUID& id : ids)
        {
            uint64_t hash = 0; std::string frag, vertBody;
            if (!m_matShaderLib.resolveShaders(*cm, id, hash, frag, vertBody)) continue;
            foldDisplacement(*cm, id, hash);
            if (deferred && deferredReady)
            {
                uint64_t gbHash = 0; std::string gbFrag, gbVert;
                if (m_matShaderLib.resolveGBufferShaders(*cm, id, gbHash, gbFrag, gbVert))
                {
                    foldDisplacement(*cm, id, gbHash);
                    if (GetOrBuildMaterialShaders(gbHash, gbFrag, gbVert, nullptr, false, /*gbuffer=*/true))
                        ++built;
                }
            }
            if (m_materialShaders.count(hash)) continue; // already warm (or a cached miss)
            const MaterialShaderVariant* pre =
                HE::MaterialShaderLibrary::precompiledFor(cm->getMaterial(id), HE::RendererBackend::D3D11);
            if (GetOrBuildMaterialShaders(hash, frag, vertBody, pre, /*transparent=*/false))
                ++built;
        }
        if (built > 0)
            HE_LOG_INFO(RHI, "%s",
                ("D3D11Renderer: warmed up " + std::to_string(built) + " material shader set(s)").c_str());
    }

    // ── The GPU-driven path (gpu-driven step 26: D3D12's steps 22 and 23 on D3D11's immediate context) ─────────────────────────
    // Static meshes live in one pool (HE::GeometryPool: m_geoV / m_geoI, DEFAULT buffers filled by UpdateSubresource, a grown pool
    // copied over on the GPU) and the Instances table of the GPU scene in m_instBuf. kInstCullHLSL culls every view of a pass in
    // one dispatch: each visible object is appended to its bucket's slice of the view's list and counted in the bucket's
    // 32-byte record. The pass draws one DrawIndexedInstancedIndirect per bucket from byte 8 of that record (D3D11 has no
    // multi-draw and no count buffer, so a bucket nothing of which is visible is an empty draw) over the pool's buffers; the
    // record's start instance is the slice's first slot, which the instanced vertex shaders get through INSTANCEIX (a
    // per-instance attribute: SV_InstanceID leaves the start instance out) and read the list at t3 by, a graph material's twin
    // as per-instance vertices. The immediate context orders every copy, dispatch and draw by itself: no rings, no states.
    // HE_GPU_CULL=0 is the CPU path; the CPU culls only what no bucket takes (FrameCull::cullPast, ShadowViewCpu::first / extra).
    // Step 46 brings the cluster LOD (runClusters) and the camera's depth pyramid (encodeCameraHiZ) of D3D12 here.
    // shortcut: no foliage on the GPU (D3D12's step 25), no masked buckets. Upgrade = that step on D3D11.
    HE::GeometryPool                 m_geoPool = HE::GeometryPool{};   // (the impl is an aggregate, its explicit default constructor needs this spelling)
    ComPtr<ID3D11Buffer>             m_geoV, m_geoI;
    UINT64                           m_geoVCap = 0, m_geoICap = 0;
    HE::GpuSceneMirror               m_gpuScene;
    uint64_t                         m_gpuSceneWalk = ~0ull;
    ComPtr<ID3D11Buffer>             m_instBuf;      // the Instances table (HE::GpuInstance, 144 B), t0 of the cull
    ComPtr<ID3D11ShaderResourceView> m_instSRV;
    UINT                             m_instCap = 0;  // bytes
    static constexpr UINT k_cullRecord = 32;   // bytes per (view, bucket): 2 words unused, DrawIndexedInstanced's 5 words from byte 8, pad
    struct Buf11 { ComPtr<ID3D11Buffer> buf; ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11UnorderedAccessView> uav; UINT cap = 0; };
    // The survivors of one cull: per (view, bucket) its record, per (view, slot) its matrices; `twin` the matrices again, as vertices.
    struct CullRing11
    {
        Buf11    args, out, twin;
        uint32_t views = 0;
        uint64_t culledFor = ~0ull;   // the DrawScene that culled with this ring
    };
    // The cluster LOD of a site's buckets, D3D12's ClusterSite12 (its members' comments say more).
    struct ClusterSite11
    {
        HE::ClusterTables       T;
        HE::ClusterTables::Rows R;
        uint64_t  tablesFor = ~0ull;   // CullSite11::serial the tables are for
        bool      marked = false;      // site.list carries the cluster buckets' high bit: kInstCullHLSL leaves them out
        bool      on = false;          // this frame's select ran: the site's draws take the cluster rows
        uint64_t  serial = ~0ull;      // the DrawScene it ran in
        uint32_t  views = 0, poolCap = 0, dynBase = 0;
        uint64_t  poolGen = 0, poolGeo = ~0ull;
        uint32_t  capN = 0, capG = 0, capC = 0;
        uint64_t  shortfalls = 0;      // selections that ran out of room: a kept shadow map drawn from one is drawn again
        Buf11     works, info, cmds, slots, twin, pool, stat, dbg, args, argsRead, lists, rows, viewsB, clipsB;
        struct Readback { ComPtr<ID3D11Buffer> buf; UINT cap = 0; uint32_t views = 0, words = 0; uint64_t gen = 0; } rb[4];   // `stat` on its way back
        uint32_t  rbAt = 0;
        std::vector<uint32_t> fbBits;  // the last read feedback (used words, then wanted words) for ClusterArena::tick
    };
    struct CullSite11
    {
        HE::CullBuckets                  b;
        ComPtr<ID3D11Buffer>             list;   ComPtr<ID3D11ShaderResourceView> listSRV;   // bucketOf per object, then bucketBase per bucket
        UINT                             listCap = 0;
        uint64_t                         drawVersion = ~0ull;   // GpuSceneMirror::drawVersion the buckets were built for
        uint32_t                         resident = 0;
        uint64_t                         serial = 0;            // counts the rebuilds
        CullRing11                       ring[2];               // 0 the passes', 1 the pyramid's occluders
        ClusterSite11                    clu;
        bool                             twins = false;         // some draw reads the matrices as vertices (graph materials, SSR's pre-pass)
        uint64_t                         verifyFrame = 0;
    };
    CullSite11                       m_shadowGpu, m_cameraGpu;
    ComPtr<ID3D11Buffer>             m_instIds;   // 0, 1, 2, ... (vertex buffer k_instanceIdSlot)
    UINT                             m_instIdCap = 0;
    ComPtr<ID3D11ComputeShader>      m_cullCS;
    bool                             m_cullFailed = false;
    ComPtr<ID3D11Buffer>             m_cullDims;
    Buf11                            m_cullPlanes, m_cullClips;
    std::vector<glm::vec4>           m_cullPlanesCpu;
    // Per-frame scratch, kept: the views' matrices, the verify's visibility flags, the bucket list and the args on their way up.
    std::vector<glm::mat4>           m_cullVp, m_cullViewClips, m_camVp;
    std::vector<uint8_t>             m_cullVis;
    std::vector<uint32_t>            m_cullList, m_cullArgs;
    std::vector<int>                 m_shadowGpuViewOf;   // per shadow view: its index among the GPU views, -1 = the CPU's
    std::vector<uint32_t>            m_shadowSkips, m_shadowSkipsScanned, m_shadowBlocked;
    uint64_t                         m_shadowBlockedFor = ~0ull;
    std::vector<DrawCall>            m_camDraws;          // the camera route: one draw per bucket, DrawCall::gpuArgs = bucket
    uint64_t                         m_camDrawsSerial = ~0ull;
    uint32_t                         m_camAoView = 0, m_camCleanView = 0;   // the views with the SSAO's and the unjittered matrices
    bool                             m_camGpuOn = false;                    // planCameraGpu took this DrawScene's buckets
    std::unordered_map<HE::UUID, bool> m_camMatOk;                          // scratch: planCameraGpu's answer per material
    // HE_TAA_STATICVEL=0: every object draws its own velocity (A/B), which the GPU's buckets cannot.
    static bool staticVelocityOn() { static const bool on = [] { const char* e = std::getenv("HE_TAA_STATICVEL"); return !(e && *e == '0'); }(); return on; }
    uint64_t                         m_instVerifySerial = ~0ull, m_instVerifyCount = 0;
    static bool cullVerify() { static const bool on = std::getenv("HE_GPU_CULL_VERIFY") != nullptr; return on; }

    // A structured buffer of `bytes` (a multiple of `stride`) that shaders can read; `srv` gets a view over all of it (null: the
    // caller makes its own, as the cull's slices), `uav` also makes it writable by a compute shader. A failed create leaves the
    // outputs as they were. false when the device cannot make it (a huge scene's list).
    bool makeStructured(ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* uav,
                        UINT64 bytes, UINT stride, D3D11_USAGE usage)
    {
        if (bytes == 0 || bytes > 0x7FFFFFFFull) return false;
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = static_cast<UINT>(bytes); d.Usage = usage; d.StructureByteStride = stride;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0u);
        if (usage == D3D11_USAGE_DYNAMIC) d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_UNKNOWN; sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd.Buffer.NumElements = d.ByteWidth / stride;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_UNKNOWN; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = d.ByteWidth / stride;
        ComPtr<ID3D11Buffer> b; ComPtr<ID3D11ShaderResourceView> s; ComPtr<ID3D11UnorderedAccessView> u;
        if (FAILED(device->CreateBuffer(&d, nullptr, &b)) || (srv && FAILED(device->CreateShaderResourceView(b.Get(), &sd, &s)))
            || (uav && FAILED(device->CreateUnorderedAccessView(b.Get(), &ud, &u))))
            return false;
        buf = std::move(b);
        if (srv) *srv = std::move(s);
        if (uav) *uav = std::move(u);
        return true;
    }
    // `b` with room for `bytes`, its content lost when it must grow: `stride` > 0 a structured buffer, 0 a raw one. Views by `bind`
    // (shader resource, unordered access); `bind` may name the vertex or index buffer too, `misc` the indirect arguments.
    bool roomFor(Buf11& b, UINT64 bytes, UINT stride, UINT bind, UINT misc = 0)
    {
        if (b.buf && b.cap >= bytes) return true;
        const UINT unit = stride ? stride : 16;
        bytes = (std::max<UINT64>(bytes, 256) + unit - 1) / unit * unit;
        if (bytes > 0x7FFFFFFFull) return false;
        const bool views = (bind & (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)) != 0;
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = static_cast<UINT>(bytes); d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = bind; d.StructureByteStride = stride;
        d.MiscFlags = misc | (stride ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : views ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS : 0u);
        Buf11 n;
        n.cap = d.ByteWidth;
        if (FAILED(device->CreateBuffer(&d, nullptr, &n.buf))) return false;
        if (bind & D3D11_BIND_SHADER_RESOURCE)
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = stride ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
            sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
            sd.BufferEx.NumElements = d.ByteWidth / (stride ? stride : 4);
            sd.BufferEx.Flags = stride ? 0 : D3D11_BUFFEREX_SRV_FLAG_RAW;
            if (FAILED(device->CreateShaderResourceView(n.buf.Get(), &sd, &n.srv))) return false;
        }
        if (bind & D3D11_BIND_UNORDERED_ACCESS)
        {
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = stride ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
            ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            ud.Buffer.NumElements = d.ByteWidth / (stride ? stride : 4);
            ud.Buffer.Flags = stride ? 0 : D3D11_BUFFER_UAV_FLAG_RAW;
            if (FAILED(device->CreateUnorderedAccessView(n.buf.Get(), &ud, &n.uav))) return false;
        }
        b = std::move(n);
        return true;
    }
    void copyIn(ID3D11Buffer* b, UINT64 at, const void* data, UINT64 bytes)
    {
        // In pieces: a driver takes the bytes of one call into memory of its own first.
        for (UINT64 done = 0; done < bytes;)
        {
            const UINT64 n = std::min<UINT64>(bytes - done, 32u << 20);
            const D3D11_BOX box{ static_cast<UINT>(at + done), 0, 0, static_cast<UINT>(at + done + n), 1, 1 };
            context->UpdateSubresource(b, 0, &box, static_cast<const uint8_t*>(data) + done, 0, 0);
            done += n;
        }
    }
    bool uploadWhole(Buf11& b, const void* data, UINT64 bytes, UINT stride, UINT bind = D3D11_BIND_SHADER_RESOURCE)
    {
        if ((!b.buf || b.cap < bytes) && !roomFor(b, bytes + bytes / 4, stride, bind)) return false;
        copyIn(b.buf.Get(), 0, data, bytes);
        return true;
    }
    // The instance numbers 0 .. n-1 at vertex buffer slot k_instanceIdSlot, where the instanced vertex shaders read INSTANCEIX.
    bool ensureInstanceIds(UINT n)
    {
        if (m_instIds && m_instIdCap >= n) return true;
        n = std::max(n, m_instIdCap * 2);
        std::vector<uint32_t> ids(n);
        std::iota(ids.begin(), ids.end(), 0u);
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = n * 4; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA init{}; init.pSysMem = ids.data();
        ComPtr<ID3D11Buffer> b;
        if (FAILED(device->CreateBuffer(&d, &init, &b))) return false;
        m_instIds = std::move(b); m_instIdCap = n;
        return true;
    }
    void bindInstanceIds(ID3D11DeviceContext* ctx)
    {
        const UINT stride = 4, zero = 0;
        ctx->IASetVertexBuffers(k_instanceIdSlot, 1, m_instIds.GetAddressOf(), &stride, &zero);
    }
    // A pool buffer that holds at least `want` bytes: a bigger one gets the old bytes copied over on the GPU.
    bool growPoolBuffer(ComPtr<ID3D11Buffer>& buf, UINT64& cap, UINT64 want, UINT bind)
    {
        if (buf && cap >= want) return true;
        if (want > 0x7FFFFFFFull) return false;
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = static_cast<UINT>(want); d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = bind;
        ComPtr<ID3D11Buffer> nb;
        if (FAILED(device->CreateBuffer(&d, nullptr, &nb))) return false;
        if (buf)
        {
            const D3D11_BOX all{ 0, 0, 0, static_cast<UINT>(cap), 1, 1 };
            context->CopySubresourceRegion(nb.Get(), 0, 0, 0, 0, buf.Get(), 0, &all);
        }
        buf = std::move(nb); cap = want;
        return true;
    }
    // A static mesh into the pool (resolveMesh): its range, its bytes, its two buffers. false = nothing changed (the caller gives
    // the mesh buffers of its own; the GPU scene then does not list it and the CPU draws it).
    bool uploadPooledMesh(GpuMesh& mesh, const std::vector<float>& interleaved, const std::vector<uint32_t>& indices)
    {
        const UINT64 vbytes = interleaved.size() * sizeof(float), ibytes = indices.size() * sizeof(uint32_t);
        if (vbytes == 0 || ibytes == 0 || !device) return false;
        const HE::GeometryPool::Range r = m_geoPool.allocate(vbytes, ibytes);
        const ID3D11Buffer* const wasV = m_geoV.Get(); const ID3D11Buffer* const wasI = m_geoI.Get();
        const bool ok = growPoolBuffer(m_geoV, m_geoVCap, m_geoPool.vertexCapacity(), D3D11_BIND_VERTEX_BUFFER)
                     && growPoolBuffer(m_geoI, m_geoICap, m_geoPool.indexCapacity(),  D3D11_BIND_INDEX_BUFFER);
        if (m_geoV.Get() != wasV || m_geoI.Get() != wasI)   // a pool that grew: every pooled mesh names the new buffers
        {
            if (wasV)
                HE_LOG_INFO(RHI, "D3D11Renderer: geometry pool buffers now %llu / %llu KB (vertex / index)",
                            static_cast<unsigned long long>(m_geoVCap / 1024), static_cast<unsigned long long>(m_geoICap / 1024));
            for (auto& kv : meshCache)
                if (kv.second.geo.valid()) { kv.second.vbuf = m_geoV; kv.second.ibuf = m_geoI; }
        }
        if (!ok) { m_geoPool.release(r, 1); return false; }
        meshStreamCounters().meshUploads.fetch_add(1, std::memory_order_relaxed);
        meshStreamCounters().meshUploadBytes.fetch_add(vbytes + ibytes, std::memory_order_relaxed);
        const D3D11_BOX vb{ static_cast<UINT>(r.vbOffset), 0, 0, static_cast<UINT>(r.vbOffset + vbytes), 1, 1 };
        const D3D11_BOX ib{ static_cast<UINT>(r.ibOffset), 0, 0, static_cast<UINT>(r.ibOffset + ibytes), 1, 1 };
        context->UpdateSubresource(m_geoV.Get(), 0, &vb, interleaved.data(), 0, 0);
        context->UpdateSubresource(m_geoI.Get(), 0, &ib, indices.data(), 0, 0);
        mesh.geo = r; mesh.vbuf = m_geoV; mesh.ibuf = m_geoI;
        mesh.vbOffset = static_cast<UINT>(r.vbOffset); mesh.ibOffset = static_cast<UINT>(r.ibOffset);
        mesh.indexCount = static_cast<UINT>(indices.size());
        return true;
    }
    // `bytes` of `src` read back at once into `out`: the verify modes only, the stall is the point.
    bool readBack(ID3D11Buffer* src, UINT bytes, std::vector<uint8_t>& out)
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> st;
        if (FAILED(device->CreateBuffer(&d, nullptr, &st))) return false;
        const D3D11_BOX box{ 0, 0, 0, bytes, 1, 1 };
        context->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, src, 0, &box);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(context->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        out.assign(static_cast<const uint8_t*>(m.pData), static_cast<const uint8_t*>(m.pData) + bytes);
        context->Unmap(st.Get(), 0);
        return true;
    }

    // Once per walk, after the walk's bound refine: the Instances table follows the world, only the changed byte ranges travel.
    // (The Params / Sections / Extras tables of the mirror have no reader on D3D11: no bindless, no GPU material table.)
    void uploadGpuScene(ContentManager* cm)
    {
        if (m_gpuSceneWalk == m_renderWorld.walkSerial) return;
        m_gpuSceneWalk = m_renderWorld.walkSerial;
        HE_PROFILE_SCOPE_N("D3D11::GpuScene");
        m_gpuScene.update(m_renderWorld);
        if (m_extractor.verify() && !m_gpuScene.matchesRebuild(m_renderWorld))
            HE_LOG_ERROR(RHI, "D3D11Renderer: the GPU scene tables differ from a fresh build (walk %llu)",
                         static_cast<unsigned long long>(m_renderWorld.walkSerial));
        // The mesh table from the mesh cache (never loads; what is not uploaded yet stays pending).
        const HE::GpuSceneMirror::MeshLookup cached = [this, cm](const HE::UUID& id, HE::GpuMeshEntry& e, HE::UUID& material, bool& coming) {
            const auto it = meshCache.find(id);
            if (it == meshCache.end() || !it->second.geo.valid()) return false;
            e.firstIndex = it->second.geo.firstIndex();
            e.indexCount = it->second.indexCount;
            e.baseVertex = static_cast<int32_t>(it->second.geo.baseVertex());
            HE::contentMeshMaterial(cm, id, material, coming);
            return true;
        };
        m_gpuScene.resolveMeshes(cached);
        if (m_extractor.verify() && !m_gpuScene.meshesMatch(cached))
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: the GPU mesh table differs from the mesh cache");
        const size_t need = m_gpuScene.bytes(HE::GpuSceneMirror::Instances);
        size_t moved = 0;
        if (need > 0)
        {
            const uint8_t* src = static_cast<const uint8_t*>(m_gpuScene.data(HE::GpuSceneMirror::Instances));
            if (!m_instBuf || need > m_instCap)
            {
                // A table that outgrew its buffer gets a bigger one, filled whole.
                const UINT64 cap = (std::max<UINT64>(need + need / 2, 64 * 1024) + sizeof(HE::GpuInstance) - 1) / sizeof(HE::GpuInstance) * sizeof(HE::GpuInstance);
                ComPtr<ID3D11Buffer> nb; ComPtr<ID3D11ShaderResourceView> ns;
                if (makeStructured(nb, std::addressof(ns), nullptr, cap, sizeof(HE::GpuInstance), D3D11_USAGE_DEFAULT))
                {
                    m_instBuf = std::move(nb); m_instSRV = std::move(ns); m_instCap = static_cast<UINT>(cap);
                    const D3D11_BOX whole{ 0, 0, 0, static_cast<UINT>(need), 1, 1 };
                    context->UpdateSubresource(m_instBuf.Get(), 0, &whole, src, 0, 0);
                    moved = need;
                }
                else { m_instBuf.Reset(); m_instSRV.Reset(); m_instCap = 0; }
            }
            else
                for (const HE::GpuSceneMirror::Range& r : m_gpuScene.dirtyRanges(HE::GpuSceneMirror::Instances))
                {
                    const D3D11_BOX box{ static_cast<UINT>(r.offset), 0, 0, static_cast<UINT>(r.offset + r.bytes), 1, 1 };
                    context->UpdateSubresource(m_instBuf.Get(), 0, &box, src + r.offset, 0, 0);
                    moved += r.bytes;
                }
        }
        meshStreamCounters().instanceUploadBytes.fetch_add(moved, std::memory_order_relaxed);
    }
    // Shutdown / device loss: the pool, the table and the cull resources go.
    void resetGpuScene()
    {
        m_geoPool = HE::GeometryPool{};
        m_geoV.Reset(); m_geoI.Reset(); m_geoVCap = m_geoICap = 0;
        m_gpuScene = HE::GpuSceneMirror{};
        m_gpuSceneWalk = ~0ull;
        m_instBuf.Reset(); m_instSRV.Reset(); m_instCap = 0;
        m_shadowGpu = CullSite11{}; m_cameraGpu = CullSite11{};
        m_cullCS.Reset(); m_cullFailed = false;
        m_cullDims.Reset(); m_cullPlanes = Buf11{}; m_cullClips = Buf11{};
        m_camDraws.clear(); m_camDrawsSerial = ~0ull;
        m_instIds.Reset(); m_instIdCap = 0;
        m_clu = ClusterArena11{}; m_cluChanged.clear(); m_skinClu = SkinClu11{};
        m_cluCS.Reset(); m_cluDims.Reset(); m_cluFailed = false;
        m_hiz = HiZ11{};
    }

    bool ensureInstanceCull()
    {
        if (m_cullCS) return true;
        if (m_cullFailed || !device) return false;
        HE_PROFILE_SCOPE_N("D3D11::CullInit");
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        ComPtr<ID3DBlob> cs, err;
        D3D11_BUFFER_DESC dd{};
        dd.ByteWidth = 32; dd.Usage = D3D11_USAGE_DEFAULT; dd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const std::string src = std::string(kHizTestHLSL) + kInstCullHLSL;
        const bool ok = SUCCEEDED(timedD3DCompile(src.c_str(), src.size(), "instcull", nullptr, nullptr, "main", "cs_5_0",
                                                  flags, 0, &cs, &err))
                     && SUCCEEDED(device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &m_cullCS))
                     && SUCCEEDED(device->CreateBuffer(&dd, nullptr, &m_cullDims));
        if (ok) return true;
        m_cullFailed = true;
        m_cullCS.Reset(); m_cullDims.Reset();
        HE_LOG_ERROR(RHI, "D3D11Renderer: the GPU cull pipeline failed, the CPU path stays: %s",
                     err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        return false;
    }

    // The GPU route's preconditions that do not depend on the pass: the switch, a live frame (not a still or an RVT page), the
    // tables of THIS walk, the pool, the pipeline.
    bool gpuCullReady(bool wanted) const
    {
        const uint32_t n = m_renderWorld.meshObjectCount;
        return wanted && mbRealFrame && !rvtPagePass && n > 0 && m_gpuScene.instances().size() == n
            && m_gpuSceneWalk == m_renderWorld.walkSerial && m_instSRV && m_geoV && m_geoI && !m_cullFailed;
    }

    // `site.b` for this walk: kept, or built from the tables and sent up when an object, a mesh's residency or a drawn
    // material changed. `build(HE::CullBuckets&)` makes the list.
    template <class Build>
    bool updateCullBuckets(CullSite11& site, Build&& build, const char* what)
    {
        uint32_t resident = 0;
        for (const HE::GpuMeshEntry& me : m_gpuScene.meshes()) resident += me.resident;
        const uint32_t n = m_renderWorld.meshObjectCount;
        const bool rebuild = !site.list || site.drawVersion != m_gpuScene.drawVersion()   // not on a move alone
                          || !m_gpuScene.dirtyRanges(HE::GpuSceneMirror::Meshes).empty()
                          || resident != site.resident || n != site.b.bucketOf.size();
        if (!rebuild && cullVerify())
        {
            HE::CullBuckets fresh;
            build(fresh);
            if (!(fresh == site.b))
                HE_LOG_ERROR(RHI, "D3D11Renderer: GPU %s cull kept a stale bucket list (MISMATCH)", what);
        }
        if (!rebuild) return site.b.buckets > 0;
        HE_PROFILE_SCOPE_N("D3D11::CullBuckets");
        site.resident = resident; site.drawVersion = m_gpuScene.drawVersion();
        build(site.b);
        ++site.serial;
        const HE::CullBuckets& cb = site.b;
        m_cullList.resize(size_t(n) + cb.buckets);
        std::memcpy(m_cullList.data(), cb.bucketOf.data(), size_t(n) * 4);
        std::memcpy(m_cullList.data() + n, cb.bucketBase.data(), size_t(cb.buckets) * 4);
        const UINT bytes = static_cast<UINT>(m_cullList.size() * 4);
        if (!site.list || bytes > site.listCap)
        {
            const UINT cap = (std::max<UINT>(bytes + bytes / 2, 64 * 1024) + 3) & ~3u;
            if (!makeStructured(site.list, std::addressof(site.listSRV), nullptr, cap, 4, D3D11_USAGE_DEFAULT))
                { site.list.Reset(); site.drawVersion = ~0ull; site.b.buckets = 0; return false; }
            site.listCap = cap;
        }
        const D3D11_BOX box{ 0, 0, 0, bytes, 1, 1 };
        context->UpdateSubresource(site.list.Get(), 0, &box, m_cullList.data(), 0, 0);
        if (cullVerify())
            HE_LOG_INFO(RHI, "D3D11Renderer: GPU %s cull buckets %u objects in %u buckets, %zu static meshes on the CPU",
                        what, cb.bucketed, cb.buckets, cb.cpuPrefix.size());
        return cb.buckets > 0;
    }

    // A list of matrices a compute shader wrote, again as vertices (D3D11 lets no structured buffer be a vertex buffer).
    bool copyTwin(const Buf11& from, Buf11& to, UINT64 bytes)
    {
        if (!roomFor(to, from.cap, 0, D3D11_BIND_VERTEX_BUFFER)) return false;
        const D3D11_BOX box{ 0, 0, 0, static_cast<UINT>(bytes), 1, 1 };
        context->CopySubresourceRegion(to.buf.Get(), 0, 0, 0, 0, from.buf.Get(), 0, &box);
        return true;
    }

    // One dispatch for every view of a pass: `cullVp[v]` is the matrix the view is culled with (what the CPU culls by),
    // `clips[2v]` and `clips[2v + 1]` the two matrices a slot holds ({mvp, model}: the second is the identity for a depth pass).
    // The args and the lists are left ready for drawCull and the instanced vertex shaders' t3.
    bool encodeInstanceCull(CullSite11& site, int ringIx, const std::vector<glm::mat4>& cullVp, const std::vector<glm::mat4>& clips, const char* what)
    {
        const HE::CullBuckets& cb = site.b;
        CullRing11& rg = site.ring[ringIx];
        const uint32_t n = static_cast<uint32_t>(cb.bucketOf.size()), V = static_cast<uint32_t>(cullVp.size()), B = cb.buckets;
        if (!ensureInstanceCull() || !site.list || B == 0 || V == 0 || n == 0 || clips.size() != size_t(V) * 2
            || rg.culledFor == drawSceneSerial || !m_instSRV)
            return false;
        const std::vector<HE::GpuMeshEntry>& meshes = m_gpuScene.meshes();
        const UINT64 argBytes = UINT64(V) * B * k_cullRecord, outBytes = UINT64(V) * cb.bucketed * k_instStride;
        // The buffers grow with the largest pass seen.
        if (rg.args.cap < argBytes
            && !roomFor(rg.args, std::max<UINT64>(argBytes + argBytes / 2, 4096), 0, D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS))
            return false;
        if (rg.out.cap < outBytes
            && !roomFor(rg.out, std::max<UINT64>(outBytes + outBytes / 4, 4096), k_instStride, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
            return false;
        if (!ensureInstanceIds(V * cb.bucketed)) return false;
        // The planes and clips, and the args template (every count 0).
        std::vector<glm::vec4>& planes = m_cullPlanesCpu;
        planes.resize(size_t(V) * 6);
        for (uint32_t v = 0; v < V; ++v)
        {
            const Frustum fr = Frustum::fromViewProj(cullVp[v]);
            for (int p = 0; p < 6; ++p) planes[size_t(v) * 6 + p] = fr.planes[p];
        }
        if (!uploadWhole(m_cullPlanes, planes.data(), planes.size() * sizeof(glm::vec4), sizeof(glm::vec4))
            || !uploadWhole(m_cullClips, clips.data(), clips.size() * sizeof(glm::mat4), sizeof(glm::mat4)))
            return false;
        m_cullArgs.assign(size_t(V) * B * (k_cullRecord / 4), 0u);
        for (uint32_t v = 0; v < V; ++v)
            for (uint32_t b = 0; b < B; ++b)
            {
                const HE::GpuMeshEntry& me = meshes[cb.bucketMesh[b]];
                uint32_t* x = m_cullArgs.data() + (size_t(v) * B + b) * (k_cullRecord / 4);
                x[2] = me.indexCount; x[4] = me.firstIndex; x[5] = static_cast<uint32_t>(me.baseVertex);   // x[3] = the count, the cull's
                x[6] = v * cb.bucketed + cb.bucketBase[b];
            }
        copyIn(rg.args.buf.Get(), 0, m_cullArgs.data(), argBytes);
        const bool hiz = &site == &m_cameraGpu && m_hiz.serial == drawSceneSerial;
        const uint32_t dims[8] = { n, B, V, cb.bucketed, m_hiz.w, m_hiz.h, hiz ? m_hiz.levels : 0u, 0 };
        context->UpdateSubresource(m_cullDims.Get(), 0, nullptr, dims, 0, 0);
        {
            HE_PROFILE_SCOPE_N("D3D11::CullDispatch");
            ID3D11ShaderResourceView* srvs[5] = { m_instSRV.Get(), site.listSRV.Get(), m_cullPlanes.srv.Get(), m_cullClips.srv.Get(),
                                                  hiz ? m_hiz.pyrSRV.Get() : nullptr };
            ID3D11UnorderedAccessView* uavs[2] = { rg.args.uav.Get(), rg.out.uav.Get() };
            context->CSSetShader(m_cullCS.Get(), nullptr, 0);
            context->CSSetShaderResources(0, 5, srvs);
            context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
            context->CSSetConstantBuffers(0, 1, m_cullDims.GetAddressOf());
            context->Dispatch((n + 63) / 64, 1, 1);
            ID3D11UnorderedAccessView* noUav[2] = {};
            ID3D11ShaderResourceView*  noSrv[5] = {};
            context->CSSetUnorderedAccessViews(0, 2, noUav, nullptr);   // the draws read the lists and the args: nothing may still write them
            context->CSSetShaderResources(0, 5, noSrv);
            context->CSSetShader(nullptr, nullptr, 0);
        }
        if (site.twins && ringIx == 0 && !copyTwin(rg.out, rg.twin, outBytes)) return false;
        rg.views = V;
        rg.culledFor = drawSceneSerial;
        if (cullVerify() && !hiz)   // HE_GPU_CULL_VERIFY: the counts the kernel made, against what the CPU culls the same buckets with (which knows no pyramid)
        {
            std::vector<uint8_t> got;
            if (readBack(rg.args.buf.Get(), static_cast<UINT>(argBytes), got))
                for (uint32_t v = 0; v < V; ++v)
                {
                    uint32_t sum = 0;
                    for (uint32_t b = 0; b < B; ++b)
                        sum += *reinterpret_cast<const uint32_t*>(got.data() + (size_t(v) * B + b) * k_cullRecord + 12);
                    const uint32_t cpu = HE::countVisibleBucketed(m_culler, m_renderWorld, cullVp[v], cb, m_cullVis,
                                                                  site.clu.marked ? std::span<const uint32_t>(site.clu.T.slotBase) : std::span<const uint32_t>{});
                    const bool bad = sum != cpu;
                    if (bad || site.verifyFrame % 120 < 2)
                        HE_LOG_INFO(RHI, "D3D11Renderer: GPU cull frame %llu %s %u: GPU %u, CPU %u%s",
                                    static_cast<unsigned long long>(site.verifyFrame), what, v, sum, cpu, bad ? "  MISMATCH" : "");
                }
            ++site.verifyFrame;
        }
        return true;
    }

    void bindGeo(ID3D11DeviceContext* ctx, ID3D11Buffer* vb, ID3D11Buffer* ib)
    {
        const UINT stride = 8 * sizeof(float), zero = 0;
        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &zero);
        ctx->IASetIndexBuffer(ib, DXGI_FORMAT_R32_UINT, 0);
    }
    // The rows of a cluster bucket (of one section, or of all: a bucket's slots are one run); {0, 0} when it draws no clusters.
    static std::pair<uint32_t, uint32_t> clusterRowRun(const CullSite11& site, uint32_t bucket, int section)
    {
        const ClusterSite11& S = site.clu;
        if (!S.on || !S.T.drawsBucket(bucket) || section >= static_cast<int>(S.T.slotCount[bucket])) return { 0, 0 };
        const uint32_t k = S.T.slotBase[bucket] + static_cast<uint32_t>(std::max(section, 0));
        return { S.R.slotRow[k], section < 0 ? S.T.slotCount[bucket] * S.R.rowCount[k] : S.R.rowCount[k] };
    }
    // The bound vertex shader's draws of `count` buckets of a ring's view, from bucket `first` (one section of a single bucket when
    // section >= 0): the whole-mesh buckets' records over the geometry pool, then the cluster buckets' rows over the arena. `twin`:
    // the matrices as per-instance vertices at slot 1 (their second half), else at t3 by INSTANCEIX. A sectioned bucket is only
    // made where the cut draws it; without one (an upload failed) it is missing for that frame.
    // shortcut: one indirect draw per row (D3D11 has no multi-draw); a vendor extension (NVAPI, AGS) would merge them.
    // Returns the draws made.
    uint32_t drawBuckets(ID3D11DeviceContext* ctx, CullSite11& site, int ringIx, uint32_t view, uint32_t first, uint32_t count, int section, bool twin)
    {
        const CullRing11& rg = site.ring[ringIx];
        const ClusterSite11& S = site.clu;
        const uint32_t B = site.b.buckets;
        uint32_t draws = 0;
        if (!count || first + count > B) return 0;
        auto matrices = [&](const Buf11& slots, const Buf11& verts)
        {
            if (!twin) { ctx->VSSetShaderResources(3, 1, slots.srv.GetAddressOf()); bindInstanceIds(ctx); return; }
            const UINT stride = k_instStride, model = sizeof(glm::mat4);
            ctx->IASetVertexBuffers(1, 1, verts.buf.GetAddressOf(), &stride, &model);
        };
        bool whole = false, clusters = false;
        for (uint32_t b = first; b < first + count; ++b)
        {
            if (S.on && S.T.drawsBucket(b)) { clusters = true; continue; }
            if (section >= 0 || view >= rg.views || rg.culledFor != drawSceneSerial) continue;
            if (!whole) { bindGeo(ctx, m_geoV.Get(), m_geoI.Get()); matrices(rg.out, rg.twin); whole = true; }
            ctx->DrawIndexedInstancedIndirect(rg.args.buf.Get(), (view * B + b) * k_cullRecord + 8);
            ++draws;
        }
        if (clusters && view < S.views)
        {
            bindGeo(ctx, m_clu.vb.buf.Get(), S.pool.buf.Get());
            matrices(S.slots, S.twin);
            const auto [r0, n] = count == B ? std::pair<uint32_t, uint32_t>{ 0, S.R.rowTotal } : clusterRowRun(site, first, section);
            for (uint32_t r = r0; r < r0 + n; ++r)
                ctx->DrawIndexedInstancedIndirect(S.cmds.buf.Get(), (view * S.R.rowTotal + r) * k_cluCmd);
            draws += n;
        }
        ID3D11ShaderResourceView* none = nullptr;
        if (!twin) ctx->VSSetShaderResources(3, 1, &none);
        return draws;
    }
    // The same under `instVS`, `restoreVS` afterwards, as drawDepthInstanced leaves it.
    uint32_t drawCullBucket(ID3D11DeviceContext* ctx, CullSite11& site, uint32_t view, uint32_t bucket, int section,
                            ID3D11VertexShader* instVS, ID3D11VertexShader* restoreVS)
    {
        ctx->VSSetShader(instVS, nullptr, 0);
        const uint32_t n = drawBuckets(ctx, site, 0, view, bucket, 1, section, false);
        ctx->VSSetShader(restoreVS, nullptr, 0);
        return n;
    }

    // ── Cluster LOD (gpu-driven step 46): D3D12's runClusters on the immediate context ─────────────────────────────────────────
    // kClusterSelectHLSL (its D3D11 form) cuts the cluster buckets' instances per view and copies the cut's triangles into the
    // site's index pool; a row is the five words of a DrawIndexedInstancedIndirect whose start instance is the instance's slot.
    // Tables, arena, streaming and the marks in the bucket list are D3D12's, step by step. The camera's feedback comes back through
    // a ring of staging buffers mapped without waiting. A device that refuses a buffer (the pool may pass its size limit) draws
    // whole meshes.
    static constexpr UINT k_cluCmd = 20;
    struct ClusterArena11
    {
        HE::ClusterArena arena;
        Buf11            vb, cb, nb;
        uint64_t         gen = 1, vbGeo = 0;
    } m_clu;
    std::unordered_set<HE::UUID> m_cluChanged;   // meshes whose streamed pages changed: their shadows are drawn again
    bool   m_cluWanted = false, m_cluFailed = false, m_occlusionGpu = false;
    float  m_cluErrPx = 1.0f;
    int    m_cluSceneW = 0, m_cluSceneH = 0;
    std::vector<float> m_shadowViewTexels, m_cluShadowTexels;   // per shadow view, per GPU shadow view: a sun cascade's texels per unit, 0 = by pixels
    ComPtr<ID3D11ComputeShader> m_cluCS;
    ComPtr<ID3D11Buffer>        m_cluDims;

    bool ensureClusterSelect()
    {
        if (m_cluCS) return true;
        if (m_cluFailed || !device) return false;
        HE_PROFILE_SCOPE_N("D3D11::ClusterInit");
        ComPtr<ID3DBlob> cs, err;
        D3D11_BUFFER_DESC dd{};
        dd.ByteWidth = 80; dd.Usage = D3D11_USAGE_DEFAULT; dd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const std::string src = std::string("#define HE_D3D11 1\n") + kHizTestHLSL + kClusterSelectHLSL;
        if (SUCCEEDED(timedD3DCompile(src.c_str(), src.size(), "clusterselect", nullptr, nullptr, "main", "cs_5_0", 0, 0, &cs, &err))
            && SUCCEEDED(device->CreateBuffer(&dd, nullptr, &m_cluDims))
            && SUCCEEDED(device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &m_cluCS)))
            return true;
        m_cluFailed = true;
        m_cluCS.Reset();
        HE_LOG_WARN(RHI, "D3D11Renderer: the cluster selection failed, meshes keep their levels: %s",
                    err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        return false;
    }

    bool markClusterBuckets(CullSite11& site, bool mark)
    {
        ClusterSite11& S = site.clu;
        if (S.marked == mark) return true;
        m_cullList.assign(site.b.bucketOf.begin(), site.b.bucketOf.end());
        if (mark)
            for (uint32_t& b : m_cullList)
                if (b != HE::kNoBucket && S.T.drawsBucket(b)) b |= 0x80000000u;
        copyIn(site.list.Get(), 0, m_cullList.data(), UINT64(m_cullList.size()) * 4);
        S.marked = mark;
        return true;
    }

    bool syncClusterArena(ClusterArena11& C)
    {
        HE::ClusterArena& A = C.arena;
        if (!A.dirty && C.vb.buf && C.vbGeo != A.geoVersion)
        {
            if (A.geoLog.empty() || A.geoLog.front().version > C.vbGeo + 1) A.dirty = true;
            else
            {
                for (const HE::ClusterArena::GeoRange& g : A.geoLog)
                    if (g.version > C.vbGeo && !g.indices)
                        copyIn(C.vb.buf.Get(), UINT64(g.first) * 32, A.verts.data() + size_t(g.first) * 8, UINT64(g.count) * 32);
                C.vbGeo = A.geoVersion;
            }
        }
        if (!A.dirty && !A.recordsDirty) return true;
        if (A.dirty && !A.verts.empty() && !uploadWhole(C.vb, A.verts.data(), A.verts.size() * 4, 0, D3D11_BIND_VERTEX_BUFFER)) return false;
        if (!uploadWhole(C.cb, A.records.data(), A.records.size(), HE::ClusterArena::kRecordBytes)
            || !uploadWhole(C.nb, A.nodes.data(), A.nodes.size() * sizeof(HE::ClusterArena::Node), sizeof(HE::ClusterArena::Node)))
            return false;
        if (A.dirty)
        {
            C.vbGeo = A.geoVersion;
            ++C.gen;   // each pool takes the indices in again
            HE_LOG_INFO(RHI, "D3D11Renderer: cluster arena %zu vertices, %zu triangles, %zu clusters (%.1f MB)", A.verts.size() / 8,
                        A.indices.size() / 3, A.records.size() / HE::ClusterArena::kRecordBytes,
                        double(A.verts.size() * 4 + A.indices.size() * 4 + A.records.size()) / 1048576.0);
        }
        A.dirty = A.recordsDirty = false;
        return true;
    }

    // The selections that have come back by now: the pool and the lists grow to what they asked for, the stats, the page feedback.
    void readClusterStat(ClusterSite11& S, const char* what)
    {
        for (uint32_t k = 0; k < std::size(S.rb); ++k)
        {
            ClusterSite11::Readback& B = S.rb[(S.rbAt + k) % std::size(S.rb)];   // the oldest first
            D3D11_MAPPED_SUBRESOURCE m{};
            if (!B.views || FAILED(context->Map(B.buf.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) continue;
            const uint32_t* r = static_cast<const uint32_t*>(m.pData);
            static const bool stats = std::getenv("HE_CLUSTER_STATS") != nullptr;
            if (r[0] > S.poolCap) S.poolCap = r[0] + r[0] / 4;
            for (auto [asked, cap] : { std::pair{ r[3], &S.capN }, std::pair{ r[4], &S.capG }, std::pair{ std::max(r[5], r[6]), &S.capC } })
                if (asked > *cap) *cap = std::min(asked + asked / 4, 16u << 20);
            S.shortfalls += r[1] != 0;
            if (r[1])
                HE_LOG_INFO(RHI, "D3D11Renderer: cluster LOD ran out of room, %u sections drawn from their coarsest cut that frame (pool now %u indices, lists %u / %u / %u)",
                            r[1], S.poolCap, S.capN, S.capG, S.capC);
            if (stats)
                HE_LOG_INFO(RHI, "D3D11Renderer: cluster LOD (%s, %u views) %u instances, %u triangles selected, %u sections whole (pool %u indices; walked %u nodes, %u groups, %u clusters, drew %u)",
                            what, B.views, static_cast<uint32_t>(S.T.work.size()), r[2], r[1], S.poolCap, r[3], r[4], r[5], r[6]);
            if (B.words && B.gen == m_clu.arena.generation) S.fbBits.assign(r + 8, r + 8 + 2 * size_t(B.words));
            context->Unmap(B.buf.Get(), 0);
            B.views = 0;
        }
    }

    void streamClusters(ClusterSite11& S)
    {
        HE_PROFILE_SCOPE_N("D3D11::ClusterStream");
        HE::ClusterArena& A = m_clu.arena;
        const size_t words = S.fbBits.size() / 2;
        if (words) A.tick(S.fbBits.data(), S.fbBits.data() + words, words);
        else A.tick(nullptr, nullptr, 0);
        S.fbBits.clear();
        for (const HE::UUID& id : A.changedMeshes) m_cluChanged.insert(id);
        A.changedMeshes.clear();
    }

    static void sizeClusterLists(ClusterSite11& S, uint32_t views)
    {
        S.capN = static_cast<uint32_t>(std::clamp<uint64_t>(S.R.nodes * views, 256, 4u << 20));
        S.capG = static_cast<uint32_t>(std::clamp<uint64_t>(S.R.groups * views, 1024, 256u << 10));
        S.capC = static_cast<uint32_t>(std::clamp<uint64_t>(S.R.clusters * views, 4096, 512u << 10));
    }
    bool uploadClusterTables(ClusterSite11& S)
    {
        return !S.T.slots || (uploadWhole(S.works, S.R.works.data(), S.R.works.size() * 4, 32) && uploadWhole(S.info, S.R.info.data(), S.R.info.size() * 4, 16));
    }

    // Whether a camera draw of this material may be a cluster cut: opaque, without a vertex body (WPO) or displacement.
    static bool clusterMaterial(const ContentManager& cm, const HE::UUID& id)
    {
        const MaterialAsset* ma = id == HE::UUID{} ? nullptr : cm.getMaterial(id);
        return !ma || (ma->blendMode == 0 && ma->customShaderVertGlsl.empty() && ma->customShaderDispGlsl.empty());
    }
    const HE::ClusterArena::Mesh* clusterMeshOf(ContentManager& cm, const HE::UUID& mesh)
    {
        // A packed mesh's pages apart come from the mount (step 16d); the reader's jobs never reach back into the manager.
        if (!m_clu.arena.pageReader) m_clu.arena.pageReader = [&cm](const HE::UUID& e) { return cm.detachedMountedEntryReader(e); };
        return m_clu.arena.ensure(mesh, cm.getStaticMesh(mesh));
    }

    bool runClusters(ContentManager* cm, CullSite11& site, bool shadow)
    {
        ClusterSite11& S = site.clu;
        S.on = false;
        const uint32_t V = static_cast<uint32_t>(m_cullVp.size());
        auto off = [&] { markClusterBuckets(site, false); return false; };
        if (!m_cluWanted || m_cluFailed || m_cluSceneH <= 0 || !cm || site.b.buckets == 0 || V == 0 || m_cullViewClips.size() != size_t(V) * 2
            || !ensureClusterSelect())
            return off();
        HE_PROFILE_SCOPE_N("D3D11::ClusterSelect");
        readClusterStat(S, shadow ? "shadow" : "camera");
        if (S.tablesFor != site.serial)   // the tables follow the buckets
        {
            HE_PROFILE_SCOPE_N("D3D11::ClusterTables");
            S.tablesFor = site.serial; S.marked = false;
            S.T.build(site.b.bucketOf, site.b.buckets, [&](uint32_t b) -> const HE::ClusterArena::Mesh* {
                const RenderObject& rep = m_renderWorld.objects[site.b.bucketRep[b]];
                if (!shadow && rep.sections.empty() && !clusterMaterial(*cm, rep.materialAssetId)) return nullptr;
                return clusterMeshOf(*cm, rep.meshAssetId);
            }, HE::clusterListEntries());
            S.R = S.T.layoutRows(site.b.bucketOf);
            sizeClusterLists(S, shadow ? V : 1);
            if (!uploadClusterTables(S)) S.tablesFor = ~0ull;
        }
        if (S.tablesFor != site.serial || S.T.slots == 0) return off();
        if (!shadow && m_clu.arena.stream.on) streamClusters(S);
        if (!syncClusterArena(m_clu) || !markClusterBuckets(site, true)) return off();
        if (!shadow) m_camVp.assign(1, m_cullVp[0]);   // one cut for every camera pass
        if (!dispatchClusters(S, m_clu, m_instSRV.Get(), shadow ? m_cullVp : m_camVp, m_cullViewClips, shadow)) return off();
        if (site.twins && !copyTwin(S.slots, S.twin, UINT64(S.views) * S.T.work.size() * k_instStride)) { S.on = false; return off(); }
        return true;
    }

    // kClusterSelectHLSL's inputs, outputs and constants (`dims`: its Dims), one stage dispatched by `run`.
    void bindClusterSelect(const ClusterSite11& S, const ClusterArena11& C, ID3D11ShaderResourceView* inst, bool hiz)
    {
        ID3D11ShaderResourceView* srvs[8] = { inst, S.works.srv.Get(), C.cb.srv.Get(), C.nb.srv.Get(), S.viewsB.srv.Get(), S.info.srv.Get(),
                                              S.clipsB.srv.Get(), hiz ? m_hiz.pyrSRV.Get() : nullptr };
        ID3D11UnorderedAccessView* uavs[8] = { S.stat.uav.Get(), S.args.uav.Get(), S.lists.uav.Get(), S.rows.uav.Get(), S.cmds.uav.Get(),
                                               S.pool.uav.Get(), S.dbg.uav.Get(), S.slots.uav.Get() };
        ID3D11ShaderResourceView* none = nullptr;
        context->VSSetShaderResources(3, 1, &none);
        context->CSSetShader(m_cluCS.Get(), nullptr, 0);
        context->CSSetUnorderedAccessViews(0, 8, uavs, nullptr);
        context->CSSetShaderResources(0, 8, srvs);
        context->CSSetConstantBuffers(0, 1, m_cluDims.GetAddressOf());
    }
    void unbindClusterSelect()
    {
        ID3D11UnorderedAccessView* noUav[8] = {};
        ID3D11ShaderResourceView*  noSrv[8] = {};
        context->CSSetUnorderedAccessViews(0, 8, noUav, nullptr);
        context->CSSetShaderResources(0, 8, noSrv);
        context->CSSetShader(nullptr, nullptr, 0);
    }

    // The select of site `S` over arena `C` and the instance table `inst` for the views `vps`, each drawn with the matrix pairs of
    // `clips` (two per view and pass; the draws' views are numbered view by view, pass by pass).
    bool dispatchClusters(ClusterSite11& S, ClusterArena11& C, ID3D11ShaderResourceView* inst, const std::vector<glm::mat4>& vps,
                          const std::vector<glm::mat4>& clips, bool shadow)
    {
        HE::ClusterArena& A = C.arena;
        const uint32_t V = static_cast<uint32_t>(vps.size()), D = static_cast<uint32_t>(clips.size() / 2);
        const uint32_t dynBase = static_cast<uint32_t>(A.indices.size());
        S.poolCap = std::max<uint32_t>(S.poolCap, static_cast<uint32_t>(std::clamp<uint64_t>(S.R.fullIndices * V, 1u << 16, 4u << 20)));
        const bool regrown = !S.pool.buf || S.pool.cap < (UINT64(dynBase) + S.poolCap) * 4;
        const uint32_t rows = S.R.rowTotal, works = static_cast<uint32_t>(S.T.work.size());
        const uint32_t fbWords = (!shadow && A.stream.on && A.pageCount()) ? (A.pageCount() + 31) / 32 : 0;
        const UINT64 statBytes = UINT64(8 + 2 * fbWords) * 4;
        const uint32_t noGroups[12] = { 0, 1, 1, 0, 1, 1, 0, 1, 1, 0, 1, 1 };   // stages 1, 2, 3 and 5; the stage before raises x
        constexpr UINT uav = D3D11_BIND_UNORDERED_ACCESS, srv = D3D11_BIND_SHADER_RESOURCE, indirect = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        if (!roomFor(S.args, sizeof noGroups, 0, uav) || !roomFor(S.argsRead, sizeof noGroups, 0, 0, indirect)
            || !roomFor(S.lists, (UINT64(S.capN) + S.capG + 2ull * S.capC) * 8, 8, uav)
            || !roomFor(S.rows, (UINT64(V) * rows * 2 + UINT64(V) * works) * 4, 4, uav)
            || !roomFor(S.pool, (UINT64(dynBase) + S.poolCap) * 4, 0, uav | D3D11_BIND_INDEX_BUFFER)
            || !roomFor(S.cmds, UINT64(D) * rows * k_cluCmd, 0, uav, indirect)
            || !roomFor(S.slots, UINT64(D) * works * k_instStride, k_instStride, uav | srv)
            || !roomFor(S.stat, statBytes, 4, uav) || !roomFor(S.dbg, 256, 4, uav)
            || !ensureInstanceIds(D * works))
            return false;
        bool whole = regrown || S.poolGen != C.gen;   // the pool's head: the arena's indices
        if (!whole && S.poolGeo != A.geoVersion && (A.geoLog.empty() || A.geoLog.front().version > S.poolGeo + 1)) whole = true;
        if (whole) copyIn(S.pool.buf.Get(), 0, A.indices.data(), UINT64(dynBase) * 4);
        else if (S.poolGeo != A.geoVersion)
            for (const HE::ClusterArena::GeoRange& g : A.geoLog)
                if (g.version > S.poolGeo && g.indices)
                    copyIn(S.pool.buf.Get(), UINT64(g.first) * 4, A.indices.data() + g.first, UINT64(g.count) * 4);
        S.poolGen = C.gen; S.poolGeo = A.geoVersion;

        struct View { glm::vec4 planes[6]; glm::vec4 camPos; glm::vec4 lod; glm::mat4 raster; };
        static const float shadowEnv = [] { const char* e = std::getenv("HE_CLUSTER_SHADOW_PX"); return e && *e ? float(std::atof(e)) : 0.0f; }();
        const float threshold = shadow && shadowEnv > 0.0f ? shadowEnv : m_cluErrPx;
        std::vector<View> views(V);
        for (uint32_t v = 0; v < V; ++v)
        {
            const Frustum fr = Frustum::fromViewProj(vps[v]);
            for (int p = 0; p < 6; ++p) views[v].planes[p] = fr.planes[p];
            views[v].raster = clips[size_t(v) * (D / V) * 2];   // read with the pyramid only
            views[v].camPos = glm::vec4(m_renderWorld.camera.position, 1.0f);
            views[v].lod    = glm::vec4(m_renderWorld.camera.projection[1][1] * 0.5f * float(m_cluSceneH), threshold, 1e-3f, 0.0f);
            if (shadow && v < m_cluShadowTexels.size() && m_cluShadowTexels[v] > 0.0f)   // a sun cascade: its own texels (step 15 A2)
                views[v].lod = glm::vec4(m_cluShadowTexels[v], HE::clusterShadowTexels(), 1e-3f, 1.0f);
        }
        const std::vector<uint8_t> zero(static_cast<size_t>(statBytes), uint8_t(0));
        if (!uploadWhole(S.viewsB, views.data(), views.size() * sizeof(View), sizeof(View))
            || !uploadWhole(S.clipsB, clips.data(), clips.size() * sizeof(glm::mat4), sizeof(glm::mat4)))
            return false;
        copyIn(S.stat.buf.Get(), 0, zero.data(), statBytes);
        copyIn(S.args.buf.Get(), 0, noGroups, sizeof noGroups);

        const bool hiz = &S == &m_cameraGpu.clu && m_hiz.serial == drawSceneSerial;
        bindClusterSelect(S, C, inst, hiz);
        uint32_t dims[20] = { 0, works, V, rows, S.poolCap, dynBase, fbWords, 0, m_hiz.w, m_hiz.h, hiz ? m_hiz.levels : 0u, S.capN, S.capG, S.capC, 0, 0, D / V };
        for (uint32_t stage = 0; stage < 6; ++stage)
        {
            dims[0] = stage;
            context->UpdateSubresource(m_cluDims.Get(), 0, nullptr, dims, 0, 0);
            if (stage == 0 || stage == 4) { context->Dispatch((works * V + 63) / 64, 1, 1); continue; }
            const D3D11_BOX box{ 0, 0, 0, sizeof noGroups, 1, 1 };   // the dispatch comes from a copy: a stage writes the next one's while it runs
            context->CopySubresourceRegion(S.argsRead.buf.Get(), 0, 0, 0, 0, S.args.buf.Get(), 0, &box);
            context->DispatchIndirect(S.argsRead.buf.Get(), (stage == 5 ? 3 : stage - 1) * 12);
        }
        unbindClusterSelect();

        ClusterSite11::Readback& B = S.rb[S.rbAt];
        if (!B.views)   // still under way: this frame's numbers are not read
        {
            if (B.cap < statBytes)
            {
                D3D11_BUFFER_DESC d{};
                d.ByteWidth = static_cast<UINT>(statBytes + statBytes / 2 + 3) & ~3u; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                B.buf.Reset(); B.cap = 0;
                if (SUCCEEDED(device->CreateBuffer(&d, nullptr, &B.buf))) B.cap = d.ByteWidth;
            }
            if (B.buf)
            {
                const D3D11_BOX box{ 0, 0, 0, static_cast<UINT>(statBytes), 1, 1 };
                context->CopySubresourceRegion(B.buf.Get(), 0, 0, 0, 0, S.stat.buf.Get(), 0, &box);
                B.views = V; B.words = fbWords; B.gen = fbWords ? A.generation : 0;
                S.rbAt = (S.rbAt + 1) % std::size(S.rb);
            }
        }
        S.views = D; S.dynBase = dynBase;
        S.on = true; S.serial = drawSceneSerial;
        return true;
    }

    // Prefix object `obj`'s own rows of view 0, one per section, with the bound pipeline (the velocity pass).
    void drawObjectCut(ID3D11DeviceContext* ctx, const ClusterSite11& S, uint32_t obj)
    {
        const int32_t k = obj < S.R.workOf.size() ? S.R.workOf[obj] : -1;
        if (k < 0) return;
        const uint32_t* w = &S.R.works[size_t(k) * 8];   // [3] slotBase, [4] ordinal, [5] sections
        bindGeo(ctx, m_clu.vb.buf.Get(), S.pool.buf.Get());
        for (uint32_t s = 0; s < w[5]; ++s) ctx->DrawIndexedInstancedIndirect(S.cmds.buf.Get(), (S.R.slotRow[w[3] + s] + w[4]) * k_cluCmd);
    }

    // The skinned meshes' cut (D3D12's planSkinClusters): a DAG with indices into the mesh's own vertices, so a cut replaces the
    // index buffer of the classic skinned draw.
    struct SkinClu11
    {
        ClusterArena11 A;
        ClusterSite11  S;
        Buf11          inst;
        std::vector<const HE::ClusterArena::Mesh*> mesh;   // per skinned object this frame; null = drawn whole
        std::vector<uint32_t>  bucketOf;
        std::vector<glm::mat4> vp, clips;
    } m_skinClu;

    void planSkinClusters(ContentManager* cm, const glm::mat4& viewProjClean)
    {
        SkinClu11& Q = m_skinClu;
        ClusterSite11& S = Q.S;
        S.on = false;
        const std::vector<SkinnedRenderObject>& objs = m_renderWorld.skinnedObjects;
        const uint32_t n = static_cast<uint32_t>(objs.size());
        Q.mesh.assign(n, nullptr);
        if (!m_cluWanted || m_cluFailed || m_cluSceneH <= 0 || !cm || n == 0 || !ensureClusterSelect()) return;
        HE_PROFILE_SCOPE_N("D3D11::SkinClusters");
        readClusterStat(S, "skinned");
        uint64_t key = 1469598103934665603ull;   // FNV-1a over which objects draw which DAG: the tables follow it
        bool any = false;
        for (uint32_t i = 0; i < n; ++i)
        {
            const GpuSkeletalMesh* skm = resolveSkeletalMesh(objs[i].meshAssetId, cm);
            const HE::ClusterArena::Mesh* c = skm && skm->vb ? Q.A.arena.ensureSkinned(objs[i].meshAssetId, cm->getSkeletalMesh(objs[i].meshAssetId)) : nullptr;
            D3D11_BUFFER_DESC vd{};
            if (c) skm->vb->GetDesc(&vd);
            if (c && c->sourceVertices == vd.ByteWidth / 32) { Q.mesh[i] = c; any = true; }   // else a reimport not yet seen: drawn whole
            key = (key ^ uint64_t(reinterpret_cast<uintptr_t>(Q.mesh[i]))) * 1099511628211ull;
        }
        if (!any) return;
        if (S.tablesFor != key)
        {
            S.tablesFor = key;
            Q.bucketOf.resize(n);
            std::iota(Q.bucketOf.begin(), Q.bucketOf.end(), 0u);
            S.T.build(Q.bucketOf, n, [&](uint32_t b) { return Q.mesh[b]; }, HE::clusterListEntries());
            S.R = S.T.layoutRows(Q.bucketOf);
            sizeClusterLists(S, 1);
            if (!uploadClusterTables(S)) S.tablesFor = ~0ull;
        }
        if (S.tablesFor != key || S.T.slots == 0 || !syncClusterArena(Q.A)) return;
        std::vector<HE::GpuInstance> inst(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            const glm::mat4 rt = glm::transpose(objs[i].transform);
            for (int r = 0; r < 3; ++r) inst[i].world[r] = inst[i].prevWorld[r] = rt[r];
        }
        if (!uploadWhole(Q.inst, inst.data(), inst.size() * sizeof(HE::GpuInstance), sizeof(HE::GpuInstance))) return;
        Q.vp.assign(1, m_renderWorld.camera.projection * m_renderWorld.camera.view);
        Q.clips.assign({ viewProjClean, glm::mat4(1.0f) });
        dispatchClusters(S, Q.A, Q.inst.srv.Get(), Q.vp, Q.clips, /*shadow=*/false);
    }
    // The skinned object of draw call `sdc` (the calls follow skinnedObjects in order, one per section); -1: drawn whole.
    int32_t skinObjectOf(const SkinnedDrawCall& sdc, size_t& cursor) const
    {
        const std::vector<SkinnedRenderObject>& objs = m_renderWorld.skinnedObjects;
        while (cursor < objs.size() && !(objs[cursor].entityId == sdc.entityId && objs[cursor].meshAssetId == sdc.meshAssetId
                                         && objs[cursor].transform == sdc.transform))
            ++cursor;
        return cursor < objs.size() ? static_cast<int32_t>(cursor) : -1;
    }
    bool drawSkinCut(ID3D11DeviceContext* ctx, int32_t obj, int sectionIndex)
    {
        const SkinClu11& Q = m_skinClu;
        const ClusterSite11& S = Q.S;
        if (obj < 0 || !S.on || S.serial != drawSceneSerial || size_t(obj) >= Q.mesh.size() || !Q.mesh[obj] || !S.T.drawsBucket(obj)) return false;
        uint32_t first = S.T.slotBase[obj], count = S.T.slotCount[obj];
        if (sectionIndex >= 0)
        {
            if (static_cast<uint32_t>(sectionIndex) >= count) return false;
            first += static_cast<uint32_t>(sectionIndex); count = 1;
        }
        ctx->IASetIndexBuffer(S.pool.buf.Get(), DXGI_FORMAT_R32_UINT, 0);
        for (uint32_t k = first; k < first + count; ++k) ctx->DrawIndexedInstancedIndirect(S.cmds.buf.Get(), S.R.slotRow[k] * k_cluCmd);
        counters.draws += count;
        return true;
    }

    // ── The camera's depth pyramid (gpu-driven step 48; the OcclusionCulling setting): D3D12's encodeCameraHiZ, whose comment says how ──
    struct HiZ11
    {
        uint64_t serial = ~0ull;   // the DrawScene the pyramid was built in
        ComPtr<ID3D11DepthStencilView>   dsv;
        ComPtr<ID3D11ShaderResourceView> depthSRV, pyrSRV, mip[16];
        ComPtr<ID3D11UnorderedAccessView> mipUAV[16];
        ComPtr<ID3D11ComputeShader> cs;
        ComPtr<ID3D11Buffer> cb;
        uint32_t w = 0, h = 0, levels = 0;
        bool failed = false;
    } m_hiz;
    std::vector<glm::mat4> m_hizVp, m_hizClips;

    bool ensureHiZ(uint32_t w, uint32_t h)
    {
        HiZ11& Z = m_hiz;
        if (Z.failed) return false;
        auto fail = [&] { Z = HiZ11{}; Z.failed = true;
                          HE_LOG_WARN(RHI, "%s", "D3D11Renderer: the depth pyramid failed, occlusion stays off"); return false; };
        if (!Z.cs)
        {
            ComPtr<ID3DBlob> cs, err;
            D3D11_BUFFER_DESC dd{};
            dd.ByteWidth = 16; dd.Usage = D3D11_USAGE_DEFAULT; dd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(timedD3DCompile(kHizReduceHLSL, strlen(kHizReduceHLSL), "hizreduce", nullptr, nullptr, "main", "cs_5_0", 0, 0, &cs, &err))
                || FAILED(device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &Z.cs))
                || FAILED(device->CreateBuffer(&dd, nullptr, &Z.cb)))
                return fail();
        }
        if (Z.w == w && Z.h == h) return true;
        uint32_t levels = 1;
        while ((std::max(w, h) >> levels) > 0 && levels < 16) ++levels;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R32_TYPELESS; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        D3D11_TEXTURE2D_DESC pd = td;
        pd.MipLevels = levels; pd.Format = DXGI_FORMAT_R32_FLOAT; pd.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> depth, pyr;
        D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
        dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
        D3D11_SHADER_RESOURCE_VIEW_DESC all = sv;
        all.Texture2D.MipLevels = levels;
        Z.w = Z.h = 0; Z.serial = ~0ull;
        Z.dsv.Reset(); Z.depthSRV.Reset(); Z.pyrSRV.Reset();
        if (FAILED(device->CreateTexture2D(&td, nullptr, &depth)) || FAILED(device->CreateTexture2D(&pd, nullptr, &pyr))
            || FAILED(device->CreateDepthStencilView(depth.Get(), &dv, &Z.dsv)) || FAILED(device->CreateShaderResourceView(depth.Get(), &sv, &Z.depthSRV))
            || FAILED(device->CreateShaderResourceView(pyr.Get(), &all, &Z.pyrSRV)))
            return fail();
        for (uint32_t l = 0; l < levels; ++l)
        {
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = DXGI_FORMAT_R32_FLOAT; ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D; ud.Texture2D.MipSlice = l;
            sv.Texture2D.MostDetailedMip = l;
            Z.mip[l].Reset(); Z.mipUAV[l].Reset();
            if (FAILED(device->CreateShaderResourceView(pyr.Get(), &sv, &Z.mip[l])) || FAILED(device->CreateUnorderedAccessView(pyr.Get(), &ud, &Z.mipUAV[l])))
                return fail();
        }
        Z.w = w; Z.h = h; Z.levels = levels;
        return true;
    }

    void encodeCameraHiZ(const ContentManager& cm, const glm::mat4& raster)
    {
        CullSite11& site = m_cameraGpu;
        ClusterSite11& S = site.clu;
        if (!m_occlusionGpu || !depthVSInstanced || m_cluSceneH <= 0 || m_cluSceneW <= 0) return;
        const bool clusters = m_cluWanted && !m_cluFailed;
        if (clusters && (S.tablesFor != site.serial || (S.T.slots && (!S.marked || S.serial + 1 != drawSceneSerial)))) return;
        if (!clusters && S.marked) return;
        if (!ensureHiZ(static_cast<uint32_t>(m_cluSceneW), static_cast<uint32_t>(m_cluSceneH))) return;
        GpuPassScope _passTimer(this, "HiZ");
        HiZ11& Z = m_hiz;
        m_hizVp.assign(1, m_cullVp[0]);
        m_hizClips.assign({ raster, glm::mat4(1.0f) });
        const bool cut = clusters && S.T.slots;
        if (cut)   // the last cut's draws read their matrices by slot: this frame's in the same slots
        {
            if (!uploadWhole(S.clipsB, m_hizClips.data(), m_hizClips.size() * sizeof(glm::mat4), sizeof(glm::mat4))) return;
            const uint32_t works = static_cast<uint32_t>(S.T.work.size());
            bindClusterSelect(S, m_clu, m_instSRV.Get(), false);
            uint32_t dims[20] = { 6, works, 1, S.R.rowTotal };
            dims[16] = 1;
            context->UpdateSubresource(m_cluDims.Get(), 0, nullptr, dims, 0, 0);
            context->Dispatch((works + 63) / 64, 1, 1);
            unbindClusterSelect();
        }
        if (!encodeInstanceCull(site, 1, m_hizVp, m_hizClips, "occluders")) return;
        ComPtr<ID3D11RenderTargetView> savedRTV;
        ComPtr<ID3D11DepthStencilView> savedDSV;
        D3D11_VIEWPORT savedVp{};
        UINT nVp = 1;
        context->OMGetRenderTargets(1, savedRTV.GetAddressOf(), savedDSV.GetAddressOf());
        context->RSGetViewports(&nVp, &savedVp);
        const D3D11_VIEWPORT vp{ 0, 0, float(Z.w), float(Z.h), 0.0f, 1.0f };
        context->OMSetRenderTargets(0, nullptr, Z.dsv.Get());
        context->ClearDepthStencilView(Z.dsv.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);
        context->RSSetViewports(1, &vp);
        context->IASetInputLayout(inputLayout.Get());   // (the scene's setup after this binds all it needs)
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(depthVSInstanced.Get(), nullptr, 0);
        context->PSSetShader(nullptr, nullptr, 0);
        context->OMSetDepthStencilState(depthState.Get(), 0);
        context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        context->RSSetState(rasterState.Get());
        S.on = cut;   // the cut before this one (runClusters comes next and decides anew)
        for (uint32_t b = 0; b < site.b.buckets; ++b)
        {
            const RenderObject& rep = m_renderWorld.objects[site.b.bucketRep[b]];
            const bool clu = cut && S.T.drawsBucket(b);
            if (!clu && (!rep.sections.empty() || !clusterMaterial(cm, rep.materialAssetId))) continue;   // cut-outs and moved vertices hide nothing
            drawBuckets(context.Get(), site, 1, 0, b, 1, -1, false);
        }
        ID3D11RenderTargetView* rtv = savedRTV.Get();
        context->OMSetRenderTargets(1, &rtv, savedDSV.Get());
        if (nVp) context->RSSetViewports(1, &savedVp);
        context->CSSetShader(Z.cs.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, Z.cb.GetAddressOf());
        ID3D11UnorderedAccessView* noUav = nullptr;
        ID3D11ShaderResourceView*  noSrv = nullptr;
        for (uint32_t l = 0; l < Z.levels; ++l)
        {
            const uint32_t up = l ? l - 1 : 0;
            const uint32_t d[4] = { std::max(Z.w >> up, 1u), std::max(Z.h >> up, 1u), std::max(Z.w >> l, 1u), std::max(Z.h >> l, 1u) };
            context->UpdateSubresource(Z.cb.Get(), 0, nullptr, d, 0, 0);
            context->CSSetShaderResources(0, 1, (l ? Z.mip[l - 1] : Z.depthSRV).GetAddressOf());
            context->CSSetUnorderedAccessViews(0, 1, Z.mipUAV[l].GetAddressOf(), nullptr);
            context->Dispatch((d[2] + 7) / 8, (d[3] + 7) / 8, 1);
            context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
            context->CSSetShaderResources(0, 1, &noSrv);
        }
        context->CSSetShader(nullptr, nullptr, 0);
        Z.serial = drawSceneSerial;
    }

    // HE_GPU_CULL_VERIFY of the table the kernel reads: the Instances table copied back after the frame's upload and compared with
    // the CPU mirror. Once per frame (the camera and the shadow route both ask).
    void verifyInstancesTable()
    {
        if (m_instVerifySerial == drawSceneSerial) return;
        const size_t bytes = m_gpuScene.bytes(HE::GpuSceneMirror::Instances);
        if (!bytes || !m_instBuf) return;
        m_instVerifySerial = drawSceneSerial;
        std::vector<uint8_t> got;
        if (!readBack(m_instBuf.Get(), static_cast<UINT>(bytes), got)) return;
        const bool same = std::memcmp(got.data(), m_gpuScene.data(HE::GpuSceneMirror::Instances), bytes) == 0;
        if (!same || m_instVerifyCount % 120 < 2)
            HE_LOG_INFO(RHI, "D3D11Renderer: GPU Instances table frame %llu: %zu bytes %s", static_cast<unsigned long long>(m_instVerifyCount),
                        bytes, same ? "equal to the CPU mirror" : "DIFFER from the CPU mirror (MISMATCH)");
        ++m_instVerifyCount;
    }

    // Can the G-buffer pass draw a bucket of this material? Built-in, or a graph with a G-buffer tail and its instanced twin; on
    // the forward path (`deferred` false) built-in only.
    bool bucketMaterialReady(ContentManager& cm, const HE::UUID& id, bool deferred)
    {
        uint64_t hash = 0; std::string frag, vert;
        if (!m_matReady || !m_matShaderLib.resolveShaders(cm, id, hash, frag, vert)) return true;
        if (!deferred || !RenderSorter::graphInstancingEnabled()) return false;
        if (!m_matShaderLib.resolveGBufferShaders(cm, id, hash, frag, vert)) return false;
        if (const MaterialAsset* ma = cm.getMaterial(id))
            if (ma->blendMode == static_cast<uint8_t>(HE::MatBlendMode::Translucent) || ma->opacity < RenderSorter::kOpaqueOpacityThreshold)
                return false;
        foldDisplacement(cm, id, hash);
        auto ok = [](const MatShaders* s) { return s && s->vs && s->ps && s->il; };
        return ok(GetOrBuildMaterialShaders(hash, frag, vert, nullptr, false, /*gbuffer=*/true))
            && ok(GetOrBuildMaterialShaders(hash, frag, vert, nullptr, false, /*gbuffer=*/true, /*instanced=*/true));
    }

    // The shadow pass's views the GPU cull takes: every view with casters, except a local layer whose light sits on a bucketed
    // mesh (the kernel knows no skip entity). Those views cull only what no bucket takes on the CPU (first / extra);
    // m_shadowGpuViewOf[v] numbers the GPU views. The cull is encoded here, before the first layer's draws. Returns the GPU view count.
    int planShadowGpu(ContentManager* cm, size_t nCsmViews, size_t nViews, bool wanted)
    {
        m_shadowGpuViewOf.assign(nViews, -1);
        for (size_t v = 0; v < nViews; ++v) { shadowViews[v].first = 0; shadowViews[v].extra = nullptr; }
        if (!gpuCullReady(wanted) || nViews == 0 || !depthVSInstanced || !ensureInstanceCull()) return 0;
        HE_PROFILE_SCOPE_N("D3D11::ShadowGpuCull");
        if (cullVerify()) verifyInstancesTable();
        CullSite11& site = m_shadowGpu;
        if (!updateCullBuckets(site, [this](HE::CullBuckets& o)
            { HE::buildShadowBuckets(m_renderWorld, m_gpuScene.instances(), m_gpuScene.meshes(), o); }, "shadow"))
            return 0;
        // A local layer's own entity casts nothing into it: when that entity is in a bucket the view stays on the CPU.
        std::vector<uint32_t>& skips = m_shadowSkips;
        skips.clear();
        for (size_t v = nCsmViews; v < nViews; ++v)
            if (shadowViews[v].skip != kNoOwnerEntity) skips.push_back(shadowViews[v].skip);
        std::sort(skips.begin(), skips.end());
        skips.erase(std::unique(skips.begin(), skips.end()), skips.end());
        if (m_shadowBlockedFor != site.serial || skips != m_shadowSkipsScanned)   // the scan runs when the buckets or the lights changed
        {
            m_shadowBlockedFor = site.serial; m_shadowSkipsScanned = skips;
            m_shadowBlocked.clear();
            if (!skips.empty())
                for (uint32_t i = 0; i < site.b.bucketOf.size(); ++i)
                    if (site.b.bucketOf[i] != HE::kNoBucket && std::binary_search(skips.begin(), skips.end(), m_renderWorld.objects[i].entityId))
                        m_shadowBlocked.push_back(m_renderWorld.objects[i].entityId);
        }
        m_cullVp.clear(); m_cullViewClips.clear(); m_cluShadowTexels.clear();
        int gpuViews = 0;
        for (size_t v = 0; v < nViews; ++v)
        {
            const ShadowViewCpu& sv = shadowViews[v];
            if (!sv.casters) continue;   // a moving-caster pass draws no meshes
            if (sv.skip != kNoOwnerEntity && std::find(m_shadowBlocked.begin(), m_shadowBlocked.end(), sv.skip) != m_shadowBlocked.end()) continue;
            m_shadowGpuViewOf[v] = gpuViews++;
            m_cullVp.push_back(sv.viewProj);
            m_cullViewClips.push_back(HE::kD3DClipFix * sv.viewProj);
            m_cullViewClips.push_back(glm::mat4(1.0f));   // a depth pass reads the first half only: the second is the model itself
            m_cluShadowTexels.push_back(v < m_shadowViewTexels.size() ? m_shadowViewTexels[v] : 0.0f);
        }
        if (gpuViews == 0) return 0;
        runClusters(cm, site, true);   // the cluster buckets' casters, before the cull that then leaves them out
        if (!encodeInstanceCull(site, 0, m_cullVp, m_cullViewClips, "shadow view"))
        {
            std::fill(m_shadowGpuViewOf.begin(), m_shadowGpuViewOf.end(), -1);   // not this frame after all
            return 0;
        }
        for (size_t v = 0; v < nViews; ++v)
            if (m_shadowGpuViewOf[v] >= 0) { shadowViews[v].first = m_renderWorld.meshObjectCount; shadowViews[v].extra = &site.b.cpuPrefix; }
        static uint64_t loggedSplit = ~0ull;   // whenever the split changes (meshes arriving move casters off the CPU list)
        if (loggedSplit != ((uint64_t(site.b.buckets) << 32) | site.b.cpuPrefix.size()))
        {
            loggedSplit = (uint64_t(site.b.buckets) << 32) | site.b.cpuPrefix.size();
            HE_LOG_INFO(RHI, "D3D11Renderer: %d shadow views cull %u static meshes on the GPU (%u buckets, %zu on the CPU)",
                        gpuViews, m_renderWorld.meshObjectCount, site.b.buckets, site.b.cpuPrefix.size());
        }
        return gpuViews;
    }

    // The camera passes' route, decided once per frame before the CPU culls the camera (D3D12's planCameraGpu, whose comment says
    // more): the static meshes in buckets (one per what GeometryPass batches by; opaque, contributing to AO) are culled by one
    // dispatch for the scene / G-buffer pass (view 0: the raster matrix) and the pre-passes with matrices of their own: the SSAO
    // positions, and on a TAA frame the GI pre-pass, which measures without the jitter. On the deferred path a graph material with
    // a G-buffer tail draws through its instanced twin, and a mesh of several materials section by section where its cluster cut
    // splits it. Every pass adds m_camDraws (drawDC and the pre-passes answer gpuArgs) to its opaque list; the CPU culls only what
    // no bucket takes. What moved of itself draws its velocity from GpuSceneMirror::movedObjects, the rest gets the static one from
    // the depth. Returns true when the GPU took the buckets (the caller culls past the prefix).
    bool planCameraGpu(ContentManager* cm, bool wanted, bool deferred, const glm::mat4& viewProjClean, const glm::mat4& viewProj)
    {
        m_camGpuOn = false;
        if (!gpuCullReady(wanted) || !cm || (taaFrame && (!staticVelocityOn() || !taaStaticVelPS || !taaStaticVelCB))) return false;
        const bool ao = ssaoEnabled && ssaoReady, gi = giEnabled || giReflEnabled, ssr = ssrEnabled && EnsureReflPrepassPipeline();
        if (gi) createGiPipelines();
        if (!vsInstanced || !instanceSRV || !m_instIds || !ensureInstanceCull() || (ao && !ssaoPosVSInstanced) || (gi && giGBufVS && !giGBufVSInstanced)
            || (ssr && !reflPrepassVSInstanced))
            return false;
        HE_PROFILE_SCOPE_N("D3D11::CameraGpuCull");
        if (cullVerify()) verifyInstancesTable();
        CullSite11& site = m_cameraGpu;
        const std::vector<HE::GpuInstance>& ginst = m_gpuScene.instances();
        m_camMatOk.clear();   // a material's answer holds for this DrawScene
        auto matDrawable = [&](const HE::UUID& id)
        {
            auto [it, fresh] = m_camMatOk.try_emplace(id, true);
            if (fresh) it->second = bucketMaterialReady(*cm, id, deferred);
            return it->second;
        };
        auto objDrawable = [&](const RenderObject& obj)
        {
            if (obj.isCluster() || obj.landscapeIndex >= 0 || obj.weightmapTextureId != HE::UUID{} || !obj.contributesAO) return false;
            DrawCall dc; dc.opacity = obj.opacity; dc.instanceTint = obj.instanceTint;
            if (RenderSorter::isTransparent(dc) || !matDrawable(obj.materialAssetId)) return false;
            if (obj.sections.empty()) return true;
            for (const RenderSection& s : obj.sections)
            {
                dc.opacity = s.opacity;
                if (s.indexCount && (RenderSorter::isTransparent(dc) || !matDrawable(s.materialAssetId) || !clusterMaterial(*cm, s.materialAssetId)))
                    return false;
            }
            return m_cluWanted && !m_cluFailed && ensureClusterSelect() && clusterMeshOf(*cm, obj.meshAssetId) != nullptr;
        };
        // A material that loaded since with a graph shader, or a new opacity, takes its bucket's object back to the CPU.
        for (uint32_t b = 0; b < site.b.buckets; ++b)
            if (site.b.bucketRep[b] >= m_renderWorld.objects.size() || !objDrawable(m_renderWorld.objects[site.b.bucketRep[b]]))
                { site.drawVersion = ~0ull; break; }
        if (!updateCullBuckets(site, [&](HE::CullBuckets& o)
            { HE::buildCameraBuckets(m_renderWorld, ginst, m_gpuScene.meshes(), objDrawable, o); }, "camera"))
            return false;
        if (m_camDrawsSerial != site.serial)   // the draws of each bucket: GeometryPass on its representative, as the CPU path makes them
        {
            m_camDrawsSerial = site.serial;
            m_camDraws.clear();
            GeometryPass gp;
            for (uint32_t b = 0; b < site.b.buckets; ++b)
            {
                CommandBuffer one;
                gp.execute(m_renderWorld, { site.b.bucketRep[b] }, one);
                for (DrawCall d : one.drawCalls())
                {
                    d.gpuArgs = static_cast<int32_t>(b);
                    m_camDraws.push_back(std::move(d));
                }
            }
            std::stable_sort(m_camDraws.begin(), m_camDraws.end(), [](const DrawCall& x, const DrawCall& y)   // fewer material switches
                { return std::memcmp(&x.materialAssetId, &y.materialAssetId, sizeof(HE::UUID)) < 0; });
        }
        site.twins = deferred || ssr;
        m_cullViewClips.clear();   // the passes' matrices, view 0 the scene's: what drawCullBucket's `view` names
        m_cullViewClips.push_back(viewProj); m_cullViewClips.push_back(glm::mat4(1.0f));
        m_camAoView = m_camCleanView = 0;
        auto pass = [&](const glm::mat4& second) { m_cullViewClips.push_back(viewProjClean); m_cullViewClips.push_back(second);
                                                   return static_cast<uint32_t>(m_cullViewClips.size() / 2 - 1); };
        if (ao) m_camAoView = pass(m_renderWorld.camera.view);
        if (taaFrame && gi) m_camCleanView = pass(glm::mat4(1.0f));
        m_cullVp.assign(m_cullViewClips.size() / 2, m_renderWorld.camera.projection * m_renderWorld.camera.view);   // what the CPU culls the camera by
        encodeCameraHiZ(*cm, viewProj);
        runClusters(cm, site, false);   // the cluster buckets' cut, before the cull that then leaves them out
        if (!encodeInstanceCull(site, 0, m_cullVp, m_cullViewClips, "camera view")) return false;
        m_camGpuOn = true;
        static uint64_t loggedSplit = ~0ull;
        if (loggedSplit != ((uint64_t(site.b.buckets) << 32) | site.b.cpuPrefix.size()))
        {
            loggedSplit = (uint64_t(site.b.buckets) << 32) | site.b.cpuPrefix.size();
            HE_LOG_INFO(RHI, "D3D11Renderer: the camera culls %u of %u static meshes on the GPU (%u buckets, %zu on the CPU)",
                        site.b.bucketed, m_renderWorld.meshObjectCount, site.b.buckets, site.b.cpuPrefix.size());
        }
        return true;
    }

    const GpuMesh* resolveMesh(const HE::UUID& assetId, ContentManager* cm)
    {
        if (assetId == HE::UUID{} || !cm) return nullptr;
        if (auto it = meshCache.find(assetId); it != meshCache.end()) return &it->second;

        const StaticMeshAsset* asset = cm->getStaticMesh(assetId);
        if (!asset || asset->indices.empty() || (asset->vertices.empty() && !asset->cooked)) return nullptr;

        // Cooked (packaged) assets ship the interleaved pos+norm+uv buffer + baked
        // AABB, built once at pack time. Loose/editor assets interleave on first draw.
        GpuMesh mesh;
        std::vector<float> built;
        const std::vector<float>* vtx = &asset->interleaved;
        if (asset->cooked)
        {
            mesh.localBounds.min = { asset->boundsMin[0], asset->boundsMin[1], asset->boundsMin[2] };
            mesh.localBounds.max = { asset->boundsMax[0], asset->boundsMax[1], asset->boundsMax[2] };
        }
        else
        {
            const size_t vertexCount = asset->vertices.size() / 3;
            built.reserve(vertexCount * 8);
            for (size_t i = 0; i < vertexCount; ++i)
            {
                built.insert(built.end(),
                    { asset->vertices[i*3+0], asset->vertices[i*3+1], asset->vertices[i*3+2] });
                if (i * 3 + 2 < asset->normals.size())
                    built.insert(built.end(),
                        { asset->normals[i*3+0], asset->normals[i*3+1], asset->normals[i*3+2] });
                else
                    built.insert(built.end(), { 0.0f, 0.0f, 0.0f });
                if (i * 2 + 1 < asset->uvs.size())
                    built.insert(built.end(), { asset->uvs[i*2+0], asset->uvs[i*2+1] });
                else
                    built.insert(built.end(), { 0.0f, 0.0f });
            }
            vtx = &built;
            mesh.localBounds = HE::AABB::fromPositions(asset->vertices.data(), vertexCount);
        }
        const std::vector<float>& interleaved = *vtx;
        if (!uploadPooledMesh(mesh, interleaved, asset->indices))   // no pool (a failed create): buffers of its own, the CPU draws it
            uploadBuffers(mesh, interleaved, asset->indices);

        // Baked UUID (packed builds) with editor-path fallback (loose content).
        if (const MaterialAsset* mat = cm->resolveMaterialRef(asset->materialId, asset->materialPath))
        {
            const HE::UUID    texId0   = mat->textureIds.empty()   ? HE::UUID{}    : mat->textureIds[0];
            const std::string texPath0 = mat->texturePaths.empty() ? std::string{} : mat->texturePaths[0];
            // RGBA8 + cooked BC7/BC3 with the pre-baked mip chain.
            mesh.texture = createAlbedoSRVReleasing(cm, cm->resolveTextureRef(texId0, texPath0));
        }
        return &meshCache.emplace(assetId, mesh).first->second;
    }

#if defined(HE_HAVE_SHADERC)
    // The GL sky cross-compiled to HLSL, once per process: the prefetch at the
    // top of Initialize and createSkyPipeline need the same text.
    static const he::shaderc::Result& skyCrossHlsl()
    {
        static const he::shaderc::Result r = [] {
            using he::shaderc::Stage;
            using namespace HE::glsl;
            return he::shaderc::compileHlslPinned(
                BuildSkyFragmentGLSL450(), Stage::Fragment, {
                    { Stage::Fragment, 0, kSkySlotEnv.binding,   kSkySlotEnv.hlslReg   },
                    { Stage::Fragment, 0, kSkySlotMoon.binding,  kSkySlotMoon.hlslReg  },
                    { Stage::Fragment, 0, kSkySlotNoise.binding, kSkySlotNoise.hlslReg },
                });
        }();
        return r;
    }

    // The clouds-over-geometry variant of that sky (same text, HE_SKY_GEO_PASS): one more
    // register, the opaque depth on t2. The depth is reversed-Z (HE_REVERSED_Z); the draw passes the sky's standard
    // 0..1 matrix (kD3DClipFix * the sky view-proj, like Vulkan), so the shader reads z = 1 - d.
    static const he::shaderc::Result& skyCrossHlslGeo()
    {
        static const he::shaderc::Result r = [] {
            using he::shaderc::Stage;
            using namespace HE::glsl;
            return he::shaderc::compileHlslPinned(
                HE::withReversedZDefine(BuildSkyFragmentGLSL450(/*cloudGeoPass=*/true)), Stage::Fragment, {
                    { Stage::Fragment, 0, kSkySlotEnv.binding,        kSkySlotEnv.hlslReg        },
                    { Stage::Fragment, 0, kSkySlotMoon.binding,       kSkySlotMoon.hlslReg       },
                    { Stage::Fragment, 0, kSkySlotNoise.binding,      kSkySlotNoise.hlslReg      },
                    { Stage::Fragment, 0, kSkySlotSceneDepth.binding, kSkySlotSceneDepth.hlslReg },
                });
        }();
        return r;
    }
#endif

    // ─── Startup shader prefetch (Thema 200, D3DShaderPrefetch.h) ───────────
    // The compiles Initialize makes eagerly, queued on the job pool before the
    // first of them is needed, so they run side by side instead of one after
    // the other (7.9 s on a cold cache, the sky alone 5 s). The arguments are
    // those of the call sites below — source, entry, profile, flags; a request
    // that drifts from its call site is never handed out (no wrong shader), it
    // only shows up as unused in the "[startup] D3D11 shader prefetch" line.
    static UINT startupCompileFlags()
    {
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        return flags;
    }

    // The sky first and before the device exists: it is the longest compile,
    // and its source (shaderc) needs nothing from D3D.
    static void prefetchSkyShaders()
    {
#if defined(HE_HAVE_SHADERC)
        const he::shaderc::Result& hlsl = skyCrossHlsl();
        if (!hlsl.ok) return;
        const UINT flags = startupCompileFlags() | D3DCOMPILE_PREFER_FLOW_CONTROL;
        HE::d3dprefetch::submit(hlsl.source, "main", "main", "ps_5_0", flags);
        HE::d3dprefetch::submit(HE::glsl::kSkyVSCrossHLSL, "VSSkyCross", "VSSkyCross", "vs_5_0", flags);
        // The clouds-over-geometry variant, same flags as its compile in createSkyPipeline.
        const he::shaderc::Result& geo = skyCrossHlslGeo();
        if (geo.ok)
            HE::d3dprefetch::submit(geo.source, "main", "main", "ps_5_0", flags);
#endif
    }

    // Everything else createPipeline builds (PostFX + TAA, deferred, scene,
    // GI, skinned, debug lines, UI, SSAO), roughly the slowest first.
    void prefetchPipelineShaders()
    {
        using HE::d3dprefetch::submit;
        const UINT flags = startupCompileFlags();
        // createPostFX / createTaaPipeline: sourceName = entry.
        std::string causticsSrc = HE::withUnderwaterSurface(kUnderwaterCausticsHLSL, HE::SurfaceLang::HLSL);
        causticsSrc.replace(causticsSrc.find("@TRAINS@"), 8, HE::causticsWaveTrainsList());
        for (const char* src : { kTonemapHLSL, kFxaaHLSL, kSmaaHLSL, kAABlitHLSL,
                                 kBloomBrightHLSL, kBloomBlurHLSL })
            submit(src, "main", "main", "ps_5_0", flags);
        submit(HE::withUnderwaterSurface(kUnderwaterFogHLSL, HE::SurfaceLang::HLSL), "main", "main", "ps_5_0", flags);
        submit(causticsSrc, "main", "main", "ps_5_0", flags);
        submit(kFSTriangleVS, "main", "main", "vs_5_0", flags);
        submit(kTaaVelocityHLSL, "VSVelocity", "VSVelocity", "vs_5_0", flags);
        submit(kTaaVelocityHLSL, "PSVelocity", "PSVelocity", "ps_5_0", flags);
        submit(kTaaResolveHLSL,  "main", "main", "ps_5_0", flags);
        submit(kTaaSharpenHLSL,  "main", "main", "ps_5_0", flags);
        // createDeferredPipelines; the clustered resolve on speculation (it is
        // built where the raw cluster lists exist, which createPipeline decides).
        const std::string sceneSource = std::string(kSkyFuncHLSL) + kSceneHLSL;
#if defined(HE_HAVE_SHADERC)
        {
            using Backend = HE::MaterialShaderLibrary::Backend;
            const HE::MaterialShaderLibrary::Compiled& vc = m_matShaderLib.fullscreenVertex(Backend::HLSL);
            const HE::MaterialShaderLibrary::Compiled& rc = m_matShaderLib.deferredResolve(Backend::HLSL);
            const HE::MaterialShaderLibrary::Compiled& cc = m_matShaderLib.deferredResolveClustered(Backend::HLSL);
            if (cc.ok) submit(cc.source, "resolveClusteredPS", "main", "ps_5_0", flags);
            if (rc.ok) submit(rc.source, "resolvePS", "main", "ps_5_0", flags);
            if (vc.ok) submit(vc.source, "resolveVS", "main", "vs_5_0", flags);
            submit(sceneSource, "GBufPS", "GBufPS", "ps_5_0", flags);
        }
#endif
        // createPipeline
        submit(sceneSource, "scene", "PSMain", "ps_5_0", flags);
        for (const char* e : { "VSMain", "VSDepth", "VSDepthInstanced", "VSMainInstanced" })
            submit(sceneSource, "scene", e, "vs_5_0", flags);
        // createGiPipelines: its own flags (no SKIP_OPTIMIZATION in Debug).
        {
            UINT giFlags = 0;
#if defined(_DEBUG)
            giFlags |= D3DCOMPILE_DEBUG;
#endif
            submit(std::string(kGiTraversalHLSL) + kGiShadowCSHLSL, "gi", "GiShadowCS", "cs_5_0", giFlags);
            submit(std::string(kGiTraversalHLSL) + kGiProbeCSHLSL,  "gi", "GiProbeCS",  "cs_5_0", giFlags);
            submit(kGiGBufHLSL, "gi", "GiGBufVS", "vs_5_0", giFlags);
            submit(kGiGBufHLSL, "gi", "GiGBufPS", "ps_5_0", giFlags);
            submit(kGiGBufHLSL11, "gi", "GiGBufVSInstanced", "vs_5_0", giFlags);
            submit(kGiTemporalHLSL, "gi", "main", "ps_5_0", giFlags);
            submit(kGiAtrousHLSL,   "gi", "main", "ps_5_0", giFlags);
            // createGiReflPipelines (Thema 191 step 2): compiled lazily on the
            // first reflection frame, but the FXC compile itself is warmed
            // here like every other GI kernel — same source/entry/profile/
            // flags as the real compile() calls, so the cache key matches.
            submit(std::string(kGiTraversalHLSL) + kGiReflCSHLSL, "gi_refl", "GiReflCS", "cs_5_0", giFlags);
            submit(kGiReflBlurHLSL, "gi_refl", "main", "ps_5_0", giFlags);
            submit(kGiReflMixHLSL,  "gi_refl", "main", "ps_5_0", giFlags);
        }
        // createSkinnedPipeline, createDebugLinePipeline, createUIPipeline
        submit(kSkinnedHLSL, "skinned", "VSMainSkinned", "vs_5_0", flags);
        submit(kDebugLineHLSL, "dbgline", "VSLine", "vs_5_0", flags);
        submit(kDebugLineHLSL, "dbgline", "PSLine", "ps_5_0", flags);
        submit(kUIHLSL, nullptr, "UIVSMain", "vs_5_0", flags | D3DCOMPILE_ENABLE_STRICTNESS);
        submit(kUIHLSL, nullptr, "UIPSMain", "ps_5_0", flags | D3DCOMPILE_ENABLE_STRICTNESS);
        // createSSAOPipeline: flags 0 in every build.
        submit(kSSAOPosHLSL,  nullptr, "VSPos",          "vs_5_0", 0);
        submit(kPosHLSL11,    nullptr, "VSPosInstanced", "vs_5_0", 0);
        submit(kSSAOPosHLSL,  nullptr, "PSPos",        "ps_5_0", 0);
        submit(kSSAOHLSL,     nullptr, "SSAOMain",     "ps_5_0", 0);
        submit(kSSAOBlurHLSL, nullptr, "SSAOBlurMain", "ps_5_0", 0);
    }

    bool createSkyPipeline()
    {
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        auto compile = [&](const char* src, size_t srcLen, const char* entry, const char* profile,
                           ComPtr<ID3DBlob>& out) -> bool
        {
            ComPtr<ID3DBlob> err;
            if (FAILED(timedD3DCompile(src, srcLen, entry, nullptr, nullptr,
                                  entry, profile, flags, 0, &out, &err)))
            {
                HE_LOG_ERROR(RHI, "%s",
                    (std::string("D3D11 sky '") + entry + "': " +
                     (err ? static_cast<const char*>(err->GetBufferPointer()) : "?")).c_str());
                return false;
            }
            return true;
        };
        ComPtr<ID3DBlob> vsB, psB, geoB;
        // The GL sky (HorizonRendering/SkyShaderSource.h) cross-compiled to HLSL:
        // atmosphere, three-colour nebula, 3D aurora, phased moon, cirrus, 3D
        // volumetric clouds, god rays — the same text GL runs. Its loops exit on
        // the cloud transmittance, so FXC is asked for real loops instead of
        // unrolling them (test_sky_shader.cpp compiles with the same flags).
        // Without the cross-compiler, or if either compile fails, the older
        // kSkyPSHLSL below takes over.
        skyFullModel = false;
#if defined(HE_HAVE_SHADERC)
        {
            const he::shaderc::Result& hlsl = skyCrossHlsl();
            const UINT savedFlags = flags;
            flags |= D3DCOMPILE_PREFER_FLOW_CONTROL;
            skyFullModel = hlsl.ok
                && compile(HE::glsl::kSkyVSCrossHLSL, std::strlen(HE::glsl::kSkyVSCrossHLSL), "VSSkyCross", "vs_5_0", vsB)
                && compile(hlsl.source.c_str(), hlsl.source.size(), "main", "ps_5_0", psB);
            // Clouds over the geometry: the same sky, as the geo variant. Optional — without it
            // the 3D clouds simply stay a backdrop for the sky pixels.
            if (skyFullModel)
            {
                const he::shaderc::Result& geo = skyCrossHlslGeo();
                if (!(geo.ok && compile(geo.source.c_str(), geo.source.size(), "main", "ps_5_0", geoB)))
                    geoB.Reset();
            }
            flags = savedFlags;
            if (!skyFullModel)
                HE_LOG_WARN(RHI, "%s", "D3D11 sky: cross-compiled GL sky unavailable, "
                                       "falling back to the reduced kSkyPSHLSL");
        }
#endif
        if (!skyFullModel)
        {
            vsB.Reset(); psB.Reset();
            const std::string skyPS_src = std::string(kSkyFuncHLSL) + kSkyPSHLSL;
            if (!compile(kSkyVSHLSL, std::strlen(kSkyVSHLSL), "VSSky", "vs_5_0", vsB)) return false;
            if (!compile(skyPS_src.c_str(), skyPS_src.size(), "PSSky", "ps_5_0", psB)) return false;
        }
        device->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &skyVS);
        device->CreatePixelShader (psB->GetBufferPointer(), psB->GetBufferSize(), nullptr, &skyPS);
        if (geoB)
        {
            device->CreatePixelShader(geoB->GetBufferPointer(), geoB->GetBufferSize(), nullptr, &skyGeoPS);
            // rgb = L + dst * T (the clouds' own light, the scene seen through their transmittance);
            // alpha is left as it was.
            D3D11_BLEND_DESC gbd{};
            gbd.RenderTarget[0].BlendEnable           = TRUE;
            gbd.RenderTarget[0].SrcBlend              = D3D11_BLEND_ONE;
            gbd.RenderTarget[0].DestBlend             = D3D11_BLEND_SRC_ALPHA;
            gbd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
            gbd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
            gbd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
            gbd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
            gbd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            if (FAILED(device->CreateBlendState(&gbd, &skyGeoBlend)))
                skyGeoPS.Reset();
        }
        D3D11_BUFFER_DESC bd{};
        // Sized for the larger of the two layouts, so either shader fits.
        bd.ByteWidth = (static_cast<UINT>(std::max(sizeof(HE::SkyFrameParams), sizeof(SkyCB))) + 15u) & ~15u;
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&bd, nullptr, &skyCB);

        // Procedural 3D noise volume the sky's starFbm3/worleyFbm sample (clouds) —
        // built once on the CPU. RG16 (R=value noise, G=Worley billows) + LINEAR +
        // WRAP so it tiles seamlessly.
        // Release: full 256³ tile so sky fBm octaves don't visibly repeat.
        // Debug: 64³ (64× fewer voxels) so the CPU bake takes < 1s instead of many
        // minutes without SIMD optimisation in MSVC Debug mode.
#ifdef NDEBUG
        constexpr int kNoiseN = 256;
#else
        constexpr int kNoiseN = 64;
#endif
        const std::vector<uint16_t> noise = HE::BuildSkyNoise3D(kNoiseN);
        D3D11_TEXTURE3D_DESC nd{};
        nd.Width     = kNoiseN;
        nd.Height    = kNoiseN;
        nd.Depth     = kNoiseN;
        nd.MipLevels = 1;
        nd.Format    = DXGI_FORMAT_R16G16_UNORM;
        nd.Usage     = D3D11_USAGE_IMMUTABLE;
        nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA nsd{};
        nsd.pSysMem          = noise.data();
        nsd.SysMemPitch      = static_cast<UINT>(kNoiseN) * 4u;            // RG16 = 4 bytes/texel
        nsd.SysMemSlicePitch = static_cast<UINT>(kNoiseN) * kNoiseN * 4u;
        device->CreateTexture3D(&nd, &nsd, &noiseTex3D);
        if (noiseTex3D)
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format                    = DXGI_FORMAT_R16G16_UNORM;
            sv.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE3D;
            sv.Texture3D.MostDetailedMip = 0;
            sv.Texture3D.MipLevels       = 1;
            device->CreateShaderResourceView(noiseTex3D.Get(), &sv, &noiseSRV);
        }
        { D3D11_SAMPLER_DESC nsamp{};
          nsamp.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
          nsamp.AddressU = nsamp.AddressV = nsamp.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
          nsamp.MaxLOD   = D3D11_FLOAT32_MAX;
          device->CreateSamplerState(&nsamp, &skyNoiseSampler); }

        skyReady = skyVS && skyPS && skyCB && noiseSRV && skyNoiseSampler;
        return skyReady;
    }

    bool createDebugLinePipeline()
    {
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        ComPtr<ID3DBlob> vsB, psB, err;
        if (FAILED(timedD3DCompile(kDebugLineHLSL, std::strlen(kDebugLineHLSL),
                              "dbgline", nullptr, nullptr, "VSLine", "vs_5_0", flags, 0, &vsB, &err)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11 DebugLine VS compile failed");
            return false;
        }
        if (FAILED(timedD3DCompile(kDebugLineHLSL, std::strlen(kDebugLineHLSL),
                              "dbgline", nullptr, nullptr, "PSLine", "ps_5_0", flags, 0, &psB, &err)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11 DebugLine PS compile failed");
            return false;
        }
        device->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &debugVS);
        device->CreatePixelShader (psB->GetBufferPointer(), psB->GetBufferSize(), nullptr, &debugPS);
        const D3D11_INPUT_ELEMENT_DESC debugLayout[] = {
            {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0, 0,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"COLOR",   0,DXGI_FORMAT_R32G32B32_FLOAT,0,12,D3D11_INPUT_PER_VERTEX_DATA,0},
        };
        device->CreateInputLayout(debugLayout, 2, vsB->GetBufferPointer(), vsB->GetBufferSize(), &debugIL);
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 64; cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&cbd, nullptr, &debugCB);
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = 4096 * 6 * sizeof(float);
        vbd.Usage = D3D11_USAGE_DYNAMIC; vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&vbd, nullptr, &debugVB);
        debugReady = debugVS && debugPS && debugIL && debugCB && debugVB;
        return debugReady;
    }

    // `cameraPos` anchors the 3D clouds and the aurora; `time` drives their
    // drift. Parameters, not m_renderWorld / m_wallTime, because the world
    // preview draws this sky from ITS camera, with the clock stopped.
    void drawSky(ID3D11DeviceContext* ctx, const glm::mat4& invVP,
                 const glm::vec3& sunDir, const IRenderer::EnvironmentSettings& env,
                 const glm::vec3& cameraPos, float time)
    {
        if (!skyReady) return;
        if (!env.skyEnabled) return; // no Sky entity → leave the cleared background
        uploadSkyConstants(ctx, invVP, sunDir, env, cameraPos, time);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(skyVS.Get(), nullptr, 0);
        ctx->PSSetShader(skyPS.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, skyCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, skyCB.GetAddressOf());
        ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
        ctx->RSSetState(fsRastState.Get());
        ctx->PSSetSamplers(0, 1, linearSampler.GetAddressOf());
        ID3D11ShaderResourceView* moonSrv = moonSRV ? moonSRV.Get() : nullptr;
        ctx->PSSetShaderResources(0, 1, &moonSrv);
        ctx->PSSetShaderResources(1, 1, noiseSRV.GetAddressOf());
        ctx->PSSetSamplers(1, 1, skyNoiseSampler.GetAddressOf());
        ctx->Draw(3, 0);
        // Unbind textures and restore scene state
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx->PSSetShaderResources(0, 1, &nullSrv);
        ctx->PSSetShaderResources(1, 1, &nullSrv);
        ctx->OMSetDepthStencilState(depthState.Get(), 0);
        ctx->RSSetState(rasterState.Get());
        ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
    }

    // Fills skyCB for one sky draw — shared by the sky and the clouds-over-geometry draw,
    // which read the same constants.
    void uploadSkyConstants(ID3D11DeviceContext* ctx, const glm::mat4& invVP,
                            const glm::vec3& sunDir, const IRenderer::EnvironmentSettings& env,
                            const glm::vec3& cameraPos, float time)
    {
        // Translate the environment through the SHARED sky-constants builder
        // instead of hand-assigning fields (which is how D3D11 previously ended up
        // with +cos where GL/Metal have -cos, drifting the clouds 180° the wrong
        // way). The cross-compiled GL sky's cbuffer IS SkyFrameParams (one
        // memcpy); the kSkyPSHLSL fallback's SkyCB is a small subset of it, so
        // there the named fields are read out — the layouts differ.
        HE::SkyFrameInputs skyIn;
        skyIn.invViewProj    = invVP;
        skyIn.sunDir         = sunDir;
        skyIn.cameraPos      = cameraPos; // 3D clouds + aurora are world-anchored
        skyIn.worldOrigin    = m_renderWorld.worldOrigin;   // ...in absolute coordinates: a floating-origin shift moves no cloud
        skyIn.time           = time;
        skyIn.hasMoonTexture = moonSRV ? true : false; // ComPtr → contextual bool
        const HE::SkyFrameParams sp = HE::BuildSkyFrameParams(env, skyIn);
        SkyCB cb{};
        cb.invViewProj = sp.invViewProj;
        cb.sunDir      = glm::vec3(sp.sunDir);   cb.timeOfDay     = sp.params.x;
        cb.sunColor    = glm::vec3(sp.sunColor); cb.cloudCoverage = sp.params.y;
        cb.wind        = glm::vec3(sp.wind);     cb.time          = sp.params.z;
        cb.auroraColor = glm::vec3(sp.auroraColor); cb.aurora     = sp.params.w;
        cb.milkyWay    = sp.auroraColor.w;       cb.flash         = sp.wind.w;
        cb.hasMoonTex  = sp.sunDir.w > 0.5f ? 1 : 0;   // sunDir.w is the 0/1 has-moon flag
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(skyCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            if (skyFullModel) std::memcpy(m.pData, &sp, sizeof(sp));
            else              std::memcpy(m.pData, &cb, sizeof(cb));
            ctx->Unmap(skyCB.Get(), 0);
        }
    }

    // Clouds over the opaque geometry (cloudMode 1). The sky above is drawn FIRST, so its clouds
    // only ever back the pixels the geometry leaves empty: a peak could not stand in front of the
    // deck behind it, the deck in front of it could not cover it, and flying above the deck showed
    // the ground through no clouds at all. This draw runs after the opaque geometry: the geo
    // variant of the same sky marches the slab up to each opaque pixel (depth on t2; sky pixels
    // are discarded in the shader — the sky pass already did them with the whole slab) and
    // skyGeoBlend lays the (L, T) over the lit scene.
    //
    // Like EncodeDecals, the DSV comes OFF the output merger before its SRV goes on and back on
    // after: D3D11 would unbind one of them silently otherwise. The scene's own t0..t2 / s0..s1 /
    // b0 are saved around the draw, since the sky resources sit on the same registers.
    // Self-restoring, mid-scene: the transparent draws follow. A no-op unless the geo variant
    // exists, the frame's depth has an SRV, and the clouds are the 3D ones.
    //
    // cloudCompositeReady is that whole gate, shared with the frame: the transparent draws that lie
    // wholly behind the cloud deck are recorded BEFORE this draw (so it covers them), and only when it
    // will really run, or they would be drawn in front of clouds that never get composited.
    bool cloudCompositeReady(ID3D11DeviceContext* ctx, const IRenderer::EnvironmentSettings& env,
                             ComPtr<ID3D11RenderTargetView>* outRTV = nullptr,
                             ComPtr<ID3D11DepthStencilView>* outDSV = nullptr,
                             ID3D11ShaderResourceView** outDepthRead = nullptr) const
    {
        if (!skyReady || !skyFullModel || !skyGeoPS || !skyGeoBlend) return false;
        if (!HE::cloudDeckActive(env)) return false;

        ComPtr<ID3D11RenderTargetView> curRTV;
        ComPtr<ID3D11DepthStencilView> curDSV;
        ctx->OMGetRenderTargets(1, curRTV.GetAddressOf(), curDSV.GetAddressOf());
        if (!curRTV || !curDSV) return false; // not inside a scene pass
        ID3D11ShaderResourceView* depthRead =
              (curDSV.Get() == dsv.Get())         ? depthSRV.Get()
            : (curDSV.Get() == viewportDSV.Get()) ? viewportDepthSRV.Get()
                                                  : nullptr;
        if (!depthRead) return false;
        if (outRTV)       *outRTV       = curRTV;
        if (outDSV)       *outDSV       = curDSV;
        if (outDepthRead) *outDepthRead = depthRead;
        return true;
    }

    void drawCloudsOverGeometry(ID3D11DeviceContext* ctx, const glm::mat4& invVP,
                                const glm::vec3& sunDir, const IRenderer::EnvironmentSettings& env,
                                const glm::vec3& cameraPos, float time)
    {
        ComPtr<ID3D11RenderTargetView> curRTV;
        ComPtr<ID3D11DepthStencilView> curDSV;
        ID3D11ShaderResourceView*      depthRead = nullptr;
        if (!cloudCompositeReady(ctx, env, &curRTV, &curDSV, &depthRead)) return;

        GpuPassScope _passTimer(this, "Clouds");
        uploadSkyConstants(ctx, invVP, sunDir, env, cameraPos, time);

        // What the scene has on the registers the sky draw takes over.
        ID3D11ShaderResourceView* savedSrv[3] = {};
        ID3D11SamplerState*       savedSmp[2] = {};
        ID3D11Buffer*             savedVsCB0  = nullptr;
        ID3D11Buffer*             savedPsCB0  = nullptr;
        ctx->PSGetShaderResources(0, 3, savedSrv);
        ctx->PSGetSamplers(0, 2, savedSmp);
        ctx->VSGetConstantBuffers(0, 1, &savedVsCB0);
        ctx->PSGetConstantBuffers(0, 1, &savedPsCB0);

        ID3D11RenderTargetView* rtvOnly = curRTV.Get();
        ctx->OMSetRenderTargets(1, &rtvOnly, nullptr); // release the depth FIRST
        ID3D11ShaderResourceView* srvs[3] = { moonSRV ? moonSRV.Get() : nullptr, noiseSRV.Get(), depthRead };
        ctx->PSSetShaderResources(0, 3, srvs);         // t0 moon, t1 noise, t2 opaque depth
        ID3D11SamplerState* smps[2] = { linearSampler.Get(), skyNoiseSampler.Get() };
        ctx->PSSetSamplers(0, 2, smps);

        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(skyVS.Get(), nullptr, 0);
        ctx->PSSetShader(skyGeoPS.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, skyCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, skyCB.GetAddressOf());
        ctx->OMSetDepthStencilState(noDepthDSS.Get(), 0);
        ctx->RSSetState(fsRastState.Get());
        ctx->OMSetBlendState(skyGeoBlend.Get(), nullptr, 0xFFFFFFFF);
        ctx->Draw(3, 0);
        ++counters.draws;

        // Depth SRV off BEFORE the depth goes back on the output merger.
        ID3D11ShaderResourceView* nullSrvs[3] = {};
        ctx->PSSetShaderResources(0, 3, nullSrvs);
        ID3D11RenderTargetView* restoreRTV = curRTV.Get();
        ctx->OMSetRenderTargets(1, &restoreRTV, curDSV.Get());

        // The scene's state back, as after the decal pass: shaders, layout, raster/depth/blend,
        // then the registers the sky draw borrowed.
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->IASetInputLayout(inputLayout.Get());
        ctx->RSSetState(rasterState.Get());
        ctx->OMSetDepthStencilState(depthState.Get(), 0);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->PSSetShaderResources(0, 3, savedSrv);
        ctx->PSSetSamplers(0, 2, savedSmp);
        ctx->VSSetConstantBuffers(0, 1, &savedVsCB0);
        ctx->PSSetConstantBuffers(0, 1, &savedPsCB0);
        for (ID3D11ShaderResourceView* s : savedSrv) if (s) s->Release();   // the Get* calls AddRef'd them
        for (ID3D11SamplerState* s : savedSmp)        if (s) s->Release();
        if (savedVsCB0) savedVsCB0->Release();
        if (savedPsCB0) savedPsCB0->Release();
    }

    // `lineDepth` overrides the depth state (null = the scene's test+write);
    // the world preview's grid passes a read-only one so it occludes nothing.
    void drawDebugLines(ID3D11DeviceContext* ctx, const glm::mat4& viewProj,
                        const std::vector<DebugLine>& lines,
                        ID3D11DepthStencilState* lineDepth = nullptr)
    {
        if (!debugReady || lines.empty()) return;
        std::vector<float> verts;
        verts.reserve(lines.size() * 12);
        for (const DebugLine& l : lines) {
            verts.insert(verts.end(), {l.start.x,l.start.y,l.start.z,l.color.r,l.color.g,l.color.b});
            verts.insert(verts.end(), {l.end.x,  l.end.y,  l.end.z,  l.color.r,l.color.g,l.color.b});
        }
        const UINT needed = static_cast<UINT>(verts.size() * sizeof(float));
        D3D11_BUFFER_DESC existDesc{};
        if (debugVB) debugVB->GetDesc(&existDesc);
        if (needed > existDesc.ByteWidth) {
            debugVB.Reset();
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = (needed + 0xFFF) & ~0xFFFu;
            bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&bd, nullptr, &debugVB);
        }
        if (!debugVB) return;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(debugVB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        { std::memcpy(m.pData, verts.data(), verts.size()*sizeof(float)); ctx->Unmap(debugVB.Get(), 0); }
        if (SUCCEEDED(ctx->Map(debugCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        { std::memcpy(m.pData, glm::value_ptr(viewProj), 64); ctx->Unmap(debugCB.Get(), 0); }
        const UINT stride = 6 * sizeof(float), offset = 0;
        ctx->IASetInputLayout(debugIL.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
        ctx->IASetVertexBuffers(0, 1, debugVB.GetAddressOf(), &stride, &offset);
        ctx->VSSetShader(debugVS.Get(), nullptr, 0);
        ctx->PSSetShader(debugPS.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, debugCB.GetAddressOf());
        ctx->OMSetDepthStencilState(lineDepth ? lineDepth : depthState.Get(), 0);
        ctx->RSSetState(rasterState.Get());
        ctx->Draw(static_cast<UINT>(lines.size() * 2), 0);
        ctx->OMSetDepthStencilState(depthState.Get(), 0);
        // Restore scene state
        ctx->IASetInputLayout(inputLayout.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, perObjectCB.GetAddressOf());
        ctx->VSSetConstantBuffers(1, 1, perFrameCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, perObjectCB.GetAddressOf());
        ctx->PSSetConstantBuffers(1, 1, perFrameCB.GetAddressOf());
    }

    // ── Skinned mesh pipeline ─────────────────────────────────────────────────
    bool createSkinnedPipeline()
    {
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        ComPtr<ID3DBlob> vsBlob, err;
        if (FAILED(timedD3DCompile(kSkinnedHLSL, std::strlen(kSkinnedHLSL), "skinned",
                              nullptr, nullptr, "VSMainSkinned", "vs_5_0", flags, 0, &vsBlob, &err)))
        {
            const char* msg = err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown";
            HE_LOG_ERROR(RHI, "%s",
                        (std::string("D3D11: skinned VS compile: ") + msg).c_str());
            return false;
        }
        device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                   nullptr, &skinnedVS);

        // Input layout: slot0 = interleaved(pos+norm+uv), slot1 = boneIds, slot2 = boneWgt
        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            { "POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,       0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT,  1,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "BLENDWEIGHT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        device->CreateInputLayout(layout, 5,
                                  vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                  &skinnedLayout);

        // Bone CB: 128 × mat4 = 8192 bytes, dynamic for per-draw upload
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth      = 8192u;
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        device->CreateBuffer(&bd, nullptr, &bonesCB);

        return skinnedVS && skinnedLayout && bonesCB;
    }

    // ── World preview: pixel shaders + light cbuffer, built on first use ─────
    // Everything else the preview draws with already exists by then: the scene
    // VS + layout, the skinned VS + bone cbuffer, the sky, the debug-line
    // pipeline (the grid is pos3+color3 lines) and the tonemap.
    bool ensureWorldPreviewPipeline()
    {
        if (previewReady)  return true;
        if (previewFailed) return false;
        UINT flags = 0;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        auto compile = [&](const char* entry, ComPtr<ID3D11PixelShader>& out) -> bool
        {
            ComPtr<ID3DBlob> b, err;
            if (FAILED(timedD3DCompile(kWorldPreviewPSHLSL, std::strlen(kWorldPreviewPSHLSL), "worldpreview",
                                  nullptr, nullptr, entry, "ps_5_0", flags, 0, &b, &err)))
            {
                HE_LOG_ERROR(RHI, "%s", (std::string("D3D11 world preview '") + entry + "': "
                    + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?")).c_str());
                return false;
            }
            return SUCCEEDED(device->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(),
                                                       nullptr, &out));
        };
        const bool ok = compile("PSPreviewMesh", previewMeshPS) && compile("PSPreviewSkinned", previewSkinnedPS);
        if (ok)
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = 4 * sizeof(glm::vec4); bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device->CreateBuffer(&bd, nullptr, &previewLightCB);
        }
        previewReady  = ok && previewLightCB && vs && inputLayout && perObjectCB && postFxReady;
        previewFailed = !previewReady;
        return previewReady;
    }

    // (Re)creates a slot's targets at w×h. False leaves the slot empty.
    bool ensureWorldPreviewTarget(WorldPreviewTarget& wp, int w, int h)
    {
        if (wp.ldrSRV && wp.w == w && wp.h == h) return true;
        wp = WorldPreviewTarget{};
        auto colour = [&](DXGI_FORMAT fmt, ComPtr<ID3D11Texture2D>& tex,
                          ComPtr<ID3D11RenderTargetView>& rtv, ComPtr<ID3D11ShaderResourceView>& srv)
        {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = static_cast<UINT>(w); td.Height = static_cast<UINT>(h);
            td.MipLevels = td.ArraySize = 1;
            td.Format = fmt;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            return SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex))
                && SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, &rtv))
                && SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv));
        };
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = static_cast<UINT>(w); dd.Height = static_cast<UINT>(h);
        dd.MipLevels = dd.ArraySize = 1;
        dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dd.SampleDesc.Count = 1;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        const bool ok = colour(DXGI_FORMAT_R16G16B16A16_FLOAT, wp.hdrTex, wp.hdrRTV, wp.hdrSRV)
                     && colour(DXGI_FORMAT_R8G8B8A8_UNORM,     wp.ldrTex, wp.ldrRTV, wp.ldrSRV)
                     && SUCCEEDED(device->CreateTexture2D(&dd, nullptr, &wp.depthTex))
                     && SUCCEEDED(device->CreateDepthStencilView(wp.depthTex.Get(), nullptr, &wp.dsv));
        if (!ok)
        {
            HE_LOG_ERROR(RHI, "D3D11Renderer: world preview target %dx%d creation failed", w, h);
            wp = WorldPreviewTarget{};
            return false;
        }
        wp.w = w; wp.h = h;
        return true;
    }

    void createUIPipeline()
    {
        auto& dev = *device.Get();
        UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef _DEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        ComPtr<ID3DBlob> vsBlob, psBlob, err;
        if (FAILED(timedD3DCompile(kUIHLSL, strlen(kUIHLSL), nullptr, nullptr, nullptr,
                              "UIVSMain", "vs_5_0", flags, 0, &vsBlob, &err)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11: UI VS compile failed");
            if (err) OutputDebugStringA(static_cast<const char*>(err->GetBufferPointer()));
            return;
        }
        if (FAILED(timedD3DCompile(kUIHLSL, strlen(kUIHLSL), nullptr, nullptr, nullptr,
                              "UIPSMain", "ps_5_0", flags, 0, &psBlob, &err)))
        {
            HE_LOG_ERROR(RHI, "%s", "D3D11: UI PS compile failed");
            if (err) OutputDebugStringA(static_cast<const char*>(err->GetBufferPointer()));
            return;
        }
        dev.CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &uiVS);
        dev.CreatePixelShader (psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &uiPS);

        // cbuffer: rect(16) + color(16) + uvRect(16) + viewport(8) + mode(4) +
        // pad(4) + rotation(16) + cornerRadius, borderColor, gradientColor,
        // innerColor, style0, style1 (6 x 16) = 176 bytes
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth      = 176u;
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev.CreateBuffer(&bd, nullptr, &uiCB);

        // Atlas sampler: linear + clamp so glyph edges never wrap-bleed into
        // neighbouring atlas cells.
        D3D11_SAMPLER_DESC sd{};
        sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD   = D3D11_FLOAT32_MAX;
        dev.CreateSamplerState(&sd, &uiSampler);

        D3D11_BLEND_DESC bd2{};
        bd2.RenderTarget[0].BlendEnable            = TRUE;
        bd2.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        bd2.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        bd2.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        // Alpha "over" (same as the Vulkan UI pipeline): an opaque target stays
        // opaque. ZERO here wrote the quad's own alpha into the target, and the
        // editor shows the viewport through ImGui::Image WITH blending, so a
        // drop shadow (alpha 0.45) punched a see-through hole into PIE.
        bd2.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        bd2.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_INV_SRC_ALPHA;
        bd2.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd2.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev.CreateBlendState(&bd2, &uiBlend);

        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthEnable    = FALSE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        dd.StencilEnable  = FALSE;
        dev.CreateDepthStencilState(&dd, &uiDepth);

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode        = D3D11_FILL_SOLID;
        rd.CullMode        = D3D11_CULL_NONE;
        rd.ScissorEnable   = TRUE;
        rd.DepthClipEnable = TRUE;
        dev.CreateRasterizerState(&rd, &uiScissorRast);
    }

    void renderUIPass(ID3D11DeviceContext* ctx, int width, int height, ContentManager* cm)
    {
        GpuPassScope _passTimer(this, "UI");
        if (!uiVS || m_renderWorld.uiObjects.empty()) return;

        ctx->VSSetShader(uiVS.Get(), nullptr, 0);
        ctx->PSSetShader(uiPS.Get(), nullptr, 0);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetConstantBuffers(0, 1, uiCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, uiCB.GetAddressOf());

        float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        ctx->OMSetBlendState(uiBlend.Get(), blendFactor, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(uiDepth.Get(), 0);

        // Font atlas on t0 (uFontAtlas); glyphs sample it, solid quads ignore it.
        ctx->PSSetSamplers(0, 1, uiSampler.GetAddressOf());
        ID3D11ShaderResourceView* atlas = uiFontAtlasSRV(0);
        ctx->PSSetShaderResources(0, 1, &atlas);
        uint32_t boundAtlasKey = 0;

        struct UICBData { glm::vec4 rect; glm::vec4 color; glm::vec4 uvRect; glm::vec2 viewport;
                          float mode; float pad; glm::vec4 rotation;
                          glm::vec4 cornerRadius, borderColor, gradientColor, innerColor,
                                    style0, style1; };
        static_assert(sizeof(UICBData) == 176, "UICBData must match the 176-byte UICB");

        // Clipping is a scissor rectangle, set only when it CHANGES — a widget
        // tree emits its quads in tree order, so equally-clipped quads arrive in
        // runs. The rasterizer state is swapped in for clipped runs only and the
        // one the pass was entered with is restored at the end, because this
        // pass deliberately inherits whatever the scene left set.
        ComPtr<ID3D11RasterizerState> prevRast;
        ctx->RSGetState(prevRast.GetAddressOf());
        glm::vec4 appliedClip(-1.0f);
        bool scissorRastBound = false;
        auto applyClip = [&](const glm::vec4& c)
        {
            if (c == appliedClip) return;
            appliedClip = c;
            if (c.z <= 0.0f)
            {
                if (scissorRastBound) { ctx->RSSetState(prevRast.Get()); scissorRastBound = false; }
                return;
            }
            const float x0 = std::clamp(c.x, 0.0f, static_cast<float>(width));
            const float y0 = std::clamp(c.y, 0.0f, static_cast<float>(height));
            const float x1 = std::clamp(c.x + c.z, 0.0f, static_cast<float>(width));
            const float y1 = std::clamp(c.y + c.w, 0.0f, static_cast<float>(height));
            const D3D11_RECT r{ static_cast<LONG>(x0), static_cast<LONG>(y0),
                                static_cast<LONG>(std::max(x0, x1)),
                                static_cast<LONG>(std::max(y0, y1)) };
            ctx->RSSetScissorRects(1, &r);
            if (!scissorRastBound && uiScissorRast)
            { ctx->RSSetState(uiScissorRast.Get()); scissorRastBound = true; }
        };

        auto upload = [&](ID3D11Buffer* buffer, const void* data, size_t bytes)
        {
            D3D11_MAPPED_SUBRESOURCE mr{};
            if (SUCCEEDED(ctx->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mr)))
            {
                std::memcpy(mr.pData, data, bytes);
                ctx->Unmap(buffer, 0);
            }
        };

        // The backdrop of a material that reads it (GL's snapshotBackdrop), taken anew for each such quad so a frosted
        // dialog over a panel blurs the panel. A copy is not a draw: the target stays bound and the scissor is no part
        // of it. False: no texture, the quad keeps the white default.
        auto snapshotBackdrop = [&]() -> bool
        {
            HE_PROFILE_SCOPE_N("UIBackdropSnapshot");
            ComPtr<ID3D11RenderTargetView> rtv;
            ctx->OMGetRenderTargets(1, &rtv, nullptr);
            if (!rtv) return false;
            if (!m_uiBackdropSRV || m_uiBackdropW != width || m_uiBackdropH != height)
            {
                m_uiBackdrop.Reset();
                m_uiBackdropSRV.Reset();
                D3D11_RENDER_TARGET_VIEW_DESC vd{};
                rtv->GetDesc(&vd);
                D3D11_TEXTURE2D_DESC d{};
                d.Width            = static_cast<UINT>(width);
                d.Height           = static_cast<UINT>(height);
                d.ArraySize        = 1;      // MipLevels 0 = the full chain
                d.Format           = vd.Format;
                d.SampleDesc.Count = 1;
                d.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                d.MiscFlags        = D3D11_RESOURCE_MISC_GENERATE_MIPS;
                if (FAILED(device->CreateTexture2D(&d, nullptr, &m_uiBackdrop)) ||
                    FAILED(device->CreateShaderResourceView(m_uiBackdrop.Get(), nullptr, &m_uiBackdropSRV)))
                    return false;
                m_uiBackdropW = width;
                m_uiBackdropH = height;
            }
            ComPtr<ID3D11Resource> target;
            rtv->GetResource(&target);
            ctx->CopySubresourceRegion(m_uiBackdrop.Get(), 0, 0, 0, 0, target.Get(), 0, nullptr);
            ctx->GenerateMips(m_uiBackdropSRV.Get());
            return true;
        };

        // A quad with a node-graph material (GL: the matProg branch of its UI loop): the material's fragment on uiVertex,
        // same strip, same blend. DISCARD maps leave the scene's earlier draws their contents, so its CBs serve here too.
        m_uiMatPass.clear();
        bool     materialBound = false;   // a material's shaders are on the context
        bool     materialDrawn = false;
        HE::UUID boundMaterial;
        auto drawMaterialQuad = [&](const UIMatEntry& m, const UIRenderObject& obj)
        {
            HE_PROFILE_SCOPE_N("UIMaterialQuad");
            if (!materialDrawn)
            {
                const HE::MaterialShaderLibrary::Lighting lit = HE::d3dui::frameLighting(m_renderWorld);
                upload(m_matLightCB.Get(), &lit, sizeof(lit));
                materialDrawn = true;
            }
            if (!materialBound)
            {
                // What the UI-domain shaders read (HLSL pins): U b1 VS; HeLighting b0, HeParams b3, HeUI b8 PS;
                // heTex0 t2 white, heBackdrop t9 per material below; s2/s4..s7 wrap, s9 clamp.
                ctx->VSSetConstantBuffers(1, 1, m_matObjCB.GetAddressOf());
                ctx->PSSetConstantBuffers(0, 1, m_matLightCB.GetAddressOf());
                ctx->PSSetConstantBuffers(3, 1, m_matParamCB.GetAddressOf());
                ctx->PSSetConstantBuffers(8, 1, m_matUICB.GetAddressOf());
                ctx->PSSetShaderResources(2, 1, dummyTexture.GetAddressOf());
                ID3D11SamplerState* wrap = m_matSampler.Get();
                ID3D11SamplerState* wrap4[4] = { wrap, wrap, wrap, wrap };
                ctx->PSSetSamplers(2, 1, &wrap);
                ctx->PSSetSamplers(4, 4, wrap4);
                ctx->PSSetSamplers(9, 1, m_matWeightSampler.GetAddressOf());
                materialBound = true;
                boundMaterial = {};
            }
            if (boundMaterial != m.id)
            {
                ctx->VSSetShader(m.sh->vs.Get(), nullptr, 0);
                ctx->PSSetShader(m.sh->ps.Get(), nullptr, 0);
                ctx->PSSetShaderResources(4, 4, m.texP);
                upload(m_matParamCB.Get(), m.params, sizeof(m.params));
                boundMaterial = m.id;
            }
            if (m.sh->backdrop)   // after the snapshot: GenerateMips may have taken the slot
            {
                ctx->PSSetShaderResources(9, 1, snapshotBackdrop() ? m_uiBackdropSRV.GetAddressOf()
                                                                   : dummyTexture.GetAddressOf());
            }
            const HE::d3dui::UBlock u = HE::d3dui::quadU(obj, width, height);
            upload(m_matObjCB.Get(), &u, sizeof(u));
            const HE::d3dui::HeUIBlock heUI = HE::d3dui::quadHeUI(obj, width, height);
            upload(m_matUICB.Get(), &heUI, sizeof(heUI));
            ctx->Draw(4, 0);
        };

        for (const UIRenderObject& obj : m_renderWorld.uiObjects)
        {
            applyClip(obj.clipRect);
            if (obj.type == 0 && obj.materialAssetId != HE::UUID{} && m_matReady && cm)
            {
                const UIMatEntry& m = uiMaterialEntry(obj.materialAssetId, cm);
                if (m.sh) { drawMaterialQuad(m, obj); continue; }
            }
            if (materialBound) // back to the UI's own shaders and constants
            {
                ctx->VSSetShader(uiVS.Get(), nullptr, 0);
                ctx->PSSetShader(uiPS.Get(), nullptr, 0);
                ctx->PSSetConstantBuffers(0, 1, uiCB.GetAddressOf());
                materialBound = false;
            }
            // A glyph quad may use an imported font's atlas — bind it on t0.
            if (obj.type == 2 && obj.fontAtlasKey != boundAtlasKey)
            {
                atlas = uiFontAtlasSRV(obj.fontAtlasKey);
                ctx->PSSetShaderResources(0, 1, &atlas);
                boundAtlasKey = obj.fontAtlasKey;
            }
            // A textured quad borrows t0; the next glyph rebinds its atlas
            // because boundAtlasKey is invalidated here (as GL's RenderUIPass).
            bool textured = false;
            if (obj.type == 0 && obj.textureAssetId != HE::UUID{})
            {
                if (ID3D11ShaderResourceView* img = resolveUITexture(obj.textureAssetId, cm))
                {
                    ctx->PSSetShaderResources(0, 1, &img);
                    boundAtlasKey = 0xFFFFFFFFu;   // not a font atlas any more
                    textured = true;
                }
            }
            UICBData cb;
            cb.rect     = glm::vec4(obj.position.x, obj.position.y, obj.size.x, obj.size.y);
            cb.color    = obj.color;
            cb.uvRect   = glm::vec4(obj.uvMin.x, obj.uvMin.y, obj.uvMax.x, obj.uvMax.y);
            cb.viewport = glm::vec2(float(width), float(height));
            cb.mode     = obj.type == 2 ? 1.0f : (textured ? 2.0f : 0.0f);
            cb.pad      = 0.0f;
            cb.rotation = glm::vec4(obj.rotation, obj.rotationPivot.x, obj.rotationPivot.y, 0.0f);
            cb.cornerRadius  = obj.cornerRadius;
            cb.borderColor   = obj.borderColor;
            cb.gradientColor = obj.gradientColor;
            cb.innerColor    = obj.innerShadowColor;
            cb.style0 = glm::vec4(obj.borderWidth, obj.gradient ? 1.0f : 0.0f, obj.gradientAngleDeg,
                                  obj.gradientShape == 1 ? 1.0f : 0.0f);
            cb.style1 = glm::vec4(obj.blur, obj.innerShadowBlur, 0.0f, 0.0f);
            upload(uiCB.Get(), &cb, sizeof(cb));
            ctx->Draw(4, 0);
        }

        // Restore: rasterizer as found, no atlas SRV, opaque blend, depth on
        if (scissorRastBound) ctx->RSSetState(prevRast.Get());
        { ID3D11ShaderResourceView* nullSrv = nullptr; ctx->PSSetShaderResources(0, 1, &nullSrv); }
        if (materialDrawn) // t2..t9: no material texture stays bound into the next frame's passes
        { ID3D11ShaderResourceView* nulls[8] = {}; ctx->PSSetShaderResources(2, 8, nulls); }
        ctx->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(nullptr, 0);
    }

    // Upload and cache GPU resources for a SkeletalMeshAsset.
    const GpuSkeletalMesh* resolveSkeletalMesh(const HE::UUID& assetId, ContentManager* cm)
    {
        if (assetId == HE::UUID{} || !cm) return nullptr;
        if (auto it = skeletalMeshCache.find(assetId); it != skeletalMeshCache.end())
            return &it->second;

        const SkeletalMeshAsset* asset = cm->getSkeletalMesh(assetId);
        if (!asset || asset->vertices.empty() || asset->indices.empty()) return nullptr;

        const size_t vertexCount = asset->vertices.size() / 3;

        // Interleaved pos(12) + norm(12) + uv(8) = 32 bytes per vertex
        std::vector<float> interleaved;
        interleaved.reserve(vertexCount * 8);
        for (size_t v = 0; v < vertexCount; ++v)
        {
            interleaved.insert(interleaved.end(),
                { asset->vertices[v*3+0], asset->vertices[v*3+1], asset->vertices[v*3+2] });
            if (v*3+2 < asset->normals.size())
                interleaved.insert(interleaved.end(),
                    { asset->normals[v*3+0], asset->normals[v*3+1], asset->normals[v*3+2] });
            else
                interleaved.insert(interleaved.end(), { 0.0f, 0.0f, 0.0f });
            if (v*2+1 < asset->uvs.size())
                interleaved.insert(interleaved.end(), { asset->uvs[v*2+0], asset->uvs[v*2+1] });
            else
                interleaved.insert(interleaved.end(), { 0.0f, 0.0f });
        }

        // Bone IDs per vertex (uint32 × 4), zero-padded
        std::vector<uint32_t> boneIds(vertexCount * 4, 0u);
        if (!asset->boneIDs.empty())
            std::copy_n(asset->boneIDs.begin(),
                        std::min(asset->boneIDs.size(), vertexCount * 4), boneIds.begin());

        // Bone weights per vertex (float × 4), default 100% joint 0
        std::vector<float> boneWgts(vertexCount * 4, 0.0f);
        for (size_t v = 0; v < vertexCount; ++v) boneWgts[v*4] = 1.0f;
        if (!asset->boneWeights.empty())
            std::copy_n(asset->boneWeights.begin(),
                        std::min(asset->boneWeights.size(), vertexCount * 4), boneWgts.begin());

        auto makeVB = [&](const void* data, UINT bytes) -> ComPtr<ID3D11Buffer>
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth  = bytes;
            bd.Usage      = D3D11_USAGE_IMMUTABLE;
            bd.BindFlags  = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = data;
            ComPtr<ID3D11Buffer> buf;
            device->CreateBuffer(&bd, &sd, &buf);
            return buf;
        };

        GpuSkeletalMesh mesh;
        mesh.indexCount = static_cast<int>(asset->indices.size());
        mesh.vb       = makeVB(interleaved.data(), static_cast<UINT>(interleaved.size() * sizeof(float)));
        mesh.boneIdVb = makeVB(boneIds.data(),    static_cast<UINT>(boneIds.size()  * sizeof(uint32_t)));
        mesh.boneWgtVb= makeVB(boneWgts.data(),   static_cast<UINT>(boneWgts.size() * sizeof(float)));

        // Index buffer
        {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = static_cast<UINT>(asset->indices.size() * sizeof(uint32_t));
            bd.Usage     = D3D11_USAGE_IMMUTABLE;
            bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
            D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = asset->indices.data();
            device->CreateBuffer(&bd, &sd, &mesh.ib);
        }

        // Try to load albedo texture — same pattern as resolveMesh()
        // (baked UUID for packed builds, editor path as loose fallback).
        if (const MaterialAsset* mat = cm->resolveMaterialRef(asset->materialId, asset->materialPath))
        {
            const HE::UUID    texId0   = mat->textureIds.empty()   ? HE::UUID{}    : mat->textureIds[0];
            const std::string texPath0 = mat->texturePaths.empty() ? std::string{} : mat->texturePaths[0];
            // RGBA8 + cooked BC7/BC3 with the pre-baked mip chain.
            mesh.srv = createAlbedoSRVReleasing(cm, cm->resolveTextureRef(texId0, texPath0));
        }

        return &skeletalMeshCache.emplace(assetId, std::move(mesh)).first->second;
    }
};

// Initialize() start → first Render(); see D3DStartupTiming.h.
static HE::d3dtiming::StartupClock s_startupClock;

D3D11Renderer::D3D11Renderer()  : m_impl(new D3D11RendererImpl{}) {}
D3D11Renderer::~D3D11Renderer() { delete m_impl; }

void D3D11Renderer::Initialize(HE::Window* window)
{
    HE_LOG_INFO(RHI, "%s", "D3D11Renderer: initializing");
    using HE::d3dtiming::Phase;
    s_startupClock.begin();
    Phase initPhase("D3D11", "Initialize");
    HE::d3dprefetch::DrainOnFailure drainOnThrow;
    {
        Phase phase("D3D11", "prefetchSkyShaders");
        D3D11RendererImpl::prefetchSkyShaders();
    }
    // No debug layer in any build: the device is created with flags 0 (no
    // D3D11_CREATE_DEVICE_DEBUG); stated here so the timeline answers it too.
    HE_LOG_INFO(RHI, "%s", "[startup] D3D11 device flags=0 (no debug layer)");
    SDL_PropertiesID props = SDL_GetWindowProperties(window->GetNativeWindow());
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd)
        throw std::runtime_error("D3D11Renderer: could not get HWND");
    m_impl->hwnd = hwnd;

    m_impl->width  = window->GetWidth();
    m_impl->height = window->GetHeight();

    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount                        = 1;
    scd.BufferDesc.Width                   = m_impl->width;
    scd.BufferDesc.Height                  = m_impl->height;
    scd.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator   = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow                       = hwnd;
    scd.SampleDesc.Count                   = 1;
    scd.Windowed                           = TRUE;
    scd.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl;
    HRESULT hr;
    {
        Phase phase("D3D11", "D3D11CreateDeviceAndSwapChain");
        // The GPU choice (Thema 337): an explicit adapter needs D3D_DRIVER_TYPE_UNKNOWN. Any failure goes on
        // to the default adapter below, so a stale choice never keeps the game from starting.
        // HE_D3D_ADAPTER (a vendor's adapter for witness runs) wins over the setting.
        Microsoft::WRL::ComPtr<IDXGIAdapter1> chosen = HE::d3d::adapterFromEnv("D3D11Renderer");
        const bool chosenFromEnv = chosen != nullptr;
        if (!chosen) chosen = HE::d3d::chooseAdapter();
        hr = E_FAIL;
        if (chosen)
        {
            hr = D3D11CreateDeviceAndSwapChain(
                chosen.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                nullptr, 0, D3D11_SDK_VERSION,
                &scd, &m_impl->swapchain,
                &m_impl->device, &fl, &m_impl->context);
            if (FAILED(hr)) chosen.Reset();
        }
        if (FAILED(hr))
            hr = D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                nullptr, 0, D3D11_SDK_VERSION,
                &scd, &m_impl->swapchain,
                &m_impl->device, &fl, &m_impl->context);
        if (SUCCEEDED(hr) && !chosenFromEnv) HE::d3d::noteSelection("D3D11Renderer", chosen != nullptr);
    }
    if (FAILED(hr))
        throw std::runtime_error("D3D11Renderer: D3D11CreateDeviceAndSwapChain failed");
    {
        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(m_impl->device.As(&dxgiDev))) dxgiDev->GetAdapter(&adapter);
        if (adapter) adapter.As(&m_impl->adapter3);
        m_adapterInfo = HE::d3d::logAdapter("D3D11Renderer", adapter.Get(), "D3D11");
        // GPU-driven frame (Thema 384): feature level 11_0 has compute and DrawIndexedInstancedIndirect, one draw per call
        // and no GPU count; no bindless, no 64-bit atomics, no mesh shaders.
        m_gpuDriven = HE::GpuDrivenCaps{};
        m_gpuDriven.compute        = fl >= D3D_FEATURE_LEVEL_11_0;
        m_gpuDriven.drawIndirect   = fl >= D3D_FEATURE_LEVEL_11_0;
        m_gpuDriven.memoryBudgetMB = static_cast<uint32_t>(m_adapterInfo.vramMB);
        // NVIDIA DLSS through Streamline, on an NVIDIA adapter only. D3D11 has no device proxy (NVIDIA's manual-hooking
        // guide): the native device is given to it, and the swapchain becomes its proxy, so its present hook runs every
        // frame. Before any back-buffer view exists (createRTV below goes through the proxy's GetBuffer).
        DXGI_ADAPTER_DESC ad{};
        if (adapter && SUCCEEDED(adapter->GetDesc(&ad)) && ad.VendorId == 0x10DE)
        {
            HE::StreamlineDlss& sl = HE::StreamlineDlss::instance();
            if (sl.init(HE::StreamlineDlss::Api::D3D11))
            {
                if (!sl.setD3DDevice(m_impl->device.Get(), &ad.AdapterLuid, sizeof(ad.AdapterLuid)))
                    sl.shutdown();   // no DLSS on this GPU: nothing of Streamline stays in the way
                else
                {
                    IDXGISwapChain* proxy = m_impl->swapchain.Get();
                    proxy->AddRef();   // slUpgradeInterface swaps the pointer: this reference goes with it
                    if (sl.upgradeInterface(reinterpret_cast<void**>(&proxy)))
                        m_impl->swapchain.Attach(proxy);
                    else
                    {
                        proxy->Release();
                        sl.shutdown();   // without its present hook DLSS is not run
                    }
                }
            }
        }
        // AMD Anti-Lag 2 on an AMD adapter (its D3D11 driver extension needs no device); the sleep before each frame's input.
        if (adapter && ad.VendorId == 0x1002 && m_impl->antiLag.initD3D11())
            SetLatencyInputPointHook([impl = m_impl] { impl->antiLag.inputPoint(); });
    }
    // Hull/domain shaders are a feature level 11_0 feature: the Displacement pin
    // (Thema 207) tessellates from there on; HE_TESSELLATION=0 is GL's A/B switch.
    {
        const char* tessEnv = std::getenv("HE_TESSELLATION");
        m_impl->m_tessSupported = fl >= D3D_FEATURE_LEVEL_11_0 && !(tessEnv && std::strcmp(tessEnv, "0") == 0);
        HE::setWaterTessellationAvailable(m_impl->m_tessSupported);
        HE_LOG_INFO(RHI, "%s", m_impl->m_tessSupported
            ? "D3D11Renderer: tessellation available (material Displacement pin)"
            : "D3D11Renderer: no tessellation (feature level below 11_0 or HE_TESSELLATION=0), "
              "displacement materials draw untessellated");
    }

    {
        Phase phase("D3D11", "createRTV+createDepth");
        m_impl->createRTV();
        m_impl->createDepth(m_impl->width, m_impl->height);
    }
    {
        Phase phase("D3D11", "prefetchPipelineShaders");
        m_impl->prefetchPipelineShaders();
    }
    {
        Phase phase("D3D11", "createPipeline");
        if (!m_impl->createPipeline())
            HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: scene pipeline creation failed — only clear will work");
    }
    {
        Phase phase("D3D11", "createCube");
        m_impl->createCube();
    }
    {
        // Volumetric fog (Thema 225 step 8): built eagerly, like the sky/decal
        // pipelines — MakeFogVolumeData's `enabled` gate depends on the extractor
        // capability flag being truthful BEFORE the first fog-enabled frame.
        Phase phase("D3D11", "EnsureFogVolumePipelines");
        const bool fogOk = m_impl->EnsureFogVolumePipelines();
        m_impl->m_extractor.setVolumetricFogCapable(fogOk);
        // HE_FOG_VOLUME for graph materials (heFogVolume t34, heApplyFogT): only once
        // Inject/Integrate/Apply + the t34 binding above are real, and before the first
        // material fragment shader ever compiles (fragment()/fragmentClustered() cache
        // by source hash — flipping this after a compile would not invalidate it).
        m_impl->m_matShaderLib.setHlslFogVolume(fogOk);
    }
    // Deferred-path debug/headless knobs, GL's and Metal's: HE_RENDER_PATH=1/
    // deferred forces the path without touching config, HE_DUMP_GBUFFER=1..4
    // seeds a raw G-buffer view (the editor pushes its own view mode every
    // frame, the packaged game never does).
    if (const char* rp = std::getenv("HE_RENDER_PATH"); rp && *rp)
        m_renderPath = (std::string(rp) == "1" || std::string(rp) == "deferred")
            ? HE::RenderPath::Deferred : HE::RenderPath::Forward;
    if (const char* dv = std::getenv("HE_DUMP_GBUFFER"); dv && *dv)
        if (const int n = std::clamp(std::atoi(dv), 0, 4); n > 0)
            m_viewMode = static_cast<HE::ViewMode>(
                static_cast<int>(HE::ViewMode::GBufferBaseColor) + n - 1);
    drainOnThrow.dismiss();
    HE_LOG_INFO(RHI, "%s", "D3D11Renderer: initialized successfully");
}

void D3D11Renderer::Shutdown()
{
    HE_LOG_INFO(RHI, "%s", "D3D11Renderer: shutdown");
    HE::d3dprefetch::drain();   // no prefetch job may outlive the renderer
    SetLatencyInputPointHook({});
    m_impl->antiLag.shutdown();   // the driver extension, before the device goes
    m_impl->meshCache.clear();
    m_impl->resetGpuScene();
    m_impl->materialTexCache.clear(); // override-material textures (ComPtr auto-release)
    m_impl->pendingMatInval.clear();
    m_impl->pendingMeshInval.clear();
    m_impl->pendingMatWarmup.clear();
    // A4: node-graph material resources (m_matShaderLib.clear() is header-inline → safe
    // unguarded; the shader/CB/sampler ComPtrs auto-release).
    m_impl->m_matReady = false;
    m_impl->m_matHlslLogged = false;
    m_impl->m_materialShaders.clear();
    m_impl->m_uiMaterialShaders.clear();
    m_impl->m_uiMatPass.clear();
    m_impl->m_matUICB.Reset();
    m_impl->m_uiBackdrop.Reset();
    m_impl->m_uiBackdropSRV.Reset(); // null: the next snapshot makes both anew
    m_impl->m_matShaderLib.clear();
    m_impl->m_matLightCB.Reset();
    m_impl->m_matObjCB.Reset();
    m_impl->m_matParamCB.Reset();
    m_impl->m_matSampler.Reset();
    m_impl->m_matWeightSampler.Reset();
    m_impl->m_skyEnvSRV.Reset();
    m_impl->m_skyEnvTex.Reset();
    m_impl->m_skyEnvValid = false;
    // Screen-space decals + graph project textures (ComPtr auto-release).
    m_impl->decalTexCache.clear();
    m_impl->graphTexCache.clear();
    m_impl->uiTexCache.clear();
    m_impl->pendingTexInval.clear();
    m_impl->decalVS.Reset(); m_impl->decalPS.Reset(); m_impl->decalGBufPS.Reset(); m_impl->decalCB.Reset();
    m_impl->decalTexSampler.Reset(); m_impl->decalDepthSampler.Reset();
    m_impl->decalRast.Reset(); m_impl->decalNoDepth.Reset(); m_impl->decalBlend.Reset();
    m_impl->decalReady = false;
    m_impl->decalFailed = false;
    // Forward SSR: the trace/blur pipeline, the half-res ping-pong and the
    // reflection pre-pass (its targets hang off the SSAO ones and go with them).
    m_impl->destroySSRTargets();
    m_impl->ssrColorHistSRV.Reset(); m_impl->ssrColorHistTex.Reset();
    m_impl->ssrColorHistValid = false;
    m_impl->ssrTracePS.Reset(); m_impl->ssrBlurPS.Reset();
    m_impl->ssrTraceCB.Reset(); m_impl->ssrBlurCB.Reset();
    m_impl->ssrPointClamp.Reset(); m_impl->ssrLinearClamp.Reset();
    m_impl->ssrReady = false; m_impl->ssrFailed = false;
    m_impl->reflPrepassVS.Reset(); m_impl->reflPrepassPS.Reset();
    m_impl->reflPrepassVSInstanced.Reset(); m_impl->reflPrepassInstIL.Reset();
    m_impl->reflPrepassIL.Reset(); m_impl->reflPrepassCB.Reset();
    m_impl->reflAttrRTV.Reset(); m_impl->reflAttrSRV.Reset(); m_impl->reflAttrTex.Reset();
    m_impl->reflNdcRTV.Reset();  m_impl->reflNdcSRV.Reset();  m_impl->reflNdcTex.Reset();
    m_impl->reflPrepassReady = false; m_impl->reflPrepassFailed = false;
    // TAA: history/velocity targets and the three shaders.
    m_impl->destroyTaaTargets();
    m_impl->taaVelocityVS.Reset(); m_impl->taaVelocityPS.Reset();
    m_impl->taaStaticVelPS.Reset(); m_impl->taaStaticVelCB.Reset();
    m_impl->taaResolvePS.Reset();  m_impl->taaSharpenPS.Reset();
    m_impl->taaVelocityCB.Reset(); m_impl->taaVelocityDSS.Reset();
    m_impl->uiFontAtlases.clear();
    m_impl->uiSampler.Reset();
    m_impl->gpuTimerShutdown();
    m_impl->skyVS.Reset(); m_impl->skyPS.Reset(); m_impl->skyCB.Reset();
    m_impl->skyGeoPS.Reset(); m_impl->skyGeoBlend.Reset();
    m_impl->moonSRV.Reset(); m_impl->moonTex2D.Reset();
    m_impl->noiseSRV.Reset(); m_impl->noiseTex3D.Reset(); m_impl->skyNoiseSampler.Reset();
    m_impl->debugVS.Reset(); m_impl->debugPS.Reset(); m_impl->debugVB.Reset();
    m_impl->debugCB.Reset(); m_impl->debugIL.Reset();
    m_impl->ribbonVB.clear(); m_impl->ribbonIB.clear();
    // GI resources (accel buffers, targets, atlases, pipelines).
    m_impl->destroyGiAccel();
    m_impl->destroyGiTargets();
    m_impl->giGBufVS.Reset(); m_impl->giGBufVSInstanced.Reset(); m_impl->giGBufPS.Reset();
    m_impl->giShadowCS.Reset(); m_impl->giProbeCS.Reset();
    m_impl->giTemporalPS.Reset(); m_impl->giAtrousPS.Reset();
    m_impl->giShadowCB.Reset(); m_impl->giCountCB.Reset(); m_impl->giTemporalCB.Reset();
    m_impl->giAtrousCB.Reset(); m_impl->giProbeCB.Reset();
    m_impl->giLinearClamp.Reset();
    // Volumetric fog (Thema 225 step 8).
    m_impl->destroyFogVolumeTargets();
    m_impl->fogInjectCS.Reset(); m_impl->fogIntegrateCS.Reset(); m_impl->fogApplyPS.Reset();
    m_impl->fogApplyBlendState.Reset();
    m_impl->fogVolCB.Reset(); m_impl->fogLightCB.Reset(); m_impl->fogLinearClamp.Reset();
    m_impl->fogDummyTex3D.Reset(); m_impl->fogDummySRV3D.Reset();
    m_impl->fogPipelinesTried = false; m_impl->fogPipelinesOk = false;
    // GI reflections (Thema 191 step 2).
    m_impl->giReflCS.Reset(); m_impl->giReflBlurPS.Reset(); m_impl->giReflMixPS.Reset();
    m_impl->giReflCB.Reset(); m_impl->giReflBlurCB.Reset(); m_impl->giReflMixCB.Reset();
    m_impl->giReflPipesTried = false;
    m_impl->giReflReady = false;
    m_impl->landscape.shutdown();   // its images and shaders, before the device goes
    m_impl->landscapeFrame = HE::LandscapeRenderFrame{};
    m_impl->landscapeFrameLive = false;
    m_impl->rtv.Reset();
    m_impl->dsv.Reset();
    m_impl->depthSRV.Reset();
    m_impl->depthTex.Reset();
    m_impl->viewportDSV.Reset();
    m_impl->viewportDepthSRV.Reset();
    m_impl->viewportDepth.Reset();
    m_impl->retiredViewportSRVs.clear();
    m_impl->dlssOut.Reset();
    HE::StreamlineDlss::instance().shutdown();   // slShutdown before the swapchain (its proxy) and the device go
    m_impl->swapchain.Reset();
    m_impl->context.Reset();
    m_impl->device.Reset();
}

void D3D11Renderer::DrawScene(int width, int height)
{
    if (!m_world || !m_impl->vs || width <= 0 || height <= 0) return;
    HE_PROFILE_SCOPE_N("DrawScene");
    auto& p = *m_impl;
    ++p.drawSceneSerial;   // matKeyCache: an entry made earlier than this call is not trusted by it
    // The extractor's walk reuse is armed only by RenderRvtPage, for the three layers of one page. If a page left it armed
    // (a layer failed), the first ordinary draw closes it, so no frame ever reuses a walk it did not make.
    if (!p.rvtPagePass) p.m_extractor.endFrame();

    // Drop caches for materials/meshes edited since last frame; they re-resolve this frame.
    p.m_geoPool.tick();   // the pool ranges of meshes dropped last frame go back
    p.processPendingInvalidations();
    // Graph-material shaders queued by WarmupMaterials, built before any draw below can
    // stall on them.
    p.drainMaterialWarmup(m_contentManager, m_renderPath == HE::RenderPath::Deferred);

    // Feed time-of-day so the extractor recomputes the sun/moon direction (otherwise the
    // sky never responds to the time slider). Mirrors OpenGL/Metal.
    p.m_extractor.setDayNight(m_environment);
    // Project shadow settings (SetShadowSettings): a changed resolution
    // re-creates the cascade array here, before any pass of this frame touches
    // it, and the extractor fits its cascades against the size that is
    // actually ALLOCATED — the texel snap must match the texture, or the
    // shadow edges crawl. Mirrors GL/Metal.
    if (p.shadowSizeDirty && p.device)
    {
        p.shadowSize = std::clamp(p.shadowSettings.resolution, 256, 8192);
        p.createShadowArray();
        p.shadowSizeDirty = false;
        HE_LOG_INFO(RHI, "D3D11Renderer: shadow cascades rebuilt at %dx%d (%d cascades, distance %.0f)",
                    p.shadowSize, p.shadowSize, p.shadowSettings.cascadeCount, p.shadowSettings.distance);
    }
    p.m_extractor.setShadowSettings(p.shadowSettings.distance, p.shadowSettings.cascadeCount,
                                    p.shadowSettings.splitLambda, p.shadowSize);
    p.m_extractor.setContentManager(m_contentManager);
    p.m_extractor.extract(*m_world, p.m_renderWorld,
                          static_cast<float>(width) / static_cast<float>(height),
                          &m_editorCamera);
    p.m_reprojOrigin.rebase(p.m_renderWorld.worldOrigin,
        { &p.ssrPrevViewProj, &p.mbPrevViewProj, &p.fogPrevViewProj, &p.giPrevViewProj }, { &p.fogPrevCam });
    // The UI canvas (Entity-UI + WidgetManager widgets) rides in the same
    // RenderWorld — extract() just cleared it. Mirrors GL/Metal; without this
    // call every UI pass below sees an empty list and draws nothing.
    p.m_extractor.extractUI(*m_world, static_cast<float>(width), static_cast<float>(height),
                            p.m_renderWorld);
    // A virtual texture page (RenderRvtPage): the layer's view material replaces every object's own, after the walk, so
    // the three layer views of a page can share one walk. Section lists would override it; terrain has none.
    if (m_editorCamera.rvtMaterial != HE::UUID{})
    {
        p.m_renderWorld.meshMemo.reset();   // The objects no longer say what the walk built: the next walk starts over instead of keeping them.
        for (RenderObject& o : p.m_renderWorld.objects)
        {
            o.materialAssetId = m_editorCamera.rvtMaterial;
            o.sections.clear();
        }
    }

    // ── TAA: this frame's jitter (A2) ───────────────────────────────────────
    // Chosen BEFORE anything builds a matrix, because every rasterising pass of
    // the frame must share one offset. Two view-projections, one rule (GL's):
    // the CLEAN one measures — velocity, the SSR/GI reprojections, the SSAO
    // pre-pass — and the JITTERED one rasterises everything that lands in the
    // image: sky, geometry, decals, transparency, debug lines. Without a TAA
    // frame (see taaFrame) the two are the same matrix.
    if (p.taaFrame)
        p.taaJitter = HE::taaJitter(p.taaFrameIndex++);
    // Both are the reversed-Z raster matrix (near 1, far 0): the sky's rays, culling and the lens flare keep the GL one.
    const glm::mat4 viewProjClean = p.CameraRasterViewProj();
    const glm::mat4 viewProj      = p.taaFrame
        ? HE::taaJitteredViewProj(viewProjClean, p.taaJitter, width, height)
        : viewProjClean;

    // Sky is independent of scene geometry — always draw it here so it renders
    // even when objects/sortedIndices are empty (early returns below).
    {
        ID3D11DeviceContext* skyCtx = p.context.Get();
        // The sky's rays from the camera's rotation alone (HE::SkyViewProj): the translation lost them far from the origin.
        const glm::mat4 skyVPClean = HE::SkyViewProj(p.m_renderWorld.camera.projection, p.m_renderWorld.camera.view);
        const glm::mat4 skyVP = p.taaFrame ? HE::taaJitteredViewProj(skyVPClean, p.taaJitter, width, height) : skyVPClean;
        p.drawSky(skyCtx, glm::inverse(skyVP), p.m_renderWorld.sunDirection, m_environment,
                  p.m_renderWorld.camera.position, p.m_wallTime);
    }

    // ── World-scale landscape (Thema 326): the provider is asked HERE, before the early returns below, and its uploads executed at once.
    // A frame the runtime built has to be executed whether or not the scene has objects: the runtime counts its uploads as done. It is
    // drawn later (opaque pass, after the G-buffer resolve), or right here on the two paths that leave before the pass.
    p.landscapeFrameLive = false;
    if (m_landscapeProvider && !p.landscapeFailed)
    {
        p.landscapeFrame = HE::LandscapeRenderFrame{};
        m_landscapeProvider(glm::dmat4(viewProj), /*zeroToOne=*/true, p.landscapeFrame);   // viewProj is origin-relative, reversed-Z: depth 0..1
        if (p.landscapeFrame.active)
        {
            if (!p.landscape.ready())
            {
                std::string err;
                if (!p.landscape.init(p.device.Get(), &err))
                {
                    HE_LOG_WARN(RHI, "D3D11Renderer: the world-scale landscape is off: %s", err.c_str());
                    p.landscapeFailed = true;
                }
            }
            if (p.landscape.ready())
            {
                p.landscape.upload(p.context.Get(), p.landscapeFrame);
                p.landscapeFrameLive = true;
            }
        }
    }
    // The sun the lit shaders use: the scene's dominant directional light (colour x intensity), else a neutral one.
    auto drawLandscape = [&]()
    {
        if (!p.landscapeFrameLive) return;
        D3D11Landscape::Shading sh;
        sh.noFarImage = m_editorCamera.rvtTileGround;
        sh.sunDir = glm::normalize(p.m_renderWorld.sunDirection);
        sh.ambient = p.m_renderWorld.ambient;
        for (const LightData& l : p.m_renderWorld.lights)
            if (l.type == static_cast<uint8_t>(HE::LightType::Directional)) { sh.sunColor = l.color * l.intensity; break; }
        if (p.landscapeFrame.world && !p.landscapeFrame.world->albedoArrayPath.empty())
        {
            // The texture group's albedo array (the world-UV ground), resolved like a material's texture array; not loaded (yet) = null = flat colours.
            sh.albedoArray = p.resolveGraphTexture(HE::UUID{}, p.landscapeFrame.world->albedoArrayPath, m_contentManager, /*array=*/true);
            // Its normal and mask arrays, the same way; only resolved once the albedo array is there, like GL/Vulkan/Metal.
            if (sh.albedoArray && !p.landscapeFrame.world->normalArrayPath.empty())
                sh.normalArray = p.resolveGraphTexture(HE::UUID{}, p.landscapeFrame.world->normalArrayPath, m_contentManager, /*array=*/true);
            if (sh.albedoArray && !p.landscapeFrame.world->maskArrayPath.empty())
                sh.maskArray = p.resolveGraphTexture(HE::UUID{}, p.landscapeFrame.world->maskArrayPath, m_contentManager, /*array=*/true);
        }
        p.landscape.draw(p.context.Get(), p.landscapeFrame, viewProj, sh);
    };

    // Trails live in their own per-frame band list, not in `objects`, so a scene
    // that has nothing BUT a trail still has something to draw past here. So has a
    // scene with nothing but a tile landscape that is drawn with its material: that
    // draw needs the scene pass (its lighting block, its shadow maps).
    const bool groundNeedsPass = p.landscapeFrameLive && p.m_matReady && m_contentManager && p.landscapeFrame.materialId != HE::UUID{};
    if (p.m_renderWorld.objects.empty() && p.m_renderWorld.ribbonBatches.empty() && !groundNeedsPass) { drawLandscape(); return; }

    const uint64_t walk = p.m_extractor.fullExtractCount();
    {
        HE_PROFILE_SCOPE_N("RefineBounds");
        p.m_frameCull.refine(p.m_renderWorld, walk, [&](const RenderObject& obj) -> const HE::AABB*
        {
            const GpuMesh* mesh = p.resolveMesh(obj.meshAssetId, m_contentManager);
            return mesh ? &mesh->localBounds : nullptr;
        });
    }
    if (p.m_extractor.incremental()) p.uploadGpuScene(m_contentManager);   // HE_EXTRACT_INCREMENTAL=0: the path before step 4
    // PBR scalars per object, per material slot and per skinned object, each from
    // its own material (+ the Translucent clamp) — what GL/Metal's per-draw
    // ResolveMaterialParams gives them, in time for partitionByOpacity.
    {
        HE_PROFILE_SCOPE_N("MaterialScalars");
        HE::resolveWorldMaterialScalars(p.m_renderWorld, m_contentManager);
    }

    // GI acceleration structures: refresh the BLAS cache + per-frame instance
    // array right after extraction (UNCULLED — off-screen casters still occlude),
    // mirroring GL's UpdateGiAccel placement. No-op when GI is off.
    p.updateGiAccel(m_contentManager, p.m_renderWorld);

    // HE_GPU_CULL=1: the bucketed static meshes are culled by one dispatch here (before every camera pass) and drawn by indirect
    // draws in the scene / G-buffer and SSAO pre-passes; the CPU then culls past the prefix and only what no bucket takes.
    // With the cluster LOD (step 46) the cut replaces LODSystem's levels for the meshes whose DAG this frame draws.
    p.m_cluWanted = ClusterLodWanted(); p.m_cluErrPx = ClusterErrorPx(); p.m_cluSceneW = width; p.m_cluSceneH = height;
    const bool camDeferred = m_renderPath == HE::RenderPath::Deferred && p.deferredReady && p.hdrRTV && p.m_matReady;
    const bool camGpu = p.planCameraGpu(m_contentManager, GpuCullWanted(), camDeferred, viewProjClean, viewProj);
    HE::clusterLodActive().store(camGpu && camDeferred && p.m_cluWanted && !p.m_cluFailed, std::memory_order_relaxed);
    if (camGpu)
        p.m_frameCull.cullPast(p.m_culler, p.m_renderWorld, walk, p.m_renderWorld.camera.projection * p.m_renderWorld.camera.view,
                               p.m_visible, p.m_renderWorld.meshObjectCount, &p.m_cameraGpu.b.cpuPrefix);
    else
        p.m_frameCull.cull(p.m_culler, p.m_renderWorld, walk, p.m_renderWorld.camera.projection * p.m_renderWorld.camera.view, p.m_visible);
    {
        HE_PROFILE_SCOPE_N("SortObjects");
        p.m_sorter.sort(p.m_renderWorld, p.m_visible, p.m_sortedIndices);
    }
    p.counters.total   = static_cast<uint32_t>(p.m_renderWorld.objects.size());
    p.counters.visible = static_cast<uint32_t>(p.m_sortedIndices.size());   // with the GPU route: what the CPU culled, the buckets' share is the GPU's
    if (p.m_sortedIndices.empty() && p.m_renderWorld.ribbonBatches.empty() && !groundNeedsPass && !camGpu) { drawLandscape(); return; }
    p.planSkinClusters(m_contentManager, viewProjClean);   // the skinned meshes' cut, drawn by the skinned pass below

    if (p.m_renderGraph.empty())
    {
        auto shadow = std::make_unique<ShadowPass>();
        shadow->setRecordDraws(false);   // the depth views are built by prepareShadowViews; the recorded set is not read
        p.m_renderGraph.addPass(std::move(shadow));
        auto geometry = std::make_unique<GeometryPass>();
        geometry->setInstanceSpans(RenderSorter::instanceSpansEnabled());   // read in place, see InstanceRun
        p.m_renderGraph.addPass(std::move(geometry));
    }

    const glm::mat4 camView   = p.m_renderWorld.camera.view;
    const glm::mat4 camProj   = p.m_renderWorld.camera.projection;
    const bool      shadows   = p.m_renderWorld.shadow.enabled && p.shadowSRV && p.depthVS;

    // ── Cascaded shadow-map frame constants (mirrors GL's shadowFrame) ─────
    // The extractor's cascade matrices are GL clip (z∈[-1,1]); kD3DClipFix
    // remaps them to D3D's [0,1] depth — the SAME fix the old single map got.
    // The planar camera forward (−Z of camera-to-world) MUST match the planar
    // splits the cascades were fit with; unused tail cascades get identity
    // (never sampled — the shader clamps the pick to the count) and a far
    // split of 1e9 so the pick never lands on them.
    const ShadowData& csm = p.m_renderWorld.shadow;
    const int nCascades  = std::clamp(csm.cascadeCount, 0, D3D11RendererImpl::kCsmCascades);
    glm::mat4 cascadeClip[D3D11RendererImpl::kCsmCascades];
    for (int c = 0; c < D3D11RendererImpl::kCsmCascades; ++c)
        cascadeClip[c] = c < nCascades ? HE::kD3DClipFix * csm.cascadeViewProj[c] : glm::mat4(1.0f);
    const glm::vec4 cascadeSplits(
        nCascades > 0 ? csm.cascadeSplit[0] : 1e9f,
        nCascades > 1 ? csm.cascadeSplit[1] : 1e9f,
        nCascades > 2 ? csm.cascadeSplit[2] : 1e9f,
        static_cast<float>(nCascades));
    const glm::vec3 camFwd =
        -glm::normalize(glm::vec3(glm::inverse(p.m_renderWorld.camera.view)[2]));

    // ── Local (point/spot) shadow atlas frame constants ─────────────────────
    // Independent of the CSM: night scenes with only shadow-casting point
    // lights still get their atlas. Per-layer light view-projs get the same
    // clip fix as the cascades; unused layers stay identity (never sampled —
    // lightParams.y gates on the extractor's layer assignment).
    const int nLocalLayers =
        std::clamp(csm.localLayerCount, 0, D3D11RendererImpl::kLocalShadowLayers);
    const bool localShadows = nLocalLayers > 0 && p.localShadowSRV && p.depthVS;
    glm::mat4 localClip[D3D11RendererImpl::kLocalShadowLayers];
    for (int v = 0; v < D3D11RendererImpl::kLocalShadowLayers; ++v)
        localClip[v] = v < nLocalLayers ? HE::kD3DClipFix * csm.localViewProj[v] : glm::mat4(1.0f);

    ID3D11DeviceContext* ctx = p.context.Get();
    ctx->IASetInputLayout(p.inputLayout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(p.vs.Get(), nullptr, 0);
    ctx->PSSetShader(p.ps.Get(), nullptr, 0);
    ctx->OMSetDepthStencilState(p.depthState.Get(), 0);
    ctx->RSSetState(p.rasterState.Get());
    ctx->PSSetSamplers(0, 1, p.sampler.GetAddressOf());

    // ── Clustered lighting (plan P7 on the forward path) ─────────────────────
    // Point/spot lights leave the 8-light window and go into per-cluster lists
    // (HE::BuildClusterLights); the window then carries directional lights
    // only. Built once per frame — the light set and camera do not change
    // between the two fillPerFrame calls below; only the GI-mask channel lane
    // depends on the GI decision, and that is re-derived in the refill.
    // The build outlives the lambda: fillMatLight copies its gate/grid into the
    // graph materials' HeLighting (they read the raw twins at t24..t26), and
    // fillPerFrame always runs right before it with the same GI flag.
    const bool clustered = p.forwardClustered && p.clusterLightSRV
                        && !p.m_renderWorld.lights.empty();
    const bool matClustered = clustered && p.m_matReady && p.matClustered();
    HE::ClusterLightBuild frameClusters;
    auto uploadClusters = [&](bool giActive)
    {
        frameClusters = HE::BuildClusterLights(p.m_renderWorld, localShadows, giActive && p.giLocalMaskSRV);
        const HE::ClusterLightBuild& cb = frameClusters;
        if (cb.droppedLights > 0 && !p.clusterCapWarned)
        {
            p.clusterCapWarned = true;
            HE_LOG_WARN(RHI, "D3D11Renderer: %d point/spot light(s) exceed the cluster caps "
                             "(%d lights / %d indices) and are not lit",
                        cb.droppedLights, HE::kMaxClusteredLights, HE::kMaxClusterIndices);
        }
        auto upload = [&](ID3D11Buffer* sb, const void* data, size_t bytes)
        {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(sb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
            {
                std::memcpy(m.pData, data, bytes);
                ctx->Unmap(sb, 0);
            }
        };
        upload(p.clusterLightSB.Get(), cb.lights.data(),  cb.lights.size()  * sizeof(glm::vec4));
        upload(p.clusterGridSB.Get(),  cb.grid.data(),    cb.grid.size()    * sizeof(glm::uvec2));
        upload(p.clusterIdxSB.Get(),   cb.indices.data(), cb.indices.size() * sizeof(uint32_t));
        ID3D11ShaderResourceView* srvs[3] = {
            p.clusterLightSRV.Get(), p.clusterGridSRV.Get(), p.clusterIdxSRV.Get() };
        ctx->PSSetShaderResources(18, 3, srvs);
        // Graph materials (Thema 117): the same lists into the raw twins on
        // t24..t26, which fragmentClustered reads as ByteAddressBuffers.
        if (matClustered)
        {
            upload(p.clusterLightRaw.Get(), cb.lights.data(),  cb.lights.size()  * sizeof(glm::vec4));
            upload(p.clusterGridRaw.Get(),  cb.grid.data(),    cb.grid.size()    * sizeof(glm::uvec2));
            upload(p.clusterIdxRaw.Get(),   cb.indices.data(), cb.indices.size() * sizeof(uint32_t));
            ID3D11ShaderResourceView* raw[3] = {
                p.clusterLightRawSRV.Get(), p.clusterGridRawSRV.Get(), p.clusterIdxRawSRV.Get() };
            HE::d3d11mat::BindClusterLists(ctx, raw);
        }
        return std::pair<glm::vec4, glm::vec4>(cb.params, cb.camFwd);
    };

    // ── Per-frame constants (camera + up to 8 lights) ───────────────────────
    // A lambda because the GI/SSAO decision is only known inside the backbuffer
    // pass — the CB is refilled there with the final giActive/aoActive flags.
    auto fillPerFrame = [&](bool giActive, bool aoActive, bool ssrActive = false)
    {
        PerFrameCB f{};
        f.cameraPos     = glm::vec4(p.m_renderWorld.camera.position, 1.0f);
        if (clustered)
        {
            const HE::DirectionalLightWindow w = HE::BuildDirectionalLightWindow(p.m_renderWorld);
            f.lightCount = glm::ivec4(w.count, 0, 0, 0);
            for (int i = 0; i < w.count; ++i)
            {
                f.lightPos[i]    = w.pos[i];
                f.lightDir[i]    = w.dir[i];
                f.lightColor[i]  = w.color[i];
                f.lightParams[i] = w.params[i];
            }
            const auto clusterConsts = uploadClusters(giActive);
            f.clusterParams = clusterConsts.first;
            f.clusterCamFwd = clusterConsts.second;
        }
        else
        {
            const int count = std::min(static_cast<int>(p.m_renderWorld.lights.size()), 8);
            f.lightCount    = glm::ivec4(count, 0, 0, 0);
            for (int i = 0; i < count; ++i)
            {
                const LightData& l = p.m_renderWorld.lights[i];
                f.lightPos[i]    = glm::vec4(l.position,  static_cast<float>(l.type));
                f.lightDir[i]    = glm::vec4(l.direction, l.spotAngleCos);
                f.lightColor[i]  = glm::vec4(l.color,     l.intensity);
                // y = the light's base layer in the local shadow atlas, -1 = no
                // local shadow (built-in convention, same as Metal/GL).
                f.lightParams[i] = glm::vec4(l.range,
                                             localShadows ? static_cast<float>(l.shadowLayer) : -1.0f,
                                             0.0f, 0.0f);
            }
            // clusterParams stays zero → the shader's window loop lights everything.
        }
        for (int c = 0; c < D3D11RendererImpl::kCsmCascades; ++c) f.cascadeVP[c] = cascadeClip[c];
        for (int v = 0; v < D3D11RendererImpl::kLocalShadowLayers; ++v) f.localShadowVP[v] = localClip[v];
        f.localShadowParams = glm::vec4(1.0f / static_cast<float>(D3D11RendererImpl::kLocalShadowSize),
                                        localShadows ? 1.0f : 0.0f, 0.0f, 0.0f);
        f.cascadeSplits = cascadeSplits;
        f.cameraFwd     = glm::vec4(camFwd, 1.0f / static_cast<float>(std::max(p.shadowSize, 1)));
        f.shadowBias    = glm::vec4(p.shadowSettings.slopeBias, p.shadowSettings.minBias, 0.0f, 0.0f);
        f.shadowEnabled = glm::ivec4(shadows ? 1 : 0, p.debugShadowCascades ? 1 : 0,
                                     UnlitViewActive() ? 1 : 0, 0);
        f.sunDir = glm::vec4(p.m_renderWorld.sunDirection, 0.0f);
        // Volumetric fog owns the opaque fog this frame (Thema 225 step 8) — the
        // full-screen Apply pass fogs the finished opaque scene + sky instead, and
        // double-applying the old analytic term on top would fog twice.
        f.fog    = glm::vec4(p.m_fogFrameActive ? 0.0f : m_environment.fogDensity,
                             m_environment.fogHeightFalloff, 0, 0);
        f.viewport = glm::vec4(float(width), float(height), aoActive ? 1.0f : 0.0f, 0.0f);
        f.giParams     = glm::vec4(giActive ? 1.0f : 0.0f, p.giIndirectIntensity, 0.0f, p.texBias);   // w: albedo mip bias (FSR 1)
        f.ambient      = glm::vec4(p.m_renderWorld.ambient, 0.0f); // GI-branch floor only
        f.giGridOrigin = glm::vec4(p.giGridOrigin, p.giProbeSpacing);
        f.giGridCounts = glm::vec4(glm::vec3(p.giGridCounts), float(p.giProbesPerRow));
        // x is the gate the built-in scene shader's reflection cascade tests;
        // the roughness fade happens there, with the exact shading roughness,
        // because the half-res pre-pass carries none.
        f.ssrParams    = glm::vec4(ssrActive ? 1.0f : 0.0f, p.ssrIntensity,
                                   p.ssrMaxRoughness, 0.0f);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(p.perFrameCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            std::memcpy(m.pData, &f, sizeof(f));
            ctx->Unmap(p.perFrameCB.Get(), 0);
        }
        ctx->VSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
        ctx->PSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
    };
    fillPerFrame(false, p.ssaoEnabled && p.ssaoReady);

    // A4: fill the shared HeLighting CB — identical for every graph-material draw this
    // frame (bound at b0 PS + b8 WPO VS in the material draw path). A lambda because
    // giParams.z is only known after the GI passes ran (refilled in the backbuffer
    // branch). Now fills the FULL v2 light window from the dominant directional light
    // (was sun-only sky values before — graph materials never saw point/spot lights
    // on D3D11 and stayed sun-lit at night). `aoActive`: this frame's SSAO result
    // is the AO SRV the material draw puts on t16 — the built-in shader's own
    // gate (fillPerFrame's), a parameter because that SRV only exists after
    // the passes below ran. `frameMatLight` keeps the last upload: the deferred
    // resolve starts from exactly this fill (Thema 150).
    HE::MaterialShaderLibrary::Lighting frameMatLight{};
    auto fillMatLight = [&](bool giActive, bool aoActive)
    {
        if (!(p.m_matReady && p.m_matLightCB)) return;
        HE::MaterialShaderLibrary::Lighting lit{};
        glm::vec3 matSunDir, matSunColor;
        p.m_renderWorld.dominantDirectionalLight(matSunDir, matSunColor);
        lit.sunDir[0] = matSunDir.x;
        lit.sunDir[1] = matSunDir.y;
        lit.sunDir[2] = matSunDir.z;
        // Engine seconds for the node graph's Time input (HE_SKY_TIME pins it for deterministic
        // headless captures, mirroring the sky clock + GL/D3D12/Vulkan exactly).
        static const char* s_timeOv = std::getenv("HE_SKY_TIME");
        lit.sunDir[3] = (s_timeOv && *s_timeOv)
            ? static_cast<float>(std::atof(s_timeOv))
            : static_cast<float>(SDL_GetTicks()) / 1000.0f;
        lit.sunColor[0] = matSunColor.r; lit.sunColor[1] = matSunColor.g; lit.sunColor[2] = matSunColor.b;
        lit.ambient[0] = p.m_renderWorld.ambient.r;
        lit.ambient[1] = p.m_renderWorld.ambient.g;
        lit.ambient[2] = p.m_renderWorld.ambient.b;
        lit.camPos[0] = p.m_renderWorld.camera.position.x;
        lit.camPos[1] = p.m_renderWorld.camera.position.y;
        lit.camPos[2] = p.m_renderWorld.camera.position.z;
        // Full light window for heLitP() — same first-8 order as the built-in
        // shaders. Shared fill (HE::FillMaterialLightWindow); with the local
        // (point/spot) atlas rendered this frame, lightParams[i].y carries the
        // light's base layer + 1 (0 = "casts no local shadow").
        HE::FillMaterialLightWindow(p.m_renderWorld, lit, /*localShadowsActive=*/localShadows);
        // Clustered heLitP gate (Thema 117): the window above stays FULL —
        // baked pak blobs and the window fallback read this same CB — and the
        // clustered variant skips its point/spot slots itself. `matClustered`
        // means the raw twins were filled and bound on t24..t26 by the
        // fillPerFrame that ran right before; giParams.xy (the viewport the
        // cell pick divides by) is set below.
        if (matClustered)
            HE::FillMaterialClusterParams(frameClusters, lit);
        HE::FillMaterialWind(m_environment, lit); // Wind / Wind Sway nodes, next to Time
        HE::FillMaterialWeather(m_environment, lit); // Weather node + the generic wet/snow response
        HE::FillMaterialWater(GetWaterRipples(), lit); // Water Ripple node: the rings the physics raised
        // Local atlas view-projs for heLocalShadowFactor (heLocalShadow,
        // preamble binding 13 → t13/s13, bound in the scene pass). Same
        // pre-baked conventions as csmVP below (uvFlipY * kD3DClipFix), so the
        // shared preamble stays convention-free.
        if (localShadows)
        {
            glm::mat4 lsFlipY(1.0f);
            lsFlipY[1][1] = -1.0f;
            for (int v = 0; v < nLocalLayers; ++v)
            {
                const glm::mat4 m = lsFlipY * localClip[v];
                std::memcpy(lit.localShadowVP[v], &m[0][0], 16 * sizeof(float));
            }
        }
        lit.giParams[0] = static_cast<float>(width);
        lit.giParams[1] = static_cast<float>(height);
        lit.giParams[2] = giActive ? 1.0f : 0.0f;
        lit.giParams[3] = p.texBias;   // graph materials' texture reads (HE_TEX_BIAS), FSR 1 frames only
        // GI reflections (Thema 191 step 2): the gate rises only when
        // runGiReflections produced this frame's result (reset in
        // updateGiAccel), so heGIReflFwd (t32, BindGIReflFwd) is never sampled
        // stale. Unlike lit.ssr below, this is set HERE in the shared fill —
        // every graph draw gets it (drawDC's forward path, the deferred-
        // forward replay, AND the resolve's own copy), not just the resolve.
        if (p.giReflReady)
        {
            lit.giRefl[0] = p.giReflIntensity;
            lit.giRefl[1] = p.giReflMaxRoughness;
            lit.giRefl[2] = 1.0f;
            lit.giRefl[3] = 0.0f;
        }
        // DDGI probe field for heLitP (Lighting v2.5): the built-in shader's
        // grid; the gate rises with the same giShadingActive, and the material
        // draw puts the atlases on t17/t18 exactly then (BindDDGIAtlases).
        HE::FillMaterialGIProbe(lit, p.giGridOrigin, p.giProbeSpacing, p.giGridCounts,
                                p.giProbesPerRow, p.giIndirectIntensity,
                                giActive && p.giIrrSRV && p.giVisSRV);
        // CSM fallback for graph materials (Lighting v2.2): only meaningful
        // when the GI masks are absent this frame — heLitP's directional
        // lights then sample the SAME cascade array as the built-in shader
        // (heCsm, preamble binding 12 → t12/s12, bound in the scene pass).
        // D3D's [0,1] depth remap AND the shadow map's top-left UV origin are
        // pre-baked into the matrices (uvFlipY * kD3DClipFix — exactly Metal's
        // fill, which shares both conventions), so the shared preamble's
        // heCsmShadow() stays convention-free (uv = p.xy*0.5+0.5, z in [0,1]).
        if (!giActive && shadows)
        {
            glm::mat4 uvFlipY(1.0f);
            uvFlipY[1][1] = -1.0f;
            for (int c = 0; c < nCascades; ++c)
            {
                const glm::mat4 m = uvFlipY * cascadeClip[c];
                std::memcpy(lit.csmVP[c], &m[0][0], 16 * sizeof(float));
            }
            lit.csmSplits[0] = cascadeSplits.x;
            lit.csmSplits[1] = cascadeSplits.y;
            lit.csmSplits[2] = cascadeSplits.z;
            lit.csmSplits[3] = cascadeSplits.w;
            lit.camFwd[0] = camFwd.x;
            lit.camFwd[1] = camFwd.y;
            lit.camFwd[2] = camFwd.z;
            lit.shadowBias[0] = p.shadowSettings.slopeBias;
            lit.shadowBias[1] = p.shadowSettings.minBias;
        }
        // lit.ssr stays 0, and that is NOT an oversight: the built-in
        // scene shader gets the forward reflection cascade (uSSRParams above),
        // forward graph materials do not (docs/ssr-cross-backend-plan.md C5).
        // The preamble is pinned now (heSSRFwd → t31/s8), but no material draw
        // binds t31, so the gate would sample nothing. The deferred resolve
        // sets it in its OWN copy of this block and binds t31 (Thema 150 S5).
        //
        // Height fog + the two image gates, the GL/Metal/Vulkan fill (Thema
        // 126; lit.fog stayed all-zero here before, so graph materials had no
        // sky ambient, no specular IBL, no SSAO and no fog). z: the baked sky
        // cube exists — the material draw binds it on t15 exactly then. w: the
        // material draw puts this frame's AO on t16 (BindSkyEnvAndAO).
        const bool skyEnvBound = p.m_skyEnvValid;
        lit.fog[0] = m_environment.fogDensity;
        lit.fog[1] = m_environment.fogHeightFalloff;
        lit.fog[2] = skyEnvBound ? 1.0f : 0.0f;
        lit.fog[3] = aoActive    ? 1.0f : 0.0f;
        // Viewport view mode (v3.2): Unlit/Wireframe hand heLitP's base colour
        // back untouched — graph materials, the deferred resolve (rl copies
        // frameMatLight) and the forward replay all read this. Mirrors GL/Metal.
        lit.viewMode[0] = UnlitViewActive() ? 1.0f : 0.0f;
        lit.viewMode[1] = m_viewMode == HE::ViewMode::RvtDebug ? 1.0f : 0.0f;   // RVT debug view (RvtLookup.h)
        // Volumetric fog (v3.6, Thema 225 step 8): fogVol.x gates the opaque heApplyFog
        // (Apply owns it instead) and heApplyFogT (translucent graph materials read the
        // volume themselves — they sit behind the Apply pass). Valid exactly for the
        // frames RenderFogVolume ran this draw loop's lighting for (p.m_fogFrameActive).
        if (p.m_fogFrameActive)
        {
            lit.fogVol[0] = 1.0f;
            lit.fogVol[1] = p.m_fogFrame.distance;
            lit.fogVol[2] = p.m_fogFrame.sliceC;
            lit.fogVol[3] = 1.0f;
            lit.fogVolGrid[0] = static_cast<float>(p.m_fogFrame.grid.x);
            lit.fogVolGrid[1] = static_cast<float>(p.m_fogFrame.grid.y);
            lit.fogVolGrid[2] = static_cast<float>(p.m_fogFrame.grid.z);
            std::memcpy(lit.fogViewProj, &p.m_fogViewProj[0][0], 16 * sizeof(float));
        }
        frameMatLight = lit;
        D3D11_MAPPED_SUBRESOURCE lm{};
        if (SUCCEEDED(ctx->Map(p.m_matLightCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &lm)))
        {
            std::memcpy(lm.pData, &lit, sizeof(lit));
            ctx->Unmap(p.m_matLightCB.Get(), 0);
        }
    };
    // The sky cube first: fillMatLight reads m_skyEnvValid, and every graph
    // material of the frame samples what this uploads.
    if (p.m_matReady)
        p.updateSkyEnvCube(ctx, p.m_renderWorld.sunDirection);
    // (Volumetric fog Inject/Integrate runs inside the scene body, after the shadow pass —
    // see the call above the final fillPerFrame.)
    fillMatLight(false, false);

    const UINT stride = 8 * sizeof(float);
    const UINT offset = 0;

    // `noShadow` is the inverted DrawCall::receivesShadow (1 = ignore shadows).
    // Defaulted so the depth-only shadow pass, which shades nothing, can keep
    // calling this unchanged.
    auto uploadObject = [&](const glm::mat4& mvp, const glm::mat4& model,
                            const glm::vec3& baseColor, float hasTex,
                            float metallic, float roughness, float opacity = 1.0f,
                            float noShadow = 0.0f)
    {
        PerObjectCB o{};
        o.mvp   = mvp; o.model = model;
        o.color = glm::vec4(baseColor, hasTex);
        o.pbr   = glm::vec4(metallic, roughness, opacity, noShadow);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(p.perObjectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            std::memcpy(mapped.pData, &o, sizeof(o));
            ctx->Unmap(p.perObjectCB.Get(), 0);
        }
        ctx->VSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
    };

    p.m_renderGraph.execute(p.m_renderWorld, p.m_sortedIndices,
        [&](const RenderPass&, const RenderPassIO& io, const CommandBuffer& cmds)
    {
        // ── Shadow pass: cascaded depth maps from the light's POV ────────────
        // One depth render per cascade into its own array slice. Each cascade
        // re-culls the casters against ITS light frustum (not the camera and
        // not the graph's whole-scene ShadowPass set, which is culled against
        // the legacy single-map frustum): an off-screen object still casts
        // into the visible scene while it sits inside the cascade coverage.
        // Mirrors GL's renderDepthLayer / Metal's encodeDepthLayer.
        if (io.output.id == kShadowMapTarget)
        {
            D3D11RendererImpl::GpuPassScope _shadowTimer(&p, "Shadow");
            // CSM needs a directional light; the local (point/spot) atlas is
            // independent of it — night scenes with only shadow-casting point
            // lights still render their atlas (mirrors Metal/GL).
            if (!shadows && !localShadows) return;
            // Save the active render target so we can restore it after the shadow pass.
            ComPtr<ID3D11RenderTargetView> savedRTV;
            ComPtr<ID3D11DepthStencilView> savedDSV;
            ctx->OMGetRenderTargets(1, savedRTV.GetAddressOf(), savedDSV.GetAddressOf());

            // Unbind the shadow SRVs wherever last frame left them (t1 built-in
            // cascades, t17 built-in local atlas, t12/t13 graph-material heCsm/
            // heLocalShadow) so the arrays can be bound as depth targets
            // without the runtime's implicit unbind.
            ID3D11ShaderResourceView* nullSrv = nullptr;
            ctx->PSSetShaderResources(1, 1, &nullSrv);
            ctx->PSSetShaderResources(12, 1, &nullSrv);
            ctx->PSSetShaderResources(13, 1, &nullSrv);
            ctx->PSSetShaderResources(17, 1, &nullSrv);
            ID3D11RenderTargetView* noRTV = nullptr;
            // The depth pass's state; again after a shadowBlit, which leaves its own.
            auto depthPassState = [&]
            {
                ctx->VSSetShader(p.depthVS.Get(), nullptr, 0);
                ctx->PSSetShader(nullptr, nullptr, 0);
                ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());   // b0 is the scene's per-object block
                if (p.shadowRasterState) ctx->RSSetState(p.shadowRasterState.Get());
                ctx->OMSetDepthStencilState(p.shadowDepthState.Get(), 0);   // standard depth (LESS, cleared to 1), not the camera's reversed-Z
            };
            depthPassState();

            // Depth-only render of every shadow caster into one array slice,
            // shared by the CSM cascades and the local (point/spot) views.
            // Cull + sort against the view's light frustum into scratch
            // buffers; the sort groups draws by mesh so the resolve stays
            // memoised. batchDepthCasters keeps castsShadow objects only and
            // drops `skipEntity`'s geometry: the entity the local light itself
            // sits on (a light authored onto a mesh entity would otherwise
            // render that mesh at z≈0 into its own map and shadow itself out);
            // kNoOwnerEntity (every cascade) skips nothing. A run of more than
            // one caster of the same mesh is ONE instanced draw (VSDepthInstanced
            // over instanceSB, {clip * model, model} per caster — VSDepth's own
            // product); a run of one, or a run the buffer cannot take, stays on
            // the per-caster draw. Mirrors GL's renderDepthLayer / Metal's
            // encodeDepthLayer.
            // Every view (the cascades, then the local layers) is culled, sorted by mesh and cut
            // into runs before the first is drawn, side by side on the workers (FrameCull::
            // prepareShadowViews); the D3D calls stay on this thread, view after view.
            const int cascades = shadows ? std::clamp(csm.cascadeCount, 1, D3D11RendererImpl::kCsmCascades) : 0;
            const int nLocal   = localShadows ? nLocalLayers : 0;
            // Step 15: the sun's cascades are kept from frame to frame, only what moved into them or changed under them is drawn
            // again (ShadowPageCache, docs/gpu-driven-step15-shadow-cache-2026-12-13.md; the CPU path's scheme: plants are mesh
            // objects, tracked with the rest). HE_SHADOW_CACHE=0: all of them, always.
            static const bool cacheWanted = [] { const char* e = std::getenv("HE_SHADOW_CACHE"); return !(e && *e == '0'); }();
            const bool cacheOn = cacheWanted && cascades > 0 && p.shadowStaticTex;
            if (!cacheOn) p.shadowCache.reset();
            else
            {
                HE_PROFILE_SCOPE_N("D3D11::ShadowCache");
                uint64_t epoch = 1469598103934665603ull;
                auto fold = [&epoch](uint64_t v) { epoch = (epoch ^ v) * 1099511628211ull; };
                fold(static_cast<uint64_t>(p.shadowSize)); fold(reinterpret_cast<uintptr_t>(p.shadowTex.Get())); fold(p.shadowCacheEpoch);
                fold(reinterpret_cast<uintptr_t>(m_world)); fold(p.m_shadowGpu.clu.shortfalls);
                if (m_contentManager) fold(m_contentManager->contentEpoch());   // files appeared: a mesh or texture missing so far may resolve now
                p.shadowCache.begin(csm, p.shadowSize, epoch, p.m_renderWorld.worldOrigin);
                p.shadowCache.trackObjects(p.m_renderWorld, m_contentManager);
                const glm::vec3 cam = p.m_renderWorld.camera.position;
                const bool moved = p.shadowCache.cameraMoved(cam, p.shadowCacheCam);   // a floating-origin shift is no move
                p.shadowCacheCam = cam;
                // The tile landscape's ground is a moving caster (its patch levels follow the camera): the final maps draw it whole
                // whenever the camera moved or a tile arrived.
                if (HE::landscapeD3dPassesOn() && m_landscapeProvider && !p.landscapeFailed && p.landscape.ready())
                {
                    const D3D11Landscape::Stats& ls = p.landscape.stats();
                    const uint64_t tiles = ls.uploads + ls.tableUpdates * 7919u + ls.generations * 104729u;
                    if (moved || tiles != p.shadowCacheTiles) { HE::AABB everywhere; p.shadowCache.mark(everywhere, /*staticToo=*/false); }
                    p.shadowCacheTiles = tiles;
                }
                if (!p.m_cluChanged.empty())   // streamed cluster pages came or went: the shape these meshes cast changed
                {
                    for (const RenderObject& o : p.m_renderWorld.objects)
                        if (o.castsShadow && p.m_cluChanged.count(o.meshAssetId)) p.shadowCache.mark(o.worldBounds, /*staticToo=*/true);
                    p.m_cluChanged.clear();
                }
                p.shadowCache.finish();
                // The kept maps follow their cascades by whole texels, through the scratch layer.
                for (int c = 0; c < p.shadowCache.cascades(); ++c)
                {
                    HE::ShadowPageCache::Move mv;
                    if (!p.shadowCache.keptMove(c, /*yUp=*/false, mv)) continue;
                    const HE::ShadowPageCache::Rect to{ mv.dx, mv.dy, mv.dx + mv.w, mv.dy + mv.h };
                    for (const bool isStatic : { true, false })
                    {
                        if (!isStatic && p.shadowCache.cascade(c).full) continue;   // drawn whole: nothing to keep
                        p.shadowBlit(ctx, p.shadowScratchDSV.Get(), (isStatic ? p.shadowStaticSRV : p.shadowSRV).Get(), c,
                                     to, mv.sx - mv.dx, mv.sy - mv.dy);
                        p.shadowBlit(ctx, (isStatic ? p.shadowStaticDSV : p.shadowDSV)[c].Get(), p.shadowScratchSRV.Get(), 0,
                                     to, 0, 0);
                    }
                }
                depthPassState();
                static const bool log = std::getenv("HE_SHADOW_CACHE_LOG") != nullptr;
                static uint64_t frames = 0;
                if (log && (frames++ % 60 == 0 || p.shadowCache.pagesDrawn() > 0))
                    HE_LOG_INFO(RHI, "D3D11Renderer: shadow cache frame %llu: %u pages drawn, shift %d,%d",
                                static_cast<unsigned long long>(frames), p.shadowCache.pagesDrawn(),
                                p.shadowCache.cascade(0).shiftX, p.shadowCache.cascade(0).shiftY);
            }
            // The views: per cascade the whole layer, or a kept cascade's passes (1: its static casters into shadowStaticTex,
            // 2: that copied in, then its moving casters over it), each over the whole layer or one rect; then the local layers.
            const int sunSize = p.shadowSize, localSize = D3D11RendererImpl::kLocalShadowSize;
            auto& kinds = p.shadowKinds;
            kinds.clear();
            for (int c = 0; c < cascades; ++c)
            {
                if (!cacheOn) { kinds.push_back({ c, 0, HE::ShadowPageCache::Rect{ 0, 0, sunSize, sunSize }, false }); continue; }
                p.shadowCache.forEachView(c, /*yUp=*/false, [&](int pass, const HE::ShadowPageCache::Rect& r, bool whole)
                                          { kinds.push_back({ c, pass, r, !whole }); });
            }
            const size_t nCsmViews = kinds.size();
            for (int l = 0; l < nLocal; ++l) kinds.push_back({ l, 0, HE::ShadowPageCache::Rect{ 0, 0, localSize, localSize }, false });
            const size_t nViews = kinds.size();
            if (p.shadowViews.size() < nViews) p.shadowViews.resize(nViews);
            p.m_shadowViewTexels.assign(nViews, 0.0f);
            for (size_t v = 0; v < nViews; ++v)
            {
                ShadowViewCpu& sv = p.shadowViews[v];
                const D3D11RendererImpl::ShadowViewKind& kd = kinds[v];
                const bool csmView = v < nCsmViews;
                sv.viewProj = csmView ? csm.cascadeViewProj[kd.layer] : csm.localViewProj[kd.layer];
                if (csmView) p.m_shadowViewTexels[v] = HE::cascadeTexelsPerUnit(csm.cascadeViewProj[kd.layer], p.shadowSize);
                if (kd.keep)   // one rect of a kept cascade: culled and drawn narrowed to it
                    sv.viewProj = HE::ShadowPageCache::cropViewProj(sv.viewProj, sunSize, kd.r);
                sv.skip    = csmView ? kNoOwnerEntity : csm.localOwnerEntity[kd.layer];
                sv.casters = kd.pass != 2;   // a moving-caster pass draws no meshes
            }
            // GPU-driven casters (step 26, HE_GPU_CULL=1): the static mesh entities of the GPU views are culled by one dispatch and
            // drawn indirect below; the CPU culls and sorts only what no bucket takes.
            p.m_cluWanted = ClusterLodWanted(); p.m_cluErrPx = ClusterErrorPx();   // a shadow-only pass (no camera plan before it) asks too
            p.planShadowGpu(m_contentManager, nCsmViews, nViews, GpuCullWanted());
            p.m_frameCull.prepareShadowViews(p.m_culler, p.m_renderWorld, p.m_extractor.fullExtractCount(),
                                             p.shadowViews.data(), nViews, "D3D11ShadowViews");
            auto renderDepthLayer = [&](ID3D11DepthStencilView* dsv, const ShadowViewCpu& view,
                                        const D3D11RendererImpl::ShadowViewKind& kd)
            {
                const glm::mat4 clip = HE::kD3DClipFix * view.viewProj;   // GL clip to D3D's; a rect view is cropped already
                const int       pass = kd.pass;
                // A moving-caster pass draws over the static casters copied in; the others start from the far value.
                if (pass != 2 && kd.keep) { p.shadowBlit(ctx, dsv, nullptr, 0, kd.r, 0, 0); depthPassState(); }
                const D3D11_VIEWPORT svp{ float(kd.r.x0), float(kd.r.y0), float(kd.r.x1 - kd.r.x0), float(kd.r.y1 - kd.r.y0), 0.0f, 1.0f };
                ctx->RSSetViewports(1, &svp);
                ctx->OMSetRenderTargets(1, &noRTV, dsv);
                if (pass != 2 && !kd.keep) ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
                // The GPU's casters of this view (planShadowGpu): every bucket's indirect draw, over the instanced depth shader.
                if (const int g = p.m_shadowGpuViewOf[static_cast<size_t>(&view - p.shadowViews.data())]; g >= 0)
                {
                    ctx->VSSetShader(p.depthVSInstanced.Get(), nullptr, 0);
                    p.drawBuckets(ctx, p.m_shadowGpu, 0, static_cast<uint32_t>(g), 0, p.m_shadowGpu.b.buckets, -1, /*twin=*/false);
                    ctx->VSSetShader(p.depthVS.Get(), nullptr, 0);
                }
                for (const RenderSorter::DepthBatch& b : view.batches.batches)
                {
                    const GpuMesh* mesh = p.resolveMesh(b.meshAssetId, m_contentManager);
                    const GpuMesh& m    = mesh ? *mesh : p.cube;
                    if (!m.vbuf || !m.ibuf) continue;
                    m.bind(ctx);
                    const InstanceRun run = view.batches.run(b);
                    if (p.drawDepthInstanced(ctx, p.depthVSInstanced.Get(), p.depthVS.Get(),
                            m.indexCount, 0, run,
                            [&](const glm::mat4& model, glm::mat4* pair) {
                                pair[0] = clip * model;
                                pair[1] = model;
                            }))
                    {
                        static bool loggedOnce = false; // the runtime witness on Windows
                        if (!loggedOnce)
                        {
                            loggedOnce = true;
                            HE_LOG_INFO(RHI, "D3D11Renderer: shadow pass instanced (first run: %u casters)",
                                        b.count);
                        }
                        continue;
                    }
                    run.forEach([&](const glm::mat4& model)
                    {
                        uploadObject(clip * model, model, glm::vec3(1.0f), 0.0f, 0.0f, 1.0f);
                        ctx->DrawIndexed(m.indexCount, 0, 0);
                    });
                }
                // The tile landscape's ground casts into the same layer (Thema 326), with the depth bias of the shadow raster
                // state that is set. Written on the Mac and NOT RUN there: on by default on Windows (HE::landscapeD3dPassesOn),
                // HE_LANDSCAPE_D3D_PASSES=0 takes it out. `landscape_gpu_check --only d3d11` judges it with the line
                // "the ground casts (fixed blend)" (Windows handoff, section 8).
                // The provider culls for this layer's matrix (D3D clip, depth 0..1) and hands over the tiles that arrived, which
                // are uploaded whether or not the ground is drawn.
                // A moving caster: not in a kept cascade's static pass.
                if (pass != 1 && HE::landscapeD3dPassesOn() && m_landscapeProvider && !p.landscapeFailed && p.landscape.ready())
                {
                    HE::LandscapeRenderFrame lf;
                    m_landscapeProvider(glm::dmat4(clip), /*zeroToOne=*/true, lf);
                    if (lf.active)
                    {
                        p.landscape.upload(ctx, lf);
                        if (HE::landscapePassesOn()) p.landscape.drawDepth(ctx, lf, clip);
                    }
                }
            };
            // A: the static casters of the kept cascades into the static array. B: that copied into the final map, a whole
            // layer or one rect. C: the final map's own draws (not kept: everything; else the moving casters over the copy).
            for (size_t v = 0; v < nCsmViews; ++v)
                if (kinds[v].pass == 1)
                    renderDepthLayer(p.shadowStaticDSV[kinds[v].layer].Get(), p.shadowViews[v], kinds[v]);
            bool blitted = false;
            for (size_t v = 0; v < nCsmViews; ++v)
                if (const D3D11RendererImpl::ShadowViewKind& kd = kinds[v]; kd.pass == 2)
                {
                    if (!kd.keep)
                        ctx->CopySubresourceRegion(p.shadowTex.Get(), static_cast<UINT>(kd.layer), 0, 0, 0,
                                                   p.shadowStaticTex.Get(), static_cast<UINT>(kd.layer), nullptr);
                    else
                    {
                        p.shadowBlit(ctx, p.shadowDSV[kd.layer].Get(), p.shadowStaticSRV.Get(), kd.layer, kd.r, 0, 0);
                        blitted = true;
                    }
                }
            if (blitted) depthPassState();
            for (size_t v = 0; v < nCsmViews; ++v)
                if (kinds[v].pass != 1)
                    renderDepthLayer(p.shadowDSV[kinds[v].layer].Get(), p.shadowViews[v], kinds[v]);
            for (size_t v = nCsmViews; v < nViews; ++v)
                renderDepthLayer(p.localShadowDSV[kinds[v].layer].Get(), p.shadowViews[v], kinds[v]);
            // Restore saved target + viewport + raster state + scene shaders.
            ID3D11RenderTargetView* restoreRTV = savedRTV.Get();
            ctx->OMSetRenderTargets(1, &restoreRTV, savedDSV.Get());
            D3D11_VIEWPORT vp{}; vp.Width = static_cast<float>(width); vp.Height = static_cast<float>(height); vp.MaxDepth = 1.0f;
            ctx->RSSetViewports(1, &vp);
            ctx->RSSetState(p.rasterState.Get());
            ctx->OMSetDepthStencilState(p.depthState.Get(), 0);
            ctx->VSSetShader(p.vs.Get(), nullptr, 0);
            ctx->PSSetShader(p.ps.Get(), nullptr, 0);
            return;
        }

        if (io.output.id != kBackbufferTarget) return;
        // The scene body: the passes inside it (SSAO, GI, decals) interrupt this scope, so its
        // row is what is left, the opaque and blended draws and the sky.
        D3D11RendererImpl::GpuPassScope _sceneTimer(&p, "Scene");

        // ── SSAO prepass (position -> AO -> blur) ────────────────────────────
        // Collect opaque/transparent DCs early (needed for position prepass AND main scene).
        // BEHAVIOUR CHANGE: the loop this replaced classified on dc.opacity alone, so a
        // particle fading out through its instance tint stayed in the OPAQUE pass;
        // RenderSorter multiplies in instanceTint.a like GL/Metal always did.
        // sectionAware: every draw below applies DrawCall::indexOffset/indexCount
        // (DrawIndexRange), so a multi-section mesh's per-slot DCs all come
        // through — one draw per material slot, as on GL and Metal.
        std::vector<const DrawCall*> opaqueDCs_, transparentDCs_;
        RenderSorter::partitionByOpacity(cmds.drawCalls(), opaqueDCs_, transparentDCs_,
                                         /*sectionAware=*/true);
        if (camGpu)   // the GPU's buckets draw with every pass that walks the opaque list (drawDC, runSSAO answer gpuArgs)
            for (const DrawCall& d : p.m_camDraws) opaqueDCs_.push_back(&d);

        // ── Ray-traced GI (software BVH): shadow mask + probe update, BEFORE
        // SSAO — when GI shades, SSAO is skipped entirely (probe indirect
        // replaces AO, the ray mask replaces the shadow-map lookup).
        ID3D11ShaderResourceView* giShadowSRV = nullptr;
        ID3D11ShaderResourceView* giReflSRV   = nullptr;
        bool giShadingActive = false;
        // GI reflections (Thema 191 step 2) have their own switch and run with
        // the diffuse GI off: then only the prepass (maskPasses=false) and the
        // reflection pass execute, mirroring D3D12/GL. Every call below is
        // behind the setting, so with both off nothing here changes.
        const bool giReflWanted = p.giReflEnabled && p.giSupported;
        if ((p.giEnabled || giReflWanted) && p.giSupported && p.giInstanceCount > 0)
        {
            ComPtr<ID3D11RenderTargetView> savedRTV;
            ComPtr<ID3D11DepthStencilView> savedDSV;
            ctx->OMGetRenderTargets(1, savedRTV.GetAddressOf(), savedDSV.GetAddressOf());

            giShadowSRV = p.runGiShadow(ctx, opaqueDCs_, viewProjClean,
                std::max(1, width / 2), std::max(1, height / 2), p.m_renderWorld,
                [&](HE::UUID id) -> const GpuMesh* { return p.resolveMesh(id, m_contentManager); },
                p.cube, p.inputLayout.Get(), p.depthState.Get(), p.rasterState.Get(),
                /*maskPasses=*/p.giEnabled,
                [&]()
                {
                    // The provider culls for THIS pass's matrix (unjittered) and hands over the tiles that arrived, which are
                    // uploaded whether or not the ground is drawn.
                    if (!HE::landscapeD3dPassesOn() || !m_landscapeProvider || p.landscapeFailed || !p.landscape.ready()) return;
                    HE::LandscapeRenderFrame lf;
                    m_landscapeProvider(glm::dmat4(viewProjClean), /*zeroToOne=*/true, lf);   // reversed-Z: depth 0..1
                    if (!lf.active) return;
                    p.landscape.upload(ctx, lf);
                    if (HE::landscapePassesOn()) p.landscape.drawGiGBuf(ctx, lf, viewProjClean);
                });
            if (giShadowSRV && p.giEnabled)
                p.dispatchGiProbeUpdate(ctx, p.m_renderWorld);
            giShadingActive = p.giEnabled && giShadowSRV && p.giIrrSRV && p.giVisSRV && p.giProbeGridBuilt;
            // After the probe update: the trace shades its hits from the
            // atlases it just refreshed.
            if (giShadowSRV && giReflWanted)
                giReflSRV = p.runGiReflections(ctx, p.m_renderWorld, giShadingActive);

            ID3D11RenderTargetView* restRTV = savedRTV.Get();
            ctx->OMSetRenderTargets(1, &restRTV, savedDSV.Get());
            D3D11_VIEWPORT vp{}; vp.Width = float(width); vp.Height = float(height); vp.MaxDepth = 1.0f;
            ctx->RSSetViewports(1, &vp);
        }

        // ── Forward screen-space reflections (plan checkpoint C) ─────────────
        // The radiance source is the previous frame's HDR colour, so SSR runs
        // only where Render() actually bound hdrRTV — stated as one gate. That
        // is DrawViewportFrame: the editor viewport, and the packaged game too
        // since it asks for the chain (SetSwapchainPostProcessing, C6 closed).
        // Only the direct swapchain branch (application mode, or the chain not
        // ready) draws straight into the backbuffer, has no HDR target, and
        // therefore no SSR.
        //
        // ── Deferred render path (Thema 150): decided here, before SSR. Only
        // where the viewport frame bound the HDR target AND a depth this pass
        // can sample: the direct-swapchain branch and the world previews stay
        // forward, like SSR and TAA. A deferred frame runs the SAME forward
        // trace (reflection pre-pass, trace, blur against last frame's HDR);
        // the resolve composites it through heLitP's heSSRFwd stage — step 5,
        // plan §10.12. Not Metal-tile's lag-free G-buffer composite.
        ID3D11ShaderResourceView* deferredDepthSRV = nullptr;
        bool deferredActive = false;
        if (m_renderPath == HE::RenderPath::Deferred && p.deferredReady && p.hdrRTV)
        {
            ComPtr<ID3D11RenderTargetView> boundRTV;
            ComPtr<ID3D11DepthStencilView> boundDSV;
            ctx->OMGetRenderTargets(1, boundRTV.GetAddressOf(), boundDSV.GetAddressOf());
            if (boundDSV)
                deferredDepthSRV = boundDSV.Get() == p.viewportDSV.Get() ? p.viewportDepthSRV.Get()
                                 : boundDSV.Get() == p.dsv.Get()         ? p.depthSRV.Get()
                                                                         : nullptr;
            deferredActive = boundRTV.Get() == p.hdrRTV.Get() && deferredDepthSRV
                          && p.ensureGBufferTargets(static_cast<uint32_t>(width),
                                                    static_cast<uint32_t>(height));
        }
        bool ssrFrameActive = false;
#if defined(HE_HAVE_SHADERC)
        {
            ComPtr<ID3D11RenderTargetView> boundRTV;
            ctx->OMGetRenderTargets(1, boundRTV.GetAddressOf(), nullptr);
            const bool hdrBound = p.hdrRTV && boundRTV.Get() == p.hdrRTV.Get();
            ssrFrameActive = p.ssrEnabled && hdrBound
                          && p.EnsureReflPrepassPipeline() && p.EnsureSSRPipelines();
        }
#endif
        // The reflection MRT pre-pass is the trace's only geometry input, so it
        // runs whenever SSR does — including on frames where SSAO is off or the
        // GI probes replaced it, which is exactly the case the block below used
        // to skip entirely.
        const bool aoWanted = !giShadingActive && p.ssaoEnabled && p.ssaoReady;
        ID3D11ShaderResourceView* aoSRV = p.whiteSRV.Get(); // default: unoccluded
        ID3D11ShaderResourceView* ssrSRV = nullptr;
        if (aoWanted || ssrFrameActive) {
            // Save and restore render target around SSAO passes
            ComPtr<ID3D11RenderTargetView> savedRTV;
            ComPtr<ID3D11DepthStencilView> savedDSV;
            ctx->OMGetRenderTargets(1, savedRTV.GetAddressOf(), savedDSV.GetAddressOf());

            // Unjittered while TAA is on (GL's call): the pre-pass measures, and
            // the jitter between it and the scene raster is at most half a pixel
            // in the AO/reflection lookups — invisible, while a jittered
            // "previous" matrix would read the jitter as camera motion.
            aoSRV = p.runSSAO(ctx, opaqueDCs_, viewProjClean, camView, camProj, width, height,
                [&](HE::UUID id) -> const GpuMesh* { return p.resolveMesh(id, m_contentManager); },
                p.cube, p.inputLayout.Get(), p.depthState.Get(), p.rasterState.Get(),
                /*reflMrt=*/ssrFrameActive, aoWanted,
                [&](bool mrt)
                {
                    // The ground in the position pre-pass, so it takes and gives ambient occlusion like any mesh. The provider
                    // culls for THIS pass's matrix (unjittered) and hands over the tiles that arrived, which are uploaded whether
                    // or not the ground is drawn.
                    if (!HE::landscapeD3dPassesOn() || !m_landscapeProvider || p.landscapeFailed || !p.landscape.ready()) return;
                    HE::LandscapeRenderFrame lf;
                    m_landscapeProvider(glm::dmat4(viewProjClean), /*zeroToOne=*/true, lf);   // reversed-Z: depth 0..1
                    if (!lf.active) return;
                    p.landscape.upload(ctx, lf);
                    if (HE::landscapePassesOn()) p.landscape.drawViewPos(ctx, lf, viewProjClean, camView, mrt);
                });
            if (ssrFrameActive)
                ssrSRV = p.RenderForwardSSR(ctx, width, height, viewProjClean, camView);

            // Restore the scene render target and viewport
            ID3D11RenderTargetView* restRTV = savedRTV.Get();
            ctx->OMSetRenderTargets(1, &restRTV, savedDSV.Get());
            D3D11_VIEWPORT vp{}; vp.Width = float(width); vp.Height = float(height); vp.MaxDepth = 1.0f;
            ctx->RSSetViewports(1, &vp);
        }
        // Same gate shape as GL's: a real trace result AND a non-zero intensity.
        // Off → nothing is bound at t16 and the cascade folds away on uSSRParams.x.
        const bool ssrActive = ssrSRV != nullptr && p.ssrIntensity > 0.0f;

        // Re-bind scene shaders after SSAO (SSAO pass changes shaders/samplers)
        ctx->IASetInputLayout(p.inputLayout.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(p.vs.Get(), nullptr, 0);
        ctx->PSSetShader(p.ps.Get(), nullptr, 0);
        ctx->OMSetDepthStencilState(p.depthState.Get(), 0);
        ctx->RSSetState(p.rasterState.Get());
        ctx->PSSetSamplers(0, 1, p.sampler.GetAddressOf());
        ctx->VSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
        ctx->VSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
        ctx->PSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
        // CSM depth array on t1, its point/clamp sampler on s3. Always bound
        // while shadows are on: the sampling is gated by uShadowEnabled, the
        // per-cascade matrices/splits/forward drive the slice pick.
        ID3D11ShaderResourceView* shadowSrv_ = shadows ? p.shadowSRV.Get() : nullptr;
        ctx->PSSetShaderResources(1, 1, &shadowSrv_);
        if (p.shadowSampler) ctx->PSSetSamplers(3, 1, p.shadowSampler.GetAddressOf());
        // Local (point/spot) shadow atlas on t17, same point/clamp sampler.
        // Bound only when the atlas was rendered this frame; the shader gates
        // on uLightParams.y (-1 when it wasn't), so a null SRV is never read.
        ID3D11ShaderResourceView* localShadowSrv_ = localShadows ? p.localShadowSRV.Get() : nullptr;
        ctx->PSSetShaderResources(17, 1, &localShadowSrv_);
        // AO SRV on t2, point sampler on s1
        ctx->PSSetSamplers(1, 1, p.pointSampler.GetAddressOf());
        ctx->PSSetShaderResources(2, 1, &aoSRV);
        // GI mask + probe atlases on t4/t5/t6, linear-clamp sampler on s2
        // (white fallbacks keep the SRVs valid when GI is off — the shader
        // additionally gates on uGIParams.x). Refill both per-frame CBs with
        // the final GI decision (they were filled before the passes ran).
        {
            ID3D11ShaderResourceView* giLocalSrv =
                (giShadingActive && p.giLocalMaskSRV) ? p.giLocalMaskSRV.Get() : p.whiteSRV.Get();
            ID3D11ShaderResourceView* giSrvs[4] = {
                giShadingActive ? giShadowSRV       : p.whiteSRV.Get(),
                giShadingActive ? p.giIrrSRV.Get()  : p.whiteSRV.Get(),
                giShadingActive ? p.giVisSRV.Get()  : p.whiteSRV.Get(),
                giLocalSrv };
            ctx->PSSetShaderResources(4, 4, giSrvs);
            if (p.giLinearClamp)
                ctx->PSSetSamplers(2, 1, p.giLinearClamp.GetAddressOf());
            // Forward SSR result on t16 — one bind for the whole pass, sampled
            // through s2 (linear clamp). Nothing is bound when the trace did not
            // run; uSSRParams.x is 0 then and the branch is never taken.
            ctx->PSSetShaderResources(16, 1, &ssrSRV);
            // Volumetric fog Inject + Integrate (Thema 225): HERE, after the shadow pass in
            // the graph callback above has written this frame's cascades and local atlas
            // (Inject reads both). It used to run before p.m_renderGraph.execute and so read
            // the PREVIOUS frame's shadows (nothing on the first frame). The fills below read
            // m_fogFrameActive: fillPerFrame zeroes the analytic fog, fillMatLight raises fogVol.
            p.RenderFogVolume(ctx, m_environment, shadows, nCascades, cascadeClip, cascadeSplits,
                              localShadows, nLocalLayers, localClip, camFwd);
            fillPerFrame(giShadingActive,
                         aoWanted && aoSRV != p.whiteSRV.Get(), ssrActive);
            fillMatLight(giShadingActive, aoWanted && aoSRV != p.whiteSRV.Get());
            // heLitP GI masks for graph materials: sun mask on t10, per-light
            // local mask on t11 (the REAL mask when GI ran this frame).
            // Samplers s10/s11 = linear clamp.
            ID3D11ShaderResourceView* matMasks[2] = {
                giShadingActive ? giShadowSRV : p.whiteSRV.Get(), giLocalSrv };
            ctx->PSSetShaderResources(10, 2, matMasks);
            if (p.giLinearClamp)
            {
                ID3D11SamplerState* matSamps[2] = { p.giLinearClamp.Get(), p.giLinearClamp.Get() };
                ctx->PSSetSamplers(10, 2, matSamps);
            }
            // heCsm (preamble binding 12 → t12/s12): the cascade array for the
            // GI-off fallback, same point/clamp sampler as the built-in s3.
            // The SSR pre-pass block (t8..t13) is unbound again by the time
            // the scene pass runs, so the slot is free here.
            ctx->PSSetShaderResources(12, 1, &shadowSrv_);
            if (p.shadowSampler) ctx->PSSetSamplers(12, 1, p.shadowSampler.GetAddressOf());
            // heLocalShadow (preamble binding 13 → t13/s13): the local atlas.
            // Gated in the preamble by lightParams[i].y (0 = none, which is
            // what FillMaterialLightWindow writes when the atlas is off).
            ctx->PSSetShaderResources(13, 1, &localShadowSrv_);
            if (p.shadowSampler) ctx->PSSetSamplers(13, 1, p.shadowSampler.GetAddressOf());
        }

        const glm::vec3 camPos = p.m_renderWorld.camera.position;

        // Reuse already-collected opaque/transparent DC lists from the SSAO prepass above.
        std::vector<const DrawCall*>& opaqueDCs = opaqueDCs_;
        std::vector<const DrawCall*>& transparentDCs = transparentDCs_;

        // ── Motion trails join the blended list ──────────────────────────────
        // A RibbonBatch is per-frame CPU geometry in the cooked vertex layout, so
        // it needs no pass and no shader of its own: upload it into the dynamic
        // pool and append a perfectly ordinary DrawCall, which then takes part in
        // the sort below and goes through drawDC exactly like a translucent mesh —
        // including the graph-material path, which is what lets the age in uv.v
        // drive colour and fade (docs/rope-trail-plan.md §6.2). Appended AFTER the
        // partition on purpose: a trail is blended by nature, never opaque, so it
        // bypasses partitionByOpacity the way Metal and GL do. Appended after the
        // SSAO/GI prepass too — those read opaqueDCs_ only, and a trail is not in
        // the AO prepass by design.
        std::vector<DrawCall> ribbonDCs;
        std::vector<GpuMesh>  ribbonMeshes;
        std::unordered_map<const DrawCall*, const GpuMesh*> ribbonMeshByDC;
        std::unordered_map<const DrawCall*, HE::AABB>       ribbonBoundsByDC;   // world bounds, for the cloud-deck sort
        if (!p.m_renderWorld.ribbonBatches.empty())
        {
            // Reserve BOTH before taking any address: transparentDCs below holds
            // bare pointers into ribbonDCs, and a growth reallocation kills them.
            ribbonDCs.reserve(p.m_renderWorld.ribbonBatches.size());
            ribbonMeshes.reserve(p.m_renderWorld.ribbonBatches.size());
            std::vector<float> rebased;
            for (size_t rbi = 0; rbi < p.m_renderWorld.ribbonBatches.size(); ++rbi)
            {
                const RibbonBatch& rb = p.m_renderWorld.ribbonBatches[rbi];
                if (rb.vertices.empty() || rb.indices.empty()) continue;
                const glm::vec3 pivot = rebaseRibbonVertices(rb, rebased);
                GpuMesh rmesh{};
                if (!p.uploadRibbon(ctx, rbi, rebased, rb.indices, rmesh)) continue;

                DrawCall dc{};
                dc.materialAssetId = rb.materialAssetId;
                dc.transform       = glm::mat4(1.0f);
                dc.transform[3]    = glm::vec4(pivot, 1.0f);   // pure translation, see rebaseRibbonVertices
                dc.entityId        = rb.entityId;
                dc.contributesAO   = false;   // trails never enter the AO prepass
                // receivesShadow stays TRUE: Metal and GL leave the shadow flag at its
                // default for a ribbon, and a trail that is shadowed on two backends
                // and unshadowed on three is exactly the kind of split this port exists
                // to avoid. Trails do not CAST a shadow (they are not in `objects`).
                if (const MaterialAsset* mat = (m_contentManager && rb.materialAssetId != HE::UUID{})
                        ? m_contentManager->getMaterial(rb.materialAssetId) : nullptr)
                {
                    dc.baseColor = { mat->baseColor[0], mat->baseColor[1], mat->baseColor[2] };
                    dc.metallic  = mat->metallic;
                    dc.roughness = mat->roughness;
                    dc.opacity   = mat->opacity;
                }
                else
                    dc.baseColor = glm::vec3(0.55f);   // material not loaded yet — flat grey, as Metal/GL
                // Force the blended class. RenderSorter::isTransparent decides both
                // which pass a draw belongs to and which graph-material variant it
                // gets, so a trail at opacity 1 would otherwise pick the
                // depth-WRITING variant inside the blended pass. This is the same
                // clamp ResolveMaterialParams applies to blendMode == 2 materials.
                dc.opacity = std::min(dc.opacity, 0.998f);

                ribbonMeshes.push_back(rmesh);
                ribbonDCs.push_back(std::move(dc));
                ribbonMeshByDC.emplace(&ribbonDCs.back(), &ribbonMeshes.back());
                ribbonBoundsByDC.emplace(&ribbonDCs.back(), rb.worldBounds);
                transparentDCs.push_back(&ribbonDCs.back());
            }
        }

        // Sort transparent back-to-front by distance.
        RenderSorter::sortBackToFront(transparentDCs, camPos, m_contentManager);   // material sort priority first

        // A3: real instancing applies to the opaque pass only; the transparent pass
        // reuses drawDC with a blend state + per-instance depth sort, so it keeps the
        // per-instance loop (allowInstancing is set false before that pass).
        bool allowInstancing = true;
        // Deferred (Thema 150): `gbufferPass` routes drawDC into the G-buffer —
        // graph materials through their G-buffer tail, built-in ones through
        // GBufPS (`builtinPS`, which every restore below puts back). A graph
        // material WITHOUT a usable G-buffer variant is collected into
        // deferredForwardDCs and replayed, lit, right after the resolve — GL's
        // `deferredForward`, Metal's `forwardOpaque`.
        bool gbufferPass = false;
        ID3D11PixelShader* builtinPS = p.ps.Get();
        std::vector<const DrawCall*> deferredForwardDCs;
        // The tile landscape drawn with its material (Thema 326) goes through drawDC as well, so it gets every bind and every
        // restore a mesh draw of that material gets: with `lsDraw` set, the draw call names the landscape's material, the shaders
        // are that material's landscape variant, and the patches are drawn instead of a mesh. `lsDrawn` says it happened.
        const HE::LandscapeRenderFrame* lsDraw = nullptr;
        bool lsDrawn = false;
        auto drawDC = [&](const DrawCall& dc) {
            // A trail carries no mesh asset — its geometry sits in the ribbon
            // pool, looked up by the DrawCall that was synthesised for it.
            const GpuMesh* mesh = nullptr;
            if (!ribbonMeshByDC.empty())
            {
                if (auto it = ribbonMeshByDC.find(&dc); it != ribbonMeshByDC.end())
                    mesh = it->second;
            }
            if (!mesh) mesh = p.resolveMesh(dc.meshAssetId, m_contentManager);
            const GpuMesh& m    = mesh ? *mesh : p.cube;
            if (!m.vbuf || !m.ibuf) return;
            // Section draw → its own slice of the index buffer; whole-mesh draw
            // (every one-section mesh, every ribbon) → all of it. Both the
            // graph-material path and the built-in one below draw this range.
            const D3D11IndexRange range = DrawIndexRange(dc, m.indexCount);
            if (range.count == 0) return; // a slot clamped away on the fallback cube

            // A4: node-graph material? Render through per-material VS/PS built from the
            // MaterialShaderLibrary HLSL, bypassing the built-in Blinn-Phong path entirely, then
            // RESTORE the scene state so subsequent built-in draws are unaffected. Falls through
            // unchanged when the material has no graph shader OR resources are down. Blend + depth
            // are NOT touched: the enclosing pass already binds the correct state for this DC's
            // opacity class (opaque: none + depthState; transparent: alphaBlend + depthReadOnly),
            // which is exactly what an opaque / transparent graph material wants.
            if (p.m_matReady && m_contentManager)
            {
                uint64_t matHash = 0; std::string matFrag, matVertBody;
                bool _resolved = false, _fastKey = false, _usesRvt = false;
                // Fast path: the key is remembered and its shaders are built. Not for a G-buffer or an instanced draw,
                // which may still have to BUILD a variant from the source this path leaves empty.
                if (!gbufferPass && !lsDraw && dc.gpuArgs < 0 && !(dc.instanceTotal() > 1 && allowInstancing))
                    if (const MaterialAsset* fm = m_contentManager->getMaterial(dc.materialAssetId))
                        if (auto ke = p.matKeyCache.find(dc.materialAssetId);
                            ke != p.matKeyCache.end() && D3D11RendererImpl::matKeyMatches(ke->second, *fm)
                            && ((ke->second.longLived && p.rvtPagePass) || ke->second.serial == p.drawSceneSerial)
                            && p.m_materialShaders.count(ke->second.hash))
                        { matHash = ke->second.hash; _resolved = _fastKey = true; _usesRvt = ke->second.usesRvt; }
                if (!_resolved)
                    _resolved = p.m_matShaderLib.resolveShaders(*m_contentManager, dc.materialAssetId,
                                                    matHash, matFrag, matVertBody);
                if (_resolved)
                {
                    if (!_fastKey)
                    {
                        _usesRvt = matFrag.find("heRvtTable") != std::string::npos;
                        p.foldDisplacement(*m_contentManager, dc.materialAssetId, matHash);
                        if (const MaterialAsset* fm = m_contentManager->getMaterial(dc.materialAssetId))
                            p.matKeyCache[dc.materialAssetId] = { matHash, fm->customShaderFragGlsl.data(), fm->customShaderFragGlsl.size(),
                                                                  fm->customShaderVertGlsl.data(), fm->customShaderVertGlsl.size(),
                                                                  fm->customShaderDispGlsl.data(), fm->customShaderDispGlsl.size(),
                                                                  p.drawSceneSerial, p.rvtPagePass, _usesRvt };
                    }
                    // Transparent graph materials get a blend-on / depth-write-off
                    // shader variant. MUST use the same predicate the opaque/blended
                    // partition above used, or a draw lands in the blended pass with a
                    // depth-writing variant (hence RenderSorter::isTransparent, tint
                    // alpha included, not a bare dc.opacity test).
                    const bool matTransp = RenderSorter::isTransparent(dc);
                    // The pak's baked HLSL when the export carried one (any D3D tag),
                    // else cross-compile now. resolveShaders just fetched this material,
                    // so the pointer is fresh; it is consumed before anything can load.
                    const MaterialShaderVariant* matPre = HE::MaterialShaderLibrary::precompiledFor(
                        m_contentManager->getMaterial(dc.materialAssetId), HE::RendererBackend::D3D11);
                    D3D11RendererImpl::MatShaders* sh = nullptr;
                    // A GeometryPass batch in the opaque or G-buffer pass draws ONCE with
                    // the material's instanced twin (Thema 182, 2f; GL's and Metal's 2e):
                    // built only for batches, null (baked pak, HE_GRAPH_INSTANCING=0,
                    // build failed) sends it back to the per-instance loop.
                    const bool wantTwin = allowInstancing && !matTransp && RenderSorter::graphInstancingEnabled()
                                       && (dc.gpuArgs >= 0 || (dc.instanceTotal() > 1 && dc.instanceTotal() <= p.k_maxInstances && p.ensureMatInstVB()));
                    D3D11RendererImpl::MatShaders* shInst = nullptr;
                    if (lsDraw)
                    {
                        if (gbufferPass)
                        {
                            // The material's G-buffer tail with the landscape's vertex stage: attributes, lit by the resolve.
                            uint64_t gbHash = 0; std::string gbFrag, gbVertBody;
                            if (p.m_matShaderLib.resolveGBufferShaders(*m_contentManager, dc.materialAssetId, gbHash, gbFrag, gbVertBody))
                                sh = p.GetOrBuildLandscapeMaterialShaders(gbHash, gbFrag, /*gbuffer=*/true);
                        }
                        else
                            sh = p.GetOrBuildLandscapeMaterialShaders(matHash, matFrag);
                        if (!sh) return;   // no variant: the caller draws the ground forward, or the fixed blend; never a mesh
                    }
                    else if (gbufferPass)
                    {
                        // The G-buffer tail of the same graph (same expressions,
                        // attributes instead of heLitP). No variant, or one that
                        // does not build → the lit forward replay after the resolve.
                        uint64_t gbHash = 0; std::string gbFrag, gbVertBody;
                        if (p.m_matShaderLib.resolveGBufferShaders(*m_contentManager, dc.materialAssetId,
                                                                   gbHash, gbFrag, gbVertBody))
                        {
                            p.foldDisplacement(*m_contentManager, dc.materialAssetId, gbHash);
                            sh = p.GetOrBuildMaterialShaders(gbHash, gbFrag, gbVertBody, nullptr,
                                                             false, /*gbuffer=*/true);
                        }
                        if (!(sh && sh->vs && sh->ps && sh->il))
                        {
                            if (dc.gpuArgs < 0) deferredForwardDCs.push_back(&dc);   // a GPU bucket has no CPU instances to replay forward (planCameraGpu asked)
                            return;
                        }
                        if (wantTwin)
                            shInst = p.GetOrBuildMaterialShaders(gbHash, gbFrag, gbVertBody, nullptr,
                                                                 false, /*gbuffer=*/true, /*instanced=*/true);
                    }
                    else
                    {
                        sh = p.GetOrBuildMaterialShaders(matHash, matFrag, matVertBody, matPre, matTransp);
                        if (sh && wantTwin)
                            shInst = p.GetOrBuildMaterialShaders(matHash, matFrag, matVertBody, matPre, false,
                                                                 /*gbuffer=*/false, /*instanced=*/true);
                    }
                    if (sh && sh->vs && sh->ps && (sh->il || lsDraw))
                    {
                        // heTex0 = the material's base texture, matching the built-in selection +
                        // hasTex flag: an override material's texture wins (A2), else the mesh's
                        // baked texture (A1), else the white default.
                        ID3D11ShaderResourceView* heTex0 = nullptr;
                        bool matTextured = false;
                        ID3D11ShaderResourceView* ovr = nullptr;
                        if (p.resolveMaterialOverride(dc.materialAssetId, m_contentManager, ovr))
                        {
                            heTex0 = ovr;                 // override wins (null → flat)
                            matTextured = (ovr != nullptr);
                        }
                        else if (m.texture)
                        {
                            heTex0 = m.texture.Get();     // baked mesh texture (A1)
                            matTextured = true;
                        }
                        if (!heTex0) heTex0 = p.dummyTexture.Get(); // white default → not textured

                        // heTexP0..3 = the graph's project textures (Texture Sample nodes).
                        // Resolving may load, which can move the material asset — which is
                        // why `ma` below is fetched only AFTER this.
                        ID3D11ShaderResourceView* heTexP[HE::kMatMaxGraphTextures];
                        p.graphTextureSlots(dc.materialAssetId, m_contentManager, heTexP);

                        // heLandscapeWeights (t14) = the object's landscape weightmap, PER
                        // DRAW like GL unit 13 / Metal slot 13: it belongs to the terrain
                        // the chunk is part of, not to the material, so two landscapes can
                        // share one material and keep their own paint. Anything that is
                        // not a landscape chunk gets the 1x1 (1,0,0,0) default, so a
                        // Landscape Layer Blend resolves to layer 0 instead of black; the
                        // white dummy is the last resort so a live sample never hits a
                        // null SRV. Resolved HERE, inside the snapshot block's rules: the
                        // resolve may load, and a load can move the material asset —
                        // which is why `ma` below is fetched only after this.
                        ID3D11ShaderResourceView* heWeights = nullptr;
                        if (dc.weightmapTextureId != HE::UUID{})
                            heWeights = p.resolveGraphTexture(dc.weightmapTextureId, {}, m_contentManager);
                        if (!heWeights)
                            heWeights = p.resolveGraphTexture(HE::kDefaultLayer0WeightTextureId, {}, m_contentManager);
                        if (!heWeights) heWeights = p.dummyTexture.Get();

                        // Per-entity HeParams override wins over the material's shared params.
                        const MaterialAsset* ma = m_contentManager->getMaterial(dc.materialAssetId);
                        const std::vector<float>* params =
                            !dc.paramOverride.empty() ? &dc.paramOverride
                            : (ma && !ma->shaderParamData.empty() ? &ma->shaderParamData : nullptr);

                        // ── Bind material pipeline state ──────────────────────────────────
                        ctx->VSSetShader(sh->vs.Get(), nullptr, 0);
                        ctx->PSSetShader(sh->ps.Get(), nullptr, 0);
                        ctx->IASetInputLayout(sh->il.Get());
                        m.bind(ctx);
                        // HeLighting (b0 PS, b8 WPO VS) — same CB, filled once per frame.
                        ctx->PSSetConstantBuffers(0, 1, p.m_matLightCB.GetAddressOf());
                        ctx->VSSetConstantBuffers(8, 1, p.m_matLightCB.GetAddressOf());
                        // heTex0 (t2 PS) + heTexP0..3 (t4..t7 PS) + linear-wrap samplers
                        // (s2 + s4..s7). t3 is intentionally unused by the mesh path.
                        ctx->PSSetShaderResources(2, 1, &heTex0);
                        static_assert(HE::kMatMaxGraphTextures == 4, "heTexP0..3 occupy t4..t7");
                        ctx->PSSetShaderResources(4, 4, heTexP);
                        ID3D11SamplerState* matSamp = p.m_matSampler.Get();
                        ctx->PSSetSamplers(2, 1, &matSamp);
                        ID3D11SamplerState* matSamp4[4] = { matSamp, matSamp, matSamp, matSamp };
                        ctx->PSSetSamplers(4, 4, matSamp4);
                        // heLandscapeWeights (t14 PS) + its linear-CLAMP sampler on s0 —
                        // explicitly, because s0 is where the enclosing built-in pass keeps
                        // its albedo sampler (p.sampler, linear-wrap): without this the
                        // weightmap is filtered with whatever the last built-in pass left
                        // on s0. Restored below. (D3D11MaterialBindings.h, Thema 57)
                        HE::d3d11mat::BindLandscapeWeights(ctx, heWeights, p.m_matWeightSampler.Get());
                        // The Runtime Virtual Texture read (RvtLookup.h): the page table and the three pool arrays on
                        // t40..t43, read with Load only, so no sampler. Off again after the draw. Without an uploaded table
                        // the slots are null and every Load answers 0.
                        if (_usesRvt)
                        {
                            // The table of THIS volume: the draw's material is its consumer (the swap already happened).
                            const auto tb = p.rvtTables.find(dc.materialAssetId);
                            ID3D11ShaderResourceView* rvtSrv[4] = { tb != p.rvtTables.end() ? tb->second.srv.Get() : nullptr,
                                                                    p.rvtPoolSRV[0].Get(), p.rvtPoolSRV[1].Get(), p.rvtPoolSRV[2].Get() };
                            ctx->PSSetShaderResources(HE::kRvtTableBinding, 4, rvtSrv);
                            // Cold (BC7) arrays, step 9: t44..t46, same Load-only contract. Null before the first page has
                            // gone cold (rvtCold is allocated lazily, UpdateRvtCold) — a Load there answers 0, same as the
                            // hot arrays before CreateRvtPool, and the shader only takes the cold branch when the table
                            // entry's bit 23 is set, which never happens before a page has actually been encoded.
                            ID3D11ShaderResourceView* rvtColdSrv[3] = { p.rvtColdSRV[0].Get(), p.rvtColdSRV[1].Get(), p.rvtColdSRV[2].Get() };
                            ctx->PSSetShaderResources(HE::kRvtAlbedoColdBinding, 3, rvtColdSrv);
                        }
                        // heGIIrradiance / heGIVisibility (t17/t18) + linear-clamp on s1/s3
                        // (Thema 120): the live probe atlases while GI shades — the gate
                        // fillMatLight raised — the white dummy otherwise, so the 2D slots
                        // never hold the built-in pass's array / structured buffer during
                        // the draw. m_matWeightSampler is the same linear-clamp description
                        // as giLinearClamp and, unlike it, exists without the GI path.
                        // Restored below.
                        HE::d3d11mat::BindDDGIAtlases(ctx,
                            giShadingActive ? p.giIrrSRV.Get() : p.whiteSRV.Get(),
                            giShadingActive ? p.giVisSRV.Get() : p.whiteSRV.Get(),
                            p.m_matWeightSampler.Get());
                        // heSkyEnv (t15/s15) + heAO (t16) (Thema 126): the baked sky cube
                        // under the same flag fillMatLight raised fog.z with, and the AO
                        // SRV the built-in shader reads at t2 (white when SSAO did not
                        // run, fog.w is 0 then). t16 is the built-in pass's forward SSR
                        // result — restored below, with t15.
                        HE::d3d11mat::BindSkyEnvAndAO(ctx,
                            p.m_skyEnvValid ? p.m_skyEnvSRV.Get() : nullptr,
                            aoSRV, p.m_matWeightSampler.Get());
                        // heGIReflFwd (t32/s9, Thema 191 step 2): this frame's
                        // ray-traced reflection result, or null when the pass
                        // did not run — fillMatLight's giRefl.z gates the read.
                        // Restored below with the rest of the material block.
                        HE::d3d11mat::BindGIReflFwd(ctx, giReflSRV, p.giLinearClamp.Get());
                        // heFogVolume (t34, Thema 225 step 8): this frame's integrated fog
                        // volume, or the 1x1x1 black dummy when the pass did not run this
                        // frame (fillMatLight's fogVol.x gates the read, same shape as
                        // heGIReflFwd above). Read with texelFetch only — no sampler.
                        // Restored below with the rest of the material block.
                        HE::d3d11mat::BindFogVolume(ctx,
                            p.m_fogFrameActive ? p.fogIntegratedSRV.Get() : p.fogDummySRV3D.Get());
                        // Displacement (Thema 207): hull + domain between the VS and the
                        // PS, 3-control-point patches. The domain stage runs the graph's
                        // height statements on the PIXEL stage's registers (b0 HeLighting,
                        // b1 U, b3 HeParams, t2/t4..t7/t14, s0/s2/s4..s7 —
                        // MaterialShaderLibrary::tessEval), so it gets the same objects;
                        // the hull reads only camPos from b0. U and HeParams are DISCARD-
                        // mapped per instance below, the buffer objects stay the same.
                        // Unbound again with the rest of the material state below.
                        const bool matTess = sh->hs && sh->ds;
                        if (matTess)
                        {
                            ctx->HSSetShader(sh->hs.Get(), nullptr, 0);
                            ctx->DSSetShader(sh->ds.Get(), nullptr, 0);
                            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
                            ctx->HSSetConstantBuffers(0, 1, p.m_matLightCB.GetAddressOf());
                            ctx->DSSetConstantBuffers(0, 1, p.m_matLightCB.GetAddressOf());
                            ctx->DSSetConstantBuffers(1, 1, p.m_matObjCB.GetAddressOf());
                            ctx->DSSetConstantBuffers(3, 1, p.m_matParamCB.GetAddressOf());
                            ctx->DSSetShaderResources(2, 1, &heTex0);
                            ctx->DSSetShaderResources(4, 4, heTexP);
                            ctx->DSSetShaderResources(14, 1, &heWeights);
                            ID3D11SamplerState* wSamp = p.m_matWeightSampler.Get();
                            ctx->DSSetSamplers(0, 1, &wSamp);
                            ctx->DSSetSamplers(2, 1, &matSamp);
                            ctx->DSSetSamplers(4, 4, matSamp4);
                        }

                        // The per-draw half of every material draw: U at b1 VS,
                        // HeParams at b3 PS / b9 WPO VS.
                        auto uploadMatDraw = [&](const glm::mat4& mvp, const glm::mat4& model) {
                            // std140 U block (176 B) at b1 VS.
                            struct MatU { glm::mat4 mvp; glm::mat4 model; glm::vec4 color; glm::vec4 flags; glm::vec4 pbr; };
                            static_assert(sizeof(MatU) == 176, "material U block must be std140 176 B");
                            MatU u;
                            u.mvp   = mvp;
                            u.model = model;
                            // Per-instance tint (RenderObject::instanceTint), as Metal and GL
                            // multiply it in: a graph reads it through Vertex Color (the editor
                            // icons wear their light's colour that way). Identity for the rest.
                            u.color = glm::vec4(dc.baseColor * glm::vec3(dc.instanceTint), 1.0f);
                            u.flags = glm::vec4(matTextured ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
                            u.pbr   = glm::vec4(dc.metallic, dc.roughness, dc.opacity * dc.instanceTint.a, 0.0f);
                            D3D11_MAPPED_SUBRESOURCE mu{};
                            if (SUCCEEDED(ctx->Map(p.m_matObjCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mu)))
                            {
                                std::memcpy(mu.pData, &u, sizeof(u));
                                ctx->Unmap(p.m_matObjCB.Get(), 0);
                            }
                            // HeParams (16 vec4 = 64 floats = 256 B) at b3 PS / b9 WPO VS, zero-padded.
                            float padded[HE::kMatParamFloats] = { 0.0f };
                            if (params)
                                std::memcpy(padded, params->data(),
                                            std::min(params->size(), size_t(HE::kMatParamFloats)) * sizeof(float));
                            D3D11_MAPPED_SUBRESOURCE mp{};
                            if (SUCCEEDED(ctx->Map(p.m_matParamCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mp)))
                            {
                                std::memcpy(mp.pData, padded, sizeof(padded));
                                ctx->Unmap(p.m_matParamCB.Get(), 0);
                            }
                            ctx->VSSetConstantBuffers(1, 1, p.m_matObjCB.GetAddressOf());   // b1 U (VS)
                            ctx->PSSetConstantBuffers(3, 1, p.m_matParamCB.GetAddressOf()); // b3 HeParams (PS)
                            ctx->VSSetConstantBuffers(9, 1, p.m_matParamCB.GetAddressOf()); // b9 HeParams (WPO VS)
                        };
                        auto drawMatInstance = [&](const glm::mat4& model) {
                            uploadMatDraw(viewProj * model, model);
                            ctx->DrawIndexed(range.count, range.start, 0);
                            ++p.counters.draws;
                            p.counters.tris += range.count / 3;
                        };
                        D3D11_MAPPED_SUBRESOURCE im{};
                        if (lsDraw)
                        {
                            // The ground: HeParams as for any draw of the material, then the patches with the landscape's own
                            // blocks and images (D3D11Landscape::drawPatches); the index buffer it leaves is replaced by the
                            // next draw, the rest by the restore below.
                            uploadMatDraw(viewProj, glm::mat4(1.0f));
                            // (no far image in a page of the ground or in the ground image it is baked from)
                            lsDrawn = p.landscape.drawPatches(ctx, *lsDraw, viewProj, /*farImage=*/!m_editorCamera.rvtTileGround);
                        }
                        else if (dc.gpuArgs >= 0)
                        {
                            // A bucket of the camera cull: the twin over the cull's {mvp, model} slots, U.mvp = viewProj as for a batch.
                            if (shInst && shInst->vs && shInst->ps && shInst->il)
                            {
                                ctx->VSSetShader(shInst->vs.Get(), nullptr, 0);
                                ctx->PSSetShader(shInst->ps.Get(), nullptr, 0);
                                ctx->IASetInputLayout(shInst->il.Get());
                                uploadMatDraw(viewProj, glm::mat4(1.0f));
                                p.counters.draws += p.drawBuckets(ctx, p.m_cameraGpu, 0, 0, static_cast<uint32_t>(dc.gpuArgs), 1, dc.sectionIndex, /*twin=*/true);
                                ID3D11Buffer* nullVB = nullptr;
                                const UINT zero = 0;
                                ctx->IASetVertexBuffers(1, 1, &nullVB, &zero, &zero);
                            }
                        }
                        else if (shInst && shInst->vs && shInst->ps && shInst->il
                            && SUCCEEDED(ctx->Map(p.m_matInstVB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &im)))
                        {
                            // The batch: every model into m_matInstVB, ONE U with the
                            // batch-constant half (U.mvp = viewProj, the twin multiplies
                            // the model in), one instanced draw. The twin's VS/IL replace
                            // the plain ones bound above; the restore below puts the
                            // built-in pass's back, and vertex buffer 1 comes off.
                            const UINT instCount = static_cast<UINT>(dc.instanceTotal());
                            RenderSorter::copyInstanceModels(static_cast<uint8_t*>(im.pData), sizeof(glm::mat4), dc.instanceRun());
                            ctx->Unmap(p.m_matInstVB.Get(), 0);
                            const UINT instStride = sizeof(glm::mat4), instOffset = 0;
                            ctx->IASetVertexBuffers(1, 1, p.m_matInstVB.GetAddressOf(), &instStride, &instOffset);
                            ctx->VSSetShader(shInst->vs.Get(), nullptr, 0);
                            ctx->PSSetShader(shInst->ps.Get(), nullptr, 0);
                            ctx->IASetInputLayout(shInst->il.Get());
                            uploadMatDraw(viewProj, glm::mat4(1.0f));
                            ctx->DrawIndexedInstanced(range.count, instCount, range.start, 0, 0);
                            ++p.counters.draws;
                            p.counters.tris += (range.count / 3) * instCount;
                            ID3D11Buffer* nullVB = nullptr;
                            const UINT zero = 0;
                            ctx->IASetVertexBuffers(1, 1, &nullVB, &zero, &zero);
                        }
                        else if (dc.instanceTotal())
                            // No twin: each instance through the material path.
                            dc.forEachInstance(drawMatInstance);
                        else
                            drawMatInstance(dc.transform);

                        // ── CRITICAL: restore scene state for subsequent built-in draws ───
                        // The material path clobbered: VS/PS/IL, VS b1 (was perFrameCB, overwritten
                        // by U), PS b0 (was perObjectCB, overwritten by HeLighting), PS t2 (was
                        // aoSRV, overwritten by heTex0), and — since the GI port — PS t4..t6 +
                        // s2, which the built-in scene shader now reads (GI mask + probe
                        // atlases + linear-clamp sampler). VS b0 / PS b0 (perObject) and t0
                        // (albedo) are re-bound per draw by the built-in path, but PS b0 is
                        // restored here too since HeLighting overwrote it. And PS s0: the
                        // weightmap's clamp sampler sat there for the draw, the built-in
                        // shader's albedo sampler (p.sampler, set once per pass) goes back;
                        // t14 (heLandscapeWeights) comes off with it. And t17/t18/s1/s3:
                        // the DDGI atlases go, the built-in pass's local shadow atlas,
                        // cluster lights, AO point sampler and shadow sampler come back.
                        // And t15/t16: the sky cube comes off, the forward SSR result
                        // (uSSRFwd) goes back on t16.
                        if (matTess)
                        {
                            ctx->HSSetShader(nullptr, nullptr, 0);
                            ctx->DSSetShader(nullptr, nullptr, 0);
                            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                        }
                        HE::d3d11mat::RestoreAfterMaterialDraw(ctx, p.sampler.Get());
                        if (_usesRvt)
                        {
                            ID3D11ShaderResourceView* noRvt[4] = {};
                            ctx->PSSetShaderResources(HE::kRvtTableBinding, 4, noRvt);
                            ID3D11ShaderResourceView* noRvtCold[3] = {};
                            ctx->PSSetShaderResources(HE::kRvtAlbedoColdBinding, 3, noRvtCold);
                        }
                        HE::d3d11mat::RestoreBuiltinSkyEnvAOSlots(ctx, ssrSRV);
                        HE::d3d11mat::RestoreAfterGIReflFwd(ctx); // t32 off; the built-in shader never reads it
                        HE::d3d11mat::RestoreAfterFogVolume(ctx); // t34 off; the built-in shader never reads it
                        {
                            HE::d3d11mat::BuiltinGISlots builtin;
                            builtin.localShadowArray = localShadowSrv_;
                            builtin.clusterLights    = clustered ? p.clusterLightSRV.Get() : nullptr;
                            builtin.pointSampler     = p.pointSampler.Get();
                            builtin.shadowSampler    = p.shadowSampler.Get();
                            HE::d3d11mat::RestoreBuiltinGISlots(ctx, builtin);
                        }
                        ctx->VSSetShader(p.vs.Get(), nullptr, 0);
                        ctx->PSSetShader(builtinPS, nullptr, 0); // PSMain, or GBufPS in the G-buffer pass
                        ctx->IASetInputLayout(p.inputLayout.Get());
                        ctx->VSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
                        ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
                        ctx->PSSetShaderResources(2, 1, &aoSRV); // t2 = AO (unoccluded white when off)
                        {
                            ID3D11ShaderResourceView* giSrvs[4] = {
                                giShadingActive ? giShadowSRV      : p.whiteSRV.Get(),
                                giShadingActive ? p.giIrrSRV.Get() : p.whiteSRV.Get(),
                                giShadingActive ? p.giVisSRV.Get() : p.whiteSRV.Get(),
                                (giShadingActive && p.giLocalMaskSRV) ? p.giLocalMaskSRV.Get()
                                                                      : p.whiteSRV.Get() };
                            ctx->PSSetShaderResources(4, 4, giSrvs);
                            if (p.giLinearClamp)
                                ctx->PSSetSamplers(2, 1, p.giLinearClamp.GetAddressOf());
                        }
                        return;
                    }
                }
            }
            if (lsDraw) return;   // no material shaders for the landscape: the caller draws its fixed blend, never a mesh
            // Base color: an explicit MaterialComponent override (dc.materialAssetId), once its
            // material is loaded, fully replaces the mesh's baked texture — even to flat.
            ID3D11ShaderResourceView* albedo = m.texture.Get(); // baked (may be null)
            ID3D11ShaderResourceView* ovr = nullptr;
            if (p.resolveMaterialOverride(dc.materialAssetId, m_contentManager, ovr))
                albedo = ovr; // override replaces the baked texture (null = flat)
            const float hasTex = albedo ? 1.0f : 0.0f;
            ID3D11ShaderResourceView* srv = albedo ? albedo : p.dummyTexture.Get();
            ctx->PSSetShaderResources(0, 1, &srv);
            // The colour the built-in shader gets. Forward keeps D3D11's own rule
            // (the draw's baseColor, which stays RenderObject's white default for a
            // mesh without a loaded material). The G-buffer takes GL's and Metal's
            // (kGBufFS / gbufferMain, Thema 150): no material → 0.55 grey, or 1.0
            // under a texture GBufPS multiplies in; the instance tint folded in.
            // The deferred resolve then shades it with heLitP exactly like they do
            // — measured on the RTX 4070, the white default alone put D3D11's
            // deferred floor 22.7/255 above GL's (docs §10.6).
            glm::vec3 drawBase = dc.baseColor;
            if (gbufferPass)
            {
                const bool hasMat = m_contentManager && dc.materialAssetId != HE::UUID{}
                                 && m_contentManager->getMaterial(dc.materialAssetId);
                if (!hasMat) drawBase = albedo ? glm::vec3(1.0f) : glm::vec3(0.55f);
                drawBase *= glm::vec3(dc.instanceTint);
            }
            if (dc.gpuArgs >= 0)
            {
                // A bucket of the GPU cull (planCameraGpu): view 0's slice of its survivors at t3, one indirect draw of the pooled
                // mesh; the colour, PBR and shadow flag are the bucket's, the same for every instance in it.
                uploadObject(glm::mat4(1.0f), glm::mat4(1.0f), drawBase, hasTex, dc.metallic, dc.roughness, dc.opacity,
                             dc.receivesShadow ? 0.0f : 1.0f);
                p.counters.draws += p.drawCullBucket(ctx, p.m_cameraGpu, 0, static_cast<uint32_t>(dc.gpuArgs), dc.sectionIndex, p.vsInstanced.Get(), p.vs.Get());
                return;
            }
            m.bind(ctx);
            if (dc.instanceTotal())
            {
                static_assert(D3D11RendererImpl::k_instStride == 2 * sizeof(glm::mat4),
                              "instance stride must be mvp+model");
                const UINT count = static_cast<UINT>(dc.instanceTotal());
                const bool fits = allowInstancing && p.vsInstanced && p.instanceSRV
                                  && count <= p.k_maxInstances;
                if (fits)
                {
                    // A3: upload every instance's {mvp,model} to the structured buffer …
                    D3D11_MAPPED_SUBRESOURCE im{};
                    if (SUCCEEDED(ctx->Map(p.instanceSB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &im)))
                    {
                        RenderSorter::fillInstancePairs(static_cast<uint8_t*>(im.pData), dc.instanceRun(),
                            [&](const glm::mat4& t, glm::mat4* pair) {
                                pair[0] = viewProj * t;   // mvp, model (column-major)
                                pair[1] = t;
                            });
                        ctx->Unmap(p.instanceSB.Get(), 0);
                    }
                    // … one PerObject CB (batch-constant colour/pbr; the instanced VS reads
                    // mvp/model from t3) … then ONE instanced draw.
                    uploadObject(glm::mat4(1.0f), glm::mat4(1.0f), drawBase, hasTex,
                                 dc.metallic, dc.roughness, dc.opacity,
                                 dc.receivesShadow ? 0.0f : 1.0f);
                    ctx->VSSetShader(p.vsInstanced.Get(), nullptr, 0);
                    p.bindInstanceIds(ctx);
                    ctx->VSSetShaderResources(3, 1, p.instanceSRV.GetAddressOf());
                    ctx->DrawIndexedInstanced(range.count, count, range.start, 0, 0);
                    // Restore the non-instanced VS and unbind t3 before the next draw/Map.
                    ctx->VSSetShader(p.vs.Get(), nullptr, 0);
                    ID3D11ShaderResourceView* nullSRV = nullptr;
                    ctx->VSSetShaderResources(3, 1, &nullSRV);
                    ++p.counters.draws;
                    p.counters.tris += (range.count / 3) * count;
                }
                else
                {
                    dc.forEachInstance([&](const glm::mat4& t) { // fallback: transparent / ring full
                        uploadObject(viewProj * t, t, drawBase, hasTex,
                                     dc.metallic, dc.roughness, dc.opacity,
                                     dc.receivesShadow ? 0.0f : 1.0f);
                        ctx->DrawIndexed(range.count, range.start, 0);
                        ++p.counters.draws;
                        p.counters.tris += range.count / 3;
                    });
                }
            }
            else {
                uploadObject(viewProj * dc.transform, dc.transform,
                             drawBase, hasTex, dc.metallic, dc.roughness, dc.opacity,
                             dc.receivesShadow ? 0.0f : 1.0f);
                ctx->DrawIndexed(range.count, range.start, 0);
                ++p.counters.draws;
                p.counters.tris += range.count / 3;
            }
        };

        // The tile landscape's ground through its material (drawDC with lsDraw): `gbuffer` = into the G-buffer pass that is
        // bound, with the material's G-buffer tail; else lit, forward. False when it has no material or no variant builds.
        bool groundInGBuffer = false;
        auto drawGroundMaterial = [&](bool gbuffer) -> bool
        {
            // A virtual texture page of meshes: the ground stays out of it (and so does the fixed blend).
            const bool page = m_editorCamera.rvtSlot >= 0;
            if (page && !m_editorCamera.rvtTileGround) return true;
            if (!(p.landscapeFrameLive && p.m_matReady && m_contentManager && p.landscapeFrame.materialId != HE::UUID{})) return false;
            const HE::LandscapeRenderFrame& lf = p.landscapeFrame;
            if (!lf.materialPath.empty() && lf.materialId != p.landscapeMaterialLoadTried && !m_contentManager->getMaterial(lf.materialId))
            {
                p.landscapeMaterialLoadTried = lf.materialId;   // the texture group's material is named by no entity: from its path, once
                if (!m_contentManager->resolveMaterialRef(lf.materialId, lf.materialPath)) m_contentManager->loadAsset(lf.materialPath);
            }
            const bool wasGBuffer = gbufferPass, wasInstancing = allowInstancing;
            gbufferPass = gbuffer;
            allowInstancing = false;
            const auto drawWith = [&](const HE::UUID& material, const HE::LandscapeRenderFrame& frame) -> bool
            {
                if (frame.patches.empty()) return false;
                DrawCall ground;
                ground.materialAssetId = material;
                lsDraw = &frame;
                lsDrawn = false;
                drawDC(ground);
                lsDraw = nullptr;
                return lsDrawn;
            };
            // The ground image the far image is baked from (Capabilities::landscapeGroundImage: rvtTileGround, no slot): the
            // view drawn on the whole ground, never from the pages or the far image itself.
            const bool groundImage = !page && m_editorCamera.rvtTileGround;
            // What is drawn: on a page of the ground (rvtTileGround) the layer's view; else the extractor's derived material
            // where the landscape's own cannot be drawn (RenderWorld::tileLandscapeMaterial), else the landscape's own.
            const HE::UUID own = (page || groundImage) ? m_editorCamera.rvtMaterial
                               : p.m_renderWorld.tileLandscapeMaterial != HE::UUID{} ? p.m_renderWorld.tileLandscapeMaterial : lf.materialId;
            // Under a virtual texture (SetRvtTileGround) the patches inside its rectangle are drawn with the consumer, which
            // reads the pages; when the consumer's variant does not build they go back to the ground's own material.
            HE::LandscapeRenderFrame rest = lf, paged = lf;
            paged.patches.clear();
            bool any = false;
            if (!page && !groundImage && m_tileRvtConsumer != HE::UUID{} && p.rvtPoolSRV[0] && p.rvtTables.count(m_tileRvtConsumer))
            {
                HE::splitRvtTilePatches(rest, m_tileRvtMin, m_tileRvtMax, m_tileRvtNearM, paged.patches);
                if (drawWith(m_tileRvtConsumer, paged)) any = true;
                else rest.patches.insert(rest.patches.end(), paged.patches.begin(), paged.patches.end());
            }
            // The second tier (SetRvtTileGroundFar): of what is left, the patches inside its rectangle read its coarser pages.
            if (!page && !groundImage && m_tileRvtFarConsumer != HE::UUID{} && p.rvtPoolSRV[0] && p.rvtTables.count(m_tileRvtFarConsumer))
            {
                HE::LandscapeRenderFrame outer = lf;
                outer.patches.clear();
                HE::splitRvtTilePatchesFar(rest, m_tileRvtFarMin, m_tileRvtFarMax, paged.patches, outer.patches);
                if (drawWith(m_tileRvtFarConsumer, outer)) any = true;
                else rest.patches.insert(rest.patches.end(), outer.patches.begin(), outer.patches.end());
            }
            if (drawWith(own, rest)) any = true;
            gbufferPass = wasGBuffer;
            allowInstancing = wasInstancing;
            lsDrawn = any;
            return any;
        };

        // Decals into GB0 when this frame is deferred and the variant built;
        // otherwise the forward decal over the lit colour, as before.
        const bool gbDecals = deferredActive && !p.m_renderWorld.decals.empty()
                           && p.EnsureDecalPipeline() && p.decalGBufPS;
        if (!deferredActive)
            for (const DrawCall* dc : opaqueDCs) drawDC(*dc);
        else
        {
            // ── Deferred (Thema 150): G-buffer pass → lighting resolve → forward
            // replay. The sky is already in the HDR target (drawn first, no depth
            // write) and stays: the resolve discards the far depth (d <= 0, reversed-Z), and nothing between
            // here and there clears or binds the HDR target.
            ComPtr<ID3D11RenderTargetView> sceneRTV;
            ComPtr<ID3D11DepthStencilView> sceneDSV;
            ctx->OMGetRenderTargets(1, sceneRTV.GetAddressOf(), sceneDSV.GetAddressOf());

            // G-buffer pass: three MRTs + the scene depth, which this pass fills
            // (it was cleared at the top of the frame and nothing wrote it yet —
            // the SSAO/GI pre-passes have depth targets of their own). Clear
            // values are GL's: GB1 = an encoded +Z normal, mid rough/spec.
            ID3D11RenderTargetView* gbRtvs[3] = { p.gbRTV[0].Get(), p.gbRTV[1].Get(), p.gbRTV[2].Get() };
            ctx->OMSetRenderTargets(3, gbRtvs, sceneDSV.Get());
            const float gbClear0[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            const float gbClear1[4] = { 0.5f, 0.5f, 1.0f, 0.5f };
            ctx->ClearRenderTargetView(gbRtvs[0], gbClear0);
            ctx->ClearRenderTargetView(gbRtvs[1], gbClear1);
            ctx->ClearRenderTargetView(gbRtvs[2], gbClear0);
            builtinPS   = p.gbufferPS.Get();
            gbufferPass = true;
            ctx->PSSetShader(builtinPS, nullptr, 0);
            for (const DrawCall* dc : opaqueDCs) drawDC(*dc);
            // The tile landscape's ground into the G-buffer with its material's G-buffer tail (Thema 326), so the resolve lights
            // it with everything else; without a variant it is drawn forward after the resolve, as before.
            if (HE::landscapeD3dPassesOn() && HE::landscapePassesOn()) groundInGBuffer = drawGroundMaterial(true);
            gbufferPass = false;
            builtinPS   = p.ps.Get();

            // ── Decals into GB0 (step 5): after the geometry, before the resolve
            // reads the attributes — GL's slot. The decal colour becomes base
            // colour and is lit like everything else (shadows, point lights, GI,
            // SSR); the forward tail below then skips its self-lit decal.
            if (gbDecals)
                p.EncodeDecals(ctx, viewProj, width, height, m_contentManager, /*intoGBuffer=*/true);

            // ── Lighting resolve: fullscreen, into the HDR target. The depth
            // comes OFF the output merger before its SRV goes on — D3D11 silently
            // unbinds one of the two otherwise (EncodeDecals' rule).
            ID3D11RenderTargetView* hdrOnly = sceneRTV.Get();
            ctx->OMSetRenderTargets(1, &hdrOnly, nullptr);
            {
                using MSL = HE::MaterialShaderLibrary;
                // The resolve's OWN lighting block: the frame's graph-material
                // fill, specular AA off (its "normal" is a G-buffer texel whose
                // derivative jumps at every silhouette — plan §10.7 #1), and in
                // the clustered variant a directional-only window (heLitP walks
                // the whole window; the point/spot lights come from the lists).
                // A separate CB: the forward replay below still needs the full one.
                MSL::Lighting rl = frameMatLight;
                rl.specAA[1] = 0.0f;
                // SSR (step 5): the forward trace result through heLitP's
                // heSSRFwd stage, the stage Vulkan's graph materials already use.
                // The gate goes into THIS block only — frameMatLight keeps
                // ssr.x = 0, because the replay and the transparent graph draws
                // have nothing bound on t31 (their forward SSR is plan C5).
                // giParams.xy is the viewport here, the lookup's divisor.
                if (ssrActive)
                {
                    rl.ssr[0] = 1.0f;
                    rl.ssr[1] = p.ssrIntensity;
                    rl.ssr[2] = p.ssrMaxRoughness;
                    rl.ssr[3] = 0.0f;
                }
                MSL::ResolveUniforms ru;
                // World-pos reconstruction from the depth this frame rasterised
                // with: the JITTERED viewProj (§10.7 #3), and the decal pass's
                // convention — the stored depth IS the reversed-Z ndc z of that
                // matrix (scale 1, bias 0), and
                // SV_Position.y counts from the top while NDC y points up (-1).
                const glm::mat4 invViewProj = glm::inverse(viewProj);
                std::memcpy(ru.invViewProj, &invViewProj[0][0], 16 * sizeof(float));
                ru.depthParams[0] = -1.0f;
                ru.depthParams[1] =  1.0f;
                ru.depthParams[2] =  0.0f;
                ru.depthParams[3] = static_cast<float>(HE::viewModeGBufferIndex(m_viewMode));
                ID3D11PixelShader* resolvePS = p.resolvePS.Get();
                if (matClustered && p.resolveClusteredPS)
                {
                    // The raw lists on t24..t26 are the ones uploadClusters bound
                    // with this frame's GI decision (fillPerFrame above).
                    resolvePS = p.resolveClusteredPS.Get();
                    HE::FillMaterialDirectionalWindow(p.m_renderWorld, rl);
                    for (int c = 0; c < 4; ++c)
                    {
                        ru.clusterParams[c] = frameClusters.params[c];
                        ru.clusterCamFwd[c] = frameClusters.camFwd[c];
                    }
                }
                D3D11_MAPPED_SUBRESOURCE mr{};
                if (SUCCEEDED(ctx->Map(p.resolveLightCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mr)))
                {
                    std::memcpy(mr.pData, &rl, sizeof(rl));
                    ctx->Unmap(p.resolveLightCB.Get(), 0);
                }
                if (SUCCEEDED(ctx->Map(p.resolveCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mr)))
                {
                    std::memcpy(mr.pData, &ru, sizeof(ru));
                    ctx->Unmap(p.resolveCB.Get(), 0);
                }
                ctx->PSSetConstantBuffers(0, 1, p.resolveLightCB.GetAddressOf());          // b0 HeLighting
                ctx->PSSetConstantBuffers(MSL::kHlslResolveUboReg, 1, p.resolveCB.GetAddressOf()); // b4 HeResolve

                // G-buffer + depth on t27..t30, one point/clamp sampler on their
                // four sampler registers.
                static_assert(MSL::kHlslResolveGB1Reg == MSL::kHlslResolveGB0Reg + 1 &&
                              MSL::kHlslResolveGB2Reg == MSL::kHlslResolveGB0Reg + 2 &&
                              MSL::kHlslResolveDepthReg == MSL::kHlslResolveGB0Reg + 3,
                              "the resolve's inputs are one contiguous t-range");
                ID3D11ShaderResourceView* gbIn[4] = { p.gbSRV[0].Get(), p.gbSRV[1].Get(),
                                                      p.gbSRV[2].Get(), deferredDepthSRV };
                ctx->PSSetShaderResources(MSL::kHlslResolveGB0Reg, 4, gbIn);
                ID3D11SamplerState* pc = p.gbPointClamp.Get();
                for (int s : { MSL::kHlslResolveGB0Sampler, MSL::kHlslResolveGB1Sampler,
                               MSL::kHlslResolveGB2Sampler, MSL::kHlslResolveDepthSampler })
                    ctx->PSSetSamplers(static_cast<UINT>(s), 1, &pc);
                // The preamble's inputs on the material registers. t10..t13 (GI
                // masks, CSM, local atlas) are already there from the scene
                // setup above; sky cube + AO and the DDGI atlases go on exactly
                // as for a graph-material draw, and come off again below.
                HE::d3d11mat::BindSkyEnvAndAO(ctx,
                    p.m_skyEnvValid ? p.m_skyEnvSRV.Get() : nullptr,
                    aoSRV, p.m_matWeightSampler.Get());
                HE::d3d11mat::BindDDGIAtlases(ctx,
                    giShadingActive ? p.giIrrSRV.Get() : p.whiteSRV.Get(),
                    giShadingActive ? p.giVisSRV.Get() : p.whiteSRV.Get(),
                    p.m_matWeightSampler.Get());
                // heSSRFwd on its pinned t31/s8 (kHlslMaterialPins). The trace
                // sampler: linear clamp, the one the built-in uSSRFwd lookup uses.
                constexpr UINT kSSRFwdReg = 31, kSSRFwdSampler = 8;
                if (ssrActive)
                {
                    ctx->PSSetShaderResources(kSSRFwdReg, 1, &ssrSRV);
                    ctx->PSSetSamplers(kSSRFwdSampler, 1, p.ssrLinearClamp.GetAddressOf());
                }
                // heGIReflFwd (t32/s9, Thema 191 step 2): same shape as heSSRFwd
                // above, for the G-buffer-shaded opaque graph materials this
                // resolve lights. Restored below with the rest of the block.
                HE::d3d11mat::BindGIReflFwd(ctx, giReflSRV, p.giLinearClamp.Get());

                ctx->IASetInputLayout(nullptr);
                ID3D11Buffer* noVB = nullptr; UINT zero = 0;
                ctx->IASetVertexBuffers(0, 1, &noVB, &zero, &zero);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(p.resolveVS.Get(), nullptr, 0);
                ctx->PSSetShader(resolvePS, nullptr, 0);
                ctx->RSSetState(p.fsRastState.Get());
                ctx->OMSetDepthStencilState(p.noDepthDSS.Get(), 0);
                ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
                ctx->Draw(3, 0);
                ++p.counters.draws;
                static bool s_resolveLogged = false; // the runtime witness on Windows
                if (!s_resolveLogged)
                {
                    s_resolveLogged = true;
                    HE_LOG_INFO(RHI, "D3D11Renderer: deferred frame (%dx%d, %s resolve, G-buffer view %d)",
                                width, height, resolvePS == p.resolveClusteredPS.Get() ? "clustered" : "8-light",
                                HE::viewModeGBufferIndex(m_viewMode));
                }

                // Give the built-in pass its registers back: the inputs off (the
                // depth SRV BEFORE the DSV returns), t15/t16 and t17/t18/s1/s3 as
                // after a material draw, s2 = the built-in GI/SSR linear clamp,
                // b0 = PerObject.
                ID3D11ShaderResourceView* noIn[4] = {};
                ctx->PSSetShaderResources(MSL::kHlslResolveGB0Reg, 4, noIn);
                if (ssrActive) // the next frame's trace renders into it again
                    ctx->PSSetShaderResources(kSSRFwdReg, 1, noIn);
                HE::d3d11mat::RestoreBuiltinSkyEnvAOSlots(ctx, ssrSRV);
                HE::d3d11mat::RestoreAfterGIReflFwd(ctx); // t32 off; the built-in shader never reads it
                {
                    HE::d3d11mat::BuiltinGISlots builtin;
                    builtin.localShadowArray = localShadowSrv_;
                    builtin.clusterLights    = clustered ? p.clusterLightSRV.Get() : nullptr;
                    builtin.pointSampler     = p.pointSampler.Get();
                    builtin.shadowSampler    = p.shadowSampler.Get();
                    HE::d3d11mat::RestoreBuiltinGISlots(ctx, builtin);
                }
                if (p.giLinearClamp)
                    ctx->PSSetSamplers(2, 1, p.giLinearClamp.GetAddressOf());
                ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
            }
            ctx->OMSetRenderTargets(1, &hdrOnly, sceneDSV.Get());
            ctx->IASetInputLayout(p.inputLayout.Get());
            ctx->VSSetShader(p.vs.Get(), nullptr, 0);
            ctx->PSSetShader(p.ps.Get(), nullptr, 0);
            ctx->RSSetState(p.rasterState.Get());
            ctx->OMSetDepthStencilState(p.depthState.Get(), 0);

            // Forward replay: graph materials without a G-buffer variant, lit by
            // their own forward shader against the G-buffer depth (test + write).
            for (const DrawCall* dc : deferredForwardDCs) drawDC(*dc);
        }

        // ── Skinned mesh pass ─────────────────────────────────────────────────
        // Shares PSMain (lighting + shadow + AO) already bound above.
        // Only the VS and input layout change; the rest of the pipeline is kept.
        if (p.skinnedVS && !cmds.skinnedDrawCalls().empty())
        {
            ctx->VSSetShader(p.skinnedVS.Get(), nullptr, 0);
            ctx->IASetInputLayout(p.skinnedLayout.Get());
            ctx->VSSetConstantBuffers(2, 1, p.bonesCB.GetAddressOf());

            constexpr int kMaxBones = 128;
            std::vector<glm::mat4> boneScratch(kMaxBones, glm::mat4(1.0f));

            size_t skinCursor = 0;   // the skinned object of each call (their cut)
            for (const SkinnedDrawCall& dc : cmds.skinnedDrawCalls())
            {
                const int32_t cutObj = p.m_skinClu.S.on ? p.skinObjectOf(dc, skinCursor) : -1;
                const GpuSkeletalMesh* sm = p.resolveSkeletalMesh(dc.meshAssetId, m_contentManager);
                if (!sm || !sm->vb || !sm->ib) continue;

                // Base color: MaterialComponent override wins over the baked texture (see drawDC).
                ID3D11ShaderResourceView* albedo = sm->srv.Get(); // baked (may be null)
                ID3D11ShaderResourceView* ovr = nullptr;
                if (p.resolveMaterialOverride(dc.materialAssetId, m_contentManager, ovr))
                    albedo = ovr;

                // Upload bone matrices to b2
                std::fill(boneScratch.begin(), boneScratch.end(), glm::mat4(1.0f));
                const int n = std::min(static_cast<int>(dc.boneMatrices.size()), kMaxBones);
                if (n > 0) std::copy_n(dc.boneMatrices.begin(), n, boneScratch.begin());
                {
                    D3D11_MAPPED_SUBRESOURCE mr{};
                    if (SUCCEEDED(ctx->Map(p.bonesCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mr)))
                    {
                        std::memcpy(mr.pData, boneScratch.data(), kMaxBones * sizeof(glm::mat4));
                        ctx->Unmap(p.bonesCB.Get(), 0);
                    }
                }

                // Per-object CB (reuse the uploadObject lambda in scope)
                const float hasTex = albedo ? 1.0f : 0.0f;
                uploadObject(viewProj * dc.transform, dc.transform,
                             dc.baseColor, hasTex, dc.metallic, dc.roughness, dc.opacity,
                             dc.receivesShadow ? 0.0f : 1.0f);

                // Bind three vertex buffer slots
                const UINT strides[3] = { 32u, 16u, 16u };
                const UINT offs[3]    = { 0u, 0u, 0u };
                ID3D11Buffer* vbs[3] = { sm->vb.Get(), sm->boneIdVb.Get(), sm->boneWgtVb.Get() };
                ctx->IASetVertexBuffers(0, 3, vbs, strides, offs);
                ctx->IASetIndexBuffer(sm->ib.Get(), DXGI_FORMAT_R32_UINT, 0);

                ID3D11ShaderResourceView* albedoSrv = albedo ? albedo : p.dummyTexture.Get();
                ctx->PSSetShaderResources(0, 1, &albedoSrv);

                // Section or whole — a multi-section skinned mesh arrives as one
                // SkinnedDrawCall per slot (GeometryPass), each with its range.
                const D3D11IndexRange range = DrawIndexRange(dc, static_cast<UINT>(sm->indexCount));
                if (range.count == 0 || p.drawSkinCut(ctx, cutObj, dc.sectionIndex)) continue;
                ctx->DrawIndexed(range.count, range.start, 0);
                ++p.counters.draws;
                p.counters.tris += static_cast<uint32_t>(range.count / 3);
            }

            // Restore scene VS + layout for the transparent pass
            ctx->VSSetShader(p.vs.Get(), nullptr, 0);
            ctx->IASetInputLayout(p.inputLayout.Get());
        }

        // ── World-scale landscape (Thema 326): after the opaque geometry (and, on a deferred frame, the resolve), depth-tested into the same
        // target. Puts every piece of context state it sets back, so the transparent pass and the decals find what they expect.
        // With its material when it has one whose landscape variant builds (drawDC with lsDraw): lit, shadowed and fogged like any
        // other surface of that material. Else, and on the paths that leave DrawScene before this pass, the fixed blend.
        // On a deferred frame the G-buffer pass has drawn it already and the resolve has lit it (groundInGBuffer).
        if (!groundInGBuffer && !drawGroundMaterial(false)) drawLandscape();

        // ── TAA velocity (A2): screen-space motion of the opaque geometry, right
        // after the passes whose depth it tests against and before the decals
        // (which bind that depth as an SRV). Self-restoring.
        if (p.taaFrame && p.taaVelocityRTV)
            p.renderTaaVelocity(ctx, viewProjClean, viewProj, m_contentManager);

        // ── Screen-space decals ──────────────────────────────────────────────
        // After all opaque geometry (its depth is what the decal projects onto)
        // and before the transparent draws — the slot Metal and GL use for their
        // G-buffer decals. Self-restoring; a frame without decals costs one
        // empty() check.
        // A deferred frame put them into GB0 already (gbDecals).
        if (!gbDecals)
            p.EncodeDecals(ctx, viewProj, width, height, m_contentManager);

        // ── Clouds over the opaque geometry ──────────────────────────────────
        // The sky went in first, so its 3D clouds back only the pixels the geometry left empty.
        // Now that the opaque depth is final (and the decals are on it), the same sky's cloud
        // slab is marched up to each surface and blended over the lit scene — before the
        // transparent draws, which belong in front of the clouds' own surface only where they
        // are. Same jittered matrix and clock as the sky draw. Self-restoring.
        //
        // The transparent draws write no depth, so the composite cannot see them. What it can be
        // told is a per-draw fact (HE::transparentBehindClouds): a draw wholly on the far side of the
        // deck from the camera has ALL of the clouds in front of it. Those are drawn FIRST, so the
        // composite covers them; the rest follow it, in front of the clouds, as before. Each group
        // keeps its back-to-front order (stable partition of the sorted list). Only on a frame whose
        // composite really runs: every other frame has the single pass it always had.
        const bool cloudsRun = p.cloudCompositeReady(ctx, m_environment);
        auto drawBehindClouds = [&](const DrawCall& dc) -> bool
        {
            // A trail: its own bounds. Anything else: the mesh's bounds under each instance's transform
            // (a batch is one draw, so it is "behind" only if EVERY instance is).
            if (auto rb = ribbonBoundsByDC.find(&dc); rb != ribbonBoundsByDC.end())
                return rb->second.isValid()
                    && HE::transparentBehindClouds(m_environment, camPos.y, rb->second.min.y, rb->second.max.y);
            const GpuMesh* mesh = p.resolveMesh(dc.meshAssetId, m_contentManager);
            if (!mesh) return false;
            bool any = false, all = true;
            auto test = [&](const glm::mat4& t)
            {
                if (!all) return;
                any = true;
                if (!HE::transparentBehindClouds(m_environment, camPos, mesh->localBounds, t)) all = false;
            };
            if (dc.instanceTotal() > 0) dc.forEachInstance(test); else test(dc.transform);
            return any && all;
        };
        auto behindEnd = transparentDCs.end();
        if (cloudsRun && !transparentDCs.empty())
            behindEnd = std::stable_partition(transparentDCs.begin(), transparentDCs.end(),
                                              [&](const DrawCall* dc) { return drawBehindClouds(*dc); });
        // One group of the sorted list, with the blend + depth state the transparent pass has always
        // used. Set per group: the composite between them restores its own state, not this one.
        auto drawTransparentGroup = [&](std::vector<const DrawCall*>::iterator first,
                                        std::vector<const DrawCall*>::iterator last)
        {
            if (first == last) return;
            allowInstancing = false; // transparent batches keep the per-instance loop (blend + depth sort)
            ctx->OMSetBlendState(p.alphaBlendState.Get(), nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(p.depthReadOnlyState.Get(), 0);
            for (; first != last; ++first) drawDC(**first);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(p.depthState.Get(), 0);
        };
        // Volumetric fog Apply (Thema 225 step 8): full-screen blend of the integrated volume onto the
        // finished opaque scene + decals, at the Decals -> Transparent seam — the translucent draws that
        // follow read the volume themselves (heApplyFogT). BEFORE the clouds over the geometry: the Apply
        // leaves the sky's clouds unfogged, so the clouds in front of a surface are laid over the fogged
        // surface, not fogged with it. No-op whenever p.m_fogFrameActive is false.
        p.RenderFogApply(ctx, width, height);
        drawTransparentGroup(transparentDCs.begin(), behindEnd);   // behind the deck (empty unless the composite runs)
        {
            // The sky draw's matrix: the camera's rotation alone (HE::SkyViewProj), on the frame's jitter grid.
            const glm::mat4 skyVPClean = HE::SkyViewProj(p.m_renderWorld.camera.projection, p.m_renderWorld.camera.view);
            const glm::mat4 skyVP = p.taaFrame ? HE::taaJitteredViewProj(skyVPClean, p.taaJitter, width, height) : skyVPClean;
            // The shader reads the reversed-Z depth as z = 1 - d (HE_REVERSED_Z), so it unprojects with the sky's STANDARD 0..1
            // matrix (kD3DClipFix, like Vulkan's kVulkanClipFix); the sky draw above keeps the GL one (it writes no depth).
            p.drawCloudsOverGeometry(ctx, glm::inverse(HE::kD3DClipFix * skyVP), p.m_renderWorld.sunDirection,
                                     m_environment, p.m_renderWorld.camera.position, p.m_wallTime);
        }
        drawTransparentGroup(behindEnd, transparentDCs.end());     // everything else, in front of the clouds
        // Debug lines on top of geometry, before post-process
        if (!p.m_debugLines.empty())
            p.drawDebugLines(ctx, viewProj, p.m_debugLines);
        // Forward SSR: keep a full-res copy of the finished HDR frame (opaque +
        // sky + transparency) — NEXT frame's trace reprojects its hits into it.
        // Taken here, at the very end of the geometry pass, for the same reason
        // Metal takes it after its scene encoder: earlier and the reflection
        // would show a half-drawn world. The colour target comes off the output
        // merger first — CopyResource must not race a bound RTV.
        if (ssrFrameActive)
        {
            ID3D11RenderTargetView* n = nullptr;
            ctx->OMSetRenderTargets(1, &n, nullptr);
            p.captureSSRColorHistory();
        }
        // Unbind the AO and the reflection SRV before leaving: t16 names a
        // texture that is a render target again in the next frame's trace.
        { ID3D11ShaderResourceView* nullAO = nullptr; ctx->PSSetShaderResources(2, 1, &nullAO);
          ctx->PSSetShaderResources(16, 1, &nullAO); }
    });
}

// The offscreen viewport frame, up to the RGBA8 viewport texture ImGui samples.
// Render() follows it with the swapchain part (ImGui overlay, Present);
// RenderSceneImage() follows it with a readback instead.
void D3D11Renderer::DrawViewportFrame()
{
    HE_PROFILE_SCOPE_N("DrawViewportFrame");
    auto& p = *m_impl;
    const float bgColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

    // The scene and the post chain run at sw x sh: the viewport's size, or less below a render scale of 1 (FSR 1 at the
    // end of the chain brings it up). The UI draws at the viewport's size (uivp).
    const uint32_t sw = p.sceneW, sh = p.sceneH;
    const bool fsr1 = p.sceneScaled() && p.fsr1InRTV && p.fsr1MidRTV;
    D3D11_VIEWPORT vvp{};
    vvp.Width    = static_cast<float>(sw);
    vvp.Height   = static_cast<float>(sh);
    vvp.MaxDepth = 1.0f;
    D3D11_VIEWPORT uivp = vvp;
    uivp.Width   = static_cast<float>(p.viewportW);
    uivp.Height  = static_cast<float>(p.viewportH);

    // When PostFX is available, render geometry into the RGBA16F HDR target;
    // otherwise fall back to the RGBA8 viewport target directly.
    const bool useHDR = p.postFxReady && p.hdrRTV && p.ldrRTV && p.viewportRTV;
    ID3D11RenderTargetView* sceneRTV = useHDR ? p.hdrRTV.Get() : p.viewportRTV.Get();
    // A scene-size depth under the viewport-size target, or nothing to bring the scene up: not drawn (not reached in
    // practice, sceneSizeFor needs the post chain and FSR 1).
    if (p.sceneScaled() && (!useHDR || !fsr1)) return;

    // TAA runs only where this frame's post chain resolves it. Its targets are
    // freed as soon as the mode is off, and the history with them — a stale one
    // would blend against a different world the moment TAA comes back on.
    // DLSS takes TAA's jitter and velocity (its history is the unused part of the targets).
    p.taaFrame = useHDR && (p.aaMethod == HE::AAMethod::TAA || p.dlssFrame()) && p.taaReady()
              && p.ensureTaaTargets(sw, sh);
    if (!p.taaFrame && p.taaHistoryTex[0])
    {
        p.destroyTaaTargets();
        p.taaJitter = glm::vec2(0.0f);
    }
    if (p.taaFrame)
    {
        const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };   // zero = "did not move"
        p.context->ClearRenderTargetView(p.taaVelocityRTV.Get(), zero);
    }

    p.context->OMSetRenderTargets(1, &sceneRTV, p.viewportDSV.Get());
    p.context->ClearRenderTargetView(sceneRTV, bgColor);
    p.context->ClearDepthStencilView(p.viewportDSV.Get(),
                                     D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);   // reversed-Z far
    p.context->RSSetViewports(1, &vvp);
    // FSR 1's mip bias (AMD's FSR 1 guidance: log2(render / display), no -1), for this scene draw only.
    static const bool s_noMipBias = [] { const char* e = std::getenv("HE_FSR_MIPBIAS"); return e && *e == '0'; }();
    p.texBias = (fsr1 && !s_noMipBias) ? std::log2(float(sw) / float(p.viewportW)) : 0.0f;
    DrawScene(static_cast<int>(sw), static_cast<int>(sh));
    p.texBias = 0.0f;

    if (useHDR)
    {
        // Unbind the HDR RT before using it as an SRV.
        { ID3D11RenderTargetView* n = nullptr; p.context->OMSetRenderTargets(1, &n, nullptr); }

        // Underwater fog (Thema 185 Schritt 2): alpha-blended straight onto hdrRTV,
        // before bloom samples it (so a bright light seen through murky water
        // blooms less, not more). Skipped whole on a dry frame — the only cost a
        // scene without water pays is this one branch. See kUnderwaterFogHLSL
        // (HlslSources.h) for the per-pixel math.
        const UnderwaterCameraData& uwCam = p.m_renderWorld.underwaterCamera;

        // Underwater caustics (Thema 185 Schritt 3), BEFORE the fog so the fog swallows the
        // net with distance: light redistributed on hdrRTV by the fog's own blend state
        // (ONE/INV_SRC_ALPHA: dst' = rgb + dst * (1 - a), the cells' share in a, Thema 205).
        // Runs only with the
        // camera under water and the body's intensity above 0 (the extractor's waterline
        // fade-in makes it exactly 0 on the line). See kUnderwaterCausticsHLSL.
        if (uwCam.wet && uwCam.causticsIntensity > 0.0f && p.underwaterCausticsReady && p.viewportDepthSRV)
        {
            const glm::mat4 invViewProjUc = glm::inverse(p.CameraRasterViewProj());   // inverts the reversed-Z depth
            glm::vec3 ucSunDir, ucSunColor;
            p.m_renderWorld.dominantDirectionalLight(ucSunDir, ucSunColor);   // colour is 0 at night
            const glm::vec3 towardSun = glm::normalize(p.m_renderWorld.sunDirection);
            static const char* s_ucTimeOv = std::getenv("HE_SKY_TIME");   // pins the wave clock for captures
            const float ucSeconds = (s_ucTimeOv && *s_ucTimeOv) ? static_cast<float>(std::atof(s_ucTimeOv))
                                                                : static_cast<float>(SDL_GetTicks()) / 1000.0f;
            struct UnderwaterCausticsCB
            {
                float invViewProj[16];
                float depthParams[4];
                float camSurface[4];
                float sun[4];
                float sunColor[4];
                float caustics[4];
                float surfWave[4];
                float surfParams[4];
            } ucb{};
            std::memcpy(ucb.invViewProj, &invViewProjUc[0][0], 16 * sizeof(float));
            ucb.depthParams[0] = -1.0f; ucb.depthParams[1] = 1.0f; ucb.depthParams[2] = 0.0f;   // same as the fog
            ucb.camSurface[0] = p.m_renderWorld.camera.position.x;
            ucb.camSurface[1] = p.m_renderWorld.camera.position.y;
            ucb.camSurface[2] = p.m_renderWorld.camera.position.z;
            ucb.camSurface[3] = uwCam.surfaceY;
            ucb.sun[0] = towardSun.x; ucb.sun[1] = towardSun.y; ucb.sun[2] = towardSun.z; ucb.sun[3] = uwCam.causticsWindTurn;
            ucb.sunColor[0] = ucSunColor.r; ucb.sunColor[1] = ucSunColor.g; ucb.sunColor[2] = ucSunColor.b;
            ucb.caustics[0] = uwCam.causticsIntensity;
            ucb.caustics[1] = uwCam.causticsScale;
            ucb.caustics[2] = ucSeconds * uwCam.causticsSpeed;
            ucb.caustics[3] = uwCam.causticsDepth;
            {
                const HE::UnderwaterSurfaceUniforms su = HE::underwaterSurfaceUniforms(uwCam, ucSeconds);
                std::memcpy(ucb.surfWave, su.wave, sizeof(su.wave));
                std::memcpy(ucb.surfParams, su.params, sizeof(su.params));
            }

            D3D11_MAPPED_SUBRESOURCE ucm{};
            if (SUCCEEDED(p.context->Map(p.underwaterCausticsCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ucm)))
            {
                std::memcpy(ucm.pData, &ucb, sizeof(ucb));
                p.context->Unmap(p.underwaterCausticsCB.Get(), 0);
            }
            p.context->OMSetRenderTargets(1, &sceneRTV, nullptr);
            p.context->OMSetBlendState(p.underwaterFogBlendState.Get(), nullptr, 0xFFFFFFFFu);
            p.context->RSSetViewports(1, &vvp);
            p.context->IASetInputLayout(nullptr);
            p.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            p.context->VSSetShader(p.fsVS.Get(), nullptr, 0);
            p.context->PSSetShader(p.underwaterCausticsPS.Get(), nullptr, 0);
            p.context->OMSetDepthStencilState(p.noDepthDSS.Get(), 0);
            p.context->RSSetState(p.fsRastState.Get());
            p.context->PSSetConstantBuffers(0, 1, p.underwaterCausticsCB.GetAddressOf());
            p.context->PSSetShaderResources(0, 1, p.viewportDepthSRV.GetAddressOf());
            p.context->PSSetSamplers(0, 1, p.gbPointClamp.GetAddressOf());
            p.context->Draw(3, 0);

            ID3D11ShaderResourceView* ucNullSRV = nullptr;
            p.context->PSSetShaderResources(0, 1, &ucNullSRV);
            p.context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
            ID3D11RenderTargetView* ucN = nullptr; p.context->OMSetRenderTargets(1, &ucN, nullptr);
        }

        // Gated on density, not wet: the extractor keeps it above 0 for a dry camera in the
        // waterline band just above the surface (HE::fogWaterlineBand), where the shader
        // fogs only what lies below the plane — the near-plane-exposed floor that popped.
        if (uwCam.density > 0.0f && p.underwaterFogReady && p.viewportDepthSRV)
        {
            const glm::mat4 viewProjUw = p.CameraRasterViewProj();   // the raster matrix: inverts the reversed-Z depth
            const glm::mat4 invViewProjUw = glm::inverse(viewProjUw);
            struct UnderwaterFogCB
            {
                float invViewProj[16];
                float depthParams[4];
                float camPosSurfaceY[4];
                float tintDensity[4];
                float surfWave[4];
                float surfParams[4];
            } cb{};
            std::memcpy(cb.invViewProj, &invViewProjUw[0][0], 16 * sizeof(float));
            cb.depthParams[0] = -1.0f; cb.depthParams[1] = 1.0f; cb.depthParams[2] = 0.0f; cb.depthParams[3] = 0.0f;
            cb.camPosSurfaceY[0] = p.m_renderWorld.camera.position.x;
            cb.camPosSurfaceY[1] = p.m_renderWorld.camera.position.y;
            cb.camPosSurfaceY[2] = p.m_renderWorld.camera.position.z;
            cb.camPosSurfaceY[3] = uwCam.surfaceY;
            cb.tintDensity[0] = uwCam.tintColor.x; cb.tintDensity[1] = uwCam.tintColor.y;
            cb.tintDensity[2] = uwCam.tintColor.z; cb.tintDensity[3] = uwCam.density;
            {
                static const char* s_uwTimeOv = std::getenv("HE_SKY_TIME");   // pins the wave clock for captures
                const float uwSeconds = (s_uwTimeOv && *s_uwTimeOv) ? static_cast<float>(std::atof(s_uwTimeOv))
                                                                    : static_cast<float>(SDL_GetTicks()) / 1000.0f;
                const HE::UnderwaterSurfaceUniforms su = HE::underwaterSurfaceUniforms(uwCam, uwSeconds);
                std::memcpy(cb.surfWave, su.wave, sizeof(su.wave));
                std::memcpy(cb.surfParams, su.params, sizeof(su.params));
            }

            D3D11_MAPPED_SUBRESOURCE mr{};
            if (SUCCEEDED(p.context->Map(p.underwaterFogCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mr)))
            {
                std::memcpy(mr.pData, &cb, sizeof(cb));
                p.context->Unmap(p.underwaterFogCB.Get(), 0);
            }
            p.context->OMSetRenderTargets(1, &sceneRTV, nullptr);
            p.context->OMSetBlendState(p.underwaterFogBlendState.Get(), nullptr, 0xFFFFFFFFu);
            p.context->RSSetViewports(1, &vvp);
            p.context->IASetInputLayout(nullptr);
            p.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            p.context->VSSetShader(p.fsVS.Get(), nullptr, 0);
            p.context->PSSetShader(p.underwaterFogPS.Get(), nullptr, 0);
            p.context->OMSetDepthStencilState(p.noDepthDSS.Get(), 0);
            p.context->RSSetState(p.fsRastState.Get());
            p.context->PSSetConstantBuffers(0, 1, p.underwaterFogCB.GetAddressOf());
            p.context->PSSetShaderResources(0, 1, p.viewportDepthSRV.GetAddressOf());
            p.context->PSSetSamplers(0, 1, p.gbPointClamp.GetAddressOf());
            p.context->Draw(3, 0);

            ID3D11ShaderResourceView* nullSRV = nullptr;
            p.context->PSSetShaderResources(0, 1, &nullSRV);
            p.context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
            ID3D11RenderTargetView* n2 = nullptr; p.context->OMSetRenderTargets(1, &n2, nullptr);
        }

        // NVIDIA DLSS (DLAA), D3D12's place: after the fog, before motion blur, bloom and the tonemap. Real jittered frames
        // only; the output goes back over hdrTex, so the tail is the one every other mode runs.
        if (p.dlssFrame() && p.taaFrame && p.mbRealFrame && !p.rawCapture && p.viewportDepth && p.taaVelocityTex && p.hdrTex)
        {
            D3D11RendererImpl::GpuPassScope _dlssTimer(&p, "DLSS");
            D3D11_TEXTURE2D_DESC od{};
            if (p.dlssOut) p.dlssOut->GetDesc(&od);
            if (!p.dlssOut || od.Width != p.viewportW || od.Height != p.viewportH)
            {
                p.dlssOut.Reset();
                D3D11_TEXTURE2D_DESC td{};
                td.Width = p.viewportW; td.Height = p.viewportH; td.MipLevels = td.ArraySize = 1;
                td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;   // hdrTex's, so CopyResource takes it
                td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
                if (FAILED(p.device->CreateTexture2D(&td, nullptr, &p.dlssOut))) p.dlssOut.Reset();
                p.dlssHistory = false;
            }
            if (p.dlssOut)
            {
                // The depth is reversed-Z (near 1, far 0): the true near plane n is its near, and DLSS is told it is inverted.
                const glm::mat4& P = p.m_renderWorld.camera.projection;   // GL: its near/far are the raster's too
                const float A = P[2][2], B = P[3][2];
                const float n = B / (A - 1.0f), f = B / (A + 1.0f);
                static const bool s_jflip = [] { const char* e = std::getenv("HE_DLSS_JITTERFLIP"); return e && *e == '1'; }();
                static const bool s_mflip = [] { const char* e = std::getenv("HE_DLSS_MVFLIP"); return e && *e == '1'; }();
                const glm::mat4 vp = p.CameraRasterViewProj();   // the raster matrices: DLSS reads the reversed-Z depth with them
                const glm::mat4 inv = glm::inverse(p.m_renderWorld.camera.view);
                const uint32_t w = p.viewportW, h = p.viewportH;
                HE::StreamlineDlss::Eval ev;
                ev.cmd = p.context.Get();
                ev.frameIndex = ++p.dlssFrameIndex;
                ev.color  = { p.hdrTex.Get(), nullptr, 0u, w, h };
                ev.depth  = { p.viewportDepth.Get(), nullptr, 0u, w, h };
                ev.motion = { p.taaVelocityTex.Get(), nullptr, 0u, w, h };
                ev.output = { p.dlssOut.Get(), nullptr, 0u, w, h };
                ev.renderW = w; ev.renderH = h; ev.displayW = w; ev.displayH = h;
                ev.scale = 1.0f;
                // The same jitter and velocity convention as D3D12's (one HLSL, one taaJitteredViewProj).
                ev.jitter = glm::vec2(p.taaJitter.x, s_jflip ? p.taaJitter.y : -p.taaJitter.y);
                ev.mvecScale = s_mflip ? glm::vec2(1.0f) : glm::vec2(-1.0f);
                ev.viewToClip = p.CameraRasterProj();
                ev.depthInverted = true;
                ev.clipToPrevClip = p.mbHasPrev ? p.mbPrevViewProj * glm::inverse(vp) : glm::mat4(1.0f);
                ev.camPos = glm::vec3(inv[3]); ev.camUp = glm::normalize(glm::vec3(inv[1]));
                ev.camRight = glm::normalize(glm::vec3(inv[0])); ev.camFwd = -glm::normalize(glm::vec3(inv[2]));
                ev.nearZ = n; ev.farZ = f;
                ev.fovY = 2.0f * std::atan(1.0f / P[1][1]);
                ev.aspect = float(w) / float(std::max(1u, h));
                ev.reset = !p.dlssHistory;
                const bool ok = HE::StreamlineDlss::instance().evaluate(ev);
                // DLSS leaves its compute state on the context (no state tracking under manual hooking): cleared, so no
                // image stays bound as a UAV/SRV into the passes after it, which all bind their own.
                ID3D11UnorderedAccessView* noUav[8] = {};
                ID3D11ShaderResourceView* noSrv[16] = {};
                p.context->CSSetUnorderedAccessViews(0, 8, noUav, nullptr);
                p.context->CSSetShaderResources(0, 16, noSrv);
                p.context->CSSetShader(nullptr, nullptr, 0);
                if (ok)
                {
                    p.context->CopyResource(p.hdrTex.Get(), p.dlssOut.Get());
                    p.dlssHistory = true;
                    static bool s_logged = false;
                    if (!s_logged)
                    {
                        s_logged = true;
                        HE_LOG_INFO(RHI, "D3D11Renderer: DLSS active (%ux%u, DLAA)", w, h);
                    }
                }
                else
                    p.dlssHistory = false;
            }
        }

        // Camera motion blur, after the fog and before the bloom (GL / Metal's place): velocity, then the smear into mbTex,
        // copied back over hdrTex so everything after reads the blurred image. Real frames of a perspective camera only.
        const glm::mat4 mbViewProj = p.CameraRasterViewProj();   // the shader reprojects the reversed-Z depth with it
        if (p.mbEnabled && p.mbReady && p.mbRealFrame && p.mbHasPrev && !p.rawCapture && p.viewportDepthSRV
            && p.m_renderWorld.camera.projection[3][3] == 0.0f)
        {
            D3D11RendererImpl::GpuPassScope _mbTimer(&p, "MotionBlur");
            if (!p.mbTex || p.mbW != sw || p.mbH != sh)
            {
                p.mbVelSRV.Reset(); p.mbVelRTV.Reset(); p.mbVelTex.Reset(); p.mbRTV.Reset(); p.mbTex.Reset();
                D3D11_TEXTURE2D_DESC td{};
                td.Width = sw; td.Height = sh; td.MipLevels = td.ArraySize = 1;
                td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                td.Format = DXGI_FORMAT_R16G16_FLOAT;
                if (SUCCEEDED(p.device->CreateTexture2D(&td, nullptr, &p.mbVelTex)))
                {
                    p.device->CreateRenderTargetView(p.mbVelTex.Get(), nullptr, &p.mbVelRTV);
                    p.device->CreateShaderResourceView(p.mbVelTex.Get(), nullptr, &p.mbVelSRV);
                }
                td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;   // hdrTex's, so CopyResource takes it
                td.BindFlags = D3D11_BIND_RENDER_TARGET;
                if (SUCCEEDED(p.device->CreateTexture2D(&td, nullptr, &p.mbTex)))
                    p.device->CreateRenderTargetView(p.mbTex.Get(), nullptr, &p.mbRTV);
                p.mbW = sw; p.mbH = sh;
            }
            if (p.mbVelRTV && p.mbVelSRV && p.mbRTV)
            {
                struct { float reproject[16]; glm::vec4 params; float texel[4]; } cb{};
                const glm::mat4 reproject = HE::motionBlurReproject(p.mbPrevViewProj, mbViewProj);
                std::memcpy(cb.reproject, &reproject[0][0], sizeof(cb.reproject));
                cb.params = HE::motionBlurParams(p.mbIntensity, p.mbMaxBlur, int(sw), int(sh));
                cb.texel[0] = 1.0f / float(sw); cb.texel[1] = 1.0f / float(sh);
                D3D11_MAPPED_SUBRESOURCE mr{};
                if (SUCCEEDED(p.context->Map(p.mbCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mr)))
                {
                    std::memcpy(mr.pData, &cb, sizeof(cb));
                    p.context->Unmap(p.mbCB.Get(), 0);
                }
                p.context->RSSetViewports(1, &vvp);
                p.context->IASetInputLayout(nullptr);
                p.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                p.context->VSSetShader(p.fsVS.Get(), nullptr, 0);
                p.context->OMSetDepthStencilState(p.noDepthDSS.Get(), 0);
                p.context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
                p.context->RSSetState(p.fsRastState.Get());
                p.context->PSSetConstantBuffers(0, 1, p.mbCB.GetAddressOf());
                // 1. velocity from the depth (point: no depth blended across a silhouette)
                p.context->OMSetRenderTargets(1, p.mbVelRTV.GetAddressOf(), nullptr);
                p.context->PSSetShader(p.mbVelocityPS.Get(), nullptr, 0);
                p.context->PSSetShaderResources(0, 1, p.viewportDepthSRV.GetAddressOf());
                p.context->PSSetSamplers(0, 1, p.gbPointClamp ? p.gbPointClamp.GetAddressOf() : p.linearSampler.GetAddressOf());
                p.context->Draw(3, 0);
                // 2. the smear: (hdr, velocity) → mbTex, then back over hdrTex
                p.context->OMSetRenderTargets(1, p.mbRTV.GetAddressOf(), nullptr);
                p.context->PSSetShader(p.mbBlurPS.Get(), nullptr, 0);
                ID3D11ShaderResourceView* mbSrvs[2] = { p.hdrSRV.Get(), p.mbVelSRV.Get() };
                p.context->PSSetShaderResources(0, 2, mbSrvs);
                p.context->PSSetSamplers(0, 1, p.linearSampler.GetAddressOf());
                p.context->Draw(3, 0);
                ID3D11ShaderResourceView* noSrvs[2] = {};
                p.context->PSSetShaderResources(0, 2, noSrvs);
                ID3D11RenderTargetView* noRtv = nullptr; p.context->OMSetRenderTargets(1, &noRtv, nullptr);
                p.context->CopyResource(p.hdrTex.Get(), p.mbTex.Get());
            }
        }

        // Bloom bright-pass + ping-pong blur → bloomTex[0] (or dummyTexture if disabled).
        const uint32_t bw = std::max(1u, sw / 2);
        const uint32_t bh = std::max(1u, sh / 2);
        ID3D11ShaderResourceView* bloomResult =
            p.bloomEnabled ? p.runBloom(bw, bh) : p.dummyTexture.Get();

        // Restore full-res viewport for the tonemap and FXAA passes.
        p.context->RSSetViewports(1, &vvp);
        p.context->IASetInputLayout(nullptr);
        p.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        p.context->VSSetShader(p.fsVS.Get(), nullptr, 0);
        p.context->OMSetDepthStencilState(p.noDepthDSS.Get(), 0);
        p.context->RSSetState(p.fsRastState.Get());
        p.context->PSSetSamplers(0, 1, p.linearSampler.GetAddressOf());
        p.context->VSSetConstantBuffers(0, 1, p.postFxCB.GetAddressOf());
        p.context->PSSetConstantBuffers(0, 1, p.postFxCB.GetAddressOf());

        // Tonemap: (hdrSRV, bloomSRV) → ldrRTV.
        { D3D11RendererImpl::GpuPassScope _tonemapTimer(&p, "Tonemap");
          const float cb[4] = { p.rawCapture ? (p.rawSrgb ? -2.0f : -1.0f) : p.exposure,   // x < 0: raw (see kTonemapHLSL)
                                p.bloomEnabled ? p.bloomStrength : 0.0f, 0, 0 };
          p.updatePostFxCB(cb);
          p.context->OMSetRenderTargets(1, p.ldrRTV.GetAddressOf(), nullptr);
          p.context->PSSetShader(p.tonemapPS.Get(), nullptr, 0);
          ID3D11ShaderResourceView* srvs[2] = { p.hdrSRV.Get(), bloomResult };
          p.context->PSSetShaderResources(0, 2, srvs);
          p.context->Draw(3, 0);
          ID3D11RenderTargetView* n = nullptr; p.context->OMSetRenderTargets(1, &n, nullptr); }

        // Temporal accumulation on the tonemapped image (A3): (ldr, history[prev],
        // velocity) → history[cur]. The AA-resolve slot below then reads the
        // resolved history instead of ldrSRV. Running on the LDR image keeps a
        // single bright HDR sample from poisoning the next dozen frames.
        ID3D11ShaderResourceView* aaSrc = p.ldrSRV.Get();
        const bool aaTaa = p.taaFrame && p.aaMethod == HE::AAMethod::TAA && p.taaHistoryRTV[0]
                        && p.taaW == sw && p.taaH == sh;
        if (aaTaa)
        {
            D3D11RendererImpl::GpuPassScope _taaTimer(&p, "TAA");
            const int cur  = p.taaHistoryCur;
            const int prev = 1 - cur;
            const float cb[4] = { 1.0f / float(sw), 1.0f / float(sh),
                                  p.taaHistoryValid ? HE::kTaaHistoryBlend : 0.0f, 0.0f };
            p.updatePostFxCB(cb);
            p.context->OMSetRenderTargets(1, p.taaHistoryRTV[cur].GetAddressOf(), nullptr);
            p.context->PSSetShader(p.taaResolvePS.Get(), nullptr, 0);
            ID3D11ShaderResourceView* srvs[3] = {
                p.ldrSRV.Get(), p.taaHistorySRV[prev].Get(), p.taaVelocitySRV.Get() };
            p.context->PSSetShaderResources(0, 3, srvs);
            p.context->Draw(3, 0);
            ID3D11RenderTargetView* n = nullptr; p.context->OMSetRenderTargets(1, &n, nullptr);
            ID3D11ShaderResourceView* nulls[3] = {};
            p.context->PSSetShaderResources(0, 3, nulls);
            // One line per session, so a capture log shows TAA really ran.
            static bool s_taaLogged = false;
            if (!s_taaLogged)
            {
                s_taaLogged = true;
                HE_LOG_INFO(RHI, "D3D11Renderer: TAA resolve active (%ux%u)", sw, sh);
            }
            // This frame's result IS next frame's history: flip the ping-pong.
            aaSrc = p.taaHistorySRV[cur].Get();
            p.taaHistoryCur   = prev;
            p.taaHistoryValid = true;
        }

        // AA resolve: ldrSRV (or the TAA result) → viewportRTV (final output
        // sampled by ImGui). Always drawn — the method only picks the pixel
        // shader; TAA's slot is the sharpen the temporal blur asks for. FSR 1: into fsr1InRTV at the scene size.
        { D3D11RendererImpl::GpuPassScope _aaTimer(&p, aaTaa ? "TAA Sharpen" : "AA");
          const float cb[4] = { 1.0f / float(sw),
                                1.0f / float(sh), aaTaa ? p.aaSharpness : 0.0f, 0 };
          p.updatePostFxCB(cb);
          p.context->OMSetRenderTargets(1, fsr1 ? p.fsr1InRTV.GetAddressOf() : p.viewportRTV.GetAddressOf(), nullptr);
          p.context->PSSetShader(aaTaa                             ? p.taaSharpenPS.Get()
                               : p.aaMethod == HE::AAMethod::Off
                              || p.aaMethod == HE::AAMethod::DLSS ? p.aaBlitPS.Get()   // DLSS resolved it already
                               : p.aaMethod == HE::AAMethod::SMAA ? p.smaaPS.Get()
                                                                  : p.fxaaPS.Get(), nullptr, 0);
          p.context->PSSetShaderResources(0, 1, &aaSrc);
          p.context->Draw(3, 0);
          ID3D11RenderTargetView* n = nullptr; p.context->OMSetRenderTargets(1, &n, nullptr); }

        // AMD FSR 1: fsr1In → EASU → fsr1Mid → RCAS → viewportTex (AMD's order: after the AA, on the LDR image).
        // HE_FSR1_EASU=0 / HE_FSR1_RCAS=0 swap a pass for the plain linear blit (aaBlitPS): the witness's bilinear
        // stretch of the same frame, and RCAS out of an EASU comparison.
        if (fsr1)
        {
            D3D11RendererImpl::GpuPassScope _fsr1Timer(&p, "FSR 1");
            static const bool s_noEasu = [] { const char* e = std::getenv("HE_FSR1_EASU"); return e && *e == '0'; }();
            static const bool s_noRcas = [] { const char* e = std::getenv("HE_FSR1_RCAS"); return e && *e == '0'; }();
            const uint32_t w = p.viewportW, h = p.viewportH;
            if (p.fsr1Logged[0] != sw || p.fsr1Logged[1] != sh || p.fsr1Logged[2] != w || p.fsr1Logged[3] != h)
            {
                p.fsr1Logged[0] = sw; p.fsr1Logged[1] = sh; p.fsr1Logged[2] = w; p.fsr1Logged[3] = h;
                HE_LOG_INFO(RHI, "D3D11Renderer: FSR 1 (EASU + RCAS) %ux%u -> %ux%u", sw, sh, w, h);
            }
            auto pass = [&](bool fsr1Pass, ID3D11PixelShader* ps, const void* con, size_t conBytes,
                            ID3D11ShaderResourceView* src, ID3D11RenderTargetView* dst) {
                if (fsr1Pass)
                {
                    D3D11_MAPPED_SUBRESOURCE mr{};
                    if (SUCCEEDED(p.context->Map(p.fsr1CB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mr)))
                    {
                        std::memset(mr.pData, 0, 64);
                        std::memcpy(mr.pData, con, conBytes);
                        p.context->Unmap(p.fsr1CB.Get(), 0);
                    }
                    p.context->PSSetConstantBuffers(0, 1, p.fsr1CB.GetAddressOf());
                }
                else
                    p.context->PSSetConstantBuffers(0, 1, p.postFxCB.GetAddressOf());
                p.context->OMSetRenderTargets(1, &dst, nullptr);
                p.context->PSSetShader(fsr1Pass ? ps : p.aaBlitPS.Get(), nullptr, 0);
                p.context->PSSetShaderResources(0, 1, &src);
                p.context->Draw(3, 0);
                ID3D11RenderTargetView* none = nullptr; p.context->OMSetRenderTargets(1, &none, nullptr);
                ID3D11ShaderResourceView* noSrv = nullptr; p.context->PSSetShaderResources(0, 1, &noSrv);
            };
            p.context->RSSetViewports(1, &uivp);
            const HE::Fsr1::EasuConstants ec = HE::Fsr1::easu(float(sw), float(sh), float(sw), float(sh), float(w), float(h));
            pass(!s_noEasu, p.fsr1EasuPS.Get(), &ec, sizeof(ec), p.fsr1InSRV.Get(), p.fsr1MidRTV.Get());
            const HE::Fsr1::RcasConstants rc = HE::Fsr1::rcas(HE::Fsr1::rcasStops(p.aaSharpness));
            pass(!s_noRcas, p.fsr1RcasPS.Get(), &rc, sizeof(rc), p.fsr1MidSRV.Get(), p.viewportRTV.Get());
            p.context->PSSetConstantBuffers(0, 1, p.postFxCB.GetAddressOf());
        }

        // Clear stale bindings, restore scene pipeline state for any future draws.
        // t0..t2: the history the sharpen just read is next frame's resolve target.
        { ID3D11ShaderResourceView* nulls[3] = {}; p.context->PSSetShaderResources(0, 3, nulls); }
        p.context->OMSetDepthStencilState(p.depthState.Get(), 0);
        p.context->RSSetState(p.rasterState.Get());
        p.context->PSSetSamplers(0, 1, p.sampler.GetAddressOf());
    }

    // UI canvas pass: draw onto the final composited viewport target (after tonemap/FXAA).
    p.context->OMSetRenderTargets(1, p.viewportRTV.GetAddressOf(), nullptr);
    p.context->RSSetViewports(1, &uivp);
    p.renderUIPass(p.context.Get(), static_cast<int>(p.viewportW), static_cast<int>(p.viewportH),
                   m_contentManager);
    { ID3D11RenderTargetView* n = nullptr; p.context->OMSetRenderTargets(1, &n, nullptr); }
}

// HE_RVT_MEMLOG=1: this process's own video memory (DXGI's CurrentUsage, not the whole machine's) at named points, for the RVT
// memory work (Thema 333). Off by default; one query is a few microseconds.
static void rvtMemLog(ID3D11Device* dev, const char* tag)
{
    static const bool on = [] { const char* e = std::getenv("HE_RVT_MEMLOG"); return e && *e && *e != '0'; }();
    if (!on || !dev) return;
    Microsoft::WRL::ComPtr<IDXGIDevice> dd;
    Microsoft::WRL::ComPtr<IDXGIAdapter> ad;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> ad3;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dd))) || FAILED(dd->GetAdapter(&ad)) || FAILED(ad.As(&ad3))) return;
    DXGI_QUERY_VIDEO_MEMORY_INFO mi{};
    if (FAILED(ad3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi))) return;
    HE_LOG_INFO(RHI, "D3D11Renderer: VRAM of this process at %s: %.1f MB", tag, double(mi.CurrentUsage) / (1024.0 * 1024.0));
}

void D3D11Renderer::Render()
{
    {
        static unsigned s_memFrame = 0;
        ++s_memFrame;
        if (s_memFrame == 2 || (s_memFrame % 120 == 0 && s_memFrame <= 600))
        {
            char tag[48]; std::snprintf(tag, sizeof(tag), "render frame %u", s_memFrame);
            rvtMemLog(m_impl->device.Get(), tag);
        }
    }
    auto& p = *m_impl;
    // Last frame's draw list was the last to name these; this frame's names the live SRV.
    p.retiredViewportSRVs.clear();
    // Swapchain to the window's client size (re-creates RTV + depth only when it changed).
    p.resizeSwapchainIfNeeded();

    p.m_wallTime = static_cast<float>(SDL_GetTicks()) * 0.001f;
    p.counters = D3D11RendererImpl::FrameCounters{};
    p.gpuTimerBeginFrame();
    UpdateRvtCold();   // RVT cold pages (Thema 333 step 9): a real frame only, never RenderSceneImage's still
    const float bgColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

    // The packaged game (SetSwapchainPostProcessing): the post chain — HDR,
    // bloom, tonemap, AA, TAA, SSR, and the SSAO targets with it — exists only in
    // the viewport frame, so the game runs that frame at the back buffer's size
    // and copies the finished RGBA8 image into the back buffer. Sized from the
    // back buffer itself, not the window: CopyResource does nothing at all on a
    // size or format mismatch. An editor request (HE_CAPTURE_FRAME asks for one
    // at the window's logical size) is ignored meanwhile — honouring it would
    // rebuild every target each frame — and the capture reads this very image.
    ComPtr<ID3D11Texture2D> backBuffer;
    if (p.swapchainPostFx && p.postFxReady && p.rtv)
    {
        ComPtr<ID3D11Resource> res;
        p.rtv->GetResource(res.GetAddressOf());
        res.As(&backBuffer);
    }
    D3D11_TEXTURE2D_DESC bbDesc{};
    if (backBuffer) backBuffer->GetDesc(&bbDesc);
    const bool gameChain = backBuffer && bbDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM
                        && bbDesc.SampleDesc.Count == 1 && bbDesc.Width > 0 && bbDesc.Height > 0;
    if (gameChain)
    {
        if (!p.gameViewport || p.viewportW != bbDesc.Width || p.viewportH != bbDesc.Height
            || p.sceneW != p.sceneSizeFor(bbDesc.Width) || p.sceneH != p.sceneSizeFor(bbDesc.Height))   // the render scale changed
        {
            p.createViewportRT(bbDesc.Width, bbDesc.Height);
            p.gameViewport = true;
            if (p.viewportW == bbDesc.Width && p.viewportH == bbDesc.Height)
                HE_LOG_INFO(RHI, "D3D11Renderer: swapchain post chain active (%ux%u)",
                            bbDesc.Width, bbDesc.Height);
        }
    }
    else if (p.gameViewport)
    {
        // The game stopped asking (application mode): drop its pair so the
        // branch below draws straight into the back buffer again, and the TAA
        // history with it — it would blend a stale world when the chain returns.
        if (p.viewportSRV) p.retiredViewportSRVs.push_back(std::move(p.viewportSRV));
        p.viewportTex.Reset(); p.viewportRTV.Reset(); p.viewportSRV.Reset();
        p.viewportDepth.Reset(); p.viewportDSV.Reset(); p.viewportDepthSRV.Reset();
        p.viewportW = p.viewportH = 0;
        p.gameViewport    = false;
        p.taaHistoryValid = false;
    }
    const bool gameFrame = gameChain && p.viewportTex && p.viewportRTV && p.viewportDSV
                        && p.viewportW == bbDesc.Width && p.viewportH == bbDesc.Height;

    // Recreate the viewport RT if the editor requested a different size.
    if (!gameChain && p.viewportReqW > 0 && p.viewportReqH > 0 &&
        (p.viewportReqW != p.viewportW || p.viewportReqH != p.viewportH
         || p.sceneW != p.sceneSizeFor(p.viewportReqW) || p.sceneH != p.sceneSizeFor(p.viewportReqH)))
        p.createViewportRT(p.viewportReqW, p.viewportReqH);

    const bool useViewport = !gameChain && p.viewportRTV && p.viewportDSV;

    // Motion blur runs in, and its previous camera moves with, these real frames only (not a still or an RVT page).
    p.mbRealFrame = gameFrame || useViewport;
    if (gameFrame)
    {
        DrawViewportFrame();
        p.context->CopyResource(backBuffer.Get(), p.viewportTex.Get());
        // The overlay (if any) draws on top of the copied image.
        p.context->OMSetRenderTargets(1, p.rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT vp{};
        vp.Width    = static_cast<float>(bbDesc.Width);
        vp.Height   = static_cast<float>(bbDesc.Height);
        vp.MaxDepth = 1.0f;
        p.context->RSSetViewports(1, &vp);
    }
    else if (useViewport)
    {
        DrawViewportFrame();

        // ImGui overlay → swapchain RT (clear first so it's a clean dark bg).
        p.context->OMSetRenderTargets(1, p.rtv.GetAddressOf(), nullptr);
        p.context->ClearRenderTargetView(p.rtv.Get(), bgColor);
    }
    else
    {
        // No viewport target requested — render scene directly to the swapchain.
        p.context->OMSetRenderTargets(1, p.rtv.GetAddressOf(), p.dsv.Get());
        p.context->ClearRenderTargetView(p.rtv.Get(), bgColor);
        if (p.dsv)
            p.context->ClearDepthStencilView(p.dsv.Get(),
                                             D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);   // reversed-Z far
        D3D11_VIEWPORT vp{};
        vp.Width    = static_cast<float>(p.width);
        vp.Height   = static_cast<float>(p.height);
        vp.MaxDepth = 1.0f;
        p.context->RSSetViewports(1, &vp);
        // No post chain here, so nothing would resolve a jitter (see taaFrame).
        p.taaFrame = false;
        DrawScene(p.width, p.height);
        // UI canvas pass: swapchain RT + scene viewport already bound.
        p.renderUIPass(p.context.Get(), p.width, p.height, m_contentManager);
    }
    // This frame's camera is the motion blur's previous one now, whether it ran or not (GL's rule).
    if (p.mbRealFrame)
    {
        p.mbPrevViewProj = p.CameraRasterViewProj();   // what the next frame's velocity / DLSS reproject the depth with
        p.mbHasPrev      = true;
        p.mbRealFrame    = false;   // a still taken before the next Render() is not one
    }

    if (m_overlayCallback)
    {
        HE_PROFILE_SCOPE_N("Overlay");   // the editor's ImGui draw lists
        m_overlayCallback(nullptr);
    }
    instanceWorldCacheNextFrame();   // frees the unfolded foliage blocks nothing read for a while
    p.gpuTimerEndFrame();
    {
        HE_PROFILE_SCOPE_N("Present");   // the driver turns the frame's recorded draws into work here
        p.swapchain->Present(p.vsync ? 1 : 0, 0);
    }
    s_startupClock.endFirstFrame("D3D11");
}

IRenderer::Capabilities D3D11Renderer::GetCapabilities() const
{
    Capabilities c{};
    c.supportsShadows        = true;
    c.supportsPostProcessing = m_impl->postFxReady;
    // The HDR scene target lives and dies with the post chain, which the editor
    // viewport and the packaged game (SetSwapchainPostProcessing) both run.
    c.supportsHDR            = m_impl->postFxReady;
    // Software ray-traced DDGI via CS 5.0 (FL 11.0 baseline) — same CPU-BVH
    // path as GL 4.3/Vulkan; cleared if the GI shaders fail to compile.
    c.supportsGlobalIllumination = m_impl->giSupported;
    // GI reflections trace the same software BVH (Thema 191 step 2). They
    // reach the image through graph materials (heLitP, t32); the built-in PBR
    // shader has no stage for them yet, and a failed reflection-shader
    // compile only leaves the pass off (it does not clear this).
    //
    // Forced off regardless of giSupported (Thema 191 step 4, measured on the
    // RTX 4070 / NN-WS03): turning the pass on costs a flat +~22ms/frame
    // (median whole-frame GPU time 7-8ms -> ~30ms) at EVERY quality tier and
    // with blur on or off alike — the tier ladder (rays/resolution) gives zero
    // mitigation here, unlike D3D12/Vulkan where the same A/B is within noise
    // (~3-4ms regardless of the pass). The flat, tier-independent cost points
    // at updateGiAccel's instance buffer (D3D11Renderer.cpp, makeSB call in
    // updateGiAccel): it recreates one D3D11_USAGE_IMMUTABLE buffer+SRV every
    // frame with no frame-in-flight indexing, unlike D3D12/Vulkan's per-frame
    // -indexed instance buffers — a likely CPU/GPU sync stall, not GI-specific
    // rendering cost. Hidden here (not fixed: that is a D3D11 port change,
    // out of this step's scope) so no quality tier can be mistaken for a fix.
    // Re-enable once a future step removes the per-frame recreate.
    c.supportsGIReflections = false;
    // Forward SSR reads radiance out of the post chain's HDR scene target, so
    // it is there exactly when the chain is (docs/ssr-cross-backend-plan.md C6,
    // closed by the swapchain post chain): editor viewport and packaged game
    // alike. Only the direct swapchain fallback (application mode) has none.
    c.supportsScreenSpaceReflections = m_impl->postFxReady;
    // TAA (A2/A3): velocity pass + temporal resolve + sharpen, on the same post
    // chain SSR needs — false only if a TAA shader failed to compile. Only the
    // direct swapchain fallback renders unjittered (taaFrame).
    c.supportsTemporalAA = m_impl->postFxReady && m_impl->taaReady();
    // DLSS at the viewport size (DLAA) on TAA's inputs; no render scale on D3D11, so no upscaling modes.
    c.supportsDLSS = c.supportsTemporalAA && HE::StreamlineDlss::instance().available();
    c.supportsAntiLag = m_impl->antiLag.available();   // AMD Anti-Lag 2 (SetLowLatencyMode)
    // Render scale through FSR 1 at the end of the post chain (sceneSizeFor); DLSS stays DLAA, at the viewport size.
    c.supportsRenderScale = m_impl->postFxReady && m_impl->fsr1Ready();
    // Deferred (Thema 150): the G-buffer + resolve built at init. Like SSR/TAA
    // it lives on the viewport frame's HDR target (editor viewport and the
    // packaged game's swapchain chain); the direct-swapchain branch without an
    // HDR target and the world previews stay forward.
    c.supportsDeferredRendering = m_impl->postFxReady && m_impl->deferredReady;
    c.supportsRawCapture        = m_impl->postFxReady;   // RenderSceneImage's rawOutput rides the tonemap pass
    c.supportsRvt               = m_impl->postFxReady;   // the page is a raw capture copied into the pool
    // The tile landscape's ground in the shadow layers: written, not run (see renderDepthLayer). Said only with the switch on.
    c.landscapePassMask         = HE::landscapeD3dPassesOn() ? (kLandscapePassShadow | kLandscapePassSsao | kLandscapePassGBuffer | kLandscapePassGi | kLandscapePassVelocity) : 0u;
    c.landscapeCoarseRevision   = true;   // D3D11Landscape.cpp: new coarse and far images, the atlas stays
    c.landscapeMaterial         = m_impl->m_matReady;   // drawDC with lsDraw: the ground through its material's landscape variant
    c.landscapeRvt              = c.landscapeMaterial && c.supportsRvt;   // SetRvtTileGround, rvtTileGround pages (drawGroundMaterial)
    c.landscapeRvtFarTier       = c.landscapeRvt;   // SetRvtTileGroundFar
    c.landscapeSkirts           = true;             // D3D11Landscape::draw / drawPatches (forEachLandscapeSkirt)
    c.landscapeGroundImage      = c.landscapeRvt;   // rvtTileGround without a slot read back (the far image's bake; drawGroundMaterial)
    // Froxel volumetric fog (Thema 225 step 8): Inject/Integrate/Apply compiled and
    // the HeFogVol/dummy resources built at Initialize. False leaves the analytic
    // height-fog (applyFog/uFog) running everywhere, byte-identical to before.
    c.supportsVolumetricFog     = m_impl->fogPipelinesOk;
    return c;
}

// Screen-space reflections (docs/ssr-cross-backend-plan.md checkpoint C). The
// forward path only — D3D11 has no G-buffer, so kSSRCompositeFS is out of reach
// and the scene shader mixes the one traced texture itself.
void D3D11Renderer::SetSSRSettings(const SSRSettings& s)
{
    auto& p = *m_impl;
    p.ssrEnabled      = s.enabled;
    p.ssrIntensity    = std::clamp(s.intensity, 0.0f, 1.0f);
    p.ssrMaxRoughness = std::clamp(s.maxRoughness, 0.0f, 1.0f);
    p.ssrMaxDistance  = std::max(1.0f, s.maxDistance);
    p.ssrThickness    = std::max(1e-3f, s.thickness);
    p.ssrQuality      = std::clamp(s.quality, 0, 2);
}

void D3D11Renderer::SetShadowSettings(const ShadowSettings& s)
{
    // The array is not touched here: this is called from the editor's frame
    // push, which may land between passes. DrawScene re-creates it at its top
    // when the size no longer matches (and hands the extractor the size that
    // is actually allocated). Mirrors GL/Metal.
    auto& p = *m_impl;
    p.shadowSizeDirty |= (s.resolution != p.shadowSettings.resolution);
    p.shadowSettings   = s;
}

void D3D11Renderer::SetShadowDebug(bool on)
{
    m_impl->debugShadowCascades = on;
}

void D3D11Renderer::SetGISettings(const GISettings& s)
{
    auto& p = *m_impl;
    p.giEnabled             = s.enabled && p.giSupported;
    p.giIndirectIntensity   = std::max(0.0f, s.indirectIntensity);
    p.giLightRadius         = std::clamp(s.lightRadius, 0.0f, 10.0f);
    p.giProbeBudgetPerFrame = std::clamp(s.probeBudgetPerFrame, 1, 4096);
    p.giShadowRays          = std::clamp(s.shadowRays, 1, 256);
    p.giShadowHistoryWeight       = std::clamp(s.shadowHistory, 0.0f, 0.98f);
    p.giShadowFilter        = s.shadowFilter;
}

// GI reflections. Same clamps as the GL/D3D12 port; `bounces` is ignored here
// too (one traced segment), and the quality tier only sets rays + blur reach
// (the trace resolution is the prepass', the documented GL gap).
void D3D11Renderer::SetGIReflectionSettings(const GIReflectionSettings& s)
{
    auto& p = *m_impl;
    p.giReflEnabled      = s.enabled && p.giSupported;
    p.giReflIntensity    = std::clamp(s.intensity, 0.0f, 1.0f);
    p.giReflMaxRoughness = std::clamp(s.maxRoughness, 0.0f, 1.0f);
    p.giReflMaxDistance  = std::max(1.0f, s.maxDistance);
    p.giReflQuality      = std::clamp(s.quality, 0, 2);
    p.giReflBlurEnabled  = s.blur;
}

void D3D11Renderer::SetViewportSize(uint32_t width, uint32_t height)
{
    m_impl->viewportReqW = width;
    m_impl->viewportReqH = height;
}

void D3D11Renderer::SetSwapchainPostProcessing(bool enabled)
{
    m_impl->swapchainPostFx = enabled;   // Render() builds or drops the pair
}

void* D3D11Renderer::GetViewportTexture()
{
    return m_impl->viewportSRV.Get();
}

bool D3D11Renderer::CaptureViewport(std::vector<uint8_t>& rgba, uint32_t& outW, uint32_t& outH)
{
    auto& p = *m_impl;
    if (!p.viewportTex || p.viewportW == 0 || p.viewportH == 0) return false;

    D3D11_TEXTURE2D_DESC desc{};
    p.viewportTex->GetDesc(&desc);
    desc.Usage          = D3D11_USAGE_STAGING;
    desc.BindFlags      = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags      = 0;

    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(p.device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    p.context->CopyResource(staging.Get(), p.viewportTex.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(p.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;

    outW = p.viewportW;
    outH = p.viewportH;
    rgba.resize(static_cast<size_t>(outW) * outH * 4);
    const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
    for (uint32_t y = 0; y < outH; ++y)
        std::memcpy(rgba.data() + y * outW * 4, src + y * mapped.RowPitch, outW * 4);

    p.context->Unmap(staging.Get(), 0);
    return true;
}

// ─── Runtime Virtual Texture page pool (Thema 333) ────────────────────────────
// One layer of the pool as `count` slices (Thema 333). Typeless RGBA8, so a UNORM page copies in and the view decides
// sRGB or not. `rg` (Thema 333 step 10, layer 1/2 only, HE_RVT_PACK): two channels instead of four — RENDER_TARGET
// as well, because the pack pass (below) is the only way data gets into it (a format change rules out a plain copy).
static bool makeRvtPoolLayer(D3D11RendererImpl& p, int layer, uint32_t count, uint32_t pagePx, bool rg,
                             ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& srv)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = pagePx;
    td.MipLevels  = 1;
    td.ArraySize  = count;
    td.Format     = rg ? DXGI_FORMAT_R8G8_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS;
    td.SampleDesc.Count = 1;
    td.Usage      = D3D11_USAGE_DEFAULT;
    td.BindFlags  = D3D11_BIND_SHADER_RESOURCE | (rg ? D3D11_BIND_RENDER_TARGET : 0);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = rg ? DXGI_FORMAT_R8G8_UNORM : (layer == 0 ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    sd.Texture2DArray.MipLevels = 1;
    sd.Texture2DArray.ArraySize = count;
    return SUCCEEDED(p.device->CreateTexture2D(&td, nullptr, &tex)) &&
           SUCCEEDED(p.device->CreateShaderResourceView(tex.Get(), &sd, &srv));
}

// The copy of a finished page into a two-channel layer: rvtPageTex (RGBA8) cannot land in an RG8 slice with
// CopySubresourceRegion (the format changes), so a fullscreen triangle reads it with Load (exact: an 8-bit value
// round-trips through float unchanged, like Metal's rvtPack compute kernel) and writes the two kept channels.
// mode 1 = normal (x, z = R, B of the page), mode 2 = surface (AO, roughness = R, G of the page).
static const char* kRvtPackHLSL = R"(
struct VSOut { float4 pos : SV_Position; };
VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    o.pos.x = float((id << 1) & 2) * 2.0 - 1.0;
    o.pos.y = 1.0 - float(id & 2) * 2.0;
    o.pos.z = 0.0;
    o.pos.w = 1.0;
    return o;
}
Texture2D rvtPackSrc : register(t0);
cbuffer RvtPackCB : register(b0) { uint rvtPackMode; uint3 rvtPackPad; }
float2 PSMain(VSOut i) : SV_Target
{
    float4 c = rvtPackSrc.Load(int3(i.pos.xy, 0));
    return rvtPackMode == 1u ? c.rb : c.rg;
}
)";

// Built lazily, once (a failure sticks for the renderer's lifetime — RenderRvtPage falls back to "page not packed,
// not written" rather than retrying every page).
static bool ensureRvtPackPipeline(D3D11RendererImpl& p)
{
    if (p.rvtPackVS && p.rvtPackPS) return true;
    if (p.rvtPackTried) return false;
    p.rvtPackTried = true;
    ComPtr<ID3DBlob> vsBlob, psBlob, err;
    if (FAILED(timedD3DCompile(kRvtPackHLSL, strlen(kRvtPackHLSL), "rvtPackVS", nullptr, nullptr,
                          "VSMain", "vs_5_0", 0, 0, &vsBlob, &err)))
    {
        HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: RVT page pack VS compile failed: ")
            + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
        return false;
    }
    if (FAILED(timedD3DCompile(kRvtPackHLSL, strlen(kRvtPackHLSL), "rvtPackPS", nullptr, nullptr,
                          "PSMain", "ps_5_0", 0, 0, &psBlob, &err)))
    {
        HE_LOG_ERROR(RHI, "%s", (std::string("D3D11Renderer: RVT page pack PS compile failed: ")
            + (err ? static_cast<const char*>(err->GetBufferPointer()) : "")).c_str());
        return false;
    }
    if (FAILED(p.device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &p.rvtPackVS))
        || FAILED(p.device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &p.rvtPackPS)))
    {
        p.rvtPackVS.Reset(); p.rvtPackPS.Reset();
        HE_LOG_ERROR(RHI, "%s", "D3D11Renderer: RVT page pack shader-object creation failed");
        return false;
    }
    D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(p.device->CreateBuffer(&cbd, nullptr, &p.rvtPackCB))) { p.rvtPackVS.Reset(); p.rvtPackPS.Reset(); return false; }
    D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    if (FAILED(p.device->CreateRasterizerState(&rd, &p.rvtPackRS)))
    { p.rvtPackVS.Reset(); p.rvtPackPS.Reset(); p.rvtPackCB.Reset(); return false; }
    return true;
}

// The pack draw itself: rvtPageSRV (the just-finished page, RGBA8) into one slice of the RG8 pool array. Caller
// (RenderRvtPage) has already set rvtPagePass = false and still owns the saved previous RTV/viewport — it restores
// those; this only has to restore what IT touches that the caller does not already save (raster/blend/depth state).
static void packRvtPage(D3D11RendererImpl& p, int layer, uint32_t hotSlice, uint32_t px)
{
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = DXGI_FORMAT_R8G8_UNORM;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
    rd.Texture2DArray.MipSlice = 0;
    rd.Texture2DArray.FirstArraySlice = hotSlice;
    rd.Texture2DArray.ArraySize = 1;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(p.device->CreateRenderTargetView(p.rvtPool[layer].Get(), &rd, &rtv))) return;

    D3D11_MAPPED_SUBRESOURCE mp{};
    if (SUCCEEDED(p.context->Map(p.rvtPackCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mp)))
    {
        const uint32_t mode[4] = { layer == 1 ? 1u : 2u, 0, 0, 0 };
        std::memcpy(mp.pData, mode, sizeof(mode));
        p.context->Unmap(p.rvtPackCB.Get(), 0);
    }

    ComPtr<ID3D11RasterizerState> prevRS;
    p.context->RSGetState(&prevRS);
    ComPtr<ID3D11BlendState> prevBlend;
    FLOAT prevBlendFactor[4];
    UINT prevSampleMask;
    p.context->OMGetBlendState(&prevBlend, prevBlendFactor, &prevSampleMask);
    ComPtr<ID3D11DepthStencilState> prevDSS;
    UINT prevStencilRef;
    p.context->OMGetDepthStencilState(&prevDSS, &prevStencilRef);

    ID3D11RenderTargetView* rtvRaw = rtv.Get();
    p.context->OMSetRenderTargets(1, &rtvRaw, nullptr);
    D3D11_VIEWPORT vp{}; vp.Width = vp.Height = static_cast<float>(px); vp.MaxDepth = 1.0f;
    p.context->RSSetViewports(1, &vp);
    p.context->RSSetState(p.rvtPackRS.Get());
    p.context->IASetInputLayout(nullptr);
    p.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    p.context->VSSetShader(p.rvtPackVS.Get(), nullptr, 0);
    p.context->PSSetShader(p.rvtPackPS.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvRaw = p.rvtPageSRV.Get();
    p.context->PSSetShaderResources(0, 1, &srvRaw);
    ID3D11Buffer* cbRaw = p.rvtPackCB.Get();
    p.context->PSSetConstantBuffers(0, 1, &cbRaw);
    p.context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    p.context->OMSetDepthStencilState(nullptr, 0);
    p.context->Draw(3, 0);

    { ID3D11ShaderResourceView* none = nullptr; p.context->PSSetShaderResources(0, 1, &none); }
    p.context->RSSetState(prevRS.Get());
    p.context->OMSetBlendState(prevBlend.Get(), prevBlendFactor, prevSampleMask);
    p.context->OMSetDepthStencilState(prevDSS.Get(), prevStencilRef);
}

// The arrays hold `rvtAlloc` slices; a page for a slot beyond that grows them (a new array, the old slices copied across on the GPU,
// the old array dropped: D3D11 keeps a resource alive while a queued command still uses it). The manager hands out slots from 0
// upwards and reuses freed ones (the highest slot in use never exceeds the peak page count), so a scene that needs 70 pages holds ~100
// instead of the configured 512.
// HE_RVT_GROW=0 allocates the whole pool at once (the A/B and the reference of the old behaviour).
static bool ensureRvtSlot(D3D11RendererImpl& p, uint32_t slot)
{
    if (slot < p.rvtAlloc) return true;
    if (slot >= p.rvtSlots) return false;
    const uint32_t grown = std::min(p.rvtSlots, std::max((slot + 32u) & ~31u, p.rvtAlloc + p.rvtAlloc / 2));
    for (int layer = 0; layer < 3; ++layer)
    {
        ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11ShaderResourceView> srv;
        if (!makeRvtPoolLayer(p, layer, grown, p.rvtPagePx, p.rvtPack && layer > 0, tex, srv)) return false;
        for (uint32_t i = 0; i < p.rvtAlloc; ++i)
            p.context->CopySubresourceRegion(tex.Get(), D3D11CalcSubresource(0, i, 1), 0, 0, 0,
                                             p.rvtPool[layer].Get(), D3D11CalcSubresource(0, i, 1), nullptr);
        p.rvtPool[layer] = std::move(tex);
        p.rvtPoolSRV[layer] = std::move(srv);
    }
    // A released texture does NOT leave video memory on D3D11 (measured, Thema 333): the old array stays in the driver's cache for good,
    // and every later growth adds its full size on top (16 -> 24 -> 36 -> 54 -> 81 pages cost 6 + 10 + 14 + 21 MB, not the net 17).
    // Unbind it (the context may hold the view), submit what touched it, and have the driver give its cached allocations back.
    { ID3D11ShaderResourceView* none[4] = {}; p.context->PSSetShaderResources(HE::kRvtTableBinding, 4, none); }
    p.context->Flush();
    {
        ComPtr<IDXGIDevice3> dxgi3;
        if (SUCCEEDED(p.device.As(&dxgi3))) dxgi3->Trim();
    }
    HE_LOG_INFO(RHI, "D3D11Renderer: RVT pool grew %u -> %u of %u pages (%.0f MB, %s)", p.rvtAlloc, grown, p.rvtSlots,
                double(grown) * p.rvtPagePx * p.rvtPagePx * (p.rvtPack ? 8.0 : 12.0) / (1024.0 * 1024.0),
                p.rvtPack ? "RGBA8 + RG8 + RG8" : "RGBA8 x 3");
    p.rvtAlloc = grown;
    return true;
}

// ── Cold pages (Thema 333 step 9, D3D11 counterpart of Metal's step 6j): a page not repainted for HE_RVT_COLD_AFTER
// real frames is read back from its hot slice, BC7-encoded on a worker thread and kept in a second, slot-indexed array
// set (one quarter the bytes); its hot slice goes back to the free list so the HOT arrays can stay small. A page's
// manager-given slot is therefore no longer the same thing as a hot array index; the cold arrays, unlike the hot ones,
// are indexed by slot directly (no further compaction — three BC7 arrays cost little next to the hot BGRA ones).
static bool makeRvtColdLayer(D3D11RendererImpl& p, int layer, uint32_t count, uint32_t pagePx,
                              ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>& srv)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = pagePx;
    td.MipLevels = 1;
    td.ArraySize = count;
    td.Format    = layer == 0 ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage     = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = td.Format;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    sd.Texture2DArray.MipLevels = 1;
    sd.Texture2DArray.ArraySize = count;
    return SUCCEEDED(p.device->CreateTexture2D(&td, nullptr, &tex)) &&
           SUCCEEDED(p.device->CreateShaderResourceView(tex.Get(), &sd, &srv));
}

static bool ensureRvtColdSlot(D3D11RendererImpl& p, uint32_t slot)
{
    if (slot < p.rvtColdAlloc) return true;
    if (slot >= p.rvtSlots) return false;
    const uint32_t grown = std::min(p.rvtSlots, std::max((slot + 32u) & ~31u, p.rvtColdAlloc + std::max(32u, p.rvtColdAlloc / 2)));
    for (int layer = 0; layer < 3; ++layer)
    {
        ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11ShaderResourceView> srv;
        if (!makeRvtColdLayer(p, layer, grown, p.rvtPagePx, tex, srv)) return false;
        for (uint32_t i = 0; i < p.rvtColdAlloc; ++i)
            p.context->CopySubresourceRegion(tex.Get(), D3D11CalcSubresource(0, i, 1), 0, 0, 0,
                                             p.rvtCold[layer].Get(), D3D11CalcSubresource(0, i, 1), nullptr);
        p.rvtCold[layer] = std::move(tex);
        p.rvtColdSRV[layer] = std::move(srv);
    }
    HE_LOG_INFO(RHI, "D3D11Renderer: RVT cold pool grew %u -> %u of %u pages (%.1f MB, BC7)", p.rvtColdAlloc, grown, p.rvtSlots,
                double(grown) * HE::blockEncodedBytes(p.rvtPagePx, p.rvtPagePx) * 3.0 / (1024.0 * 1024.0));
    p.rvtColdAlloc = grown;
    return true;
}

// The hot slice of a manager slot, taking one from the free list (or growing the hot arrays) when it has none.
static uint32_t rvtHotFor(D3D11RendererImpl& p, uint32_t slot)
{
    if (p.rvtSlotHot[slot] >= 0) return uint32_t(p.rvtSlotHot[slot]);
    if (p.rvtHotFree.empty())
    {
        const uint32_t before = p.rvtAlloc;
        if (!ensureRvtSlot(p, before) || p.rvtAlloc <= before) return 0xFFFFFFFFu;
        for (uint32_t i = p.rvtAlloc; i-- > before;) p.rvtHotFree.push_back(i);
    }
    const uint32_t hot = p.rvtHotFree.back();
    p.rvtHotFree.pop_back();
    p.rvtSlotHot[slot] = int32_t(hot);
    ++p.rvtStateVer;
    return hot;
}

// The table the shader reads: the manager's entries (slot | effective mip << 24) with each slot rewritten to say which
// array and which slice — a hot page is its hot slice, a cold page is bit 23 plus its slot (the cold arrays are indexed
// by slot). D3D11's single immediate context orders a CPU UpdateSubresource against later draws in the same context
// correctly by itself (unlike Metal's parallel command buffers), so — unlike MetalRenderer::UploadRvtTable — this
// updates the EXISTING texture in place; no new texture/no tear to guard against here.
// The manager sets its table once a frame while pages arrive, and a 100 km volume's is 2048^2 entries plus mips: the rewrite
// looks each slot up once (not a branch chain per entry) into a buffer the table keeps, not a fresh 16 MB one per call (6.5 ->
// 5.2 ms a frame in a flight over the 100 km test world, 27.11.; the rewrite itself is ~3 ms of it, the copy ~1).
static void uploadRvtTable(D3D11RendererImpl& p, D3D11RendererImpl::RvtTable& t)
{
    if (t.src.empty() || !t.tex) return;
    std::vector<uint32_t> slotMap(p.rvtSlots);
    for (uint32_t s = 0; s < p.rvtSlots; ++s)
        slotMap[s] = p.rvtSlotCold[s] ? (0x800000u | s) : p.rvtSlotHot[s] >= 0 ? uint32_t(p.rvtSlotHot[s]) : 0xFFFFFFFFu;
    std::vector<uint32_t>& mapped = t.mapped;
    for (size_t m = 0; m < t.src.size(); ++m)
    {
        const std::vector<uint32_t>& in = t.src[m];
        mapped.resize(in.size());
        for (size_t i = 0; i < in.size(); ++i)
        {
            const uint32_t e = in[i], slot = e & 0xFFFFFFu;
            const uint32_t to = (e == 0xFFFFFFFFu || slot >= p.rvtSlots) ? 0xFFFFFFFFu : slotMap[slot];
            mapped[i] = to == 0xFFFFFFFFu ? to : (e & 0xFF000000u) | to;   // never painted here: no page
        }
        const uint32_t ms = t.side >> m;
        p.context->UpdateSubresource(t.tex.Get(), static_cast<UINT>(m), nullptr, mapped.data(), ms * sizeof(uint32_t), 0);
    }
    t.stateVer = p.rvtStateVer;
}

// The encode jobs and the readbacks still on their way to them. A readback in flight is a STAGING texture per layer
// plus an EVENT query: D3D11's immediate-context Map() blocks until the GPU catches up, so the render thread polls the
// query (GetData with DONOTFLUSH) instead of mapping right away — the same page-fence idea Metal's completion handler
// gives for free. The BC7 encode of a mapped page runs as a Low-priority job on the engine's pool (JobSystem.h), so it
// shares the cores with the frame's other work instead of a thread of its own, and the pool's Low cap keeps workers
// free for the frame.
struct D3D11RendererImpl::RvtColdWork
{
    struct Todo   { uint32_t slot, ver; std::vector<uint8_t> rgba[3]; };
    struct Done   { uint32_t slot, ver; std::vector<uint8_t> blocks[3]; };
    struct Flight { uint32_t slot, ver; ComPtr<ID3D11Texture2D> staging[3]; ComPtr<ID3D11Query> query; };
    std::mutex              mutex;   // guards `done`, the only thing a pool worker touches
    std::deque<Done>        done;
    std::vector<Flight>     flights;
    std::vector<HE::JobHandle> jobs;   // render thread only: the encodes not yet pruned, so stop() can cancel and join them
    uint32_t                pagePx = 0;

    void start(uint32_t px) { pagePx = px; }

    void submit(Todo&& todo)
    {
        HE::JobDesc desc;
        desc.name = "D3D11::RvtColdEncode";
        desc.priority = HE::JobPriority::Low;
        jobs.push_back(globalPool().schedule([this, job = std::move(todo)] {
            Done out; out.slot = job.slot; out.ver = job.ver;
            bool ok = true;
            for (int layer = 0; layer < 3 && ok; ++layer)
                ok = HE::encodeBlocks(HE::BlockFormat::Bc7, job.rgba[layer].data(), pagePx, pagePx, /*srgb=*/false,
                                      /*quality=*/0, out.blocks[layer]);
            if (!ok) out.blocks[0].clear();   // an empty result: the page stays hot
            std::lock_guard<std::mutex> lock(mutex);
            done.push_back(std::move(out));
        }, std::move(desc)));
    }
    // Drops the handles of encodes that have finished (their result is in `done` or was cancelled).
    void pruneJobs()
    {
        std::erase_if(jobs, [](const HE::JobHandle& h) { return h.finished(); });
    }
    void stop()
    {
        // The jobs capture `this`: nothing may still run when it goes. A queued one ends Cancelled, a running one is waited for.
        for (HE::JobHandle& h : jobs) h.cancel();
        for (HE::JobHandle& h : jobs) h.wait();
        jobs.clear();
        flights.clear();   // ComPtr releases the staging textures/queries
    }
    ~RvtColdWork() { stop(); }
};

D3D11RendererImpl::~D3D11RendererImpl() { delete rvtWork; }

bool D3D11Renderer::CreateRvtPool(uint32_t slots, uint32_t pagePx)
{
    auto& p = *m_impl;
    DestroyRvtPool();
    if (!p.device || !p.postFxReady || slots == 0 || slots > 2048 || pagePx < 8 || pagePx > 1024) return false;
    static const bool s_grow = [] { const char* e = std::getenv("HE_RVT_GROW"); return !(e && *e == '0'); }();
    const uint32_t first = s_grow ? std::min(slots, 64u) : slots;
    static const bool packWanted = [] { const char* e = std::getenv("HE_RVT_PACK"); return !(e && *e == '0'); }();
    p.rvtPack = packWanted;
    for (int layer = 0; layer < 3; ++layer)
    {
        if (!makeRvtPoolLayer(p, layer, first, pagePx, p.rvtPack && layer > 0, p.rvtPool[layer], p.rvtPoolSRV[layer]))
        {
            DestroyRvtPool();
            return false;
        }
    }
    p.rvtAlloc = first;
    p.rvtSlotHot.assign(slots, -1);
    p.rvtSlotCold.assign(slots, 0);
    p.rvtSlotBusy.assign(slots, 0);
    p.rvtSlotVer.assign(slots, 0);
    p.rvtSlotPainted.assign(slots, 0);
    p.rvtHotFree.clear();
    for (uint32_t i = first; i-- > 0;) p.rvtHotFree.push_back(i);   // pop_back hands out the lowest first
    p.rvtColdOn = false;   // probed lazily in UpdateRvtCold, once the pool exists
    {
        D3D11_TEXTURE2D_DESC cd{};
        cd.Width = cd.Height = pagePx;
        cd.MipLevels = cd.ArraySize = 1;
        cd.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        cd.SampleDesc.Count = 1;
        cd.Usage = D3D11_USAGE_DEFAULT;
        // SHADER_RESOURCE too (Thema 333 step 10): the RG8 pack pass reads the just-finished page back with this SRV
        // (rvtPageSRV) — unused while HE_RVT_PACK=0, harmless to declare either way.
        cd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        D3D11_TEXTURE2D_DESC dd = cd;
        dd.Format = DXGI_FORMAT_R24G8_TYPELESS;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        bool ok = SUCCEEDED(p.device->CreateTexture2D(&cd, nullptr, &p.rvtPageTex))
               && SUCCEEDED(p.device->CreateTexture2D(&dd, nullptr, &p.rvtPageDepth));
        if (ok) { rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;      ok = SUCCEEDED(p.device->CreateRenderTargetView(p.rvtPageTex.Get(), &rd, &p.rvtPageRTV[0])); }
        if (ok) { rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; ok = SUCCEEDED(p.device->CreateRenderTargetView(p.rvtPageTex.Get(), &rd, &p.rvtPageRTV[1])); }
        if (ok)
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;   // the pack pass reads layer>0's page, always drawn via rvtPageRTV[0] (UNORM, not sRGB)
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MipLevels = 1;
            ok = SUCCEEDED(p.device->CreateShaderResourceView(p.rvtPageTex.Get(), &sd, &p.rvtPageSRV));
        }
        if (ok) p.createDepthViews(p.rvtPageDepth.Get(), p.rvtPageDSV, p.rvtPageDepthSRV);
        if (!ok || !p.rvtPageDSV) { DestroyRvtPool(); return false; }
    }
    p.rvtSlots  = slots;
    p.rvtPagePx = pagePx;
    return true;
}

void D3D11Renderer::DestroyRvtPool()
{
    auto& p = *m_impl;
    if (p.rvtWork) { p.rvtWork->stop(); delete p.rvtWork; p.rvtWork = nullptr; }
    for (int layer = 0; layer < 3; ++layer) { p.rvtPoolSRV[layer].Reset(); p.rvtPool[layer].Reset(); }
    for (int layer = 0; layer < 3; ++layer) { p.rvtColdSRV[layer].Reset(); p.rvtCold[layer].Reset(); }
    p.rvtTables.clear();
    p.rvtPageTex.Reset(); p.rvtPageRTV[0].Reset(); p.rvtPageRTV[1].Reset(); p.rvtPageSRV.Reset();
    p.rvtPageDepth.Reset(); p.rvtPageDSV.Reset(); p.rvtPageDepthSRV.Reset();
    p.rvtSlots = p.rvtAlloc = p.rvtPagePx = p.rvtColdAlloc = 0;
    p.rvtColdOn = false;
    p.rvtPack = false;   // the pack pipeline itself (rvtPackVS/PS/CB/RS) is renderer-lifetime, not pool-lifetime
    p.rvtStateVer = 1;
    p.rvtRealFrames = 0;
    p.rvtSlotHot.clear(); p.rvtSlotCold.clear(); p.rvtSlotBusy.clear(); p.rvtSlotVer.clear(); p.rvtSlotPainted.clear();
    p.rvtHotFree.clear();
}

// One virtual texture page (Thema 333): the scene, as it stands, drawn through ONE camera into the page-sized target and
// copied into the pool. Not RenderSceneImage's frame: no viewport pair and no HDR/post set made and released per call,
// no post chain (the target is UNORM, so the output merger clamps, and the sRGB view encodes layer 0). The draw is
// DrawScene itself, so the landscape material binds exactly as it does on screen.
bool D3D11Renderer::RenderRvtPage(const EditorCameraOverride& camera, uint32_t px)
{
    auto& p = *m_impl;
    if (!p.device || !p.context || !p.rvtPageTex || px != p.rvtPagePx) return false;
    if (camera.rvtLayer < 0 || camera.rvtLayer > 2 || camera.rvtSlot < 0 || uint32_t(camera.rvtSlot) >= p.rvtSlots) return false;

    // What the frame reads that this changes, put back afterwards (RenderSceneImage's list, minus the viewport pair).
    const EditorCameraOverride liveCam = m_editorCamera;
    const bool  liveSsao = p.ssaoEnabled, liveSsr = p.ssrEnabled, liveGi = p.giEnabled, liveGiRefl = p.giReflEnabled, liveTaa = p.taaFrame;
    const HE::RenderPath livePath = m_renderPath;
    const D3D11RendererImpl::FrameCounters liveCounters = p.counters;
    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    p.context->OMGetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.GetAddressOf());
    UINT nvp = 1; D3D11_VIEWPORT prevVP{};
    p.context->RSGetViewports(&nvp, &prevVP);

    m_editorCamera = camera;
    p.ssaoEnabled = p.ssrEnabled = p.giEnabled = p.giReflEnabled = p.taaFrame = false;
    m_renderPath = HE::RenderPath::Forward;
    // The three layers of a page are painted one after the other from the same camera over the same world: the first one
    // walks the scene, the other two find the walk where it was left (RenderExtractor::beginFrame). The world is not
    // edited in between (the layers differ only in rvtMaterial, which is applied after the walk).
    if (camera.rvtLayer == 0) p.m_extractor.beginFrame();

    ID3D11RenderTargetView* rtv = p.rvtPageRTV[camera.rvtLayer == 0 ? 1 : 0].Get();
    const float bg[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    D3D11_VIEWPORT vp{}; vp.Width = vp.Height = static_cast<float>(px); vp.MaxDepth = 1.0f;
    p.context->OMSetRenderTargets(1, &rtv, p.rvtPageDSV.Get());
    p.context->ClearRenderTargetView(rtv, bg);
    p.context->ClearDepthStencilView(p.rvtPageDSV.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);   // reversed-Z far (DrawScene's camera pass)
    p.context->RSSetViewports(1, &vp);
    p.rvtPagePass = true;
    DrawScene(static_cast<int>(px), static_cast<int>(px));
    p.rvtPagePass = false;
    if (camera.rvtLayer == 2) p.m_extractor.endFrame();
    { ID3D11RenderTargetView* n = nullptr; p.context->OMSetRenderTargets(1, &n, nullptr); }
    {
        const uint32_t slot = uint32_t(camera.rvtSlot);
        if (camera.rvtLayer == 0)
        {
            // A new picture of this page: an encode of the old one is stale, a cold page is hot again, its age starts over.
            ++p.rvtSlotVer[slot];
            p.rvtSlotPainted[slot] = p.rvtRealFrames;
        }
        const uint32_t hotSlice = rvtHotFor(p, slot);
        // Only clear the cold flag once a hot slice actually backs the slot — if the pool is full,
        // the slot's BC7 data in rvtCold[] is still the last-known-good page and must stay readable.
        if (camera.rvtLayer == 0 && hotSlice != 0xFFFFFFFFu && p.rvtSlotCold[slot])
        {
            p.rvtSlotCold[slot] = 0;
            ++p.rvtStateVer;
        }
        if (hotSlice != 0xFFFFFFFFu)
        {
            const bool packed = p.rvtPack && camera.rvtLayer > 0;
            if (!packed)
                p.context->CopySubresourceRegion(p.rvtPool[camera.rvtLayer].Get(), D3D11CalcSubresource(0, hotSlice, 1), 0, 0, 0,
                                                 p.rvtPageTex.Get(), 0, nullptr);
            else if (ensureRvtPackPipeline(p) && p.rvtPageSRV)
                packRvtPage(p, camera.rvtLayer, hotSlice, px);
            else
                HE_LOG_WARN(RHI, "D3D11Renderer: RVT page pack unavailable, slot %u layer %d not written this paint",
                            slot, camera.rvtLayer);
        }
    }

    p.context->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    if (nvp) p.context->RSSetViewports(1, &prevVP);
    m_editorCamera = liveCam;
    p.ssaoEnabled = liveSsao; p.ssrEnabled = liveSsr; p.giEnabled = liveGi; p.giReflEnabled = liveGiRefl; p.taaFrame = liveTaa;
    m_renderPath = livePath;
    p.counters = liveCounters;

    return true;
}

void D3D11Renderer::ReleaseRvtConsumer(const HE::UUID& consumerMaterial)
{
    m_impl->rvtTables.erase(consumerMaterial);
}

bool D3D11Renderer::SetRvtPageTable(const HE::UUID& consumerMaterial, const std::vector<std::vector<uint32_t>>& mips)
{
    auto& p = *m_impl;
    if (!p.device || !p.context || !p.rvtSlots || mips.empty() || mips.size() > 12) return false;
    uint32_t side = 1;
    while (uint64_t(side) * side < mips[0].size()) ++side;
    if (uint64_t(side) * side != mips[0].size() || (side & (side - 1)) != 0 || side > 4096) return false;   // a power of two
    for (size_t m = 0; m < mips.size(); ++m)
    {
        const uint32_t ms = side >> m;
        if (ms == 0 || mips[m].size() != size_t(ms) * ms) return false;
    }
    D3D11RendererImpl::RvtTable& t = p.rvtTables[consumerMaterial];
    if (!t.tex || t.side != side || t.mips != mips.size())
    {
        t.srv.Reset(); t.tex.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = side;
        td.MipLevels = static_cast<UINT>(mips.size());
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32_UINT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(p.device->CreateTexture2D(&td, nullptr, &t.tex)) ||
            FAILED(p.device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv)))
        {
            p.rvtTables.erase(consumerMaterial);
            return false;
        }
        t.side = side;
        t.mips = static_cast<uint32_t>(mips.size());
    }
    t.src = mips;
    uploadRvtTable(p, t);
    return true;
}

bool D3D11Renderer::ReadbackRvtPageTable(const HE::UUID& consumerMaterial, std::vector<std::vector<uint32_t>>& mips)
{
    auto& p = *m_impl;
    const auto found = p.rvtTables.find(consumerMaterial);
    if (found == p.rvtTables.end() || !found->second.tex) return false;
    mips = found->second.src;   // the manager's form (what the witness compares against); the GPU texture holds the rewritten one
    return true;
}

bool D3D11Renderer::ReadbackRvtSlot(int layer, uint32_t slot, std::vector<uint8_t>& rgba)
{
    auto& p = *m_impl;
    // A cold page lives as BC7 blocks only: the witnesses read pages straight after painting them, hot.
    if (layer < 0 || layer >= 3 || !p.rvtPool[layer] || slot >= p.rvtSlots || slot >= p.rvtSlotHot.size() || p.rvtSlotHot[slot] < 0)
        return false;
    const bool rg = p.rvtPack && layer > 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = p.rvtPagePx;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = rg ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(p.device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    p.context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, p.rvtPool[layer].Get(),
                                     D3D11CalcSubresource(0, UINT(p.rvtSlotHot[slot]), 1), nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(p.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
    if (rg)
    {
        // Two channels in the pool: normal (x, z) comes back as R and B, the surface as R and G, the rest zero
        // (RvtLayerChannels: layer 1 = 0x5, layer 2 = 0x3).
        rgba.assign(static_cast<size_t>(p.rvtPagePx) * p.rvtPagePx * 4, 0);
        const int gDst = layer == 1 ? 2 : 1;
        for (uint32_t y = 0; y < p.rvtPagePx; ++y)
        {
            const uint8_t* row = src + static_cast<size_t>(y) * mapped.RowPitch;
            for (uint32_t x = 0; x < p.rvtPagePx; ++x)
            {
                const size_t di = (static_cast<size_t>(y) * p.rvtPagePx + x) * 4;
                rgba[di + 0] = row[x * 2 + 0];
                rgba[di + gDst] = row[x * 2 + 1];
                rgba[di + 3] = 255;
            }
        }
    }
    else
    {
        rgba.resize(static_cast<size_t>(p.rvtPagePx) * p.rvtPagePx * 4);
        for (uint32_t y = 0; y < p.rvtPagePx; ++y)
            std::memcpy(rgba.data() + static_cast<size_t>(y) * p.rvtPagePx * 4, src + static_cast<size_t>(y) * mapped.RowPitch,
                        static_cast<size_t>(p.rvtPagePx) * 4);
    }
    p.context->Unmap(staging.Get(), 0);
    return true;
}

uint32_t D3D11Renderer::RvtLayerChannels(int layer) const
{
    auto& p = *m_impl;
    if (!p.rvtPack) return 0xFu;
    return layer == 1 ? 0x5u : layer == 2 ? 0x3u : 0xFu;   // normal: R and B (x, z); surface: R and G; albedo: all
}

// Once per real frame (Render(), not RenderSceneImage/RenderRvtPage: those never call this): ages pages, harvests
// finished encodes/readbacks, starts new readbacks for pages that stood still, re-uploads tables whose entries changed
// temperature. Mirrors MetalRenderer::UpdateRvtCold (step 6j); D3D11 polls a query instead of a completion handler.
void D3D11Renderer::UpdateRvtCold()
{
    auto& p = *m_impl;
    if (!p.rvtSlots || !p.rvtPool[0]) return;
    ++p.rvtRealFrames;

    static const bool coldWanted = [] { const char* e = std::getenv("HE_RVT_COLD"); return !(e && *e == '0'); }();
    if (!p.rvtColdOn && coldWanted)
    {
        std::vector<uint8_t> probe(16 * 16 * 4, 128), blocks;
        p.rvtColdOn = HE::encodeBlocks(HE::BlockFormat::Bc7, probe.data(), 16, 16, false, 0, blocks);
    }
    if (!p.rvtColdOn) return;

    // bc7enc's tables are a few KB (bc7enc_compress_block_init), nowhere near astcenc's ~40 MB context, so there is no
    // Metal-style reason to wait for a big working set before compression starts: default 0 (always on once wanted).
    static const uint32_t coldMin = [] { const char* e = std::getenv("HE_RVT_COLD_MIN"); return e && *e ? uint32_t(std::max(0, std::atoi(e))) : 0u; }();
    const uint32_t hotUsed = p.rvtAlloc - uint32_t(p.rvtHotFree.size());
    if (!p.rvtWork && hotUsed >= coldMin)
    {
        p.rvtWork = new D3D11RendererImpl::RvtColdWork();
        p.rvtWork->start(p.rvtPagePx);
        HE_LOG_INFO(RHI, "D3D11Renderer: RVT cold pool: %u hot pages in use, compressing the pages that stand still", hotUsed);
    }
    if (p.rvtWork)
    {
        static const uint64_t coldAfter = [] { const char* e = std::getenv("HE_RVT_COLD_AFTER"); return e && *e ? uint64_t(std::max(1, std::atoi(e))) : 120ull; }();
        auto& w = *p.rvtWork;
        const uint32_t px = p.rvtPagePx;
        const size_t pageBytes = size_t(px) * px * 4;

        // 1. Encodes that came back: the page goes cold if it was not painted again meanwhile.
        std::deque<D3D11RendererImpl::RvtColdWork::Done> finished;
        { std::lock_guard<std::mutex> lock(w.mutex); finished.swap(w.done); }
        w.pruneJobs();
        for (auto& d : finished)
        {
            p.rvtSlotBusy[d.slot] = 0;
            if (d.blocks[0].empty() || d.ver != p.rvtSlotVer[d.slot] || p.rvtSlotHot[d.slot] < 0 || p.rvtSlotCold[d.slot]) continue;
            if (!ensureRvtColdSlot(p, d.slot)) continue;
            const uint32_t bx = (px + 3) / 4, rowPitch = bx * 16;
            for (int layer = 0; layer < 3; ++layer)
                p.context->UpdateSubresource(p.rvtCold[layer].Get(), D3D11CalcSubresource(0, d.slot, 1), nullptr,
                                             d.blocks[layer].data(), rowPitch, 0);
            p.rvtHotFree.push_back(uint32_t(p.rvtSlotHot[d.slot]));
            p.rvtSlotHot[d.slot] = -1;
            p.rvtSlotCold[d.slot] = 1;
            ++p.rvtStateVer;
        }

        // 2. Readbacks whose GPU copy has finished (polled, never blocked): map, hand the RGBA bytes to an encode job.
        for (auto it = w.flights.begin(); it != w.flights.end();)
        {
            if (p.context->GetData(it->query.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) { ++it; continue; }
            D3D11RendererImpl::RvtColdWork::Todo job; job.slot = it->slot; job.ver = it->ver;
            bool ok = true;
            for (int layer = 0; layer < 3 && ok; ++layer)
            {
                D3D11_MAPPED_SUBRESOURCE mp{};
                ok = SUCCEEDED(p.context->Map(it->staging[layer].Get(), 0, D3D11_MAP_READ, 0, &mp));
                if (!ok) break;
                job.rgba[layer].resize(pageBytes);
                const uint8_t* s = static_cast<const uint8_t*>(mp.pData);
                if (p.rvtPack && layer > 0)
                {
                    // RG8 staging: expand to RGBA for the BC7 encoder input (R, G; B, A fixed) — matches RvtLookup.h's
                    // cold branch, which reads t.xy under HE_RVT_RGNORMAL regardless of hot or cold.
                    for (uint32_t y = 0; y < px; ++y)
                    {
                        const uint8_t* row = s + size_t(y) * mp.RowPitch;
                        uint8_t* dst = job.rgba[layer].data() + size_t(y) * px * 4;
                        for (uint32_t x = 0; x < px; ++x)
                        {
                            dst[x * 4 + 0] = row[x * 2 + 0];
                            dst[x * 4 + 1] = row[x * 2 + 1];
                            dst[x * 4 + 2] = 0;
                            dst[x * 4 + 3] = 255;
                        }
                    }
                }
                else
                    for (uint32_t y = 0; y < px; ++y)
                        std::memcpy(job.rgba[layer].data() + size_t(y) * px * 4, s + size_t(y) * mp.RowPitch, size_t(px) * 4);
                p.context->Unmap(it->staging[layer].Get(), 0);
            }
            if (ok) w.submit(std::move(job));
            else p.rvtSlotBusy[it->slot] = 0;
            it = w.flights.erase(it);
        }

        // 3. Pages that have stood still long enough: start a readback (at most two a frame, six in flight).
        int started = 0;
        for (uint32_t slot = 0; slot < p.rvtSlots && started < 2 && w.flights.size() < 6; ++slot)
        {
            if (p.rvtSlotHot[slot] < 0 || p.rvtSlotCold[slot] || p.rvtSlotBusy[slot]) continue;
            if (p.rvtRealFrames - p.rvtSlotPainted[slot] < coldAfter) continue;
            D3D11RendererImpl::RvtColdWork::Flight f; f.slot = slot; f.ver = p.rvtSlotVer[slot];
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = desc.Height = px; desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            bool ok = true;
            for (int layer = 0; layer < 3 && ok; ++layer)
            {
                D3D11_TEXTURE2D_DESC d2 = desc;
                if (p.rvtPack && layer > 0) d2.Format = DXGI_FORMAT_R8G8_UNORM;
                ok = SUCCEEDED(p.device->CreateTexture2D(&d2, nullptr, &f.staging[layer]));
            }
            D3D11_QUERY_DESC qd{}; qd.Query = D3D11_QUERY_EVENT;
            if (ok) ok = SUCCEEDED(p.device->CreateQuery(&qd, &f.query));
            if (!ok) break;
            for (int layer = 0; layer < 3; ++layer)
                p.context->CopySubresourceRegion(f.staging[layer].Get(), 0, 0, 0, 0, p.rvtPool[layer].Get(),
                                                 D3D11CalcSubresource(0, UINT(p.rvtSlotHot[slot]), 1), nullptr);
            p.context->End(f.query.Get());
            w.flights.push_back(std::move(f));
            p.rvtSlotBusy[slot] = 1;
            ++started;
        }
    }

    // 4. Tables whose entries are out of date (a page changed temperature or got a hot slice since the last upload).
    for (auto& kv : p.rvtTables)
        if (kv.second.stateVer != p.rvtStateVer) uploadRvtTable(p, kv.second);
}

// ─── One still from somebody else's camera ────────────────────────────────────
// The contract is in IRenderer.h; the shape is Metal's (MetalRenderer.mm,
// RenderSceneImage): the live viewport pair is SET ASIDE (moved out of the
// members, not released — createViewportRT starts by resetting whatever is in
// them), createViewportRT builds a fresh pair at the requested size, one
// DrawViewportFrame fills it (the same frame Render() draws, minus the
// swapchain part: no overlay, no Present), CaptureViewport reads it back, the
// pair is released and the live pair moved back. GetViewportTexture never
// answers with the screenshot's texture, so the UI built later this frame
// shows the editor's own view, not the client's.
//
// Two things this backend has to do that Metal and GL get for free:
//
// * The HDR/LDR/bloom/SSAO targets are built ONLY by createViewportRT, and
//   Render() only calls that when the request differs from the live size —
//   which it will not, once the live size is back. So the intermediates are
//   rebuilt at the live size here, or the next real frame would draw a
//   request-sized HDR image into the live viewport.
// * The per-camera temporal state is TAA's history and forward SSR's (the
//   previous frame's HDR copy plus its half-res ping-pong). Both get GL's TAA
//   rule: invalid before the still (explicitly for TAA — a request at exactly
//   the viewport's size keeps its targets; implicitly for SSR, createHDRTargets
//   drops the copy and destroySSRTargets the ping-pong) and invalid after, so
//   the screenshot does not blend or reflect the viewport's past and the
//   viewport not the screenshot's. One unconverged / SSR-less frame on each
//   side, no ghost. GI probe history is world-space and stays.
//
// Not run: the GPU-timer frame, the overlay, Present, the counter reset —
// those belong to REAL frames. Per-request path, not per-frame.
bool D3D11Renderer::RenderSceneImage(const EditorCameraOverride& camera, uint32_t width,
                                     uint32_t height, std::vector<uint8_t>& rgba)
{
    auto& p = *m_impl;
    if (!p.device || !p.context) return false;
    if (width == 0 || height == 0) return false;
    // A virtual texture page has its own lean pass (the general path below stays the fallback and the reference).
    if (camera.rvtSlot >= 0 && p.rvtPageTex && width == p.rvtPagePx && height == p.rvtPagePx)
    {
        rgba.clear();
        return RenderRvtPage(camera, width);
    }

    // Everything the frame reads that the request changes, saved by value.
    ComPtr<ID3D11Texture2D>          liveTex      = std::move(p.viewportTex);
    ComPtr<ID3D11RenderTargetView>   liveRTV      = std::move(p.viewportRTV);
    ComPtr<ID3D11ShaderResourceView> liveSRV      = std::move(p.viewportSRV);
    ComPtr<ID3D11Texture2D>          liveDepth    = std::move(p.viewportDepth);
    ComPtr<ID3D11DepthStencilView>   liveDSV      = std::move(p.viewportDSV);
    ComPtr<ID3D11ShaderResourceView> liveDepthSRV = std::move(p.viewportDepthSRV);
    const uint32_t                   liveW        = p.viewportW;
    const uint32_t                   liveH        = p.viewportH;
    const uint32_t                   liveSceneW   = p.sceneW;
    const uint32_t                   liveSceneH   = p.sceneH;
    const uint32_t                   liveReqW     = p.viewportReqW;
    const uint32_t                   liveReqH     = p.viewportReqH;
    const EditorCameraOverride       liveCam      = m_editorCamera;
    // The counters are the profiler's picture of the last real frame; the
    // screenshot's draws would sit there until the next Render() otherwise.
    const D3D11RendererImpl::FrameCounters liveCounters = p.counters;

    p.viewportW    = 0;
    p.viewportH    = 0;
    p.viewportReqW = width;
    p.viewportReqH = height;
    m_editorCamera = camera;

    // Fresh pair at the request (plus HDR & co. at that size; SSR history gone). A still is never scaled.
    p.stillFrame = true;
    p.createViewportRT(width, height);
    p.stillFrame = false;
    p.taaHistoryValid = false;

    // A raw capture is the materials' own colour: every effect that would change it is off for this frame
    // and back afterwards (members the frame reads, saved by value like the camera above). Forward, because
    // the deferred resolve lights the G-buffer.
    const bool  liveRaw = p.rawCapture, liveSrgb = p.rawSrgb;
    const bool  liveBloom = p.bloomEnabled, liveSsao = p.ssaoEnabled, liveSsr = p.ssrEnabled;
    const bool  liveGi = p.giEnabled, liveGiRefl = p.giReflEnabled;
    const HE::AAMethod   liveAa   = p.aaMethod;
    const HE::RenderPath livePath = m_renderPath;
    if (camera.rawOutput)
    {
        p.rawCapture = true;
        p.rawSrgb    = camera.rawSrgb;
        p.bloomEnabled = p.ssaoEnabled = p.ssrEnabled = false;
        p.giEnabled = p.giReflEnabled = false;
        p.aaMethod  = HE::AAMethod::Off;
        m_renderPath = HE::RenderPath::Forward;
    }

    bool ok = p.viewportRTV && p.viewportDSV;
    if (ok)
    {
        DrawViewportFrame();
        // The staging Map waits for the GPU; no world → the cleared target,
        // honestly black, which is what the viewport would show too.
        uint32_t gotW = 0, gotH = 0;
        if (camera.rvtSlot >= 0)
        {
            // A virtual texture page: the picture never leaves the GPU (Thema 333). This branch predates RenderRvtPage
            // (the early return above takes every real call once a pool exists at the pool's own page size) and does a
            // format-identical copy — which a packed layer (RG8) cannot take; refuse rather than write a garbled slice
            // (Thema 333 step 10).
            ok = camera.rvtLayer >= 0 && camera.rvtLayer < 3 && p.rvtPool[camera.rvtLayer]
              && width == p.rvtPagePx && height == p.rvtPagePx && ensureRvtSlot(p, uint32_t(camera.rvtSlot))
              && !(p.rvtPack && camera.rvtLayer > 0);
            if (ok)
                p.context->CopySubresourceRegion(p.rvtPool[camera.rvtLayer].Get(),
                                                 D3D11CalcSubresource(0, UINT(camera.rvtSlot), 1), 0, 0, 0,
                                                 p.viewportTex.Get(), 0, nullptr);
            rgba.clear();
        }
        else
            ok = CaptureViewport(rgba, gotW, gotH) && gotW == width && gotH == height;
    }

    // The screenshot pair is released the way createViewportRT releases every
    // viewport target (the runtime keeps in-flight references alive); the live
    // pair comes straight back.
    p.viewportTex.Reset(); p.viewportRTV.Reset(); p.viewportSRV.Reset();
    p.viewportDepth.Reset(); p.viewportDSV.Reset(); p.viewportDepthSRV.Reset();
    p.viewportTex      = std::move(liveTex);
    p.viewportRTV      = std::move(liveRTV);
    p.viewportSRV      = std::move(liveSRV);
    p.viewportDepth    = std::move(liveDepth);
    p.viewportDSV      = std::move(liveDSV);
    p.viewportDepthSRV = std::move(liveDepthSRV);
    p.viewportW        = liveW;
    p.viewportH        = liveH;
    p.sceneW           = liveSceneW;
    p.sceneH           = liveSceneH;
    p.viewportReqW     = liveReqW;
    p.viewportReqH     = liveReqH;
    m_editorCamera     = liveCam;
    p.counters         = liveCounters;
    p.rawCapture = liveRaw; p.rawSrgb = liveSrgb;
    p.bloomEnabled = liveBloom; p.ssaoEnabled = liveSsao; p.ssrEnabled = liveSsr;
    p.giEnabled = liveGi; p.giReflEnabled = liveGiRefl;
    p.aaMethod = liveAa;
    m_renderPath = livePath;
    // Intermediates back to the live size (see above). No live viewport (the
    // direct-to-swapchain path) means nothing reads them; leave them.
    // A scaled live set always: the still's targets were made at its full size, the live depth is the scene size.
    if (liveW && liveH && (liveW != width || liveH != height || p.sceneScaled()))
        p.createHDRTargets(liveSceneW, liveSceneH);
    // The SSR history is the screenshot camera's now (a same-size request kept
    // the targets, and the frame just captured into them). So is TAA's: the
    // still's resolve marked it valid.
    p.ssrColorHistValid = false;
    p.ssrHistValid      = false;
    p.taaHistoryValid   = false;

    if (!ok) rgba.clear();
    return ok;
}

// ─── Any world into a preview target ──────────────────────────────────────────
// The contract is in IRenderer.h; the steps are GL's RenderWorldPreview
// (OpenGLRenderer.cpp) one for one: its OWN extractor (m_extractor carries the
// scene's day-night state), sky first without depth, grid lines that write no
// depth, static meshes, skinned meshes, then the scene's tonemap into the RGBA8
// texture ImGui samples. Same lighting numbers (kWorldPreviewPSHLSL), same grid
// (WorldPreviewGrid.h), same background.
//
// Called while the editor builds its UI, i.e. between frames. The immediate
// context's target and viewport are put back anyway, so a call from anywhere
// else cannot leave the next pass drawing into a preview texture.
void* D3D11Renderer::RenderWorldPreview(ContentManager& cm, HorizonWorld& world,
                                        uint32_t width, uint32_t height,
                                        const EditorCameraOverride& camera,
                                        const glm::vec3& origin,
                                        const WorldPreviewEnv& env,
                                        glm::mat4* outViewProj,
                                        uint32_t slot)
{
    auto& p = *m_impl;
    if (!p.device || !p.context) return nullptr;
    const int W = std::clamp(static_cast<int>(width),  32, 4096);
    const int H = std::clamp(static_cast<int>(height), 32, 4096);
    if (!m_contentManager) m_contentManager = &cm;
    if (!p.ensureWorldPreviewPipeline()) return nullptr;
    D3D11RendererImpl::WorldPreviewTarget& wp = p.worldPreview[std::min(slot, kWorldPreviewSlots - 1)];
    if (!p.ensureWorldPreviewTarget(wp, W, H)) return nullptr;

    // Camera, snapshot, sky and light — shared with D3D12/Vulkan. viewProj is
    // GL clip (what the caller rebuilds with worldPreviewProjection); the draws
    // get the reversed-Z matrix built from its projection (like the scene), the sky the GL one.
    HE::WorldPreviewFrame frame;
    HE::buildWorldPreviewFrame(m_contentManager, world, camera, env,
                               static_cast<float>(W) / static_cast<float>(H), frame);
    const RenderWorld& snapshot = frame.snapshot;
    const glm::mat4    viewProj = frame.viewProj;
    const glm::mat4    drawVP   = HE::reversedZProjection(frame.proj) * snapshot.camera.view;
    const glm::vec3    camPos   = frame.camPos;
    if (outViewProj) *outViewProj = viewProj;

    ID3D11DeviceContext* ctx = p.context.Get();
    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    ctx->OMGetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.GetAddressOf());
    UINT prevVPCount = 1;
    D3D11_VIEWPORT prevVP{};
    ctx->RSGetViewports(&prevVPCount, &prevVP);

    D3D11_VIEWPORT vp{};
    vp.Width    = static_cast<float>(W);
    vp.Height   = static_cast<float>(H);
    vp.MaxDepth = 1.0f;
    // Studio background, LINEAR — the tonemap below lifts it (kPreviewBackground).
    const float clear[4] = { HE::kPreviewBackground[0], HE::kPreviewBackground[1],
                             HE::kPreviewBackground[2], 1.0f };
    ctx->OMSetRenderTargets(1, wp.hdrRTV.GetAddressOf(), wp.dsv.Get());
    ctx->ClearRenderTargetView(wp.hdrRTV.Get(), clear);
    ctx->ClearDepthStencilView(wp.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);   // reversed-Z far
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);

    // ── Sky FIRST, unlike the scene: the grid writes no depth, so a sky drawn
    // after it would paint straight over it. Clock stopped (HE_SKY_TIME for a
    // reproducible headless shot), as on Metal — nothing drifts in a preview.
    if (env.sky && p.skyReady)
    {
        float skyClock = 0.0f;
        if (const char* ov = std::getenv("HE_SKY_TIME"); ov && *ov)
            skyClock = static_cast<float>(std::atof(ov));
        p.drawSky(ctx, glm::inverse(viewProj), snapshot.sunDirection, frame.sky, camPos, skyClock);
    }

    // ── Grid + origin marker: lines only, no depth writes, so neither the
    // underside of the mesh nor (with a sky) the lower half of the world is
    // hidden.
    if (env.grid && p.debugReady)
    {
        std::vector<float> verts;
        HE::buildPreviewGrid(HE::worldPreviewGridExtent(camPos, origin), 1.0f, verts, origin);
        std::vector<DebugLine> lines;
        lines.reserve(verts.size() / 12);
        for (size_t i = 0; i + 11 < verts.size(); i += 12)
            lines.push_back({ { verts[i],     verts[i + 1], verts[i + 2] },
                              { verts[i + 6], verts[i + 7], verts[i + 8] },
                              { verts[i + 3], verts[i + 4], verts[i + 5] } });
        p.drawDebugLines(ctx, drawVP, lines, p.depthReadOnlyState.Get());
    }

    auto uploadObject = [&](const glm::mat4& model, const glm::vec3& color, bool hasTex,
                            float metallic, float roughness)
    {
        PerObjectCB o{};
        o.mvp   = drawVP * model;
        o.model = model;
        o.color = glm::vec4(color, hasTex ? 1.0f : 0.0f);
        o.pbr   = glm::vec4(metallic, roughness, 1.0f, 0.0f);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(p.perObjectCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            std::memcpy(m.pData, &o, sizeof(o));
            ctx->Unmap(p.perObjectCB.Get(), 0);
        }
    };
    {
        const glm::vec4 light[4] = { glm::vec4(camPos, 1.0f), frame.sun,
                                     glm::vec4(frame.sunColor, 1.0f), glm::vec4(frame.ambient, 1.0f) };
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(p.previewLightCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            std::memcpy(m.pData, light, sizeof(light));
            ctx->Unmap(p.previewLightCB.Get(), 0);
        }
    }
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->OMSetDepthStencilState(p.depthState.Get(), 0);
    ctx->RSSetState(p.rasterState.Get());   // the scene's: no culling (winding not guaranteed), depth clip on
    ctx->VSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
    ctx->PSSetConstantBuffers(1, 1, p.previewLightCB.GetAddressOf());
    ctx->PSSetSamplers(0, 1, p.samplerFull.GetAddressOf()); // previews keep full texture detail

    // ── Static meshes.
    ctx->IASetInputLayout(p.inputLayout.Get());
    ctx->VSSetShader(p.vs.Get(), nullptr, 0);
    ctx->PSSetShader(p.previewMeshPS.Get(), nullptr, 0);
    for (const RenderObject& obj : snapshot.objects)
    {
        const GpuMesh* mesh = p.resolveMesh(obj.meshAssetId, m_contentManager);
        if (!mesh || !mesh->vbuf || !mesh->ibuf || mesh->indexCount == 0) continue;
        uploadObject(obj.transform, obj.baseColor, mesh->texture.Get() != nullptr, obj.metallic, obj.roughness);
        ID3D11ShaderResourceView* srv = mesh->texture ? mesh->texture.Get() : p.dummyTexture.Get();
        ctx->PSSetShaderResources(0, 1, &srv);
        mesh->bind(ctx);
        ctx->DrawIndexed(mesh->indexCount, 0, 0);
    }

    // ── Skinned meshes (the pose the AnimatorHost last wrote, or the bind pose).
    if (p.skinnedVS && p.skinnedLayout && p.bonesCB && !snapshot.skinnedObjects.empty())
    {
        constexpr int kMaxBones = 128;
        ctx->IASetInputLayout(p.skinnedLayout.Get());
        ctx->VSSetShader(p.skinnedVS.Get(), nullptr, 0);
        ctx->PSSetShader(p.previewSkinnedPS.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(2, 1, p.bonesCB.GetAddressOf());
        std::vector<glm::mat4> bones(kMaxBones);
        for (const SkinnedRenderObject& obj : snapshot.skinnedObjects)
        {
            const GpuSkeletalMesh* smesh = p.resolveSkeletalMesh(obj.meshAssetId, m_contentManager);
            if (!smesh || !smesh->vb || !smesh->ib || smesh->indexCount <= 0) continue;
            std::fill(bones.begin(), bones.end(), glm::mat4(1.0f));
            const size_t boneCount = std::min(obj.boneMatrices.size(), static_cast<size_t>(kMaxBones));
            std::copy_n(obj.boneMatrices.begin(), boneCount, bones.begin());
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(p.bonesCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
            {
                std::memcpy(m.pData, bones.data(), kMaxBones * sizeof(glm::mat4));
                ctx->Unmap(p.bonesCB.Get(), 0);
            }
            // Pbr zero: GL's skinned preview has no highlight to drive.
            uploadObject(obj.transform, obj.baseColor, smesh->srv.Get() != nullptr, 0.0f, 0.0f);
            ID3D11ShaderResourceView* srv = smesh->srv ? smesh->srv.Get() : p.dummyTexture.Get();
            ctx->PSSetShaderResources(0, 1, &srv);
            ID3D11Buffer* vbs[3]     = { smesh->vb.Get(), smesh->boneIdVb.Get(), smesh->boneWgtVb.Get() };
            const UINT    strides[3] = { 8 * sizeof(float), 4 * sizeof(uint32_t), 4 * sizeof(float) };
            const UINT    offsets[3] = { 0, 0, 0 };
            ctx->IASetVertexBuffers(0, 3, vbs, strides, offsets);
            ctx->IASetIndexBuffer(smesh->ib.Get(), DXGI_FORMAT_R32_UINT, 0);
            ctx->DrawIndexed(static_cast<UINT>(smesh->indexCount), 0, 0);
        }
    }

    // ── Tonemap resolve: HDR → the RGBA8 texture ImGui shows, through the
    // scene's own tonemap. Bloom at strength 0 (a preview is not a film
    // camera); the second slot still needs something bound.
    {
        ID3D11RenderTargetView* nullRTV = nullptr;
        ctx->OMSetRenderTargets(1, &nullRTV, nullptr);
        const float cb[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        p.updatePostFxCB(cb);
        ctx->OMSetRenderTargets(1, wp.ldrRTV.GetAddressOf(), nullptr);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(p.fsVS.Get(), nullptr, 0);
        ctx->PSSetShader(p.tonemapPS.Get(), nullptr, 0);
        ctx->OMSetDepthStencilState(p.noDepthDSS.Get(), 0);
        ctx->RSSetState(p.fsRastState.Get());
        ctx->PSSetSamplers(0, 1, p.linearSampler.GetAddressOf());
        ctx->VSSetConstantBuffers(0, 1, p.postFxCB.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, p.postFxCB.GetAddressOf());
        ID3D11ShaderResourceView* srvs[2] = { wp.hdrSRV.Get(), p.dummyTexture.Get() };
        ctx->PSSetShaderResources(0, 2, srvs);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* nulls[2] = {};
        ctx->PSSetShaderResources(0, 2, nulls);
    }

    // Headless witness (HE_WORLD_PREVIEW_DUMP=<file.ppm>), same convention as
    // GL/Metal: the LDR result, i.e. what the editor shows.
    if (const char* dp = std::getenv("HE_WORLD_PREVIEW_DUMP"); dp && *dp)
    {
        D3D11_TEXTURE2D_DESC sd{};
        wp.ldrTex->GetDesc(&sd);
        sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        if (SUCCEEDED(p.device->CreateTexture2D(&sd, nullptr, &staging)))
        {
            ctx->CopyResource(staging.Get(), wp.ldrTex.Get());
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            {
                HE::writeWorldPreviewDump(dp, static_cast<const uint8_t*>(m.pData), W, H, m.RowPitch);
                ctx->Unmap(staging.Get(), 0);
            }
        }
    }

    // Scene state back: the next DrawScene assumes its pipeline is bound.
    ctx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    if (prevVPCount > 0) ctx->RSSetViewports(1, &prevVP);
    ctx->OMSetDepthStencilState(p.depthState.Get(), 0);
    ctx->RSSetState(p.rasterState.Get());
    ctx->PSSetSamplers(0, 1, p.sampler.GetAddressOf());
    ctx->IASetInputLayout(p.inputLayout.Get());
    ctx->VSSetShader(p.vs.Get(), nullptr, 0);
    ctx->PSSetShader(p.ps.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
    ctx->VSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
    ctx->PSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
    return wp.ldrSRV.Get();
}

// ─── The UI pass read back (MCP widget_screenshot) ────────────────────────────
// The contract is in IRenderer.h; the steps are GL's RenderUIImage: a target of
// its own per call (RGBA8 UNORM, the viewport target the frame's UI pass draws
// into), the background uploaded into it or a clear, renderUIPass on a borrowed
// list, a staging readback. D3D rows already run top-down. The UI blend state
// blends alpha "over" (createUIPipeline), so a transparent clear comes back
// premultiplied. Target, viewport and the scene pipeline are put back the way
// RenderWorldPreview does.
bool D3D11Renderer::RenderUIImage(const std::vector<UIRenderObject>& uiObjects,
                                  uint32_t width, uint32_t height,
                                  const glm::vec4& clear, std::vector<uint8_t>& rgba)
{
    auto& p = *m_impl;
    if (!p.device || !p.context || !p.uiVS) return false;
    const int W = std::clamp(static_cast<int>(width),  1, 8192);
    const int H = std::clamp(static_cast<int>(height), 1, 8192);
    const size_t rowBytes = static_cast<size_t>(W) * 4;
    const bool hasBackground = rgba.size() == rowBytes * H;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(W); td.Height = static_cast<UINT>(H);
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem     = rgba.data();
    init.SysMemPitch = static_cast<UINT>(rowBytes);
    ComPtr<ID3D11Texture2D>        tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(p.device->CreateTexture2D(&td, hasBackground ? &init : nullptr, &tex)) ||
        FAILED(p.device->CreateRenderTargetView(tex.Get(), nullptr, &rtv)))
        return false;

    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(p.device->CreateTexture2D(&sd, nullptr, &staging))) return false;

    ID3D11DeviceContext* ctx = p.context.Get();
    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    ctx->OMGetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.GetAddressOf());
    UINT prevVPCount = 1;
    D3D11_VIEWPORT prevVP{};
    ctx->RSGetViewports(&prevVPCount, &prevVP);

    if (!hasBackground)
    {
        const float c[4] = { clear.r, clear.g, clear.b, clear.a };
        ctx->ClearRenderTargetView(rtv.Get(), c);
    }
    D3D11_VIEWPORT vp{};
    vp.Width    = static_cast<float>(W);
    vp.Height   = static_cast<float>(H);
    vp.MaxDepth = 1.0f;
    ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(p.rasterState.Get());   // what the frame's UI pass inherits after the post chain

    // The game frame's own UI pass, on a borrowed list: swapping (not copying)
    // keeps the scene's objects intact even if this throws (GL's rule).
    std::vector<UIRenderObject> saved;
    saved.swap(p.m_renderWorld.uiObjects);
    p.m_renderWorld.uiObjects = uiObjects;
    p.renderUIPass(ctx, W, H, m_contentManager);
    p.m_renderWorld.uiObjects.swap(saved);

    // The staging Map waits for the GPU.
    ctx->CopyResource(staging.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const bool ok = SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    if (ok)
    {
        rgba.resize(rowBytes * H);
        const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
        for (int y = 0; y < H; ++y)
            std::memcpy(rgba.data() + static_cast<size_t>(y) * rowBytes,
                        src + static_cast<size_t>(y) * mapped.RowPitch, rowBytes);
        ctx->Unmap(staging.Get(), 0);
    }

    // Scene state back: the next DrawScene assumes its pipeline is bound.
    ctx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    if (prevVPCount > 0) ctx->RSSetViewports(1, &prevVP);
    ctx->OMSetDepthStencilState(p.depthState.Get(), 0);
    ctx->RSSetState(p.rasterState.Get());
    ctx->PSSetSamplers(0, 1, p.sampler.GetAddressOf());
    ctx->IASetInputLayout(p.inputLayout.Get());
    ctx->VSSetShader(p.vs.Get(), nullptr, 0);
    ctx->PSSetShader(p.ps.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
    ctx->VSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, p.perObjectCB.GetAddressOf());
    ctx->PSSetConstantBuffers(1, 1, p.perFrameCB.GetAddressOf());
    if (!ok) rgba.clear();
    return ok;
}

void D3D11Renderer::SetVSync(bool enabled)
{
    HE_LOG_INFO(RHI, "%s", enabled ? "D3D11Renderer: VSync enabled" : "D3D11Renderer: VSync disabled");
    m_impl->vsync = enabled;
}

void* D3D11Renderer::GetDevice()  const { return m_impl->device.Get(); }
void* D3D11Renderer::GetContext() const { return m_impl->context.Get(); }

void* D3D11Renderer::CreateImGuiTexture(const void* rgba8Pixels, int width, int height)
{
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width            = static_cast<UINT>(width);
	desc.Height           = static_cast<UINT>(height);
	desc.MipLevels        = 1;
	desc.ArraySize        = 1;
	desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage            = D3D11_USAGE_DEFAULT;
	desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

	D3D11_SUBRESOURCE_DATA initData{};
	initData.pSysMem     = rgba8Pixels;
	initData.SysMemPitch = static_cast<UINT>(width * 4);

	ComPtr<ID3D11Texture2D> tex;
	if (FAILED(m_impl->device->CreateTexture2D(&desc, &initData, &tex)))
		return nullptr;

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format              = DXGI_FORMAT_R8G8B8A8_UNORM;
	srvDesc.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Texture2D.MipLevels = 1;

	ID3D11ShaderResourceView* srv = nullptr;
	if (FAILED(m_impl->device->CreateShaderResourceView(tex.Get(), &srvDesc, &srv)))
		return nullptr;

	return srv;
}

void D3D11Renderer::DestroyImGuiTexture(void* handle)
{
	if (!handle) return;
	static_cast<ID3D11ShaderResourceView*>(handle)->Release();
}

void D3D11Renderer::SetDebugLines(const std::vector<DebugLine>& lines)
{
    m_impl->m_debugLines = lines;
}

void D3D11Renderer::SetQualitySettings(const QualitySettings& s)
{
    IRenderer::SetQualitySettings(s);
    m_impl->applyTextureQuality(TextureMinLodForQuality(m_quality.textureQuality));
}

void D3D11Renderer::SetOcclusionCullingSettings(const OcclusionCullingSettings& s) { m_impl->m_occlusionGpu = s.enabled; }

void D3D11Renderer::SetSSAOSettings(const SSAOSettings& s)
{
    m_impl->ssaoEnabled   = s.enabled;
    m_impl->ssaoRadius    = s.radius;
    m_impl->ssaoIntensity = s.intensity;
    m_impl->ssaoMethod    = s.method;
}

void D3D11Renderer::SetBloomSettings(const BloomSettings& s)
{
    // Same field mapping as GL: threshold feeds the bright pass, intensity is
    // the tonemap's bloom add-back weight. The soft-knee stays at its default.
    m_impl->bloomEnabled   = s.enabled;
    m_impl->bloomThreshold = s.threshold;
    m_impl->bloomStrength  = s.intensity;
}

void D3D11Renderer::SetMotionBlurSettings(const MotionBlurSettings& s)
{
    m_impl->mbEnabled   = s.enabled;
    m_impl->mbIntensity = s.intensity;
    m_impl->mbMaxBlur   = s.maxBlur;
}

void D3D11Renderer::SetLowLatencyMode(int mode)
{
    m_impl->antiLag.setEnabled(mode >= 1);   // AMD Anti-Lag 2: on / off; a no-op without it
}

void D3D11Renderer::SetAntiAliasingSettings(const AntiAliasingSettings& s)
{
    m_impl->aaMethod    = IRenderer::ResolveAAMethod(s.method, GetCapabilities());
    m_impl->aaSharpness = std::clamp(s.sharpness, 0.0f, 1.0f);
    // The scene size follows at the top of the next Render (sceneSizeFor): below 1 through FSR 1, never under DLSS (DLAA).
    m_impl->renderScale = std::isfinite(s.renderScale) ? s.renderScale : 1.0f;
    if (m_impl->aaMethod != HE::AAMethod::DLSS)   // DLSS off: its output goes, and its history with it
    {
        m_impl->dlssOut.Reset();
        m_impl->dlssHistory = false;
    }
}

void D3D11Renderer::InvalidateMaterial(const HE::UUID& materialId)
{
    // Deferred to the next DrawScene (same thread), where the cache is safe to touch.
    if (m_impl && materialId != HE::UUID{})
        m_impl->pendingMatInval.push_back(materialId);
    if (m_impl) ++m_impl->shadowCacheEpoch;   // a cut-out or a sway may have changed: the kept cascades are drawn again
}

void D3D11Renderer::WarmupMaterials(const std::vector<HE::UUID>& materialIds)
{
    // Queued for the next DrawScene (same deferral as the invalidations, same thread
    // guarantee). Non-material ids — the streaming poll hands over everything it
    // registered — resolve no shader in the drain and cost a map lookup each.
    if (!m_impl) return;
    for (const HE::UUID& id : materialIds)
        if (id != HE::UUID{}) m_impl->pendingMatWarmup.push_back(id);
}

bool D3D11Renderer::SupportsTessellation() const
{
    return m_impl && m_impl->m_tessSupported;
}

bool D3D11Renderer::Supports3DClouds() const
{
    return m_impl && m_impl->skyReady && m_impl->skyFullModel && m_impl->skyGeoPS;
}

void D3D11Renderer::InvalidateMesh(const HE::UUID& meshId)
{
    if (m_impl && meshId != HE::UUID{})
        m_impl->pendingMeshInval.push_back(meshId);
    if (m_impl) ++m_impl->shadowCacheEpoch;
}

void D3D11Renderer::InvalidateTexture(const HE::UUID& textureId)
{
    // Same deferral — the graph-texture cache is keyed by "hi:lo" for UUIDs.
    if (m_impl && textureId != HE::UUID{})
        m_impl->pendingTexInval.push_back(textureId);
    if (m_impl) ++m_impl->shadowCacheEpoch;
}

IRenderer::FrameGpuStats D3D11Renderer::GetFrameGpuStats() const
{
    // GPU time comes from the newest reaped timestamp slot (1–N frames late;
    // -1 before the first reap / while timing is inactive). CPU counters are
    // this frame's.
    FrameGpuStats s = m_impl->lastGpuStats;
    s.drawCalls      = m_impl->counters.draws;
    s.triangles      = m_impl->counters.tris;
    s.visibleObjects = m_impl->counters.visible;
    s.totalObjects   = m_impl->counters.total;
    DXGI_QUERY_VIDEO_MEMORY_INFO mi{};   // the local segment: the dGPU's VRAM, or an iGPU's share of system memory
    if (m_impl->adapter3 && SUCCEEDED(m_impl->adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi)))
    {
        s.vramUsedMB   = double(mi.CurrentUsage) / (1024.0 * 1024.0);
        s.vramBudgetMB = double(mi.Budget) / (1024.0 * 1024.0);
    }
    return s;
}

void D3D11Renderer::SetMoonTexture(const void* rgba8Pixels, int width, int height)
{
    auto& p = *m_impl;
    p.moonSRV.Reset(); p.moonTex2D.Reset();
    if (!rgba8Pixels || width <= 0 || height <= 0 || !p.device) return;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width); td.Height = static_cast<UINT>(height);
    td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA srd{}; srd.pSysMem = rgba8Pixels; srd.SysMemPitch = static_cast<UINT>(width*4);
    if (FAILED(p.device->CreateTexture2D(&td, &srd, &p.moonTex2D))) return;
    p.device->CreateShaderResourceView(p.moonTex2D.Get(), nullptr, &p.moonSRV);
}
