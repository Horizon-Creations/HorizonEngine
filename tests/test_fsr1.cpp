// AMD FSR 1 (EASU + RCAS): the constant blocks every spatially upscaling backend uploads, computed by AMD's own
// FsrEasuCon / FsrRcasCon on the CPU (HE::Fsr1), and the header text the runtime shader compilers get.
#include "doctest.h"

#include <HorizonRendering/Fsr1.h>

#include <bit>
#include <cstdint>
#include <cstring>
#include <initializer_list>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "../src/HE_Rendering/src/Backends/D3D_Shared/Fsr1Hlsl.h"
#endif

namespace
{
uint32_t bits(float f) { return std::bit_cast<uint32_t>(f); }
}

TEST_CASE("FSR 1: EASU constants follow AMD's setup for a 2x upscale")
{
    const HE::Fsr1::EasuConstants c = HE::Fsr1::easu(960.0f, 540.0f, 960.0f, 540.0f, 1920.0f, 1080.0f);
    // Output pixel -> input pixel: half the size, centred (0.5 * 0.5 - 0.5). The offset is a multiply-subtract a compiler
    // may fuse (clang on arm64 does), so it is compared as a float, not by its bits.
    CHECK(c.con0[0] == bits(0.5f));
    CHECK(c.con0[1] == bits(0.5f));
    CHECK(std::bit_cast<float>(c.con0[2]) == doctest::Approx(-0.25f));
    CHECK(std::bit_cast<float>(c.con0[3]) == doctest::Approx(-0.25f));
    // Texel steps of the 12-tap pattern, in the input texture's uv.
    CHECK(c.con1[0] == bits(1.0f / 960.0f));
    CHECK(c.con1[1] == bits(1.0f / 540.0f));
    CHECK(c.con1[3] == bits(-1.0f / 540.0f));
    CHECK(c.con2[1] == bits(2.0f / 540.0f));
    CHECK(c.con3[1] == bits(4.0f / 540.0f));
    CHECK(c.con3[2] == 0u);
    CHECK(c.con3[3] == 0u);

    // A viewport smaller than its texture (dynamic resolution): the scale follows the viewport, the steps the texture.
    const HE::Fsr1::EasuConstants d = HE::Fsr1::easu(640.0f, 360.0f, 1280.0f, 720.0f, 1280.0f, 720.0f);
    CHECK(d.con0[0] == bits(0.5f));
    CHECK(d.con1[0] == bits(1.0f / 1280.0f));
}

TEST_CASE("FSR 1: RCAS sharpness maps AA Sharpness to stops and packs halves")
{
    CHECK(HE::Fsr1::rcasStops(1.0f) == doctest::Approx(0.0f));
    CHECK(HE::Fsr1::rcasStops(0.0f) == doctest::Approx(2.0f));
    CHECK(HE::Fsr1::rcasStops(0.35f) == doctest::Approx(1.3f));
    CHECK(HE::Fsr1::rcasStops(5.0f) == doctest::Approx(0.0f));   // clamped

    const HE::Fsr1::RcasConstants max = HE::Fsr1::rcas(0.0f);
    CHECK(max.con0[0] == bits(1.0f));
    CHECK(max.con0[1] == 0x3C003C00u);   // 1.0 as two halves (the packed 16-bit path)
    const HE::Fsr1::RcasConstants one = HE::Fsr1::rcas(1.0f);
    CHECK(one.con0[0] == bits(0.5f));
    CHECK(one.con0[1] == 0x38003800u);
    CHECK(one.con0[2] == 0u);
}

TEST_CASE("FSR 1: AMD's headers are embedded for the runtime shader compilers")
{
    const char* a = HE::Fsr1::headerText("ffx_a.h");
    const char* f = HE::Fsr1::headerText("ffx_fsr1.h");
    REQUIRE(a != nullptr);
    REQUIRE(f != nullptr);
    CHECK(std::strstr(a, "A_GPU") != nullptr);
    CHECK(std::strstr(f, "FsrEasuF") != nullptr);
    CHECK(std::strstr(f, "FsrRcasF") != nullptr);
    CHECK(std::strlen(a) > 100000);
    CHECK(HE::Fsr1::headerText("ffx_cas.h") == nullptr);
    CHECK(HE::Fsr1::headerText(nullptr) == nullptr);
}

#ifdef _WIN32
// D3D11 / D3D12 compile EASU and RCAS at run time; only the real D3DCompile with the renderers' include handler proves
// the handler answers both headers (the build's fxc check finds them through /I instead).
TEST_CASE("FSR 1 HLSL (D3D11 / D3D12): EASU and RCAS compile on FXC as ps_5_0 through the include handler")
{
    for (const char* src : { HE::hlsl::kFsr1EasuHLSL, HE::hlsl::kFsr1RcasHLSL })
    {
        HE::hlsl::Fsr1Include inc;
        Microsoft::WRL::ComPtr<ID3DBlob> out, err;
        const HRESULT hr = D3DCompile(src, std::strlen(src), "fsr1", nullptr, &inc, "main", "ps_5_0", 0, 0, &out, &err);
        INFO("FXC: ", err ? static_cast<const char*>(err->GetBufferPointer()) : "");
        CHECK(SUCCEEDED(hr));
    }
    // Without the handler the headers are not found: the case above really went through it.
    Microsoft::WRL::ComPtr<ID3DBlob> out, err;
    CHECK(FAILED(D3DCompile(HE::hlsl::kFsr1RcasHLSL, std::strlen(HE::hlsl::kFsr1RcasHLSL), "fsr1", nullptr, nullptr,
                            "main", "ps_5_0", 0, 0, &out, &err)));
}
#endif

#if defined(HE_TESTS_HAVE_SHADERC)
#include "ShaderCompiler.h"
// Metal translates HE::Fsr1::glsl at the first scaled frame and, when that fails, silently keeps the bilinear stretch
// (MetalRenderer::EnsureFsr1Pipelines). This is the CI guard for that path: both passes translate, and the MSL has the
// bindings the renderer sets (constants at buffer 0, the input at texture / sampler 0, entry point main0).
TEST_CASE("FSR 1 MSL (Metal): EASU and RCAS translate with the bindings MetalRenderer sets")
{
    for (const bool easu : { true, false })
    {
        CAPTURE(easu);
        const he::shaderc::Result r =
            he::shaderc::compile(HE::Fsr1::glsl(easu), he::shaderc::Stage::Fragment, he::shaderc::Target::Msl);
        REQUIRE_MESSAGE(r.ok, r.log);
        CHECK(r.source.find("fragment main0_out main0(") != std::string::npos);
        CHECK(r.source.find("[[buffer(0)]]") != std::string::npos);
        CHECK(r.source.find("InputTex [[texture(0)]]") != std::string::npos);
        CHECK(r.source.find("[[sampler(0)]]") != std::string::npos);
        CHECK(r.source.find(easu ? "gather(" : ".read(") != std::string::npos);
    }
}
#endif
