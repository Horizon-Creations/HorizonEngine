#include "HorizonRendering/FoliageGpuCull.h"
#include <algorithm>
#include <cmath>

namespace HE
{
void planFoliageCull(std::span<const FoliageCullLayer> layers, std::span<const Frustum> views, uint32_t slots, bool shadow,
                     std::vector<uint32_t>& mask, std::vector<uint64_t>& cap)
{
	const uint32_t V = static_cast<uint32_t>(views.size());
	size_t jobs = 0;
	for (const FoliageCullLayer& L : layers) jobs += L.rec->jobs.size();
	mask.assign(jobs, 0u);
	cap.assign(size_t(V) * slots, 0);
	size_t ji = 0;
	for (const FoliageCullLayer& L : layers)
		for (const FoliageGpuJob& j : L.rec->jobs)
		{
			const size_t i = ji++;
			if (shadow && !j.castsShadow) continue;
			const bool always = !j.bounds.isValid();
			for (uint32_t v = 0; v < V; ++v)
			{
				if (!always && !views[v].intersects(j.bounds)) continue;
				mask[i] |= 1u << v;
				uint64_t* c = cap.data() + size_t(v) * slots + L.slot0;
				if (j.level >= 0) c[j.level] += j.keep[j.level];
				else for (int k = 0; k < FoliageGpuLayer::kLevels; ++k) if (j.levelMask & (1u << k)) c[k] += j.keep[k];
			}
		}
}

void expectFoliageCounts(std::span<const FoliageCullLayer> layers, std::span<const Frustum> views, std::span<const uint32_t> mask,
                         uint32_t slots, std::vector<uint32_t>& expect, uint32_t& held)
{
	const uint32_t V = static_cast<uint32_t>(views.size());
	expect.assign(size_t(V) * slots, 0);
	held = 0;
	size_t ji = 0;
	for (const FoliageCullLayer& L : layers)
	{
		const FoliageGpuLayer& r = *L.rec;
		const int levels = r.levels;
		for (const FoliageGpuJob& j : r.jobs)
		{
			const size_t i = ji++;
			if (!mask[i] || !r.local) continue;
			for (uint32_t p = 0; p < j.count; ++p)
			{
				const glm::mat4& m = (*r.local)[j.first + p];
				int level = j.level;
				if (level < 0)
				{
					const glm::vec3 wp = glm::vec3(r.parent * m[3]);
					const float dx = wp.x - r.camera.x, dz = wp.z - r.camera.z, d2 = dx * dx + dz * dz;
					if (d2 > r.drawDistanceSq) continue;
					const float seen = std::sqrt(d2) * r.refScale / std::max(glm::length(glm::vec3(m[1])) * r.parentYScale, 0.01f);
					level = 0;
					for (int k = 1; k < levels; ++k)
					{
						if (r.from[k] <= seen) level = k;
						if (std::abs(seen - r.from[k]) <= r.hysteresis) ++held;
					}
				}
				if (p >= j.keep[level]) continue;
				const glm::vec4& sp = L.sph[level];
				const bool test = L.pscale >= 0.0f && sp.w >= 0.0f;
				const glm::vec3 c = test ? glm::vec3(r.parent * (m * glm::vec4(glm::vec3(sp), 1.0f))) : glm::vec3(0.0f);
				const float rad = test ? (sp.w * glm::length(glm::vec3(m[1])) + 0.5f) * L.pscale : 0.0f;
				for (uint32_t v = 0; v < V; ++v)
				{
					if (!(mask[i] & (1u << v))) continue;
					bool in = true;
					for (int q = 0; q < 6 && in && test; ++q) in = glm::dot(glm::vec3(views[v].planes[q]), c) + views[v].planes[q].w >= -rad;
					expect[size_t(v) * slots + L.slot0 + level] += in ? 1u : 0u;
				}
			}
		}
	}
}
}
