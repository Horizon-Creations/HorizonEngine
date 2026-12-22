#include "material/MaterialShaderLibrary.h"
#include <cstdint>

#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include "ShaderCompiler.h" // he::shaderc
#include "FogVolumeShaderSource.h"
#include <HorizonRendering/LandscapeShaderSource.h>
#include <HorizonRendering/ClipSpace.h> // withReversedZDefine
#include <HorizonRendering/GpuScene.h> // GpuMaterialEntry (bindlessSource)
#include <algorithm>
#include <cstddef>
#include <MaterialGraph/MaterialGraph.h> // matSplitDisplacement
#include <MaterialGraph/AutoLandscapeMaterial.h> // the snow parameters the far image's weather snow reads

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

namespace HE
{
namespace
{
// ─── The one geometry-pass vertex assembler ──────────────────────────────────
// The shared standard drop-in vertex (moved out of MetalRenderer), plus the
// world-position-offset variant a node graph's vertex body is spliced into.
// These used to be three hand-written near-copies (two string literals + the
// body of buildCustomVertex), which meant the per-draw binding block and the
// fragment-stage interface had to be edited in three places to stay compatible.
// assembleVertex() emits all of them from one description:
//
//   VertexInput::Ssbo       Metal/Vulkan/D3D: vertex-pulls the interleaved
//                           32-byte VertexIn (pos3, normal3, uv2 = 8 floats) as a
//                           flat std430 float array indexed by gl_VertexIndex
//                           (mirrors the engine's `const device VertexIn*`
//                           binding). SSBOs are GL 4.3+, so this variant is NOT
//                           used for the macOS-GL (4.1) path.
//   VertexInput::Attributes GL-4.1-portable: real vertex attributes, so it
//                           compiles on a GLSL 410 core context. The GL backend
//                           feeds pos/normal/uv via a VAO (locations 0/1/2, the
//                           same interleaved 32-byte layout).
//
// Both read the same Uniforms UBO (std140, matching the engine's per-object
// Uniforms) and emit the same varyings, so a material fragment spliced onto
// either sees the same geometry-pass per-draw bindings and the same
// fragment-stage interface:
//   in  0 vNormal (vec3)  1 vColor (vec3)  2 vUV (vec2)  3 vWorldPos (vec3)
//       4 vWorldLo (vec3) 5 vWorldHi (flat vec3): vWorldPos = vWorldLo + vWorldHi, see assembleVertex
//   out 0 oColor  (vec4)
//
// NOTE ON WHITESPACE: the emitted text is byte-for-byte what the three
// hand-written variants produced, down to their differing `vec4 wp` alignment.
// This is shader SOURCE — a single stray character is a runtime shader-compile
// failure, which no unit test in this repo would catch — so the variants' small
// cosmetic quirks are reproduced rather than tidied up.
enum class VertexInput { Ssbo, Attributes };

// The world-position-offset splice: `declarations` goes between the U block and
// the varyings, `statements` is the graph body (it reads the varyings written
// above it and must leave a `vec3 heWpo`). Null = one of the standard variants.
struct WpoBody
{
    const char*        declarations;
    const std::string& statements;
};

// `instanced` (Thema 182, plan 2e) emits the twin a GeometryPass batch draws in
// ONE call: the per-draw u.model / u.mvp become the locals heModel / heMvp,
// read per instance at the top of main(). Where they come from follows the
// mesh-data split, exactly like the reflection pre-pass's instanced vertex:
//   * Ssbo (Metal): a std430 mat4 array at binding 2 (pinned to vertex buffer
//     5, the slot every instanced Metal draw binds), two matrices per instance
//     in the scene's k_instStride layout {mvp, model}. Same maths as the
//     per-draw form, so a batch draws what the per-instance loop drew.
//   * Attributes (GL/D3D/Vulkan): the model as four vec4 at locations 4-7, the
//     divisor-1 binding the mesh VAOs carry for the built-in instanced
//     programs; u.mvp then holds the batch's viewProj and heMvp = u.mvp * model.
// The U block stays as it is (the fragment stage declares the same block, and
// GL links both stages into one program); u.model is unused in this form.
// The non-instanced text is unchanged, byte for byte.
// `foliage` (gpu-driven step 8): an instanced form whose instance is a plant pose (FoliageStore::pose, 16 bytes), see
// MaterialShaderLibrary::standardVertexFoliage.
const char* kFoliagePoseGlsl =
    "mat4 heFolLocal(uvec4 p) {\n"
    "    float a = float(p.w & 0xFFFFu) * (6.2831853 / 65536.0);\n"
    "    float s = unpackHalf2x16(p.w).y;\n"
    "    float c = cos(a), n = sin(a);\n"
    "    return mat4(vec4(c * s, 0.0, -n * s, 0.0), vec4(0.0, s, 0.0, 0.0), vec4(n * s, 0.0, c * s, 0.0),\n"
    "                vec4(uintBitsToFloat(p.xyz), 1.0));\n"
    "}\n";

// `cluster` (gpu-driven step 12, SSBO only, no WPO): one cluster of a mesh's DAG per instance, Metal's
// vertexMainCluster in GLSL. Instance gl_InstanceIndex is a list entry {GPU scene instance, cluster}, vertex
// gl_VertexIndex corner of the cluster's triangle gl_VertexIndex / 3 (128 per draw; past the cluster's own they collapse).
// heModel comes from the GPU scene instance (HE::GpuInstance, 9 vec4: world rows first), heMvp = viewProj * heModel.
const char* kClusterGlsl =
    "layout(std430, set = 0, binding = 2) readonly buffer Inst { vec4 g[]; } inst;\n"
    "layout(std430, set = 0, binding = 3) readonly buffer HeList { uvec2 e[]; } heList;\n"
    "struct HeCluster { vec4 cull; vec4 self; vec4 parent; float selfError; float parentError;\n"
    "                   uint firstIndex; uint triangles; uint section; uint pad0; uint pad1; uint pad2; };\n"
    "layout(std430, set = 0, binding = 4) readonly buffer HeClusters { HeCluster c[]; } heCl;\n"
    "layout(std430, set = 0, binding = 5) readonly buffer HeIdx { uint i[]; } heIdx;\n"
    "layout(std140, set = 0, binding = 6) uniform HeVP { mat4 vp; } heVP;\n";

std::string assembleVertex(VertexInput input, const WpoBody* wpo, bool instanced = false, bool foliage = false,
                           bool cluster = false)
{
    if (foliage || cluster) instanced = true;
    const bool ssbo = (input == VertexInput::Ssbo);
    const char* M   = instanced ? "heModel" : "u.model";
    const char* MVP = instanced ? "heMvp" : "u.mvp";
    // The WPO variants rebind the attributes to pos/nrm/uv so the graph body and
    // the shared tail below read the same names on either data path.
    const char* pos = (ssbo || wpo) ? "pos" : "aPos";
    const char* nrm = (ssbo || wpo) ? "nrm" : "aNormal";
    const char* uv  = wpo ? "uv" : (ssbo ? "vec2(d[b + 6], d[b + 7])" : "aUV");
    // Alignment run after `vec4 wp` — cosmetic, kept per-variant (see the note above).
    const char* wpPad = wpo ? "   " : (ssbo ? "  " : " ");

    std::string src = "#version 450\n";
    src.reserve(2048);
    if (ssbo)
        src += "layout(std430, set = 0, binding = 0) readonly buffer Verts { float d[]; };\n";
    else
        src += "layout(location = 0) in vec3 aPos;\n"
               "layout(location = 1) in vec3 aNormal;\n"
               "layout(location = 2) in vec2 aUV;\n";
    if (cluster)
        src += kClusterGlsl;
    else if (foliage)
    {
        src += ssbo ? "layout(std430, set = 0, binding = 2) readonly buffer Inst { uvec4 p[]; } inst;\n"
                    : "layout(location = 4) in uvec4 aFolPose;\n";
        src += kFoliagePoseGlsl;
    }
    else if (instanced)
        src += ssbo ? "layout(std430, set = 0, binding = 2) readonly buffer Inst { mat4 m[]; } inst;\n"
                    : "layout(location = 4) in vec4 aInstCol0;\n"
                      "layout(location = 5) in vec4 aInstCol1;\n"
                      "layout(location = 6) in vec4 aInstCol2;\n"
                      "layout(location = 7) in vec4 aInstCol3;\n";
    src += "layout(std140, set = 0, binding = 1) uniform U {\n"
           "    mat4 mvp; mat4 model; vec4 color; vec4 flags; vec4 pbr;\n"
           "} u;\n";
    if (wpo) src += wpo->declarations;
    src += "layout(location = 0) out vec3 vNormal;\n"
           "layout(location = 1) out vec3 vColor;\n"
           "layout(location = 2) out vec2 vUV;\n"
           "layout(location = 3) out vec3 vWorldPos;\n"
           // The same position in two parts that stay exact far from the world origin (Thema 357): the vertex
           // without the model's translation, and that translation, flat (an interpolated constant rounds).
           // vWorldPos itself is rounded to a millimetre 8 km out, which a tiling or a noise shows as grain.
           "layout(location = 4) out vec3 vWorldLo;\n"
           "layout(location = 5) flat out vec3 vWorldHi;\n"
           "void main() {\n";
    if (cluster)
        src += "    uvec2 heE = heList.e[gl_InstanceIndex];\n"
               "    HeCluster heC = heCl.c[heE.y];\n"
               "    if (uint(gl_VertexIndex) / 3u >= heC.triangles) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return; }\n"
               "    mat4 heModel = transpose(mat4(inst.g[heE.x * 9u], inst.g[heE.x * 9u + 1u], inst.g[heE.x * 9u + 2u],\n"
               "                                  vec4(0.0, 0.0, 0.0, 1.0)));\n"
               "    mat4 heMvp   = heVP.vp * heModel;\n";
    else if (foliage)
        src += std::string("    mat4 heFolL  = heFolLocal(") + (ssbo ? "inst.p[gl_InstanceIndex]" : "aFolPose") + ");\n"
               "    mat4 heModel = u.model * heFolL;\n"
               "    mat4 heMvp   = u.mvp * heFolL;\n";
    else if (instanced)
        src += ssbo ? "    mat4 heMvp   = inst.m[gl_InstanceIndex * 2];\n"
                      "    mat4 heModel = inst.m[gl_InstanceIndex * 2 + 1];\n"
                    : "    mat4 heModel = mat4(aInstCol0, aInstCol1, aInstCol2, aInstCol3);\n"
                      "    mat4 heMvp   = u.mvp * heModel;\n";
    // Vertex fetch. The standard variants inline the UV into the vUV assignment;
    // the WPO variants want a named `uv` their body can read.
    if (ssbo)
    {
        src += cluster ? "    int b = int(heIdx.i[heC.firstIndex + uint(gl_VertexIndex)]) * 8;\n"
                       : "    int b = gl_VertexIndex * 8;\n";
        src +=
               "    vec3 pos = vec3(d[b + 0], d[b + 1], d[b + 2]);\n"
               "    vec3 nrm = vec3(d[b + 3], d[b + 4], d[b + 5]);\n";
        if (wpo) src += "    vec2 uv  = vec2(d[b + 6], d[b + 7]);\n";
    }
    else if (wpo)
        src += "    vec3 pos = aPos;\n    vec3 nrm = aNormal;\n    vec2 uv = aUV;\n";
    src += "    vec4 wp";
    src += wpPad;
    src += "= ";
    src += M;
    src += " * vec4(";
    src += pos;
    src += ", 1.0);\n";
    if (!wpo) // the WPO tail writes gl_Position last, from the offset position
    {
        src += "    gl_Position = ";
        src += MVP;
        src += " * vec4(";
        src += pos;
        src += ", 1.0);\n";
    }
    src += "    vNormal   = mat3(";
    src += M;
    src += ") * ";
    src += nrm;
    src += ";\n";
    src += "    vColor    = u.color.rgb;\n";
    src += "    vUV       = ";
    src += uv;
    src += ";\n";
    src += "    vWorldPos = wp.xyz;\n";
    src += std::string("    vWorldLo  = mat3(") + M + ") * " + pos + ";\n"
           "    vWorldHi  = " + M + "[3].xyz;\n";
    if (wpo)
    {
        // The varyings are WRITTEN first so the body may read them by their usual
        // names; the world-space offset is mapped back to object space with the
        // transpose trick (exact for rigid transforms with uniform scale —
        // model^-1 ≈ model^T / |col0|²), so u.mvp keeps working.
        src += wpo->statements; // graph statements → `vec3 heWpo`
        const std::string m = M, mvp = MVP;
        src += "    vWorldPos += heWpo;\n"
               "    vWorldLo  += heWpo;\n"
               "    vec3 heObjWpo = (transpose(mat3(" + m + ")) * heWpo)\n"
               "                  / max(dot(" + m + "[0].xyz, " + m + "[0].xyz), 1e-8);\n"
               "    gl_Position = " + mvp + " * vec4(pos + heObjWpo, 1.0);\n";
    }
    src += "}\n";
    return src;
}

// The instanced standard variants (graph materials without WPO in a batch).
const std::string& standardVertexClusterSource()
{
    static const std::string kSsbo = assembleVertex(VertexInput::Ssbo, nullptr, true, false, /*cluster=*/true);
    return kSsbo;
}

const std::string& standardVertexInstancedSource(VertexInput input)
{
    static const std::string kSsbo   = assembleVertex(VertexInput::Ssbo,       nullptr, true);
    static const std::string kAttrib = assembleVertex(VertexInput::Attributes, nullptr, true);
    return (input == VertexInput::Ssbo) ? kSsbo : kAttrib;
}

// The two standard variants: assembled once, then handed to the compiler as-is.
const std::string& standardVertexSource(VertexInput input)
{
    static const std::string kSsbo   = assembleVertex(VertexInput::Ssbo,       nullptr);
    static const std::string kAttrib = assembleVertex(VertexInput::Attributes, nullptr);
    return (input == VertexInput::Ssbo) ? kSsbo : kAttrib;
}

he::shaderc::Target toTarget(MaterialShaderLibrary::Backend b)
{
    using B = MaterialShaderLibrary::Backend;
    using T = he::shaderc::Target;
    switch (b)
    {
        case B::Metal:     return T::Msl;
        case B::HLSL:      return T::HlslSm50;
        case B::GLSL410:   return T::Glsl410;
        case B::GLSLES300: return T::GlslEs300;
        case B::SpirV:     return T::SpirvBinary;
        case B::GLSL430:   return T::Glsl430;
    }
    return T::Msl;
}

MaterialShaderLibrary::Compiled toCompiled(he::shaderc::Result&& r)
{
    MaterialShaderLibrary::Compiled c;
    c.ok     = r.ok;
    c.source = std::move(r.source);
    c.spirv  = std::move(r.spirv);
    c.log    = std::move(r.log);
    return c;
}

// Standard-lit shader-library preamble, injected into every material fragment (after its
// #version). Provides the lighting UBO (matches HE::MaterialShaderLibrary::Lighting) and
// heLit() — the M2 "Standard Lit" shading a material calls instead of hand-rolling its own.
// Unused by raw fragments (glslang drops the UBO when heLit isn't called), so it's inert
// for the escape-hatch path. UBO (not SSBO) → GL-4.1 portable. Later: the node graph emits
// calls to these std-library functions.
//
// ─── SYNC: this preamble is the 6th copy of the built-in shading maths ───────
// Everything below (heGIIrradianceAt, heOctEncode, heCsmShadow, heApplyFog, the
// heLit* attenuation/PBR terms) is a deliberate hand-port of what each backend's
// built-in PBR shader already does. There is no generator: the copies are:
//
//   OpenGL   src/Backends/OpenGL/OpenGLRenderer.cpp — `kUnlitFS` (the lit scene
//            fragment shader, misnamed) + `GI_PROBE_OCT` / sampleDDGIIrradiance
//   Metal    src/Backends/Metal/MetalRenderer.mm — the scene MSL fragment +
//            `kGIProbeOctSizeShade` / sampleDDGIIrradiance
//   D3D11    src/Backends/D3D11/D3D11Renderer.cpp — `GI_PROBE_OCT` block
//   D3D12    src/Backends/D3D12/D3D12Renderer.cpp — `GI_PROBE_OCT` block
//   Vulkan   src/HE_Rendering/shaders/scene.frag — `GI_PROBE_OCT` /
//            giOctEncode / sampleDDGIIrradiance (that file carries its own
//            drift banner: it is a REDUCED port of the GL shader, but its GI
//            block is byte-for-byte and must stay so)
//
// WHAT BREAKS ON DRIFT: nothing fails to compile and no test elsewhere notices.
// A graph material and a built-in material standing side by side in the same
// scene simply disagree about indirect light / shadow / fog — different probe
// bleed, a shifted cascade edge, a different fog falloff — on the one backend
// that was edited. Reported as "the custom material looks dead next to the
// standard one", which is how the ambient/IBL/SSAO/fog gaps were found before.
//
// GUARD: tests/test_culling.cpp, "GI kernels: the constants the hand-kept copies
// must share" string-compares the shared constants and the heOctEncode /
// sampleDDGIIrradiance blocks of this preamble against scene.frag. It cannot see
// the four copies embedded as C++ string literals above — change one, change all
// six, and run that test.
constexpr const char* kLightingPreamble = R"(
// PCF half-width of the shadow lookups below: 1 = the 3x3 filter every surface uses. The fog
// kernel defines 0 BEFORE the preamble (one tap per froxel: the volume is filtered by its
// slice jitter and temporal blend anyway, and a froxel is far more numerous than a pixel).
#ifndef HE_SHADOW_PCF_R
#define HE_SHADOW_PCF_R 1
#endif
layout(std140, set = 0, binding = 0) uniform HeLighting {
    vec4 sunDir;    // xyz = direction TO the sun (normalized); w = engine time (s)
    vec4 sunColor;  // rgb = sun radiance; w = wind direction X (unit, world)
    vec4 ambient;   // rgb = ambient / sky fill; w = wind direction Z (unit, world)
    vec4 camPos;    // xyz = camera world position; w = wind strength (EnvironmentSettings::windSpeed)
    vec4 lightPos[8];    // xyz = position, w = type (0 dir / 1 point / 2 spot)
    vec4 lightDir[8];    // xyz = travel direction, w = cos(spot half angle)
    vec4 lightColor[8];  // rgb = colour, w = intensity
    vec4 lightParams[8]; // x = range
    vec4 counts;         // x = light count
    vec4 giParams;       // xy = viewport, z = GI masks valid (heLitP samples them), w = texture mip bias (HE_TEX_BIAS)
    mat4 csmVP[3];       // CSM fallback: per-cascade light view-proj (conventions pre-baked)
    vec4 csmSplits;      // xyz = planar view-space far distances; w = cascade count (0 = off)
    vec4 camFwd;         // xyz = camera forward (planar cascade selection)
    mat4 localShadowVP[16]; // local (point/spot) shadow atlas view-projs (conventions pre-baked)
    vec4 fog;            // x = density, y = height falloff, z = heSkyEnv valid, w = heAO valid
    vec4 giGridOrigin;   // xyz = DDGI probe-grid origin, w = probe spacing
    vec4 giGridCounts;   // xyz = probes per axis, w = probes per atlas row
    vec4 giProbe;        // x = indirect intensity, y = probe atlases bound
    vec4 weather;        // x = wetness, y = snow amount
    vec4 ssr;            // x = 1 → heSSR bound (FORWARD path), y = SSR intensity, z = max roughness, w = 1 → skip ambSpec (deferred reflection pass)
    vec4 giRefl;         // x = ray-traced GI-reflection intensity, y = max roughness, z = 1 → heGIRefl bound (FORWARD path), w = resolution blur floor
    vec4 cloudShadowA;   // cloud shadows: xy = region origin (world XZ), z = 1/region size, w = slab mid-plane Y
    vec4 cloudShadowB;   // x = strength (0 = off / not bound)
    vec4 specAA;         // x = specular-AA strength (0 = off), y = 1 in geometry passes (own normal + valid derivatives)
    vec4 shadowBias;     // CSM receiver bias: x = slope-scaled factor, y = minimum (project ShadowSettings; filled with csmVP)
    vec4 viewMode;       // x = 1 → Unlit/Wireframe view: heLitP hands the base colour back, heApplyFog is a no-op (scene-pass fill sites only); y = 1 → RVT debug view (heRvtSample shows its page map)
    vec4 clusterParams;  // HE_CLUSTERED variant only: x/y/z = cluster grid dims (x = 0 → off, window lights only), w = gridZ / log(far/near)
    vec4 clusterCamFwd;  // xyz = camera forward (cluster depth axis), w = cluster near plane
    vec4 weather2;       // x = puddle size in metres (the Weather node's 5th output), y = season + 1 (0 = not filled → summer; the Season node)
    vec4 waterRipples;   // water rings: x = live count (0 = none), y = ring speed (m/s), z = decay time (s)
    vec4 waterRippleA[16]; // xy = ring centre (world XZ), z = start radius (m), w = strength 0..1
    vec4 waterRippleB[16]; // x = age (s), y = kind (0 impact, 1 trail, 2 script, 3 exit)
    vec4 fogVol;         // volumetric fog: x = 1 → the froxel volume owns the fog (heApplyFog = no-op), y = D (m), z = c (m), w = 1 → heFogVolume bound
    vec4 fogVolGrid;     // xyz = froxel grid size
    mat4 fogViewProj;    // world → clip, unjittered, y flip pre-baked: uv = clip.xy / clip.w * 0.5 + 0.5, clip.w = planar depth
    vec4 worldOrigin;    // xyz = the floating origin: vWorldPos + worldOrigin.xyz is the absolute position (World Position node)
} heLight;
// The material texture reads' mip bias (MaterialGraph texBias): giParams.w, which a backend sets while an upscaler
// renders below the display size (0 everywhere else, the block's default).
#define HE_TEX_BIAS heLight.giParams.w
// Screen-space ray-traced shadow masks (GI): sun visibility (.r) + local-light
// visibility (one channel per the first 4 point/spot lights). Bindings 10/11 —
// 8/9 belong to the WPO custom vertex's UBOs (wpoDeclarations). Bound to 1x1
// white when GI is off; heLight.giParams.z additionally gates the samples.
// Vulkan (Backend::SpirV) declares the fixed textures below as plain sampled images and
// reads them through TWO shared samplers, the way an Unreal material's "Shared: Clamp"
// sampler source works: the per-stage limit is 16 SAMPLERS (all MoltenVK allows, and the
// spec minimum) but 128-256 sampled images, so eleven textures cost two sampler slots instead
// of eleven. The #define keeps every call site (texture/texelFetch/textureSize) unchanged.
// Other backends keep the combined declarations: Metal inlines its samplers, D3D has its
// own pin tables.
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 48) uniform sampler heSampLinear; // linear, clamp-to-edge
layout(set = 0, binding = 49) uniform sampler heSampShadow; // nearest, clamp-to-border (white = lit)
#endif
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 10) uniform texture2D heGIShadow_t;
#define heGIShadow sampler2D(heGIShadow_t, heSampLinear)
#else
layout(set = 0, binding = 10) uniform sampler2D heGIShadow;
#endif
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 11) uniform texture2D heGILocal_t;
#define heGILocal sampler2D(heGILocal_t, heSampLinear)
#else
layout(set = 0, binding = 11) uniform sampler2D heGILocal;
#endif
// CSM depth array (binding 12): the SAME cascade shadow map the built-in PBR
// shaders sample, so graph materials are shadowed identically when GI is off.
// Backends without a cascade array bind a dummy and keep csmSplits.w = 0.
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 12) uniform texture2DArray heCsm_t;
#define heCsm sampler2DArray(heCsm_t, heSampShadow)
#else
layout(set = 0, binding = 12) uniform sampler2DArray heCsm;
#endif
// Local (point/spot) shadow atlas (binding 13): the SAME 16-layer depth array
// the built-in PBR shaders sample. A light's base layer is lightParams[i].y-1
// (0 = no shadow), so unfilled Lighting blocks never sample this.
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 13) uniform texture2DArray heLocalShadow_t;
#define heLocalShadow sampler2DArray(heLocalShadow_t, heSampShadow)
#else
layout(set = 0, binding = 13) uniform sampler2DArray heLocalShadow;
#endif
// Procedural sky environment cubemap (binding 15 — 14 is the landscape
// weightmap): the SAME prefiltered sky the built-in PBR shaders use for
// image-based ambient. Graph materials had only a flat ambient constant, so
// they never picked up sky colour or reflections and read visibly "deader"
// than a built-in material beside them. heLight.fog.z gates the samples.
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 15) uniform textureCube heSkyEnv_t;
#define heSkyEnv samplerCube(heSkyEnv_t, heSampLinear)
#else
layout(set = 0, binding = 15) uniform samplerCube heSkyEnv;
#endif
// Screen-space ambient occlusion result (binding 16), the same SSAO/HBAO/GTAO
// buffer the built-in shaders read. Gated by heLight.fog.w. Read with
// texelFetch, NOT texture(): the buffer is viewport-sized on every backend and
// the built-in D3D shaders already point-sample it, so the texel under the
// fragment is the same value either way — but a fetch needs no sampler, and
// that is what frees the SM 5.0 sampler register heLandscapeWeights sits on
// (see the HLSL pin table in MaterialShaderLibrary::fragment).
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 16) uniform texture2D heAO_t;
#define heAO sampler2D(heAO_t, heSampLinear)
#else
layout(set = 0, binding = 16) uniform sampler2D heAO;
#endif
// ── DDGI probe irradiance ─────────────────────────────────────────────────────
// Octahedral probe atlases (bindings 17/18): the SAME two textures the built-in
// PBR shaders sample. Graph materials previously had no probe lookup at all — the
// ray-traced GI SHADOW reached them, but the indirect BOUNCE (colour bleeding off
// nearby lit surfaces) did not, so a custom material sat in flat ambient while a
// built-in one beside it picked up the room.
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 17) uniform texture2D heGIIrradiance_t;
#define heGIIrradiance sampler2D(heGIIrradiance_t, heSampLinear)
#else
layout(set = 0, binding = 17) uniform sampler2D heGIIrradiance;
#endif
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 18) uniform texture2D heGIVisibility_t;
#define heGIVisibility sampler2D(heGIVisibility_t, heSampLinear)
#else
layout(set = 0, binding = 18) uniform sampler2D heGIVisibility;
#endif
// FORWARD-path reflection results (bindings 31/32, Metal material slots 9/10 —
// the last two free sampler slots after the P0 slot consolidation). The
// deferred path composites reflections in its own fullscreen pass instead and
// never sets the gates (ssr.x / giRefl.z); every backend without the feature
// binds a dummy and the branches fold dead. Sampled per gl_FragCoord like heAO.
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 31) uniform texture2D heSSRFwd_t;
#define heSSRFwd sampler2D(heSSRFwd_t, heSampLinear)
#else
layout(set = 0, binding = 31) uniform sampler2D heSSRFwd;    // rgb radiance, a confidence
#endif
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 32) uniform texture2D heGIReflFwd_t;
#define heGIReflFwd sampler2D(heGIReflFwd_t, heSampLinear)
#else
layout(set = 0, binding = 32) uniform sampler2D heGIReflFwd; // rgb radiance, a confidence
#endif
// Cloud-shadow transmittance map (binding 33): the sky's procedural cloud layer
// evaluated once per frame over a world-space XZ region around the camera (its
// own tiny pass in each backend, using the SAME cloud density the sky shader
// raymarches). Metal texture 16 with an INLINE constexpr sampler — the material
// fragment stage sits at Metal's 16-sampler cap, so this texture deliberately
// consumes no sampler slot (ShaderCompiler MslOptions::constexprLinearSamplers).
// GL assigns unit 19 by name. Gated by heLight.cloudShadowB.x (0 = off).
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 33) uniform texture2D heCloudShadow_t;
#define heCloudShadow sampler2D(heCloudShadow_t, heSampLinear)
#else
layout(set = 0, binding = 33) uniform sampler2D heCloudShadow;
#endif
// Signed-octahedral mapping (Meyer et al. 2010), direction -> texel UV. Mirror of
// the backends' octEncode; kept a copy here for the same reason they keep theirs:
// each shader string is its own compilation unit.
vec2 heOctEncode(vec3 n) {
    vec2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
    vec2 signP = vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return (n.z <= 0.0) ? ((1.0 - abs(p.yx)) * signP) : p;
}
// Trilinear blend of the 8 probes around P, weighted by a soft backface term and
// a Chebyshev visibility test (suppresses leaking through thin occluders).
// Line-for-line the backends' sampleDDGIIrradiance — any drift here shows up as
// graph materials disagreeing with built-ins about indirect light.
vec3 heGIIrradianceAt(vec3 P, vec3 N) {
    int gx = int(heLight.giGridCounts.x);
    int gy = int(heLight.giGridCounts.y);
    int gz = int(heLight.giGridCounts.z);
    if (gx <= 0 || gy <= 0 || gz <= 0) return vec3(0.0);
    const float kOct = 8.0;                 // must match kGIProbeOctSize
    int probesPerRow = max(1, int(heLight.giGridCounts.w));
    int probeRows    = int(ceil(float(gx * gy * gz) / float(probesPerRow)));
    vec2 atlasSizeTexels = vec2(float(probesPerRow), float(probeRows)) * kOct;
    float spacing = max(heLight.giGridOrigin.w, 1e-4);

    vec3 gridSpace = (P - heLight.giGridOrigin.xyz) / spacing;
    vec3 base = floor(gridSpace);
    vec3 frac = gridSpace - base;

    vec3  sumColor  = vec3(0.0);
    float sumWeight = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        vec3 offs = vec3(float(i & 1), float((i >> 1) & 1), float((i >> 2) & 1));
        vec3 cell = base + offs;
        if (any(lessThan(cell, vec3(0.0))) ||
            cell.x >= float(gx) || cell.y >= float(gy) || cell.z >= float(gz)) continue;
        int probeIndex = int(cell.x) + int(cell.y) * gx + int(cell.z) * gx * gy;

        vec3 trilinear = mix(1.0 - frac, frac, offs);
        float weight = trilinear.x * trilinear.y * trilinear.z;
        if (weight <= 1e-5) continue;

        vec3  probePos   = heLight.giGridOrigin.xyz + cell * spacing;
        vec3  toProbe    = probePos - P;
        float dist       = max(length(toProbe), 1e-4);
        vec3  dirToProbe = toProbe / dist;

        // Soft backface term (never fully zero) — avoids the hard-cutoff seam at
        // the normal's tangent plane.
        weight *= max(0.05, dot(N, dirToProbe) * 0.5 + 0.5);

        int  tileX = probeIndex % probesPerRow;
        int  tileY = probeIndex / probesPerRow;
        vec2 tileOrigin = vec2(float(tileX), float(tileY)) * kOct;

        vec2 visUV = (tileOrigin + (heOctEncode(-dirToProbe) * 0.5 + 0.5) * kOct) / atlasSizeTexels;
        vec2 visSample = texture(heGIVisibility, visUV).rg;
        float mean = visSample.x, mean2 = visSample.y;
        float variance = abs(mean2 - mean * mean);
        float chebyshev = 1.0;
        if (dist > mean)
        {
            float d = dist - mean;
            chebyshev = variance / (variance + d * d);
            chebyshev = chebyshev * chebyshev * chebyshev; // sharpen, per the DDGI paper
        }
        weight *= max(chebyshev, 0.05);

        vec2 irrUV = (tileOrigin + (heOctEncode(N) * 0.5 + 0.5) * kOct) / atlasSizeTexels;
        sumColor  += texture(heGIIrradiance, irrUV).rgb * weight;
        sumWeight += weight;
    }
    return sumColor / max(sumWeight, 1e-4);
}
// Aerial perspective — mirror of the built-in applyFog(): an analytic
// exponential height-fog integral along the view ray, blended toward the sky in
// that direction. The built-ins evaluate the procedural sky function for the fog
// colour; the env cubemap is generated FROM that same sky, so sampling it along
// the ray reproduces the colour without pulling the sky library into every
// material. Without this, distant custom-material geometry stayed fully
// saturated while everything around it melted into the horizon.
vec3 heApplyFogAnalytic(vec3 color, vec3 worldPos) {
    if (heLight.viewMode.x > 0.5) return color; // Unlit view: fog is lighting's business
    if (heLight.fog.x <= 0.0 || heLight.fog.z <= 0.5) return color;
    vec3  ray  = worldPos - heLight.camPos.xyz;
    float dist = length(ray);
    float k    = heLight.fog.y * ray.y;
    float t    = (abs(k) > 1e-4) ? (1.0 - exp(-k)) / k : 1.0; // mean height attenuation
    float optical = heLight.fog.x * dist * exp(-heLight.fog.y * heLight.camPos.y) * t;
    float f = 1.0 - exp(-optical);
    vec3 fogCol = texture(heSkyEnv, ray / max(dist, 1e-4)).rgb;
    return mix(color, fogCol, clamp(f, 0.0, 1.0));
}
// Opaque and masked surfaces: with the froxel volume on (fogVol.x) the full-screen Apply
// pass fogs the finished opaque scene and the sky, so this is a no-op there — the same
// pattern as viewMode.x. fogVol is 0 on every fill site that has no volume (all of them
// but Metal's scene passes today), so the analytic fog above runs unchanged.
vec3 heApplyFog(vec3 color, vec3 worldPos) {
    if (heLight.fogVol.x > 0.5) return color;
    return heApplyFogAnalytic(color, worldPos);
}
#ifdef HE_FOG_VOLUME
// Integrated froxel volume (binding 34): rgb = in-scattered radiance L(0 → slice), a = transmittance T.
// Read with texelFetch only, so a backend whose sampler registers are all taken (D3D, SM 5.0)
// needs no live sampler for it; the trilinear blend is done here.
// Vulkan (HE_VK_SHARED_SAMPLERS) declares it as a plain sampled image read through the shared
// linear sampler (like the fixed textures above): the row costs an image slot but no sampler slot.
#ifdef HE_VK_SHARED_SAMPLERS
layout(set = 0, binding = 34) uniform texture3D heFogVolume_t;
#define heFogVolume sampler3D(heFogVolume_t, heSampLinear)
#else
layout(set = 0, binding = 34) uniform sampler3D heFogVolume;
#endif
vec4 heFogFetch(vec3 uvw) {
    ivec3 sz = textureSize(heFogVolume, 0);
    vec3  p  = uvw * vec3(sz) - 0.5;
    ivec3 i0 = ivec3(floor(p));
    vec3  f  = p - vec3(i0);
    ivec3 lo = clamp(i0, ivec3(0), sz - 1);
    ivec3 hi = clamp(i0 + 1, ivec3(0), sz - 1);
    vec4 c000 = texelFetch(heFogVolume, ivec3(lo.x, lo.y, lo.z), 0);
    vec4 c100 = texelFetch(heFogVolume, ivec3(hi.x, lo.y, lo.z), 0);
    vec4 c010 = texelFetch(heFogVolume, ivec3(lo.x, hi.y, lo.z), 0);
    vec4 c110 = texelFetch(heFogVolume, ivec3(hi.x, hi.y, lo.z), 0);
    vec4 c001 = texelFetch(heFogVolume, ivec3(lo.x, lo.y, hi.z), 0);
    vec4 c101 = texelFetch(heFogVolume, ivec3(hi.x, lo.y, hi.z), 0);
    vec4 c011 = texelFetch(heFogVolume, ivec3(lo.x, hi.y, hi.z), 0);
    vec4 c111 = texelFetch(heFogVolume, ivec3(hi.x, hi.y, hi.z), 0);
    return mix(mix(mix(c000, c100, f.x), mix(c010, c110, f.x), f.y),
               mix(mix(c001, c101, f.x), mix(c011, c111, f.x), f.y), f.z);
}
#endif
// Translucent surfaces (water, glass, alpha-blended graph materials): they sit BEHIND
// the Apply pass in the frame, so they read the volume themselves — the same
// arithmetic as that pass: C * T + L over the ray from the camera to this fragment,
// plus the analytic far field when the fragment lies beyond the volume's range D.
// Everything falls back to the analytic fog when the volume is off or not bound, and
// on every backend that does not define HE_FOG_VOLUME.
vec3 heApplyFogT(vec3 color, vec3 worldPos) {
#ifdef HE_FOG_VOLUME
    if (heLight.fogVol.x > 0.5 && heLight.fogVol.w > 0.5) {
        if (heLight.viewMode.x > 0.5) return color;
        vec3  ray  = worldPos - heLight.camPos.xyz;
        float dist = max(length(ray), 1e-4);
        vec3  dir  = ray / dist;
        vec4  clip = heLight.fogViewProj * vec4(worldPos, 1.0);
        float z    = max(clip.w, 0.0);
        vec2  uv   = clip.xy / max(clip.w, 1e-4) * 0.5 + 0.5;
        float D    = heLight.fogVol.y;
        float c    = heLight.fogVol.z;
        float N    = heLight.fogVolGrid.z;
        float t    = log(1.0 + min(z, D) / c) / log(1.0 + D / c);
        vec4  vol  = heFogFetch(vec3(uv, max(t - 0.5 / N, 0.5 / N)));
        vol = mix(vec4(0.0, 0.0, 0.0, 1.0), vol, min(t * N, 1.0)); // first slice: fade in from "no fog yet"
        float Tf = 1.0;
        vec3  Lf = vec3(0.0);
        if (z > D && heLight.fog.x > 0.0 && heLight.fog.z > 0.5) {
            float dv  = D * dist / z;
            float b0  = heLight.fog.x * exp(clamp(-heLight.fog.y * heLight.camPos.y, -30.0, 30.0));
            float m   = heLight.fog.y * dir.y;
            float opt = (abs(m) > 1e-4) ? b0 * (exp(-m * dv) - exp(-m * dist)) / m : b0 * (dist - dv);
            Tf = exp(-max(opt, 0.0));
            Lf = texture(heSkyEnv, dir).rgb * (1.0 - Tf);
        }
        return color * (vol.a * Tf) + vol.rgb + vol.a * Lf;
    }
#endif
    return heApplyFogAnalytic(color, worldPos);
}
// Screen-space GI sun-visibility for the current fragment (1 = fully lit).
// gl_FragCoord-based, so even the legacy worldPos-less heLit() can use it.
float heGISun() {
    if (heLight.giParams.z <= 0.5) return 1.0;
    return texture(heGIShadow, gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0))).r;
}
// CSM visibility — mirror of the built-in shaders' shadowFactor(): planar
// view-distance cascade pick, normal-offset + slope-scaled bias, 3x3 PCF with
// manual depth compare. The fill site pre-bakes clip conventions into csmVP.
float heCsmShadow(vec3 worldPos, vec3 n, vec3 L) {
    int count = int(heLight.csmSplits.w);
    if (count < 1) return 1.0;
    float viewDist = dot(worldPos - heLight.camPos.xyz, heLight.camFwd.xyz);
    int c = count - 1;
    if      (count > 0 && viewDist < heLight.csmSplits.x) c = 0;
    else if (count > 1 && viewDist < heLight.csmSplits.y) c = 1;
    else if (count > 2 && viewDist < heLight.csmSplits.z) c = 2;
    c = clamp(c, 0, 2);
    vec4 lp = heLight.csmVP[c] * vec4(worldPos + n * (0.06 * float(c + 1)), 1.0);
    vec3 p  = lp.xyz / lp.w;
    vec2 uv = p.xy * 0.5 + 0.5;
    vec2 texel = 1.0 / vec2(textureSize(heCsm, 0).xy);
    if (p.z > 1.0 || any(lessThan(uv, texel)) || any(greaterThan(uv, vec2(1.0) - texel)))
        return 1.0;
    float ndl  = clamp(dot(n, L), 0.0, 1.0);
    // Bias pair from the project's shadow settings; the fill sites that hand
    // over csmVP hand over this too (0.0008 / 0.0002 by default).
    float bias = clamp(heLight.shadowBias.x * tan(acos(ndl)), heLight.shadowBias.y, 0.02) * float(c + 1);
    float vis = 0.0;
    for (int y = -HE_SHADOW_PCF_R; y <= HE_SHADOW_PCF_R; ++y)
        for (int x = -HE_SHADOW_PCF_R; x <= HE_SHADOW_PCF_R; ++x) {
            float cd = texture(heCsm, vec3(uv + vec2(x, y) * texel, float(c))).r;
            vis += (p.z - bias > cd) ? 0.0 : 1.0;
        }
    return vis / float((2 * HE_SHADOW_PCF_R + 1) * (2 * HE_SHADOW_PCF_R + 1));
}
// Local (point/spot) shadow lookup in the atlas — mirror of the built-in
// shaders' localShadowFactor(). Spot lights project into their single layer;
// point lights pick the cube face from the fragment→light major axis first.
// Clip conventions are pre-baked into localShadowVP by the fill site (like
// csmVP), so this shared GLSL uses uv = p.xy*0.5+0.5 and z in [0,1].
float heLocalShadowFactor(int i, vec3 worldPos, vec3 n) {
    int base = int(heLight.lightParams[i].y) - 1; // stored as layer+1; 0 = none
    if (base < 0) return 1.0;
    int layer = base;
    if (int(heLight.lightPos[i].w) == 1) { // point: major-axis cube-face pick
        vec3 d = worldPos - heLight.lightPos[i].xyz;
        vec3 a = abs(d);
        int face;
        if      (a.x >= a.y && a.x >= a.z) face = (d.x > 0.0) ? 0 : 1;
        else if (a.y >= a.z)               face = (d.y > 0.0) ? 2 : 3;
        else                               face = (d.z > 0.0) ? 4 : 5;
        layer = base + face;
    }
    vec3  toL = normalize(heLight.lightPos[i].xyz - worldPos);
    float ndl = clamp(dot(n, toL), 0.0, 1.0);
    vec4 lp = heLight.localShadowVP[layer] * vec4(worldPos + n * 0.02, 1.0);
    if (lp.w <= 0.0) return 1.0;             // behind the light's near plane
    vec3 p  = lp.xyz / lp.w;
    vec2 uv = p.xy * 0.5 + 0.5;
    vec2 texel = 1.0 / vec2(textureSize(heLocalShadow, 0).xy);
    if (p.z > 1.0 || p.z < 0.0
        || any(lessThan(uv, texel)) || any(greaterThan(uv, vec2(1.0) - texel)))
        return 1.0;
    float bias = clamp(0.0015 * tan(acos(ndl)), 0.0006, 0.01);
    float vis = 0.0;
    for (int y = -HE_SHADOW_PCF_R; y <= HE_SHADOW_PCF_R; ++y)
        for (int x = -HE_SHADOW_PCF_R; x <= HE_SHADOW_PCF_R; ++x) {
            float cd = texture(heLocalShadow, vec3(uv + vec2(x, y) * texel, float(layer))).r;
            vis += (p.z - bias > cd) ? 0.0 : 1.0;
        }
    return vis / float((2 * HE_SHADOW_PCF_R + 1) * (2 * HE_SHADOW_PCF_R + 1));
}
// Cloud-shadow visibility for the directional light (1 = fully lit). Projects
// the fragment along the light direction L (TOWARD the light) onto the cloud
// slab's mid-plane and samples the per-frame transmittance map. Fades out at
// the map border so the region edge never shows as a hard shadow line.
// SYNC: the same three lines live in the built-in shaders (Metal fragmentMain's
// cloudShadowFactor, GL kUnlitFS's cloudShadowFactor) — change one, change all.
float heCloudShadowFactor(vec3 worldPos, vec3 L) {
    float s = heLight.cloudShadowB.x;
    if (s <= 0.0 || L.y <= 0.05) return 1.0;
    float t = (heLight.cloudShadowA.w - worldPos.y) / L.y;
    if (t <= 0.0) return 1.0;
    vec2 uv = (worldPos.xz + L.xz * t - heLight.cloudShadowA.xy) * heLight.cloudShadowA.z;
    vec2 e = min(uv, vec2(1.0) - uv);
    float edge = smoothstep(0.0, 0.08, min(e.x, e.y));
    if (edge <= 0.0) return 1.0;
    float T = texture(heCloudShadow, uv).r;
    return mix(1.0, T, s * edge);
}
// Legacy sun-only shading — kept so precompiled material blobs and hand-written
// escape-hatch fragments that call heLit() keep working unchanged. Has no
// worldPos, so it can't project into the CSM — but the GI sun mask is pure
// screen-space, so ray-traced occlusion applies here too.
vec3 heLit(vec3 baseColor, vec3 N, float metallic, float roughness) {
    if (heLight.viewMode.x > 0.5) return baseColor; // Unlit view (see heLitP)
    vec3  L    = normalize(heLight.sunDir.xyz);
    vec3  n    = normalize(N);
    float ndl  = max(dot(n, L), 0.0);
    float sh   = heGISun();
    // Same metallic/roughness split as heLitP + the built-in PBR shaders.
    float rough = clamp(roughness, 0.0, 1.0);
    float metal = clamp(metallic, 0.0, 1.0);
    vec3  diffuseColor = baseColor * (1.0 - metal);
    vec3  specColor    = mix(vec3(0.04), baseColor, metal);
    vec3  diff = diffuseColor * heLight.sunColor.rgb * ndl;
    vec3  amb  = diffuseColor * heLight.ambient.rgb;
    // cheap roughness-driven spec toward the sun (view ≈ +Z in this simple model)
    vec3  H    = normalize(L + vec3(0.0, 0.0, 1.0));
    float spec = pow(max(dot(n, H), 0.0), mix(128.0, 8.0, rough)) * mix(0.5, 0.03, rough);
    return amb + (diff + heLight.sunColor.rgb * specColor * spec) * sh;
}
// Full-scene-lights shading (M2 Standard Lit v2): ambient + all 8 window lights
// with the SAME attenuation/cone model as the built-in PBR shaders. Needs the
// fragment's world position (attenuation + view vector) — the graph codegen
// passes its vWorldPos varying.
// ─── Specular anti-aliasing (docs/anti-aliasing-plan.md A6) ──────────────────
// Widen the roughness by how much the normal turns INSIDE this pixel. A curved
// or normal-mapped surface packs more than one normal into one pixel; shading it
// with a single sample makes the highlight jump between frames — aliasing that
// lives in the shading, where no edge filter can reach it. Feeding the in-pixel
// normal variance into the roughness (Kaplanyan/Filament's normal filtering)
// makes that pixel's lobe as wide as the surface it actually covers.
//
// SYNC: byte-identical copies live in the GL scene + G-buffer shaders and their
// Metal twins (heSpecAARoughness / specAARoughness).
//
// Guarded twice: strength 0 means the feature is off, and specAA.y is 1 only in
// the passes where `N` is this fragment's own interpolated normal. In the
// deferred resolve the normal comes out of a G-buffer texel, and its derivative
// jumps at every object silhouette — applying it there would draw halos.
float heSpecAARoughness(vec3 N, float perceptualRough) {
    if (heLight.specAA.x <= 0.0 || heLight.specAA.y < 0.5) return perceptualRough;
    vec3  du = dFdx(N);
    vec3  dv = dFdy(N);
    float variance = 0.15 * heLight.specAA.x * (dot(du, du) + dot(dv, dv));
    // NOT named `kernel`: that is a reserved function qualifier in MSL, and this
    // preamble is cross-compiled to MSL for the Metal backend.
    float kernelRough = min(2.0 * variance, 0.25);          // cap: never fully diffuse
    float alpha       = perceptualRough * perceptualRough;  // GGX alpha
    float widened     = clamp(alpha * alpha + kernelRough, 0.0, 1.0);
    return max(perceptualRough, sqrt(sqrt(widened)));
}
#ifdef HE_CLUSTERED
// ── Clustered forward lighting (fragmentClustered, Thema 117) ─────────────────
// Every point/spot light of the scene (HE::BuildClusterLights) in per-cluster
// lists; while heLight.clusterParams.x > 0 heLitP shades the fragment's own
// list INSTEAD of the window's point/spot slots (the window keeps its
// directional lights). Same bindings and layout as the clustered deferred
// resolve — 4 vec4 per light: posType, dirSpot, colorIntensity (w =
// intensity), params (x = range, y = atlas layer + 1, z = GI local-mask
// channel + 1).
layout(std430, set = 0, binding = 24) readonly buffer HeClusterLights { vec4 clLights[]; };
layout(std430, set = 0, binding = 25) readonly buffer HeClusterGrid   { uvec2 clGrid[]; };
layout(std430, set = 0, binding = 26) readonly buffer HeClusterIdx    { uint clIdx[]; };
// Local atlas shadow with EXPLICIT light data — heLocalShadowFactor's math.
// SYNC: the deferred resolve's heClusterShadow is the same function (drift
// guard in test_material_graph.cpp). Samples with textureLod, not texture():
// the cluster loop's trip count varies per pixel, and FXC rejects gradient
// samples inside such a loop (X3570, then a failed unroll). The atlas and the
// GI mask have one mip, so level 0 is exactly what texture() read.
float heFwdClusterShadow(vec4 posType, vec4 params, vec3 worldPos, vec3 n) {
    int base = int(params.y) - 1; // stored as layer+1; 0 = none
    if (base < 0) return 1.0;
    int layer = base;
    if (int(posType.w) == 1) { // point: major-axis cube-face pick
        vec3 d = worldPos - posType.xyz;
        vec3 a = abs(d);
        int face;
        if      (a.x >= a.y && a.x >= a.z) face = (d.x > 0.0) ? 0 : 1;
        else if (a.y >= a.z)               face = (d.y > 0.0) ? 2 : 3;
        else                               face = (d.z > 0.0) ? 4 : 5;
        layer = base + face;
    }
    vec3  toL = normalize(posType.xyz - worldPos);
    float ndl = clamp(dot(n, toL), 0.0, 1.0);
    vec4 lp = heLight.localShadowVP[layer] * vec4(worldPos + n * 0.02, 1.0);
    if (lp.w <= 0.0) return 1.0;
    vec3 p  = lp.xyz / lp.w;
    vec2 suv = p.xy * 0.5 + 0.5;
    vec2 texel = 1.0 / vec2(textureSize(heLocalShadow, 0).xy);
    if (p.z > 1.0 || p.z < 0.0
        || any(lessThan(suv, texel)) || any(greaterThan(suv, vec2(1.0) - texel)))
        return 1.0;
    float bias = clamp(0.0015 * tan(acos(ndl)), 0.0006, 0.01);
    float vis = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            float cd = textureLod(heLocalShadow, vec3(suv + vec2(x, y) * texel, float(layer)), 0.0).r;
            vis += (p.z - bias > cd) ? 0.0 : 1.0;
        }
    return vis / 9.0;
}
// The fragment's cluster list with heLitP's per-light model. Takes heLitP's
// post-weather material terms, so snow/wet apply exactly once. The cell pick
// uses a TOP-LEFT uv (gl_FragCoord on Vulkan/Metal/D3D); a GL fill site builds
// its grid with BuildClusterLights(..., bottomLeftOrigin = true) instead.
// Needs heLight.giParams.xy (viewport) whenever clusterParams.x > 0.
vec3 heFwdClusterLights(vec3 P, vec3 n, vec3 V, vec3 diffuseColor, vec3 specColor,
                        float shininess, float specScale) {
    vec2 uv = gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0));
    float nearZ = max(heLight.clusterCamFwd.w, 1e-4);
    float viewZ = max(dot(P - heLight.camPos.xyz, heLight.clusterCamFwd.xyz), nearZ);
    int gx = int(heLight.clusterParams.x);
    int gy = int(heLight.clusterParams.y);
    int gz = int(heLight.clusterParams.z);
    if (gx <= 0 || gy <= 0 || gz <= 0) return vec3(0.0);
    int cz = clamp(int(log(viewZ / nearZ) * heLight.clusterParams.w), 0, gz - 1);
    int cx = clamp(int(uv.x * float(gx)), 0, gx - 1);
    int cy = clamp(int(uv.y * float(gy)), 0, gy - 1);
    uvec2 cell = clGrid[(cz * gy + cy) * gx + cx];
    vec3 result = vec3(0.0);
    for (uint k = 0u; k < cell.y; ++k) {
        uint li = clIdx[cell.x + k] * 4u;
        vec4 posType = clLights[li + 0u];
        vec4 dirSpot = clLights[li + 1u];
        vec4 colInt  = clLights[li + 2u];
        vec4 params  = clLights[li + 3u];
        vec3  d    = posType.xyz - P;
        float dist = max(length(d), 1e-4);
        vec3  L = d / dist;
        float range = max(params.x, 1e-4);
        float atten = clamp(1.0 - dist / range, 0.0, 1.0);
        atten *= atten;
        if (posType.w > 1.5) { // spot cone
            float c       = dot(-L, normalize(dirSpot.xyz));
            float cosCone = dirSpot.w;
            atten *= smoothstep(cosCone, mix(cosCone, 1.0, 0.2), c);
        }
        if (atten <= 0.0) continue;
        float sh = heFwdClusterShadow(posType, params, P, n);
        // Ray-traced GI local mask: params.z carries this light's channel + 1
        // (assigned by the CPU scatter with heLitP's exact first-4-of-window
        // scan), min()-combined with the atlas shadow like heLitP's loop.
        if (heLight.giParams.z > 0.5) {
            int ch = int(params.z) - 1;
            if (ch >= 0) {
                vec4 lm = textureLod(heGILocal, uv, 0.0);
                sh = min(sh, lm[ch]);
            }
        }
        float ndl  = max(dot(n, L), 0.0);
        vec3  H    = normalize(L + V);
        float spec = pow(max(dot(n, H), 0.0), shininess) * specScale;
        result += (diffuseColor * ndl + specColor * spec) * colInt.rgb * colInt.a * atten * sh;
    }
    return result;
}
#endif

// Set by a TRANSLUCENT graph material's main() before it shades: the GI-reflection trace
// is built from the opaque surface BEHIND such a fragment (prepass G-buffer), so its
// result is that surface's reflection, not this one's - and for water it carries the
// trace's per-pixel jitter as grain. The sky/SSR terms still apply.
bool heSkipGIReflTrace = false;

vec3 heLitP(vec3 baseColor, vec3 N, float metallic, float roughness, vec3 worldPos,
            float specular, float ambientOcclusion) {
    // Unlit view mode (heLight.viewMode.x, IRenderer::SetViewMode): the base
    // colour untouched — no lights, ambient, weather, AO. Twin of the built-in
    // shaders' scene.unlit / uUnlit early return; covers graph materials AND
    // the deferred resolve (which shades through this very function).
    if (heLight.viewMode.x > 0.5) return baseColor;
    vec3 n = normalize(N);
    vec3 V = normalize(heLight.camPos.xyz - worldPos);
    // Metallic/roughness split — IDENTICAL to the built-in PBR shaders (see the
    // OpenGL/Metal scene fragment): a metal has no diffuse lobe and tints its
    // specular with the base colour, a dielectric keeps a neutral 0.04 F0.
    // Graph materials used to ignore `metallic` completely (diffuse was always
    // the full baseColor, specular always white) and ran the roughness curve
    // BACKWARDS — mix(4,64,1-roughness) sharpens the highlight as roughness
    // rises — so a graph material never matched a built-in one beside it.
    // Weather ground response, identical to the built-in shaders: snow settles on
    // up-facing surfaces, wetness darkens and glosses the rest. Without it a
    // graph-material surface stayed bone dry in the middle of a rainstorm while
    // every built-in surface around it went wet.
    float snowMask = smoothstep(0.25, 0.75, clamp(n.y, 0.0, 1.0))
                   * clamp(heLight.weather.y, 0.0, 1.0);
    float wet      = clamp(heLight.weather.x, 0.0, 1.0) * (1.0 - snowMask);
    baseColor = mix(baseColor, vec3(0.90, 0.93, 0.97), snowMask);
    baseColor *= (1.0 - 0.30 * wet);

    float rough = clamp(roughness, 0.0, 1.0);
    rough = mix(rough, 0.08, wet);
    rough = mix(rough, 0.85, snowMask);
    // After the weather mixes: wetness drives roughness DOWN to 0.08, which is
    // exactly where a crawling highlight is worst, so the widening has to see
    // the value that will actually be shaded. No-op unless heLight.specAA says
    // both "on" and "this pass owns its normal" (the deferred resolve does not).
    rough = heSpecAARoughness(n, rough);
    float metal = clamp(metallic, 0.0, 1.0);
    // Specular drives the DIELECTRIC F0 (Unreal's convention: F0 = 0.08 * spec,
    // so the 0.5 default reproduces the built-in shaders' fixed 0.04). Metals
    // ignore it — their F0 is the base colour.
    float f0    = 0.08 * clamp(specular, 0.0, 1.0);
    vec3  diffuseColor = baseColor * (1.0 - metal);
    vec3  specColor    = mix(vec3(f0), baseColor, metal);
    specColor          = mix(specColor, vec3(0.08), wet);   // water-like F0
    float shininess    = mix(128.0, 8.0, rough);
    float specScale    = mix(0.5, 0.03, rough) + 0.25 * wet; // wet sheen
    // Image-based ambient from the procedural sky — the SAME construction as the
    // built-in PBR shaders: diffuse from the normal (clamped above the horizon so
    // a flat surface doesn't pick up the warm sunset band at noon), specular from
    // the reflection bent toward N by roughness as a crude prefilter.
    vec3 ambDiff = diffuseColor * heLight.ambient.rgb;   // fallback (no cubemap)
    vec3 ambSpec = vec3(0.0);
    // The sky sample and the reflection stages each hang off their OWN gate:
    // fog.z = heSkyEnv bound, giRefl.z = heGIReflFwd bound, ssr.x = heSSRFwd
    // bound. The two trace stages used to sit INSIDE the fog.z block, so a
    // backend that ran the SSR trace but had no sky cube (Vulkan, which raised
    // ssr.x and never fog.z) silently threw every graph-material reflection
    // away. Without the cube the cascade starts from black, not from the flat
    // ambient: the old no-cube path had no specular IBL at all, and a trace
    // only ADDS what it hit — with all three gates at 0 ambSpec stays exactly 0.
    vec3 envSpec = vec3(0.0);
    if (heLight.fog.z > 0.5)
    {
        vec3 Rrough = normalize(mix(reflect(-V, n), n, rough));
        vec3 Nup    = normalize(vec3(n.x, max(n.y, 0.1), n.z));
        // The diffuse ambient is read only by the non-GI result below; with the
        // probe field active it would be a wasted cube fetch per pixel.
        if (heLight.giProbe.y <= 0.5)
            ambDiff = texture(heSkyEnv, Nup).rgb * diffuseColor;
        // One tap, no blur: a calm water surface must show the sky sharply (small stars
        // included); only the surface's own normals may break it up.
        envSpec = texture(heSkyEnv, Rrough).rgb;
    }
    // FORWARD reflection cascade (sky → ray-traced GI refl → SSR), the
    // heLitP twin of the deferred composite's cascade. The trace textures
    // carry no per-pixel roughness in the forward path (the prepass has no
    // material data), so the roughness fade lives HERE with the exact
    // shading values. Gates are 0 in the deferred path and on backends
    // without the passes — dead code after constant folding.
    if (!heSkipGIReflTrace && heLight.giRefl.z > 0.5)
    {
        vec4 rr = texture(heGIReflFwd, gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0)));
        float fade = 1.0 - smoothstep(heLight.giRefl.y * 0.7, heLight.giRefl.y, rough);
        envSpec = mix(envSpec, rr.rgb, rr.a * heLight.giRefl.x * fade);
    }
    if (heLight.ssr.x > 0.5)
    {
        vec4 r = texture(heSSRFwd, gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0)));
        float fade = 1.0 - smoothstep(heLight.ssr.z * 0.7, heLight.ssr.z, rough);
        envSpec = mix(envSpec, r.rgb, r.a * heLight.ssr.y * fade);
    }
    if (heLight.fog.z > 0.5 || heLight.giRefl.z > 0.5 || heLight.ssr.x > 0.5)
    {
        // Fresnel (Schlick, roughness-aware, ssr-plan P4): grazing views boost
        // the specular IBL toward max(1-rough, F0) instead of the flat specColor.
        float NdV = clamp(dot(n, V), 0.0, 1.0);
        vec3 fresnelSpec = specColor
            + (max(vec3(1.0 - rough), specColor) - specColor) * pow(1.0 - NdV, 5.0);
        ambSpec = envSpec * fresnelSpec * (1.0 - 0.6 * rough);
    }
    // Deferred SSR (docs/ssr-plan.md §4.5): the specular-IBL term moves into a
    // dedicated reflection pass AFTER the resolve — it mixes SSR hits against
    // the same cubemap sample and re-applies the same AO/fog factors. Zeroed
    // HERE (before the GI branch — both branches consume ambSpec) so nothing
    // is counted twice. Forward never sets ssr.w.
    if (heLight.ssr.w > 0.5) ambSpec = vec3(0.0);
    // Occlusion darkens ONLY the indirect term; direct lighting stays untouched,
    // same split as the built-in shaders' SSAO handling. The material's own
    // Ambient Occlusion pin multiplies on top of the screen-space result.
    float ssao = 1.0;
    if (heLight.fog.w > 0.5)
    {
        // The texel under the fragment — a point read without a sampler (see
        // the heAO declaration). Scaled through the buffer's own size so a
        // viewport mismatch degrades to nearest-texel, never to an out-of-range
        // fetch; max(sz - 1, 0) keeps the clamp well-defined on a 0x0 null view.
        ivec2 aoSz = textureSize(heAO, 0);
        ivec2 aoPx = clamp(ivec2(gl_FragCoord.xy * vec2(aoSz) / max(heLight.giParams.xy, vec2(1.0))),
                           ivec2(0), max(aoSz - ivec2(1), ivec2(0)));
        ssao = texelFetch(heAO, aoPx, 0).r;
    }
    float ao = clamp(ambientOcclusion, 0.0, 1.0) * ssao;

    // With GI active the probe field REPLACES the sky's diffuse ambient (and AO is
    // bypassed entirely — the probes already carry occlusion); the specular IBL
    // term is kept either way, this GI slice being diffuse-only. Exactly the
    // branch the built-in shaders take. The flat ambient floor stays outside the
    // occlusion in BOTH branches (never-black guarantee).
    vec3 result;
    if (heLight.giProbe.y > 0.5)
        result = heGIIrradianceAt(worldPos, n) * diffuseColor * heLight.giProbe.x
               + ambSpec + heLight.ambient.rgb * diffuseColor;
    else
        result = (ambDiff * 0.35 + ambSpec) * ao + heLight.ambient.rgb * diffuseColor;
    int count = int(heLight.counts.x);
    int localIdx = 0; // counter over non-directional lights → local-mask channel
#ifdef HE_CLUSTERED
    // Clustered: the cluster lists hold EVERY point/spot light, the window's
    // copies of the first few would count twice. The window stays filled for
    // the plain variant (a pak-precompiled shader can share this buffer).
    bool heClustered = heLight.clusterParams.x > 0.5;
#endif
    for (int i = 0; i < count; ++i) {
        int   type  = int(heLight.lightPos[i].w);
#ifdef HE_CLUSTERED
        if (heClustered && type != 0) continue;
#endif
        vec3  L;
        float atten = 1.0;
        if (type == 0) {
            L = normalize(-heLight.lightDir[i].xyz);
        } else {
            vec3  d    = heLight.lightPos[i].xyz - worldPos;
            float dist = max(length(d), 1e-4);
            L = d / dist;
            float range = max(heLight.lightParams[i].x, 1e-4);
            atten = clamp(1.0 - dist / range, 0.0, 1.0);
            atten *= atten;
            if (type == 2) {
                float c       = dot(-L, normalize(heLight.lightDir[i].xyz));
                float cosCone = heLight.lightDir[i].w;
                atten *= smoothstep(cosCone, mix(cosCone, 1.0, 0.2), c);
            }
        }
        // Ray-traced screen-space shadows (GI): directional lights share the
        // temporally-accumulated sun mask, the first 4 local lights read their
        // channel of the hard-shadow mask — same convention as the built-in
        // PBR shaders, so graph materials receive the same shadowing. When the
        // GI masks are absent, directional lights fall back to the cascaded
        // shadow map (heCsmShadow) exactly like the built-in PBR pipeline.
        float sh = 1.0;
        if (heLight.giParams.z > 0.5)
        {
            vec2 giUV = gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0));
            if (type == 0)
            {
                sh = texture(heGIShadow, giUV).r;
            }
            else if (localIdx < 4)
            {
                vec4 lm = texture(heGILocal, giUV);
                sh = lm[localIdx];
            }
        }
        else if (type == 0)
        {
            sh = heCsmShadow(worldPos, n, L);
        }
        // Cloud shadows darken the directional light on top of BOTH shadow
        // sources (GI mask and CSM) — the geometry shadow and the cloud layer
        // occlude independently.
        if (type == 0)
            sh *= heCloudShadowFactor(worldPos, L);
        // Local (point/spot) lights: shadow-map the atlas layer the extractor
        // assigned (lightParams[i].y). min() with the GI mask above — the map
        // covers lights beyond the mask's first-4 window, the mask adds
        // ray-traced contact hardness when GI is on. Mirrors the built-in PBR.
        if (type != 0)
        {
            sh = min(sh, heLocalShadowFactor(i, worldPos, n));
            localIdx++;
        }
        float ndl  = max(dot(n, L), 0.0);
        vec3  H    = normalize(L + V);
        float spec = pow(max(dot(n, H), 0.0), shininess) * specScale;
        vec3  lc   = heLight.lightColor[i].rgb * heLight.lightColor[i].a;
        result += (diffuseColor * ndl + specColor * spec) * lc * atten * sh;
    }
#ifdef HE_CLUSTERED
    if (heClustered)
        result += heFwdClusterLights(worldPos, n, V, diffuseColor, specColor, shininess, specScale);
#endif
    return result;
}
// Legacy 5-argument form: material blobs baked before the Specular / Ambient
// Occlusion output pins existed still call this, as do hand-written custom
// fragments. Defaults reproduce the old behaviour exactly (0.5 → F0 0.04).
vec3 heLitP(vec3 baseColor, vec3 N, float metallic, float roughness, vec3 worldPos) {
    return heLitP(baseColor, N, metallic, roughness, worldPos, 0.5, 1.0);
}
)";

// Reversed-Z (Thema 384 Schritt 3): the camera depth is near 1, far 0 on Metal, Vulkan, D3D11/D3D12 and on GL where
// glClipControl exists (SetGlReversedZ); only GL 4.1 keeps far = 1. The shared sources that read the scene depth test the
// background through HE_IS_FAR (kFarDepthGlsl, right after their #version); the compiles of a reversed backend define
// HE_REVERSED_Z first (withReversedZ / reversedZFor). Everything else they do with the depth inverts the backend's own
// matrix and needs no switch.
constexpr const char* kFarDepthGlsl =
    "#ifdef HE_REVERSED_Z\n#define HE_IS_FAR(d) ((d) <= 0.0)\n#else\n#define HE_IS_FAR(d) ((d) >= 1.0)\n#endif\n";
std::string withReversedZ(std::string src) { return HE::withReversedZDefine(std::move(src)); }
std::string reversedZFor(MaterialShaderLibrary::Backend b, std::string src)
{
    using B = MaterialShaderLibrary::Backend;
    const bool reversed = b == B::SpirV || b == B::HLSL || (b == B::GLSL410 && MaterialShaderLibrary::GlReversedZ());
    return reversed ? withReversedZ(std::move(src)) : src;
}

// Insert the preamble right after the material's #version directive (GLSL requires
// #version to be the first token). If the source has none, prepend one.
// `clustered` defines HE_CLUSTERED ahead of the preamble — the forward
// clustered-lighting variant (fragmentClustered).
// `fogVolume` defines HE_FOG_VOLUME: the preamble then declares heFogVolume (binding 34) and
// heApplyFogT reads the froxel volume. Only the backends that bind it ask for it (Metal today);
// everywhere else heApplyFogT is the analytic fog and binding 34 does not exist.
std::string injectPreamble(const std::string& src, bool clustered = false, bool vkSharedSamplers = false,
                           bool fogVolume = false)
{
    // Eight fixed prefixes (clustered x Vulkan shared samplers x fog volume), built once.
    static const std::string kPres[8] = {
        std::string(kLightingPreamble),
        std::string("#define HE_CLUSTERED 1\n") + kLightingPreamble,
        std::string("#define HE_VK_SHARED_SAMPLERS 1\n") + kLightingPreamble,
        std::string("#define HE_CLUSTERED 1\n#define HE_VK_SHARED_SAMPLERS 1\n") + kLightingPreamble,
        std::string("#define HE_FOG_VOLUME 1\n") + kLightingPreamble,
        std::string("#define HE_CLUSTERED 1\n#define HE_FOG_VOLUME 1\n") + kLightingPreamble,
        std::string("#define HE_VK_SHARED_SAMPLERS 1\n#define HE_FOG_VOLUME 1\n") + kLightingPreamble,
        std::string("#define HE_CLUSTERED 1\n#define HE_VK_SHARED_SAMPLERS 1\n#define HE_FOG_VOLUME 1\n")
            + kLightingPreamble };
    const std::string& pre = kPres[(clustered ? 1 : 0) + (vkSharedSamplers ? 2 : 0) + (fogVolume ? 4 : 0)];
    const size_t vpos = src.find("#version");
    if (vpos == std::string::npos)
        return std::string("#version 450\n") + pre + src;
    size_t eol = src.find('\n', vpos);
    if (eol == std::string::npos) eol = src.size() - 1;
    // #extension lines right after #version stay ahead of the preamble (they must precede every declaration).
    while (src.compare(eol + 1, 10, "#extension") == 0 && src.find('\n', eol + 1) != std::string::npos)
        eol = src.find('\n', eol + 1);
    return src.substr(0, eol + 1) + pre + src.substr(eol + 1);
}
} // namespace

namespace
{
// Blocks the WPO body may reference (Time = heLight.sunDir.w, wind = the .w of
// sunColor/ambient/camPos, params). Vertex-stage bindings 8/9 avoid the fragment
// slots; Metal pins them to vertex buffers 2/3. HeLighting is not written here:
// see wpoLightingBlock.
// The array length is kMatMaxParams, like the fragment stage's block (MaterialGraph.cpp).
const std::string kWpoParams =
    "layout(std140, set = 0, binding = 9) uniform HeParams { vec4 v[" + std::to_string(kMatMaxParams) + "]; } heParams;\n";

// The vertex stage's HeLighting is the fragment preamble's block, cut out of
// kLightingPreamble and moved to binding 8 — never a shorter copy. OpenGL links
// both stages into ONE program, and a uniform block of the same name must be
// declared identically in each: the old four-vec4 prefix failed every WPO
// material that read Time with "Uniform type mismatch '<uniform HeLighting>'".
// Every backend already binds the whole Lighting buffer at the vertex slot
// (Metal setVertexBytes sizeof, D3D11/D3D12 b8, Vulkan range sizeof).
std::string wpoLightingBlock()
{
    const std::string pre = kLightingPreamble;
    const std::string head = "layout(std140, set = 0, binding = 0) uniform HeLighting {";
    const std::string tail = "} heLight;";
    const size_t b = pre.find(head);
    const size_t e = b == std::string::npos ? std::string::npos : pre.find(tail, b);
    if (e == std::string::npos) return {}; // preamble reshaped: the WPO compile fails loudly
    return "layout(std140, set = 0, binding = 8) uniform HeLighting {"
         + pre.substr(b + head.size(), e + tail.size() - b - head.size()) + "\n";
}

// Noise helpers, duplicated for the vertex stage (the fragment injects its own copies).
// glslang dead-strips whatever the body doesn't call, so including them is free.
constexpr const char* kWpoNoise = R"(float heHash21(vec2 p) { p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }
float heValueNoise(vec2 p) { vec2 i = floor(p); vec2 f = fract(p); vec2 u2 = f * f * (3.0 - 2.0 * f); float a = heHash21(i); float b = heHash21(i + vec2(1.0, 0.0)); float cc = heHash21(i + vec2(0.0, 1.0)); float d = heHash21(i + vec2(1.0, 1.0)); return mix(mix(a, b, u2.x), mix(cc, d, u2.x), u2.y); }
float heFbm(vec2 p) { float v = 0.0; float a = 0.5; for (int i = 0; i < 4; i++) { v += a * heValueNoise(p); p *= 2.0; a *= 0.5; } return v; }
float heHash31(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
float heValueNoise3(vec3 p) { vec3 i = floor(p); vec3 f = fract(p); vec3 u3 = f * f * (3.0 - 2.0 * f); float n000 = heHash31(i); float n100 = heHash31(i + vec3(1.0, 0.0, 0.0)); float n010 = heHash31(i + vec3(0.0, 1.0, 0.0)); float n110 = heHash31(i + vec3(1.0, 1.0, 0.0)); float n001 = heHash31(i + vec3(0.0, 0.0, 1.0)); float n101 = heHash31(i + vec3(1.0, 0.0, 1.0)); float n011 = heHash31(i + vec3(0.0, 1.0, 1.0)); float n111 = heHash31(i + vec3(1.0, 1.0, 1.0)); float x00 = mix(n000, n100, u3.x); float x10 = mix(n010, n110, u3.x); float x01 = mix(n001, n101, u3.x); float x11 = mix(n011, n111, u3.x); return mix(mix(x00, x10, u3.y), mix(x01, x11, u3.y), u3.z); }
float heFbm3(vec3 p) { float v = 0.0; float a = 0.5; for (int i = 0; i < 4; i++) { v += a * heValueNoise3(p); p *= 2.0; a *= 0.5; } return v; }
)";

// The WPO variant's extra declarations: the blocks the body may reference, plus
// the noise helpers. Assembled into one string once, since assembleVertex splices
// `declarations` as a single blob.
const char* wpoDeclarations()
{
    static const std::string kDecls = wpoLightingBlock() + kWpoParams + kWpoNoise;
    return kDecls.c_str();
}

// Assemble the full canonical custom vertex around the graph body — see
// assembleVertex at the top of this file, which emits this and the two standard
// variants from one description.
std::string buildCustomVertex(const std::string& body, bool ssbo, bool instanced = false, bool foliage = false)
{
    const WpoBody wpo{ wpoDeclarations(), body };
    return assembleVertex(ssbo ? VertexInput::Ssbo : VertexInput::Attributes, &wpo, instanced, foliage);
}
constexpr uint64_t kFoliageKeySalt = 0xF011A6E5F011A6E5ULL;

// customVertexInstanced shares m_cvertCache with customVertex; the salt keeps
// the two forms of one body apart.
constexpr uint64_t kInstancedKeySalt = 0x1D57A9CEDB0B1E55ULL;
} // namespace

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::customVertex(
    uint64_t bodyHash, const std::string& body, Backend backend)
{
    const uint64_t key = bodyHash ^ (0xC2B2AE3D27D4EB4FULL * (static_cast<uint64_t>(backend) + 1));
    if (auto it = m_cvertCache.find(key); it != m_cvertCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
    {
        // verts@0, U@1 (the geometry pass's fixed binds) + HeLighting/HeParams pinned to
        // vertex buffers 2/3, which the renderer binds for WPO materials.
        out = toCompiled(compileMslPinned(buildCustomVertex(body, /*ssbo=*/true), Stage::Vertex,
            { { Stage::Vertex, 0, 0, 0 }, { Stage::Vertex, 0, 1, 1 },
              { Stage::Vertex, 0, 8, 2 }, { Stage::Vertex, 0, 9, 3 } }));
    }
    else
    {
        out = toCompiled(compile(buildCustomVertex(body, /*ssbo=*/false), Stage::Vertex,
                                 toTarget(backend)));
    }
    return m_cvertCache.emplace(key, std::move(out)).first->second;
}

namespace
{
// ─── Tessellation stages for the Displacement pin (Thema 207) ────────────────
// The control stage only reads world positions and the camera; the eval stage
// wraps the graph statements the way assembleVertex wraps a WPO body. Both
// declare HeLighting as the fragment preamble's block at the fragment's binding
// 0 — never a shorter copy, GL links one program and a block of one name must
// match in every stage (see wpoLightingBlock).
std::string tessLightingBlock()
{
    std::string b = wpoLightingBlock();
    const std::string from = "binding = 8)", to = "binding = 0)";
    if (const size_t at = b.find(from); at != std::string::npos) b.replace(at, from.size(), to);
    return b;
}

std::string tessF(float v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    return buf;
}

constexpr const char* kTessU =
    "layout(std140, set = 0, binding = 1) uniform U {\n"
    "    mat4 mvp; mat4 model; vec4 color; vec4 flags; vec4 pbr;\n"
    "} u;\n";

// Edge factor from the camera distance of the edge MIDPOINT: two triangles that
// share an edge compute it from the same two world positions (a + b is exact in
// either order), so they agree and the edge cannot crack open.
std::string tessEdgeFunction(const MatTessSettings& t)
{
    return "float heTessEdge(vec3 a, vec3 b) {\n"
           "    float d = distance(heLight.camPos.xyz, 0.5 * (a + b));\n"
           "    return 1.0 + " + tessF(t.maxFactor - 1.0f) + " * clamp((" + tessF(t.fadeFar)
         + " - d) / " + tessF(t.fadeFar - t.fadeNear) + ", 0.0, 1.0);\n"
           "}\n";
}

std::string assembleTessControl(const MatTessSettings& t)
{
    std::string src = "#version 450\nlayout(vertices = 3) out;\n";
    src.reserve(4608); // measured final size ~4.3 KB across the fixture materials
    src += tessLightingBlock();
    src += "layout(location = 0) in vec3 vNormal[];\n"
           "layout(location = 1) in vec3 vColor[];\n"
           "layout(location = 2) in vec2 vUV[];\n"
           "layout(location = 3) in vec3 vWorldPos[];\n"
           "layout(location = 4) in vec3 vWorldLo[];\n"
           "layout(location = 5) flat in vec3 vWorldHi[];\n"
           "layout(location = 0) out vec3 tcNormal[];\n"
           "layout(location = 1) out vec3 tcColor[];\n"
           "layout(location = 2) out vec2 tcUV[];\n"
           "layout(location = 3) out vec3 tcWorldPos[];\n"
           "layout(location = 4) out vec3 tcWorldLo[];\n"
           "layout(location = 5) out vec3 tcWorldHi[];\n";
    src += tessEdgeFunction(t);
    src += "void main() {\n"
           "    tcNormal[gl_InvocationID]   = vNormal[gl_InvocationID];\n"
           "    tcColor[gl_InvocationID]    = vColor[gl_InvocationID];\n"
           "    tcUV[gl_InvocationID]       = vUV[gl_InvocationID];\n"
           "    tcWorldPos[gl_InvocationID] = vWorldPos[gl_InvocationID];\n"
           "    tcWorldLo[gl_InvocationID]  = vWorldLo[gl_InvocationID];\n"
           "    tcWorldHi[gl_InvocationID]  = vWorldHi[gl_InvocationID];\n"
           "    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;\n"
           "    if (gl_InvocationID == 0) {\n"
           // Outer factor k belongs to the edge opposite control point k.
           "        float e0 = heTessEdge(vWorldPos[1], vWorldPos[2]);\n"
           "        float e1 = heTessEdge(vWorldPos[2], vWorldPos[0]);\n"
           "        float e2 = heTessEdge(vWorldPos[0], vWorldPos[1]);\n"
           "        gl_TessLevelOuter[0] = e0;\n"
           "        gl_TessLevelOuter[1] = e1;\n"
           "        gl_TessLevelOuter[2] = e2;\n"
           "        gl_TessLevelInner[0] = max(e0, max(e1, e2));\n"
           "    }\n"
           "}\n";
    return src;
}

// The one domain-stage assembler, two prologues (as assembleVertex has two
// vertex fetches): a real tessellation-evaluation shader, or the same statements
// as a VERTEX-stage kernel the D3D domain shell calls (heIn* inputs set by the
// shell from its OutputPatch). Everything after the prologue is identical text.
enum class DomainInput { TessEval, HlslKernel };

// `upperLeft`: Vulkan's default tessellation domain origin is the upper left, the
// mirror of GL's, so the same input winding is `cw` there. Swapping the word costs
// nothing; chaining a LOWER_LEFT domain origin would need Vulkan 1.1 or
// VK_KHR_maintenance2, and the renderer may run a 1.0 instance.
std::string assembleDomain(DomainInput input, const MatTessSettings& t,
                           const std::string& declarations, const std::string& statements,
                           bool upperLeft = false)
{
    const bool eval = (input == DomainInput::TessEval);
    std::string src = "#version 450\n";
    src.reserve(8192); // measured final size up to ~6.4 KB across the fixture materials
    if (eval)
        src += std::string("layout(triangles, fractional_odd_spacing, ") + (upperLeft ? "cw" : "ccw") + ") in;\n"
               "layout(location = 0) in vec3 tcNormal[];\n"
               "layout(location = 1) in vec3 tcColor[];\n"
               "layout(location = 2) in vec2 tcUV[];\n"
               "layout(location = 3) in vec3 tcWorldPos[];\n"
               "layout(location = 4) in vec3 tcWorldLo[];\n"
               "layout(location = 5) in vec3 tcWorldHi[];\n";
    else
        src += "layout(location = 0) in vec3 heInNormal;\n"
               "layout(location = 1) in vec3 heInColor;\n"
               "layout(location = 2) in vec2 heInUV;\n"
               "layout(location = 3) in vec3 heInWorldPos;\n"
               "layout(location = 4) in vec4 heInClip;\n"
               "layout(location = 5) in vec3 heInWorldLo;\n"
               "layout(location = 6) in vec3 heInWorldHi;\n";
    src += kTessU;
    src += tessLightingBlock();
    src += declarations;
    src += "layout(location = 0) out vec3 vNormal;\n"
           "layout(location = 1) out vec3 vColor;\n"
           "layout(location = 2) out vec2 vUV;\n"
           "layout(location = 3) out vec3 vWorldPos;\n"
           "layout(location = 4) out vec3 vWorldLo;\n"
           "layout(location = 5) flat out vec3 vWorldHi;\n"
           "void main() {\n";
    // The varyings are WRITTEN first so the statements read them by their usual
    // names. vNormal stays unnormalised like the vertex stage's (the fragment
    // normalises), so a corner of the patch hands the fragment exactly what the
    // vertex stage produced: 1 * a + 0 * b + 0 * c == a.
    if (eval)
        src += "    vec3 heB = gl_TessCoord;\n"
               "    vNormal   = heB.x * tcNormal[0] + heB.y * tcNormal[1] + heB.z * tcNormal[2];\n"
               "    vColor    = heB.x * tcColor[0] + heB.y * tcColor[1] + heB.z * tcColor[2];\n"
               "    vUV       = heB.x * tcUV[0] + heB.y * tcUV[1] + heB.z * tcUV[2];\n"
               "    vWorldPos = heB.x * tcWorldPos[0] + heB.y * tcWorldPos[1] + heB.z * tcWorldPos[2];\n"
               "    vWorldLo  = heB.x * tcWorldLo[0] + heB.y * tcWorldLo[1] + heB.z * tcWorldLo[2];\n"
               "    vWorldHi  = tcWorldHi[0];\n"
               // Clip space is linear in object space, so interpolating it BEFORE the
               // divide is exact; only the offset below goes through u.mvp.
               "    vec4 heClip = heB.x * gl_in[0].gl_Position + heB.y * gl_in[1].gl_Position"
               " + heB.z * gl_in[2].gl_Position;\n";
    else
        src += "    vNormal   = heInNormal;\n"
               "    vColor    = heInColor;\n"
               "    vUV       = heInUV;\n"
               "    vWorldPos = heInWorldPos;\n"
               "    vWorldLo  = heInWorldLo;\n"
               "    vWorldHi  = heInWorldHi;\n"
               "    vec4 heClip = heInClip;\n";
    src += statements; // graph statements → `float heDisp`
    // The clamp is the bounds contract (maxDisplacement); the world offset goes
    // back to object space with WPO's transpose trick (exact for rigid transforms
    // with uniform scale), and only the offset: height 0 adds exactly nothing.
    // A zero normal (degenerate vertex) displaces nowhere instead of to NaN.
    src += "    heDisp = clamp(heDisp, -" + tessF(t.maxDisplacement) + ", " + tessF(t.maxDisplacement) + ");\n"
           "    vec3 heDispW = vNormal * (inversesqrt(max(dot(vNormal, vNormal), 1e-12)) * heDisp);\n"
           "    vWorldPos += heDispW;\n"
           "    vWorldLo  += heDispW;\n"
           "    vec3 heObjDisp = (transpose(mat3(u.model)) * heDispW)\n"
           "                   / max(dot(u.model[0].xyz, u.model[0].xyz), 1e-8);\n"
           "    gl_Position = heClip + u.mvp * vec4(heObjDisp, 0.0);\n"
           "}\n";
    return src;
}

// ── D3D shells (hs_5_0 / ds_5_0, FXC) ────────────────────────────────────────
// The control point is the material vertex stage's output exactly as SPIRV-Cross
// writes it (TEXCOORD<location>, SV_Position last), so the hull reads what the VS
// writes and the pixel shader reads what the domain writes. D3D's tessellator
// domain has its origin top left (like Vulkan's default), so the GL `ccw` above
// is `triangle_cw` here: both keep the patch's own winding. [Not run on D3D yet.]
constexpr const char* kHlslTessControlPoint = R"(struct HeTessCP {
    float3 vNormal : TEXCOORD0;
    float3 vColor : TEXCOORD1;
    float2 vUV : TEXCOORD2;
    float3 vWorldPos : TEXCOORD3;
    float3 vWorldLo : TEXCOORD4;
    nointerpolation float3 vWorldHi : TEXCOORD5;
    float4 pos : SV_Position;
};
struct HeTessFactors {
    float edge[3] : SV_TessFactor;
    float inside : SV_InsideTessFactor;
};
)";

std::string hlslHullShell(const MatTessSettings& t)
{
    std::string src = kHlslTessControlPoint;
    // Only the head of HeLighting (b0, the fragment's register): camPos is its 4th vec4.
    src += "cbuffer HeLightingHead : register(b0) {\n"
           "    float4 heSunDir; float4 heSunColor; float4 heAmbient; float4 heCamPos;\n"
           "};\n"
           "float heTessEdge(float3 a, float3 b) {\n"
           "    float d = distance(heCamPos.xyz, 0.5 * (a + b));\n"
           "    return 1.0 + " + tessF(t.maxFactor - 1.0f) + " * saturate((" + tessF(t.fadeFar)
         + " - d) / " + tessF(t.fadeFar - t.fadeNear) + ");\n"
           "}\n"
           "HeTessFactors HePatch(InputPatch<HeTessCP, 3> p) {\n"
           "    HeTessFactors f;\n"
           "    f.edge[0] = heTessEdge(p[1].vWorldPos, p[2].vWorldPos);\n"
           "    f.edge[1] = heTessEdge(p[2].vWorldPos, p[0].vWorldPos);\n"
           "    f.edge[2] = heTessEdge(p[0].vWorldPos, p[1].vWorldPos);\n"
           "    f.inside  = max(f.edge[0], max(f.edge[1], f.edge[2]));\n"
           "    return f;\n"
           "}\n"
           "[domain(\"tri\")]\n"
           "[partitioning(\"fractional_odd\")]\n"
           "[outputtopology(\"triangle_cw\")]\n"
           "[outputcontrolpoints(3)]\n"
           "[patchconstantfunc(\"HePatch\")]\n"
           "[maxtessfactor(64.0)]\n"
           "HeTessCP " + std::string(MaterialShaderLibrary::kHlslHullEntry)
         + "(InputPatch<HeTessCP, 3> p, uint i : SV_OutputControlPointID) {\n"
           "    return p[i];\n"
           "}\n";
    return src;
}

// Appended to the kernel's HLSL: its static globals (heIn*, v*, gl_Position) are
// the shell's interface to heDispKernel_inner().
std::string hlslDomainShell()
{
    std::string src = kHlslTessControlPoint;
    src += "[domain(\"tri\")]\n"
           "HeTessCP " + std::string(MaterialShaderLibrary::kHlslDomainEntry)
         + "(HeTessFactors f, float3 b : SV_DomainLocation, const OutputPatch<HeTessCP, 3> p) {\n"
           "    heInNormal   = b.x * p[0].vNormal + b.y * p[1].vNormal + b.z * p[2].vNormal;\n"
           "    heInColor    = b.x * p[0].vColor + b.y * p[1].vColor + b.z * p[2].vColor;\n"
           "    heInUV       = b.x * p[0].vUV + b.y * p[1].vUV + b.z * p[2].vUV;\n"
           "    heInWorldPos = b.x * p[0].vWorldPos + b.y * p[1].vWorldPos + b.z * p[2].vWorldPos;\n"
           "    heInClip     = b.x * p[0].pos + b.y * p[1].pos + b.z * p[2].pos;\n"
           "    heInWorldLo  = b.x * p[0].vWorldLo + b.y * p[1].vWorldLo + b.z * p[2].vWorldLo;\n"
           "    heInWorldHi  = p[0].vWorldHi;\n"
           "    heDispKernel_inner();\n"
           "    HeTessCP o;\n"
           "    o.vNormal = vNormal; o.vColor = vColor; o.vUV = vUV; o.vWorldPos = vWorldPos;\n"
           "    o.vWorldLo = vWorldLo; o.vWorldHi = vWorldHi;\n"
           "    o.pos = gl_Position;\n"
           "    return o;\n"
           "}\n";
    return src;
}

uint64_t tessKey(uint64_t dispHash, MaterialShaderLibrary::Backend b, bool eval)
{
    return dispHash ^ (0x165667B19E3779F9ULL * (static_cast<uint64_t>(b) + 1))
                    ^ (eval ? 0xD6E8FEB86659FD93ULL : 0x27D4EB2F165667C5ULL);
}

bool backendTessellates(MaterialShaderLibrary::Backend b)
{
    using B = MaterialShaderLibrary::Backend;
    return b == B::GLSL410 || b == B::GLSL430 || b == B::SpirV || b == B::HLSL;
}
} // namespace

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::tessControl(
    uint64_t dispHash, const std::string& disp, Backend backend)
{
    const uint64_t key = tessKey(dispHash, backend, /*eval=*/false);
    if (auto it = m_tessCache.find(key); it != m_tessCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    MatTessSettings t; std::string decls, stmts;
    if (!backendTessellates(backend))
        out.log = "MaterialShaderLibrary: no tessellation on this backend";
    else if (!matSplitDisplacement(disp, t, decls, stmts))
        out.log = "MaterialShaderLibrary: not a displacement body (MatShaderGen::displacementBody)";
    else if (backend == Backend::HLSL)
    {
        out.ok = true;
        out.source = hlslHullShell(t);
    }
    else
        out = toCompiled(compile(assembleTessControl(t), Stage::TessControl, toTarget(backend)));
    return m_tessCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::tessEval(
    uint64_t dispHash, const std::string& disp, Backend backend)
{
    const uint64_t key = tessKey(dispHash, backend, /*eval=*/true);
    if (auto it = m_tessCache.find(key); it != m_tessCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    MatTessSettings t; std::string decls, stmts;
    if (!backendTessellates(backend))
        out.log = "MaterialShaderLibrary: no tessellation on this backend";
    else if (!matSplitDisplacement(disp, t, decls, stmts))
        out.log = "MaterialShaderLibrary: not a displacement body (MatShaderGen::displacementBody)";
    else if (backend == Backend::HLSL)
    {
        // The fragment's registers (kHlslMaterialPins + the cbuffers), so a D3D11
        // backend binds the domain stage by copying the pixel stage's slots.
        out = toCompiled(compileHlslKernel(assembleDomain(DomainInput::HlslKernel, t, decls, stmts),
            "heDispKernel",
            { { Stage::Vertex, 0,  0,  0 },      // HeLighting → b0
              { Stage::Vertex, 0,  1,  1 },      // U          → b1
              { Stage::Vertex, 0,  2,  2 },      // heTex0
              { Stage::Vertex, 0,  3,  3 },      // HeParams   → b3
              { Stage::Vertex, 0,  4,  4 },      // heTexP0..3
              { Stage::Vertex, 0,  5,  5 },
              { Stage::Vertex, 0,  6,  6 },
              { Stage::Vertex, 0,  7,  7 },
              { Stage::Vertex, 0, 14, 14, 0 } })); // heLandscapeWeights → t14, s0
        if (out.ok) out.source += "\n" + hlslDomainShell();
    }
    else
        out = toCompiled(compile(assembleDomain(DomainInput::TessEval, t, decls, stmts,
                                                /*upperLeft=*/backend == Backend::SpirV),
                                 Stage::TessEval, toTarget(backend)));
    return m_tessCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::customVertexInstanced(
    uint64_t bodyHash, const std::string& body, Backend backend)
{
    // Same cache as customVertex, own key range.
    const uint64_t key = (bodyHash ^ kInstancedKeySalt)
                       ^ (0xC2B2AE3D27D4EB4FULL * (static_cast<uint64_t>(backend) + 1));
    if (auto it = m_cvertCache.find(key); it != m_cvertCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(buildCustomVertex(body, /*ssbo=*/true, /*instanced=*/true),
            Stage::Vertex,
            { { Stage::Vertex, 0, 0, 0 }, { Stage::Vertex, 0, 1, 1 },
              { Stage::Vertex, 0, 8, 2 }, { Stage::Vertex, 0, 9, 3 },
              { Stage::Vertex, 0, 2, 5 } }));  // Inst {mvp, model} array → vertex buffer 5
    else
        out = toCompiled(compile(buildCustomVertex(body, /*ssbo=*/false, /*instanced=*/true),
                                 Stage::Vertex, toTarget(backend)));
    return m_cvertCache.emplace(key, std::move(out)).first->second;
}

bool MaterialShaderLibrary::resolveShaders(const ContentManager& cm, const UUID& materialId,
                                           uint64_t& hashOut, std::string& fragOut,
                                           std::string& vertBodyOut) const
{
    if (!resolveFragment(cm, materialId, hashOut, fragOut)) return false;
    vertBodyOut.clear();
    if (const MaterialAsset* mat = cm.getMaterial(materialId))
        vertBodyOut = mat->customShaderVertGlsl;
    if (!vertBodyOut.empty()) // fold the vertex into the pipeline key
        hashOut ^= textHash(materialId, 2, vertBodyOut) * 0x9E3779B97F4A7C15ULL;
    return true;
}

uint64_t MaterialShaderLibrary::textHash(const UUID& materialId, int kind, const std::string& text) const
{
    std::lock_guard<std::mutex> g(m_textHashLock);
    HashedText& h = m_textHashes[materialId][size_t(kind)];
    if (h.text.size() != text.size() || std::memcmp(h.text.data(), text.data(), text.size()) != 0)
    {
        h.text = text;
        h.hash = std::hash<std::string>{}(text);
    }
    return h.hash;
}

const MaterialShaderVariant* MaterialShaderLibrary::precompiledFor(const MaterialAsset* ma,
                                                                   RendererBackend backend)
{
    if (!ma) return nullptr;
    const uint8_t want = static_cast<uint8_t>(backend);
    uint8_t sibling = want;
    if (backend == RendererBackend::D3D11) sibling = static_cast<uint8_t>(RendererBackend::D3D12);
    if (backend == RendererBackend::D3D12) sibling = static_cast<uint8_t>(RendererBackend::D3D11);
    // Exact tag first, so a pak that carries both D3D variants hands each backend
    // its own; the sibling only steps in when the exact one is missing — one pass,
    // the first sibling seen is kept as the fallback while the scan keeps looking
    // for an exact match.
    const MaterialShaderVariant* siblingMatch = nullptr;
    for (const MaterialShaderVariant& var : ma->precompiledShaders)
    {
        if (var.backend == want) return &var;
        if (!siblingMatch && sibling != want && var.backend == sibling) siblingMatch = &var;
    }
    return siblingMatch;
}

bool MaterialShaderLibrary::spirvFromBytes(const std::string& bytes, std::vector<uint32_t>& out)
{
    out.clear();
    if (bytes.empty() || (bytes.size() % sizeof(uint32_t)) != 0) return false;
    out.resize(bytes.size() / sizeof(uint32_t));
    std::memcpy(out.data(), bytes.data(), bytes.size());
    return true;
}

bool MaterialShaderLibrary::resolveGBufferShaders(const ContentManager& cm, const UUID& materialId,
                                                  uint64_t& hashOut, std::string& fragOut,
                                                  std::string& vertBodyOut) const
{
    if (materialId == UUID{}) return false;
    const MaterialAsset* mat = cm.getMaterial(materialId);
    // Only materials that HAVE a forward custom shader get a G-buffer variant —
    // a material without one renders built-in PBR, which the deferred path
    // covers with its own built-in G-buffer pipeline.
    if (!mat || mat->customShaderFragGlsl.empty() || mat->customShaderGBufGlsl.empty())
        return false;
    fragOut = mat->customShaderGBufGlsl;
    hashOut = textHash(materialId, 1, fragOut);
    vertBodyOut = mat->customShaderVertGlsl;
    if (!vertBodyOut.empty()) // fold the vertex into the pipeline key (like resolveShaders)
        hashOut ^= textHash(materialId, 2, vertBodyOut) * 0x9E3779B97F4A7C15ULL;
    return true;
}

bool MaterialShaderLibrary::resolveFragment(const ContentManager& cm, const UUID& materialId,
                                            uint64_t& hashOut, std::string& glslOut) const
{
    if (materialId == UUID{}) return false;
    const MaterialAsset* mat = cm.getMaterial(materialId);
    if (!mat || mat->customShaderFragGlsl.empty()) return false;
    glslOut = mat->customShaderFragGlsl;
    hashOut = textHash(materialId, 0, glslOut);
    return true;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::standardVertex(Backend backend)
{
    const int key = static_cast<int>(backend);
    if (auto it = m_vertCache.find(key); it != m_vertCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
    {
        // SSBO vertex-pull, pinned so the vertex buffer lands at [[buffer(0)]] and Uniforms
        // at [[buffer(1)]] — the exact bind points the Metal geometry loop issues per draw.
        out = toCompiled(compileMslPinned(standardVertexSource(VertexInput::Ssbo), Stage::Vertex,
            { { Stage::Vertex, 0, 0, 0 }, { Stage::Vertex, 0, 1, 1 } }));
    }
    else
    {
        // GL/D3D/Vulkan: attribute-based vertex so macOS-GL (4.1, no SSBO) can compile it.
        out = toCompiled(compile(standardVertexSource(VertexInput::Attributes), Stage::Vertex,
                                 toTarget(backend)));
    }
    return m_vertCache.emplace(key, std::move(out)).first->second;
}

const char* MaterialShaderLibrary::foliagePoseGlsl() { return kFoliagePoseGlsl; }

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::standardVertexFoliage(Backend backend)
{
    const int key = 0x200 + static_cast<int>(backend);
    if (auto it = m_vertCache.find(key); it != m_vertCache.end()) return it->second;
    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(assembleVertex(VertexInput::Ssbo, nullptr, true, true), Stage::Vertex,
            { { Stage::Vertex, 0, 0, 0 }, { Stage::Vertex, 0, 1, 1 },
              { Stage::Vertex, 0, 2, 5 } }));  // Inst pose array → vertex buffer 5
    else
        out = toCompiled(compile(assembleVertex(VertexInput::Attributes, nullptr, true, true), Stage::Vertex,
                                 toTarget(backend)));
    return m_vertCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::customVertexFoliage(
    uint64_t bodyHash, const std::string& body, Backend backend)
{
    const uint64_t key = (bodyHash ^ kFoliageKeySalt) ^ (0xC2B2AE3D27D4EB4FULL * (static_cast<uint64_t>(backend) + 1));
    if (auto it = m_cvertCache.find(key); it != m_cvertCache.end()) return it->second;
    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(buildCustomVertex(body, /*ssbo=*/true, true, /*foliage=*/true),
            Stage::Vertex,
            { { Stage::Vertex, 0, 0, 0 }, { Stage::Vertex, 0, 1, 1 },
              { Stage::Vertex, 0, 8, 2 }, { Stage::Vertex, 0, 9, 3 },
              { Stage::Vertex, 0, 2, 5 } }));
    else
        out = toCompiled(compile(buildCustomVertex(body, /*ssbo=*/false, true, /*foliage=*/true),
                                 Stage::Vertex, toTarget(backend)));
    return m_cvertCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::standardVertexCluster(Backend backend)
{
    const int key = 0x300 + static_cast<int>(backend);
    if (auto it = m_vertCache.find(key); it != m_vertCache.end()) return it->second;
    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(standardVertexClusterSource(), Stage::Vertex,
            { { Stage::Vertex, 0, 0, 0 }, { Stage::Vertex, 0, 1, 1 }, { Stage::Vertex, 0, 2, 5 },
              { Stage::Vertex, 0, 3, 6 }, { Stage::Vertex, 0, 4, 7 }, { Stage::Vertex, 0, 5, 8 },
              { Stage::Vertex, 0, 6, 9 } }));   // MetalRenderer's cluster binds (vertexMainCluster)
    else
        out.log = "standardVertexCluster: Metal only (gpu-driven step 12)";
    return m_vertCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::standardVertexInstanced(Backend backend)
{
    // Same cache as standardVertex, own key range (that one is just (int)backend).
    const int key = 0x100 + static_cast<int>(backend);
    if (auto it = m_vertCache.find(key); it != m_vertCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(standardVertexInstancedSource(VertexInput::Ssbo), Stage::Vertex,
            { { Stage::Vertex, 0, 0, 0 }, { Stage::Vertex, 0, 1, 1 },
              { Stage::Vertex, 0, 2, 5 } }));  // Inst {mvp, model} array → vertex buffer 5
    else
        out = toCompiled(compile(standardVertexInstancedSource(VertexInput::Attributes), Stage::Vertex,
                                 toTarget(backend)));
    return m_vertCache.emplace(key, std::move(out)).first->second;
}

namespace
{
// Attribute-less screen-space quad vertex for materials on in-game UI quads.
// Same varyings + U bind point as the standard vertex, so any cached material
// fragment links against it unchanged (see the header for the U field layout).
constexpr const char* kUIVertex = R"(#version 450
layout(std140, set = 0, binding = 1) uniform U {
    mat4 mvp; mat4 model; vec4 color; vec4 flags; vec4 pbr;
} u;
layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vColor;
layout(location = 2) out vec2 vUV;
layout(location = 3) out vec3 vWorldPos;
layout(location = 4) out vec3 vWorldLo;
layout(location = 5) flat out vec3 vWorldHi;
void main() {
    vec2 c[4] = vec2[](vec2(0.0,0.0), vec2(1.0,0.0), vec2(0.0,1.0), vec2(1.0,1.0));
    vec2 corner = c[gl_VertexIndex];
    vec4 rect = u.model[0];
    vec4 uvr  = u.model[1];
    vec2 vp   = max(u.model[2].xy, vec2(1.0));
    vec2 sp   = rect.xy + corner * rect.zw;
    // Render rotation rides in the spare row: {angle(rad), pivotX, pivotY, _}.
    if (u.model[3].x != 0.0) {
        float sa = sin(u.model[3].x), ca = cos(u.model[3].x);
        vec2 d = sp - u.model[3].yz;
        sp = u.model[3].yz + vec2(d.x * ca - d.y * sa, d.x * sa + d.y * ca);
    }
    gl_Position = vec4(sp.x / vp.x * 2.0 - 1.0,
                       1.0 - sp.y / vp.y * 2.0, 0.0, 1.0);
    vNormal   = vec3(0.0, 0.0, 1.0);
    vColor    = u.color.rgb;
    vUV       = mix(uvr.xy, uvr.zw, corner);
    vWorldPos = vec3(sp, 0.0);
    vWorldLo  = vWorldPos;
    vWorldHi  = vec3(0.0);
}
)";
} // namespace

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::uiVertex(Backend backend)
{
    const int key = static_cast<int>(backend);
    if (auto it = m_uiVertCache.find(key); it != m_uiVertCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
    {
        // Pin U to vertex buffer 1 — the same slot the mesh path uses, so the
        // UI pass binds its repurposed U block at a familiar index.
        out = toCompiled(compileMslPinned(kUIVertex, Stage::Vertex,
            { { Stage::Vertex, 0, 1, 1 } }));
    }
    else
    {
        out = toCompiled(compile(kUIVertex, Stage::Vertex, toTarget(backend)));
    }
    return m_uiVertCache.emplace(key, std::move(out)).first->second;
}

// ─── The tile landscape as a material's geometry (Thema 326) ─────────────────
namespace
{
// The frame-wide numbers both stages read: the head of LsGlobals as every landscape backend fills it (LandscapeShaderSource.h), so the
// buffer bound for the landscape's own shader serves this one too. Nothing behind uCoarseGrid is declared: it is not read here.
constexpr const char* kLandscapeGlobalsBlock = R"(layout(std140, set = 0, binding = 50) uniform LsGlobals {
    mat4  uViewProj;
    vec4  uCameraRel;
    vec4  uWorld;
    vec4  uHeightInfo;
    vec3  uOrigin;
    ivec4 uTile;
    ivec4 uHeightRect[8];
    ivec4 uCoarseGrid[16];
};
)";

// The per-patch numbers: a uniform block per patch (GL, D3D), or per instance (gpu-driven step 8e, buildLandscapePatchDraws): on
// Metal an array in vertex buffer 21 read at the instance, on Vulkan three instance-rate attributes (binding 1, locations 1-3),
// the same 48 bytes either way.
constexpr const char* kLandscapePatchBlock = R"(layout(std140, set = 0, binding = 58) uniform LsPatch {
    ivec4 uPatch;
    vec4  uPatchPos;
    vec4  uMorph;
};
)";
constexpr const char* kLandscapePatchInstances = R"(struct LsPatchData { ivec4 cell; vec4 pos; vec4 morph; };   // `patch` is a GLSL keyword
layout(std430, set = 0, binding = 58) readonly buffer LsPatches { LsPatchData lsPatches[]; };
#define uPatch    lsPatches[gl_InstanceIndex].cell
#define uPatchPos lsPatches[gl_InstanceIndex].pos
#define uMorph    lsPatches[gl_InstanceIndex].morph
)";
constexpr const char* kLandscapePatchAttributes = R"(layout(location = 1) in ivec4 uPatch;
layout(location = 2) in vec4  uPatchPos;
layout(location = 3) in vec4  uMorph;
)";

constexpr const char* kLandscapeMaterialVertexHead = R"(layout(set = 0, binding = 59) uniform usampler2DArray uTileHeights;
layout(set = 0, binding = 51) uniform usampler2D      uSlotTable;
layout(set = 0, binding = 60) uniform usampler2D      uCoarseHeights;
layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vColor;
layout(location = 2) out vec2 vUV;
layout(location = 3) out vec3 vWorldPos;
layout(location = 4) out vec3 vWorldLo;
layout(location = 5) flat out vec3 vWorldHi;
)";

// The landscape's own main() with the varyings of a material. Position and morph are kLandscapeVS's, line for line (the seams between
// levels depend on it). The normal is new: the landscape's shader takes it from derivatives in the fragment, a material reads vNormal.
// It comes from the height lattice of the patch's level and leans toward the next coarser lattice's with the morph, so it changes
// continuously where the level changes.
constexpr const char* kLandscapeMaterialVertexMain = R"(
vec3 heLsNormal(ivec2 g, int s, float cell)
{
    float hx0 = heightAt(g + ivec2(-s, 0)), hx1 = heightAt(g + ivec2(s, 0));
    float hz0 = heightAt(g + ivec2(0, -s)), hz1 = heightAt(g + ivec2(0, s));
    return normalize(vec3(hx0 - hx1, 2.0 * float(s) * cell, hz0 - hz1));
}

void main()
{
    // A skirt vertex (LandscapePatchMesh::skirtIndices): the grid vertex t along one of six lines, a quarter cell lower. Its
    // normal, uv and morph are the grid vertex's, so the wall is shaded like the ground's edge it hangs from.
    bool skirt = gl_VertexIndex >= 4225;
    int sk = skirt ? gl_VertexIndex - 4225 : 0;
    int skLine = sk / 65, skT = sk % 65;
    ivec2 ij = !skirt ? ivec2(gl_VertexIndex % 65, gl_VertexIndex / 65) : (skLine < 3 ? ivec2(skT, 32 * skLine) : ivec2(32 * (skLine - 3), skT));
    float cell = uPatchPos.z / 64.0;
    vec2 xz = uPatchPos.xy + vec2(ij) * cell;
    ivec2 g = uPatch.yz + ij;
    float h = heightAt(g);

    vec2 d2 = xz - uCameraRel.xz;
    float d = sqrt(dot(d2, d2) + uCameraRel.w * uCameraRel.w);
    float m = clamp((d - uMorph.x) / max(uMorph.y - uMorph.x, 1e-3), 0.0, 1.0);
    bool oi = (ij.x & 1) == 1;
    bool oj = (ij.y & 1) == 1;
    if (m > 0.0 && (oi || oj))
    {
        ivec2 a, b;
        if (oi && !oj)      { a = g + ivec2(-1, 0);  b = g + ivec2(1, 0); }
        else if (!oi && oj) { a = g + ivec2(0, -1);  b = g + ivec2(0, 1); }
        else                { a = g + ivec2(-1, -1); b = g + ivec2(1, 1); }
        h = mix(h, 0.5 * (heightAt(a) + heightAt(b)), m);
    }
    vec3 n = heLsNormal(g, 1, cell);
    if (m > 0.0) n = normalize(mix(n, heLsNormal(g, 2, cell), m));
    if (skirt) h -= 0.25 * cell;

    // The top node of the quadtree is bigger than the world. The landscape's own shader discards the fragments beyond the edge; here
    // the vertices beyond it are pulled ONTO it instead (those triangles collapse), because a material fragment that can discard
    // loses hidden-surface removal on a tile-based GPU and was 3 ms a frame slower for it.
    xz = clamp(xz + uOrigin.xz, vec2(0.0), uWorld.xy) - uOrigin.xz;
    vec3 rel = vec3(xz.x, h - uOrigin.y, xz.y);
    vNormal   = n;
    vColor    = vec3(1.0);
    // over the SQUARE of the world's longer side (uWorld.z is a tile's size): see heLsSide in the fragment's weight functions
    vUV       = (xz + uOrigin.xz) / (uWorld.z * max(uHeightInfo.y, uHeightInfo.z));
    vWorldPos = rel;
    vWorldLo  = rel;   // already relative to the landscape's origin: nothing to split off
    vWorldHi  = vec3(0.0);
    // HE_LS_CLIP_CAMERA_RELATIVE: uViewProj takes the position relative to the camera (the backend folded uCameraRel.xyz into
    // it, in double). The product of the origin-relative position cancels numbers of the size of the camera's distance from
    // the origin; the picture survives that, the depth does not: it lives in the small difference of z and w (2 * near), and
    // a rounding of millimetres there is metres of depth. 50 km out, the deferred resolve read the ground's position metres
    // off and the ground shadowed itself in bands along its triangles (Catania, 30.11.).
#ifdef HE_LS_CLIP_CAMERA_RELATIVE
    gl_Position = uViewProj * vec4(rel - uCameraRel.xyz, 1.0);
#else
    gl_Position = uViewProj * vec4(rel, 1.0);
#endif
}
)";

// What replaces heLandscapeWeights in a material's fragment. The material reads its weights as ONE image, the pages (four layers each)
// side by side, over uv 0..1; this answers the same three calls from the tile atlas. A texel of the virtual image is a weight texel of a
// tile: through the slot table to the tile's slice, or, where the tile is not in the atlas, the coarse world's texel over the same
// ground. Only texelFetch: no sampler is spent (the Metal stage has none left), the bilinear weights are made here.
constexpr const char* kLandscapeMaterialFragmentHead = R"(layout(set = 0, binding = 51) uniform usampler2D     heLsSlotTable;
layout(set = 0, binding = 52) uniform sampler2DArray heLsTileWeights0;
layout(set = 0, binding = 53) uniform sampler2DArray heLsTileWeights1;
layout(set = 0, binding = 54) uniform sampler2DArray heLsTileWeights2;
layout(set = 0, binding = 55) uniform sampler2D      heLsCoarseWeights0;
layout(set = 0, binding = 56) uniform sampler2D      heLsCoarseWeights1;
layout(set = 0, binding = 57) uniform sampler2D      heLsCoarseWeights2;
// The virtual image is SQUARE whatever the world's shape: a material takes its page count from the image's aspect (width / height),
// so three pages have to be exactly three times as wide as high. Its side is the longer side of the world (the window), in tiles;
// vUV (the vertex stage) is the position over that square, and the texels beyond the shorter side are never asked for.
int   heLsSide() { return int(max(uHeightInfo.y, uHeightInfo.z)); }
ivec2 heLsRealSize() { return ivec2(int(uHeightInfo.y), int(uHeightInfo.z)) * uTile.y; }
ivec2 heLsPageSize() { return ivec2(heLsSide() * uTile.y); }
ivec2 heLsWeightSize() { ivec2 s = heLsPageSize(); return ivec2(s.x * 3, s.y); }
// The fragment's own tile and its atlas slot, looked up ONCE a fragment: every weight read of a fragment lies in that tile, but for
// the texels right on its border. (A material reads its weights six to ten times; a slot-table fetch for each texel of each read
// was most of what the ground cost.)
ivec2 heLsTile = ivec2(0);
uint  heLsSlot = 65535u;
bool  heLsFound = false;
void heLsFind()
{
    if (heLsFound) return;
    ivec2 tiles = ivec2(int(uHeightInfo.y), int(uHeightInfo.z));
    heLsTile = clamp(ivec2(vUV * float(heLsSide())), ivec2(0), tiles - ivec2(1));
    int mask = int(uHeightInfo.w) - 1;
    heLsSlot = texelFetch(heLsSlotTable, ivec2(heLsTile.x & mask, heLsTile.y & mask), 0).r;
    // The table is toroidal: in a world wider than it, a tile half a window or more from the camera is not in the atlas (see kLandscapeFS).
    ivec2 away = abs(heLsTile - ivec2(floor((uCameraRel.xz + uOrigin.xz) / uWorld.z)));
    if (max(uHeightInfo.y, uHeightInfo.z) > uHeightInfo.w && max(away.x, away.y) >= int(uHeightInfo.w) / 2) heLsSlot = 65535u;
    heLsFound = true;
}
vec4 heLsTexel(int page, ivec2 p)
{
    ivec2 size = heLsRealSize();   // the world's own texels: a tile beyond them does not exist (its slot would be another tile's)
    p = clamp(p, ivec2(0), size - ivec2(1));
    ivec2 tile = p / uTile.y;
    uint slot = heLsSlot;
    if (tile != heLsTile)   // a texel of the neighbour tile: its own slot
    {
        int mask = int(uHeightInfo.w) - 1;
        slot = texelFetch(heLsSlotTable, ivec2(tile.x & mask, tile.y & mask), 0).r;
    }
    if (slot == 65535u)
    {
        ivec2 cs = textureSize(heLsCoarseWeights0, 0);
        ivec2 c = clamp(ivec2((vec2(p) + 0.5) / vec2(size) * vec2(cs)), ivec2(0), cs - ivec2(1));
        // if / return, not ?: — a conditional expression reads all three images and keeps one
        if (page == 0) return texelFetch(heLsCoarseWeights0, c, 0);
        if (page == 1) return texelFetch(heLsCoarseWeights1, c, 0);
        return texelFetch(heLsCoarseWeights2, c, 0);
    }
    ivec3 at = ivec3(p - tile * uTile.y, int(slot));
    if (page == 0) return texelFetch(heLsTileWeights0, at, 0);
    if (page == 1) return texelFetch(heLsTileWeights1, at, 0);
    return texelFetch(heLsTileWeights2, at, 0);
}
vec4 heLsWeight(vec2 uv)
{
    float fx = clamp(uv.x, 0.0, 1.0) * 3.0;
    int page = min(int(fx), 2);
    vec2 puv = vec2(fx - float(page), uv.y);   // 0..1 over the window, in this page
    vec2 q = puv * vec2(heLsPageSize()) - 0.5;
    ivec2 i = ivec2(floor(q));
    vec2 f = q - vec2(i);
    heLsFind();
#ifdef HE_LS_FILTERED
    // One filtered read where the four texels are the fragment's tile's own (all but a texel's width along its border), or the
    // coarse world's where the tile is not in the atlas. Level 0 of a tile sits in the corner of its layer.
    if (heLsSlot == 65535u)
    {
        // the coarse image covers the world, not the square
        vec2 cuv = clamp(puv * vec2(heLsPageSize()) / vec2(heLsRealSize()), vec2(0.0), vec2(1.0));
        if (page == 0) return textureLod(heLsCoarseWeights0, cuv, 0.0);
        if (page == 1) return textureLod(heLsCoarseWeights1, cuv, 0.0);
        return textureLod(heLsCoarseWeights2, cuv, 0.0);
    }
    ivec2 t0 = heLsTile * uTile.y;
    if (i.x >= t0.x && i.y >= t0.y && i.x + 1 < t0.x + uTile.y && i.y + 1 < t0.y + uTile.y)
    {
        vec3 at = vec3((q + 0.5 - vec2(t0)) / vec2(textureSize(heLsTileWeights0, 0).xy), float(heLsSlot));
        if (page == 0) return textureLod(heLsTileWeights0, at, 0.0);
        if (page == 1) return textureLod(heLsTileWeights1, at, 0.0);
        return textureLod(heLsTileWeights2, at, 0.0);
    }
#endif
    return mix(mix(heLsTexel(page, i), heLsTexel(page, i + ivec2(1, 0)), f.x),
               mix(heLsTexel(page, i + ivec2(0, 1)), heLsTexel(page, i + ivec2(1, 1)), f.x), f.y);
}
vec4 heLsWeightLod(vec2 uv, float lod) { return heLsWeight(uv); }
// A material also reads its weights ONCE in the form for a single page (implicit level of detail, uv over one page) and keeps
// that only where the image has one page. Here it always has three, so the value is never used: nothing is read for it. (Read
// like the others it was the most expensive read of the fragment: its uv, taken as one over three pages, lands in another tile.)
vec4 heLsWeightOnePage(vec2 uv) { return vec4(0.0); }
#ifdef HE_LS_FAR
// The baked far image (HorizonScene/LandscapeFarMap.h), over the render window: rgb = what the layer blend comes to, a = AO. A tile
// that is not in the atlas (beyond it, or still streaming) is drawn from it alone, as the fixed blend does: without it such a fragment
// evaluated the whole material over the coarse weights, the cost of the far ground from high up (topic 355, step 4). uTile.w = 1: the
// world has one (the backend's landscape class sets it with the image). Metal and D3D11/D3D12 (the slot: the MSL / HLSL pins).
layout(set = 0, binding = 62) uniform sampler2D heLsFarImage;
#ifdef HE_LS_FAR_FETCH
// Vulkan: the image has no sampler, like the nine before it (the fragment stage is at the device's sampler limit where that is
// sixteen), so the linear read through its mips is done by hand: four fetches on each of two levels, clamped at the edge.
vec4 heLsFarTap(vec2 uv, int lod)
{
    ivec2 sz = textureSize(heLsFarImage, lod), hi = sz - 1;
    vec2 p = uv * vec2(sz) - 0.5;
    ivec2 i = ivec2(floor(p));
    vec2 f = p - vec2(i);
    return mix(mix(texelFetch(heLsFarImage, clamp(i, ivec2(0), hi), lod), texelFetch(heLsFarImage, clamp(i + ivec2(1, 0), ivec2(0), hi), lod), f.x),
               mix(texelFetch(heLsFarImage, clamp(i + ivec2(0, 1), ivec2(0), hi), lod), texelFetch(heLsFarImage, clamp(i + ivec2(1, 1), ivec2(0), hi), lod), f.x), f.y);
}
vec4 heLsFarRead(vec2 uv, vec2 dx, vec2 dy)
{
    vec2 sz = vec2(textureSize(heLsFarImage, 0));
    int last = textureQueryLevels(heLsFarImage) - 1;
    float lod = clamp(0.5 * log2(max(max(dot(dx * sz, dx * sz), dot(dy * sz, dy * sz)), 1e-12)), 0.0, float(last));
    int l0 = int(lod);
    return mix(heLsFarTap(uv, l0), heLsFarTap(uv, min(l0 + 1, last)), lod - float(l0));
}
#else
#define heLsFarRead(uv, dx, dy) textureGrad(heLsFarImage, uv, dx, dy)
#endif
bool heLsFar(out vec4 c)
{
    c = vec4(0.0);
    // The gradients before the branch on the slot: the quads along the atlas's edge diverge there, and an implicit one inside it is
    // undefined (it showed as a bright line on the tile steps of that edge).
    vec2 fuv = vUV * float(heLsSide()) / vec2(uHeightInfo.y, uHeightInfo.z);
    vec2 fdx = dFdx(fuv), fdy = dFdy(fuv);
    heLsFind();
    if (heLsSlot != 65535u || uTile.w == 0) return false;
    c = heLsFarRead(fuv, fdx, fdy);
    return true;
}
#endif
)";

void replaceAll(std::string& s, std::string_view from, std::string_view to)
{
    for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
}
} // namespace

namespace
{
// The landscape's images as textures WITHOUT a sampler (Vulkan GLSL: texelFetch and textureSize take a texture type directly).
// They are only ever fetched, and a combined sampler each would count against the device's samplers per stage: a material's
// fragment is at that limit already where the limit is Metal's sixteen (MoltenVK).
std::string landscapeSeparateImages(std::string head)
{
    replaceAll(head, "uniform usampler2DArray ", "uniform utexture2DArray ");
    replaceAll(head, "uniform usampler2D ", "uniform utexture2D ");
    replaceAll(head, "uniform sampler2DArray ", "uniform texture2DArray ");
    replaceAll(head, "uniform sampler2D ", "uniform texture2D ");
    return head;
}
} // namespace

std::string MaterialShaderLibrary::landscapeVertexSource(bool vulkan, bool metal)
{
    const std::string_view vs = HE::glsl::kLandscapeVS, marker = "//#LANDSCAPE_BODY#";
    const size_t at = vs.find(marker), mainAt = vs.find("void main()");
    if (at == std::string_view::npos || mainAt == std::string_view::npos || mainAt < at) return {};
    // the height functions of the landscape's own vertex stage, as they are
    // The sampler-less images are Vulkan's; Metal's landscape hands a camera-relative matrix.
    return std::string("#version 450\n") + (vulkan ? "#extension GL_EXT_samplerless_texture_functions : require\n" : "")
         + (metal ? "#define HE_LS_CLIP_CAMERA_RELATIVE 1\n" : "")
         + kLandscapeGlobalsBlock + (vulkan ? kLandscapePatchAttributes : metal ? kLandscapePatchInstances : kLandscapePatchBlock)
         + (vulkan ? landscapeSeparateImages(kLandscapeMaterialVertexHead) : std::string(kLandscapeMaterialVertexHead))
         + std::string(vs.substr(at + marker.size(), mainAt - at - marker.size())) + kLandscapeMaterialVertexMain;
}

std::string MaterialShaderLibrary::landscapeFragmentSource(const std::string& glsl, bool separateImages, bool filtered, bool farImage)
{
    std::string s = glsl;
    // The block goes behind the varyings (the first use of the weights is in main); a material that reads no weights gets the block
    // alone, for the edge test below.
    const std::string_view decl = "layout(set = 0, binding = 14) uniform sampler2D heLandscapeWeights;\n";
    const std::string head = std::string(kLandscapeGlobalsBlock)
                           + (separateImages ? landscapeSeparateImages(kLandscapeMaterialFragmentHead) : std::string(kLandscapeMaterialFragmentHead));
    if (const size_t at = s.find(decl); at != std::string::npos) s.replace(at, decl.size(), head);
    else if (const size_t mainAt = s.find("void main() {"); mainAt != std::string::npos) s.insert(mainAt, head);
    else return {};
    replaceAll(s, "textureSize(heLandscapeWeights, 0)", "heLsWeightSize()");
    replaceAll(s, "textureLod(heLandscapeWeights, ", "heLsWeightLod(");
    replaceAll(s, "texture(heLandscapeWeights, ", "heLsWeightOnePage(");
    if (s.find("heLandscapeWeights") != std::string::npos) return {};   // a read this does not know: refuse, the caller keeps the landscape's own shader
    // (Nothing is discarded beyond the world's edge here: the vertex stage pulls those vertices onto the edge, landscapeVertexSource.)
    if (separateImages || filtered)
    {
        const size_t vpos = s.find("#version");
        const size_t eol  = vpos == std::string::npos ? std::string::npos : s.find('\n', vpos);
        if (eol == std::string::npos) return {};
        // texelFetch on a texture without a sampler; or the weight pages read with a linear sampler (HE_LS_FILTERED, never both:
        // a texture without a sampler cannot be filtered)
        s.insert(eol + 1, separateImages ? "#extension GL_EXT_samplerless_texture_functions : require\n" : "#define HE_LS_FILTERED 1\n");
    }
    // The far image (HE_LS_FAR, heLsFar): a fragment whose tile is not in the atlas writes the image's colour, lit like the ground
    // (the geometric normal, rough, not metallic), and returns before the graph. Only into the two variants the ground is drawn with:
    // the lit forward one and the G-buffer one; anything else (a page of the virtual texture) keeps the material whole.
    if (farImage)
    {
        const bool gbuffer = s.find("oGB0 =") != std::string::npos && s.find("heOctEncode(") != std::string::npos;
        const bool forward = !gbuffer && s.find("oColor =") != std::string::npos && s.find("heLitP(") != std::string::npos
                          && s.find("heApplyFog(") != std::string::npos;
        const std::string_view mainOpen = "void main() {\n";
        const size_t mainAt = s.find(mainOpen);
        const size_t vpos = s.find("#version");
        const size_t eol  = vpos == std::string::npos ? std::string::npos : s.find('\n', vpos);
        if ((gbuffer || forward) && mainAt != std::string::npos && eol != std::string::npos && eol < mainAt)
        {
            // The weather's snow, colour only: the image holds the painted layers and the height snow as baked, the Snow Cover of the
            // weather is live. MF_WeatherSnow without the relief's height bias (32 m texels have none to speak of), laid over the image
            // like the material lays it over the ground (a + b - ab), in the material's own Snow Color and Snow Max Slope, and like
            // there only on the automatic share of the ground (layer 0, "Auto": the R of weight page 0; a painted layer stays as
            // painted). Only for a material that has both and reads the weather (the auto landscape); any other draws the image alone.
            const auto paramExpr = [&s](const char* name) -> std::string {
                const size_t at = s.find(std::string("; // param: ") + name + "\n");
                if (at == std::string::npos) return {};
                const size_t line = s.rfind('\n', at);
                const size_t eq = s.find(" = ", line == std::string::npos ? 0 : line);
                return eq == std::string::npos || eq > at ? std::string() : s.substr(eq + 3, at - eq - 3);
            };
            const std::string col = paramExpr(kAutoLandscapeParamSnowColor), maxSlope = paramExpr(kAutoLandscapeParamSnowMaxSlope);
            const std::string snow = (col.empty() || maxSlope.empty() || s.find("heLight.weather") == std::string::npos) ? std::string()
                : "heFar.rgb = mix(heFar.rgb, " + col + ", smoothstep(0.0, 0.3, clamp(heLight.weather.w, 0.0, 1.0)) * (1.0 - smoothstep("
                  + maxSlope + ", " + maxSlope + " + 0.1, 1.0 - normalize(vNormal).y)) * heLsWeight(vec2(vUV.x / 3.0, vUV.y)).r); ";
            // The season (Thema 330 step 6), like the weather: the image is baked in summer (RvtLandscape::renderTileGroundImage)
            // and the ground share of it (the automatic share, not rock) takes the season's ground colour against summer's, a
            // factor the extractor works out from the material's season blocks (SetLandscapeSeasonGroundTint) and packs into
            // heLight.weather2.z: three log2 ratios, 7 bits each, in the mantissa; 0 = as baked. Before the snow, which lies on
            // top. For the auto landscape (the one with the snow above); whether it follows the season is the extractor's call
            // (weather2.z stays 0 otherwise). The rock rule (Rock Slope / Blend) comes from weather2.w, not from the shader's
            // parameters: with RVT the ground drawn here only samples the pages and has neither the rule nor the Season node.
            // The painted layers of weight page 0 follow too: Grass (G) reads the same role as the automatic ground, so the same
            // factor; Dirt (B) is tinted in every group with seasons (autoLandscapeSeasonLayout), kAutoLandscapeSeasonTint by
            // MF_Season's weights from weather2.y (summer is white). Rock stays; Path (page 1) is Dirt pulled to its tone, left as baked.
            std::string dirtTint;
            for (int k = 0; k < kAutoLandscapeSeasonCount; ++k)
            {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "%sheSw[%d] * vec3(%.3f, %.3f, %.3f)", k ? " + " : "", k,
                              kAutoLandscapeSeasonTint[k][0], kAutoLandscapeSeasonTint[k][1], kAutoLandscapeSeasonTint[k][2]);
                dirtTint += buf;
            }
            const std::string season = snow.empty() ? std::string()
                : "if (heLight.weather2.z > 0.0) { uint heQ = floatBitsToUint(heLight.weather2.z); "
                  "vec3 heT = exp2(vec3(float((heQ >> 14u) & 127u), float((heQ >> 7u) & 127u), float(heQ & 127u)) * (6.0 / 127.0) - 3.0); "
                  "uint heR = floatBitsToUint(heLight.weather2.w); float heRs = float((heR >> 10u) & 1023u) / 1023.0; "
                  "vec4 heW = heLsWeight(vec2(vUV.x / 3.0, vUV.y)); "
                  "float heS = heLight.weather2.y > 0.0 ? mod(heLight.weather2.y - 1.0, 4.0) : 1.0; "
                  "vec4 heSw = abs(vec4(heS) - vec4(0.0, 1.0, 2.0, 3.0)); heSw = max(vec4(0.0), vec4(1.0) - min(heSw, vec4(4.0) - heSw)); "
                  // the height snow baked into the image is the material's Snow Color and stays as it is
                  "float heK = smoothstep(0.03, 0.15, distance(heFar.rgb, " + col + ")); "
                  "float heG = ((1.0 - smoothstep(heRs, heRs + max(float(heR & 1023u) / 1023.0, 1e-3), 1.0 - normalize(vNormal).y)) "
                  "* heW.r + heW.g) * heK; float heD = heW.b * heK; "
                  "heFar.rgb *= vec3(1.0 - heG - heD) + heT * heG + (" + dirtTint + ") * heD; } ";
            const std::string body = gbuffer
                ? "    { vec4 heFar; if (heLsFar(heFar)) { " + season + snow + "oGB0 = vec4(heFar.rgb, 0.0); "
                  "oGB1 = vec4(heOctEncode(normalize(vNormal)) * 0.5 + 0.5, 0.9, 0.5); oGB2 = vec4(0.0, 0.0, 0.0, heFar.a); "
                  "oGB3 = vec4(gl_FragCoord.z, 0.0, 0.0, 0.0); return; } }\n"
                : "    { vec4 heFar; if (heLsFar(heFar)) { " + season + snow + "oColor = vec4(heApplyFog(heLitP(heFar.rgb, normalize(vNormal), 0.0, 0.9, "
                  "vWorldPos, 0.5, heFar.a), vWorldPos), 1.0); return; } }\n";
            s.insert(mainAt + mainOpen.size(), body);
            s.insert(eol + 1, separateImages ? "#define HE_LS_FAR 1\n#define HE_LS_FAR_FETCH 1\n" : "#define HE_LS_FAR 1\n");
        }
    }
    return s;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::landscapeVertex(Backend backend)
{
    const int key = static_cast<int>(backend) + 0x200;
    if (auto it = m_uiVertCache.find(key); it != m_uiVertCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    // Metal's landscape hands a camera-relative matrix (MetalLandscape::encode); the other backends the origin-relative one.
    const std::string src = landscapeVertexSource(/*vulkan=*/backend == Backend::SpirV, /*metal=*/backend == Backend::Metal);
    if (src.empty()) out.log = "landscapeVertex: kLandscapeVS has no body marker";
    else if (backend == Backend::Metal)
    {
        // Where MetalLandscape binds them for kLandscapeMSL: buffers 20/21, textures 20 heights, 21 slot table, 22 coarse heights.
        // The three images are read with texelFetch alone, so they take inline samplers and no sampler slot.
        MslOptions opts;
        opts.constexprLinearSamplers = { { 0u, 59u }, { 0u, 51u }, { 0u, 60u } };
        out = toCompiled(compileMslPinned(src, Stage::Vertex,
            { { Stage::Vertex, 0, 50, 20 }, { Stage::Vertex, 0, 58, 21 },
              { Stage::Vertex, 0, 59, 20 }, { Stage::Vertex, 0, 51, 21 }, { Stage::Vertex, 0, 60, 22 } }, opts));
    }
    else if (backend == Backend::HLSL)
    {
        // D3D11 / D3D12: LsGlobals and LsPatch where the landscape classes bind theirs (b12, b13: SM 5.0 has b0..b13), the three
        // height images at the head of the landscape's own range (kHlslLandscapeFirstSrv). Read with texelFetch alone: the
        // SamplerStates SPIRV-Cross declares for them are dead and go on s0 (unpinned they would be s51 and up, which FXC refuses).
        out = toCompiled(compileHlslPinned(src, Stage::Vertex,
            { { Stage::Vertex, 0, 50, kHlslLandscapeGlobalsReg }, { Stage::Vertex, 0, 58, kHlslLandscapeGlobalsReg + 1 },
              { Stage::Vertex, 0, 59, kHlslLandscapeFirstSrv, 0 }, { Stage::Vertex, 0, 51, kHlslLandscapeFirstSrv + 1, 0 },
              { Stage::Vertex, 0, 60, kHlslLandscapeFirstSrv + 2, 0 } }));
    }
    else
        out = toCompiled(compile(src, Stage::Vertex, toTarget(backend)));
    return m_uiVertCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::landscapeFragment(
    uint64_t sourceHash, const std::string& glsl, Backend backend, bool clustered)
{
    return fragmentVariant(sourceHash, glsl, backend, clustered, /*landscape=*/true);
}

namespace
{
// ─── Deferred lighting resolve ───────────────────────────────────────────────
// Fullscreen fragment that reconstructs the surface from the G-buffer and calls
// the SAME heLitP / heApplyFog the material fragments use — the preamble is
// injected by injectPreamble like for every material, so there is exactly ONE
// shading implementation per backend and the two paths cannot drift apart
// (docs/deferred-renderer-plan.md §4.2/§8).
//
// uv comes from gl_FragCoord / heLight.giParams.xy (the viewport, already part
// of the lighting ABI); world position from the sampled depth via HeResolve.
// Backend clip conventions (uv origin, NDC z range) are folded into
// HeResolve.depthParams by the fill site, so this canonical GLSL stays
// convention-free — same trick as csmVP/localShadowVP.
// Assembled by buildDeferredResolveSource below — one text for four variants
// ({sampled, tile} × {8-light, clustered}), so the shared math can never drift
// between them.
std::string buildDeferredResolveSource(bool tile, bool clustered)
{
    std::string src = std::string("#version 450\n") + kFarDepthGlsl;
    src.reserve(8192); // measured final size up to ~8 KB for the clustered variant
    // Output: attachment 0 (own pass) or attachment 4 (single pass, behind the
    // four G-buffer attachments).
    src += tile ? "layout(location = 4) out vec4 oColor;\n"
                : "layout(location = 0) out vec4 oColor;\n";
    if (tile)
        src +=
            "layout(input_attachment_index = 0, set = 0, binding = 19) uniform subpassInput heGB0;\n"
            "layout(input_attachment_index = 1, set = 0, binding = 20) uniform subpassInput heGB1;\n"
            "layout(input_attachment_index = 2, set = 0, binding = 21) uniform subpassInput heGB2;\n"
            "layout(input_attachment_index = 3, set = 0, binding = 22) uniform subpassInput heGBDepth;\n";
    else
        src +=
            "layout(set = 0, binding = 19) uniform sampler2D heGB0;     // rgb BaseColor, a Metallic\n"
            "layout(set = 0, binding = 20) uniform sampler2D heGB1;     // rg oct normal, b Roughness, a Specular\n"
            "layout(set = 0, binding = 21) uniform sampler2D heGB2;     // rgb Emissive (HDR), a Material-AO\n"
            "layout(set = 0, binding = 22) uniform sampler2D heGBDepth; // scene depth (world-pos reconstruction)\n";
    src += R"(layout(std140, set = 0, binding = 23) uniform HeResolve {
    mat4 invViewProj;
    vec4 depthParams;   // x = uv→NDC y sign, y/z = NDC-z scale/bias, w = debug view
    vec4 clusterParams; // x/y/z = cluster grid dims, w = gridZ / log(far/near)
    vec4 clusterCamFwd; // xyz = camera forward (view-z), w = cluster near plane
    vec4 camOrigin;     // xyz = added to the reconstructed position (0, or the camera when invViewProj is camera-relative)
} heResolve;
// Inverse of the preamble's heOctEncode (signed octahedral, Meyer et al. 2010).
// Lives here rather than in the preamble so the drift-guarded preamble blocks
// stay byte-identical to the backends' copies.
vec3 heOctDecode(vec2 f) {
    vec3 n = vec3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}
)";
    // SYNC: heClusterShadow and heClusterLighting's per-light loop below have a
    // forward twin in kLightingPreamble (heFwdClusterShadow/heFwdClusterLights,
    // HE_CLUSTERED). The twin samples with textureLod (FXC, see there); the
    // drift guard in test_material_graph.cpp compares the two modulo that.
    if (clustered)
        src += R"(// ── Clustered lighting (plan P7) ─────────────────────────────────────────────
// All point/spot lights live in per-cluster lists; heLight's window carries
// ONLY directional lights in this variant. 4 vec4 per light: posType, dirSpot,
// colorIntensity (w = intensity), params (x = range, y = atlas layer + 1).
layout(std430, set = 0, binding = 24) readonly buffer HeClusterLights { vec4 clLights[]; };
layout(std430, set = 0, binding = 25) readonly buffer HeClusterGrid   { uvec2 clGrid[]; };
layout(std430, set = 0, binding = 26) readonly buffer HeClusterIdx    { uint clIdx[]; };
// Local (point/spot) atlas shadow with EXPLICIT light data — line-for-line the
// preamble's heLocalShadowFactor, which indexes the 8-light window instead.
float heClusterShadow(vec4 posType, vec4 params, vec3 worldPos, vec3 n) {
    int base = int(params.y) - 1; // stored as layer+1; 0 = none
    if (base < 0) return 1.0;
    int layer = base;
    if (int(posType.w) == 1) { // point: major-axis cube-face pick
        vec3 d = worldPos - posType.xyz;
        vec3 a = abs(d);
        int face;
        if      (a.x >= a.y && a.x >= a.z) face = (d.x > 0.0) ? 0 : 1;
        else if (a.y >= a.z)               face = (d.y > 0.0) ? 2 : 3;
        else                               face = (d.z > 0.0) ? 4 : 5;
        layer = base + face;
    }
    vec3  toL = normalize(posType.xyz - worldPos);
    float ndl = clamp(dot(n, toL), 0.0, 1.0);
    vec4 lp = heLight.localShadowVP[layer] * vec4(worldPos + n * 0.02, 1.0);
    if (lp.w <= 0.0) return 1.0;
    vec3 p  = lp.xyz / lp.w;
    vec2 suv = p.xy * 0.5 + 0.5;
    vec2 texel = 1.0 / vec2(textureSize(heLocalShadow, 0).xy);
    if (p.z > 1.0 || p.z < 0.0
        || any(lessThan(suv, texel)) || any(greaterThan(suv, vec2(1.0) - texel)))
        return 1.0;
    float bias = clamp(0.0015 * tan(acos(ndl)), 0.0006, 0.01);
    float vis = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            float cd = texture(heLocalShadow, vec3(suv + vec2(x, y) * texel, float(layer))).r;
            vis += (p.z - bias > cd) ? 0.0 : 1.0;
        }
    return vis / 9.0;
}
// Point/spot shading over this fragment's cluster list. The weather/material
// split and the per-light model mirror heLitP's loop body exactly — the
// clustered-off A/B is the guard. GI local ray masks are not applied to
// cluster lights (v1 limitation; the atlas shadow still is).
vec3 heClusterLighting(vec3 P, vec3 Nin, vec3 baseColor, float metallic,
                       float roughness, float specular, vec2 uv) {
    vec3 n = normalize(Nin);
    vec3 V = normalize(heLight.camPos.xyz - P);
    float snowMask = smoothstep(0.25, 0.75, clamp(n.y, 0.0, 1.0))
                   * clamp(heLight.weather.y, 0.0, 1.0);
    float wet      = clamp(heLight.weather.x, 0.0, 1.0) * (1.0 - snowMask);
    vec3 bc = mix(baseColor, vec3(0.90, 0.93, 0.97), snowMask);
    bc *= (1.0 - 0.30 * wet);
    float rough = clamp(roughness, 0.0, 1.0);
    rough = mix(rough, 0.08, wet);
    rough = mix(rough, 0.85, snowMask);
    float metal = clamp(metallic, 0.0, 1.0);
    float f0    = 0.08 * clamp(specular, 0.0, 1.0);
    vec3  diffuseColor = bc * (1.0 - metal);
    vec3  specColor    = mix(vec3(f0), bc, metal);
    specColor          = mix(specColor, vec3(0.08), wet);
    float shininess    = mix(128.0, 8.0, rough);
    float specScale    = mix(0.5, 0.03, rough) + 0.25 * wet;

    float nearZ = max(heResolve.clusterCamFwd.w, 1e-4);
    float viewZ = max(dot(P - heLight.camPos.xyz, heResolve.clusterCamFwd.xyz), nearZ);
    int gx = int(heResolve.clusterParams.x);
    int gy = int(heResolve.clusterParams.y);
    int gz = int(heResolve.clusterParams.z);
    if (gx <= 0 || gy <= 0 || gz <= 0) return vec3(0.0);
    int cz = clamp(int(log(viewZ / nearZ) * heResolve.clusterParams.w), 0, gz - 1);
    int cx = clamp(int(uv.x * float(gx)), 0, gx - 1);
    int cy = clamp(int(uv.y * float(gy)), 0, gy - 1);
    uvec2 cell = clGrid[(cz * gy + cy) * gx + cx];
    vec3 result = vec3(0.0);
    for (uint k = 0u; k < cell.y; ++k) {
        uint li = clIdx[cell.x + k] * 4u;
        vec4 posType = clLights[li + 0u];
        vec4 dirSpot = clLights[li + 1u];
        vec4 colInt  = clLights[li + 2u];
        vec4 params  = clLights[li + 3u];
        vec3  d    = posType.xyz - P;
        float dist = max(length(d), 1e-4);
        vec3  L = d / dist;
        float range = max(params.x, 1e-4);
        float atten = clamp(1.0 - dist / range, 0.0, 1.0);
        atten *= atten;
        if (posType.w > 1.5) { // spot cone
            float c       = dot(-L, normalize(dirSpot.xyz));
            float cosCone = dirSpot.w;
            atten *= smoothstep(cosCone, mix(cosCone, 1.0, 0.2), c);
        }
        if (atten <= 0.0) continue;
        float sh = heClusterShadow(posType, params, P, n);
        // Ray-traced GI local mask: params.z carries this light's channel + 1
        // (assigned by the CPU scatter with heLitP's exact first-4-of-window
        // scan), min()-combined with the atlas shadow like heLitP's loop.
        if (heLight.giParams.z > 0.5) {
            int ch = int(params.z) - 1;
            if (ch >= 0) {
                vec4 lm = texture(heGILocal, uv);
                sh = min(sh, lm[ch]);
            }
        }
        float ndl  = max(dot(n, L), 0.0);
        vec3  H    = normalize(L + V);
        float spec = pow(max(dot(n, H), 0.0), shininess) * specScale;
        result += (diffuseColor * ndl + specColor * spec) * colInt.rgb * colInt.a * atten * sh;
    }
    return result;
}
)";
    src += "void main() {\n"
           "    vec2 uv = gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0));\n";
    if (tile)
        src += "    float d = subpassLoad(heGBDepth).r;\n"
               "    if (HE_IS_FAR(d)) discard;                      // background → the sky pass fills it\n"
               "    vec4 g0 = subpassLoad(heGB0);\n"
               "    vec4 g1 = subpassLoad(heGB1);\n"
               "    vec4 g2 = subpassLoad(heGB2);\n";
    else
        src += "    float d = texture(heGBDepth, uv).r;\n"
               "    if (HE_IS_FAR(d)) discard;                      // background → the sky pass fills it\n"
               "    vec4 g0 = texture(heGB0, uv);\n"
               "    vec4 g1 = texture(heGB1, uv);\n"
               "    vec4 g2 = texture(heGB2, uv);\n";
    src += R"(    vec4 clip = vec4(uv.x * 2.0 - 1.0,
                     (uv.y * 2.0 - 1.0) * heResolve.depthParams.x,
                     d * heResolve.depthParams.y + heResolve.depthParams.z, 1.0);
    vec4 wp = heResolve.invViewProj * clip;
    vec3 P  = wp.xyz / max(wp.w, 1e-8) + heResolve.camOrigin.xyz;
    vec3 N  = heOctDecode(g1.rg * 2.0 - 1.0);
    int dbg = int(heResolve.depthParams.w);
    if (dbg == 1) { oColor = vec4(g0.rgb, 1.0); return; }               // BaseColor
    if (dbg == 2) { oColor = vec4(N * 0.5 + 0.5, 1.0); return; }        // Normal
    if (dbg == 3) { oColor = vec4(g1.b, g1.a, g0.a, 1.0); return; }     // Rough/Spec/Metal
    if (dbg == 4) { oColor = vec4(g2.rgb, 1.0); return; }               // Emissive
    vec3 lit = heLitP(g0.rgb, N, g0.a, g1.b, P, g1.a, g2.a);
)";
    if (clustered)
        src += "    lit += heClusterLighting(P, N, g0.rgb, g0.a, g1.b, g1.a, uv);\n";
    src += "    oColor = vec4(heApplyFog(lit + g2.rgb, P), 1.0);\n"
           "}\n";
    return src;
}

// The clustered resolve for FXC (HLSL) and SPIR-V (Thema 150): the two samples
// inside the per-light loop become explicit-LOD, exactly the forward twin's
// spelling (heFwdClusterShadow / heFwdClusterLights). FXC rejects a gradient
// sample in a loop whose trip count is per pixel (X3570 → X4014), which
// stopped the whole clustered resolve on D3D11 (measured 2026-10-08 on the
// RTX 4070). The atlas and the GI mask have one mip, so LOD 0 is the same
// texel. Applied to the BUILT text, not to the literal above: Metal keeps its
// byte-identical source, and the drift guard in test_culling.cpp (which
// normalises the forward twin back to texture()) keeps comparing the literal.
std::string explicitLodClusterSamples(std::string src)
{
    const std::pair<const char*, const char*> swaps[] = {
        { "texture(heLocalShadow, vec3(suv + vec2(x, y) * texel, float(layer))).r",
          "textureLod(heLocalShadow, vec3(suv + vec2(x, y) * texel, float(layer)), 0.0).r" },
        { "texture(heGILocal, uv)", "textureLod(heGILocal, uv, 0.0)" },
    };
    for (const auto& [from, to] : swaps)
    {
        const size_t fromLen = std::strlen(from);
        const size_t toLen = std::strlen(to);
        for (size_t p = src.find(from); p != std::string::npos; p = src.find(from, p + toLen))
            src.replace(p, fromLen, to);
    }
    return src;
}

// Fullscreen triangle with NO varyings — the resolve fragment reads gl_FragCoord,
// so nothing needs to cross the stage boundary.
constexpr const char* kFullscreenVS = R"(#version 450
void main() {
    float x = float((gl_VertexIndex & 1) << 2) - 1.0;
    float y = float((gl_VertexIndex & 2) << 1) - 1.0;
    gl_Position = vec4(x, y, 0.0, 1.0);
}
)";
} // namespace

namespace
{
// MSL options shared by every pipeline that injects kLightingPreamble: the
// cloud-shadow map (binding 33) samples through an INLINE constexpr sampler so
// it consumes a texture slot (16) but no sampler slot — the material fragment
// stage is exactly AT Metal's 16-sampler cap, and a 17th sampler argument would
// fail the whole pipeline build. Harmless for sources that never reference the
// sampler (the remap is a no-op then).
he::shaderc::MslOptions kMaterialMslOptions()
{
    he::shaderc::MslOptions opts;
    opts.constexprLinearSamplers = { { 0u, 33u }, { 0u, 34u },  // cloud shadow, froxel fog volume
                                      { 0u, 40u }, { 0u, 41u }, { 0u, 42u }, { 0u, 43u }, { 0u, 44u }, { 0u, 45u }, { 0u, 46u } };
    return opts;
}

// Shared compile for the four resolve variants. Metal pins: everything the
// preamble binds on its scene-pass slots, HeResolve on fragment buffer 3, the
// G-buffer as texture slots 0..3 (sampled variant only — the tile variant
// framebuffer-fetches [[color(0..3)]] and consumes no samplers), and the
// clustered SSBOs on fragment buffers 4/5/6. Total samplers stay well inside
// Metal's 16.
MaterialShaderLibrary::Compiled compileResolveVariant(
    const std::string& injected, MaterialShaderLibrary::Backend backend,
    bool tile, bool clustered)
{
    using namespace he::shaderc;
    using Backend = MaterialShaderLibrary::Backend;
    if (backend == Backend::HLSL)
    {
        // D3D11/D3D12 (Thema 150). Unpinned, SPIRV-Cross would put the G-buffer
        // and the preamble's 16..18/31..33 on s16+ and HeResolve on b23 — past
        // SM 5.0's 16 sampler / 14 constant-buffer registers, FXC rejects the
        // shader (X4509) and the renderer would silently stay forward. Same
        // registers as kHlslMaterialPins for the preamble (one bind code for
        // graph materials and the resolve), the resolve's own inputs per the
        // kHlslResolve* contract in the header. 15 sampler declarations, 14 of
        // them live (heAO's s0 is dead: texelFetch), all in s0..s15.
        if (tile) return {}; // framebuffer fetch is Apple-only
        using MSL = MaterialShaderLibrary;
        std::vector<HlslPin> pins;
        pins.reserve(20); // 17 fixed below + up to 3 clustered raw buffers
        pins.insert(pins.end(), {
            //        stage           set bind reg  sampler
            { Stage::Fragment, 0,  0,  0 },     // HeLighting      → b0
            { Stage::Fragment, 0, 10, 10 },     // heGIShadow      → t10/s10
            { Stage::Fragment, 0, 11, 11 },     // heGILocal       → t11/s11
            { Stage::Fragment, 0, 12, 12 },     // heCsm           → t12/s12
            { Stage::Fragment, 0, 13, 13 },     // heLocalShadow   → t13/s13
            { Stage::Fragment, 0, 15, 15 },     // heSkyEnv        → t15/s15
            { Stage::Fragment, 0, 16, 16,  0 }, // heAO            → t16/s0 (dead: texelFetch)
            { Stage::Fragment, 0, 17, 17,  1 }, // heGIIrradiance  → t17/s1
            { Stage::Fragment, 0, 18, 18,  3 }, // heGIVisibility  → t18/s3
            { Stage::Fragment, 0, 31, 31,  8 }, // heSSRFwd        → t31/s8
            { Stage::Fragment, 0, 32, 32,  9 }, // heGIReflFwd     → t32/s9
            { Stage::Fragment, 0, 33, 33, 14 }, // heCloudShadow   → t33/s14
            { Stage::Fragment, 0, 19, MSL::kHlslResolveGB0Reg,   MSL::kHlslResolveGB0Sampler },
            { Stage::Fragment, 0, 20, MSL::kHlslResolveGB1Reg,   MSL::kHlslResolveGB1Sampler },
            { Stage::Fragment, 0, 21, MSL::kHlslResolveGB2Reg,   MSL::kHlslResolveGB2Sampler },
            { Stage::Fragment, 0, 22, MSL::kHlslResolveDepthReg, MSL::kHlslResolveDepthSampler },
            { Stage::Fragment, 0, 23, MSL::kHlslResolveUboReg },  // HeResolve → b4
        });
        if (clustered)
        {
            // Raw ByteAddressBuffers, no sampler — the forward clustered
            // variant's t24..t26 (Thema 117), so D3D11 binds the same raw twins.
            pins.push_back({ Stage::Fragment, 0, 24, 24 });
            pins.push_back({ Stage::Fragment, 0, 25, 25 });
            pins.push_back({ Stage::Fragment, 0, 26, 26 });
        }
        return toCompiled(compileHlslPinned(reversedZFor(backend, injected), Stage::Fragment, pins));
    }
    if (backend == Backend::SpirV && clustered && !tile)
    {
        // Vulkan keeps the canonical bindings (no pin needed, Thema 150 §10.4);
        // the SSBOs 24..26 exist there as for the forward clustered variant.
        return toCompiled(compile(reversedZFor(backend, injected), Stage::Fragment, toTarget(backend)));
    }
    if (backend != Backend::Metal)
    {
        // GL keeps the sampled non-clustered resolve (no SSBOs in GL 4.1, no
        // framebuffer fetch); the tile variants are Metal-only, the clustered
        // one exists for Metal, HLSL and SPIR-V (above).
        if (tile || clustered) return {};
        return toCompiled(compile(reversedZFor(backend, injected), Stage::Fragment, toTarget(backend)));
    }
    std::vector<MslPin> pins;
    pins.reserve(20); // 13 fixed below + up to 4 G-buffer pins (!tile) + 3 clustered buffers
    pins.insert(pins.end(), {
        { Stage::Fragment, 0, 0, static_cast<uint32_t>(MaterialShaderLibrary::kMetalLightingBufferIndex) },
        { Stage::Fragment, 0, 23, 3 },    // HeResolve UBO → fragment buffer 3
        // GI screen-space masks on 5/8 and the forward reflection results on
        // 9/10 — the SAME slots fragment() pins and the scene-pass encoder
        // binds per frame (the two-pass resolve draw inherits those binds; it
        // only rebinds the G-buffer slots 0..3 itself). The 31/32 pins are
        // load-bearing even though the resolve discards the reflection term
        // (ssr.w zeroes ambSpec — the composite pass owns it): unpinned,
        // spirv-cross auto-assigns them from 0 and collides with the reserved
        // heGB0 pin — the whole pipeline then fails to build and the renderer
        // silently stays forward.
        { Stage::Fragment, 0, 10, 5 },    // GI sun mask (as in fragment())
        { Stage::Fragment, 0, 11, 8 },    // GI local mask
        { Stage::Fragment, 0, 31, 9 },    // forward SSR result
        { Stage::Fragment, 0, 32, 10 },   // forward GI reflection result
        { Stage::Fragment, 0, 12, 11 },   // CSM array
        { Stage::Fragment, 0, 13, 12 },   // local shadow atlas
        { Stage::Fragment, 0, 15, 14 },   // sky env cubemap
        { Stage::Fragment, 0, 16, 15 },   // screen-space AO
        { Stage::Fragment, 0, 17, 6 },    // DDGI irradiance atlas
        { Stage::Fragment, 0, 18, 7 },    // DDGI visibility atlas
        { Stage::Fragment, 0, 33, 16 },   // cloud-shadow map → texture 16 (constexpr sampler)
    });
    if (!tile)
    {
        pins.push_back({ Stage::Fragment, 0, 19, 0 }); // heGB0 → texture/sampler 0
        pins.push_back({ Stage::Fragment, 0, 20, 1 }); // heGB1 → 1
        pins.push_back({ Stage::Fragment, 0, 21, 2 }); // heGB2 → 2
        pins.push_back({ Stage::Fragment, 0, 22, 3 }); // heGBDepth → 3
    }
    if (clustered)
    {
        pins.push_back({ Stage::Fragment, 0, 24, 4 }); // light array → buffer 4
        pins.push_back({ Stage::Fragment, 0, 25, 5 }); // cluster grid → buffer 5
        pins.push_back({ Stage::Fragment, 0, 26, 6 }); // light index list → buffer 6
    }
    MslOptions opts = kMaterialMslOptions();
    opts.framebufferFetchSubpasses = tile;
    return toCompiled(compileMslPinned(withReversedZ(injected), Stage::Fragment, pins, opts));
}
} // namespace

namespace
{
// Shared cache-or-build step every deferredResolve*/ssr*/reflPrepass*/decal* variant
// follows: look the key up first, build only on a miss, and let the cache own the
// result. A free template, not a class member, so it needs no header change — `cache`
// is one of the class's private unordered_map<int, Compiled> members, passed by the
// caller, and `build` is invoked at most once, only on the miss path.
template <typename Build>
const MaterialShaderLibrary::Compiled& cachedCompile(std::unordered_map<int, MaterialShaderLibrary::Compiled>& cache,
                                                      int key, Build&& build)
{
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    return cache.emplace(key, build()).first->second;
}
} // namespace

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::deferredResolve(Backend backend)
{
    return cachedCompile(m_resolveCache, static_cast<int>(backend), [&]
    {
        return compileResolveVariant(
            injectPreamble(buildDeferredResolveSource(/*tile=*/false, /*clustered=*/false), false, backend == Backend::SpirV),
            backend, false, false);
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::deferredResolveClustered(Backend backend)
{
    return cachedCompile(m_resolveCache, static_cast<int>(backend) + 64, [&]
    {
        std::string src = buildDeferredResolveSource(/*tile=*/false, /*clustered=*/true);
        if (backend != Backend::Metal) src = explicitLodClusterSamples(std::move(src));
        return compileResolveVariant(injectPreamble(src, false, backend == Backend::SpirV), backend, false, true);
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::deferredResolveTile(Backend backend)
{
    return cachedCompile(m_resolveTileCache, static_cast<int>(backend), [&]
    {
        return compileResolveVariant(
            injectPreamble(buildDeferredResolveSource(/*tile=*/true, /*clustered=*/false), false, backend == Backend::SpirV),
            backend, true, false);
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::deferredResolveTileClustered(Backend backend)
{
    return cachedCompile(m_resolveTileCache, static_cast<int>(backend) + 64, [&]
    {
        return compileResolveVariant(
            injectPreamble(buildDeferredResolveSource(/*tile=*/true, /*clustered=*/true), false, backend == Backend::SpirV),
            backend, true, true);
    });
}

namespace
{
// ─── SSR trace (docs/ssr-plan.md §4.2, deferred variant of §4.5) ─────────────
// World-space linear march + binary refine against the G-buffer depth; the hit
// samples the CURRENT frame's resolved HDR colour — no history, no reprojection,
// no ghosting. Confidence folds edge fade × facing × roughness fade × distance
// × soft thickness (hit depth inside the assumed surface thickness).
// Standalone canonical GLSL (no lighting preamble — nothing here shades).
//
// Every sample is textureLod(…, 0.0), never texture(): the march loop runs a
// UNIFORM-driven step count with break exits, and SPIRV-Cross turns implicit-LOD
// texture() into HLSL Sample() — a gradient instruction fxc (ps_5_0) refuses
// inside such a loop. It tries to unroll, fails with X3511, and D3D11/D3D12 ran
// with SSR silently off for the whole session (docs/ssr-hardware-verification-
// 2026-09-30.md). GL/Vulkan/Metal accept either form, so only a D3D run shows
// it. None of the inputs have a mip chain, so LOD 0 is what texture() sampled.
constexpr const char* kSSRTraceFS = R"(#version 450
#ifdef HE_REVERSED_Z
#define HE_IS_FAR(d) ((d) <= 0.0)
#else
#define HE_IS_FAR(d) ((d) >= 1.0)
#endif
layout(location = 0) out vec4 oSSR;     // blended radiance + confidence (= this frame's history)
layout(location = 1) out vec4 oHistPos; // receiver world pos, w = 1 valid (temporal reprojection)
layout(set = 0, binding = 19) uniform sampler2D heSceneColor; // resolved HDR (opaque, pre-sky)
layout(set = 0, binding = 20) uniform sampler2D heGB1;        // rg oct normal, b roughness
layout(set = 0, binding = 22) uniform sampler2D heGBDepth;    // NDC depth (R32F G-buffer target)
layout(set = 0, binding = 24) uniform sampler2D heSSRHistRad; // last frame's blended radiance
layout(set = 0, binding = 25) uniform sampler2D heSSRHistPos; // last frame's receiver positions
layout(std140, set = 0, binding = 23) uniform HeSSRTrace {
    mat4 viewProj;
    mat4 invViewProj;
    mat4 prevViewProj; // LAST frame's view-proj (receiver reprojection, quality High)
    vec4 camPos;  // xyz camera world position
    vec4 camFwd;  // xyz camera forward
    vec4 cfg;     // x maxDistance, y thickness, z maxRoughness, w stepCount
    vec4 conv;    // x ndc-y sign, y depth scale, z depth bias, w edge-fade width
    vec4 vp;      // xy = trace-target size in pixels
    vec4 cfg2;    // x = frame seed (temporal jitter), y = history blend (0 = temporal off), z = 1 → forward path (colour from prev frame), w = 1 → glossy cone jitter (quality High)
} heSSR;
vec3 heOctDecode(vec2 f) {
    vec3 n = vec3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}
float heIgn(vec2 p) { return fract(52.9829189 * fract(0.06711056 * p.x + 0.00583715 * p.y)); }
vec3 heWorldAt(vec2 uv, float d) {
    vec4 c = vec4(uv.x * 2.0 - 1.0, (uv.y * 2.0 - 1.0) * heSSR.conv.x,
                  d * heSSR.conv.y + heSSR.conv.z, 1.0);
    vec4 w = heSSR.invViewProj * c;
    return w.xyz / max(w.w, 1e-8);
}
// View-space depth of the stored surface at (uv, d) WITHOUT the full world
// reconstruction: only the camera-forward projection of invViewProj survives,
// so two dot products replace a mat4 multiply. rowZ/rowW are built once in
// main() from invViewProj's rows; camDot = dot(camPos, camFwd).
float heSceneZ(vec4 rowZ, vec4 rowW, float camDot, vec2 uv, float d) {
    vec4 c = vec4(uv.x * 2.0 - 1.0, (uv.y * 2.0 - 1.0) * heSSR.conv.x,
                  d * heSSR.conv.y + heSSR.conv.z, 1.0);
    return dot(rowZ, c) / dot(rowW, c) - camDot;
}
void main() {
    vec2 uv = gl_FragCoord.xy / max(heSSR.vp.xy, vec2(1.0));
    oHistPos = vec4(0.0); // every early-out marks the receiver invalid
    float d = textureLod(heGBDepth, uv, 0.0).r;
    if (HE_IS_FAR(d)) { oSSR = vec4(0.0); return; }         // background
    vec4 g1 = textureLod(heGB1, uv, 0.0);
    float rough = clamp(g1.b, 0.0, 1.0);
    float roughFade = 1.0 - smoothstep(heSSR.cfg.z * 0.7, heSSR.cfg.z, rough);
    if (roughFade <= 0.0) { oSSR = vec4(0.0); return; }
    vec3 P = heWorldAt(uv, d);
    vec3 N = heOctDecode(g1.rg * 2.0 - 1.0);
    vec3 V = normalize(P - heSSR.camPos.xyz);
    vec3 R = reflect(V, N);
    // Glossy cone jitter (quality High, cfg2.w): perturb the mirror ray inside
    // a roughness-scaled cone, rotating per frame — the temporal EMA below
    // integrates the samples into a real glossy lobe (the GI-reflection
    // kernel's scheme) instead of leaning on the wide-blur lerp alone.
    if (heSSR.cfg2.w > 0.5 && rough > 0.03) {
        vec2 xi = vec2(fract(heIgn(gl_FragCoord.xy) + heSSR.cfg2.x * 0.61803398875),
                       fract(heIgn(gl_FragCoord.yx + vec2(53.0, 91.0)) + heSSR.cfg2.x * 0.7548776662));
        vec3 up = (abs(R.y) < 0.99) ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        vec3 T  = normalize(cross(up, R));
        vec3 B  = cross(R, T);
        float cr  = sin(min(0.30, rough * rough * 1.2)) * sqrt(xi.x);
        float phi = 6.28318530718 * xi.y;
        vec3 Rj = normalize(R + T * (cr * cos(phi)) + B * (cr * sin(phi)));
        if (dot(Rj, N) > 0.0) R = Rj; // keep the sample above the surface
    }
    // Only rays running almost exactly BACK at the camera are unresolvable in
    // screen space (their hit is behind the viewer / self-occluded). Lateral
    // and mildly backward rays trace fine — a camera-facing mirror WALL
    // reflecting the object beside it is exactly this case, and the old
    // forward-only gate (smoothstep(0, 0.2, ·)) silently disabled it.
    float facing = smoothstep(-0.9, -0.4, dot(R, heSSR.camFwd.xyz));
    if (facing <= 0.0) { oSSR = vec4(0.0); return; }
    int   steps   = int(heSSR.cfg.w);
    float maxDist = heSSR.cfg.x;
    // Start jitter: static IGN dithering; with temporal on (quality High) it
    // rotates per frame by the golden ratio, so the EMA below integrates
    // DIFFERENT march offsets — the accumulation converges toward the exact
    // intersection instead of a fixed dither pattern that only blur can hide.
    float jit = heIgn(gl_FragCoord.xy);
    if (heSSR.cfg2.y > 0.0) jit = fract(jit + heSSR.cfg2.x * 0.61803398875);
    // The march is LINEAR in t — hoist both projections out of the loop:
    // clip(t) = clipP + clipR·t and viewZ(t) = zP + zR·t replace the two
    // per-step mat4 multiplies, and heSceneZ needs two dot products instead
    // of a full inverse-view-proj world reconstruction. Same math, ~6× less
    // ALU per step. The trace origin is nudged along N so the fine near
    // steps below never re-detect the receiver's own surface.
    vec3  Po    = P + N * 0.02;
    vec4  clipP = heSSR.viewProj * vec4(Po, 1.0);
    vec4  clipR = heSSR.viewProj * vec4(R, 0.0);
    float camDot = dot(heSSR.camPos.xyz, heSSR.camFwd.xyz);
    float zP = dot(Po, heSSR.camFwd.xyz) - camDot;
    float zR = dot(R,  heSSR.camFwd.xyz);
    vec4 rowZ = vec4(dot(heSSR.invViewProj[0].xyz, heSSR.camFwd.xyz),
                     dot(heSSR.invViewProj[1].xyz, heSSR.camFwd.xyz),
                     dot(heSSR.invViewProj[2].xyz, heSSR.camFwd.xyz),
                     dot(heSSR.invViewProj[3].xyz, heSSR.camFwd.xyz));
    vec4 rowW = vec4(heSSR.invViewProj[0].w, heSSR.invViewProj[1].w,
                     heSSR.invViewProj[2].w, heSSR.invViewProj[3].w);
    // Quadratic distance warp (t = maxDist·s²): sample density follows what
    // SSR can actually resolve. Contact reflections — the region right under
    // an object, the one SSR is FOR — get sub-metre steps instead of the old
    // uniform maxDist/steps (≈1 m) stride that stepped clean over them, while
    // the far end coarsens; the binary refine still lands the exact hit there
    // and blur/temporal cover the residual far-field banding.
    float ds     = 1.0 / float(steps);
    float s      = ds * (0.5 + jit);
    float prevT  = 0.0;
    vec2  hitUV  = vec2(-1.0);
    bool  hit    = false;
    float tHit   = 0.0;
    float thickConf = 1.0;
    for (int i = 0; i < steps; ++i)
    {
        float t = maxDist * s * s;
        vec4 clip = clipP + clipR * t;
        if (clip.w <= 0.0) break;
        vec3 ndc = clip.xyz / clip.w;
        vec2 quv = vec2(ndc.x * 0.5 + 0.5, (ndc.y * heSSR.conv.x) * 0.5 + 0.5);
        if (any(lessThan(quv, vec2(0.0))) || any(greaterThan(quv, vec2(1.0)))) break;
        float sceneD = textureLod(heGBDepth, quv, 0.0).r;
        if (!HE_IS_FAR(sceneD))
        {
            float rayZ   = zP + zR * t;
            float sceneZ = heSceneZ(rowZ, rowW, camDot, quv, sceneD);
            if (rayZ > sceneZ + 0.01)
            {
                // Fell behind geometry — thickness test, then binary refine.
                // The acceptance window must scale with the ray's DEPTH
                // advance of THIS step (the warp makes it vary), not the
                // world-space stride: a ray running almost parallel to the
                // image plane advances metres in the world but millimetres in
                // depth — inflating the window by the full stride there
                // accepted everything up to a step BEHIND the object and
                // smeared its silhouette into a long streak across the mirror.
                float dz = abs(zR) * (t - prevT) + 0.02;
                if (rayZ - sceneZ < heSSR.cfg.y + dz)
                {
                    float t0 = prevT, t1 = t;
                    for (int b = 0; b < 6; ++b)
                    {
                        float tm = 0.5 * (t0 + t1);
                        vec4 cm = clipP + clipR * tm;
                        vec3 nm = cm.xyz / max(cm.w, 1e-6);
                        vec2 um = vec2(nm.x * 0.5 + 0.5, (nm.y * heSSR.conv.x) * 0.5 + 0.5);
                        float dm = textureLod(heGBDepth, um, 0.0).r;
                        if (zP + zR * tm > heSceneZ(rowZ, rowW, camDot, um, dm)) { t1 = tm; hitUV = um; }
                        else t0 = tm;
                    }
                    if (hitUV.x < 0.0) hitUV = quv;
                    tHit = 0.5 * (t0 + t1);
                    hit  = true;
                }
                break;
            }
        }
        prevT = t;
        s += ds;
    }
    if (hit)
    {
        // Re-test at the REFINED point against the pure surface thickness (the
        // march window's dz slack no longer applies) — soft: barely inside the
        // surface = confident, buried deep = fade toward the fallback.
        float gapR = (zP + zR * tHit)
                   - heSceneZ(rowZ, rowW, camDot, hitUV, textureLod(heGBDepth, hitUV, 0.0).r);
        thickConf  = 1.0 - clamp(gapR / max(heSSR.cfg.y, 1e-4), 0.0, 1.0);
        // Backface rejection: if the stored surface at the hit faces AWAY from
        // the ray, the visible colour belongs to its camera-facing side — a
        // wrong sample for this reflection. Fade it out; the composite's
        // cascade (GI reflections, sky cubemap) supplies the honest fallback.
        vec3 hitN = heOctDecode(textureLod(heGB1, hitUV, 0.0).rg * 2.0 - 1.0);
        thickConf *= 1.0 - smoothstep(0.0, 0.25, dot(hitN, R));
        if (thickConf <= 0.001) hit = false;
    }
    // A miss is a REAL sample too (conf 0): with temporal on it must enter the
    // EMA so a pixel whose jittered rays sometimes hit converges to its true
    // hit ratio instead of flickering between full hit and hard zero.
    vec4 sampleOut = vec4(0.0);
    if (hit)
    {
        vec2 ef = min(hitUV, vec2(1.0) - hitUV);
        float edge     = smoothstep(0.0, max(heSSR.conv.w, 1e-3), min(ef.x, ef.y));
        float distFade = 1.0 - 0.5 * clamp(tHit / maxDist, 0.0, 1.0);
        // Colour source: DEFERRED samples this frame's resolved HDR at the hit
        // UV. FORWARD (cfg2.z) has no current-frame colour at trace time — the
        // hit reprojects into the PREVIOUS frame's HDR copy via prevViewProj
        // (the plan's Option A; camera motion compensated, 1 frame of content
        // lag remains). Off-history hits fade to the cubemap fallback.
        float colorOk = 1.0;
        vec2  uvColor = hitUV;
        if (heSSR.cfg2.z > 0.5)
        {
            vec3 hw = Po + R * tHit;
            vec4 hc = heSSR.prevViewProj * vec4(hw, 1.0);
            if (hc.w > 1e-4)
            {
                vec2 hn = hc.xy / hc.w;
                uvColor = vec2(hn.x * 0.5 + 0.5, (hn.y * heSSR.conv.x) * 0.5 + 0.5);
                if (any(lessThan(uvColor, vec2(0.0))) || any(greaterThan(uvColor, vec2(1.0))))
                    colorOk = 0.0;
            }
            else colorOk = 0.0;
        }
        sampleOut = vec4(textureLod(heSceneColor, uvColor, 0.0).rgb,
                         edge * facing * roughFade * distFade * thickConf * colorOk);
    }
    // Temporal accumulation (quality High, cfg2.y > 0): reproject the RECEIVER
    // into last frame's history, EMA-blend when the stored world position
    // matches (disocclusion reject). Adaptive weight: a luminance break means
    // the reflection CONTENT changed (moving object) — the history collapses;
    // jitter noise keeps the full blend. Same scheme as the GI-reflection
    // kernel; the reflected content itself is not reprojected (no motion
    // vectors), which the camera-motion damping on the CPU side covers.
    vec4 resultOut = sampleOut;
    float h = heSSR.cfg2.y;
    if (h > 0.0)
    {
        vec4 pc = heSSR.prevViewProj * vec4(P, 1.0);
        if (pc.w > 1e-4)
        {
            vec2 ndcP = pc.xy / pc.w;
            vec2 puv  = vec2(ndcP.x * 0.5 + 0.5, (ndcP.y * heSSR.conv.x) * 0.5 + 0.5);
            if (all(greaterThanEqual(puv, vec2(0.0))) && all(lessThanEqual(puv, vec2(1.0))))
            {
                vec4 hp  = textureLod(heSSRHistPos, puv, 0.0);
                float tol = max(0.05 * length(P - heSSR.camPos.xyz), 0.1);
                if (hp.w > 0.5 && length(hp.xyz - P) < tol)
                {
                    vec4 hist = textureLod(heSSRHistRad, puv, 0.0);
                    float lc  = dot(resultOut.rgb, vec3(0.299, 0.587, 0.114));
                    float lh  = dot(hist.rgb,      vec3(0.299, 0.587, 0.114));
                    float rel = abs(lh - lc) / (max(lh, lc) + 0.05);
                    float hEff = h * (1.0 - 0.75 * smoothstep(0.2, 0.8, rel));
                    resultOut = mix(resultOut, hist, hEff);
                }
            }
        }
    }
    oSSR     = resultOut;
    oHistPos = vec4(P, 1.0);
}
)";

// ─── SSR composite (docs/ssr-plan.md §4.5) ───────────────────────────────────
// Additive fullscreen pass that supplies the specular-IBL term the resolve
// skipped (heLight.ssr.w): sky cubemap mixed against the SSR hit, then heLitP's
// exact AO gating and the fog transmittance the resolve already applied to
// everything else. Compiled WITH the lighting preamble (heLight/heSkyEnv/heAO).
constexpr const char* kSSRCompositeFS = R"(#version 450
#ifdef HE_REVERSED_Z
#define HE_IS_FAR(d) ((d) <= 0.0)
#else
#define HE_IS_FAR(d) ((d) >= 1.0)
#endif
layout(location = 0) out vec4 oColor; // blended ONE/ONE onto the resolved HDR
layout(set = 0, binding = 19) uniform sampler2D heGB0;
layout(set = 0, binding = 20) uniform sampler2D heGB1;
layout(set = 0, binding = 21) uniform sampler2D heGB2;
layout(set = 0, binding = 22) uniform sampler2D heGBDepth;
layout(set = 0, binding = 27) uniform sampler2D heSSRTex;      // near-sharp (one 5-tap pass)
layout(set = 0, binding = 28) uniform sampler2D heSSRTexRough; // wide second blur (High tier); below High the renderer binds heSSRTex here → lerp is a no-op
layout(set = 0, binding = 29) uniform sampler2D heGIRefl;      // ray-traced GI reflections (rgb radiance, a confidence); dummy + giRefl.x = 0 when inactive
layout(set = 0, binding = 30) uniform sampler2D heGIReflRough; // wide second blur (quality High); below High the renderer binds heGIRefl here → lerp is a no-op
layout(std140, set = 0, binding = 23) uniform HeResolve {
    mat4 invViewProj;
    vec4 depthParams;
    vec4 clusterParams;
    vec4 clusterCamFwd;
    vec4 camOrigin;
} heResolve;
vec3 heOctDecode(vec2 f) {
    vec3 n = vec3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}
void main() {
    vec2 uv = gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0));
    float d = texture(heGBDepth, uv).r;
    if (HE_IS_FAR(d)) discard;
    // Unlit view: the resolve returned the bare base colour, so the specular
    // term it "skipped" must not come back through this additive pass either.
    if (heLight.viewMode.x > 0.5) discard;
    vec4 g0 = texture(heGB0, uv);
    vec4 g1 = texture(heGB1, uv);
    vec4 g2 = texture(heGB2, uv);
    vec4 clip = vec4(uv.x * 2.0 - 1.0,
                     (uv.y * 2.0 - 1.0) * heResolve.depthParams.x,
                     d * heResolve.depthParams.y + heResolve.depthParams.z, 1.0);
    vec4 wp = heResolve.invViewProj * clip;
    vec3 P  = wp.xyz / max(wp.w, 1e-8) + heResolve.camOrigin.xyz;
    vec3 n  = heOctDecode(g1.rg * 2.0 - 1.0);
    vec3 V  = normalize(heLight.camPos.xyz - P);
    // ── SYNC: heLitP's weather/material split + ambSpec term, line-for-line —
    // this IS the term heLitP skipped (ssr.w), so the two must stay identical
    // (SSR-off deferred vs forward is the guard).
    float snowMask = smoothstep(0.25, 0.75, clamp(n.y, 0.0, 1.0))
                   * clamp(heLight.weather.y, 0.0, 1.0);
    float wet      = clamp(heLight.weather.x, 0.0, 1.0) * (1.0 - snowMask);
    vec3 baseColor = mix(g0.rgb, vec3(0.90, 0.93, 0.97), snowMask);
    baseColor *= (1.0 - 0.30 * wet);
    float rough = clamp(g1.b, 0.0, 1.0);
    rough = mix(rough, 0.08, wet);
    rough = mix(rough, 0.85, snowMask);
    float metal = clamp(g0.a, 0.0, 1.0);
    float f0    = 0.08 * clamp(g1.a, 0.0, 1.0);
    vec3  specColor = mix(vec3(f0), baseColor, metal);
    specColor       = mix(specColor, vec3(0.08), wet);
    vec3 ambSpec = vec3(0.0);
    if (heLight.fog.z > 0.5)
    {
        vec3 Rrough  = normalize(mix(reflect(-V, n), n, rough));
        vec3 envSpec = texture(heSkyEnv, Rrough).rgb;
        // Ray-traced GI reflections UNDER the SSR mix (gi-reflections-plan §6):
        // the traced result replaces the cubemap wherever a scene ray hit, and
        // a confident screen-space hit still wins below — so SSR supplies the
        // sharp on-screen detail and the traced pass fills its off-screen gaps.
        // Glossy roughness lerp mirrors the SSR pair right below (below
        // quality High both samplers hold the same texture → no-op).
        vec4 gg0 = texture(heGIRefl, uv);
        vec4 gg1 = texture(heGIReflRough, uv);
        // Same curve as kSSRRoughMixFS — see there for why it ramps against the
        // cone-opening threshold (0.03) and not against maxRoughness, and what
        // giRefl.w (the resolution floor) is for.
        vec4 gg  = mix(gg0, gg1, max(clamp(heLight.giRefl.w, 0.0, 1.0),
                                     smoothstep(0.03, 0.20, rough)));
        envSpec = mix(envSpec, gg.rgb, gg.a * heLight.giRefl.x);
        // Glossy lerp (ssr-plan §4.3 v2): mirror-like surfaces read the
        // near-sharp result, rough ones the wide second blur — the mip-chain
        // substitute. Below quality High both samplers hold the same texture.
        vec4 r0 = texture(heSSRTex, uv);
        vec4 r1 = texture(heSSRTexRough, uv);
        vec4 r  = mix(r0, r1, smoothstep(0.0, max(heLight.ssr.z, 1e-3), rough));
        envSpec = mix(envSpec, r.rgb, r.a * heLight.ssr.y); // SSR hit over the cubemap
        float NdV = clamp(dot(n, V), 0.0, 1.0);
        vec3 fresnelSpec = specColor
            + (max(vec3(1.0 - rough), specColor) - specColor) * pow(1.0 - NdV, 5.0);
        ambSpec = envSpec * fresnelSpec * (1.0 - 0.6 * rough);
    }
    // AO exactly as heLitP applies it: the non-GI branch multiplies ambSpec by
    // material-AO × screen-space AO; the GI branch adds it unoccluded.
    if (heLight.giProbe.y <= 0.5)
    {
        float ssao = (heLight.fog.w > 0.5) ? texture(heAO, uv).r : 1.0;
        ambSpec *= clamp(g2.a, 0.0, 1.0) * ssao;
    }
    // Fog transmittance (mirror of heApplyFog's factor): the resolve fogged the
    // rest of the lighting — an additive term must scale by (1 − f) = e^-optical.
    if (heLight.fog.x > 0.0 && heLight.fog.z > 0.5 && heLight.fogVol.x <= 0.5)
    {
        vec3  ray  = P - heLight.camPos.xyz;
        float dist = length(ray);
        float k    = heLight.fog.y * ray.y;
        float tt   = (abs(k) > 1e-4) ? (1.0 - exp(-k)) / k : 1.0;
        float optical = heLight.fog.x * dist * exp(-heLight.fog.y * heLight.camPos.y) * tt;
        ambSpec *= exp(-optical);
    }
    oColor = vec4(ambSpec, 1.0);
}
)";

// ─── SSAO after the tile pass (Metal deferred tile mode) ─────────────────────
// The tile mode's single pass keeps no depth for SSAO to read before it, so SSAO used to re-rasterize the whole scene
// in a pre-pass of its own (as much as the G-buffer itself on 100k objects). Instead the pass resolves with SSAO off,
// SSAO runs from the pass's stored depth, and this pass takes the occluded share back out: heLitP's AO multiplies only
// (ambDiff * 0.35 + ambSpec) by material-AO x SSAO, so with SSAO s the resolve was too bright by exactly
// (ambDiff * 0.35 + ambSpec) * materialAO * (1 - s), times the fog transmittance it was fogged with. Blended
// REVERSE-SUBTRACT onto the resolved HDR. ambSpec is left out when the SSR composite supplies it (ssr.w): that pass
// applies the SSAO itself. Compiled WITH the lighting preamble (heLight/heSkyEnv/heAO). Not used with GI (the probe
// field bypasses AO).
constexpr const char* kAOCompositeFS = R"(#version 450
#ifdef HE_REVERSED_Z
#define HE_IS_FAR(d) ((d) <= 0.0)
#else
#define HE_IS_FAR(d) ((d) >= 1.0)
#endif
layout(location = 0) out vec4 oColor;
layout(set = 0, binding = 19) uniform sampler2D heGB0;
layout(set = 0, binding = 20) uniform sampler2D heGB1;
layout(set = 0, binding = 21) uniform sampler2D heGB2;
layout(set = 0, binding = 22) uniform sampler2D heGBDepth;
layout(std140, set = 0, binding = 23) uniform HeResolve {
    mat4 invViewProj;
    vec4 depthParams;
    vec4 clusterParams;
    vec4 clusterCamFwd;
    vec4 camOrigin;
} heResolve;
vec3 heOctDecode(vec2 f) {
    vec3 n = vec3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = max(-n.z, 0.0);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}
void main() {
    vec2 uv = gl_FragCoord.xy / max(heLight.giParams.xy, vec2(1.0));
    float d = texture(heGBDepth, uv).r;
    if (HE_IS_FAR(d)) discard;
    if (heLight.viewMode.x > 0.5) discard;   // unlit view: the resolve returned the bare base colour
    float ssao = texture(heAO, uv).r;
    vec4 g0 = texture(heGB0, uv);
    vec4 g1 = texture(heGB1, uv);
    vec4 g2 = texture(heGB2, uv);
    float occluded = clamp(g2.a, 0.0, 1.0) * (1.0 - ssao);
    if (occluded <= 0.0) discard;
    vec4 clip = vec4(uv.x * 2.0 - 1.0,
                     (uv.y * 2.0 - 1.0) * heResolve.depthParams.x,
                     d * heResolve.depthParams.y + heResolve.depthParams.z, 1.0);
    vec4 wp = heResolve.invViewProj * clip;
    vec3 P  = wp.xyz / max(wp.w, 1e-8) + heResolve.camOrigin.xyz;
    vec3 n  = heOctDecode(g1.rg * 2.0 - 1.0);
    vec3 V  = normalize(heLight.camPos.xyz - P);
    // ── SYNC: heLitP's weather/material split, ambDiff and ambSpec, line-for-line (as kSSRCompositeFS) ──
    float snowMask = smoothstep(0.25, 0.75, clamp(n.y, 0.0, 1.0))
                   * clamp(heLight.weather.y, 0.0, 1.0);
    float wet      = clamp(heLight.weather.x, 0.0, 1.0) * (1.0 - snowMask);
    vec3 baseColor = mix(g0.rgb, vec3(0.90, 0.93, 0.97), snowMask);
    baseColor *= (1.0 - 0.30 * wet);
    float rough = clamp(g1.b, 0.0, 1.0);
    rough = mix(rough, 0.08, wet);
    rough = mix(rough, 0.85, snowMask);
    float metal = clamp(g0.a, 0.0, 1.0);
    float f0    = 0.08 * clamp(g1.a, 0.0, 1.0);
    vec3 diffuseColor = baseColor * (1.0 - metal);
    vec3 specColor    = mix(vec3(f0), baseColor, metal);
    specColor         = mix(specColor, vec3(0.08), wet);
    vec3 ambDiff = diffuseColor * heLight.ambient.rgb;
    vec3 ambSpec = vec3(0.0);
    if (heLight.fog.z > 0.5)
    {
        vec3 Nup = normalize(vec3(n.x, max(n.y, 0.1), n.z));
        ambDiff = texture(heSkyEnv, Nup).rgb * diffuseColor;
        if (heLight.ssr.w <= 0.5)
        {
            vec3 Rrough  = normalize(mix(reflect(-V, n), n, rough));
            vec3 envSpec = texture(heSkyEnv, Rrough).rgb;
            float NdV = clamp(dot(n, V), 0.0, 1.0);
            vec3 fresnelSpec = specColor
                + (max(vec3(1.0 - rough), specColor) - specColor) * pow(1.0 - NdV, 5.0);
            ambSpec = envSpec * fresnelSpec * (1.0 - 0.6 * rough);
        }
    }
    vec3 lost = (ambDiff * 0.35 + ambSpec) * occluded;
    // Fog transmittance (mirror of heApplyFog's factor, as the SSR composite): the resolve fogged this term too.
    if (heLight.fog.x > 0.0 && heLight.fog.z > 0.5 && heLight.fogVol.x <= 0.5)
    {
        vec3  ray  = P - heLight.camPos.xyz;
        float dist = length(ray);
        float k    = heLight.fog.y * ray.y;
        float tt   = (abs(k) > 1e-4) ? (1.0 - exp(-k)) / k : 1.0;
        float optical = heLight.fog.x * dist * exp(-heLight.fog.y * heLight.camPos.y) * tt;
        lost *= exp(-optical);
    }
    oColor = vec4(lost, 0.0);
}
)";

// ─── SSR blur (docs/ssr-plan.md §4.3, P4) ────────────────────────────────────
// Separable 5-tap Gaussian (1 4 6 4 1 / 16) over the half-res trace result,
// run twice (horizontal, then vertical) before the composite. Taps are weighted
// by their confidence so miss pixels (a = 0, black rgb) never darken hit edges;
// the blurred confidence itself feathers the transition to the cubemap fallback.
constexpr const char* kSSRBlurFS = R"(#version 450
layout(location = 0) out vec4 oSSR;
layout(set = 0, binding = 19) uniform sampler2D heSSRIn;
layout(std140, set = 0, binding = 23) uniform HeSSRBlur {
    vec4 dir; // xy = one-texel UV step along the blur axis, zw = 1 / target size
} heBlur;
void main() {
    vec2 uv = gl_FragCoord.xy * heBlur.dir.zw;
    float w[5] = float[5](0.0625, 0.25, 0.375, 0.25, 0.0625);
    vec3  rgb  = vec3(0.0);
    float conf = 0.0;
    for (int i = 0; i < 5; ++i)
    {
        vec4 s = texture(heSSRIn, uv + heBlur.dir.xy * float(i - 2));
        rgb  += s.rgb * s.a * w[i];
        conf += s.a * w[i];
    }
    oSSR = vec4(conf > 1e-4 ? rgb / conf : vec3(0.0), conf);
}
)";

// ─── Glossy roughness mix (forward path, quality High) ───────────────────────
// The DEFERRED composite lerps the narrow and the wide blur per pixel by the
// G-buffer roughness. The FORWARD path has no such composite — its scene shader
// samples ONE reflection texture — so the same lerp is baked into that texture
// here, using the roughness the reflection prepass already stores (heGB1.b, the
// same half-res attribute target the trace itself reads). Without it a glossy
// surface in the forward path got only the narrow 5-tap blur over a single
// jittered sample per pixel, which is exactly the "High is noisier than Medium"
// complaint: the wide blur was computed every frame and then never sampled.
constexpr const char* kSSRRoughMixFS = R"(#version 450
layout(location = 0) out vec4 oMix;
layout(set = 0, binding = 19) uniform sampler2D heNarrow; // 5-tap blur (sharp)
layout(set = 0, binding = 20) uniform sampler2D heWide;   // 3-texel blur (glossy)
layout(set = 0, binding = 21) uniform sampler2D heAttr;   // rg oct normal, b roughness
layout(std140, set = 0, binding = 23) uniform HeSSRBlur {
    vec4 dir; // zw = 1 / target size (xy unused here — same UBO as the blur)
} heBlur;
void main() {
    vec2 uv = gl_FragCoord.xy * heBlur.dir.zw;
    float rough = clamp(texture(heAttr, uv).b, 0.0, 1.0);
    // The sharp copy may only win where the trace is DETERMINISTIC. The kernel
    // opens its glossy cone above roughness 0.03, and from there every ray is a
    // random sample — so the sharp copy is raw noise, not detail. Ramping this
    // against maxRoughness (the previous curve) meant a 0.4-rough surface still
    // took ~26% of the unfiltered trace, which is exactly the speckle the blur
    // then could not remove no matter how wide it got. Above 0.2 the blurred
    // copy is the whole answer; a mirror (below 0.03) is untouched.
    // heBlur.dir.y is the RESOLUTION floor: below full resolution even a mirror
    // needs some blur, because "sharp" at quarter res just means blocky — the
    // reflection is upsampled to the screen and the stair-steps are what the
    // viewer sees. 0 at full res, so High keeps the mirror perfectly crisp.
    float t = max(clamp(heBlur.dir.y, 0.0, 1.0), smoothstep(0.03, 0.20, rough));
    oMix = mix(texture(heNarrow, uv), texture(heWide, uv), t);
}
)";

// ─── D3D11 register pins for the three SSR passes ────────────────────────────
// docs/ssr-cross-backend-plan.md C3, the same problem kDecalHlslPins solves one
// screen down: SPIRV-Cross turns layout(binding = N) into register(bN/tN/sN)
// one-for-one, and the canonical SSR bindings are 19..25 — past D3D11's hard
// limits of 14 constant-buffer and 16 sampler slots per stage. Emitted that way
// the API could never bind them.
//
// SRVs are NOT the scarce resource here (128 slots); the samplers and the
// constant buffer are, and a pin gives one binding the same index in all three
// register spaces. So the block sits at 8..13, just under the decal block
// (13/14/15) and above everything the scene path holds (t0..t7 built-in + graph
// materials). The SSR passes run BEFORE any scene binding, so the two slots that
// overlap graph-material state (t10/s10, t11/s11 — the GI masks) are re-bound by
// the scene setup block that follows anyway.
//
//   b12      HeSSRTrace / HeSSRBlur (binding 23) — b and t/s are separate
//            register spaces, so b12 and t12 are not the same slot
//   t8/s8    heSceneColor | heSSRIn | heNarrow  (19)
//   t9/s9    heGB1        | heWide              (20)
//   t10/s10  heAttr                             (21)
//   t11/s11  heGBDepth                          (22)
//   t12/s12  heSSRHistRad                       (24)
//   t13/s13  heSSRHistPos                       (25)
//
// D3D12 has no such limit but inherits the same numbers, so the two D3D backends
// share ONE contract instead of two (docs/decals-cross-backend-plan.md §6b/§6c).
constexpr uint32_t kSSRHlslUboReg = 12; // HeSSRTrace / HeSSRBlur (binding 23)

// One list for all three fragment shaders. A pin whose binding the shader does
// not declare is ignored by SPIRV-Cross, so the blur (19/23) and the rough mix
// (19/20/21/23) can share the trace's map and no binding ever means two things.
std::vector<he::shaderc::HlslPin> kSSRHlslPins()
{
    using he::shaderc::Stage;
    return { { Stage::Fragment, 0, 23, kSSRHlslUboReg },
             { Stage::Fragment, 0, 19,  8 },
             { Stage::Fragment, 0, 20,  9 },
             { Stage::Fragment, 0, 21, 10 },
             { Stage::Fragment, 0, 22, 11 },
             { Stage::Fragment, 0, 24, 12 },
             { Stage::Fragment, 0, 25, 13 } };
}
} // namespace

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::ssrRoughMix(Backend backend)
{
    return cachedCompile(m_ssrCache, static_cast<int>(backend) * 4 + 3, [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
            out = toCompiled(compileMslPinned(kSSRRoughMixFS, Stage::Fragment,
                { { Stage::Fragment, 0, 23, 0 },     // HeSSRBlur UBO → fragment buffer 0
                  { Stage::Fragment, 0, 19, 0 },     // narrow → texture/sampler 0
                  { Stage::Fragment, 0, 20, 1 },     // wide   → texture/sampler 1
                  { Stage::Fragment, 0, 21, 2 } })); // attr   → texture/sampler 2
        else if (backend == Backend::HLSL)
            // Pinned even though no D3D backend draws this stage today (the forward
            // path has no wide blur — see the GL and Vulkan checkpoints): the moment
            // one does, it must land on the same numbers as the trace.
            out = toCompiled(compileHlslPinned(kSSRRoughMixFS, Stage::Fragment, kSSRHlslPins()));
        else
            out = toCompiled(compile(kSSRRoughMixFS, Stage::Fragment, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::ssrTrace(Backend backend)
{
    return cachedCompile(m_ssrCache, static_cast<int>(backend) * 4, [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
            out = toCompiled(compileMslPinned(withReversedZ(kSSRTraceFS), Stage::Fragment,
                { { Stage::Fragment, 0, 23, 0 },    // HeSSRTrace UBO → fragment buffer 0
                  { Stage::Fragment, 0, 19, 0 },    // scene colour → texture/sampler 0
                  { Stage::Fragment, 0, 20, 1 },    // GB1 → 1
                  { Stage::Fragment, 0, 22, 2 },    // depth → 2
                  { Stage::Fragment, 0, 24, 3 },    // history radiance (prev) → 3
                  { Stage::Fragment, 0, 25, 4 } }));// history receiver pos (prev) → 4
        else if (backend == Backend::HLSL)
            // The variant D3D11 actually draws with, moved into its bindable
            // register range (see kSSRHlslPins).
            out = toCompiled(compileHlslPinned(reversedZFor(backend, kSSRTraceFS), Stage::Fragment, kSSRHlslPins()));
        else
            out = toCompiled(compile(reversedZFor(backend, kSSRTraceFS), Stage::Fragment, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::ssrComposite(Backend backend)
{
    return cachedCompile(m_ssrCache, static_cast<int>(backend) * 4 + 1, [&]
    {
        using namespace he::shaderc;
        const std::string injected = injectPreamble(kSSRCompositeFS, false, backend == Backend::SpirV);
        Compiled out;
        if (backend == Backend::Metal)
            out = toCompiled(compileMslPinned(withReversedZ(injected), Stage::Fragment,
                { { Stage::Fragment, 0, 0, static_cast<uint32_t>(kMetalLightingBufferIndex) },
                  { Stage::Fragment, 0, 23, 3 },    // HeResolve UBO → fragment buffer 3
                  { Stage::Fragment, 0, 19, 0 },    // GB0 → 0
                  { Stage::Fragment, 0, 20, 1 },    // GB1 → 1
                  { Stage::Fragment, 0, 21, 2 },    // GB2 → 2
                  { Stage::Fragment, 0, 22, 3 },    // depth → 3
                  { Stage::Fragment, 0, 27, 4 },    // SSR result (near-sharp) → 4
                  { Stage::Fragment, 0, 28, 5 },    // SSR result (wide blur) → 5
                  { Stage::Fragment, 0, 29, 6 },    // ray-traced GI reflections → 6
                  { Stage::Fragment, 0, 30, 7 },    // GI reflections (wide blur) → 7
                  { Stage::Fragment, 0, 15, 14 },   // sky env cubemap (scene-pass slot)
                  { Stage::Fragment, 0, 16, 15 } }));// screen-space AO (scene-pass slot)
        else
            out = toCompiled(compile(reversedZFor(backend, injected), Stage::Fragment, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::aoComposite(Backend backend)
{
    return cachedCompile(m_aoCompositeCache, static_cast<int>(backend), [&]
    {
        using namespace he::shaderc;
        const std::string injected = injectPreamble(kAOCompositeFS, false, backend == Backend::SpirV);
        Compiled out;
        if (backend == Backend::Metal)
            out = toCompiled(compileMslPinned(withReversedZ(injected), Stage::Fragment,
                { { Stage::Fragment, 0, 0, static_cast<uint32_t>(kMetalLightingBufferIndex) },
                  { Stage::Fragment, 0, 23, 3 },    // HeResolve UBO → fragment buffer 3
                  { Stage::Fragment, 0, 19, 0 },    // GB0 → 0
                  { Stage::Fragment, 0, 20, 1 },    // GB1 → 1
                  { Stage::Fragment, 0, 21, 2 },    // GB2 → 2
                  { Stage::Fragment, 0, 22, 3 },    // depth → 3
                  { Stage::Fragment, 0, 15, 14 },   // sky env cubemap (scene-pass slot)
                  { Stage::Fragment, 0, 16, 15 } }));// screen-space AO (scene-pass slot)
        else
            out = toCompiled(compile(reversedZFor(backend, injected), Stage::Fragment, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::ssrBlur(Backend backend)
{
    return cachedCompile(m_ssrCache, static_cast<int>(backend) * 4 + 2, [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
            out = toCompiled(compileMslPinned(kSSRBlurFS, Stage::Fragment,
                { { Stage::Fragment, 0, 23, 0 },    // HeSSRBlur UBO → fragment buffer 0
                  { Stage::Fragment, 0, 19, 0 } }));// trace result → texture/sampler 0
        else if (backend == Backend::HLSL)
            out = toCompiled(compileHlslPinned(kSSRBlurFS, Stage::Fragment, kSSRHlslPins()));
        else
            out = toCompiled(compile(kSSRBlurFS, Stage::Fragment, toTarget(backend)));
        return out;
    });
}

namespace
{
// ─── Reflection pre-pass (forward path) ──────────────────────────────────────
// docs/ssr-cross-backend-plan.md §3.2 way (a). The forward path has no
// G-buffer, so the SSR trace (and the GI-reflection kernel) get their normals
// and depth from one extra rasterisation of the scene — the same pass the SSAO
// position pre-pass already runs, widened to three attachments.
//
// This was hand-written MSL inside MetalRenderer.mm. It lives here because
// every backend that ports SSR needs the identical encoding: the trace decodes
// attachment 1 with heOctDecode and reconstructs world space from attachment 2
// with the same invViewProj maths the G-buffer path uses. Four hand-kept copies
// of that contract would drift, and the drift shows up as reflections pointing
// somewhere the geometry is not.
//
// The vertex data follows standardVertex's split for the same reason it does:
// Metal pulls the mesh out of an SSBO bound at index 0, everything else uses
// attributes, because macOS-GL is 4.1 and has no SSBO.
constexpr const char* kReflPrepassVSSsbo = R"(#version 450
layout(std430, set = 0, binding = 0) readonly buffer Verts { float d[]; };
)";
constexpr const char* kReflPrepassVSAttr = R"(#version 450
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
)";
// Three mat4 = 192 bytes std140 — byte-identical to the SSAOPosUniforms the
// Metal encoder has always written with setVertexBytes at index 1.
constexpr const char* kReflPrepassVSTail = R"(layout(std140, set = 0, binding = 1) uniform U {
    mat4 mvp;
    mat4 modelView;
    mat4 model;
} u;
layout(location = 0) out vec3 vViewPos;
layout(location = 1) out vec3 vWorldNormal;
void main() {
)";
constexpr const char* kReflPrepassVSBodySsbo = R"(    int b = gl_VertexIndex * 8;
    vec3 pos = vec3(d[b + 0], d[b + 1], d[b + 2]);
    vec3 nrm = vec3(d[b + 3], d[b + 4], d[b + 5]);
)";
constexpr const char* kReflPrepassVSBodyAttr = R"(    vec3 pos = aPos;
    vec3 nrm = aNormal;
)";
constexpr const char* kReflPrepassVSEnd = R"(    vec4 p       = vec4(pos, 1.0);
    gl_Position  = u.mvp * p;
    vViewPos     = (u.modelView * p).xyz;
    vWorldNormal = (u.model * vec4(nrm, 0.0)).xyz;
}
)";

// ─── Instanced twin of the reflection pre-pass vertex ────────────────────────
// One draw for a GeometryPass batch (docs/gpu-instancing-cross-backend-plan.md
// §6.2): the per-instance MODEL matrix replaces the three per-draw products,
// and the camera pair {viewProj, view} is the batch-constant block instead.
// Where the model comes from follows the same split as the mesh data above:
//   * Metal pulls it from an SSBO of mat4 at binding 2 (pinned to vertex
//     buffer 5, the instance slot every instanced Metal pipeline of this
//     engine uses) indexed by gl_InstanceIndex;
//   * GL reads it as four vec4 attributes at locations 4–7 — the divisor-1
//     binding every mesh VAO already carries for the scene pass's instanced
//     program, so the pre-pass reuses the scene's instance VBO unchanged.
// The varyings are the plain variant's, so reflPrepassFragment is shared.
constexpr const char* kReflPrepassInstVSSsbo = R"(#version 450
layout(std430, set = 0, binding = 0) readonly buffer Verts { float d[]; };
layout(std430, set = 0, binding = 2) readonly buffer Inst { mat4 m[]; } inst;
)";
constexpr const char* kReflPrepassInstVSAttr = R"(#version 450
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 4) in vec4 aInstCol0;
layout(location = 5) in vec4 aInstCol1;
layout(location = 6) in vec4 aInstCol2;
layout(location = 7) in vec4 aInstCol3;
)";
// Two mat4 = 128 bytes std140 — ReflPrepassInstUniforms in the header.
constexpr const char* kReflPrepassInstVSTail = R"(layout(std140, set = 0, binding = 1) uniform UI {
    mat4 viewProj;
    mat4 view;
} u;
layout(location = 0) out vec3 vViewPos;
layout(location = 1) out vec3 vWorldNormal;
void main() {
)";
constexpr const char* kReflPrepassInstVSBodySsbo = R"(    int b = gl_VertexIndex * 8;
    vec3 pos = vec3(d[b + 0], d[b + 1], d[b + 2]);
    vec3 nrm = vec3(d[b + 3], d[b + 4], d[b + 5]);
    mat4 model = inst.m[gl_InstanceIndex];
)";
constexpr const char* kReflPrepassInstVSBodyAttr = R"(    vec3 pos = aPos;
    vec3 nrm = aNormal;
    mat4 model = mat4(aInstCol0, aInstCol1, aInstCol2, aInstCol3);
)";
constexpr const char* kReflPrepassInstVSEnd = R"(    vec4 world   = model * vec4(pos, 1.0);
    gl_Position  = u.viewProj * world;
    vViewPos     = (u.view * world).xyz;
    vWorldNormal = (model * vec4(nrm, 0.0)).xyz;
}
)";

// The fragment's three outputs are the pre-pass's whole contract:
//   0  view-space position, w = 1 → valid geometry (the SSAO kernel's input)
//   1  rg = oct world normal *0.5+0.5, b = roughness, a = unused — the GB1
//      encoding, so the trace's heOctDecode(g1.rg * 2.0 - 1.0) is shared
//      verbatim between the deferred and the forward path
//   2  NDC depth exactly as the G-buffer pass stores it (gl_FragCoord.z)
//
// Roughness is a constant 0: the pre-pass rasterises geometry, not materials,
// so it has none. The trace's roughFade is therefore a no-op on this path and
// the scene shader applies the per-pixel fade instead (docs/ssr-cross-backend-plan.md §1.3).
//
// The oct encoder is character-for-character the lighting preamble's
// heOctEncode; a second, subtly different one is the kind of bug that compiles
// everywhere and only shows as reflections aimed the wrong way.
constexpr const char* kReflPrepassFS = R"(#version 450
layout(location = 0) in vec3 vViewPos;
layout(location = 1) in vec3 vWorldNormal;
layout(location = 0) out vec4 oViewPos;
layout(location = 1) out vec4 oAttr;
layout(location = 2) out float oNdc;
vec2 heOctEncode(vec3 n) {
    vec2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
    vec2 signP = vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return (n.z <= 0.0) ? ((1.0 - abs(p.yx)) * signP) : p;
}
void main() {
    oViewPos = vec4(vViewPos, 1.0);
    vec3 n = vWorldNormal;
    n = (dot(n, n) > 1e-12) ? normalize(n) : vec3(0.0, 0.0, 1.0);
    oAttr = vec4(heOctEncode(n) * 0.5 + 0.5, 0.0, 0.0);
    oNdc  = gl_FragCoord.z;
}
)";

std::string reflPrepassVS(bool ssbo)
{
    std::string src = ssbo ? kReflPrepassVSSsbo : kReflPrepassVSAttr;
    src += kReflPrepassVSTail;
    src += ssbo ? kReflPrepassVSBodySsbo : kReflPrepassVSBodyAttr;
    src += kReflPrepassVSEnd;
    return src;
}
std::string reflPrepassInstVS(bool ssbo)
{
    std::string src = ssbo ? kReflPrepassInstVSSsbo : kReflPrepassInstVSAttr;
    src += kReflPrepassInstVSTail;
    src += ssbo ? kReflPrepassInstVSBodySsbo : kReflPrepassInstVSBodyAttr;
    src += kReflPrepassInstVSEnd;
    return src;
}
// The GPU foliage's twin (step 8, Vulkan): the plain block {mvp, modelView, model} with the layer's parent in it, and the
// plant's own matrix from its pose (attribute 3, instance rate) applied to the vertex first.
std::string reflPrepassFolVS()
{
    std::string src = kReflPrepassVSAttr;
    src += "layout(location = 3) in uvec4 aFolPose;\n";
    src += kFoliagePoseGlsl;
    src += kReflPrepassVSTail;
    src += "    mat4 heFolL = heFolLocal(aFolPose);\n"
           "    vec3 pos = (heFolL * vec4(aPos, 1.0)).xyz;\n"
           "    vec3 nrm = mat3(heFolL) * aNormal;\n";
    src += kReflPrepassVSEnd;
    return src;
}
} // namespace

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::reflPrepassVertexInstanced(Backend backend)
{
    // Own key range: the plain vertex/fragment pair occupies backend*2 + 0/1.
    return cachedCompile(m_reflPrepassCache, 0x100 + static_cast<int>(backend), [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
            // Same pins as the plain variant plus the instance array at vertex
            // buffer 5 — the slot MetalRenderer binds for every instanced draw.
            out = toCompiled(compileMslPinned(reflPrepassInstVS(/*ssbo=*/true), Stage::Vertex,
                { { Stage::Vertex, 0, 0, 0 },      // Verts SSBO → vertex buffer 0
                  { Stage::Vertex, 0, 1, 1 },      // UI camera pair → vertex buffer 1
                  { Stage::Vertex, 0, 2, 5 } }));  // Inst model array → vertex buffer 5
        else
            out = toCompiled(compile(reflPrepassInstVS(/*ssbo=*/false), Stage::Vertex, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::reflPrepassVertexFoliage(Backend backend)
{
    return cachedCompile(m_reflPrepassCache, 0x200 + static_cast<int>(backend), [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend != Backend::Metal)   // Metal's deferred path never runs this pre-pass
            out = toCompiled(compile(reflPrepassFolVS(), Stage::Vertex, toTarget(backend)));
        return out;
    });
}

const std::string& MaterialShaderLibrary::reflPrepassFragmentGlsl()
{
    static const std::string s = kReflPrepassFS;
    return s;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::reflPrepassVertex(Backend backend)
{
    return cachedCompile(m_reflPrepassCache, static_cast<int>(backend) * 2 + 0, [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
            // Pinned to the bind points the MRT pre-pass encoder already issues per
            // draw: the mesh vertex buffer at 0, the per-object matrices at 1.
            out = toCompiled(compileMslPinned(reflPrepassVS(/*ssbo=*/true), Stage::Vertex,
                { { Stage::Vertex, 0, 0, 0 },      // Verts SSBO → vertex buffer 0
                  { Stage::Vertex, 0, 1, 1 } }));  // U matrices → vertex buffer 1
        else
            out = toCompiled(compile(reflPrepassVS(/*ssbo=*/false), Stage::Vertex, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::reflPrepassFragment(Backend backend)
{
    return cachedCompile(m_reflPrepassCache, static_cast<int>(backend) * 2 + 1, [&]
    {
        using namespace he::shaderc;
        // No resources at all — three attachments and two varyings, nothing to pin.
        return toCompiled(backend == Backend::Metal
            ? compileMslPinned(kReflPrepassFS, Stage::Fragment, {})
            : compile(kReflPrepassFS, Stage::Fragment, toTarget(backend)));
    });
}

namespace
{
// ─── Deferred decals (Metal tile mode) ───────────────────────────────────────
// Unit-cube projector, rasterized inside the G-buffer pass. Front faces are
// culled by the encoder (camera-inside-box safe) and there is no depth test —
// the box-space clip against the reconstructed world position decides.
constexpr const char* kDecalVS = R"(#version 450
layout(std140, set = 0, binding = 23) uniform HeDecal {
    mat4 viewProj;
    mat4 model;
    mat4 invModel;
    mat4 invViewProj;
    vec4 color;
    vec4 params;
    vec4 vp;
    vec4 sunDir;
    vec4 sunColor;
    vec4 ambient;
    vec4 camPos;
} heDecal;
void main() {
    // 36-vertex unit cube [-0.5, 0.5]³ as a triangle list from gl_VertexIndex.
    const int idx[36] = int[36](
        0,1,2, 2,1,3,  4,6,5, 5,6,7,   // -Z, +Z
        0,4,1, 1,4,5,  2,3,6, 6,3,7,   // -Y, +Y
        0,2,4, 4,2,6,  1,5,3, 3,5,7);  // -X, +X
    int c = idx[gl_VertexIndex];
    vec3 corner = vec3(float(c & 1), float((c >> 1) & 1), float((c >> 2) & 1)) - 0.5;
    gl_Position = heDecal.viewProj * heDecal.model * vec4(corner, 1.0);
}
)";

// The fragment exists in three variants. Two of them differ in ONE thing: where
// the scene depth comes from — Metal's tile mode framebuffer-fetches it out of
// G-buffer attachment 3; every other backend (and Metal's two-pass fallback)
// samples the stored depth texture. The third is the FORWARD variant for the
// backends without a G-buffer (Vulkan, D3D11, D3D12): same projection and box
// clip, but the result is shaded on the spot and blended into the lit colour
// target instead of into a base-colour attachment. All three are generated from
// this one template rather than kept as constants that drift apart.
constexpr const char* kDecalFSHead = R"(#version 450
#ifdef HE_REVERSED_Z
#define HE_IS_FAR(d) ((d) <= 0.0)
#else
#define HE_IS_FAR(d) ((d) >= 1.0)
#endif
layout(location = 0) out vec4 oGB0; // alpha-blended, writeMask RGB (metallic in .a stays)
)";
constexpr const char* kDecalDepthFetchDecl =
    "layout(input_attachment_index = 3, set = 0, binding = 22) uniform subpassInput heGBDepth;\n";
constexpr const char* kDecalDepthSampledDecl =
    "layout(set = 0, binding = 22) uniform sampler2D heGBDepth;\n";
// `uv` is computed BEFORE the depth read (the sampled variant needs it as the
// coordinate; the fetch variant does not care, and it depends only on
// gl_FragCoord and the UBO, so hoisting it changes nothing semantically).
constexpr const char* kDecalFSBodyPre = R"(layout(set = 0, binding = 19) uniform sampler2D heDecalTex;
layout(std140, set = 0, binding = 23) uniform HeDecal {
    mat4 viewProj;
    mat4 model;
    mat4 invModel;
    mat4 invViewProj;
    vec4 color;    // rgba tint
    vec4 params;   // x hasTexture, y ndc-y sign, z depth scale, w depth bias
    vec4 vp;       // xy viewport
    vec4 sunDir;   // xyz direction TO the sun — forward variant only
    vec4 sunColor; // rgb sun radiance  — forward variant only
    vec4 ambient;  // rgb ambient       — forward variant only
    vec4 camPos;   // xyz camera position — forward variant only
} heDecal;
void main() {
    vec2 uv = gl_FragCoord.xy / max(heDecal.vp.xy, vec2(1.0));
    float d = )";
constexpr const char* kDecalFSBodyPost = R"(;
    if (HE_IS_FAR(d)) discard;                   // background
    vec4 clip = vec4(uv.x * 2.0 - 1.0, (uv.y * 2.0 - 1.0) * heDecal.params.y,
                     d * heDecal.params.z + heDecal.params.w, 1.0);
    vec4 wp = heDecal.invViewProj * clip;
    vec3 P  = wp.xyz / max(wp.w, 1e-8);
    vec3 lp = (heDecal.invModel * vec4(P, 1.0)).xyz;
    if (any(greaterThan(abs(lp), vec3(0.5)))) discard; // outside the projector box
    vec4 c = heDecal.color;
    if (heDecal.params.x > 0.5)
        c *= texture(heDecalTex, lp.xz + 0.5);   // projected along the box's local Y
    if (c.a <= 0.001) discard;
    oGB0 = c;
}
)";

// The forward tail for the backends with no G-buffer. Same reconstruction and
// the same box, but the pixel is shaded here and blended into the LIT colour
// target — so it carries its own, much smaller lighting: one directional term
// plus ambient. No shadows, no point/spot lights, no GI on the decal; that is
// the documented optical deviation (docs/decals-cross-backend-plan.md §6).
//
// Two things it does differently, both forced by the derivatives: the surface
// normal comes from ddx/ddy of the reconstructed world position, and those are
// undefined in non-uniform control flow. So this variant has NO discard at all —
// background and the outside of the box fold into the alpha, and with a
// SrcAlpha/OneMinusSrcAlpha blend an alpha of 0 leaves the target untouched.
constexpr const char* kDecalFSForwardPost = R"(;
    vec4 clip = vec4(uv.x * 2.0 - 1.0, (uv.y * 2.0 - 1.0) * heDecal.params.y,
                     d * heDecal.params.z + heDecal.params.w, 1.0);
    vec4 wp = heDecal.invViewProj * clip;
    vec3 P  = wp.xyz / max(wp.w, 1e-8);
    vec3 lp = (heDecal.invModel * vec4(P, 1.0)).xyz;
    vec4 c = heDecal.color;
    if (heDecal.params.x > 0.5)
        c *= texture(heDecalTex, lp.xz + 0.5);   // projected along the box's local Y
    // Geometric normal of whatever surface the decal landed on. A degenerate
    // cross product (flat depth) would make this NaN, and NaN survives the
    // alpha multiply below — hence the explicit fallback instead of normalize().
    vec3 nr = cross(dFdx(P), dFdy(P));
    float nl = length(nr);
    vec3 N  = nl > 1e-12 ? nr / nl : vec3(0.0, 1.0, 0.0);
    N = faceforward(N, P - heDecal.camPos.xyz, N); // toward the viewer
    vec3 L = heDecal.sunDir.xyz;
    float ll = length(L);
    float ndl = ll > 1e-6 ? max(dot(N, L / ll), 0.0) : 0.0; // no sun → ambient only
    vec3 lit = c.rgb * (heDecal.ambient.rgb + heDecal.sunColor.rgb * ndl);
    // Coverage as a factor, never as control flow: background (d >= 1) and
    // everything outside the projector box multiply the alpha to zero.
    float inside = (d < 1.0 && all(lessThanEqual(abs(lp), vec3(0.5)))) ? 1.0 : 0.0;
    oGB0 = vec4(lit, c.a * inside);
}
)";

// sampled=false → the Metal tile-mode framebuffer-fetch variant (kDecalFS),
// sampled=true  → the portable variant that reads a depth TEXTURE.
// forward=true  → sampled depth AND the self-shading tail above.
// D3D11 caps a stage at 14 constant-buffer and 16 sampler slots, so the decal
// shader's canonical bindings (HeDecal 23, heDecalTex 19, heGBDepth 22) cannot
// become register(b23)/register(s19)/register(s22) — the API could never bind
// them. These pins move them to the top of the legal range, where the scene path
// (b0/b1/b3/b8/b9, t0..t7, s0..s7) has nothing, so the decal pass clobbers no
// binding it would have to restore. D3D12 has no such limit but uses the same
// numbers, so the two D3D backends share one contract
// (docs/decals-cross-backend-plan.md §6b).
constexpr uint32_t kDecalHlslUboReg   = 13; // HeDecal    (binding 23) → b13
constexpr uint32_t kDecalHlslTexReg   = 14; // heDecalTex (binding 19) → t14/s14
constexpr uint32_t kDecalHlslDepthReg = 15; // heGBDepth  (binding 22) → t15/s15

// The fragment stage's three resources, for both sampled variants.
std::vector<he::shaderc::HlslPin> kDecalHlslPins()
{
    using he::shaderc::Stage;
    return { { Stage::Fragment, 0, 23, kDecalHlslUboReg },
             { Stage::Fragment, 0, 19, kDecalHlslTexReg },
             { Stage::Fragment, 0, 22, kDecalHlslDepthReg } };
}

std::string makeDecalFS(bool sampled, bool forward = false)
{
    std::string src = kDecalFSHead;
    src += sampled ? kDecalDepthSampledDecl : kDecalDepthFetchDecl;
    src += kDecalFSBodyPre;
    src += sampled ? "texture(heGBDepth, uv).r" : "subpassLoad(heGBDepth).r";
    src += forward ? kDecalFSForwardPost : kDecalFSBodyPost;
    return src;
}
} // namespace

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::decalVertex(Backend backend)
{
    return cachedCompile(m_decalCache, static_cast<int>(backend) * 4 + 0, [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
            out = toCompiled(compileMslPinned(kDecalVS, Stage::Vertex,
                { { Stage::Vertex, 0, 23, 0 } })); // HeDecal UBO → vertex buffer 0
        else if (backend == Backend::HLSL)
            out = toCompiled(compileHlslPinned(kDecalVS, Stage::Vertex,
                { { Stage::Vertex, 0, 23, kDecalHlslUboReg } })); // HeDecal → b13
        else
            out = toCompiled(compile(kDecalVS, Stage::Vertex, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::decalFragment(Backend backend)
{
    return cachedCompile(m_decalCache, static_cast<int>(backend) * 4 + 1, [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
        {
            MslOptions opts;
            opts.framebufferFetchSubpasses = true; // heGBDepth → [[color(3)]]
            out = toCompiled(compileMslPinned(withReversedZ(makeDecalFS(/*sampled=*/false)), Stage::Fragment,
                { { Stage::Fragment, 0, 23, 0 },    // HeDecal UBO → fragment buffer 0
                  { Stage::Fragment, 0, 19, 0 } },  // decal texture → texture/sampler 0
                opts));
        }
        // Non-Metal backends have no framebuffer-fetch decal path — they use
        // decalFragmentSampled() instead.
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::decalFragmentSampled(Backend backend)
{
    return cachedCompile(m_decalCache, static_cast<int>(backend) * 4 + 2, [&]
    {
        using namespace he::shaderc;
        const std::string src = makeDecalFS(/*sampled=*/true);
        Compiled out;
        if (backend == Backend::Metal)
            // Metal's TWO-PASS fallback has no tile storage to fetch from: the depth
            // is a stored texture like everywhere else. Pinned so a hand-written
            // pipeline can bind it (UBO → buffer 0, decal tex → 0, depth → 1).
            out = toCompiled(compileMslPinned(withReversedZ(src), Stage::Fragment,
                { { Stage::Fragment, 0, 23, 0 },    // HeDecal UBO → fragment buffer 0
                  { Stage::Fragment, 0, 19, 0 },    // decal texture → texture/sampler 0
                  { Stage::Fragment, 0, 22, 1 } })); // G-buffer depth → texture/sampler 1
        else if (backend == Backend::HLSL)
            out = toCompiled(compileHlslPinned(reversedZFor(backend, src), Stage::Fragment, kDecalHlslPins()));
        else
            out = toCompiled(compile(reversedZFor(backend, src), Stage::Fragment, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::decalFragmentForward(Backend backend)
{
    return cachedCompile(m_decalCache, static_cast<int>(backend) * 4 + 3, [&]
    {
        using namespace he::shaderc;
        const std::string src = makeDecalFS(/*sampled=*/true, /*forward=*/true);
        Compiled out;
        if (backend == Backend::Metal)
            // Metal never uses this variant in the engine (it has a G-buffer), but it
            // is cross-compiled anyway so the shared tail cannot rot unnoticed.
            out = toCompiled(compileMslPinned(withReversedZ(src), Stage::Fragment,
                { { Stage::Fragment, 0, 23, 0 },
                  { Stage::Fragment, 0, 19, 0 },
                  { Stage::Fragment, 0, 22, 1 } }));
        else if (backend == Backend::HLSL)
            // The variant D3D11 and D3D12 actually draw with — pinned into their
            // bindable register range (see kDecalHlslPins).
            out = toCompiled(compileHlslPinned(reversedZFor(backend, src), Stage::Fragment, kDecalHlslPins()));
        else
            out = toCompiled(compile(reversedZFor(backend, src), Stage::Fragment, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::fullscreenVertex(Backend backend)
{
    return cachedCompile(m_fsVertCache, static_cast<int>(backend), [&]
    {
        using namespace he::shaderc;
        Compiled out;
        if (backend == Backend::Metal)
            out = toCompiled(compileMslPinned(kFullscreenVS, Stage::Vertex, {}));
        else
            out = toCompiled(compile(kFullscreenVS, Stage::Vertex, toTarget(backend)));
        return out;
    });
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::fragment(
    uint64_t sourceHash, const std::string& glsl, Backend backend)
{
    return fragmentVariant(sourceHash, glsl, backend, /*clustered=*/false);
}

std::string MaterialShaderLibrary::bindlessSource(const std::string& glsl, bool vulkan)
{
    // What reads more than a material's own 2D textures stays classic: texture arrays (their slot is a sampler2DArray),
    // the landscape weightmap and the RVT (bound per draw from the terrain), the UI backdrop.
    if (glsl.find("sampler2DArray heTexP") != std::string::npos || glsl.find("heLandscapeWeights") != std::string::npos
        || glsl.find("heRvtSample(") != std::string::npos || glsl.find("heBackdrop") != std::string::npos)
        return {};
    std::string out = glsl;
    const auto drop = [&out](const std::string& line) {
        if (const size_t at = out.find(line); at != std::string::npos) out.erase(at, line.size());
    };
    drop("layout(set = 0, binding = 2) uniform sampler2D heTex0;\n");
    for (int i = 0; i < kMatMaxGraphTextures; ++i)
        drop("layout(set = 0, binding = " + std::to_string(4 + i) + ") uniform sampler2D heTexP" + std::to_string(i) + ";\n");
    const size_t vpos = out.find("#version");
    const size_t eol  = vpos == std::string::npos ? std::string::npos : out.find('\n', vpos);
    if (eol == std::string::npos) return {};
    static_assert(offsetof(HE::GpuMaterialEntry, textures) == 8 * sizeof(uint32_t), "heBindlessSlot reads textures at word 8");
    static_assert(sizeof(HE::GpuMaterialEntry) == 80 * sizeof(uint32_t), "heBindlessSlot strides 80 words");
    // heTex0 is the draw material's base texture, else its mesh's material's (what the classic draw binds at slot 0);
    // heTexP{k} the material's graph texture k. Slot 0 of the array is white, as an empty classic slot.
    const auto at = [vulkan](uint32_t vkBinding, uint32_t metalSet, uint32_t metalBinding) {
        return "set = " + std::to_string(vulkan ? kVkBindlessSet : metalSet) + ", binding = "
             + std::to_string(vulkan ? vkBinding : metalBinding);
    };
    std::string decl =
        "#extension GL_EXT_nonuniform_qualifier : require\n"
        "layout(" + at(kVkBindlessTexturesBinding, 1, 0) + ") uniform texture2D heBindlessTextures[];\n"
        "layout(" + at(kVkBindlessClampBinding, 0, kBindlessClampSamplerBinding) + ") uniform sampler heBindlessClamp;\n"
        "layout(" + at(kVkBindlessRepeatBinding, 0, kBindlessRepeatSamplerBinding) + ") uniform sampler heBindlessRepeat;\n"
        "layout(std430, " + at(kVkBindlessTableBinding, 0, kBindlessTableBinding) + ") readonly buffer HeMaterialTable { uint w[]; } heMaterialTable;\n"
        "layout(push_constant) uniform HeBindlessDraw { uint material; uint meshMaterial; } heBindlessDraw;\n"
        "uint heBindlessSlot(uint m, uint k) { return heMaterialTable.w[m * 80u + 8u + k]; }\n"
        "uint heBindlessTex0() { uint t = heBindlessSlot(heBindlessDraw.material, 0u);\n"
        "    return t != 0u ? t : heBindlessSlot(heBindlessDraw.meshMaterial, 0u); }\n"
        "#define heTex0 sampler2D(heBindlessTextures[nonuniformEXT(heBindlessTex0())], heBindlessClamp)\n";
    for (int i = 0; i < kMatMaxGraphTextures; ++i)
        decl += "#define heTexP" + std::to_string(i) + " sampler2D(heBindlessTextures[nonuniformEXT(heBindlessSlot("
                "heBindlessDraw.material, " + std::to_string(1 + i) + "u))], heBindlessRepeat)\n";
    out.insert(eol + 1, decl);
    return out;
}

std::string MaterialShaderLibrary::shadowMaskSource(const std::string& glsl)
{
    // generateFragment emits the mask test as the first discard of main(): "    if (<mask> < <cutoff>) discard;\n".
    const size_t mainAt = glsl.find("void main() {\n");
    if (mainAt == std::string::npos) return {};
    const size_t disc = glsl.find(") discard;\n", mainAt);
    if (disc == std::string::npos) return {};
    std::string head = glsl.substr(0, mainAt);
    // No colour outputs: the shadow pass has no colour target (a declared output with no attachment is a validation warning).
    for (size_t at; (at = head.find(") out vec4 ")) != std::string::npos; )
    {
        const size_t from = head.rfind('\n', at), to = head.find('\n', at);
        head.erase(from == std::string::npos ? 0 : from + 1, to == std::string::npos ? std::string::npos : to - from);
    }
    std::string body = glsl.substr(mainAt, disc + std::string(") discard;\n").size() - mainAt);
    // The origin prologue (generateFragment: heOrgS, heRel, heOrg) only when the mask reads heRel or heOrg.
    const size_t pro = body.find("    vec3 heOrgS = ");
    if (pro != std::string::npos)
    {
        const size_t proEnd = body.find("    vec3 heOrg = ", pro);
        const size_t lineEnd = proEnd == std::string::npos ? std::string::npos : body.find('\n', proEnd);
        if (lineEnd != std::string::npos)
        {
            const std::string rest = body.substr(lineEnd + 1);
            if (rest.find("heRel") == std::string::npos && rest.find("heOrg") == std::string::npos)
                body.erase(pro, lineEnd + 1 - pro);
        }
    }
    // The test sits at main()'s top level, so main's own brace is the only one left open; anything else is not a cut we know.
    if (std::count(body.begin(), body.end(), '{') != std::count(body.begin(), body.end(), '}') + 1) return {};
    return head + body + "}\n";
}

std::string MaterialShaderLibrary::visibilitySource(const std::string& glsl, bool vulkan)
{
    // generateFragment's varying block, in this order; every graph declares all six.
    static const char* kIns[] = {
        "layout(location = 0) in vec3 vNormal;\n",   "layout(location = 1) in vec3 vColor;\n",
        "layout(location = 2) in vec2 vUV;\n",       "layout(location = 3) in vec3 vWorldPos;\n",
        "layout(location = 4) in vec3 vWorldLo;\n",  "layout(location = 5) flat in vec3 vWorldHi;\n" };
    static const char* kGlobals[] = {
        "vec3 vNormal;\n", "vec3 vColor;\n", "vec2 vUV;\n", "vec3 vWorldPos;\n", "vec3 vWorldLo;\n", "vec3 vWorldHi;\n" };
    std::string src = glsl;
    for (int i = 0; i < 6; ++i)
    {
        const size_t at = src.find(kIns[i]);
        if (at == std::string::npos) return {};
        src.replace(at, std::strlen(kIns[i]), kGlobals[i]);
    }
    const size_t mainAt = src.find("void main() {");
    if (mainAt == std::string::npos || src.find("void main() {", mainAt + 1) != std::string::npos) return {};
    src.replace(mainAt, std::strlen("void main() {"), "void heMatMain() {");
    for (size_t at; (at = src.find("gl_FragCoord.z")) != std::string::npos; ) src.replace(at, 14, "heVisFragZ");
    // Declarations after the version line (the globals above must precede the body; these go right before heMatMain).
    // Metal: the ID is one uint ((list entry << 7 | triangle) + 1) and the arena's records find the triangle. Vulkan (set 2, its
    // own pipeline layout): two uints, x = the cluster draw's command + 1 (the selection's five uints {count, 1, first index,
    // 0, instance}), y = gl_PrimitiveID within it; the cull's {mvp, model} of the instance.
    const std::string decl = vulkan
        ? "float heVisFragZ;\n"
          "layout(set = 2, binding = 0) uniform usampler2D heVisId;\n"
          "layout(std430, set = 2, binding = 1) readonly buffer HeVisCmds { uint d[]; } heVisCmd;\n"
          "layout(std430, set = 2, binding = 2) readonly buffer HeVisIdx { uint i[]; } heVisIdx;\n"
          "layout(std430, set = 2, binding = 3) readonly buffer HeVisVerts { float d[]; } heVisV;\n"
          "layout(std430, set = 2, binding = 4) readonly buffer HeVisInst { mat4 m[]; } heVisInst;\n"
          "layout(std140, set = 2, binding = 5) uniform HeVisR { vec4 color; vec2 size; uint slotStart; uint slotCap; } heVisR;\n"
        : "float heVisFragZ;\n"
        "layout(set = 0, binding = 70, r32ui) uniform readonly uimage2D heVisId;\n"
        "layout(std430, set = 0, binding = 71) readonly buffer HeVisList { uvec2 e[]; } heVisList;\n"
        "struct HeVisCluster { vec4 cull; vec4 self; vec4 parent; float selfError; float parentError;\n"
        "                      uint firstIndex; uint triangles; uint section; uint pad0; uint pad1; uint pad2; };\n"
        "layout(std430, set = 0, binding = 72) readonly buffer HeVisCl { HeVisCluster c[]; } heVisCl;\n"
        "layout(std430, set = 0, binding = 73) readonly buffer HeVisIdx { uint i[]; } heVisIdx;\n"
        "layout(std430, set = 0, binding = 74) readonly buffer HeVisVerts { float d[]; } heVisV;\n"
        "layout(std430, set = 0, binding = 75) readonly buffer HeVisInst { vec4 g[]; } heVisInst;\n"
        "layout(std140, set = 0, binding = 76) uniform HeVisR { mat4 vp; vec2 size; uint slotStart; uint slotCap; vec4 color; } heVisR;\n";
    src.insert(src.find("void heMatMain() {"), decl);
    // The varyings of triangle `heId` at this pixel, with perspective barycentrics from the raster matrix (MetalRenderer's
    // heBary, values only). main() runs the material once per distinct triangle of the 2x2 quad, every lane evaluating
    // that triangle's plane at its own pixel and only its owner keeping the result: the material's implicit derivatives
    // are then exactly the rasteriser's (one triangle's plane, also at silhouettes and where the UV gradient jumps from
    // one triangle to the next). A quad of one triangle, the common case, runs it once.
    src += vulkan ? R"GLSL(
void heVisSetup(uvec2 heId) {
    vNormal = vec3(0.0, 1.0, 0.0); vColor = heVisR.color.rgb; vUV = vec2(0.0);
    vWorldPos = vec3(0.0); vWorldLo = vec3(0.0); vWorldHi = vec3(0.0); heVisFragZ = 0.0;
    uint c = (heId.x - 1u) * 5u;
    uint tri = heVisCmd.d[c + 2u] + heId.y * 3u;
    mat4 mvp = heVisInst.m[heVisCmd.d[c + 4u] * 2u], model = heVisInst.m[heVisCmd.d[c + 4u] * 2u + 1u];
    vec3 P[3]; vec3 N[3]; vec2 T[3]; vec4 C[3];
    for (int k = 0; k < 3; ++k) {
        int b = int(heVisIdx.i[tri + uint(k)]) * 8;
        P[k] = vec3(heVisV.d[b], heVisV.d[b + 1], heVisV.d[b + 2]);
        N[k] = vec3(heVisV.d[b + 3], heVisV.d[b + 4], heVisV.d[b + 5]);
        T[k] = vec2(heVisV.d[b + 6], heVisV.d[b + 7]);
        C[k] = mvp * vec4(P[k], 1.0);
    }
    vec2 ndc = vec2(gl_FragCoord.x / heVisR.size.x * 2.0 - 1.0, gl_FragCoord.y / heVisR.size.y * 2.0 - 1.0);
)GLSL" : R"GLSL(
void heVisSetup(uint heId) {
    vNormal = vec3(0.0, 1.0, 0.0); vColor = heVisR.color.rgb; vUV = vec2(0.0);
    vWorldPos = vec3(0.0); vWorldLo = vec3(0.0); vWorldHi = vec3(0.0); heVisFragZ = 0.0;
    uvec2 e = heVisList.e[(heId - 1u) >> 7u];
    uint tri = heVisCl.c[e.y].firstIndex + ((heId - 1u) & 127u) * 3u;
    mat4 model = transpose(mat4(heVisInst.g[e.x * 9u], heVisInst.g[e.x * 9u + 1u], heVisInst.g[e.x * 9u + 2u],
                                vec4(0.0, 0.0, 0.0, 1.0)));
    vec3 P[3]; vec3 N[3]; vec2 T[3]; vec4 C[3];
    for (int k = 0; k < 3; ++k) {
        int b = int(heVisIdx.i[tri + uint(k)]) * 8;
        P[k] = vec3(heVisV.d[b], heVisV.d[b + 1], heVisV.d[b + 2]);
        N[k] = vec3(heVisV.d[b + 3], heVisV.d[b + 4], heVisV.d[b + 5]);
        T[k] = vec2(heVisV.d[b + 6], heVisV.d[b + 7]);
        C[k] = heVisR.vp * (model * vec4(P[k], 1.0));
    }
    vec2 ndc = vec2(gl_FragCoord.x / heVisR.size.x * 2.0 - 1.0, 1.0 - gl_FragCoord.y / heVisR.size.y * 2.0);
)GLSL";
    src += R"GLSL(
    vec3 invW = 1.0 / vec3(C[0].w, C[1].w, C[2].w);
    vec2 n0 = C[0].xy * invW.x, n1 = C[1].xy * invW.y, n2 = C[2].xy * invW.z;
    vec2 ea = n2 - n1, eb = n0 - n1;
    float invDet = 1.0 / (ea.x * eb.y - eb.x * ea.y);
    vec3 dx = vec3(n1.y - n2.y, n2.y - n0.y, n0.y - n1.y) * invDet * invW;
    vec3 dy = vec3(n2.x - n1.x, n0.x - n2.x, n1.x - n0.x) * invDet * invW;
    vec2 d = ndc - n0;
    float w = 1.0 / (invW.x + d.x * (dx.x + dx.y + dx.z) + d.y * (dy.x + dy.y + dy.z));
    vec3 l = w * vec3(invW.x + d.x * dx.x + d.y * dy.x, d.x * dx.y + d.y * dy.y, d.x * dx.z + d.y * dy.z);
    vec3 lp = P[0] * l.x + P[1] * l.y + P[2] * l.z;
    vWorldPos = (model * vec4(lp, 1.0)).xyz;
    vWorldLo  = mat3(model) * lp;
    vWorldHi  = model[3].xyz;
    vNormal   = mat3(model) * (N[0] * l.x + N[1] * l.y + N[2] * l.z);
    vUV       = T[0] * l.x + T[1] * l.y + T[2] * l.z;
    heVisFragZ = dot(vec3(C[0].z, C[1].z, C[2].z), l) / dot(vec3(C[0].w, C[1].w, C[2].w), l);
}
)GLSL";
    src += vulkan ? R"GLSL(
void main() {
    const uvec2 heMine = texelFetch(heVisId, ivec2(gl_FragCoord.xy), 0).xy;
    // The quad's four IDs in one order every lane agrees on, so the loop below stays quad-uniform.
    const uvec2 heQ[4] = uvec2[4](subgroupQuadBroadcast(heMine, 0u), subgroupQuadBroadcast(heMine, 1u),
                            subgroupQuadBroadcast(heMine, 2u), subgroupQuadBroadcast(heMine, 3u));
    vec4 heS0 = vec4(0.0), heS1 = vec4(0.0), heS2 = vec4(0.0);
    float heSZ = 0.0;
    for (uint q = 0u; q < 4u; ++q) {
        const uvec2 heId = heQ[q];
        if (heId.x == 0u || (q > 0u && heQ[0] == heId) || (q > 1u && heQ[1] == heId) || (q > 2u && heQ[2] == heId)) continue;
        heVisSetup(heId);
        heMatMain();
        if (heId == heMine) { heS0 = oGB0; heS1 = oGB1; heS2 = oGB2; heSZ = heVisFragZ; }
    }
    oGB0 = heS0; oGB1 = heS1; oGB2 = heS2; oGB3 = vec4(heSZ, 0.0, 0.0, 0.0);
    uint heEntry = heMine.x - 1u;
    if (heMine.x == 0u || heEntry < heVisR.slotStart || heEntry >= heVisR.slotStart + heVisR.slotCap) discard;
}
)GLSL" : R"GLSL(
void main() {
    const uint heMine = imageLoad(heVisId, ivec2(gl_FragCoord.xy)).r;
    // The quad's four IDs in one order every lane agrees on, so the loop below stays quad-uniform.
    const uvec4 heQ = uvec4(subgroupQuadBroadcast(heMine, 0u), subgroupQuadBroadcast(heMine, 1u),
                            subgroupQuadBroadcast(heMine, 2u), subgroupQuadBroadcast(heMine, 3u));
    vec4 heS0 = vec4(0.0), heS1 = vec4(0.0), heS2 = vec4(0.0);
    float heSZ = 0.0;
    for (uint q = 0u; q < 4u; ++q) {
        const uint heId = heQ[q];
        if (heId == 0u || (q > 0u && heQ[0] == heId) || (q > 1u && heQ[1] == heId) || (q > 2u && heQ[2] == heId)) continue;
        heVisSetup(heId);
        heMatMain();
        if (heId == heMine) { heS0 = oGB0; heS1 = oGB1; heS2 = oGB2; heSZ = heVisFragZ; }
    }
    oGB0 = heS0; oGB1 = heS1; oGB2 = heS2; oGB3 = vec4(heSZ, 0.0, 0.0, 0.0);
    uint heEntry = (heMine - 1u) >> 7u;
    if (heMine == 0u || heEntry < heVisR.slotStart || heEntry >= heVisR.slotStart + heVisR.slotCap) discard;
}
)GLSL";
    // The quad swaps need the subgroup extension, right after #version.
    const size_t v = src.find("#version");
    const size_t eol = v == std::string::npos ? std::string::npos : src.find('\n', v);
    if (eol == std::string::npos) return {};
    src.insert(eol + 1, "#extension GL_KHR_shader_subgroup_quad : require\n");   // subgroupQuadBroadcast
    return src;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::fragmentClustered(
    uint64_t sourceHash, const std::string& glsl, Backend backend)
{
    return fragmentVariant(sourceHash, glsl, backend, /*clustered=*/true);
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::fragmentVariant(
    uint64_t sourceHash, const std::string& glslIn, Backend backend, bool clustered, bool landscape)
{
    // Mix the source hash with the backend so each backend gets its own cache slot
    // without the two ever colliding; the clustered variant gets its own salt on
    // top (backend + 1 + 8 — never a plain variant's multiplier), the landscape one 16.
    const uint64_t salt = static_cast<uint64_t>(backend) + 1 + (clustered ? 8 : 0) + (landscape ? 16 : 0);
    const uint64_t key = sourceHash ^ (0x9E3779B97F4A7C15ULL * salt);
    if (auto it = m_fragCache.find(key); it != m_fragCache.end()) return it->second;

    using namespace he::shaderc;
    Compiled out;
    // The landscape variant: the same text with its weights read from the tile atlas (landscapeFragmentSource).
    // Metal reads the weight pages FILTERED: its inline samplers are linear and cost no sampler slot. Vulkan's images have no
    // sampler at all (see landscapeSeparateImages), and an OpenGL landscape's weight textures are made nearest.
    // The far image (HE_LS_FAR) on Metal, D3D11/D3D12 (HLSL), Vulkan (binding 62 as written) and OpenGL (by its name,
    // OpenGLLandscape::draw); HE_LS_FAR=0 leaves it out (the A/B of landscape_gpu_check and the witnesses).
    static const bool lsFar = [] { const char* e = std::getenv("HE_LS_FAR"); return !(e && *e == '0'); }();
    const std::string landscapeText = landscape ? landscapeFragmentSource(glslIn, /*separateImages=*/backend == Backend::SpirV,
                                                                          /*filtered=*/backend == Backend::Metal,
                                                                          /*farImage=*/lsFar) : std::string();
    const std::string& glsl = landscape ? landscapeText : glslIn;
    if (landscape && landscapeText.empty())
    {
        out.log = "landscapeFragment: the fragment reads heLandscapeWeights in a form the tile variant does not know";
        return m_fragCache.emplace(key, std::move(out)).first->second;
    }
    if (clustered && (backend == Backend::GLSL410 || backend == Backend::GLSLES300))
    {
        // No SSBOs below GL 4.3 / in ES 3.0. Refuse loudly: handing back the
        // window variant would let a caller asking for the wrong GL target
        // "work" without ever noticing it never clusters.
        out.log = "fragmentClustered: the clustered variant needs SSBOs; "
                  "GLSL410/GLSLES300 have none (GL 4.3+ uses Backend::GLSL430)";
        return m_fragCache.emplace(key, std::move(out)).first->second;
    }
    // HE_FOG_VOLUME (heFogVolume binding 34, heApplyFogT): Metal, GL and Vulkan — the
    // backends with an Apply/Integrate pass built (Thema 225 steps 3-5), and now HLSL
    // once its own renderer has wired the dispatch + t34 binding (step 8's
    // setHlslFogVolume — D3D11 turns it on at Initialize once EnsureFogVolumePipelines
    // succeeds; D3D12 stays off until its own step). Vulkan's flag is an instance
    // switch (setSpirvFogVolume) for the same reason: a device whose per-stage sampler
    // limit cannot hold row 34 compiles its materials without it.
    const bool fogVolume = backend == Backend::Metal || backend == Backend::GLSL410
                        || (backend == Backend::SpirV && m_spirvFogVolume)
                        || (backend == Backend::HLSL  && m_hlslFogVolume);
    const std::string injected = injectPreamble(glsl, clustered, backend == Backend::SpirV, fogVolume); // adds the lighting UBO + heLit()
    // RVT cold pages on D3D11/D3D12/Vulkan (Thema 333 step 9, counterpart of Metal step 6j above): the shared env switch,
    // and HE_RVT_COLD_FETCH picks RvtLookup.h's texelFetch/Load branch instead of Metal's sampler one (no spare sampler on
    // D3D11; Vulkan and D3D12 could afford one, but the same shader text for all three keeps the contract simple). GL stays
    // off here: it has no renderer-side cold pool/arrays from this step, so defining HE_RVT_COLD for it would statically
    // reference three unbound sampler units it never binds.
    static const bool rvtColdWin = [] { const char* e = std::getenv("HE_RVT_COLD"); return !(e && *e == '0'); }();
    // RG8 hot pool on D3D11/D3D12/Vulkan/OpenGL (Thema 333 step 10, counterpart of Metal step 6k above): the normal layer
    // keeps x and z, the surface layer keeps AO and roughness, in two channels instead of four (RvtLookup.h's
    // heRvtNormalOf rebuilds y under HE_RVT_RGNORMAL). Same env switch as Metal's, and unconditional per backend (not
    // gated on a device capability): RG8 is a mandatory render-target format on every one of these four backends, so
    // CreateRvtPool's pool format and this define can never disagree about what the pool actually holds.
    static const bool rvtPackWin = [] { const char* e = std::getenv("HE_RVT_PACK"); return !(e && *e == '0'); }();
    const auto withRvtWin = [&](const std::string& src, bool allowCold) -> std::string {
        if (src.find("heRvtSample(") == std::string::npos) return src;
        // Vulkan only: a sampler2DArray is one combined-image-sampler descriptor there regardless of texelFetch vs
        // Sample, so the three cold rows need the device to actually fit them (SetRvtColdVulkanFits, VulkanRenderer).
        // D3D11/D3D12 never set this (texelFetch/Load costs no live sampler there) and always take the branch below.
        const bool cold = allowCold && rvtColdWin && !(backend == Backend::SpirV && !s_rvtColdVulkanFits);
        if (!cold && !rvtPackWin) return src;
        std::string out2 = src;
        const size_t vpos = out2.find("#version");
        const size_t eol  = vpos == std::string::npos ? std::string::npos : out2.find('\n', vpos);
        if (eol == std::string::npos) return src;
        std::string defs;
        if (cold) defs += "#define HE_RVT_COLD 1\n#define HE_RVT_COLD_FETCH 1\n";
        if (rvtPackWin) defs += "#define HE_RVT_RGNORMAL 1\n";
        out2.insert(eol + 1, defs);
        return out2;
    };
    if (backend == Backend::Metal)
    {
        // ── Fragment sampler budget ──────────────────────────────────────────
        // Metal caps a fragment stage at 16 SAMPLERS, i.e. indices 0..15, and the
        // material pipeline is currently AT that limit:
        //   0      heTex0 (legacy/mesh texture)
        //   1-4    heTexP0..3 (node-graph project textures)
        //   6,7    DDGI irradiance / visibility  (shared with the scene pass)
        //   9,10   GI sun + local shadow masks
        //   11     CSM array          12  local point/spot shadow atlas
        //   13     landscape weightmap
        //   14     sky env cubemap    15  screen-space AO
        // A new sampler MUST reuse one of these (or a scene-pass slot the shared
        // encoder already binds, as 6/7 do) — pinning a 17th makes the whole
        // pipeline fail to build, and the renderer then falls back to built-in
        // PBR for EVERY graph material without anything looking obviously broken.
        //
        // Pin the lighting UBO to the fragment slot the engine binds it at (buffer 1;
        // SceneUniforms occupies fragment buffer 0 in the scene pass), and the material
        // texture (set 0, binding 2 in canonical GLSL) to texture/sampler 0 — the slot the
        // geometry loop already binds per draw (material/mesh texture + linear sampler).
        std::vector<MslPin> pins;
        pins.reserve(25); // 22 fixed below (21 + the fog volume) + up to 3 clustered buffers
        pins.insert(pins.end(),
            { { Stage::Fragment, 0, 0, static_cast<uint32_t>(kMetalLightingBufferIndex) },
              { Stage::Fragment, 0, 2, 0 },     // legacy/mesh texture → texture/sampler 0
              { Stage::Fragment, 0, 3, 2 },     // HeParams UBO → fragment buffer 2
              // HeUI (D5 Schicht 1) → fragment buffer 3, filled per QUAD by the UI
              // pass. Pinned unconditionally, like the project textures below:
              // only a UserInterface-domain graph declares the block at all, so a
              // mesh draw never reaches an unbound buffer 3.
              { Stage::Fragment, 0, 8, 3 },
              // heBackdrop (D5 Schicht 1) → fragment texture/sampler 5: the UI
              // pass's snapshot of what it had already drawn. Only a Backdrop
              // node in the UI domain declares it.
              { Stage::Fragment, 0, 9, 5 },
              // Node-graph project textures heTexP0..3 (GLSL binding 4..7) → MSL
              // texture/sampler 1..4. Pinned unconditionally (harmless when unused).
              { Stage::Fragment, 0, 4, 1 },
              { Stage::Fragment, 0, 5, 2 },
              { Stage::Fragment, 0, 6, 3 },
              { Stage::Fragment, 0, 7, 4 },
              // GI screen-space shadow masks (preamble bindings 10/11) → MSL
              // texture/sampler 5/8 — the SAME slots the built-in scene
              // pipeline reads these exact masks at (shared encoder, per-frame
              // binds serve both; ssr-plan P0: the old separate 9/10 pins were
              // redundant copies and blocked the last two sampler slots).
              { Stage::Fragment, 0, 10, 5 },
              { Stage::Fragment, 0, 11, 8 },
              // CSM depth array for the GI-off fallback (preamble binding 12)
              // → MSL texture/sampler 11 (next free slot after the GI masks).
              { Stage::Fragment, 0, 12, 11 },
              // Local (point/spot) shadow atlas (preamble binding 13) → MSL
              // texture/sampler 12 — the SAME pin the scene passes bind the
              // atlas at for the built-in shaders, so no per-draw rebinding.
              { Stage::Fragment, 0, 13, 12 },
              // Landscape layer weightmap (preamble binding 14) → MSL
              // texture/sampler 13. Bound PER DRAW from the terrain chunk's
              // parent landscape (not per material), so two landscapes can share
              // one material and still carry their own paint.
              { Stage::Fragment, 0, 14, 13 },
              // Sky environment cubemap (preamble binding 15) → MSL 14, and the
              // screen-space AO result (binding 16) → MSL 15. Both are per-FRAME
              // state pinned once on the encoder, like the GI/CSM slots above.
              { Stage::Fragment, 0, 15, 14 },
              { Stage::Fragment, 0, 16, 15 },
              // DDGI probe atlases (bindings 17/18) → MSL 6/7, NOT 16/17: Metal
              // caps a fragment stage at 16 SAMPLERS (0..15), and slots 0-4 +
              // 9-15 are already spoken for — pinning these any higher makes the
              // whole material pipeline fail to build, silently dropping every
              // graph material back to the built-in PBR shader.
              // 6/7 are where the SCENE pass already binds these exact two
              // atlases for the built-in shaders, and both pipelines share one
              // encoder, so the material pipeline just reads them in place.
              { Stage::Fragment, 0, 17, 6 },
              { Stage::Fragment, 0, 18, 7 },
              // FORWARD reflection results (bindings 31/32) → MSL 9/10, the two
              // slots freed by moving the GI masks onto the built-in pipeline's
              // 5/8 above. Per-frame binds shared with the built-in shaders.
              { Stage::Fragment, 0, 31, 9 },
              { Stage::Fragment, 0, 32, 10 },
              // Cloud-shadow transmittance map (binding 33) → MSL TEXTURE 16.
              // Textures go up to 30; only SAMPLERS are capped at 16 — this one
              // uses an inline constexpr sampler (kMaterialMslOptions below), so
              // the sampler budget stays untouched. Per-frame bind shared with
              // the built-in shaders (fragmentMain's cloudShadowTex, slot 16).
              { Stage::Fragment, 0, 33, 16 },
              // Froxel fog volume (binding 34, only declared when injectPreamble defines
              // HE_FOG_VOLUME — Metal's material variants) → MSL TEXTURE 17, the next free
              // index; texelFetch + the inline constexpr sampler, no sampler slot.
              { Stage::Fragment, 0, 34, static_cast<uint32_t>(kMetalFogVolumeTextureIndex) },
              // Runtime Virtual Textures (RvtLookup.h, Thema 333): the page table (40) and the three pool arrays (41..43)
              // → MSL TEXTURES 18..21, read with texelFetch (.read) only. Like the cloud-shadow map they take an inline
              // constexpr sampler (kMaterialMslOptions), because SPIRV-Cross declares a sampler for a fetch-only combined
              // sampler too and the stage is AT the 16-sampler cap. Bound per draw for a material that owns a table
              // (MetalRenderer::BindRvtForDraw), inert 1x1 defaults otherwise (BindMaterialPreambleSlots). Index 17 is
              // heFogVolume's (above), so RVT starts one higher than it used to.
              { Stage::Fragment, 0, 40, 18 },
              { Stage::Fragment, 0, 41, 19 },
              { Stage::Fragment, 0, 42, 20 },
              { Stage::Fragment, 0, 43, 21 },
              // The cold pool's three block-compressed arrays (step 6j): textures 22..24, inline samplers like the four above.
              { Stage::Fragment, 0, 44, 22 },
              { Stage::Fragment, 0, 45, 23 },
              { Stage::Fragment, 0, 46, 24 } });
        // Clustered variant: the three light lists are BUFFERS, so the sampler
        // budget above is untouched. Fragment buffers 4/5/6 — free in the scene
        // pass (fragmentMain reads 0 and 3), and the slots the clustered
        // deferred resolve already uses for the same three lists.
        if (clustered)
        {
            pins.push_back({ Stage::Fragment, 0, 24, static_cast<uint32_t>(kMetalClusterLightsBufferIndex) });
            pins.push_back({ Stage::Fragment, 0, 25, static_cast<uint32_t>(kMetalClusterGridBufferIndex) });
            pins.push_back({ Stage::Fragment, 0, 26, static_cast<uint32_t>(kMetalClusterIndexBufferIndex) });
        }
        // The RVT feedback buffer (binding 47, declared only under HE_RVT_FEEDBACK) → fragment buffer 7 (MetalRenderer::
        // kRvtFeedbackBufferIndex, bound on every material encoder by BindMaterialPreambleSlots).
        pins.push_back({ Stage::Fragment, 0, 47, 7 });
        // The landscape variant (landscapeFragmentSource): LsGlobals on fragment buffer 20, where MetalLandscape binds it anyway; the
        // slot table on texture 13 (heLandscapeWeights', which this variant does not declare), the tile and coarse weight pages on
        // 25-30, the last free ones. All seven are read with texelFetch and take inline samplers: the stage has no sampler slot left.
        MslOptions mslOpts = kMaterialMslOptions();
        if (landscape)
        {
            pins.push_back({ Stage::Fragment, 0, 50, 20 });
            pins.push_back({ Stage::Fragment, 0, 51, 13 });
            for (uint32_t i = 0; i < 6; ++i) pins.push_back({ Stage::Fragment, 0, 52 + i, 25 + i });
            for (uint32_t b = 51; b <= 57; ++b) mslOpts.constexprLinearSamplers.push_back({ 0u, b });
            // The far image (HE_LS_FAR) on texture 31, read filtered through its mips by an inline sampler. Apple GPUs and the Mac
            // family take 128 textures a stage (31 was the old argument table's end, which "25-30, the last free ones" above meant).
            pins.push_back({ Stage::Fragment, 0, 62, 31 });
            mslOpts.constexprMipLinearSamplers.push_back({ 0u, 62u });
        }
        // Visibility resolve (visibilitySource): the ID on texture 32 (read only, no sampler), the arena on buffers 21..26.
        if (glsl.find("heVisId") != std::string::npos)
        {
            pins.push_back({ Stage::Fragment, 0, 70, 32 });
            for (uint32_t i = 0; i < 6; ++i) pins.push_back({ Stage::Fragment, 0, 71 + i, 21 + i });
        }
        // Bindless variant (bindlessSource): the two shared samplers take heTex0's and heTexP0's sampler slots 0/1 (the variant
        // declares neither), the material table fragment buffer 9, the draw's ids (push constant) buffer 10, and set 1, the
        // texture array, becomes the argument buffer at buffer 8.
        if (glsl.find("heBindlessTextures") != std::string::npos)
        {
            pins.push_back({ Stage::Fragment, 0, kBindlessClampSamplerBinding, 0 });
            pins.push_back({ Stage::Fragment, 0, kBindlessRepeatSamplerBinding, 1 });
            pins.push_back({ Stage::Fragment, 0, kBindlessTableBinding, static_cast<uint32_t>(kMetalBindlessTableBufferIndex) });
            mslOpts.bindlessArgBuffer  = kMetalBindlessArgBufferIndex;
            mslOpts.pushConstantBuffer = kMetalBindlessDrawBufferIndex;
        }
        // The RVT lookup may read cold (block-compressed) pages on Metal: HE_RVT_COLD declares the three cold arrays and the branch
        // (RvtLookup.h). HE_RVT_COLD=0 leaves it out of the shader (the hot-only A/B, and a Mac without ASTC sampling).
        static const bool rvtCold = [] { const char* e = std::getenv("HE_RVT_COLD"); return !(e && *e == '0'); }();
        // HE_RVT_RGNORMAL: the pool keeps the normal as x and z in two channels (step 6k); HE_RVT_PACK=0 keeps the three-channel pool.
        static const bool rvtPack = [] { const char* e = std::getenv("HE_RVT_PACK"); return !(e && *e == '0'); }();
        // HE_RVT_FEEDBACK: the lookup reports the pages pixels want (MetalRenderer harvests them); 0 = the camera square alone.
        static const bool rvtFeedback = [] { const char* e = std::getenv("HE_RVT_FEEDBACK"); return !(e && *e == '0'); }();
        if ((rvtCold || rvtPack || rvtFeedback) && injected.find("heRvtSample(") != std::string::npos)
        {
            std::string withCold = injected;
            const size_t vpos = withCold.find("#version");
            const size_t eol  = vpos == std::string::npos ? std::string::npos : withCold.find('\n', vpos);
            std::string defs;
            if (rvtCold) defs += "#define HE_RVT_COLD 1\n";
            if (rvtPack) defs += "#define HE_RVT_RGNORMAL 1\n";
            if (rvtFeedback) defs += "#define HE_RVT_FEEDBACK 1\n";
            // HE_RVT_FEEDBACK_VERTICAL=1: vertical faces report pages again (RvtLookup.h), the A/B of leaving them out.
            static const bool rvtVertical = [] { const char* e = std::getenv("HE_RVT_FEEDBACK_VERTICAL"); return e && *e == '1'; }();
            if (rvtVertical) defs += "#define HE_RVT_FEEDBACK_VERTICAL 1\n";
            // A fragment that writes the feedback buffer has a side effect, so its depth test would come AFTER it: every hidden
            // fragment ran the whole material and reported pages nobody sees (the ground's skirts under the ground among them).
            // Tested first, only what is seen runs (the tile ground's G-buffer pass: 5.2 -> 4.0 ms, topic 355). Not for a fragment
            // that discards or writes its own depth: the test would have stored the depth already. HE_RVT_FEEDBACK_EARLY=0: the A/B.
            static const bool earlyTests = [] { const char* e = std::getenv("HE_RVT_FEEDBACK_EARLY"); return !(e && *e == '0'); }();
            if (rvtFeedback && earlyTests && withCold.find("discard") == std::string::npos && withCold.find("gl_FragDepth") == std::string::npos)
                defs += "layout(early_fragment_tests) in;\n";
            if (eol != std::string::npos) withCold.insert(eol + 1, defs);
            out = toCompiled(compileMslPinned(withCold, Stage::Fragment, pins, mslOpts));
        }
        else
            out = toCompiled(compileMslPinned(injected, Stage::Fragment, pins, mslOpts));
    }
    else if (backend == Backend::HLSL)
    {
        // ── Fragment sampler budget, D3D edition ─────────────────────────────
        // Same wall as Metal above, different bricks. SPIRV-Cross maps GLSL
        // `binding = N` straight onto `register(sN)`, and shader model 5.0 stops
        // at s15 — so the preamble's bindings 16, 17, 18, 31, 32 and 33 land on
        // registers that do not exist and FXC rejects the whole shader with
        // X4509. Unpinned, NO node-graph material compiles on D3D11 or D3D12:
        // every one of them falls back to built-in PBR, logged once as "A4
        // material PS compile failed". It stays hidden because the cross-compile
        // SUCCEEDS — `Result::ok` only means SPIRV-Cross emitted HLSL; the
        // rejection happens one step later, inside D3DCompile. The register
        // test in test_material_graph.cpp is the net for that on macOS/Linux,
        // the FXC test there the proof on Windows.
        //
        // The budget is exactly full, which is why this is a fixed list and
        // not a heuristic. Seventeen combined samplers can be live in one
        // fragment, sixteen registers exist:
        //     2        heTex0                  4..7  heTexP0..3
        //     10,11    GI sun / local masks    12    CSM array
        //     13       local shadow atlas      14    landscape weightmap
        //     15       sky env cubemap         16    screen-space AO
        //     17,18    DDGI irradiance / vis.  31,32 forward SSR / GI refl
        //     33       cloud-shadow transmittance
        // Ten already sit below s16 and keep their number; six move onto the
        // free registers below the cap (s1, s3, s8, s9, s14 and s0) — the
        // numbers claude/backend-parity-p1 (5e52d64e) chose, so the two lines
        // of work agree on the contract when they meet. That left NO register
        // for the seventeenth, heLandscapeWeights, and a wired Landscape Layer
        // Blend failed with X4500 "overlapping register semantics not yet
        // implemented 's14'" on D3D11 and D3D12 alike (Windows CI run
        // 35217490668, 17.09.2026).
        //
        // The seventeenth fits because heAO does not need a sampler at all: the
        // preamble reads it with texelFetch (see its declaration), which SPIRV-
        // Cross emits as Texture2D.Load — no SamplerState in the .Sample sense.
        // SPIRV-Cross still DECLARES `_heAO_sampler`, because a GLSL sampler2D
        // is a texture-sampler pair by type, but nothing references it, and FXC
        // only refuses two LIVE users on one register (X4500); a dead declaration
        // beside a live one it accepts (measured on the same CI run: the sweep's
        // unwired blend, dead weightmap sampler on the live s14). So s0 carries
        // heLandscapeWeights' live sampler and heAO's dead one, and the register
        // test in test_material_graph.cpp asserts exactly that rule — no two
        // live samplers on one register — instead of an exception list.
        //
        // TEXTURES are not the constraint (t0..t127), so every SRV keeps its
        // binding number and the renderers' t-register binds (t2, t4..t7,
        // t10/t11, t14) stay readable against the GLSL; only the SAMPLER half
        // moves. D3D11 reads an unbound sampler slot as the default state, so
        // the moved ones cost it nothing. D3D12 is stricter: the shader
        // statically references t13..t18/t31..t33 and s0/s1/s3/s8/s9/s13/s14/
        // s15, and CreateGraphicsPipelineState rejects a PSO whose root
        // signature does not cover every one of them (E_INVALIDARG, "Root
        // Signature doesn't match Pixel Shader"). The material root signature
        // (D3D12MaterialRootSignature.h, Thema 56) covers them as static
        // samplers + null SRVs; he_tests proves both verdicts on a WARP device.
        //
        // The same dead-beside-live shape still exists in the UI domain:
        // heBackdrop (binding 9) shares s9 with heGIReflFwd, which is dead there
        // (no heLitP call). Reading heSSRFwd/heGIReflFwd with texelFetch as well
        // would retire that one too; the structural answer for all of them is
        // separate textures and shared samplers in the preamble (parity-p1
        // 9c72cbe7), a change to every backend's binding code.
        static const std::vector<he::shaderc::HlslPin> kHlslMaterialPins = {
            //          stage             set  bind  reg  sampler
            { Stage::Fragment, 0,  2,  2 },     // heTex0
            { Stage::Fragment, 0,  4,  4 },     // heTexP0
            { Stage::Fragment, 0,  5,  5 },     // heTexP1
            { Stage::Fragment, 0,  6,  6 },     // heTexP2
            { Stage::Fragment, 0,  7,  7 },     // heTexP3
            { Stage::Fragment, 0, 10, 10 },     // heGIShadow
            { Stage::Fragment, 0, 11, 11 },     // heGILocal
            { Stage::Fragment, 0, 12, 12 },     // heCsm
            { Stage::Fragment, 0, 13, 13 },     // heLocalShadow
            { Stage::Fragment, 0, 15, 15 },     // heSkyEnv
            // ── the seven that have to move (SRV stays, sampler goes below s16) ──
            { Stage::Fragment, 0, 14, 14,  0 }, // heLandscapeWeights → s0 (live)
            { Stage::Fragment, 0, 16, 16,  0 }, // heAO           → s0 (declared, never used: texelFetch)
            { Stage::Fragment, 0, 17, 17,  1 }, // heGIIrradiance → s1
            { Stage::Fragment, 0, 18, 18,  3 }, // heGIVisibility → s3
            { Stage::Fragment, 0, 31, 31,  8 }, // heSSRFwd       → s8
            { Stage::Fragment, 0, 32, 32,  9 }, // heGIReflFwd    → s9
            { Stage::Fragment, 0, 33, 33, 14 }, // heCloudShadow  → s14
            // heFogVolume (Thema 225 step 8): t34, no sampler (heFogFetch reads it with
            // texelFetch only, like heAO's t16) — a pin SPIRV-Cross ignores on every
            // compile where HE_FOG_VOLUME is undefined and the shader never declares
            // binding 34 (m_hlslFogVolume false), so this line is harmless everywhere
            // until a backend turns the flag on.
            { Stage::Fragment, 0, 34, 34 },     // heFogVolume
            // Runtime Virtual Textures (RvtLookup.h): the page table and the three pool arrays, read with texelFetch only.
            // SPIRV-Cross still declares a SamplerState for each (a GLSL sampler2D is a pair), so the four dead ones go
            // on s0 beside heAO's, exactly the shape FXC accepts; no live sampler, no new register below s16.
            { Stage::Fragment, 0, 40, 40,  0 }, // heRvtTable
            { Stage::Fragment, 0, 41, 41,  0 }, // heRvtAlbedo
            { Stage::Fragment, 0, 42, 42,  0 }, // heRvtNormal
            { Stage::Fragment, 0, 43, 43,  0 }, // heRvtSurface
            // The cold pool's three BC7 arrays (Thema 333 step 9): same shape as the four above, texelFetch/Load only
            // (HE_RVT_COLD_FETCH), so the same dead sampler on s0 covers them — no new register below s16.
            { Stage::Fragment, 0, 44, 44,  0 }, // heRvtAlbedoC
            { Stage::Fragment, 0, 45, 45,  0 }, // heRvtNormalC
            { Stage::Fragment, 0, 46, 46,  0 }, // heRvtSurfaceC
        };
        // Clustered variant: three SRVs and NO sampler, so the table above is
        // untouched. Pinned to their binding numbers (what SPIRV-Cross would
        // pick anyway) to make the contract explicit: t24 lights, t25 grid,
        // t26 index list. SPIRV-Cross emits a readonly std430 block as
        // ByteAddressBuffer, not StructuredBuffer — D3D11 must bind RAW views
        // (D3D11_BUFFEREX_SRV_FLAG_RAW); the built-in shader's structured
        // t18..t20 cannot be reused as they are. D3D12 root SRVs take either.
        std::vector<he::shaderc::HlslPin> pins;
        pins.reserve(kHlslMaterialPins.size() + 3); // + the clustered variant's 3 SRVs below
        pins.insert(pins.end(), kHlslMaterialPins.begin(), kHlslMaterialPins.end());
        if (clustered)
        {
            pins.push_back({ Stage::Fragment, 0, 24, 24 }); // HeClusterLights → t24
            pins.push_back({ Stage::Fragment, 0, 25, 25 }); // HeClusterGrid   → t25
            pins.push_back({ Stage::Fragment, 0, 26, 26 }); // HeClusterIdx    → t26
        }
        if (landscape)
        {
            // The landscape variant (landscapeFragmentSource): LsGlobals where the D3D landscape classes bind theirs (b12), the
            // slot table and the six weight pages above everything a material binds (t48, t50..t55; the material's own rows end
            // at t46). All seven are read with texelFetch alone, so their SamplerStates are dead and share s0 with heAO's.
            pins.push_back({ Stage::Fragment, 0, 50, kHlslLandscapeGlobalsReg });
            pins.push_back({ Stage::Fragment, 0, 51, kHlslLandscapeFirstSrv + 1, 0 });   // heLsSlotTable
            for (int p = 0; p < 3; ++p)
            {
                pins.push_back({ Stage::Fragment, 0, static_cast<uint32_t>(52 + p), static_cast<uint32_t>(kHlslLandscapeFirstSrv + 3 + p), 0 });   // heLsTileWeights
                pins.push_back({ Stage::Fragment, 0, static_cast<uint32_t>(55 + p), static_cast<uint32_t>(kHlslLandscapeFirstSrv + 6 + p), 0 });   // heLsCoarseWeights
            }
            // The far image (HE_LS_FAR) behind them on t56, read FILTERED through its mips: the one live sampler on s0. This variant
            // replaces heLandscapeWeights, s0's live user in every other material, so only dead SamplerStates share it here. D3D12's
            // static s0 is linear + mips, clamped; D3D11Landscape::drawPatches binds the far image's own sampler there.
            pins.push_back({ Stage::Fragment, 0, 62, kHlslLandscapeFirstSrv + 9, 0 });   // heLsFarImage
        }
        out = toCompiled(compileHlslPinned(withRvtWin(injected, /*allowCold=*/true), Stage::Fragment, pins));
    }
    else if (backend == Backend::GLSL430 && clustered)
    {
        // GL 4.3: the three lists move down to SSBO bindings 4/5/6 — 24..26
        // would be a compile error on a driver at GL 4.3's guaranteed 8
        // bindings. Uniform blocks and samplers lose their binding (the GL
        // renderer binds them by name, exactly as for GLSL410).
        out = toCompiled(compileGlslPinned(withRvtWin(injected, /*allowCold=*/false), Stage::Fragment,
            { { Stage::Fragment, 0, 24, static_cast<uint32_t>(kGlClusterLightsSsboBinding) },
              { Stage::Fragment, 0, 25, static_cast<uint32_t>(kGlClusterGridSsboBinding) },
              { Stage::Fragment, 0, 26, static_cast<uint32_t>(kGlClusterIndexSsboBinding) } }));
    }
    else
    {
        // Vulkan: the cold BC7 arrays (step 9), same texelFetch branch as HLSL above (rvtFit: the Vulkan descriptor-count
        // sweep in test_material_graph grows from 21 to 24 bindings with HE_RVT_COLD on). OpenGL (GLSL410/430/ES300) gets
        // no HE_RVT_COLD (no cold pool/arrays on that backend), but DOES get HE_RVT_RGNORMAL (step 10): the GL hot pool
        // packs normal/surface the same way as the other three.
        const std::string src = withRvtWin(injected, /*allowCold=*/backend == Backend::SpirV);
        out = toCompiled(compile(src, Stage::Fragment, toTarget(backend)));
    }
    return m_fragCache.emplace(key, std::move(out)).first->second;
}
// ─── Volumetric fog kernels (Thema 225) ──────────────────────────────────────
// Sources: FogVolumeShaderSource.h. The inject kernel includes the REAL lighting
// preamble (heCsmShadow & co.), which is fragment-flavoured: a few helpers read
// gl_FragCoord and dFdx/dFdy, and glslang rejects those in a compute shader even
// when nothing calls them. Three stub macros defined BEFORE the preamble make it
// compile as compute without touching a line of it (heLitP & friends are never
// reached from the kernel and are dead-stripped).
namespace
{
constexpr const char* kComputeStubs =
    "#define gl_FragCoord vec4(0.0)\n"
    "#define dFdx(x) ((x) * 0.0)\n"
    "#define dFdy(x) ((x) * 0.0)\n"
    "#define HE_SHADOW_PCF_R 0\n";
} // namespace

std::string MaterialShaderLibrary::fogInjectGlsl()
{
    return std::string("#version 450\n") + kComputeStubs
         + "layout(local_size_x = 8, local_size_y = 8, local_size_z = 4) in;\n"
         + kLightingPreamble + FogShaderSource::kFogVolBlock
         + FogShaderSource::kInjectBody + FogShaderSource::kInjectMain;
}

std::string MaterialShaderLibrary::fogIntegrateGlsl()
{
    return std::string(FogShaderSource::kIntegrateSource) + FogShaderSource::kFogVolBlock
         + FogShaderSource::kIntegrateMain;
}

std::string MaterialShaderLibrary::fogApplyGlsl()
{
    return std::string(FogShaderSource::kApplySource) + FogShaderSource::kFogVolBlock
         + FogShaderSource::kApplyMain;
}

// ─── GL fragment-path kernels (Thema 225 step 4) ─────────────────────────────
// A real fragment shader (unlike Metal's compute path), so no compute stubs:
// gl_FragCoord is legitimately available to the shared heCsmShadow/
// heCloudShadowFactor/heLocalShadowFactor functions kLightingPreamble brings in.
std::string MaterialShaderLibrary::fogInjectGlslGL()
{
    return std::string("#version 450\n") + kLightingPreamble + FogShaderSource::kFogVolBlock
         + FogShaderSource::kInjectBodyGL + FogShaderSource::kInjectMainGL;
}

std::string MaterialShaderLibrary::fogIntegrateGlslGL()
{
    return std::string(FogShaderSource::kIntegrateSourceGL) + FogShaderSource::kFogVolBlock
         + FogShaderSource::kIntegrateMainGL;
}

std::string MaterialShaderLibrary::fogApplyGlslGL()
{
    return std::string(FogShaderSource::kApplySourceGL) + FogShaderSource::kFogVolBlock
         + FogShaderSource::kApplyMain;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::fogInject(Backend backend)
{
    const int key = static_cast<int>(backend) * 4;
    if (auto it = m_fogCache.find(key); it != m_fogCache.end()) return it->second;
    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(fogInjectGlsl(), Stage::Compute,
            { { Stage::Compute, 0, 0,  static_cast<uint32_t>(kMetalLightingBufferIndex) }, // HeLighting
              { Stage::Compute, 0, 36, 0 },    // HeFogVol
              { Stage::Compute, 0, 12, 11 },   // CSM array
              { Stage::Compute, 0, 13, 12 },   // local shadow atlas
              { Stage::Compute, 0, 15, 14 },   // sky env cube
              { Stage::Compute, 0, 33, 16 },   // cloud shadow (inline sampler)
              { Stage::Compute, 0, 35, 3 },    // SkyNoise3D
              { Stage::Compute, 0, 37, 4 },    // history
              { Stage::Compute, 0, 38, 5 } },  // output image
            kMaterialMslOptions()));
    else if (backend == Backend::GLSL410)
        // One fullscreen quad per Z slice (OpenGLRenderer::RenderFogVolume): no
        // explicit pins needed, GL binds HeLighting/HeFogVol/heFogNoise/heFogHistory
        // by NAME (glUniformBlockBinding / glUniform1i), like every other GL program.
        out = toCompiled(compile(fogInjectGlslGL(), Stage::Fragment, Target::Glsl410));
    else if (backend == Backend::SpirV)
        // Vulkan semantics ARE the source's semantics: canonical set 0 bindings, no pins
        // (VulkanRenderer::EnsureFogPipelines writes the descriptor layout to match).
        out = toCompiled(compile(fogInjectGlsl(), Stage::Compute, Target::SpirvBinary));
    else if (backend == Backend::HLSL)
        // D3D11/D3D12 share Backend::HLSL and both run this as an SM 5.0 compute
        // shader (Thema 225 step 6; D3D12MaterialRootSignature.h/D3D11MaterialBindings.h
        // still need the matching dispatch-side wiring — not done by this pin, see the
        // step 6 handoff). Registers chosen fresh (this dispatch binds nothing else at
        // the same time, so there is no existing range to avoid, unlike kDecalHlslPins/
        // kSSRHlslPins): b0 HeLighting, b1 HeFogVol, t0 CSM array, t1 local shadow atlas,
        // t2 sky env cube, t3 cloud shadow, t4 SkyNoise3D, t5 history, u0 output volume.
        out = toCompiled(compileHlslPinned(fogInjectGlsl(), Stage::Compute,
            { { Stage::Compute, 0, 0,  0 },   // HeLighting
              { Stage::Compute, 0, 36, 1 },   // HeFogVol
              { Stage::Compute, 0, 12, 0 },   // CSM array
              { Stage::Compute, 0, 13, 1 },   // local shadow atlas
              { Stage::Compute, 0, 15, 2 },   // sky env cube
              { Stage::Compute, 0, 33, 3 },   // cloud shadow
              { Stage::Compute, 0, 35, 4 },   // SkyNoise3D
              { Stage::Compute, 0, 37, 5 },   // history
              { Stage::Compute, 0, 38, 0 } }));// output volume (UAV u0)
    else
        out.log = "fogInject: volumetric fog is not implemented for this backend yet (Thema 225 step 6)";
    return m_fogCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::fogIntegrate(Backend backend)
{
    const int key = static_cast<int>(backend) * 4 + 1;
    if (auto it = m_fogCache.find(key); it != m_fogCache.end()) return it->second;
    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(fogIntegrateGlsl(), Stage::Compute,
            { { Stage::Compute, 0, 36, 0 },    // HeFogVol
              { Stage::Compute, 0, 37, 0 },    // injected volume
              { Stage::Compute, 0, 38, 1 } })); // integrated image
    else if (backend == Backend::GLSL410)
        // One fullscreen quad per slice k, MRT (next accumulator + this layer of
        // the integrated volume) — see FogVolumeShaderSource.h's kIntegrateMainGL.
        out = toCompiled(compile(fogIntegrateGlslGL(), Stage::Fragment, Target::Glsl410));
    else if (backend == Backend::SpirV)
        out = toCompiled(compile(fogIntegrateGlsl(), Stage::Compute, Target::SpirvBinary));
    else if (backend == Backend::HLSL)
        // Self-contained (no lighting preamble): b0 HeFogVol, t0 injected volume
        // (texture3D SRV, texelFetch only), u0 output volume.
        out = toCompiled(compileHlslPinned(fogIntegrateGlsl(), Stage::Compute,
            { { Stage::Compute, 0, 36, 0 },   // HeFogVol
              { Stage::Compute, 0, 37, 0 },   // injected volume
              { Stage::Compute, 0, 38, 0 } }));// output volume (UAV u0)
    else
        out.log = "fogIntegrate: volumetric fog is not implemented for this backend yet (Thema 225 step 6)";
    return m_fogCache.emplace(key, std::move(out)).first->second;
}

const MaterialShaderLibrary::Compiled& MaterialShaderLibrary::fogApply(Backend backend)
{
    const int key = static_cast<int>(backend) * 4 + 2;
    if (auto it = m_fogCache.find(key); it != m_fogCache.end()) return it->second;
    using namespace he::shaderc;
    Compiled out;
    if (backend == Backend::Metal)
        out = toCompiled(compileMslPinned(withReversedZ(fogApplyGlsl()), Stage::Fragment,
            { { Stage::Fragment, 0, 36, 0 },   // HeFogVol
              { Stage::Fragment, 0, 34, 0 },   // integrated volume (+ sampler 0)
              { Stage::Fragment, 0, 15, 1 },   // sky env cube (+ sampler 1)
              { Stage::Fragment, 0, 39, 2 } })); // scene depth (fetched)
    else if (backend == Backend::GLSL410)
        out = toCompiled(compile(reversedZFor(backend, fogApplyGlslGL()), Stage::Fragment, Target::Glsl410));
    else if (backend == Backend::SpirV)
        out = toCompiled(compile(withReversedZ(fogApplyGlsl()), Stage::Fragment, Target::SpirvBinary));
    else if (backend == Backend::HLSL)
        // Fullscreen fragment pass: b0 HeFogVol, t0 integrated volume, t1 sky env
        // cube, t2 scene depth.
        out = toCompiled(compileHlslPinned(withReversedZ(fogApplyGlsl()), Stage::Fragment,
            { { Stage::Fragment, 0, 36, 0 },   // HeFogVol
              { Stage::Fragment, 0, 34, 0 },   // integrated volume
              { Stage::Fragment, 0, 15, 1 },   // sky env cube
              { Stage::Fragment, 0, 39, 2 } }));// scene depth
    else
        out.log = "fogApply: volumetric fog is not implemented for this backend yet (Thema 225 step 6)";
    return m_fogCache.emplace(key, std::move(out)).first->second;
}
} // namespace HE
