#pragma once
#include <cstdint>
#include <string>

// ── What the device offers a GPU-driven frame (Thema 384, step 2) ─────────────
// Filled by each backend's Initialize() from real device queries, logged once at start
// (Application), read through IRenderer::GetGpuDrivenCaps(). Nothing draws differently
// because of it yet: the later steps (GPU culling, cluster LOD, visibility buffer, virtual
// shadow maps) pick their path from these flags, and the start-up log tells which machine
// can run which. All false = the device was not asked (or is the Software backend).
namespace HE
{

struct GpuDrivenCaps
{
	bool     compute            = false;  // compute shaders at all (macOS GL 4.1 has none)
	bool     drawIndirect       = false;  // one draw whose arguments come from a GPU buffer
	bool     multiDrawIndirect  = false;  // many such draws from one call / one indirect command buffer
	bool     drawIndirectCount  = false;  // ... with the number of draws written by the GPU as well
	bool     int64AtomicsBuffer = false;  // 64-bit atomics on buffers
	bool     int64AtomicsImage  = false;  // 64-bit atomic min/max on an image: the software raster's visibility buffer
	bool     bindless           = false;  // descriptor indexing / argument buffers tier 2 / SM 6.6 descriptor heap
	uint32_t bindlessTextures   = 0;      // how many textures one bindless table may hold for a fragment shader (0 = none)
	bool     meshShader         = false;
	bool     quadOps            = false;  // quad swaps in the fragment stage: the visibility resolve's per-triangle loop (step 13)
	bool     unifiedMemory      = false;  // CPU and GPU share one memory (Apple silicon, integrated GPUs)
	bool     cpuVisibleVram     = false;  // the CPU can write device-local memory directly (ReBAR / unified)
	uint32_t memoryBudgetMB     = 0;      // what the device wants this process to stay under; 0 = not known
};

// The three levels the plan builds for (docs/gpu-driven-analyse-2026-12-08.md, step 2):
// Full = mesh shaders, 64-bit atomics and bindless (the whole Nanite-like path),
// ComputeIndirect = GPU culling and indirect draws without those (D3D11, GL 4.3+, older GPUs),
// Cpu = the CPU-fed path stays (macOS GL 4.1, Software).
enum class GpuDrivenTier : uint8_t { Cpu, ComputeIndirect, Full };

inline GpuDrivenTier gpuDrivenTier(const GpuDrivenCaps& c)
{
	if (!c.compute || !c.drawIndirect) return GpuDrivenTier::Cpu;
	if (c.meshShader && (c.int64AtomicsImage || c.int64AtomicsBuffer) && c.bindless) return GpuDrivenTier::Full;
	return GpuDrivenTier::ComputeIndirect;
}

inline const char* gpuDrivenTierName(GpuDrivenTier t)
{
	return t == GpuDrivenTier::Full ? "Full" : t == GpuDrivenTier::ComputeIndirect ? "Compute+Indirect" : "CPU";
}

// One line for the start-up log: the tier, then every flag that is set.
inline std::string describeGpuDrivenCaps(const GpuDrivenCaps& c)
{
	std::string s = std::string("GPU-driven tier ") + gpuDrivenTierName(gpuDrivenTier(c)) + ":";
	const auto add = [&](bool on, const char* name) { if (on) { s += ' '; s += name; } };
	add(c.compute, "compute");
	add(c.drawIndirect, "indirect");
	add(c.multiDrawIndirect, "multi-draw");
	add(c.drawIndirectCount, "indirect-count");
	add(c.int64AtomicsBuffer, "int64-atomics-buffer");
	add(c.int64AtomicsImage, "int64-atomics-image");
	add(c.bindless, "bindless");
	add(c.meshShader, "mesh-shader");
	add(c.unifiedMemory, "unified-memory");
	add(c.cpuVisibleVram, "cpu-visible-vram");
	if (c.memoryBudgetMB) s += " budget=" + std::to_string(c.memoryBudgetMB) + "MB";
	return s;
}

} // namespace HE
