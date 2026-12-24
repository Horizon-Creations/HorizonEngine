#pragma once
#include <ContentManager/DefaultAssets.h>
#include <Types/UUID.h>
#include <glm/glm.hpp>

// The clip matrix of one draw of the scene pass: viewProj * model, and for the engine's water a hair nearer to the camera.
//
// The depth buffer is a float that runs 0 (near) .. 1 (far), so what it can tell apart grows with the square of the distance: seen from
// a mountain, 20 km off, a sea needs some 15 m of depth before its surface is reliably in front of its bed. With less the bed flickers
// through (docs/landscape-far-water-design-2026-12-23.md). The sheet's depth is therefore moved by what the comparison can be wrong by:
// five steps of the buffer, plus the rounding of vertex positions as far from the origin as the camera is. A few centimetres near the
// camera; far off as much low land beside the water is covered as was undecided before.
namespace HE
{

inline glm::mat4 drawClip(const glm::mat4& viewProj, const glm::mat4& model, const UUID& material)
{
	if (material != kEngineWaterMaterialId) return viewProj * model;
	constexpr double kSteps = 3.0e-7, kRounding = 8.0e-8;
	glm::dmat4 vp(viewProj);
	const double camera = glm::length(glm::dvec3(vp[3].x, vp[3].y, vp[3].w));   // the camera's distance from the origin, within the projection's scale
	for (int c = 0; c < 4; ++c) vp[c].z -= kSteps * vp[c].w;
	vp[3].z -= kRounding * camera;
	return glm::mat4(vp * glm::dmat4(model));   // in double: rounded once, not once per block of the far water
}

} // namespace HE
