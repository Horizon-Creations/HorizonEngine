// GPU-driven rendering, Thema 384 step 3: reversed-Z on every backend. The projection math has its own case in
// test_gpu_driven_caps.cpp; here is what the D3D / GL / Vulkan conversions added: the shared landscape velocity pull,
// OpenGL's runtime switch in the shared shader library, and a rendered precision witness (D3D11 on WARP, Windows only).
#include "doctest.h"
#include <HorizonRendering/ClipSpace.h>
#include <Backends/Vulkan/VulkanLandscapeLayout.h>
#include <material/MaterialShaderLibrary.h>
#include <glm/gtc/matrix_transform.hpp>

#include <cstring>
#include <string>
#include <vector>

namespace
{
float ndcDepth(const glm::mat4& m, float dist)
{
	const glm::vec4 c = m * glm::vec4(0.0f, 0.0f, -dist, 1.0f);
	return c.z / c.w;
}
} // namespace

TEST_CASE("Landscape velocity pull moves towards the camera in either depth convention")
{
	const glm::mat4 gl = glm::perspectiveRH_NO(glm::radians(60.0f), 1.0f, 0.1f, 1000.0f);
	const glm::mat4 rz = HE::reversedZProjection(gl);
	// Standard depth: nearer is smaller; reversed-Z: nearer is larger.
	CHECK(ndcDepth(HE::vkls::velocityClip(gl, /*reversedZ=*/false), 50.0f) < ndcDepth(gl, 50.0f));
	CHECK(ndcDepth(HE::vkls::velocityClip(rz, /*reversedZ=*/true), 50.0f) > ndcDepth(rz, 50.0f));
	// The pull is a hair, not a displacement: the xy projection is untouched.
	const glm::vec4 a = rz * glm::vec4(3.0f, -2.0f, -50.0f, 1.0f);
	const glm::vec4 b = HE::vkls::velocityClip(rz, true) * glm::vec4(3.0f, -2.0f, -50.0f, 1.0f);
	CHECK(a.x / a.w == doctest::Approx(b.x / b.w));
	CHECK(a.y / a.w == doctest::Approx(b.y / b.w));
}

#if defined(HE_TESTS_HAVE_SHADERC)
TEST_CASE("OpenGL's reversed-Z switch changes the shared GLSL 4.10 compiles, and off is the old text")
{
	using B = HE::MaterialShaderLibrary::Backend;
	auto fog = [] {
		HE::MaterialShaderLibrary lib;
		const auto& c = lib.fogApply(B::GLSL410);
		REQUIRE(c.ok);
		return c.source;
	};
	REQUIRE_FALSE(HE::MaterialShaderLibrary::GlReversedZ());
	const std::string standard = fog();
	HE::MaterialShaderLibrary::SetGlReversedZ(true);
	const std::string reversed = fog();
	HE::MaterialShaderLibrary::SetGlReversedZ(false);
	CHECK(reversed != standard);   // far is 0 now
	CHECK(fog() == standard);      // GL 4.1 / HE_GL_NO_CLIP_CONTROL: byte-identical to before
}
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
// Two parallel surfaces `gap` metres apart, 5 km from the camera, drawn far one (green) first and near one (red) second with a
// strict compare: the near one only lands where the depth buffer can tell the two apart. Returns the centre pixel as 0xRRGGBB
// (0xFF0000 = the near surface won, 0x00FF00 = it was rejected as "equal": the depths collapsed).
unsigned centrePixel(const glm::mat4& viewProj, D3D11_COMPARISON_FUNC func, float clearDepth, float gap)
{
	static const char* kHlsl = R"HLSL(
cbuffer CB : register(b0) { float4x4 uMVP; float4 uColor; };
float4 VS(float3 p : POSITION) : SV_POSITION { return mul(uMVP, float4(p, 1.0)); }
float4 PS() : SV_Target { return uColor; }
)HLSL";
	auto compile = [&](const char* entry, const char* profile) {
		ComPtr<ID3DBlob> out, err;
		const HRESULT hr = D3DCompile(kHlsl, std::strlen(kHlsl), "rz", nullptr, nullptr, entry, profile, 0, 0, &out, &err);
		INFO("FXC ", entry, ": ", err ? static_cast<const char*>(err->GetBufferPointer()) : "");
		REQUIRE(SUCCEEDED(hr));
		return out;
	};
	ComPtr<ID3D11Device>        dev;
	ComPtr<ID3D11DeviceContext> ctx;
	const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
	REQUIRE_MESSAGE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &want, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx)),
	                "D3D11CreateDevice(WARP) failed");
	ComPtr<ID3DBlob> vsB = compile("VS", "vs_5_0"), psB = compile("PS", "ps_5_0");
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader>  ps;
	REQUIRE(SUCCEEDED(dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &vs)));
	REQUIRE(SUCCEEDED(dev->CreatePixelShader(psB->GetBufferPointer(), psB->GetBufferSize(), nullptr, &ps)));
	const D3D11_INPUT_ELEMENT_DESC il[] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
	ComPtr<ID3D11InputLayout> layout;
	REQUIRE(SUCCEEDED(dev->CreateInputLayout(il, 1, vsB->GetBufferPointer(), vsB->GetBufferSize(), &layout)));

	constexpr UINT W = 8, H = 8;
	D3D11_TEXTURE2D_DESC td{};
	td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1;
	td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.BindFlags = D3D11_BIND_RENDER_TARGET;
	ComPtr<ID3D11Texture2D> color, depth, staging;
	REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &color)));
	td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &staging)));
	td.Usage = D3D11_USAGE_DEFAULT; td.CPUAccessFlags = 0; td.Format = DXGI_FORMAT_D32_FLOAT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	REQUIRE(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &depth)));
	ComPtr<ID3D11RenderTargetView> rtv;
	ComPtr<ID3D11DepthStencilView> dsv;
	REQUIRE(SUCCEEDED(dev->CreateRenderTargetView(color.Get(), nullptr, &rtv)));
	REQUIRE(SUCCEEDED(dev->CreateDepthStencilView(depth.Get(), nullptr, &dsv)));

	D3D11_DEPTH_STENCIL_DESC dd{};
	dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = func;
	ComPtr<ID3D11DepthStencilState> dss;
	REQUIRE(SUCCEEDED(dev->CreateDepthStencilState(&dd, &dss)));
	D3D11_RASTERIZER_DESC rd{};
	rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
	ComPtr<ID3D11RasterizerState> rs;
	REQUIRE(SUCCEEDED(dev->CreateRasterizerState(&rd, &rs)));

	// A triangle far larger than the view at either distance, so the centre pixel is inside it.
	auto triangle = [&](float z) {
		const float v[9] = { -20000.0f, -20000.0f, z, 20000.0f, -20000.0f, z, 0.0f, 20000.0f, z };
		D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(v); bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ v, 0, 0 };
		ComPtr<ID3D11Buffer> vb;
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &vb)));
		return vb;
	};
	struct CB { glm::mat4 mvp; glm::vec4 color; };
	auto constants = [&](const glm::vec4& c) {
		CB cb{ viewProj, c };
		D3D11_BUFFER_DESC bd{}; bd.ByteWidth = sizeof(cb); bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA init{ &cb, 0, 0 };
		ComPtr<ID3D11Buffer> b;
		REQUIRE(SUCCEEDED(dev->CreateBuffer(&bd, &init, &b)));
		return b;
	};
	const ComPtr<ID3D11Buffer> farVb = triangle(-5000.0f), nearVb = triangle(-5000.0f + gap);
	const ComPtr<ID3D11Buffer> farCb = constants({ 0, 1, 0, 1 }), nearCb = constants({ 1, 0, 0, 1 });

	const float black[4] = { 0, 0, 0, 1 };
	ctx->ClearRenderTargetView(rtv.Get(), black);
	ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, clearDepth, 0);
	ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), dsv.Get());
	ctx->OMSetDepthStencilState(dss.Get(), 0);
	ctx->RSSetState(rs.Get());
	D3D11_VIEWPORT vp{}; vp.Width = float(W); vp.Height = float(H); vp.MaxDepth = 1.0f;
	ctx->RSSetViewports(1, &vp);
	ctx->IASetInputLayout(layout.Get());
	ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ctx->VSSetShader(vs.Get(), nullptr, 0);
	ctx->PSSetShader(ps.Get(), nullptr, 0);
	const UINT stride = 12, offset = 0;
	for (int i = 0; i < 2; ++i)   // the far surface first, then the near one
	{
		ctx->IASetVertexBuffers(0, 1, (i ? nearVb : farVb).GetAddressOf(), &stride, &offset);
		ctx->VSSetConstantBuffers(0, 1, (i ? nearCb : farCb).GetAddressOf());
		ctx->PSSetConstantBuffers(0, 1, (i ? nearCb : farCb).GetAddressOf());   // the colour
		ctx->Draw(3, 0);
	}
	ctx->CopyResource(staging.Get(), color.Get());
	D3D11_MAPPED_SUBRESOURCE m{};
	REQUIRE(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)));
	const uint8_t* px = static_cast<const uint8_t*>(m.pData) + (H / 2) * m.RowPitch + (W / 2) * 4;
	const unsigned rgb = (unsigned(px[0]) << 16) | (unsigned(px[1]) << 8) | px[2];
	ctx->Unmap(staging.Get(), 0);
	return rgb;
}
} // namespace

TEST_CASE("Z-fighting (D3D11 on WARP): surfaces 1 mm apart at 5 km separate with reversed-Z, collapse with the old D3D depth")
{
	const glm::mat4 gl   = glm::perspectiveRH_NO(glm::radians(60.0f), 1.0f, 0.1f, 10000.0f);
	const glm::mat4 view = glm::mat4(1.0f);
	const glm::mat4 before = gl * view;                       // what the D3D scene passes rasterised with (stored depth = GL ndc z)
	const glm::mat4 shadow = HE::kD3DClipFix * gl * view;     // the 0..1 standard depth the shadow maps keep
	const glm::mat4 after  = HE::reversedZProjection(gl) * view;
	constexpr unsigned kNear = 0xFF0000, kFar = 0x00FF00;
	// The harness itself: 100 m apart every convention shows the near (red) surface.
	CHECK(centrePixel(before, D3D11_COMPARISON_LESS, 1.0f, 100.0f) == kNear);
	CHECK(centrePixel(shadow, D3D11_COMPARISON_LESS, 1.0f, 100.0f) == kNear);
	CHECK(centrePixel(after, D3D11_COMPARISON_GREATER, 0.0f, 100.0f) == kNear);
	// 1 mm apart (2^-10 m: exactly two float steps of a vertex z at 5 km): standard depth cannot tell them apart, the near
	// surface is rejected as equal and the far one (green) stays; reversed-Z (float depth, most of its range near 0) separates them.
	constexpr float k1mm = 1.0f / 1024.0f;
	CHECK(centrePixel(before, D3D11_COMPARISON_LESS, 1.0f, k1mm) == kFar);
	CHECK(centrePixel(shadow, D3D11_COMPARISON_LESS, 1.0f, k1mm) == kFar);
	CHECK(centrePixel(after, D3D11_COMPARISON_GREATER, 0.0f, k1mm) == kNear);
}
#endif
