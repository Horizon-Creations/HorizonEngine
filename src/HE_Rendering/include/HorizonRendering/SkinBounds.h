#pragma once
// The world box of a posed skinned mesh (gpu-driven step 9), for culling its depth draws. A skinned vertex is a convex
// combination of its bones' transforms of a point in the bind-pose box, so it lies inside the union of the boxes each
// palette entry makes of that box: never culls a visible pose. Palette entries past the first 128 are not read by the
// skinning (ids are clamped to 127), so they are not counted.
#include <Math/AABB.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <vector>

namespace HE {

inline AABB posedSkinBounds(const AABB& bindLocal, const std::vector<glm::mat4>& palette, const glm::mat4& transform)
{
	AABB out;
	if (!bindLocal.isValid()) return out;   // invalid = never culled
	const size_t n = std::min<size_t>(palette.size(), 128);
	const auto addBox = [&](const glm::mat4& m) {
		for (int c = 0; c < 8; ++c)
		{
			const glm::vec3 p((c & 1) ? bindLocal.max.x : bindLocal.min.x, (c & 2) ? bindLocal.max.y : bindLocal.min.y,
			                  (c & 4) ? bindLocal.max.z : bindLocal.min.z);
			out.expand(glm::vec3(m * glm::vec4(p, 1.0f)));
		}
	};
	for (size_t b = 0; b < n; ++b) addBox(transform * palette[b]);
	if (n < 128) addBox(transform);   // the identity the backends pad the palette with
	return out;
}

} // namespace HE
