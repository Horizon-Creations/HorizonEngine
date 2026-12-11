// GPU-driven rendering, Thema 384 step 2: the tier the start-up log names from a backend's
// GpuDrivenCaps, and the per-object size the extractor moves today (the baseline the GPU
// instance buffer of step 4 is measured against).
#include "doctest.h"
#include <Renderer/GpuDrivenCaps.h>
#include <HorizonRendering/RenderObject.h>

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
