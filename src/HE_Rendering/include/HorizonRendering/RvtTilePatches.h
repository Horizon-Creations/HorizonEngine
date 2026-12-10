#pragma once
#include <Diagnostics/Logger.h>
#include <Renderer/LandscapeRenderFrame.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

// ─── The tile landscape's ground under a Runtime Virtual Texture: which patches read pages ───────
// IRenderer::SetRvtTileGround names a consumer material and the absolute XZ rectangle its pages cover. The ground that lies
// WHOLLY inside that rectangle is drawn with the consumer (it reads the pool), every other one with the ground's own
// material; and with a native near distance the patches within reach of the camera keep the material itself too (up close
// it is sharper than any page). The split is QUADRANT by quadrant: a patch that straddles the edge gives the quarters inside
// and keeps the rest (LandscapeRenderPatch::quadrants, every backend draws only those). By the whole patch, a flat node of a
// kilometre (LandscapeRuntime::setReliefLod) that crosses the fine tier's edge fell to the coarser tier as a whole, up to the
// camera's feet. One function for all five backends (Metal's TakeRvtTilePatches calls it too).
namespace HE
{

// Moves the quarters the consumer serves out of `frame.patches` into `inside` (both keep their order; replaces `inside`).
inline void splitRvtTilePatches(LandscapeRenderFrame& frame, const glm::dvec2& minXZ, const glm::dvec2& maxXZ, float nativeNearM,
                                std::vector<LandscapeRenderPatch>& inside)
{
	const glm::dvec2 o(frame.uvOrigin.x, frame.uvOrigin.z);   // patch corners are relative to the floating origin
	inside.clear();
	// In place: a patch leaves at most one entry behind, so the write index never passes the read index.
	size_t kept = 0;
	for (size_t i = 0; i < frame.patches.size(); ++i)
	{
		const LandscapeRenderPatch p = frame.patches[i];
		uint8_t in = 0;
		bool keepOwn = false;
		if (nativeNearM > 0.0f)
		{
			const float dx = std::max({ p.x0 - frame.cameraRel.x, 0.0f, frame.cameraRel.x - (p.x0 + p.size) });
			const float dz = std::max({ p.z0 - frame.cameraRel.z, 0.0f, frame.cameraRel.z - (p.z0 + p.size) });
			keepOwn = dx * dx + dz * dz < nativeNearM * nativeNearM;   // keeps the material itself
		}
		if (!keepOwn)
		{
			const double half = double(p.size) * 0.5;
			for (int q = 0; q < 4; ++q)
			{
				if (!(p.quadrants & (1 << q))) continue;
				const double x0 = double(p.x0) + o.x + (q & 1) * half, z0 = double(p.z0) + o.y + (q >> 1) * half;
				if (x0 >= minXZ.x && z0 >= minXZ.y && x0 + half <= maxXZ.x && z0 + half <= maxXZ.y) in |= static_cast<uint8_t>(1 << q);
			}
		}
		if (in) { inside.push_back(p); inside.back().quadrants = in; }
		if (const uint8_t out = static_cast<uint8_t>(p.quadrants & ~in)) { frame.patches[kept] = p; frame.patches[kept++].quadrants = out; }
	}
	frame.patches.resize(kept);
}

// The second tier (IRenderer::SetRvtTileGroundFar): of the ground the first split left, the quarters wholly inside the far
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
