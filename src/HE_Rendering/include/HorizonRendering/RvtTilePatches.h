#pragma once
#include <Diagnostics/Logger.h>
#include <Renderer/LandscapeRenderFrame.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <cstdlib>
#include <vector>

// ─── The tile landscape's ground under a Runtime Virtual Texture: which patches read pages ───────
// IRenderer::SetRvtTileGround names a consumer material and the absolute XZ rectangle its pages cover. A patch that lies
// WHOLLY inside that rectangle is drawn with the consumer (it reads the pool), every other one with the ground's own
// material; and with a native near distance the patches within reach of the camera keep the material itself too (up close
// it is sharper than any page). One function for the backends that draw the ground through a material's landscape variant
// (D3D11, D3D12, Vulkan, OpenGL); MetalRenderer::TakeRvtTilePatches is the reference and does the same on its own members.
namespace HE
{

// Moves the patches the consumer serves out of `frame.patches` into `inside` (both keep their order).
inline void splitRvtTilePatches(LandscapeRenderFrame& frame, const glm::dvec2& minXZ, const glm::dvec2& maxXZ, float nativeNearM,
                                std::vector<LandscapeRenderPatch>& inside)
{
	const glm::dvec2 o(frame.uvOrigin.x, frame.uvOrigin.z);   // patch corners are relative to the floating origin
	const auto mid = std::stable_partition(frame.patches.begin(), frame.patches.end(), [&](const LandscapeRenderPatch& p) {
		if (nativeNearM > 0.0f)
		{
			const float dx = std::max({ p.x0 - frame.cameraRel.x, 0.0f, frame.cameraRel.x - (p.x0 + p.size) });
			const float dz = std::max({ p.z0 - frame.cameraRel.z, 0.0f, frame.cameraRel.z - (p.z0 + p.size) });
			if (dx * dx + dz * dz < nativeNearM * nativeNearM) return true;
		}
		const double x0 = double(p.x0) + o.x, z0 = double(p.z0) + o.y;
		return !(x0 >= minXZ.x && z0 >= minXZ.y && x0 + double(p.size) <= maxXZ.x && z0 + double(p.size) <= maxXZ.y);
	});
	inside.assign(mid, frame.patches.end());
	frame.patches.erase(mid, frame.patches.end());
}

// The second tier (IRenderer::SetRvtTileGroundFar): of the patches the first split left, those wholly inside the far
// rectangle go to `outer` (no near view here; not `far`: the Windows headers define that name away). With HE_RVT_TIER_LOG=1 it logs once in 120 calls which tier draws how much
// ground (patches and their area in km²), as MetalRenderer::EncodeLandscapeGBuffer does.
inline void splitRvtTilePatchesFar(LandscapeRenderFrame& rest, const glm::dvec2& minXZ, const glm::dvec2& maxXZ,
                                   const std::vector<LandscapeRenderPatch>& fine, std::vector<LandscapeRenderPatch>& outer)
{
	splitRvtTilePatches(rest, minXZ, maxXZ, 0.0f, outer);
	static const bool tierLog = [] { const char* e = std::getenv("HE_RVT_TIER_LOG"); return e && *e == '1'; }();
	static int n = 0;
	if (!tierLog || ++n % 120 != 0) return;
	const auto area = [](const std::vector<LandscapeRenderPatch>& v) { double a = 0.0; for (const auto& p : v) a += double(p.size) * double(p.size); return a * 1e-6; };
	HE_LOG_INFO(RHI, "RVT tiers: fine %zu patches %.2f km2, far %zu patches %.2f km2, material %zu patches %.2f km2; far rect %.0f..%.0f x %.0f..%.0f",
	            fine.size(), area(fine), outer.size(), area(outer), rest.patches.size(), area(rest.patches), minXZ.x, maxXZ.x, minXZ.y, maxXZ.y);
}

} // namespace HE
