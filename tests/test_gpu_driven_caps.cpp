// GPU-driven rendering, Thema 384 step 2: the tier the start-up log names from a backend's
// GpuDrivenCaps, and the per-object size the extractor moves today (the baseline the GPU
// instance buffer of step 4 is measured against).
#include "doctest.h"
#include <Renderer/GpuDrivenCaps.h>
#include <HorizonRendering/RenderObject.h>
#include <HorizonRendering/ClipSpace.h>
#include <glm/gtc/matrix_transform.hpp>

TEST_CASE("GPU-driven tier: CPU without compute or indirect draws")
{
	HE::GpuDrivenCaps c;
	CHECK(HE::gpuDrivenTier(c) == HE::GpuDrivenTier::Cpu);   // Software, macOS GL 4.1
	c.compute = true;
	CHECK(HE::gpuDrivenTier(c) == HE::GpuDrivenTier::Cpu);   // compute alone feeds no draw
	c.drawIndirect = true;
	CHECK(HE::gpuDrivenTier(c) == HE::GpuDrivenTier::ComputeIndirect);   // D3D11 feature level 11_0
}

TEST_CASE("GPU-driven tier: Full needs mesh shaders, 64-bit atomics and bindless together")
{
	HE::GpuDrivenCaps c;
	c.compute = c.drawIndirect = c.multiDrawIndirect = c.drawIndirectCount = true;
	c.meshShader = c.bindless = true;
	CHECK(HE::gpuDrivenTier(c) == HE::GpuDrivenTier::ComputeIndirect);   // no 64-bit atomics (M1, Apple7)
	c.int64AtomicsImage = true;
	CHECK(HE::gpuDrivenTier(c) == HE::GpuDrivenTier::Full);              // Apple8+ / SM 6.6 / VK image atomics
	c.int64AtomicsImage = false;
	c.int64AtomicsBuffer = true;
	CHECK(HE::gpuDrivenTier(c) == HE::GpuDrivenTier::Full);              // GL with GL_NV_shader_atomic_int64
	c.bindless = false;
	CHECK(HE::gpuDrivenTier(c) == HE::GpuDrivenTier::ComputeIndirect);
}

TEST_CASE("GPU-driven caps: the log line names the tier and only the flags that are set")
{
	HE::GpuDrivenCaps c;
	CHECK(HE::describeGpuDrivenCaps(c) == "GPU-driven tier CPU:");
	c.compute = c.drawIndirect = c.meshShader = true;
	c.memoryBudgetMB = 16384;
	CHECK(HE::describeGpuDrivenCaps(c) == "GPU-driven tier Compute+Indirect: compute indirect mesh-shader budget=16384MB");
}

TEST_CASE("RenderObject size: the per-object state the extractor rebuilds every frame")
{
	// 280 B on release/0.9.0 with Apple clang (the analysis saw 312 B on another branch). An upper bound, not an equality: MSVC's and libstdc++'s
	// standard-library members differ in size, and the point is that it does not grow unnoticed while the
	// GPU instance buffer (96-128 B per instance, step 4) replaces it.
	MESSAGE("sizeof(RenderObject) = " << sizeof(RenderObject));
	CHECK(sizeof(RenderObject) <= 320);
}

TEST_CASE("Reversed-Z projection: near lands on 1, far on 0, and distant surfaces stay apart (step 3)")
{
	const float n = 0.1f, f = 100000.0f;
	const glm::mat4 gl = glm::perspectiveRH_NO(glm::radians(60.0f), 16.0f / 9.0f, n, f);
	const glm::mat4 rz = HE::reversedZProjection(gl);
	auto depth = [](const glm::mat4& p, float dist) { const glm::vec4 c = p * glm::vec4(0.0f, 0.0f, -dist, 1.0f); return c.z / c.w; };
	CHECK(depth(rz, n) == doctest::Approx(1.0f).epsilon(1e-5));
	CHECK(depth(rz, f) == doctest::Approx(0.0f).epsilon(1e-6));
	// x/y are untouched: the same pixel either way.
	const glm::vec4 a = gl * glm::vec4(3.0f, -2.0f, -50.0f, 1.0f), b = rz * glm::vec4(3.0f, -2.0f, -50.0f, 1.0f);
	CHECK(a.x / a.w == doctest::Approx(b.x / b.w));
	CHECK(a.y / a.w == doctest::Approx(b.y / b.w));
	// The point of it: two surfaces 1 m apart at 10 km still store different depths. GL's 0..1 remap
	// (what Metal stored before) folds them onto the same float.
	CHECK(depth(rz, 10000.0f) != depth(rz, 10001.0f));
	const glm::mat4 std01 = HE::kMetalClipFix * gl;
	CHECK(depth(std01, 10000.0f) == depth(std01, 10001.0f));
	// Linear depth from the matrix entries is convention-free: -z = P[3][2] / (d + P[2][2]).
	CHECK(rz[3][2] / (depth(rz, 1234.0f) + rz[2][2]) == doctest::Approx(1234.0f).epsilon(1e-4));
	// Infinite far: depth = n / dist.
	const glm::mat4 inf = HE::reversedZProjection(glm::infinitePerspectiveRH_NO(glm::radians(60.0f), 1.0f, n));
	CHECK(depth(inf, 50.0f) == doctest::Approx(n / 50.0f));
	// Orthographic: near → 1, far → 0.
	const glm::mat4 o = HE::reversedZProjection(glm::orthoRH_NO(-10.0f, 10.0f, -10.0f, 10.0f, 1.0f, 500.0f));
	CHECK(depth(o, 1.0f) == doctest::Approx(1.0f));
	CHECK(depth(o, 500.0f) == doctest::Approx(0.0f));
}
