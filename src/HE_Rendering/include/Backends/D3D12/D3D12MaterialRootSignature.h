#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// D3D12 graph-material root signature — the ONE description D3D12Renderer's
// createMaterialResources serialises and he_tests builds a WARP PSO against.
//
// Why a header of its own: CreateGraphicsPipelineState validates every register
// the pixel shader binds against the root signature and rejects the PSO
// (E_INVALIDARG, "not compatible with root signature") when one is missing.
// MaterialShaderLibrary::fragment(HLSL) pins the shared lighting preamble to
// t2/t4..t7/t10..t18/t31..t33 with samplers s1..s15 — ALL of them referenced
// statically, because every gate (heLight.fog.z/w, giProbe.y, ssr.x,
// cloudShadowB.x, csmSplits.w, giParams.z) is a runtime uniform FXC cannot fold.
// s0 is the one register the preamble leaves dead (heAO is read with
// texelFetch, its SamplerState is declared but never used); a Landscape Layer
// Blend's heLandscapeWeights (t14) samples through it, so it is covered too.
// The renderer used to declare only t2/t4..t7/t10..t13 + s2/s4..s7/s10..s13
// (Thema 56): every lit graph material's PSO would have failed on real
// hardware and the draw fallen back to built-in PBR. Keeping the description
// here, shared with the test, means the two cannot drift apart again.
//
// Layout of one per-draw SRV block (kSrvPerDraw consecutive heap slots, the
// root table's order):
//   [0]      heTex0          t2    material base texture
//   [1..4]   heTexP0..3      t4..7 graph Texture Sample nodes
//   [5]      heGIShadow      t10   ray-traced sun visibility mask
//   [6]      heGILocal       t11   ray-traced local-light mask
//   [7]      heCsm           t12   cascade shadow array (Texture2DArray)
//   [8]      heLocalShadow   t13   local point/spot atlas (Texture2DArray)
//   [9]      heLandscapeWeights t14 landscape weightmap, written per draw
//   [10]     heSkyEnv        t15   sky cubemap (TextureCube!)
//   [11]     heAO            t16   screen-space AO
//   [12]     heGIIrradiance  t17   DDGI irradiance atlas
//   [13]     heGIVisibility  t18   DDGI visibility atlas
//   [14]     heSSRFwd        t31   forward SSR result
//   [15]     heGIReflFwd     t32   forward GI-reflection result
//   [16]     heCloudShadow   t33   cloud-shadow transmittance
//   [17]     heFogVolume     t34   integrated volumetric-fog volume (Texture3D; Thema 225 step 9)
//   [18]     heRvtTable      t40   Runtime Virtual Texture page table (R32_UINT, mips), one per consumer material, per draw
//   [19..21] heRvtAlbedo/Normal/Surface t41..t43  the RVT page pool (Texture2DArray each), shared, in the template
//   [22..24] heRvtAlbedo/Normal/SurfaceCold t44..t46  RVT cold (BC7) pages
// ([18..24] are Thema 333: docs/rvt-design-2026-11-04.md. A material without the RvtSample node never names them.)
// [9] has no gate (a Landscape Layer Blend samples it unconditionally): every
// draw block gets the chunk's weightmap — or the 1x1 layer-0 default for
// anything that is not a landscape chunk — written over the template's null
// view, like D3D11 t14 / Vulkan binding 14. The null is a sound last resort:
// a zero weight sum resolves to layer 0 in the blend itself.
// Slots 10..16 are null views in the template, declared but never sampled
// (fillMatLight leaves their gates at 0) — except [12]/[13]: the renderer writes
// the live DDGI atlases there once they exist and fillMatLight raises
// giProbe.y (Thema 120) — and [10]/[11]: the template keeps their null views,
// but each draw block gets the baked sky cube / the blurred SSAO written over
// them whenever fillMatLight raises fog.z / fog.w (Thema 126). SSR, GI-refl and
// cloud shadow are still null; this header only makes the PSO legal — the
// signature is unchanged by what the template holds.
//
// Clustered variant (Thema 117): MaterialShaderLibrary::fragmentClustered(HLSL)
// adds three ByteAddressBuffers on t24/t25/t26 (light array, grid, index
// list). They are ROOT SRVs (params 6..8), not table slots: a root SRV takes a
// raw buffer address, so the renderer hangs the very upload rings the built-in
// scene shader reads at t18..t20 onto them (bindClusterRoots, same root
// indices in all three signatures). The plain fragment() and baked pak blobs
// do not declare t24..t26; an unused root parameter is legal, so one
// signature serves both variants.
// ─────────────────────────────────────────────────────────────────────────────
#if defined(_WIN32)
#include <d3d12.h>

namespace HE::d3d12mat
{
constexpr UINT kSrvPerDraw          = 25;
constexpr UINT kSlotTex0            = 0;  // t2
constexpr UINT kSlotTexP0           = 1;  // t4..t7 → slots 1..4
constexpr UINT kSlotGIShadow        = 5;  // t10
constexpr UINT kSlotGILocal         = 6;  // t11
constexpr UINT kSlotCsm             = 7;  // t12
constexpr UINT kSlotLocalShadow     = 8;  // t13
constexpr UINT kSlotLandscapeWeights= 9;  // t14
constexpr UINT kSlotSkyEnv          = 10; // t15 (cube)
constexpr UINT kSlotAO              = 11; // t16
constexpr UINT kSlotGIIrradiance    = 12; // t17
constexpr UINT kSlotGIVisibility    = 13; // t18
constexpr UINT kSlotSSRFwd          = 14; // t31
constexpr UINT kSlotGIReflFwd       = 15; // t32
constexpr UINT kSlotCloudShadow     = 16; // t33
constexpr UINT kSlotFogVolume       = 17; // t34 heFogVolume (Texture3D, Thema 225 step 9; texelFetch, no sampler)
constexpr UINT kSlotRvtTable        = 18; // t40 (Texture2D<uint>, the consumer's page table)
constexpr UINT kSlotRvtAlbedo       = 19; // t41 (Texture2DArray, sRGB view)
constexpr UINT kSlotRvtNormal       = 20; // t42
constexpr UINT kSlotRvtSurface      = 21; // t43
constexpr UINT kSlotRvtAlbedoCold   = 22; // t44 (Texture2DArray BC7_UNORM_SRGB, step 9)
constexpr UINT kSlotRvtNormalCold   = 23; // t45 (Texture2DArray BC7_UNORM)
constexpr UINT kSlotRvtSurfaceCold  = 24; // t46 (Texture2DArray BC7_UNORM)

// Root parameter indices (SetGraphicsRootConstantBufferView / DescriptorTable).
constexpr UINT kRootLightCB   = 0; // b0 HeLighting (FS)
constexpr UINT kRootObjectCB  = 1; // b1 U (VS)
constexpr UINT kRootParamsCB  = 2; // b3 HeParams (FS)
constexpr UINT kRootLightCBVS = 3; // b8 HeLighting (WPO VS)
constexpr UINT kRootParamsCBVS= 4; // b9 HeParams   (WPO VS)
constexpr UINT kRootSrvTable  = 5; // the per-draw SRV block
constexpr UINT kRootClusterLights = 6; // t24 root SRV (fragmentClustered's light array)
constexpr UINT kRootClusterGrid   = 7; // t25 root SRV (per-cluster {offset, count})
constexpr UINT kRootClusterIdx    = 8; // t26 root SRV (flat light-index list)

constexpr UINT kParamCount    = 9;
// The signature BEFORE the clustered variant (params 0..5): he_tests builds it
// as the negative control for t24..t26 — a clustered PSO against it must be
// rejected, a plain one must still build.
constexpr UINT kPreClusterParamCount = 6;
constexpr UINT kRangeCount    = 10;
constexpr UINT kSamplerCount  = 16;
// What the signature covered BEFORE Thema 56 (t2, t4..t7, t10..t11, t12, t13 /
// s2, s4..s7, s10..s13): the first five ranges and nine samplers. he_tests
// truncates the builder to these counts as the negative control — a PSO built
// against that signature must be rejected, or the whole premise is wrong.
constexpr UINT kLegacyRangeCount   = 5;
constexpr UINT kLegacySamplerCount = 9;

// Storage the D3D12_ROOT_SIGNATURE_DESC points into: keep it alive until
// D3D12SerializeRootSignature has run.
struct MaterialRootSignature
{
    D3D12_ROOT_PARAMETER      params[kParamCount]{};
    D3D12_DESCRIPTOR_RANGE    ranges[kRangeCount]{};
    D3D12_STATIC_SAMPLER_DESC samplers[kSamplerCount]{};
    D3D12_ROOT_SIGNATURE_DESC desc{};
};

// Fills `out`. rangeCount / samplerCount / paramCount default to the full
// signature; the legacy / pre-cluster counts reproduce the older ones (test
// negative controls only). `visibility` of the SRV table and the static
// samplers: ALL; PIXEL is the pre-Thema-207 signature (negative control for
// the domain shader).
inline void DescribeMaterialRootSignature(MaterialRootSignature& out,
                                          UINT rangeCount   = kRangeCount,
                                          UINT samplerCount = kSamplerCount,
                                          UINT paramCount   = kParamCount,
                                          D3D12_SHADER_VISIBILITY visibility = D3D12_SHADER_VISIBILITY_ALL)
{
    out = MaterialRootSignature{};
    auto cbv = [&](UINT i, UINT reg) {
        out.params[i].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_CBV;
        out.params[i].Descriptor       = { reg, 0 };
        out.params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    };
    cbv(kRootLightCB,    0); // b0 HeLighting (FS)
    cbv(kRootObjectCB,   1); // b1 U (VS)
    cbv(kRootParamsCB,   3); // b3 HeParams (FS)
    cbv(kRootLightCBVS,  8); // b8 HeLighting (WPO VS)
    cbv(kRootParamsCBVS, 9); // b9 HeParams   (WPO VS)

    // Registers match SPIRV-Cross HLSL (binding → register, shader_model=50,
    // the pins in MaterialShaderLibrary::fragment). t3 is intentionally skipped
    // (SPIRV-Cross leaves it unused for the mesh path); t8/t9 belong to the WPO
    // custom-vertex UBOs. Two gaps in the block (t14..t18 → slots 9..13,
    // t31..t33 → slots 14..16) so a range stays one contiguous register run.
    auto srv = [&](UINT i, UINT baseReg, UINT count, UINT slot) {
        out.ranges[i].RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        out.ranges[i].NumDescriptors                    = count;
        out.ranges[i].BaseShaderRegister                = baseReg;
        out.ranges[i].RegisterSpace                     = 0;
        out.ranges[i].OffsetInDescriptorsFromTableStart = slot;
    };
    srv(0,  2, 1, kSlotTex0);             // t2       heTex0
    srv(1,  4, 4, kSlotTexP0);            // t4..t7   heTexP0..3
    srv(2, 10, 2, kSlotGIShadow);         // t10..t11 GI masks
    srv(3, 12, 1, kSlotCsm);              // t12      heCsm (Texture2DArray)
    srv(4, 13, 1, kSlotLocalShadow);      // t13      heLocalShadow (Texture2DArray)
    srv(5, 14, 5, kSlotLandscapeWeights); // t14..t18 landscape weights, sky cube, AO, DDGI atlases
    srv(6, 31, 3, kSlotSSRFwd);           // t31..t33 forward SSR / GI-refl, cloud shadow
    srv(7, 34, 1, kSlotFogVolume);        // t34      heFogVolume (Texture3D; declared when HE_FOG_VOLUME is on)
    srv(8, 40, 4, kSlotRvtTable);         // t40..t43 Runtime Virtual Texture: page table + three pool arrays
    srv(9, 44, 3, kSlotRvtAlbedoCold);    // t44..t46 RVT cold (BC7) pages, step 9

    out.params[kRootSrvTable].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    out.params[kRootSrvTable].DescriptorTable.NumDescriptorRanges = rangeCount;
    out.params[kRootSrvTable].DescriptorTable.pDescriptorRanges   = out.ranges;
    // ALL, not PIXEL: the Displacement pin's domain shader (Thema 207,
    // MaterialShaderLibrary::tessEval) samples t2/t4..t7/t14 through s0/s2/s4..s7
    // on the fragment's registers, and a PSO whose DS names a register the
    // signature hides from that stage is rejected (E_INVALIDARG).
    out.params[kRootSrvTable].ShaderVisibility                    = visibility;

    // Root SRVs t24..t26 for fragmentClustered's ByteAddressBuffers. Root
    // descriptors carry no view, so raw vs. structured does not matter here
    // (unlike D3D11, where the same buffers need RAW views).
    auto rootSrv = [&](UINT i, UINT reg) {
        out.params[i].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_SRV;
        out.params[i].Descriptor       = { reg, 0 };
        out.params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    };
    rootSrv(kRootClusterLights, 24);
    rootSrv(kRootClusterGrid,   25);
    rootSrv(kRootClusterIdx,    26);

    // Static samplers, one per pinned sampler register. The first nine are the
    // pre-fix set: s2 + s4..s7 linear-wrap (tiling material textures), s10/s11
    // linear-clamp (screen-space GI masks must not wrap at the viewport edge),
    // s12/s13 POINT-clamp (heCsmShadow's / heLocalShadowFactor's PCF taps
    // compare single texels, like the built-in scene shader's s0). Then the
    // seven the preamble pins below s16 (MaterialShaderLibrary kHlslMaterialPins):
    // s0 heLandscapeWeights linear-clamp (a [0,1] weightmap; heAO's dead
    // SamplerState sits on the same register and is never used — texelFetch),
    // s1/s3 DDGI atlases and s8/s9 forward SSR / GI-refl linear-clamp (built-in
    // s3), s14 heCloudShadow linear-clamp (Metal's constexpr linear sampler),
    // s15 heSkyEnv linear-clamp (a cube; the address mode is moot).
    struct S { UINT reg; D3D12_FILTER filter; D3D12_TEXTURE_ADDRESS_MODE addr; };
    static constexpr S kSamplers[kSamplerCount] = {
        {  2, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP  },
        {  4, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP  },
        {  5, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP  },
        {  6, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP  },
        {  7, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP  },
        { 10, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP },
        { 11, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP },
        { 12, D3D12_FILTER_MIN_MAG_MIP_POINT,  D3D12_TEXTURE_ADDRESS_MODE_CLAMP },
        { 13, D3D12_FILTER_MIN_MAG_MIP_POINT,  D3D12_TEXTURE_ADDRESS_MODE_CLAMP },
        // ── added for the preamble's moved samplers (Thema 56) ──
        {  0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }, // heLandscapeWeights
        {  1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }, // heGIIrradiance
        {  3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }, // heGIVisibility
        {  8, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }, // heSSRFwd
        {  9, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }, // heGIReflFwd
        { 14, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }, // heCloudShadow
        { 15, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP }, // heSkyEnv
    };
    for (UINT i = 0; i < kSamplerCount; ++i)
    {
        D3D12_STATIC_SAMPLER_DESC& s = out.samplers[i];
        s.Filter           = kSamplers[i].filter;
        s.AddressU = s.AddressV = s.AddressW = kSamplers[i].addr;
        s.ShaderRegister   = kSamplers[i].reg;
        s.ShaderVisibility = visibility; // the domain shader samples too (see the table)
        s.MaxLOD           = D3D12_FLOAT32_MAX;
    }

    out.desc.NumParameters     = paramCount;
    out.desc.pParameters       = out.params;
    out.desc.NumStaticSamplers = samplerCount;
    out.desc.pStaticSamplers   = out.samplers;
    out.desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
}

// ─────────────────────────────────────────────────────────────────────────────
// A material on a UI quad (Thema 342): MaterialShaderLibrary::uiVertex with the
// UI-domain fragment. The material signature plus what only that fragment reads:
//   t9   heBackdrop (GLSL binding 9; its sampler s9 is already the static
//        linear-clamp one heGIReflFwd shares)  → one more slot in the SAME
//        table, after the material block (a UI quad's table spans 2 ring blocks)
// HeUI (b8 in the pixel shader) is bound through kRootLightCBVS, whose HeLighting
// copy only a World Position Offset vertex reads, and a UI quad has none.
// Not a range of the mesh signature: the resolve's slots and he_tests' cold-RVT
// negative control count on that one ending where it does.
// A skeletal mesh with a graph material: the material signature plus the joint palette,
// b2 in the vertex stage (MaterialShaderLibrary::skinnedVertex).
constexpr UINT kRootBonesCB         = kParamCount;     // 9
constexpr UINT kSkinnedParamCount   = kParamCount + 1;
struct SkinnedMaterialRootSignature
{
    MaterialRootSignature     mat;
    D3D12_ROOT_PARAMETER      params[kSkinnedParamCount]{};
    D3D12_ROOT_SIGNATURE_DESC desc{};
};
inline void DescribeSkinnedMaterialRootSignature(SkinnedMaterialRootSignature& out)
{
    DescribeMaterialRootSignature(out.mat); // its table points at out.mat.ranges, so `out` must stay put
    for (UINT i = 0; i < kParamCount; ++i) out.params[i] = out.mat.params[i];
    out.params[kRootBonesCB].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_CBV;
    out.params[kRootBonesCB].Descriptor       = { 2, 0 };
    out.params[kRootBonesCB].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    out.desc               = out.mat.desc;
    out.desc.NumParameters = kSkinnedParamCount;
    out.desc.pParameters   = out.params;
}

constexpr UINT kUIBackdropReg   = 9;
constexpr UINT kUISlotBackdrop  = kSrvPerDraw;
constexpr UINT kUISrvCount      = kSrvPerDraw + 1;

struct UIMaterialRootSignature
{
    D3D12_ROOT_PARAMETER      params[kParamCount]{};
    D3D12_DESCRIPTOR_RANGE    ranges[kRangeCount + 1]{};
    D3D12_STATIC_SAMPLER_DESC samplers[kSamplerCount]{};
    D3D12_ROOT_SIGNATURE_DESC desc{};
};

inline void DescribeUIMaterialRootSignature(UIMaterialRootSignature& out)
{
    MaterialRootSignature mat;
    DescribeMaterialRootSignature(mat);
    out = UIMaterialRootSignature{};
    for (UINT i = 0; i < kParamCount; ++i)   out.params[i]   = mat.params[i];
    for (UINT i = 0; i < kRangeCount; ++i)   out.ranges[i]   = mat.ranges[i];
    for (UINT i = 0; i < kSamplerCount; ++i) out.samplers[i] = mat.samplers[i];

    D3D12_DESCRIPTOR_RANGE& bd = out.ranges[kRangeCount];
    bd.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    bd.NumDescriptors                    = 1;
    bd.BaseShaderRegister                = kUIBackdropReg;
    bd.RegisterSpace                     = 0;
    bd.OffsetInDescriptorsFromTableStart = kUISlotBackdrop;
    out.params[kRootSrvTable].DescriptorTable.NumDescriptorRanges = kRangeCount + 1;
    out.params[kRootSrvTable].DescriptorTable.pDescriptorRanges   = out.ranges;

    out.desc.NumParameters     = kParamCount;
    out.desc.pParameters       = out.params;
    out.desc.NumStaticSamplers = kSamplerCount;
    out.desc.pStaticSamplers   = out.samplers;
    out.desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE; // vertices from SV_VertexID
}

// ─────────────────────────────────────────────────────────────────────────────
// Deferred lighting resolve (Thema 150, docs/deferred-renderer-plan.md §10.3):
// MaterialShaderLibrary::deferredResolve[Clustered](HLSL) carries the SAME
// lighting preamble as a graph material (heLitP), so its signature is the
// material one plus what only the resolve reads — the kHlslResolve* contract:
//   b4        HeResolve (invViewProj, depthParams, cluster params)  → param 9
//   t27..t30  heGB0, heGB1, heGB2, heGBDepth                        → 4 more
//             slots in the SAME table, right after the 21-slot block
//   s2/s4/s5/s6  their samplers — POINT-clamp here. The material signature
//             puts linear-WRAP on those registers (heTex0 / heTexP0..2 tile),
//             and a static sampler is fixed per register, so the resolve
//             cannot ride on m_matRootSig: a G-buffer texel is not a texture
//             to filter, and a wrapping depth lookup at the viewport edge
//             reads the opposite edge. D3D11 binds the same point/clamp.
// Params 0..8 keep their indices — bindClusterRoots sets 6..8 on every
// signature it is handed. The resolve leaves b1/b3/b8/b9 and t2/t4..t7/t14
// unread; an unused root parameter or table range is legal.
constexpr UINT kResolveSlotGB0     = kSrvPerDraw;      // t27 heGB0  (BaseColor + Metallic)
constexpr UINT kResolveSlotGB1     = kSrvPerDraw + 1;  // t28 heGB1  (oct normal, roughness, specular)
constexpr UINT kResolveSlotGB2     = kSrvPerDraw + 2;  // t29 heGB2  (emissive, material AO)
constexpr UINT kResolveSlotDepth   = kSrvPerDraw + 3;  // t30 heGBDepth (R32_FLOAT view of the scene depth)
constexpr UINT kResolveSrvCount    = kSrvPerDraw + 4;  // one table: 21 material slots + 4 G-buffer inputs
constexpr UINT kResolveGBufferReg  = 27;               // == MaterialShaderLibrary::kHlslResolveGB0Reg
constexpr UINT kResolveUboReg      = 4;                // == MaterialShaderLibrary::kHlslResolveUboReg
constexpr UINT kRootResolveCB      = kParamCount;      // 9: b4 HeResolve
constexpr UINT kResolveParamCount  = kParamCount + 1;
constexpr UINT kResolveRangeCount  = kRangeCount + 1;
constexpr UINT kResolvePointSamplers[4] = { 2, 4, 5, 6 }; // == kHlslResolveGB0..DepthSampler

struct ResolveRootSignature
{
    D3D12_ROOT_PARAMETER      params[kResolveParamCount]{};
    D3D12_DESCRIPTOR_RANGE    ranges[kResolveRangeCount]{};
    D3D12_STATIC_SAMPLER_DESC samplers[kSamplerCount]{};
    D3D12_ROOT_SIGNATURE_DESC desc{};
};

inline void DescribeResolveRootSignature(ResolveRootSignature& out)
{
    // PIXEL: the resolve has no domain stage (the material's ALL is for Thema 207's).
    MaterialRootSignature mat;
    DescribeMaterialRootSignature(mat, kRangeCount, kSamplerCount, kParamCount, D3D12_SHADER_VISIBILITY_PIXEL);
    out = ResolveRootSignature{};
    for (UINT i = 0; i < kParamCount; ++i)  out.params[i]   = mat.params[i];
    for (UINT i = 0; i < kRangeCount; ++i)  out.ranges[i]   = mat.ranges[i];
    for (UINT i = 0; i < kSamplerCount; ++i) out.samplers[i] = mat.samplers[i];

    D3D12_DESCRIPTOR_RANGE& gb = out.ranges[kRangeCount];
    gb.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    gb.NumDescriptors                    = 4;
    gb.BaseShaderRegister                = kResolveGBufferReg;
    gb.RegisterSpace                     = 0;
    gb.OffsetInDescriptorsFromTableStart = kResolveSlotGB0;
    out.params[kRootSrvTable].DescriptorTable.NumDescriptorRanges = kResolveRangeCount;
    out.params[kRootSrvTable].DescriptorTable.pDescriptorRanges   = out.ranges;

    out.params[kRootResolveCB].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_CBV;
    out.params[kRootResolveCB].Descriptor       = { kResolveUboReg, 0 };
    out.params[kRootResolveCB].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    for (D3D12_STATIC_SAMPLER_DESC& s : out.samplers)
        for (UINT reg : kResolvePointSamplers)
            if (s.ShaderRegister == reg)
            {
                s.Filter   = D3D12_FILTER_MIN_MAG_MIP_POINT;
                s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            }

    out.desc.NumParameters     = kResolveParamCount;
    out.desc.pParameters       = out.params;
    out.desc.NumStaticSamplers = kSamplerCount;
    out.desc.pStaticSamplers   = out.samplers;
    out.desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE; // buffer-less fullscreen triangle
}

// ─────────────────────────────────────────────────────────────────────────────
// The tile landscape drawn with a material (Thema 326):
// MaterialShaderLibrary::landscapeVertex / landscapeFragment(HLSL) are a
// material's shaders with the landscape's data added, so the signature is the
// material one plus what only they read — the kHlslLandscape* contract:
//   b12       LsGlobals (HE::vkls::Globals, both stages)            → param 9
//   b13       LsPatch   (HE::vkls::PatchPush, 12 root constants)    → param 10
//   t47..t56  tile heights, slot table, coarse heights, 3 + 3 weight
//             pages, the baked far image (HE_LS_FAR, read through the
//             static s0), in a table of their own (the landscape's
//             images change with the world, not with the draw)      → param 11
// Params 0..8 keep their indices, so every bind of a mesh draw of the material
// (and bindClusterRoots) works on this signature unchanged. No input layout:
// the grid comes from SV_VertexID.
constexpr UINT kRootLandscapeGlobals = kParamCount;       // 9
constexpr UINT kRootLandscapePatch   = kParamCount + 1;   // 10
constexpr UINT kRootLandscapeTable   = kParamCount + 2;   // 11
constexpr UINT kLandscapeParamCount  = kParamCount + 3;
constexpr UINT kLandscapeGlobalsReg  = 12;                // == MaterialShaderLibrary::kHlslLandscapeGlobalsReg
constexpr UINT kLandscapeFirstSrv    = 47;                // == MaterialShaderLibrary::kHlslLandscapeFirstSrv
constexpr UINT kLandscapeSrvCount    = 10;
constexpr UINT kLandscapePatchDwords = 12;                // sizeof(HE::vkls::PatchPush) / 4

struct LandscapeRootSignature
{
    D3D12_ROOT_PARAMETER      params[kLandscapeParamCount]{};
    D3D12_DESCRIPTOR_RANGE    ranges[kRangeCount]{};
    D3D12_DESCRIPTOR_RANGE    images{};
    D3D12_STATIC_SAMPLER_DESC samplers[kSamplerCount]{};
    D3D12_ROOT_SIGNATURE_DESC desc{};
};

inline void DescribeLandscapeRootSignature(LandscapeRootSignature& out)
{
    MaterialRootSignature mat;
    DescribeMaterialRootSignature(mat);
    out = LandscapeRootSignature{};
    for (UINT i = 0; i < kParamCount; ++i)   out.params[i]   = mat.params[i];
    for (UINT i = 0; i < kRangeCount; ++i)   out.ranges[i]   = mat.ranges[i];
    for (UINT i = 0; i < kSamplerCount; ++i) out.samplers[i] = mat.samplers[i];
    out.params[kRootSrvTable].DescriptorTable.pDescriptorRanges = out.ranges;

    out.params[kRootLandscapeGlobals].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_CBV;
    out.params[kRootLandscapeGlobals].Descriptor       = { kLandscapeGlobalsReg, 0 };
    out.params[kRootLandscapeGlobals].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    out.params[kRootLandscapePatch].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    out.params[kRootLandscapePatch].Constants.ShaderRegister = kLandscapeGlobalsReg + 1;
    out.params[kRootLandscapePatch].Constants.RegisterSpace  = 0;
    out.params[kRootLandscapePatch].Constants.Num32BitValues = kLandscapePatchDwords;
    out.params[kRootLandscapePatch].ShaderVisibility         = D3D12_SHADER_VISIBILITY_VERTEX;

    out.images.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    out.images.NumDescriptors                    = kLandscapeSrvCount;
    out.images.BaseShaderRegister                = kLandscapeFirstSrv;
    out.images.RegisterSpace                     = 0;
    out.images.OffsetInDescriptorsFromTableStart = 0;
    out.params[kRootLandscapeTable].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    out.params[kRootLandscapeTable].DescriptorTable.NumDescriptorRanges = 1;
    out.params[kRootLandscapeTable].DescriptorTable.pDescriptorRanges   = &out.images;
    out.params[kRootLandscapeTable].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    out.desc.NumParameters     = kLandscapeParamCount;
    out.desc.pParameters       = out.params;
    out.desc.NumStaticSamplers = kSamplerCount;
    out.desc.pStaticSamplers   = out.samplers;
    out.desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE;
}
} // namespace HE::d3d12mat
#endif // _WIN32
