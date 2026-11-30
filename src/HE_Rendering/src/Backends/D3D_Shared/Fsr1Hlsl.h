#pragma once

// ─── AMD FSR 1 (EASU + RCAS) for the D3D11 and D3D12 backends ───────────────
// The spatial upscaler for a render scale below 1 without a temporal upscaler (Hive topic 356, contract of 30.11. in
// docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md): the post chain runs at the render size, EASU scales its finished
// LDR image to the display size, RCAS sharpens that. Both passes are fullscreen triangles (kFSTriangleVS) and read
// their constant blocks from b0 — 4 uint4 that HE::Fsr1::easu / rcas compute with AMD's own setup on the CPU.
//
// AMD's headers are not copied in here: D3DCompile asks Fsr1Include for "ffx_a.h" / "ffx_fsr1.h" and gets the text
// he_fsr1 embedded at configure time (HE::Fsr1::headerText), so the vendored files stay the one source. The build's
// fxc check (scripts/validate_embedded_shaders.py) reaches them through /I vendor/fidelityfx-fsr1 instead.
// A compile with an include handler bypasses the D3D bytecode cache (D3DStartupTiming.h: "plain" requests only).

#include <HorizonRendering/Fsr1.h>

#include <d3dcommon.h>
#include <cstring>

namespace HE::hlsl
{
// EASU (edge-adaptive spatial upsampling): render size → display size. AMD's gather path: each callback returns one
// channel of the 2x2 quad (the 12-tap kernel is built from four gathers). Linear-clamp sampler at s0.
inline constexpr const char* kFsr1EasuHLSL = R"HLSL(
#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"
cbuffer Fsr1CB : register(b0) { uint4 con0; uint4 con1; uint4 con2; uint4 con3; };
Texture2D<float4> uIn   : register(t0);
SamplerState      uSamp : register(s0);
#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return uIn.GatherRed  (uSamp, p, int2(0, 0)); }
AF4 FsrEasuGF(AF2 p) { return uIn.GatherGreen(uSamp, p, int2(0, 0)); }
AF4 FsrEasuBF(AF2 p) { return uIn.GatherBlue (uSamp, p, int2(0, 0)); }
#include "ffx_fsr1.h"
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    AF3 c;
    FsrEasuF(c, AU2(i.pos.xy), con0, con1, con2, con3);
    return float4(c, 1.0);
}
)HLSL";

// RCAS (robust contrast-adaptive sharpening) at the display size. Texel loads, no sampler; out of range a Load gives 0,
// which RCAS's min/max ring turns into no sharpening on the border row (lobe 0), not a dark edge.
inline constexpr const char* kFsr1RcasHLSL = R"HLSL(
#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"
cbuffer Fsr1CB : register(b0) { uint4 con0; uint4 con1; uint4 con2; uint4 con3; };
Texture2D<float4> uIn : register(t0);
#define FSR_RCAS_F 1
AF4 FsrRcasLoadF(ASU2 p) { return uIn.Load(int3(p, 0)); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "ffx_fsr1.h"
struct In { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
float4 main(In i) : SV_Target
{
    AF3 c;
    FsrRcasF(c.r, c.g, c.b, AU2(i.pos.xy), con0);
    return float4(c, 1.0);
}
)HLSL";

// D3DCompile's include handler for the two strings above. The text is static (he_fsr1's arrays), so Close frees nothing.
struct Fsr1Include final : ID3DInclude
{
    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* bytes) override
    {
        const char* text = HE::Fsr1::headerText(name);
        if (!text) return E_FAIL;
        *data  = text;
        *bytes = static_cast<UINT>(std::strlen(text));
        return S_OK;
    }
    HRESULT __stdcall Close(LPCVOID) override { return S_OK; }
};
}
