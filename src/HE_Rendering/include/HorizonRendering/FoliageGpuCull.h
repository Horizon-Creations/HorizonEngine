#pragma once
#include <cstdint>
#include <span>
#include <vector>
#include "../HE_RENDERING_API.h"
#include "FrustumCuller.h"
#include "RenderWorld.h"

// The CPU half of a backend's foliage cull (gpu-driven step 8 on Metal and Vulkan, step 25 on D3D12): per job the views its box
// meets, per (view, slot) the most plants the kernel can append, and, for HE_GPU_CULL_VERIFY, the choice the kernel should have
// made, plant by plant. Backend-free; the kernel and the buffers are the backend's. D3D12 uses it first; Vulkan and Metal still
// carry their own copies of the same loops (pending: move them over).
namespace HE
{
	struct FoliageCullLayer
	{
		const FoliageGpuLayer* rec = nullptr;
		uint32_t  slot0  = 0;        // its level l is slot slot0 + l of a view's slots
		float     pscale = -1.0f;    // the parent's largest axis scale; < 0: no per-plant sphere test
		glm::vec4 sph[FoliageGpuLayer::kLevels]{};   // the level meshes' bounding spheres in their own space (w < 0: unknown, no test)
	};

	// `mask[j]`: the views the box of job j meets (layers in order, each one's jobs in order; an invalid box meets every view;
	// bit v = view v, so at most 32 views). `cap[v * slots + s]`: the most plants slot s can get in view v. `shadow`: a job
	// that does not cast is in no view.
	HE_RENDERING_API void planFoliageCull(std::span<const FoliageCullLayer> layers, std::span<const Frustum> views, uint32_t slots,
	                                      bool shadow, std::vector<uint32_t>& mask, std::vector<uint64_t>& cap);

	// Appends everything planFoliageCull and a backend's kernel tables read of `layers` (their parameters, every job) to `words`:
	// two calls with equal words plan and cull the same thing, so a standing camera's call can keep the last one's results (gpu-driven
	// step 34). The backend adds its own words (views, slots, buffers) in front.
	HE_RENDERING_API void foliageCullKey(std::span<const FoliageCullLayer> layers, std::vector<uint32_t>& words);

	// What the kernel should append per (view, slot): the same choice made here (level, hysteresis, thinning, the plant's own
	// sphere against the view's planes). `held`: plants within a boundary's hysteresis, whose level the GPU's bytes may keep on
	// the other side. Needs rec->local.
	HE_RENDERING_API void expectFoliageCounts(std::span<const FoliageCullLayer> layers, std::span<const Frustum> views,
	                                          std::span<const uint32_t> mask, uint32_t slots,
	                                          std::vector<uint32_t>& expect, uint32_t& held);
}
