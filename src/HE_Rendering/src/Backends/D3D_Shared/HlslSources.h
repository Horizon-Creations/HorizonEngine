#pragma once

// ─── HLSL shared by the D3D11 and D3D12 backends ─────────────────────────────
// Both backends embedded these ~750 lines of shader source as string literals,
// byte-identical down to the comments (audit 1a: "größter Einzelgewinn, rein
// mechanisch"). Two hand-maintained copies is exactly the drift the audit
// flagged — a fix applied to one backend's copy silently leaves the other
// behind, which is how the sky PS and the scene PS (listed below as NOT shared)
// already diverged.
//
// What is deliberately NOT in here, and why. These stay in the backend .cpp
// files because the two versions genuinely differ, not because nobody got round
// to them:
//   kSceneHLSL   — different resource bindings. D3D11: t0 = base colour,
//                  t1 = shadow map, samplers s0..s2. D3D12: t0 = shadow map,
//                  t1 = albedo in its own root-signature range, plus a 4th
//                  sampler s3. A root signature is not something an #ifdef can
//                  paper over.
//   kSkyPSHLSL   — the D3D12 copy has the space-nebula pass (nebula(), plus
//                  uNebula/uNebulaColor in its SkyCB); the D3D11 copy predates
//                  it and its SkyCB has no room for the two extra fields. Real
//                  feature drift, not formatting — porting it changes what
//                  D3D11 renders and needs the C++ constant buffer widened too.
//   kUIHLSL      — same maths, but D3D11 does the glyph-UV lerp in the VS and
//                  D3D12 in the PS.
//   kFxaaHLSL,
//   kBloom*HLSL  — the D3D12 copies declare `Texture2D _dummy : register(t1)`
//                  because their root signature always binds two SRV tables.
//
// Header-only string constants: no .cpp, so no CMake source entry. Every TU that
// includes this gets the same `inline` definitions, merged at link time.
namespace HE::hlsl
{

// ─── Shared sky colour function ─────────────────────────────────────────────
// Mirrors kSkyFuncGLSL in OpenGLRenderer.cpp exactly (GLSL→HLSL: lerp/frac/float3).
// Prepended to the sky PS AND to each backend's own scene source, so skyColor()
// is in scope for the IBL ambient term there too.
inline constexpr const char* kSkyFuncHLSL = R"HLSL(
float3 skyColor(float3 dir, float3 sunDir)
{
    dir    = normalize(dir);
    sunDir = normalize(sunDir);
    float sunY = clamp(sunDir.y, -0.2f, 1.0f);
    float day  = smoothstep(-0.10f, 0.10f, sunY);
    float dusk = smoothstep(-0.06f, 0.05f, sunY)
               * (1.0f - smoothstep(0.05f, 0.28f, sunY));
    float3 zenithDay  = float3(0.08f, 0.28f, 0.72f);
    float3 horizDay   = float3(0.42f, 0.62f, 0.88f);
    float3 zenithNite = float3(0.003f, 0.005f, 0.015f);
    float3 horizNite  = float3(0.006f, 0.009f, 0.024f);
    float3 zenith  = lerp(zenithNite, zenithDay, day);
    float3 horizon = lerp(horizNite,  horizDay,  day);
    float2 sunAz  = normalize(sunDir.xz + 1e-5f);
    float toward  = dot(normalize(dir.xz + 1e-5f), sunAz) * 0.5f + 0.5f;
    toward = pow(clamp(toward, 0.0f, 1.0f), 1.5f);
    float3 duskHoriz = lerp(float3(0.52f,0.30f,0.52f), float3(1.20f,0.50f,0.16f), toward);
    horizon = lerp(horizon, duskHoriz, dusk);
    zenith  = lerp(zenith,  float3(0.20f,0.16f,0.40f), dusk * 0.6f);
    float  h    = clamp(dir.y, 0.0f, 1.0f);
    float  grad = pow(1.0f - h, 2.5f);
    float3 sky  = lerp(zenith, horizon, grad);
    float band = pow(1.0f - h, 8.0f) * toward;
    sky += float3(1.25f,0.62f,0.26f) * (band * dusk * 0.8f);
    float3 ground = lerp(float3(0.02f,0.02f,0.03f), float3(0.24f,0.23f,0.21f), day);
    sky = lerp(sky, ground, smoothstep(0.0f, -0.25f, dir.y));
    float3 sunTint = lerp(float3(1.0f,0.42f,0.20f), float3(1.0f,0.96f,0.88f),
                          smoothstep(0.0f, 0.25f, sunY));
    float  s      = max(dot(dir, sunDir), 0.0f);
    float  sunVis = max(day, dusk);
    sky += sunTint * (pow(s, 1800.0f) * 14.0f) * day;
    sky += sunTint * (pow(s, 180.0f)  * 2.2f)  * sunVis;
    sky += sunTint * (pow(s, 22.0f)   * 0.7f)  * sunVis;
    sky += float3(1.0f,0.5f,0.25f) * (pow(s, 5.0f) * 0.5f) * dusk;
    float  night   = 1.0f - day;
    float3 moonDir = normalize(float3(-sunDir.x, -sunDir.y, sunDir.z));
    float  m       = max(dot(dir, moonDir), 0.0f);
    sky += float3(0.80f,0.86f,1.00f) * (pow(m, 60.0f) * 0.05f) * night;
    sky += float3(0.015f,0.018f,0.030f) * night;
    return sky;
}
)HLSL";

// ─── Sky background pass VS ─────────────────────────────────────────────────
// VSSky: fullscreen triangle at D3D far plane (z=1 so geometry draws over it).
// The sky PIXEL shader is NOT shared — see the file header.
inline constexpr const char* kSkyVSHLSL = R"HLSL(
struct SkyVSOut { float4 pos : SV_POSITION; float2 ndc : TEXCOORD0; };
SkyVSOut VSSky(uint vid : SV_VertexID)
{
    SkyVSOut o;
    float x = (float)((vid & 1u) << 2u) - 1.0f;
    float y = (float)((vid & 2u) << 1u) - 1.0f;
    o.pos = float4(x, y, 1.0f, 1.0f); // z=1 = D3D far plane
    o.ndc = float2(x, y);
    return o;
}
)HLSL";

// ─── Debug line pass HLSL ───────────────────────────────────────────────────
inline constexpr const char* kDebugLineHLSL = R"HLSL(
cbuffer DebugCB : register(b0) { float4x4 uVP; };
struct LineIn  { float3 pos : POSITION; float3 color : COLOR0; };
struct LineOut { float4 clip : SV_POSITION; float3 color : COLOR0; };
LineOut VSLine(LineIn i)
{
    LineOut o; o.clip=mul(uVP,float4(i.pos,1.0f)); o.color=i.color; return o;
}
float4 PSLine(LineOut i) : SV_TARGET { return float4(i.color,1.0f); }
)HLSL";

// ─── Skinned vertex shader HLSL ─────────────────────────────────────────────
// Only contains the VS entry; each backend pairs it with its OWN scene PSMain,
// which is pre-bound. (That the scene PS differs is exactly why it is not here.)
inline constexpr const char* kSkinnedHLSL = R"HLSL(
cbuffer PerObject : register(b0)
{
    float4x4 uMVP;
    float4x4 uModel;
    float4   uColor;
    float4   uPBR;
};
cbuffer BonesCB : register(b2)
{
    float4x4 uBoneMatrices[128];
};
struct SkinnedIn
{
    float3 pos     : POSITION;
    float3 normal  : NORMAL;
    float2 uv      : TEXCOORD0;
    uint4  boneIds : BLENDINDICES;
    float4 boneWgt : BLENDWEIGHT;
};
struct VSOut { float4 clip : SV_POSITION; float3 worldPos : TEXCOORD0; float3 normal : TEXCOORD1; float2 uv : TEXCOORD2; };
VSOut VSMainSkinned(SkinnedIn i)
{
    float4x4 skin = i.boneWgt.x * uBoneMatrices[i.boneIds.x]
                  + i.boneWgt.y * uBoneMatrices[i.boneIds.y]
                  + i.boneWgt.z * uBoneMatrices[i.boneIds.z]
                  + i.boneWgt.w * uBoneMatrices[i.boneIds.w];
    float4 sp  = mul(skin, float4(i.pos, 1.0f));
    VSOut o;
    o.worldPos = mul(uModel, sp).xyz;
    o.normal   = mul((float3x3)uModel, mul((float3x3)skin, i.normal));
    o.uv       = i.uv;
    o.clip     = mul(uMVP, sp);
    return o;
}
)HLSL";

// ─── SSAO HLSL ──────────────────────────────────────────────────────────────

// Position prepass: outputs view-space position (alpha=1 marks valid geometry).
inline constexpr const char* kSSAOPosHLSL = R"HLSL(
cbuffer SSAOPosCB : register(b0)
{
    float4x4 uPosMVP;        // viewProj * model
    float4x4 uPosModelView;  // view * model
};
struct VSIn  { float3 pos : POSITION; float3 n : NORMAL; float2 uv : TEXCOORD0; };
struct VSOut { float4 clip : SV_POSITION; float3 viewPos : TEXCOORD0; };
VSOut VSPos(VSIn i)
{
    VSOut o;
    o.viewPos = mul(uPosModelView, float4(i.pos, 1.0)).xyz;
    o.clip    = mul(uPosMVP,       float4(i.pos, 1.0));
    return o;
}
// Instanced twin for a GeometryPass batch: the CPU writes the SAME two products
// the loop puts into SSAOPosCB, one {mvp, modelView} pair per instance, into the
// scene's 128-byte instance buffer at t3 — so the instanced frame is the loop's
// frame, bit for bit.
struct PosInst { float4x4 mvp; float4x4 modelView; };
StructuredBuffer<PosInst> gPosInstances : register(t3);
VSOut VSPosInstanced(VSIn i, uint iid : SV_InstanceID)
{
    PosInst x = gPosInstances[iid];
    VSOut o;
    o.viewPos = mul(x.modelView, float4(i.pos, 1.0)).xyz;
    o.clip    = mul(x.mvp,       float4(i.pos, 1.0));
    return o;
}
float4 PSPos(VSOut i) : SV_TARGET
{
    return float4(i.viewPos, 1.0);  // a=1 marks valid geometry
}
)HLSL";

// SSAO fullscreen pass: slope-invariant tangent-plane hemisphere kernel.
// Mirrors the GL/Metal reference; D3D y-flip applied to UV reprojection only.
// Also carries the HBAO (32-sector bitmask) and GTAO (analytic horizon arc)
// methods — the uParams.w selector picks between them.
inline constexpr const char* kSSAOHLSL = R"HLSL(
Texture2D    uViewPos   : register(t0);
Texture2D    uNoise     : register(t1);
SamplerState uPointSamp : register(s0);
cbuffer SSAOCB : register(b0)
{
    float4x4 uSSAOProj;
    float4   uSSAONoiseScale;
    float4   uSSAOParams;  // x=radius, y=bias, z=intensity, w=method(0=SSAO,1=HBAO,2=GTAO)
    float4   uSSAOKernel[32];
};
struct FsIn { float4 clip : SV_POSITION; float2 uv : TEXCOORD0; };
static const float HE_PI      = 3.14159265359f;
static const float HE_TWO_PI  = 6.28318530718f;
static const float HE_HALF_PI = 1.57079632679f;
uint hbaoSectors(float minH, float maxH, uint mask)
{
    uint startBit = min(uint(clamp(minH, 0.0f, 1.0f) * 32.0f), 31u);
    uint count    = uint(ceil(clamp(maxH - minH, 0.0f, 1.0f) * 32.0f));
    uint bits     = (count > 0u) ? (0xFFFFFFFFu >> (32u - count)) : 0u;
    return mask | (bits << startBit);
}
float hbaoIgn(float2 p) { return frac(52.9829189f * frac(0.06711056f * p.x + 0.00583715f * p.y)); }
float4 SSAOMain(FsIn i) : SV_TARGET
{
    float4 pv = uViewPos.SampleLevel(uPointSamp, i.uv, 0);
    if (pv.a < 0.5f) { return float4(1,1,1,1); }
    float3 P = pv.xyz;
    float2 texel = rcp(float2(uSSAONoiseScale.xy * 4.0f));
    float3 Pr = uViewPos.SampleLevel(uPointSamp, i.uv + float2( texel.x, 0), 0).xyz;
    float3 Pl = uViewPos.SampleLevel(uPointSamp, i.uv - float2( texel.x, 0), 0).xyz;
    float3 Pu = uViewPos.SampleLevel(uPointSamp, i.uv + float2(0,  texel.y), 0).xyz;
    float3 Pd = uViewPos.SampleLevel(uPointSamp, i.uv - float2(0,  texel.y), 0).xyz;
    float3 ddx_ = (abs(Pr.z - P.z) < abs(P.z - Pl.z)) ? (Pr - P) : (P - Pl);
    float3 ddy_ = (abs(Pd.z - P.z) < abs(P.z - Pu.z)) ? (Pd - P) : (P - Pu);
    float3 N = normalize(cross(ddx_, ddy_));
    if (N.z < 0.0f) N = -N;
    float radius    = uSSAOParams.x;
    float bias      = uSSAOParams.y;
    float intensity = uSSAOParams.z;
    int   method    = (int)uSSAOParams.w;
    float ao;
    if (method == 1)
    {
        // HBAO: horizon-based AO via 32-sector visibility bitmask
        const int   SLICES    = 3;
        const int   STEPS     = 8;
        const float THICKNESS = 0.5f;
        float3 V = normalize(-P);
        float  jitter = hbaoIgn(i.clip.xy) - 0.5f;
        float  depthScale = 0.5f * radius / max(-P.z, 1e-4f);
        float  visibility = 0.0f;
        for (int s = 0; s < SLICES; ++s)
        {
            float  phi     = (float(s) + jitter) * (HE_TWO_PI / float(SLICES));
            float2 omega   = float2(cos(phi), sin(phi));
            float3 dir     = float3(omega, 0.0f);
            float3 orthoDir = dir - dot(dir, V) * V;
            float3 axis    = cross(dir, V);
            float3 projN   = N - axis * dot(N, axis);
            float  projLen = length(projN);
            if (projLen < 1e-5f) { visibility += 1.0f; continue; }
            float  nAng    = sign(dot(orthoDir, projN)) * acos(clamp(dot(projN, V) / projLen, 0.0f, 1.0f));
            float2 omegaUV = float2(uSSAOProj[0][0] * omega.x, uSSAOProj[1][1] * omega.y);
            uint   occ     = 0u;
            for (int k = 0; k < STEPS; ++k)
            {
                float  t   = (float(k) + jitter) / float(STEPS) + 0.01f;
                float2 sUV = i.uv - t * depthScale * omegaUV;
                float4 sp  = uViewPos.SampleLevel(uPointSamp, sUV, 0);
                if (sp.a < 0.5f) continue;
                float3 d   = sp.xyz - P;
                float  len = length(d);
                float2 fb;
                fb.x = dot(d / max(len, 1e-5f), V);
                fb.y = dot(normalize(d - V * THICKNESS), V);
                fb   = acos(clamp(fb, -1.0f, 1.0f));
                fb   = clamp((fb + nAng + HE_HALF_PI) / HE_PI, 0.0f, 1.0f);
                occ  = hbaoSectors(min(fb.x, fb.y), max(fb.x, fb.y), occ);
            }
            visibility += 1.0f - float(countbits(occ)) / 32.0f;
        }
        visibility /= float(SLICES);
        ao = 1.0f - (1.0f - visibility) * intensity;
        ao = max(ao, 0.1f);
    }
    else if (method == 2)
    {
        // GTAO: analytic horizon-arc ambient occlusion
        const int SLICES = 3;
        const int STEPS  = 8;
        float3 V = normalize(-P);
        float  jitter = hbaoIgn(i.clip.xy);
        float  depthScale = 0.5f * radius / max(-P.z, 1e-4f);
        float  visAccum = 0.0f;
        for (int s = 0; s < SLICES; ++s)
        {
            float  phi     = (float(s) + jitter) * (HE_PI / float(SLICES));
            float2 omega   = float2(cos(phi), sin(phi));
            float3 dir     = float3(omega, 0.0f);
            float3 axis    = cross(dir, V);
            float  axisLen = length(axis);
            if (axisLen < 1e-5f) { visAccum += 1.0f; continue; }
            axis /= axisLen;
            float3 orthoDir = normalize(dir - dot(dir, V) * V);
            float3 projN    = N - axis * dot(N, axis);
            float  projLen  = length(projN);
            if (projLen < 1e-5f) continue;
            float  gamma    = sign(dot(orthoDir, projN)) * acos(clamp(dot(projN, V) / projLen, -1.0f, 1.0f));
            float2 omegaUV  = float2(uSSAOProj[0][0] * omega.x, uSSAOProj[1][1] * omega.y);
            float  cH1 = 0.0f;
            float  cH2 = 0.0f;
            for (int k = 0; k < STEPS; ++k)
            {
                float  t   = (float(k) + jitter) / float(STEPS) + 0.02f;
                float4 sp1 = uViewPos.SampleLevel(uPointSamp, i.uv + t * depthScale * omegaUV, 0);
                if (sp1.a >= 0.5f) {
                    float3 d = sp1.xyz - P; float len = length(d);
                    float fall = clamp(1.0f - len / radius, 0.0f, 1.0f);
                    cH1 = max(cH1, (dot(d, V) / max(len, 1e-5f)) * fall);
                }
                float4 sp2 = uViewPos.SampleLevel(uPointSamp, i.uv - t * depthScale * omegaUV, 0);
                if (sp2.a >= 0.5f) {
                    float3 d = sp2.xyz - P; float len = length(d);
                    float fall = clamp(1.0f - len / radius, 0.0f, 1.0f);
                    cH2 = max(cH2, (dot(d, V) / max(len, 1e-5f)) * fall);
                }
            }
            float h1 =  acos(clamp(cH1, -1.0f, 1.0f));
            float h2 = -acos(clamp(cH2, -1.0f, 1.0f));
            h1 = gamma + min(h1 - gamma,  HE_HALF_PI);
            h2 = gamma + max(h2 - gamma, -HE_HALF_PI);
            float cosG = cos(gamma), sinG = sin(gamma);
            float arc  = (-cos(2.0f * h1 - gamma) + cosG + 2.0f * h1 * sinG)
                       + (-cos(2.0f * h2 - gamma) + cosG + 2.0f * h2 * sinG);
            visAccum += projLen * 0.25f * arc;
        }
        float visibility = clamp(visAccum / float(SLICES), 0.0f, 1.0f);
        ao = 1.0f - (1.0f - visibility) * intensity;
        ao = max(ao, 0.1f);
    }
    else
    {
        // SSAO: slope-invariant tangent-plane kernel
        float3 randv = uNoise.SampleLevel(uPointSamp, i.uv * uSSAONoiseScale.xy, 0).xyz;
        float3 T  = normalize(randv - N * dot(randv, N));
        float3 B  = cross(N, T);
        float3x3 TBN = float3x3(T, B, N);
        float occ = 0.0f;
        for (int k = 0; k < 32; ++k)
        {
            float3 sp = P + mul(TBN, uSSAOKernel[k].xyz) * radius;
            float4 clipSP = mul(uSSAOProj, float4(sp, 1.0f));
            float2 suv = float2(clipSP.x / clipSP.w * 0.5f + 0.5f,
                                0.5f - clipSP.y / clipSP.w * 0.5f);
            if (suv.x < 0.0f || suv.x > 1.0f || suv.y < 0.0f || suv.y > 1.0f) continue;
            float4 sv = uViewPos.SampleLevel(uPointSamp, suv, 0);
            if (sv.a < 0.5f) continue;
            float3 toOcc = sv.xyz - P;
            float  above = dot(toOcc, N);
            float  rangeCheck = smoothstep(0.0f, 1.0f, radius / max(length(toOcc), 1e-4f));
            occ += (above > bias ? 1.0f : 0.0f) * rangeCheck;
        }
        ao = 1.0f - (occ / 32.0f) * intensity;
        ao = max(ao, 0.5f);
    }
    return float4(ao, ao, ao, 1.0f);
}
)HLSL";

// SSAO 4x4 box blur pass.
inline constexpr const char* kSSAOBlurHLSL = R"HLSL(
Texture2D    uAOInput   : register(t0);
SamplerState uPointSamp : register(s0);
cbuffer BlurCB : register(b0) { float2 uBlurTexel; float2 _pad; };
struct FsIn { float4 clip : SV_POSITION; float2 uv : TEXCOORD0; };
float4 SSAOBlurMain(FsIn i) : SV_TARGET
{
    float sum = 0.0;
    for (int x = -2; x < 2; ++x)
        for (int y = -2; y < 2; ++y)
            sum += uAOInput.SampleLevel(uPointSamp, i.uv + float2(x, y) * uBlurTexel, 0).r;
    float ao = sum / 16.0;
    return float4(ao, ao, ao, 1.0);
}
)HLSL";

// ─── PostProcess HLSL ───────────────────────────────────────────────────────
// Fullscreen triangle generated from SV_VertexID — no vertex buffer needed.
// UV convention: y=0 top, y=1 bottom (D3D texture coordinates).
// Only these two post passes are shared: FXAA and the two bloom passes declare an
// extra dummy SRV on D3D12 (see the file header) and stay backend-local.
inline constexpr const char* kFSTriangleVS = R"HLSL(
struct Out { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
Out main(uint vid : SV_VertexID)
{
    Out o;
    float x = (float)((vid & 1u) << 2u) - 1.0;
    float y = (float)((vid & 2u) << 1u) - 1.0;
    o.pos = float4(x, y, 0.0, 1.0);
    o.uv  = float2(x * 0.5 + 0.5, 0.5 - y * 0.5);
    return o;
}
)HLSL";

// ACES filmic tonemapping + bloom composite.  Reads an RGBA16F HDR scene
// color (t0) and a half-res blurred bloom texture (t1), applies exposure,
// ACES, and sRGB gamma.  cbuffer b0 carries { exposure, bloomStrength }.
inline constexpr const char* kTonemapHLSL = R"HLSL(
Texture2D    uHDR   : register(t0);
Texture2D    uBloom : register(t1);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0) { float uExposure; float uBloomStrength; float2 _pad; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float3 aces(float3 x) {
    return saturate((x*(2.51*x+0.03))/(x*(2.43*x+0.59)+0.14));
}
float4 main(In i) : SV_Target {
    float3 h = uHDR.Sample(uSamp, i.uv).rgb;
    if (uExposure < 0.0)   // raw capture (EditorCameraOverride::rawOutput): the material's colour, untouched
    {
        float3 c = saturate(h);
        if (uExposure < -1.5)   // rawSrgb: the exact sRGB curve, for a picture that becomes an sRGB texture
            c = (c <= 0.0031308) ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
        return float4(c, 1.0);
    }
    h += uBloom.Sample(uSamp, i.uv).rgb * uBloomStrength;
    h *= uExposure;
    return float4(pow(max(aces(h), 0.0001), 1.0/2.2), 1.0);
}
)HLSL";

// ─── Camera motion blur (IRenderer::MotionBlurSettings) ──────────────────────
// The two passes of the GL / Metal backends (OpenGLRenderer.cpp's kMbVelocityFS / kMbBlurFS,
// MetalRenderer.mm's kMotionBlurMSL), line for line. The D3D scene depth holds GL ndc z and
// the uv origin is top-left (kFSTriangleVS), which is Metal's case: ndc.y = 1 - 2 uv.y in, the
// previous uv flipped back out. Velocity in PIXELS (R16G16_FLOAT), capped at the max blur.
// cbuffer b0 (96 B, D3D12: 24 root constants): reproject = prevViewProj * inverse(viewProj),
// params = (shutter fraction, max blur px, target w, h), texel = (1/w, 1/h).
// Velocity: t0 = scene depth, s0 = point clamp. Blur: t0 = HDR, t1 = velocity, s0 = linear clamp.
inline constexpr const char* kMbVelocityHLSL = R"HLSL(
Texture2D    uDepth : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0) { float4x4 uReproject; float4 uParams; float4 uTexel; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float2 main(In i) : SV_Target
{
    float  d    = uDepth.Sample(uSamp, i.uv).r;
    float4 ndc  = float4(i.uv.x * 2.0 - 1.0, 1.0 - 2.0 * i.uv.y, d, 1.0);
    float4 prev = mul(uReproject, ndc);
    if (prev.w <= 1e-5) return float2(0.0, 0.0);   // behind the previous camera
    float2 prevNdc = prev.xy / prev.w;
    float2 prevUV  = float2(prevNdc.x * 0.5 + 0.5, 1.0 - (prevNdc.y * 0.5 + 0.5));
    float2 vPx     = (i.uv - prevUV) * uParams.zw * uParams.x;
    float  len     = length(vPx);
    if (len > uParams.y) vPx *= uParams.y / len;
    return vPx;
}
)HLSL";

inline constexpr const char* kMbBlurHLSL = R"HLSL(
Texture2D    uImage    : register(t0);
Texture2D    uVelocity : register(t1);
SamplerState uSamp     : register(s0);
cbuffer CB : register(b0) { float4x4 uReproject; float4 uParams; float4 uTexel; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    const int kTaps = 6;   // per side; 12 taps + centre over the velocity's length
    float2 vC = uVelocity.Sample(uSamp, i.uv).rg;
    float  lC = length(vC);
    float4 c0 = uImage.Sample(uSamp, i.uv);
    if (lC < 0.5) return float4(c0.rgb, 1.0);   // still: pass through, bit-exact
    float3 sum  = c0.rgb;
    float  wsum = 1.0;
    [unroll] for (int k = 1; k <= kTaps; ++k)
    {
        float t = float(k) / float(kTaps + 1);
        [unroll] for (int s = -1; s <= 1; s += 2)
        {
            float2 uv = i.uv + vC * (0.5 * t * float(s)) * uTexel.xy;
            float2 vT = uVelocity.Sample(uSamp, uv).rg;
            // a (near) still tap belongs to something that is not streaking: barely counted
            float  w  = clamp(length(vT) * 2.0 / lC, 0.0, 1.0);
            sum  += uImage.Sample(uSamp, uv).rgb * w;
            wsum += w;
        }
    }
    return float4(sum / wsum, 1.0);
}
)HLSL";

// ─── Underwater fog post pass (Thema 185 Schritt 2) ─────────────────────────
// A straight alpha-blended overlay onto the HDR scene colour — no ping-pong
// target, the depth-reconstruction convention is the deferred resolve's own
// (MaterialShaderLibrary.cpp's buildDeferredResolveSource: depthParams.x = the
// uv→NDC y sign, .y/.z = NDC-z scale/bias, folded in by the C++ fill site so
// this stays convention-free between D3D11 and D3D12).
//
// Per pixel: reconstruct the world position the depth buffer names, then the
// length of the SEGMENT of [camera, that point] that lies on the wet side of
// the flat plane y = surfaceY (the body's un-waved level, same one
// queryUnderwaterCamera compares the camera against). Both endpoints on the
// dry side → 0 (a dry camera looking at the sky pays nothing); both on the wet
// side → the whole ray (looking at the lake bed from inside it); split →
// only the portion before the plane crossing. This is what makes the
// waterline soft: the segment — and so the blend — grows continuously as the
// camera's own eye crosses y = surfaceY, never a step.
//
// cbuffer CB (b0, PS only): invViewProj (64B) + depthParams (16B) +
// camPos.xyz/surfaceY (16B) + tintColor.rgb/density (16B) + surfWave (16B) + surfParams (16B) = 144B, no padding.
// The last two are the tessellated surface (UnderwaterSurfaceShared.h, @SURF@ is spliced in before compiling):
// the surface is the plane at surfParams.w plus the wave AT each point, so the waterline on the screen follows the
// waves; height 0 (surfParams.x) is the flat plane exactly as before.
// Output is PREMULTIPLIED (rgb = tint * fogAmount, a = fogAmount) for a
// ONE/INV_SRC_ALPHA blend state: dst' = tint*fog + dst*(1-fog) in one draw.
inline constexpr const char* kUnderwaterFogHLSL = R"HLSL(
Texture2D    uDepth : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0)
{
    float4x4 uInvViewProj;
    float4   uDepthParams;    // x = uv.y sign, y/z = ndc-z scale/bias, w unused
    float4   uCamPosSurfaceY; // xyz = camera world pos, w = surfaceY
    float4   uTintDensity;    // rgb = resolved tint, a = per-metre density
    float4   uSurfWave;       // the wind on the tessellated surface: turn (rad), length / speed / steepness factor
    float4   uSurfParams;     // height (0 = flat plane), shore width, wave clock (s), flat level
};
@SURF@
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    float d = uDepth.Sample(uSamp, i.uv).r;
    float4 clip = float4(i.uv.x * 2.0 - 1.0,
                         (i.uv.y * 2.0 - 1.0) * uDepthParams.x,
                         d * uDepthParams.y + uDepthParams.z, 1.0);
    float4 wp = mul(uInvViewProj, clip);
    float3 P = wp.xyz / max(wp.w, 1e-8);

    float3 camPos   = uCamPosSurfaceY.xyz;
    float  surfaceY = uCamPosSurfaceY.w;     // the surface under the camera
    // The surface is a plane at uSurfParams.w plus, with tessellation, the wave AT each point (heSurfaceH):
    // the camera, this pixel's point and the near-plane point each compare against their own height.
    float  level  = uSurfParams.w;
    float  gDepth = max(level - P.y, 0.0);
    float  sP     = level + heSurfaceH(P.xz, gDepth, uSurfWave, uSurfParams);
    bool camBelow = camPos.y < surfaceY;
    bool pBelow   = P.y < sP;

    // This pixel's point on the near plane (d = 0 through the same mapping). For a DRY
    // camera (the waterline band, Thema 185 Schritt 5) the fog only belongs where the
    // near plane has sliced the water sheet off — the ray crossed the plane before the
    // near plane — so the floor shows bare where it would otherwise lie under the
    // surface. Everywhere else the translucent surface itself is drawn (it is not in
    // this depth buffer), and fogging what lies under it would tint the lake.
    float4 wn = mul(uInvViewProj, float4(clip.xy, uDepthParams.z, 1.0));
    float3 nearPt = wn.xyz / max(wn.w, 1e-8);
    bool nearBelow = nearPt.y < level + heSurfaceH(nearPt.xz, 1000.0, uSurfWave, uSurfParams);

    float segment;
    if (camBelow == pBelow)
        segment = camBelow ? length(camPos - P) : 0.0;
    else
    {
        // Where the ray meets the displaced surface: a few steps of "intersect the plane at the height the
        // wave has where the last guess landed" (the surface is gently sloped, it settles at once).
        float  sY = camBelow ? surfaceY : sP;
        float3 crossPt = camPos;
        [unroll]
        for (int it = 0; it < 3; ++it)
        {
            float t = clamp((sY - camPos.y) / (P.y - camPos.y), 0.0, 1.0);
            crossPt = camPos + t * (P - camPos);
            sY = level + heSurfaceH(crossPt.xz, gDepth, uSurfWave, uSurfParams);
        }
        segment = camBelow ? length(camPos - crossPt) : (nearBelow ? length(crossPt - P) : 0.0);
    }

    float fogAmount = 1.0 - exp(-uTintDensity.a * segment);
    return float4(uTintDensity.rgb * fogAmount, fogAmount);
}
)HLSL";

// ─── Underwater caustics (Thema 185 Schritt 3) ──────────────────────────────
// HLSL twin of GL's kUnderwaterCausticsFS (OpenGLRenderer.cpp carries the derivation):
// per pixel the depth names a world position P; the sun's ray through P, bent by Snell's
// law, pierces the flat surface plane at S; the engine water's own wave trains
// (Physics/WaterWaves.h, spliced into @TRAINS@ by HE::causticsWaveTrainsList() — the
// caller replaces the token before compiling) give the surface's curvature there, and
// 1/|det| of the light's surface->floor mapping is how much it is squeezed. Since Thema 205
// Schritt 2 ten fine chop trains ride on the engine's six, the focal distance is fixed and
// the depth only fades the net out (the GL twin carries the reasoning).
// Output is for a ONE/INV_SRC_ALPHA blend onto the HDR scene colour: rgb = the light the
// lines gain, a = the share the cells between them lose, so dst' = rgb + dst * (1 - a).
// Drawn BEFORE the fog pass so the fog swallows the net with distance like everything
// else. Same depthParams convention as kUnderwaterFogHLSL. The derivatives are taken in
// uniform flow only (HLSL leaves ddx/ddy undefined after divergent flow): the one early-out
// is the same for every pixel, the sky is selected away at the end.
// cbuffer b0 = mat4 + 7 x float4 (176 bytes: the last two are the tessellated surface, see kUnderwaterFogHLSL),
// t0 = scene depth, s0 = point clamp.
inline constexpr const char* kUnderwaterCausticsHLSL = R"HLSL(
Texture2D    uDepth : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0)
{
    float4x4 uInvViewProj;
    float4   uDepthParams;   // x = uv.y sign, y/z = ndc-z scale/bias, w unused
    float4   uCamSurface;    // xyz = camera world pos, w = surface Y
    float4   uSun;           // xyz = direction TOWARD the sun (unit)
    float4   uSunColor;      // rgb = sun radiance (0 at night)
    float4   uCaustics;      // x = intensity (faded in), y = scale, z = wave clock (s), w = depth where the net is gone (m)
    float4   uSurfWave;      // the wind on the tessellated surface: turn (rad), length / speed / steepness factor
    float4   uSurfParams;    // height (0 = flat plane), shore width, wave clock (s), flat level
};
@SURF@
static const float kTrains[12] = { @TRAINS@ };
static const int   kChopTrains = 10;     // short trains on top of the engine's six (see the GL twin)
static const float kChopSteep  = 0.05;
static const float kFocal      = 6.0;    // m the bent light travels to the floor, whatever the real depth
static const float kGain       = 0.05;   // line brightness per unit of squeeze above 1
static const float kMaxLine    = 0.2;    // soft ceiling of a line's light (x sun colour): bright cores bend towards it instead of clipping to white
static const float kFineScale  = 1.8;    // the whole net this much finer than the water's own wavelengths: real caustics are small filaments, not metre-wide cells
static const float kTimeScale  = 0.75;   // the net's clock runs this much of the water's own: the lines slid too fast against the swell
static const float kDark       = 0.3;    // how much of the cells' light the lines take at intensity >= 1
static const float kCore       = 0.45;    // share of the cap's squeeze a line must pass to light up (Thema 205 step 6)
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    const float kTwoPi = 6.28318530718;
    const float kEta   = 1.33;
    float d = uDepth.Sample(uSamp, i.uv).r;
    float4 clip = float4(i.uv.x * 2.0 - 1.0,
                         (i.uv.y * 2.0 - 1.0) * uDepthParams.x,
                         d * uDepthParams.y + uDepthParams.z, 1.0);
    float4 wp = mul(uInvViewProj, clip);
    float3 P = wp.xyz / max(wp.w, 1e-8);
    float3 dPx = ddx(P);
    float3 dPy = ddy(P);

    // Past this one early-out (the same for every pixel) the shader runs for every pixel, sky
    // and dry ones included, and selects the result away at the end: the screen derivatives
    // of S below are undefined in divergent flow. A sky pixel's P is parked at the camera.
    float3 L = uSun.xyz;
    if (L.y <= 0.02)
        return float4(0.0, 0.0, 0.0, 0.0);           // no sun
    bool hit = d < 1.0;                              // the sky has no floor to catch the net
    P = hit ? P : uCamSurface.xyz;
    // Metres below the surface AT this pixel: the flat level, plus the tessellated wave there (0 when flat).
    float depth = uSurfParams.w + heSurfaceH(P.xz, max(uSurfParams.w - P.y, 0.0), uSurfWave, uSurfParams) - P.y;
    float fadeDepth = uCaustics.w;

    float2 hz   = L.xz / kEta;
    float  cosT = sqrt(max(1.0 - dot(hz, hz), 0.0));
    float3 Lr   = float3(hz.x, cosT, hz.y);
    float2 S    = P.xz + hz / max(cosT, 0.1) * depth;
    // The scene's wind turned the sea from the material's own heading (sun.w, radians): evaluate the
    // trains in the frame rotated back by it, so they travel that much further round.
    { float wc = cos(uSun.w), ws = sin(uSun.w); S = float2(wc * S.x + ws * S.y, -ws * S.x + wc * S.y); }
    S += 1.6 * float2(sin(0.43 * S.y + 0.31 * (uCaustics.z * kTimeScale)), sin(0.37 * S.x - 0.27 * (uCaustics.z * kTimeScale)));

    // Trains 0-2 the engine water's, 3-5 their companions, 6+ the fine chop (GL twin).
    float  mxx = 0.0, mzz = 0.0, mxz = 0.0;
    float2 gxx = float2(0.0, 0.0), gzz = float2(0.0, 0.0), gxz = float2(0.0, 0.0);   // their gradients over S
    [unroll]
    for (int t = 0; t < 6 + kChopTrains; ++t)
    {
        float deg, len, stp, spd;
        if (t < 6)
        {
            int   b    = t % 3;
            float comp = t >= 3 ? 1.0 : 0.0;
            deg = kTrains[b * 4] + comp * 57.0;
            len = kTrains[b * 4 + 2] * lerp(1.0, 0.73, comp);
            stp = kTrains[b * 4 + 3] * lerp(1.0, 0.6, comp);
            spd = kTrains[b * 4 + 1] * lerp(1.0, 1.15, comp);
        }
        else
        {
            float j = float(t - 5);
            deg = 20.0 + 137.508 * j;
            len = 1.2 * pow(1.0 / 3.0, (j - 1.0) / float(kChopTrains - 1));
            stp = kChopSteep;
            spd = sqrt(9.81 / kTwoPi * len);
        }
        float  rad = radians(deg);
        float2 dv  = float2(cos(rad), sin(rad));
        float  k   = kTwoPi / len * (uCaustics.y * kFineScale);
        float  ph  = k * (dot(dv, S) - spd * (uCaustics.z * kTimeScale));
        float  c   = stp * k * sin(ph);
        float2 dc  = (stp * k * k * cos(ph)) * dv;
        mxx -= c * dv.x * dv.x;   gxx -= dc * dv.x * dv.x;
        mzz -= c * dv.y * dv.y;   gzz -= dc * dv.y * dv.y;
        mxz -= c * dv.x * dv.y;   gxz -= dc * dv.x * dv.y;
    }
    float  kd   = (kEta - 1.0) / kEta * kFocal;
    float  det  = (1.0 + kd * mxx) * (1.0 + kd * mzz) - kd * kd * mxz * mxz;
    float2 gdet = kd * ((1.0 + kd * mzz) * gxx + (1.0 + kd * mxx) * gzz) - 2.0 * kd * kd * mxz * gxz;
    // det's change per pixel: exact gradient over S times the pixel's (smooth) step in S,
    // floored by that step against the chop's ~10 / m (det's peaks have no gradient). Fold
    // lines at least 2 px wide, else the net fades out (GL twin).
    float2 dSx  = ddx(S);
    float2 dSy  = ddy(S);
    float dDet  = max(abs(dot(gdet, dSx)) + abs(dot(gdet, dSy)),
                      10.0 * (uCaustics.y * kFineScale) * (length(dSx) + length(dSy)));
    float tD    = saturate(depth / fadeDepth);
    float fade  = (1.0 - tD * tD * (3.0 - 2.0 * tD)) * smoothstep(0.0, 0.15, depth);
    float capAA = 2.0 / max(dDet, 1e-4);
    float cap   = min(lerp(10.0, 2.0, tD), capAA);             // only the core above kCore lights up (GL twin)
    float J     = 1.0 / max(abs(det), 1.0 / cap);

    float3 nUn = cross(dPx, dPy);
    float3 n   = dot(nUn, nUn) > 1e-12 ? normalize(nUn) : float3(0.0, 1.0, 0.0); // flat depth: no curvature to light from
    if (dot(n, uCamSurface.xyz - P) < 0.0) n = -n;
    float w = uCaustics.x * saturate(dot(n, Lr)) * fade * smoothstep(1.0, 2.0, capAA);
    float4 net = float4(uSunColor.rgb * (kMaxLine * (1.0 - exp(-(w * kGain * pow(max(J - 1.0 - kCore * (cap - 1.0), 0.0), 1.5)) / kMaxLine))),
                        kDark * min(w, 1.0) * max(1.0 - J, 0.0));
    return hit ? net : float4(0.0, 0.0, 0.0, 0.0);
}
)HLSL";

// ─── Temporal AA (docs/anti-aliasing-plan.md A2/A3) ─────────────────────────
// The HLSL twins of GL's kTaaVelocityVS/FS, kTaaResolveFS and kTaaSharpenFS
// (OpenGLRenderer.cpp) and of Metal's kTaaMSL, same rule: the geometry is
// RASTERIZED with the jittered matrix, the MOTION is measured with unjittered
// ones. Mixing those up makes every static pixel report the jitter as movement,
// and TAA then chases its own offset. The host half (jitter sequence, jitter
// matrix, history weight, the 192-byte constant layout) is HE::taa* in
// HorizonRendering/TemporalAA.h.
//
// Velocity: its own pass over the opaque objects, positions only, depth-tested
// LESS_EQUAL without writing against the scene depth — material-agnostic, so a
// graph material that never heard of velocity cannot leave undefined motion
// behind. Output in TEXTURE-UV units (D3D's v points down, so ndc y is flipped
// exactly like Metal's twin) — the resolve subtracts it from its own uv.
// cbuffer b0 = HE::TaaVelocityConstants. Same vertex layout as the scene VS.
inline constexpr const char* kTaaVelocityHLSL = R"HLSL(
cbuffer TaaVelocityCB : register(b0)
{
    float4x4 uMvpJitter;   // rasterizes
    float4x4 uMvpNow;      // measures (unjittered)
    float4x4 uMvpPrev;     // measures (unjittered, last frame's camera + model)
};
struct VSIn  { float3 pos : POSITION; float3 n : NORMAL; float2 uv : TEXCOORD0; };
struct VSOut { float4 clip : SV_POSITION; float4 clipNow : TEXCOORD0; float4 clipPrev : TEXCOORD1; };
VSOut VSVelocity(VSIn i)
{
    float4 p = float4(i.pos, 1.0);
    VSOut o;
    o.clip     = mul(uMvpJitter, p);
    o.clipNow  = mul(uMvpNow,    p);
    o.clipPrev = mul(uMvpPrev,   p);
    return o;
}
float2 PSVelocity(VSOut i) : SV_TARGET
{
    float2 ndcNow  = i.clipNow.xy  / max(i.clipNow.w,  1e-6);
    float2 ndcPrev = i.clipPrev.xy / max(i.clipPrev.w, 1e-6);
    return (ndcNow - ndcPrev) * float2(0.5, -0.5);   // uvNow - uvPrev
}
// Skinned meshes: this frame's palette (the one the skinned pass drew with, b2) and last frame's (b3). The skin and the
// clip position are formed exactly as kSkinnedHLSL's VSMainSkinned forms them, so the raster lands on its depth.
cbuffer TaaBonesCB     : register(b2) { float4x4 uBones[128]; };
cbuffer TaaPrevBonesCB : register(b3) { float4x4 uPrevBones[128]; };
struct VSInSkinned
{
    float3 pos     : POSITION;
    float3 n       : NORMAL;
    float2 uv      : TEXCOORD0;
    uint4  boneIds : BLENDINDICES;
    float4 boneWgt : BLENDWEIGHT;
};
VSOut VSVelocitySkinned(VSInSkinned i)
{
    float4x4 skin = i.boneWgt.x * uBones[i.boneIds.x]
                  + i.boneWgt.y * uBones[i.boneIds.y]
                  + i.boneWgt.z * uBones[i.boneIds.z]
                  + i.boneWgt.w * uBones[i.boneIds.w];
    float4x4 prev = i.boneWgt.x * uPrevBones[i.boneIds.x]
                  + i.boneWgt.y * uPrevBones[i.boneIds.y]
                  + i.boneWgt.z * uPrevBones[i.boneIds.z]
                  + i.boneWgt.w * uPrevBones[i.boneIds.w];
    float4 sp = mul(skin, float4(i.pos, 1.0f));
    float4 pp = mul(prev, float4(i.pos, 1.0f));
    VSOut o;
    o.clip     = mul(uMvpJitter, sp);
    o.clipNow  = mul(uMvpNow,    sp);
    o.clipPrev = mul(uMvpPrev,   pp);
    return o;
}
)HLSL";

// Blend this frame's tonemapped image (t0) with the reprojected history (t1)
// along the velocity (t2). Current and velocity are read with Load (point,
// clamped by hand) — the LDR texture is sampled LINEAR by FXAA/SMAA and stays
// so; the history is sampled linear on purpose (subpixel reprojection), s0 =
// the post chain's linear-clamp sampler.
// cbuffer b0: x/y = 1/resolution, z = history blend weight (0 = history
// unusable this frame — resize, first frame, a still from another camera).
inline constexpr const char* kTaaResolveHLSL = R"HLSL(
Texture2D    uCurrent  : register(t0);
Texture2D    uHistory  : register(t1);
Texture2D    uVelocity : register(t2);
SamplerState uSamp     : register(s0);
cbuffer CB : register(b0) { float4 uParams; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target {
    uint w, h;
    uCurrent.GetDimensions(w, h);
    int2 size = int2(w, h);
    int2 px   = int2(i.pos.xy);
    float3 cur = uCurrent.Load(int3(px, 0)).rgb;
    if (uParams.z <= 0.0) return float4(cur, 1.0);

    // Motion of the FASTEST fragment in the 3x3 neighbourhood, not this pixel's
    // own: on a silhouette the pixel may carry the background's motion while
    // the eye follows the object — see the GL twin.
    float2 vel  = uVelocity.Load(int3(px, 0)).rg;
    float  best = length(vel);
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            int2   q = clamp(px + int2(x, y), int2(0, 0), size - 1);
            float2 v = uVelocity.Load(int3(q, 0)).rg;
            float  l = length(v);
            if (l > best) { best = l; vel = v; }
        }

    float2 histUV = i.uv - vel;
    // Off-screen history is no history: nothing was ever accumulated there.
    if (any(histUV < 0.0) || any(histUV > 1.0)) return float4(cur, 1.0);
    float3 hist = uHistory.SampleLevel(uSamp, histUV, 0).rgb;

    // Neighbourhood clamp — the whole defence against ghosting.
    float3 lo = cur, hi = cur;
    [unroll] for (int cy = -1; cy <= 1; ++cy)
        [unroll] for (int cx = -1; cx <= 1; ++cx)
        {
            int2   q = clamp(px + int2(cx, cy), int2(0, 0), size - 1);
            float3 c = uCurrent.Load(int3(q, 0)).rgb;
            lo = min(lo, c);
            hi = max(hi, c);
        }
    hist = clamp(hist, lo, hi);

    // Fast motion means less history.
    float motion = saturate(length(vel / uParams.xy) / 32.0);
    float blend  = lerp(uParams.z, 0.0, motion);
    return float4(lerp(cur, hist, blend), 1.0);
}
)HLSL";

// The temporal average is softer than one frame by construction — this is the
// sharpen that buys that back, run in the AA-resolve slot on the resolved
// history (t0). cbuffer b0: xy = 1/resolution, z = amount (0 = exact copy).
inline constexpr const char* kTaaSharpenHLSL = R"HLSL(
Texture2D    uScene : register(t0);
SamplerState uSamp  : register(s0);
cbuffer CB : register(b0) { float4 uParams; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target {
    float2 rcp = uParams.xy;
    float3 c   = uScene.Sample(uSamp, i.uv).rgb;
    if (uParams.z <= 0.0) return float4(c, 1.0);
    float3 blur = 0.25 * (uScene.Sample(uSamp, i.uv + float2( rcp.x, 0.0)).rgb
                        + uScene.Sample(uSamp, i.uv + float2(-rcp.x, 0.0)).rgb
                        + uScene.Sample(uSamp, i.uv + float2(0.0,  rcp.y)).rgb
                        + uScene.Sample(uSamp, i.uv + float2(0.0, -rcp.y)).rgb);
    return float4(saturate(c + (c - blur) * uParams.z), 1.0);
}
)HLSL";

// ─── Ray-traced GI (software BVH) HLSL ──────────────────────────────────────
// Port of the GL-4.3 compute GI (kGi* in OpenGLRenderer.cpp), which in turn
// mirrors the Metal reference. SSBOs → StructuredBuffers, image store →
// RWTexture2D, floatBitsToInt → asint(). All five stages compile as SM 5.0.
// Only the HOST binding model differs between the two D3D backends (D3D11 binds
// SRVs/CBs directly; D3D12 passes giNodes/giTris/giInsts as ROOT SRVs t2/t3/t4
// with the textures and UAVs in a dedicated shader-visible GI descriptor heap),
// which is why the shader text itself is identical.

// World-space G-buffer pre-pass (position + normal MRT). CRITICAL: rendered
// with the SAME extraction/camera as the scene pass (Metal lesson 5846efc) or
// the screen-space mask misaligns and shadows swim with camera rotation.
// Reuses the PerObject cbuffer layout so each backend's per-object upload feeds it.
inline constexpr const char* kGiGBufHLSL = R"HLSL(
cbuffer PerObject : register(b0)
{
    float4x4 uMVP;
    float4x4 uModel;
    float4   uColor;
    float4   uPBR;
};
struct VSIn  { float3 pos : POSITION; float3 normal : NORMAL; float2 uv : TEXCOORD0; };
struct VSOut { float4 clip : SV_POSITION; float3 worldPos : TEXCOORD0; float3 normal : TEXCOORD1; };
VSOut GiGBufVS(VSIn i)
{
    VSOut o;
    o.worldPos = mul(uModel, float4(i.pos, 1.0)).xyz;
    o.normal   = mul((float3x3)uModel, i.normal);
    o.clip     = mul(uMVP, float4(i.pos, 1.0));
    return o;
}
// Instanced twin for a GeometryPass batch: per-instance {mvp, model} from the
// scene's 128-byte instance buffer at t3 — the loop's PerObject products, so
// the instanced G-buffer is the loop's G-buffer.
struct GiGBufInst { float4x4 mvp; float4x4 model; };
StructuredBuffer<GiGBufInst> gGiGBufInstances : register(t3);
VSOut GiGBufVSInstanced(VSIn i, uint iid : SV_InstanceID)
{
    GiGBufInst x = gGiGBufInstances[iid];
    VSOut o;
    o.worldPos = mul(x.model, float4(i.pos, 1.0)).xyz;
    o.normal   = mul((float3x3)x.model, i.normal);
    o.clip     = mul(x.mvp, float4(i.pos, 1.0));
    return o;
}
struct GiGBufOut { float4 pos : SV_Target0; float4 norm : SV_Target1; };
GiGBufOut GiGBufPS(VSOut i)
{
    GiGBufOut o;
    // The receiver's material rides in the two alpha channels instead of a third
    // render target (GL writes a separate (roughness, metallic) MRT): pos.a =
    // 1 + metallic keeps every `pos.a < 0.5` validity test as it was, norm.a =
    // roughness. The shadow/temporal/a-trous passes read .xyz (and the < 0.5
    // test) only. A host that leaves uPBR zero (D3D11 today) gets the old 1 / 0.
    o.pos  = float4(i.worldPos, 1.0 + saturate(uPBR.x)); // a >= 1 → valid geometry
    o.norm = float4(normalize(i.normal), saturate(uPBR.y));
    return o;
}
)HLSL";

// Shared BVH declarations + traversal, string-prepended into both compute
// kernels. Same data layout as the GL/Vulkan SSBOs: 32B nodes (int bits in
// .w lanes, read via asint), 48B triangles, instances = inverse transform +
// baseColor + BLAS offsets. glm writes column-major bytes and D3DCompile
// defaults to column_major, so float4x4 in the structured buffer needs no
// transpose (the A3 instancing buffer relies on the same fact).
inline constexpr const char* kGiTraversalHLSL = R"HLSL(
struct GiNode { float4 d0; float4 d1; }; // d0.xyz bmin, d0.w leftFirst (int bits), d1.xyz bmax, d1.w triCount (int bits)
struct GiTri  { float4 v0; float4 v1; float4 v2; };
struct GiInst { float4x4 invTransform; float4 baseColor; int4 offsets; }; // offsets.x = nodeOffset, .y = triOffset
StructuredBuffer<GiNode> giNodes : register(t2);
StructuredBuffer<GiTri>  giTris  : register(t3);
StructuredBuffer<GiInst> giInsts : register(t4);
cbuffer GiCountCB : register(b1) { int4 uGiCount; }; // x = instance count

// Möller-Trumbore, both faces — mirrors GiBvh.cpp's triHit().
bool giTriHit(GiTri tri, float3 o, float3 d, float tMin, float tMax, out float tOut)
{
    tOut = 0.0;
    float3 e1 = tri.v1.xyz - tri.v0.xyz;
    float3 e2 = tri.v2.xyz - tri.v0.xyz;
    float3 p  = cross(d, e2);
    float det = dot(e1, p);
    if (abs(det) < 1e-9) return false;
    float invDet = 1.0 / det;
    float3 s = o - tri.v0.xyz;
    float u = dot(s, p) * invDet;
    if (u < 0.0 || u > 1.0) return false;
    float3 q = cross(s, e1);
    float v = dot(d, q) * invDet;
    if (v < 0.0 || u + v > 1.0) return false;
    float t = dot(e2, q) * invDet;
    if (t <= tMin || t >= tMax) return false;
    tOut = t;
    return true;
}

// BLAS traversal (one instance), object-space ray — mirrors giBvhIntersect().
bool giBlasHit(int nodeOfs, int triOfs, float3 o, float3 d, float tMin, float tMax,
               bool anyHit, out float tOut)
{
    tOut = tMax;
    float3 invD = 1.0 / d;
    int stack[64];
    int sp = 0;
    stack[sp++] = nodeOfs;
    bool hit = false;
    float best = tMax;
    while (sp > 0)
    {
        GiNode n = giNodes[stack[--sp]];
        float3 t0 = (n.d0.xyz - o) * invD;
        float3 t1 = (n.d1.xyz - o) * invD;
        float3 lo = min(t0, t1);
        float3 hi = max(t0, t1);
        float tN = max(max(lo.x, lo.y), max(lo.z, tMin));
        float tF = min(min(hi.x, hi.y), min(hi.z, best));
        if (tN > tF) continue;
        int leftFirst = asint(n.d0.w);
        int triCount  = asint(n.d1.w);
        if (triCount > 0)
        {
            for (int i = 0; i < triCount; ++i)
            {
                float t;
                if (giTriHit(giTris[triOfs + leftFirst + i], o, d, tMin, best, t))
                {
                    hit = true; best = t; tOut = t;
                    if (anyHit) return true;
                }
            }
        }
        else if (sp + 2 <= 64)
        {
            stack[sp++] = nodeOfs + leftFirst;
            stack[sp++] = nodeOfs + leftFirst + 1;
        }
    }
    return hit;
}

// The tree over the instances (HE::GiInstanceTree): its nodes lie behind the instances in the same buffer, the root
// at [count]. A node holds the boxes of its two children; a child >= 0 is a node, < 0 is ~instance. Returns how many
// of them the ray meets, the farther one first in `next` (push both in order, the nearer comes off the stack first).
int giTreeHit(int node, float3 o, float3 invD, float tMin, float tMax, out int2 next)
{
    float4x4 b = transpose(giInsts[node].invTransform);   // rows: min 0, max 0, min 1, max 1
    int2     c = giInsts[node].offsets.xy;
    float3 a0 = (b[0].xyz - o) * invD, a1 = (b[1].xyz - o) * invD;
    float3 b0 = (b[2].xyz - o) * invD, b1 = (b[3].xyz - o) * invD;
    float3 la = min(a0, a1), ha = max(a0, a1), lb = min(b0, b1), hb = max(b0, b1);
    float  na = max(max(la.x, la.y), max(la.z, tMin)), fa = min(min(ha.x, ha.y), min(ha.z, tMax));
    float  nb = max(max(lb.x, lb.y), max(lb.z, tMin)), fb = min(min(hb.x, hb.y), min(hb.z, tMax));
    bool   hitA = na <= fa, hitB = nb <= fb;
    next = (hitA && hitB) ? ((na < nb) ? c.yx : c.xy) : (hitA ? c.xx : c.yy);
    return (hitA ? 1 : 0) + (hitB ? 1 : 0);
}

// Unnormalised object-space direction keeps the parametric t world-comparable across instances.
bool giSceneAnyHit(float3 o, float3 d, float tMin, float tMax)
{
    float3 invD = 1.0 / d;
    int todo[32];
    int n = 0;
    if (uGiCount.x > 0) todo[n++] = uGiCount.x;
    [loop] while (n > 0)
    {
        int i = todo[--n];
        if (i >= 0)
        {
            int2 next;
            int  hits = giTreeHit(i, o, invD, tMin, tMax, next);
            if (hits > 0 && n < 31) { todo[n++] = next.x; if (hits > 1) todo[n++] = next.y; }
            continue;
        }
        i = ~i;
        float3 oL = mul(giInsts[i].invTransform, float4(o, 1.0)).xyz;
        float3 dL = mul((float3x3)giInsts[i].invTransform, d);
        float t;
        if (giBlasHit(giInsts[i].offsets.x, giInsts[i].offsets.y, oL, dL, tMin, tMax, true, t))
            return true;
    }
    return false;
}

// Closest hit across all instances; returns instance index (-1 = miss).
int giSceneClosestHit(float3 o, float3 d, float tMin, float tMax, out float tOut)
{
    int   bestInst = -1;
    float best     = tMax;
    float3 invD = 1.0 / d;
    int todo[32];
    int n = 0;
    if (uGiCount.x > 0) todo[n++] = uGiCount.x;
    [loop] while (n > 0)
    {
        int i = todo[--n];
        if (i >= 0)
        {
            int2 next;
            int  hits = giTreeHit(i, o, invD, tMin, best, next);
            if (hits > 0 && n < 31) { todo[n++] = next.x; if (hits > 1) todo[n++] = next.y; }
            continue;
        }
        i = ~i;
        float3 oL = mul(giInsts[i].invTransform, float4(o, 1.0)).xyz;
        float3 dL = mul((float3x3)giInsts[i].invTransform, d);
        float t;
        if (giBlasHit(giInsts[i].offsets.x, giInsts[i].offsets.y, oL, dL, tMin, best, false, t))
        {
            best = t; bestInst = i;
        }
    }
    tOut = best;
    return bestInst;
}
)HLSL";

// Shadow-ray kernel: 1 cone-jittered ray/pixel toward the dominant directional
// light (NEVER the sky-dome sun — Metal lesson 5e45643). Same hash/cone/bias
// constants as the GL/Metal kernels.
// GI sun/local-light occlusion against a landscape's HEIGHT FIELD instead of its chunk meshes (D3D11 shadow
// kernel only; prepended between kGiTraversalHLSL and kGiShadowCSHLSL). The field is the one the chunks were
// built from, uploaded as an R32_FLOAT texture whose mips are a conservative MAX pyramid (each texel = max of the
// 4x4 block below it, see GiHeightfield.h for what a cell covers). The ray is marched in the
// terrain's local space: a mip level is skipped when the ray stays above that cell's maximum, and the finest
// level does a bilinear height test. Off (uHfParams.w == 0) it answers false and the instance walk decides alone.
inline constexpr const char* kGiHeightfieldHLSL = R"HLSL(
cbuffer GiHfCB : register(b2)
{
    float4x4 uHfWorldToLocal;
    float4   uHfParams;   // x = 1/sizeX, y = 1/sizeZ, z = res-1 (texels per axis), w = enabled
    float4   uHfParams2;  // x = top mip level, y = max height, z = min height, w = rays march this many steps at most
};
Texture2D<float> uHf : register(t5);

float hfBilinear(float2 tp)
{
    float2 f  = clamp(tp, 0.0, uHfParams.z);
    int2   i0 = int2(floor(f));
    int2   i1 = min(i0 + 1, int2(uHfParams.zz));
    float2 w  = f - float2(i0);
    float h00 = uHf.Load(int3(i0.x, i0.y, 0));
    float h10 = uHf.Load(int3(i1.x, i0.y, 0));
    float h01 = uHf.Load(int3(i0.x, i1.y, 0));
    float h11 = uHf.Load(int3(i1.x, i1.y, 0));
    return lerp(lerp(h00, h10, w.x), lerp(h01, h11, w.x), w.y);
}

bool hfAnyHit(float3 o, float3 d, float tMin, float tMax)
{
    if (uHfParams.w < 0.5) return false;
    float3 oL = mul(uHfWorldToLocal, float4(o, 1.0)).xyz;
    float3 dL = mul((float3x3)uHfWorldToLocal, d);
    float2 texPerLocal = float2(uHfParams.x, uHfParams.y) * uHfParams.z;      // local XZ -> texels
    float2 tp0 = (oL.xz * float2(uHfParams.x, uHfParams.y) + 0.5) * uHfParams.z;
    float2 tpd = dL.xz * texPerLocal;                                          // texels per unit t
    float  texLen = max(length(tpd), 1e-6);

    // t range inside the terrain's footprint and below its highest point.
    float t0 = tMin, t1 = tMax;
    float2 inv = 1.0 / (abs(tpd) + 1e-9) * sign(tpd + 1e-12);
    float2 ta  = (0.0 - tp0) * inv, tb = (uHfParams.z - tp0) * inv;
    float2 tlo = min(ta, tb), thi = max(ta, tb);
    t0 = max(t0, max(tlo.x, tlo.y));
    t1 = min(t1, min(thi.x, thi.y));
    float maxH = uHfParams2.y;
    if (abs(dL.y) > 1e-9)
    {
        float tH = (maxH - oL.y) / dL.y;
        if (dL.y < 0.0) t0 = max(t0, tH); else t1 = min(t1, tH);
    }
    else if (oL.y > maxH) return false;
    if (t0 >= t1) return false;

    // The receiver sits on a (possibly coarser) LOD mesh that can lie a little under the exact field:
    // lift the start so a point on the ground is not its own occluder. Only as far as a LOD mesh can be
    // off, though: a start that is metres under the field is not ON the ground but below it (something
    // standing under an overhang of the height clipmap), and the ground is its occluder.
    float2 tpS = tp0 + tpd * t0;
    float  hS  = hfBilinear(tpS);
    float  yS  = oL.y + dL.y * t0;
    float  lift = (hS - yS) < 8.0 ? max(0.0, hS + 0.15 - yS) : 0.0;

    int    topLvl = int(uHfParams2.x);
    int    lvl    = min(2, topLvl);
    float  t      = t0;
    int    steps  = int(uHfParams2.w);
    [loop] for (int it = 0; it < steps; ++it)
    {
        if (t >= t1) return false;
        float2 tp = tp0 + tpd * t;
        float  y  = oL.y + dL.y * t + lift;
        int2   cell = int2(floor(tp)) >> lvl;
        cell = min(cell, max(1, (int(uHfParams.z) + 1) >> lvl) - 1);   // the last texel of this mip
        float  m  = uHf.Load(int3(cell.x, cell.y, lvl));
        float  cellTex = float(1 << lvl);
        float  dt = 0.5 * cellTex / texLen;
        float  yEnd = y + dL.y * dt;
        if (min(y, yEnd) > m + 0.02)
        {
            t += dt;
            lvl = min(lvl + 1, topLvl);
        }
        else if (lvl > 0)
        {
            lvl -= 1;
        }
        else
        {
            if (y < hfBilinear(tp) - 0.02) return true;
            t += 0.5 / texLen;
        }
    }
    return false;
}
#undef GI_OCCLUDED
#define GI_OCCLUDED(o, d, tmin, tmax) (giSceneAnyHit(o, d, tmin, tmax) || hfAnyHit(o, d, tmin, tmax))
)HLSL";

inline constexpr const char* kGiShadowCSHLSL = R"HLSL(
// What counts as an occluder for these rays. D3D12 (shared source) keeps the instance walk; D3D11 prepends
// kGiHeightfieldHLSL, which defines it first and adds the landscape's height field.
#ifndef GI_OCCLUDED
#define GI_OCCLUDED(o, d, tmin, tmax) giSceneAnyHit(o, d, tmin, tmax)
#endif
cbuffer GiShadowCB : register(b0)
{
    float4 uSunDirRadius; // xyz = direction TOWARD the light, w = angular radius (radians)
    float4 uFrame;        // x = jitter seed, y = tex width, z = tex height
    float4 uLocalPosRange[4]; // xyz = local (point/spot) light position, w = range
    float4 uLocalExtra;       // x = local light count, y = sun rays per pixel
};
Texture2D<float4>   uGPos     : register(t0);
Texture2D<float4>   uGNorm    : register(t1);
RWTexture2D<float>  uOut      : register(u0);
RWTexture2D<float4> uOutLocal : register(u1); // per-pixel local-light visibility (1 channel per light, first 4)

// Cone-jitter random numbers: a per-pixel offset from a PCG3D integer hash
// (Jarzynski & Olano 2020) plus an R2 low-discrepancy step per frame, so each
// pixel walks the light disk evenly over the frames the temporal pass averages.
// The host wraps the frame index to [0, 1024) (GIJitter.h), so seed stays small
// and exact. The old fract(sin(seed * ...)) hash went constant once the never-
// reset float seed passed ~1e5 (Thema 131) - keep every copy on this one.
uint3 giPcg3d(uint3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}
float2 giHash2(uint2 gid, float seed)
{
    uint3 h = giPcg3d(uint3(gid, 0u));
    return frac(float2(h.xy >> 8u) * (1.0 / 16777216.0) + seed * float2(0.7548776662, 0.5698402910));
}
float3 giConeSample(float3 L, float angleRad, float2 xi)
{
    float3 up = (abs(L.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 T  = normalize(cross(up, L));
    float3 B  = cross(L, T);
    float r   = sin(angleRad) * sqrt(xi.x);
    float phi = 6.28318530718 * xi.y;
    return normalize(L + T * (r * cos(phi)) + B * (r * sin(phi)));
}

// Visibility toward ONE local light. Must be called with a LITERAL idx: that keeps
// uLocalPosRange[idx] statically addressable, and returning a scalar avoids writing
// a dynamically indexed vector component. Both are hard FXC/SM5.0 limits — see the
// call site below for why this is a function instead of a loop body.
float giLocalVisOne(int idx, float3 P, float3 N)
{
    float3 toL   = uLocalPosRange[idx].xyz - P;
    float  distL = length(toL);
    if (distL <= 0.05) return 1.0;                  // on top of the light → lit
    if (distL >= uLocalPosRange[idx].w) return 1.0; // outside the attenuation radius → no contribution, skip the ray
    float3 dirL = toL / distL;
    if (dot(N, dirL) <= 0.0) return 0.0;            // back-facing to this light
    return GI_OCCLUDED(P + N * 0.05, dirL, 0.02, max(distL - 0.1, 0.02)) ? 0.0 : 1.0;
}

[numthreads(8, 8, 1)]
void GiShadowCS(uint3 gid : SV_DispatchThreadID)
{
    if (float(gid.x) >= uFrame.y || float(gid.y) >= uFrame.z) return;
    float4 pv = uGPos.Load(int3(gid.xy, 0));
    if (pv.a < 0.5) // background → everything unoccluded
    {
        uOut[gid.xy]      = 1.0;
        uOutLocal[gid.xy] = float4(1.0, 1.0, 1.0, 1.0);
        return;
    }
    float3 N = normalize(uGNorm.Load(int3(gid.xy, 0)).xyz);
    float3 L = uSunDirRadius.xyz;

    // ── Directional light (cone-jittered, temporally accumulated) ─────────
    float sunVis = 0.0;
    // Grazing/back-facing relative to the light: direct lighting's dot(N,L)
    // term already zeroes this out, so skip the trace entirely.
    if (dot(N, L) > 0.0)
    {
        // spp rays, averaged; sample k at seed*spp + k (see gi_shadow.comp).
        uint spp = uint(max(uLocalExtra.y, 1.0));
        for (uint k = 0u; k < spp; ++k)
        {
            float2 xi  = giHash2(gid.xy, uFrame.x * float(spp) + float(k));
            float3 dir = giConeSample(L, max(uSunDirRadius.w, 1e-4), xi);
            // Same self-intersection guards as Metal: normal-offset origin + min t.
            float3 origin = pv.xyz + N * 0.05;
            sunVis += GI_OCCLUDED(origin, dir, 0.02, 10000.0) ? 0.0 : 1.0;
        }
        sunVis /= float(spp);
    }
    uOut[gid.xy] = sunVis;

    // ── Local (point/spot) lights: one HARD occlusion ray each toward the
    // first 4 (see the Metal kernels) — deliberately UNjittered: deterministic,
    // no temporal pass, one visibility channel per light; the scene shader
    // indexes by its local-light counter.
    float4 localVis = float4(1.0, 1.0, 1.0, 1.0);
    int localCount = clamp(int(uLocalExtra.x), 0, 4);
    // Written out per light rather than as a `[unroll] for` loop. The loop form
    // does NOT compile under cs_5_0: `break`/`continue` defeat the forced unroll
    // (X3511), and localVis[i] is then a dynamically indexed l-value (X3500).
    // A failed compile here disables GI for the entire session on BOTH D3D
    // backends, so keep the indices literal.
    if (localCount > 0) localVis.x = giLocalVisOne(0, pv.xyz, N);
    if (localCount > 1) localVis.y = giLocalVisOne(1, pv.xyz, N);
    if (localCount > 2) localVis.z = giLocalVisOne(2, pv.xyz, N);
    if (localCount > 3) localVis.w = giLocalVisOne(3, pv.xyz, N);
    uOutLocal[gid.xy] = localVis;
}
)HLSL";

// Temporal accumulation: reproject via last frame's viewProj; history carries
// world position (rgb) + shadow scalar (a). Tolerance deliberately TIGHT
// (Metal lesson 58ee312). D3D NDC → UV includes the y-flip (unlike GL).
inline constexpr const char* kGiTemporalHLSL = R"HLSL(
Texture2D    uGPos    : register(t0);
Texture2D    uRaw     : register(t1);
Texture2D    uHistory : register(t2);
SamplerState uPointSamp : register(s0);
cbuffer GiTemporalCB : register(b0)
{
    float4x4 uPrevViewProj;
    float4x4 uCurViewProj; // this frame's, same family as uPrevViewProj (motion-vector reprojection)
    float4   uParams; // x = blend (0 on first GI frame), y = tex width, z = tex height
};
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    float4 pv   = uGPos.Sample(uPointSamp, i.uv);
    float  rawV = uRaw.Sample(uPointSamp, i.uv).r;
    if (pv.a < 0.5) return float4(0.0, 0.0, 0.0, rawV);

    float4 clip = mul(uPrevViewProj, float4(pv.xyz, 1.0));
    if (clip.w <= 0.0) return float4(pv.xyz, rawV);
    float2 ndc    = clip.xy / clip.w;
    float2 prevUV = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (any(prevUV < 0.0) || any(prevUV > 1.0)) return float4(pv.xyz, rawV);

    float2 texel     = 1.0 / uParams.yz; // uGPos has the same size
    // Tolerance covers one texel's world footprint (smaller one-sided G-buffer
    // step per axis, capped) — see gi_temporal.frag, Thema 131 §3 C.
    float3 gxp = uGPos.Sample(uPointSamp, i.uv + float2(texel.x, 0.0)).xyz, gxm = uGPos.Sample(uPointSamp, i.uv - float2(texel.x, 0.0)).xyz;
    float3 gyp = uGPos.Sample(uPointSamp, i.uv + float2(0.0, texel.y)).xyz, gym = uGPos.Sample(uPointSamp, i.uv - float2(0.0, texel.y)).xyz;
    float  footprint = max(min(length(gxp - pv.xyz), length(gxm - pv.xyz)),
                           min(length(gyp - pv.xyz), length(gym - pv.xyz)));
    float  tolerance = max(clamp(0.02 * clip.w, 0.01, 0.06), min(footprint, 0.5));
    // Bilinear history, reprojected as a motion vector from this pixel's
    // centre; 4 taps, each only if written for this surface, renormalised —
    // see gi_temporal.frag, Thema 134 §4.2. curUV uses prevUV's y-flip.
    float4 cclip = mul(uCurViewProj, float4(pv.xyz, 1.0));
    float2 cndc  = cclip.xy / cclip.w;
    float2 curUV = float2(cndc.x * 0.5 + 0.5, 0.5 - cndc.y * 0.5);
    float2 hsz   = uParams.yz; // history has the mask's size
    float2 hf    = (i.uv + (prevUV - curUV)) * hsz - 0.5;
    float2 hb    = floor(hf);
    float2 ht    = hf - hb;
    float  hAcc = 0.0, hWsum = 0.0;
    [unroll] for (int j = 0; j < 4; ++j)
    {
        float2 o  = float2(float(j & 1), float(j >> 1));
        float2 bw = lerp(1.0 - ht, ht, o);
        float4 h  = uHistory.Sample(uPointSamp, (hb + o + 0.5) / hsz);
        if (length(pv.xyz - h.rgb) < tolerance) { hAcc += h.a * bw.x * bw.y; hWsum += bw.x * bw.y; }
    }
    float  histA = hWsum > 1e-3 ? hAcc / hWsum : 0.0;
    float  w = hWsum > 1e-3 ? clamp(uParams.x, 0.0, 0.98) : 0.0;
    // Neighbourhood clamp: guards OCCLUDER motion (the position check above
    // only covers receiver/camera motion). Range of the 3x3 MEANS of raw over a
    // 5x5 footprint, widened by 0.1 — raw min/max on the binary 1-spp signal
    // reset the penumbra history every few frames (gi_temporal.frag, Thema 131).
    float r5[25];
    [unroll] for (int y = 0; y < 5; ++y)
        [unroll] for (int x = 0; x < 5; ++x)
            r5[y * 5 + x] = uRaw.Sample(uPointSamp, i.uv + float2(x - 2, y - 2) * texel).r;
    float nMin = 1.0, nMax = 0.0;
    [unroll] for (int cy = 1; cy <= 3; ++cy)
        [unroll] for (int cx = 1; cx <= 3; ++cx)
        {
            float s = 0.0;
            [unroll] for (int y = -1; y <= 1; ++y)
                [unroll] for (int x = -1; x <= 1; ++x)
                    s += r5[(cy + y) * 5 + cx + x];
            nMin = min(nMin, s / 9.0);
            nMax = max(nMax, s / 9.0);
        }
    return float4(pv.xyz, lerp(rawV, clamp(histA, nMin - 0.1, nMax + 0.1), w));
}
)HLSL";

// One edge-aware a-trous iteration over the accumulated shadow scalar (B3 5x5,
// holes = uAtrous.x texels), run twice → the mask the scene shader samples
// (R16F, linear = free bilinear upsample to full res). Replaces the 3x3 box.
// Plane, normal and Bernoulli value stops — see gi_atrous.frag (Thema 134
// §4.3), same constants (SYNC). SampleLevel throughout: the early outs and the
// background skip make the taps divergent.
// t0 = history (.a: rgb is the world position) or the previous iteration
// (.r), t1 = gPos, t2 = gNorm.
inline constexpr const char* kGiAtrousHLSL = R"HLSL(
Texture2D    uSrc   : register(t0);
Texture2D    uGPos  : register(t1);
Texture2D    uGNorm : register(t2);
SamplerState uPointSamp : register(s0);
cbuffer GiAtrousCB : register(b0)
{
    float4 uAtrous; // x = step in texels (0 = plain copy), y = 1 read .a else .r, z = N_eff (history samples)
    float4 uTexel;  // xy = 1/size
};
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float atrousValue(float4 s) { return uAtrous.y > 0.5 ? s.a : s.r; }
float4 main(In i) : SV_Target
{
    float  c  = atrousValue(uSrc.SampleLevel(uPointSamp, i.uv, 0));
    float4 pv = uGPos.SampleLevel(uPointSamp, i.uv, 0);
    float  st = uAtrous.x;
    if (st < 0.5 || pv.a < 0.5) return float4(c, 0.0, 0.0, 1.0);

    float2 texel = uTexel.xy;
    if (c < 1e-3 || c > 1.0 - 1e-3)
    {
        bool allSame = true;
        [unroll] for (int k = 0; k < 4; ++k)
        {
            float2 o = float2(k == 0 ? 1.0 : k == 1 ? -1.0 : 0.0, k == 2 ? 1.0 : k == 3 ? -1.0 : 0.0);
            allSame = allSame && abs(atrousValue(uSrc.SampleLevel(uPointSamp, i.uv + o * (2.0 * st) * texel, 0)) - c) < 1e-3;
        }
        if (allSame) return float4(c, 0.0, 0.0, 1.0);
    }

    float3 n   = normalize(uGNorm.SampleLevel(uPointSamp, i.uv, 0).xyz);
    float3 gxp = uGPos.SampleLevel(uPointSamp, i.uv + float2(texel.x, 0.0), 0).xyz, gxm = uGPos.SampleLevel(uPointSamp, i.uv - float2(texel.x, 0.0), 0).xyz;
    float3 gyp = uGPos.SampleLevel(uPointSamp, i.uv + float2(0.0, texel.y), 0).xyz, gym = uGPos.SampleLevel(uPointSamp, i.uv - float2(0.0, texel.y), 0).xyz;
    float  fp  = max(max(min(length(gxp - pv.xyz), length(gxm - pv.xyz)),
                         min(length(gyp - pv.xyz), length(gym - pv.xyz))), 1e-4);
    float  sig = sqrt(max(c * (1.0 - c), 0.0) / max(uAtrous.z, 1.0));
    const float h[5] = { 1.0 / 16.0, 1.0 / 4.0, 3.0 / 8.0, 1.0 / 4.0, 1.0 / 16.0 };
    float sum = 0.0, wsum = 0.0;
    [unroll] for (int y = -2; y <= 2; ++y)
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            float2 uv = i.uv + float2(float(x), float(y)) * st * texel;
            float4 q  = uGPos.SampleLevel(uPointSamp, uv, 0);
            if (q.a < 0.5) continue;
            float v = atrousValue(uSrc.SampleLevel(uPointSamp, uv, 0));
            float w = h[x + 2] * h[y + 2];
            w *= exp(-abs(dot(n, q.xyz - pv.xyz)) / (1.0 * fp));
            w *= pow(max(dot(n, normalize(uGNorm.SampleLevel(uPointSamp, uv, 0).xyz)), 0.0), 32.0);
            w *= exp(-abs(v - c) / (2.0 * sig + 1e-3));
            sum += v * w; wsum += w;
        }
    return float4(wsum > 0.0 ? sum / wsum : c, 0.0, 0.0, 1.0);
}
)HLSL";

// DDGI probe update — gather formulation (one thread per octahedral texel, no
// atomics), one threadgroup per probe in the frame's round-robin batch.
// The D3D twist: typed UAV loads of RGBA16F/RG16F are an optional cap on BOTH
// D3D11 (11.3) and D3D12, so the previous atlas values arrive as SRV COPIES
// (t5/t6, refreshed by CopyResource before the dispatch) instead of imageLoad
// on the UAV.
inline constexpr const char* kGiProbeCSHLSL = R"HLSL(
cbuffer GiProbeCB : register(b0)
{
    float4 uGridOrigin;   // xyz = grid origin, w = spacing
    float4 uGridCounts;   // xyz = probe counts, w = probesPerRow
    float4 uRayParams;    // x = max dist, y = hysteresis, z = cursor start, w = probes this batch
    float4 uSunDirRadius; // xyz = direction TOWARD the light, w = local light count
    float4 uSunColor;     // rgb = colour * intensity
    float4 uSkyAmbient;   // rgb = miss colour
    float4 uLightPosRange[8];  // xyz pos, w range
    float4 uLightColorType[8]; // rgb colour*intensity, w type (1 point, 2 spot)
    float4 uLightDirCos[8];    // xyz spot travel dir, w cos(half angle)
};
Texture2D<float4>    uIrrPrev : register(t5);
Texture2D<float2>    uVisPrev : register(t6);
RWTexture2D<float4>  uIrr     : register(u0);
RWTexture2D<float2>  uVis     : register(u1);

static const int kOctSize = 8; // must match the host's kGIProbeOctSize

float3 octDecode(float2 e)
{
    float3 n = float3(e.xy, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0)
    {
        float2 signN = float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
        n.xy = (1.0 - abs(n.yx)) * signN;
    }
    return normalize(n);
}

// direction -> octahedral UV, inverse of octDecode (needed for the
// multi-bounce field lookup below; matches the scene shader's giOctEncode
// byte-for-byte).
float2 octEncodeP(float3 n)
{
    float2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
    float2 signP = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return (n.z <= 0.0) ? ((1.0 - abs(p.yx)) * signP) : p;
}

// PREVIOUS-frame irradiance field at an arbitrary surface point: trilinear
// over the 8 surrounding probes, point-read of each probe's octahedral tile
// in the hit normal's direction. No Chebyshev here — this feeds the low-
// frequency multi-bounce term, where leaking is dampened by albedo anyway.
// Reads uIrrPrev (the SRV copy of last frame's atlas — typed UAV loads are
// an optional cap on D3D11 and D3D12 alike, so the UAV is never read).
float3 giSampleFieldIrradiance(float3 pos, float3 n)
{
    int gx = int(uGridCounts.x), gy = int(uGridCounts.y), gz = int(uGridCounts.z);
    if (gx <= 0 || gy <= 0 || gz <= 0) return float3(0.0, 0.0, 0.0);
    int probesPerRow = max(1, int(uGridCounts.w));
    float spacing = max(uGridOrigin.w, 1e-4);
    float3 gridSpace = (pos - uGridOrigin.xyz) / spacing;
    float3 base  = floor(gridSpace);
    float3 fracP = gridSpace - base;
    float2 oct = octEncodeP(n) * 0.5 + 0.5;
    int2 octTexel = int2(clamp(oct * float(kOctSize), 0.0, float(kOctSize) - 1.0));
    float3 sum  = float3(0.0, 0.0, 0.0);
    float  sumW = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        float3 offs = float3(float(i & 1), float((i >> 1) & 1), float((i >> 2) & 1));
        float3 cell = base + offs;
        if (any(cell < 0.0) || cell.x >= float(gx) || cell.y >= float(gy) || cell.z >= float(gz))
            continue;
        float3 tri = lerp(1.0 - fracP, fracP, offs);
        float w = tri.x * tri.y * tri.z;
        if (w <= 1e-5) continue;
        int probeIndex = int(cell.x) + int(cell.y) * gx + int(cell.z) * gx * gy;
        int2 tile = int2((probeIndex % probesPerRow) * kOctSize,
                         (probeIndex / probesPerRow) * kOctSize);
        sum  += uIrrPrev.Load(int3(tile + octTexel, 0)).rgb * w;
        sumW += w;
    }
    return sum / max(sumW, 1e-4);
}

[numthreads(8, 8, 1)]
void GiProbeCS(uint3 gtid : SV_GroupThreadID, uint3 groupId : SV_GroupID)
{
    int2 texel    = int2(gtid.xy);
    int  batchIdx = int(groupId.x);
    int gx = int(uGridCounts.x), gy = int(uGridCounts.y), gz = int(uGridCounts.z);
    int probeCount = gx * gy * gz;
    if (probeCount <= 0 || batchIdx >= int(uRayParams.w)) return;
    int probeIndex = (int(uRayParams.z) + batchIdx) % probeCount;

    int pz = probeIndex / (gx * gy);
    int py = (probeIndex / gx) % gy;
    int px = probeIndex % gx;
    float3 probePos = uGridOrigin.xyz + float3(px, py, pz) * uGridOrigin.w;

    float2 uv  = (float2(texel) + 0.5) / float(kOctSize) * 2.0 - 1.0;
    float3 dir = octDecode(uv);

    float dist;
    int hitInst = giSceneClosestHit(probePos, dir, 0.01, max(uRayParams.x, 1.0), dist);

    float3 radiance;
    if (hitInst < 0)
    {
        radiance = uSkyAmbient.rgb;
        dist     = uRayParams.x;
    }
    else
    {
        float3 albedo    = giInsts[hitInst].baseColor.rgb;
        float3 hitNormal = -dir;
        float3 hitPos    = probePos + dir * dist;
        float ndl = max(dot(hitNormal, uSunDirRadius.xyz), 0.0);
        // Secondary shadow ray — hit surfaces are NOT assumed fully sun-lit
        // (otherwise probes flood shadowed regions with bright sun bounce).
        if (ndl > 0.0 && giSceneAnyHit(hitPos + hitNormal * 0.05, uSunDirRadius.xyz, 0.02, 10000.0))
            ndl = 0.0;
        radiance = albedo * uSunColor.rgb * ndl;
        int lightCount = int(uSunDirRadius.w);
        for (int i = 0; i < lightCount; ++i)
        {
            float3 toL = uLightPosRange[i].xyz - hitPos;
            float d    = max(length(toL), 1e-4);
            float range = max(uLightPosRange[i].w, 1e-4);
            if (d >= range) continue;
            float3 L = toL / d;
            float ndl2 = max(dot(hitNormal, L), 0.0);
            if (ndl2 <= 0.0) continue;
            float atten = 1.0 - d / range;
            atten *= atten;
            if (uLightColorType[i].w > 1.5)
            {
                float c       = dot(-L, normalize(uLightDirCos[i].xyz));
                float cosCone = uLightDirCos[i].w;
                atten *= smoothstep(cosCone, lerp(cosCone, 1.0, 0.2), c);
            }
            if (atten <= 0.0) continue;
            if (giSceneAnyHit(hitPos + hitNormal * 0.05, L, 0.02, max(d - 0.1, 0.02)))
                continue;
            radiance += albedo * uLightColorType[i].rgb * ndl2 * atten;
        }
        // Multi-bounce feedback (DDGI recursion): light already gathered in the
        // probe field re-reflects off this surface — a red wall visibly bleeds
        // red onto neighbouring geometry, and the series converges toward
        // infinite bounces through the EMA. albedo < 1 keeps it stable.
        radiance += albedo * giSampleFieldIrradiance(hitPos, hitNormal);
    }

    int probesPerRow = max(1, int(uGridCounts.w));
    int2 outCoord = int2((probeIndex % probesPerRow) * kOctSize + texel.x,
                         (probeIndex / probesPerRow) * kOctSize + texel.y);

    // Adaptive hysteresis: deterministic gather rays → deltas are real scene
    // changes; converge fast on change, stay smooth otherwise.
    float baseH = clamp(uRayParams.y, 0.0, 0.98);
    float4 oldIrr = uIrrPrev.Load(int3(outCoord, 0));
    float hIrr = lerp(baseH, 0.3, saturate(length(radiance - oldIrr.rgb) * 4.0));
    uIrr[outCoord] = float4(lerp(radiance, oldIrr.rgb, hIrr), 1.0);
    float2 oldVis = uVisPrev.Load(int3(outCoord, 0));
    float2 newVisSample = float2(dist, dist * dist);
    float hVis = lerp(baseH, 0.3, saturate(abs(dist - oldVis.x) / max(uGridOrigin.w, 1.0)));
    uVis[outCoord] = lerp(newVisSample, oldVis.xy, hVis);
}
)HLSL";

// ─── Ray-traced GI reflections (docs/gi-reflections-cross-backend-plan-2026-10-20.md) ───
// HLSL port of the GL kernel kGiReflCS (OpenGLRenderer.cpp): ONE specular ray
// per prepass pixel (tier: 1/2/4 jittered rays for a rough receiver) against the
// same software BVH the shadow/probe kernels walk, the hit shaded from the sun +
// local lights + the DDGI probe field, so a reflection agrees with the diffuse
// GI around it. Prepended with kGiTraversalHLSL (giNodes/giTris/giInsts, b1).
// Binding contract = the compute root signature's: t0/t1 the prepass, t5/t6 the
// CURRENT probe atlases (the shading-side Chebyshev sampler needs bilinear, so
// the root signature carries a linear static sampler on s1), u0 the result.
//
// Gaps against GL, all deliberate for the first D3D port:
//  · no baked sky for a ray that misses (a miss writes confidence 0, and the
//    composite keeps the sky-cube term — GL's own behaviour without the bake);
//  · landscapes: the reflection-only instance copy carries the landscape table index + 1 in baseColor.a (0 = not a
//    landscape chunk); t7 is the table (HE::GiLandscape, GiLandscape.h), t8..t11 the four painted weightmaps; a
//    landscape drawn from the Runtime Virtual Texture (giLands[].rvtB.w > 0) reads the pages instead (giRvtAlbedo),
//    t14..t17 the four page tables, t18/t19 the hot/cold pool (RvtLookup.h; D3D12Renderer::BuildGILandscapeTable-
//    equivalent in updateGiAccel fills rvtA/rvtB from the consumer material's RvtVolumeA/B);
//  · no bounce loop (GL has none either: one segment).
// The receiver's roughness is norm.a of the prepass (GiGBufPS); the hit's
// material (its run in giMats) travels in GiInst.offsets.z, a lane the
// shadow/probe kernels and the DXR blobs do not read (the struct stays 96 bytes).
inline constexpr const char* kGiReflCSHLSL = R"HLSL(
cbuffer GiReflCB : register(b0)
{
    float4 uCamPos;      // xyz = camera world position
    float4 uSunDir;      // xyz = direction TOWARD the sun, w = local light count
    float4 uSunColor;    // rgb = sun radiance * intensity
    float4 uAmbient;     // rgb = never-black floor applied at a hit
    float4 uGridOrigin;  // xyz = probe-grid origin, w = spacing
    float4 uGridCounts;  // xyz = probes per axis, w = probes per atlas row
    float4 uReflParams;  // x = max ray distance, y = max roughness, z = indirect intensity, w = probe atlases valid
    float4 uFrame;       // x = jitter seed, y = width, z = height, w = 1 -> glossy cone jitter
    float4 uRays;        // x = rays per glossy pixel (tier), z = 1 -> uSkyRefl holds this frame's sky,
                         // w = radians per screen pixel (the real output height/FOV), the RVT hit's footprint
    float4 uLightPosRange[8];  // xyz pos, w range
    float4 uLightColorType[8]; // rgb colour*intensity, w type (1 point, 2 spot)
    float4 uLightDirCos[8];    // xyz spot travel dir, w cos(half angle)
    // The TILE landscape's ground (LandscapeWorldComponent): no mesh, so in no instance list. Its height clipmap at t22,
    // as in the shadow kernels (kGiHeightfieldHLSL has the same block).
    float4x4 uHfWorldToLocal;  // a pure translation
    float4   uHfParams;        // x = 1/sizeX, y = 1/sizeZ, z = res-1 (texels per axis), w = enabled
    float4   uHfParams2;       // x = top mip level, y = max height, w = march at most this many steps
    float4   uGround;          // x = its entry in giLands + 1 (0 = not an auto landscape), y = its material in giMats
};
Texture2D<float4>   uGPos   : register(t0); // prepass world position, a >= 1 valid geometry
Texture2D<float4>   uGNorm  : register(t1); // prepass world normal, a = receiver roughness
Texture2D<float4>   uGIIrr  : register(t5); // DDGI irradiance atlas
Texture2D<float2>   uGIVis  : register(t6); // DDGI visibility atlas
RWTexture2D<float4> uOut    : register(u0); // rgb radiance, a confidence
SamplerState        uLinSamp : register(s1); // linear + clamp

// Painted / auto landscape — HE::GiLandscape; host mirror GILandGpu (224 bytes). cfg: xy = 1/(sizeX,sizeZ),
// z = uvTiling, w = layer count (< 0 = auto landscape: layer = Grass/Dirt/Rock/Snow means, autoWet/autoSlope/
// autoSnow as in GiLandscape.h). rvtA/rvtB: drawn from the Runtime Virtual Texture — the consumer's RvtVolumeA/B
// (RvtLookup.h; rvtB.w = mip count, 0 = not from pages), see giRvtAlbedo below.
struct GiLand { float4x4 worldToLocal; float4 cfg; float4 layer[4]; float4 autoWet; float4 autoSlope; float4 autoSnow; float4 rvtA; float4 rvtB; };
StructuredBuffer<GiLand> giLands : register(t7);
Texture2D<float4> uLandW0 : register(t8);   // one weightmap per landscape, in giLands order
Texture2D<float4> uLandW1 : register(t9);
Texture2D<float4> uLandW2 : register(t10);
Texture2D<float4> uLandW3 : register(t11);
// The real sky (clouds, weather) around the camera for rays that miss, baked each frame (D3D12Renderer::renderSkyReflCube).
// uRays.z = 0: no bake, a miss returns nothing and the composite's cloudless cubemap shows instead.
TextureCube<float4> uSkyRefl : register(t12);
// A landscape drawn from the RVT (giLands[].rvtB.w > 0): its page table (one per landscape, in giLands order) and the
// pool's albedo (hot sRGB view, cold BC7 with bit 23 of the table entry) a hit reads instead of the folded means.
// Bound through the same host convention as D3D12's material draws (RvtLookup.h t40..t46) — valid null views when no
// landscape reads the RVT this frame (D3D12Renderer::runGiReflections / D3D11 leaves them unbound and unread).
Texture2D<uint>         uRvtTable0 : register(t14);
Texture2D<uint>         uRvtTable1 : register(t15);
Texture2D<uint>         uRvtTable2 : register(t16);
Texture2D<uint>         uRvtTable3 : register(t17);
Texture2DArray<float4>  uRvtHot    : register(t18);
Texture2DArray<float4>  uRvtCold   : register(t19);
// What a hit shows: the materials of the ray tracing scene and their textures (HE::GiMaterialGpu and
// HE::GiSurfaceTable, GiSurfaceTable.h). A colour = tile(uv * xf.xy + xf.zw)[channel] * mul + add.
struct GiMat { float4 base; float4 baseUv; float4 baseAdd; float4 emis; float4 emisUv; float4 emisAdd; float4 mask; float4 maskUv; float4 misc; };
StructuredBuffer<GiMat> giMats   : register(t20);
Texture2DArray<float4>  uGiTiles : register(t21); // 256 x 256 sRGB with 9 mips, one layer per texture
SamplerState            uWrapSamp : register(s2); // trilinear + wrap
Texture2D<float>        uHf      : register(t22); // the tile landscape's heights, a max pyramid in the mips
// The ray being traced, for the hole test (giHoleAt), and what a pixel covers along it: x per metre, y at its start.
static float3 gRayO, gRayD;
static float2 gPixel;
bool giHoleAt(int inst, int tri, float t);

static const int kOctSize = 8; // must match the host's kGIProbeOctSize

// Auto landscape material at a hit: the graph's masks from the hit's slope and world height over the slices' mean
// colours. Mirrors HE::giAutoLandscapeAlbedo (GiLandscape.h) and the GL/Metal/Vulkan kernels line for line.
float3 giAutoLandAlbedo(GiLand L, float3 pos, float3 n)
{
    float slope = saturate(1.0 - n.y);
    float rs = L.autoSlope.x, rb = L.autoSlope.y;
    float dirt  = saturate(L.autoSlope.z + smoothstep(rs - rb, rs, slope));
    float3 ground = lerp(L.layer[0].rgb, L.layer[1].rgb, dirt);
    float rock  = smoothstep(rs, rs + rb, slope);
    float3 s1   = lerp(ground, L.layer[2].rgb, rock);
    float snow  = smoothstep(L.autoSnow.x, L.autoSnow.x + L.autoSnow.y, pos.y)
                * (1.0 - smoothstep(L.autoSnow.z, L.autoSnow.z + 0.1, slope));
    float3 s2   = lerp(s1, L.layer[3].rgb, snow);
    float pms   = L.autoSlope.w;
    float flat_ = (1.0 - smoothstep(0.2 * pms, pms, slope)) * (1.0 - snow);
    return lerp(s2, L.autoWet.rgb, L.autoWet.w * flat_);
}

// How far one pixel's footprint stretches in world XZ where the ray meets the surface — the rasterizer's largest XZ
// derivative: 1/cos of the incidence along the in-surface ray direction, times that direction's XZ share (a cliff
// hit from above stretches upwards, not across the ground), never below the unstretched side. Mirrors the Metal
// kernel's giRvtStretch (MetalRenderer.mm) line for line.
float giRvtStretch(float3 rd, float3 n)
{
    float c  = max(abs(dot(rd, n)), 0.1);
    float3 t = rd - n * dot(rd, n);
    float lt = length(t);
    return max((lt > 1e-4 ? length(t.xz) / lt : 1.0) / c, 1.0);
}

// A landscape drawn from the Runtime Virtual Texture: the hit's colour from the pages (the real ground, textures and
// all) instead of the folded means above. RvtLookup.h's page math: the nearest page at the mip whose texel matches
// `footprint` (metres the reflected pixel covers there), the table already pointing a missing page at its nearest
// coarser one. Returns false (no page there, or this landscape is not drawn from a Runtime Virtual Texture) so the
// caller falls back to the paint/auto means. Mirrors MetalRenderer.mm's giRvtAlbedo (HW and SW kernels) line for
// line — rvtB.y = border + 256 * volume id (fmod), bit 23 of the table entry = the cold (BC7) pool. `li` (not a
// Texture2D parameter: fxc does not take resource objects through a ternary/local) selects this landscape's page
// table among uRvtTable0..3; the pool (uRvtHot/uRvtCold) is the same for every landscape.
bool giRvtAlbedo(GiLand L, int li, float3 hitPos, float footprint, out float3 albedoOut)
{
    albedoOut = float3(0.0, 0.0, 0.0);
    if (L.rvtB.w < 0.5) return false;
    float2 uv = (hitPos.xz - L.rvtA.xy) / max(L.rvtA.z, 1e-3);
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) return false;
    int mipCount = max(int(L.rvtB.w + 0.5), 1);
    int pps0     = max(int(L.rvtB.z + 0.5), 1);
    int mip = clamp(int(floor(log2(max(footprint / max(L.rvtA.w, 1e-4), 1.0)))), 0, mipCount - 1);
    int pps = max(pps0 >> mip, 1);
    int2 pg = clamp(int2(uv * float(pps)), int2(0, 0), int2(pps - 1, pps - 1));
    uint e = (li == 0) ? uRvtTable0.Load(int3(pg, mip))
           : (li == 1) ? uRvtTable1.Load(int3(pg, mip))
           : (li == 2) ? uRvtTable2.Load(int3(pg, mip))
                       : uRvtTable3.Load(int3(pg, mip));
    if (e == 0xFFFFFFFFu) return false;
    int slot = int(e & 0x7FFFFFu);
    int eff  = int((e >> 24) & 0x3Fu);
    int ppsE = max(pps0 >> eff, 1);
    float2 g  = uv * float(ppsE);
    float ps = L.rvtB.x, bd = fmod(L.rvtB.y, 256.0);
    float2 tuv = (bd + frac(g) * ps) / (ps + 2.0 * bd);
    albedoOut = ((e & 0x800000u) != 0u) ? uRvtCold.SampleLevel(uLinSamp, float3(tuv, float(slot)), 0.0).rgb
                                        : uRvtHot.SampleLevel(uLinSamp, float3(tuv, float(slot)), 0.0).rgb;
    return true;
}

// Closest hit with the triangle index (the shadow/probe kernels use the cheaper
// pair above and fake the normal with -rayDir; a mirror needs the real one).
bool giBlasHitTri(int inst, int nodeOfs, int triOfs, float3 o, float3 d, float tMin, float tMax,
                  out float tOut, out int triOut)
{
    tOut   = tMax;
    triOut = -1;
    float3 invD = 1.0 / d;
    int stack[64];
    int sp = 0;
    stack[sp++] = nodeOfs;
    bool hit = false;
    float best = tMax;
    while (sp > 0)
    {
        GiNode n = giNodes[stack[--sp]];
        float3 t0 = (n.d0.xyz - o) * invD;
        float3 t1 = (n.d1.xyz - o) * invD;
        float3 lo = min(t0, t1);
        float3 hi = max(t0, t1);
        float tN = max(max(lo.x, lo.y), max(lo.z, tMin));
        float tF = min(min(hi.x, hi.y), min(hi.z, best));
        if (tN > tF) continue;
        int leftFirst = asint(n.d0.w);
        int triCount  = asint(n.d1.w);
        if (triCount > 0)
        {
            for (int i = 0; i < triCount; ++i)
            {
                int   ti = triOfs + leftFirst + i;
                float t;
                // A hole is no hit: asked here, a forest of leaf cards is one walk and not one per card.
                if (giTriHit(giTris[ti], o, d, tMin, best, t) && (giInsts[inst].offsets.z >= 0 || !giHoleAt(inst, ti, t)))
                {
                    hit = true; best = t; tOut = t; triOut = ti;
                }
            }
        }
        else if (sp + 2 <= 64)
        {
            stack[sp++] = nodeOfs + leftFirst;
            stack[sp++] = nodeOfs + leftFirst + 1;
        }
    }
    return hit;
}

int giSceneClosestHitTri(float3 o, float3 d, float tMin, float tMax, out float tOut, out int triOut)
{
    int   bestInst = -1;
    float best     = tMax;
    triOut = -1;
    float3 invD = 1.0 / d;
    int todo[32];
    int n = 0;
    if (uGiCount.x > 0) todo[n++] = uGiCount.x;
    [loop] while (n > 0)
    {
        int i = todo[--n];
        if (i >= 0)
        {
            int2 next;
            int  hits = giTreeHit(i, o, invD, tMin, best, next);
            if (hits > 0 && n < 31) { todo[n++] = next.x; if (hits > 1) todo[n++] = next.y; }
            continue;
        }
        i = ~i;
        float3 oL = mul(giInsts[i].invTransform, float4(o, 1.0)).xyz;
        float3 dL = mul((float3x3)giInsts[i].invTransform, d);
        float t; int tri;
        if (giBlasHitTri(i, giInsts[i].offsets.x, giInsts[i].offsets.y, oL, dL, tMin, best, t, tri))
        {
            best = t; bestInst = i; triOut = tri;
        }
    }
    tOut = best;
    return bestInst;
}

// World-space geometric normal of triangle `tri` on instance `inst`, facing
// AGAINST the incoming ray. The BVH triangles are object space, so the normal
// moves with the inverse-transpose of object->world, and invTransform IS
// world->object: transpose(M) * n == mul(n, M) in HLSL's row-vector form.
float3 giHitNormal(int inst, int tri, float3 rayDir)
{
    GiTri t = giTris[tri];
    float3 nL = cross(t.v1.xyz - t.v0.xyz, t.v2.xyz - t.v0.xyz);
    float3 nW = mul(nL, (float3x3)giInsts[inst].invTransform);
    float len = length(nW);
    if (len < 1e-12) return -rayDir;
    nW /= len;
    return (dot(nW, rayDir) > 0.0) ? -nW : nW;
}

// Where on its mesh a hit lies: the material (index into giMats), the triangle's packed UV at the hit and the
// UV area one square metre covers (for the mip). HE::packGiTriangleAttributes wrote the .w lanes; an instance's
// offsets.z = first material | count << 24, negative when one of them has holes. Mirrors the GL, Vulkan and Metal
// kernels line for line.
struct GiHitUv { int mat; float2 uv; float uvArea; };
GiHitUv giHitUv(int inst, int tri, float3 hitPos)
{
    GiTri t = giTris[tri];
    float3x3 toObj = (float3x3)giInsts[inst].invTransform;
    uint3  w  = uint3(asuint(t.v0.w), asuint(t.v1.w), asuint(t.v2.w));
    float2 a  = float2(float(w.x >> 16u), float(w.x & 0x3FFFu)) / 16383.0;
    float2 b  = float2(float(w.y >> 16u), float(w.y & 0x3FFFu)) / 16383.0;
    float2 c  = float2(float(w.z >> 16u), float(w.z & 0x3FFFu)) / 16383.0;
    int slot  = int(((w.x >> 14u) & 3u) | (((w.y >> 14u) & 3u) << 2u) | (((w.z >> 14u) & 3u) << 4u));
    float3 e1 = t.v1.xyz - t.v0.xyz, e2 = t.v2.xyz - t.v0.xyz;
    float3 n  = cross(e1, e2);
    float3 p  = mul(giInsts[inst].invTransform, float4(hitPos, 1.0)).xyz - t.v0.xyz;
    float  nn = max(dot(n, n), 1e-20);
    float  u  = dot(cross(p, e2), n) / nn;
    float  v  = dot(cross(e1, p), n) / nn;
    GiHitUv h;
    int run  = giInsts[inst].offsets.z;
    h.mat    = (run & 0xFFFFFF) + min(slot, max(((run >> 24) & 127) - 1, 0));
    h.uv     = a + (b - a) * u + (c - a) * v;
    float area = length(mul(n, toObj)) / max(abs(determinant(toObj)), 1e-20); // the triangle in world space, twice
    h.uvArea = abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / max(area, 1e-12);
    return h;
}

// One texture of a material at that place. `code` = channel (0 rgb, 1..4 one lane) + 8 for the mean; `footprint` =
// metres the reflected pixel covers there.
float4 giTile(float layer, float4 xf, float code, GiHitUv h, float footprint)
{
    int   ch  = int(code + 0.5);
    float lod = (ch >= 8) ? 8.0
              : clamp(0.5 * log2(max(h.uvArea * abs(xf.x * xf.y) * 65536.0 * footprint * footprint, 1e-9)), 0.0, 8.0);
    float4 s  = uGiTiles.SampleLevel(uWrapSamp, float3(h.uv * xf.xy + xf.zw, layer), lod);
    ch = ch & 7;
    return (ch == 0) ? s : (ch == 1) ? s.xxxx : (ch == 2) ? s.yyyy : (ch == 3) ? s.zzzz : s.wwww;
}

// Has the material a hole where the traced ray meets this triangle: Masked and below its cutoff (leaves on cards)?
bool giHoleAt(int inst, int tri, float t)
{
    GiHitUv h = giHitUv(inst, tri, gRayO + gRayD * t);
    GiMat   m = giMats[h.mat];
    return m.mask.z > 0.0 && giTile(m.mask.w, m.maskUv, m.misc.x, h, gPixel.y + gPixel.x * t).x * m.mask.x + m.mask.y < m.mask.z;
}

// The closest hit that is not a hole. The software traversal passes them over itself, and a loop around it here
// would double the cost of the whole trace; the hardware kernel has its own version, which starts again behind each
// hole. `pixel` = metres one pixel covers per metre of ray, `pixel0` = at its start.
int giSceneVisibleHitTri(float3 o, float3 d, float tMin, float tMax, float pixel, float pixel0,
                         out float tOut, out int triOut, out GiHitUv hit)
{
    gRayO = o; gRayD = d; gPixel = float2(pixel, pixel0);
    hit.mat = 0; hit.uv = float2(0.0, 0.0); hit.uvArea = 0.0;
    int inst = giSceneClosestHitTri(o, d, tMin, tMax, tOut, triOut);
    if (inst >= 0) hit = giHitUv(inst, triOut, o + d * tOut);
    return inst;
}

float hfBilinear(float2 tp)
{
    float2 f  = clamp(tp, 0.0, uHfParams.z);
    int2   i0 = int2(floor(f));
    int2   i1 = min(i0 + 1, int2(uHfParams.zz));
    float2 w  = f - float2(i0);
    return lerp(lerp(uHf.Load(int3(i0.x, i0.y, 0)), uHf.Load(int3(i1.x, i0.y, 0)), w.x),
                lerp(uHf.Load(int3(i0.x, i1.y, 0)), uHf.Load(int3(i1.x, i1.y, 0)), w.x), w.y);
}

// Where the ray meets the tile landscape's ground, if it does before tMax: the march of the shadow kernels'
// hfAnyHit (kGiHeightfieldHLSL), which stops at the first crossing, the closest one (a height field has no
// overhangs). The normal comes from the field's slope there. Mirrors kGiHeightfieldGLSL's hfClosestHit.
bool hfClosestHit(float3 o, float3 d, float tMin, float tMax, out float tOut, out float3 nOut)
{
    tOut = tMax;
    nOut = float3(0.0, 1.0, 0.0);
    if (uHfParams.w < 0.5) return false;
    float3 oL = mul(uHfWorldToLocal, float4(o, 1.0)).xyz;
    float3 dL = mul((float3x3)uHfWorldToLocal, d);
    float2 texPerLocal = uHfParams.xy * uHfParams.z;           // local XZ -> texels
    float2 tp0 = (oL.xz * uHfParams.xy + 0.5) * uHfParams.z;
    float2 tpd = dL.xz * texPerLocal;                          // texels per unit t
    float  texLen = max(length(tpd), 1e-6);
    // The part of the ray over the clipmap and below its highest point.
    float2 inv = 1.0 / (abs(tpd) + 1e-9) * sign(tpd + 1e-12);
    float2 ta  = (0.0 - tp0) * inv, tb = (uHfParams.z - tp0) * inv;
    float2 tlo = min(ta, tb), thi = max(ta, tb);
    float t0 = max(tMin, max(tlo.x, tlo.y));
    float t1 = min(tMax, min(thi.x, thi.y));
    if (abs(dL.y) > 1e-9)
    {
        float tH = (uHfParams2.y - oL.y) / dL.y;
        if (dL.y < 0.0) t0 = max(t0, tH); else t1 = min(t1, tH);
    }
    else if (oL.y > uHfParams2.y) return false;
    if (t0 >= t1) return false;
    // A receiver on the drawn (coarser) ground can lie a little under the exact field: no hit on its own ground.
    float hS   = hfBilinear(tp0 + tpd * t0);
    float yS   = oL.y + dL.y * t0;
    float lift = (hS - yS) < 8.0 ? max(0.0, hS + 0.15 - yS) : 0.0;
    int   topLvl = int(uHfParams2.x);
    int   lvl    = min(2, topLvl);
    float t      = t0;
    int   steps  = int(uHfParams2.w);
    [loop] for (int it = 0; it < steps; ++it)
    {
        if (t >= t1) return false;
        float2 tp = tp0 + tpd * t;
        float  y  = oL.y + dL.y * t + lift;
        int2   cell = min(int2(floor(tp)) >> lvl, max(1, (int(uHfParams.z) + 1) >> lvl) - 1);
        float  m  = uHf.Load(int3(cell, lvl));
        float  dt = 0.5 * float(1 << lvl) / texLen;
        if (min(y, y + dL.y * dt) > m + 0.02) { t += dt; lvl = min(lvl + 1, topLvl); }
        else if (lvl > 0) lvl -= 1;
        else if (y >= hfBilinear(tp) - 0.02) t += 0.5 / texLen;
        else
        {
            tOut = t;
            nOut = normalize(float3((hfBilinear(tp - float2(1.0, 0.0)) - hfBilinear(tp + float2(1.0, 0.0))) * 0.5 * texPerLocal.x, 1.0,
                                    (hfBilinear(tp - float2(0.0, 1.0)) - hfBilinear(tp + float2(0.0, 1.0))) * 0.5 * texPerLocal.y));
            return true;
        }
    }
    return false;
}

// SYNC: the scene shader's giOctEncode / sampleDDGIIrradiance (the sampled
// variant WITH the Chebyshev visibility test) and the GL kernel's copy. Pinned
// by the "DDGI probe sampling on the shading side" subcase of test_culling.cpp.
float2 giOctEncode(float3 n)
{
    float2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
    float2 signP = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return (n.z <= 0.0) ? ((1.0 - abs(p.yx)) * signP) : p;
}

float3 sampleDDGIIrradiance(float3 P, float3 N)
{
    int gx = int(uGridCounts.x), gy = int(uGridCounts.y), gz = int(uGridCounts.z);
    if (gx <= 0 || gy <= 0 || gz <= 0) return float3(0.0, 0.0, 0.0);
    int probesPerRow = max(1, int(uGridCounts.w));
    int probeRows    = int(ceil(float(gx * gy * gz) / float(probesPerRow)));
    float2 atlasSizeTexels = float2(float(probesPerRow), float(probeRows)) * float(kOctSize);
    float spacing = max(uGridOrigin.w, 1e-4);

    float3 gridSpace = (P - uGridOrigin.xyz) / spacing;
    float3 base      = floor(gridSpace);
    float3 fracP     = gridSpace - base;

    float3 sumColor  = float3(0.0, 0.0, 0.0);
    float  sumWeight = 0.0;
    for (int i = 0; i < 8; ++i)
    {
        float3 offs = float3(float(i & 1), float((i >> 1) & 1), float((i >> 2) & 1));
        float3 cell = base + offs;
        if (any(cell < 0.0) || cell.x >= float(gx) || cell.y >= float(gy) || cell.z >= float(gz))
            continue;
        int probeIndex = int(cell.x) + int(cell.y) * gx + int(cell.z) * gx * gy;

        float3 trilinear = lerp(1.0 - fracP, fracP, offs);
        float weight = trilinear.x * trilinear.y * trilinear.z;
        if (weight <= 1e-5) continue;

        float3 probePos   = uGridOrigin.xyz + cell * spacing;
        float3 toProbe    = probePos - P;
        float  dist       = max(length(toProbe), 1e-4);
        float3 dirToProbe = toProbe / dist;

        weight *= max(0.05, dot(N, dirToProbe) * 0.5 + 0.5);

        float2 tileOrigin = float2(float(probeIndex % probesPerRow),
                                   float(probeIndex / probesPerRow)) * float(kOctSize);

        float2 visUV = (tileOrigin + (giOctEncode(-dirToProbe) * 0.5 + 0.5) * float(kOctSize)) / atlasSizeTexels;
        float2 visSample = uGIVis.SampleLevel(uLinSamp, visUV, 0).rg;
        float mean = visSample.x, mean2 = visSample.y;
        float variance = abs(mean2 - mean * mean);
        float chebyshev = 1.0;
        if (dist > mean)
        {
            float d = dist - mean;
            chebyshev = variance / (variance + d * d);
            chebyshev = chebyshev * chebyshev * chebyshev;
        }
        weight *= max(chebyshev, 0.05);

        float2 irrUV = (tileOrigin + (giOctEncode(N) * 0.5 + 0.5) * float(kOctSize)) / atlasSizeTexels;
        sumColor  += uGIIrr.SampleLevel(uLinSamp, irrUV, 0).rgb * weight;
        sumWeight += weight;
    }
    return sumColor / max(sumWeight, 1e-4);
}

// SYNC: the same hash/cone pair as kGiShadowCSHLSL (a separate compilation unit).
uint3 giPcg3d(uint3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}
float2 giHash2(uint2 gid, float seed)
{
    uint3 h = giPcg3d(uint3(gid, 0u));
    return frac(float2(h.xy >> 8u) * (1.0 / 16777216.0) + seed * float2(0.7548776662, 0.5698402910));
}
float3 giConeSample(float3 L, float angleRad, float2 xi)
{
    float3 up = (abs(L.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 T  = normalize(cross(up, L));
    float3 B  = cross(L, T);
    float r   = sin(angleRad) * sqrt(xi.x);
    float phi = 6.28318530718 * xi.y;
    return normalize(L + T * (r * cos(phi)) + B * (r * sin(phi)));
}

[numthreads(8, 8, 1)]
void GiReflCS(uint3 gid3 : SV_DispatchThreadID)
{
    uint2 gid = gid3.xy;
    if (float(gid.x) >= uFrame.y || float(gid.y) >= uFrame.z) return;
    int2 px = int2(gid);

    // The result has the prepass' size, so the receiver is a plain texel fetch.
    float4 pv = uGPos.Load(int3(px, 0));
    // Background, or a receiver too rough to show a traced reflection: confidence
    // 0 means the composite keeps the sky-cube term, the right answer for both.
    if (pv.a < 0.5) { uOut[px] = float4(0.0, 0.0, 0.0, 0.0); return; }
    float4 nm    = uGNorm.Load(int3(px, 0));
    float  rough = nm.a;
    if (rough > uReflParams.y) { uOut[px] = float4(0.0, 0.0, 0.0, 0.0); return; }

    float3 N = nm.xyz; // already normalized by kGiGBufPS before it writes uGNorm
    float3 V = normalize(uCamPos.xyz - pv.xyz);
    float3 R = reflect(-V, N);
    // Near-mirrors keep ONE deterministic ray (a cone narrower than a pixel would
    // only dither the silhouette); rougher receivers spend the tier's rays.
    float coneW = (uFrame.w > 0.5 && rough > 0.08) ? rough * 0.5 : 0.0;
    int   rays  = (coneW > 1e-3) ? clamp(int(uRays.x), 1, 8) : 1;
    // Normal-offset origin + a min-t, the same self-intersection guards the
    // shadow kernel uses.
    float3 origin = pv.xyz + N * 0.05;

    float3 outRadiance = float3(0.0, 0.0, 0.0);
    float  outConf     = 0.0;
    [loop] for (int sIdx = 0; sIdx < rays; ++sIdx)
    {
        float3 Rs = R;
        if (coneW > 1e-3)
        {
            // The sample index goes into the hashed pixel id, not the seed: every
            // sample gets its own per-pixel offset under the same R2 frame step.
            float2 xi = giHash2(gid + uint2(0u, uint(sIdx) * 65536u), uFrame.x);
            Rs = giConeSample(R, coneW, float2((float(sIdx) + xi.x) / float(rays), xi.y));
            if (dot(Rs, N) <= 0.0) Rs = R;
        }

        float dist; int tri; GiHitUv hit;
        float camDist = length(pv.xyz - uCamPos.xyz);
        int hitInst = giSceneVisibleHitTri(origin, Rs, 0.02, max(uReflParams.x, 1.0), uRays.w, camDist * uRays.w, dist, tri, hit);
        // The tile landscape, no farther than the mesh that was hit.
        float hfT; float3 hfN;
        bool ground = hfClosestHit(origin, Rs, 0.02, (hitInst >= 0) ? dist : max(uReflParams.x, 1.0), hfT, hfN);
        if (ground) { hitInst = 0; dist = hfT; hit.mat = int(uGround.y); hit.uv = float2(0.0, 0.0); hit.uvArea = 0.0; }
        if (hitInst < 0)
        {
            // Miss -> the sky. With the bake it is a full sample (the receiver's confidence, like a hit at close range)
            // carrying the REAL sky, so a mirror shows clouds and a part-miss glossy lobe averages hit and sky; without it
            // nothing is added and the composite keeps the cloudless analytic cube. Mirrors the GL, Metal and Vulkan kernels.
            if (uRays.z > 0.5)
            {
                outRadiance += uSkyRefl.SampleLevel(uLinSamp, Rs, 0).rgb;
                outConf     += 1.0;
            }
            continue;
        }

        float3 hitPos = origin + Rs * dist;
        float3 hitN;
        float3 tint = float3(1.0, 1.0, 1.0);
        if (ground) hitN = hfN;
        else { hitN = giHitNormal(hitInst, tri, Rs); tint = giInsts[hitInst].baseColor.rgb; }
        // The material at this point, with its textures. The mip follows what one SCREEN pixel covers there, seen
        // through the mirror (as the landscape's page mip below), widened by the lobe; 1 / cos stretches it one way
        // only, so half of it (the square root) goes into a mip that is the same in both.
        GiMat  mat    = giMats[hit.mat];
        float  cover  = (camDist + dist) * uRays.w / sqrt(max(abs(dot(Rs, hitN)), 0.1)) + dist * rough * rough;
        float3 albedo = mat.baseAdd.rgb;
        if (mat.base.w >= 0.0) albedo += giTile(mat.base.w, mat.baseUv, mat.baseAdd.w, hit, cover).rgb * mat.base.rgb;
        albedo = max(albedo, float3(0.0, 0.0, 0.0)) * tint; // the object's own tint
        // Landscape hit: the colour at THIS point instead of one flat colour for the whole terrain. A landscape is
        // a heightfield over an axis-aligned local rect whose mesh UVs are linear in it, so the hit POSITION
        // recovers the UV (no per-vertex UV in the BVH). An auto landscape (cfg.w < 0) has no paint: its colour
        // follows the hit's slope and height (hitN faces the ray). Mirrors the GL, Metal and Vulkan kernels.
        {
            int li = ground ? int(uGround.x + 0.5) - 1 : int(giInsts[hitInst].baseColor.a + 0.5) - 1;
            // No GetDimensions() bound here (dropped): undefined on a root-bound StructuredBuffer per the D3D12
            // spec — no size travels with a root SRV. It was returning a count smaller than giLandsCpu.size() with
            // >= 2 landscapes, silently discarding every hit on landscape index >= 1 (found while bringing up the
            // RVT page read below — two landscapes in the witness tripped it; not RVT-specific). giLandsCpu/
            // giLandSB are rebuilt together every frame, so li < 4 already bounds a valid index into whatever is
            // actually there.
            if (li >= 0 && li < 4)
            {
                GiLand L = giLands[li];
                // Metres one SCREEN pixel covers at the hit, seen through the mirror (uRays.w = radians per screen
                // pixel from the real projection/output height, NOT the trace's own resolution; widened by the lobe,
                // GGX alpha = roughness^2 — a mirror adds nothing): the RVT mip the rasterizer would pick for that
                // ground seen directly. Mirrors the Metal kernel's footprint line for line.
                float footprint = (length(pv.xyz - uCamPos.xyz) + dist) * uRays.w * giRvtStretch(Rs, hitN)
                                + dist * rough * rough;
                float3 rvtAlbedo;
                if (giRvtAlbedo(L, li, hitPos, footprint, rvtAlbedo))
                    albedo = rvtAlbedo;
                else if (L.cfg.w < -0.5)
                    albedo = giAutoLandAlbedo(L, hitPos, hitN);
                else if (int(L.cfg.w) > 0)
                {
                    float3 lp  = mul(L.worldToLocal, float4(hitPos, 1.0)).xyz;
                    float2 luv = (float2(lp.x, lp.z) * L.cfg.xy + 0.5) * L.cfg.z;
                    float4 lw  = (li == 0) ? uLandW0.SampleLevel(uLinSamp, luv, 0)
                               : (li == 1) ? uLandW1.SampleLevel(uLinSamp, luv, 0)
                               : (li == 2) ? uLandW2.SampleLevel(uLinSamp, luv, 0)
                                           : uLandW3.SampleLevel(uLinSamp, luv, 0);
                    float3 lsum = float3(0.0, 0.0, 0.0);
                    float  wsum = 0.0;
                    int layers = int(L.cfg.w);
                    for (int k = 0; k < layers && k < 4; ++k)
                    {
                        if (lw[k] <= 0.0) continue;
                        lsum += L.layer[k].rgb * lw[k];
                        wsum += lw[k];
                    }
                    albedo = (wsum > 1e-4) ? lsum / wsum : L.layer[0].rgb;
                }
            }
        }

        // Hit shading: emissive first (a glowing object shows in a mirror even
        // unlit; the probe field deliberately does not carry it), then the sun,
        // the local lights and the probe field.
        float3 radiance = mat.emisAdd.rgb;
        if (mat.emis.w >= 0.0) radiance += giTile(mat.emis.w, mat.emisUv, mat.emisAdd.w, hit, cover).rgb * mat.emis.rgb;
        radiance = max(radiance, float3(0.0, 0.0, 0.0));
        float ndl = max(dot(hitN, uSunDir.xyz), 0.0);
        if (ndl > 0.0 && dot(uSunColor.rgb, float3(1.0, 1.0, 1.0)) > 1e-5)
        {
            if (giSceneAnyHit(hitPos + hitN * 0.05, uSunDir.xyz, 0.02, 10000.0)) ndl = 0.0;
            radiance += albedo * uSunColor.rgb * ndl;
        }
        int lightCount = int(uSunDir.w);
        for (int i = 0; i < lightCount; ++i)
        {
            float3 toL = uLightPosRange[i].xyz - hitPos;
            float d  = max(length(toL), 1e-4);
            float range = max(uLightPosRange[i].w, 1e-4);
            if (d >= range) continue;
            float3 L = toL / d;
            float ndl2 = max(dot(hitN, L), 0.0);
            if (ndl2 <= 0.0) continue;
            float atten = 1.0 - d / range;
            atten *= atten;
            if (uLightColorType[i].w > 1.5)
            {
                float c       = dot(-L, normalize(uLightDirCos[i].xyz));
                float cosCone = uLightDirCos[i].w;
                atten *= smoothstep(cosCone, lerp(cosCone, 1.0, 0.2), c);
            }
            if (atten <= 0.0) continue;
            if (giSceneAnyHit(hitPos + hitN * 0.05, L, 0.02, max(d - 0.1, 0.02))) continue;
            radiance += albedo * uLightColorType[i].rgb * ndl2 * atten;
        }
        // Indirect: the probe field at the hit, what makes this reflection
        // "GI-based" rather than a second, differently lit scene. Only when the
        // atlases are filled; the flat floor is added either way.
        if (uReflParams.w > 0.5)
            radiance += albedo * sampleDDGIIrradiance(hitPos, hitN) * uReflParams.z;
        radiance += albedo * uAmbient.rgb;

        // Confidence fades toward the ray's far end (probe grid ends, geometry
        // outside the BVH): fading into the sky term is the graceful failure.
        float conf = 1.0 - smoothstep(uReflParams.x * 0.75, uReflParams.x, dist);
        outRadiance += radiance;
        outConf     += conf;
    }
    // Averaged over the rays traced: a missed sample adds nothing to either, so a
    // lobe half off the geometry gets a proportionally lower confidence.
    uOut[px] = float4(outRadiance / float(rays), outConf / float(rays));
}
)HLSL";

// Separable 5-tap Gaussian over the half-res reflection result, CONFIDENCE-
// weighted (a miss contributes no colour, so the edges of a hit region do not
// bleed toward black). Port of kGiReflBlurFS. uDir.xy = one-stride UV step.
inline constexpr const char* kGiReflBlurHLSL = R"HLSL(
Texture2D    uSrc     : register(t0);
SamplerState uLinSamp : register(s1); // linear + clamp
cbuffer GiReflBlurCB : register(b0) { float4 uDir; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    const float w[5] = { 0.0625, 0.25, 0.375, 0.25, 0.0625 };
    float3 sumC = float3(0.0, 0.0, 0.0);
    float  sumA = 0.0;
    [unroll] for (int k = -2; k <= 2; ++k)
    {
        float4 s  = uSrc.SampleLevel(uLinSamp, i.uv + uDir.xy * float(k), 0);
        float  wi = w[k + 2];
        sumC += s.rgb * s.a * wi;
        sumA += s.a * wi;
    }
    return float4(sumC / max(sumA, 1e-4), sumA);
}
)HLSL";

// Roughness lerp between the SHARP trace and the blurred copy (GL's
// kGiReflMixFS): a mirror stays a mirror, a rough receiver takes the blur. The
// sharp copy may only win where the trace is deterministic (the kernel opens its
// cone above roughness 0.08). t0 = sharp, t1 = blurred, t2 = prepass normal
// (a = roughness, read as a texel: it has this target's size). uParams.x = the
// resolution floor.
inline constexpr const char* kGiReflMixHLSL = R"HLSL(
Texture2D    uSharp   : register(t0);
Texture2D    uBlurred : register(t1);
Texture2D    uGNorm   : register(t2);
SamplerState uLinSamp : register(s1);
cbuffer GiReflMixCB : register(b0) { float4 uParams; };
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    float rough = saturate(uGNorm.Load(int3(int2(i.pos.xy), 0)).a);
    float t = max(saturate(uParams.x), smoothstep(0.08, 0.25, rough));
    return lerp(uSharp.SampleLevel(uLinSamp, i.uv, 0), uBlurred.SampleLevel(uLinSamp, i.uv, 0), t);
}
)HLSL";

// ─── World-preview pixel shaders (IRenderer::RenderWorldPreview) ─────────────
// Ports of GL's kMeshPreviewFS / kSkelPreviewFS: the preview's own fixed
// lighting — no shadow map, SSAO, IBL or fog is bound in a preview target —
// with the same numbers, so a mesh viewer shows the same picture on every
// backend. Paired with the backend's scene VS (static) and VSMainSkinned
// (skinned), whose VSOut this repeats; b0 is their PerObject block (color.a =
// has-texture, pbr.xy = metallic/roughness), b1 the preview's light.
// uSun.w > 0 arms the sun (xyz points TOWARD it); w == 0 keeps the studio
// light the thumbnails were always rendered with.
// The albedo register is a macro because the two backends' root layouts put it
// in different places; D3D11 takes the default.
inline constexpr const char* kWorldPreviewPSHLSL = R"HLSL(
#ifndef HE_PREVIEW_TEX_REG
#define HE_PREVIEW_TEX_REG t0
#endif
cbuffer PerObject : register(b0)
{
    float4x4 uMVP;
    float4x4 uModel;
    float4   uColor;    // rgb = base color, a = hasTexture (0/1)
    float4   uPBR;      // x = metallic, y = roughness
};
cbuffer PreviewLight : register(b1)
{
    float4 uCamPos;     // xyz
    float4 uSun;        // xyz toward the light, w > 0 = armed
    float4 uSunColor;   // rgb
    float4 uAmbient;    // rgb
};
Texture2D    uPreviewTex  : register(HE_PREVIEW_TEX_REG);
SamplerState uPreviewSamp : register(s0);
struct VSOut { float4 clip : SV_POSITION; float3 worldPos : TEXCOORD0; float3 normal : TEXCOORD1; float2 uv : TEXCOORD2; };

float3 previewAlbedo(float2 uv)
{
    return uColor.a > 0.5 ? uPreviewTex.Sample(uPreviewSamp, uv).rgb * uColor.rgb : uColor.rgb;
}

float4 PSPreviewMesh(VSOut i) : SV_Target
{
    bool   lit = uSun.w > 0.0;
    float3 L   = lit ? normalize(uSun.xyz) : normalize(float3(0.45, 0.75, 0.55));
    float3 lc  = lit ? uSunColor.rgb : float3(1.0, 1.0, 1.0);
    float3 amb = lit ? uAmbient.rgb  : float3(0.32, 0.32, 0.32);
    float3 N = normalize(i.normal);
    float3 V = normalize(uCamPos.xyz - i.worldPos);
    float3 H = normalize(L + V);
    float diff  = max(dot(N, L), 0.0);
    float rough = clamp(uPBR.y, 0.05, 1.0);
    float spec  = pow(max(dot(N, H), 0.0), lerp(128.0, 8.0, rough))
                * (1.0 - rough) * lerp(0.25, 1.0, saturate(uPBR.x));
    float3 lightIn = amb + lc * (lit ? diff : 0.68 * diff);
    return float4(previewAlbedo(i.uv) * lightIn + spec * lc, 1.0);
}

float4 PSPreviewSkinned(VSOut i) : SV_Target
{
    bool   lit = uSun.w > 0.0;
    float3 L   = lit ? normalize(uSun.xyz) : normalize(float3(0.45, 0.75, 0.55));
    float3 lc  = lit ? uSunColor.rgb : float3(1.0, 1.0, 1.0);
    float3 amb = lit ? uAmbient.rgb  : float3(0.35, 0.35, 0.35);
    float diff = max(dot(normalize(i.normal), L), 0.0);
    return float4(previewAlbedo(i.uv) * (amb + lc * (lit ? diff : 0.65 * diff)), 1.0);
}
)HLSL";

} // namespace HE::hlsl
