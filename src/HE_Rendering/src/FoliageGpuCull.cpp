#include "HorizonRendering/FoliageGpuCull.h"
#include <algorithm>
#include <cmath>
#include <cstring>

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

void foliageCullKey(std::span<const FoliageCullLayer> layers, std::vector<uint32_t>& words)
{
	constexpr size_t kLayerWords = 2 + 4 * FoliageGpuLayer::kLevels + 16 + 3 + 4 + 1 + FoliageGpuLayer::kLevels + 1;
	constexpr size_t kJobWords   = 3 + 6 + FoliageGpuLayer::kLevels;
	size_t n = words.size();
	size_t total = n;
	for (const FoliageCullLayer& L : layers) total += kLayerWords + L.rec->jobs.size() * kJobWords;
	words.resize(total);   // one growth, then plain stores: this runs for every call, hit or miss
	uint32_t* w = words.data() + n;
	auto put = [&w](const float* f, size_t count) { std::memcpy(w, f, count * sizeof(float)); w += count; };
	for (const FoliageCullLayer& L : layers)
	{
		const FoliageGpuLayer& r = *L.rec;
		*w++ = L.slot0;
		put(&L.pscale, 1);
		put(&L.sph[0].x, 4 * FoliageGpuLayer::kLevels);
		put(&r.parent[0].x, 16);
		put(&r.camera.x, 3);
		const float lod[4] = { r.drawDistanceSq, r.refScale, r.parentYScale, r.hysteresis };
		put(lod, 4);
		*w++ = static_cast<uint32_t>(r.levels);
		put(r.from, FoliageGpuLayer::kLevels);
		*w++ = static_cast<uint32_t>(r.jobs.size());
		for (const FoliageGpuJob& j : r.jobs)
		{
			*w++ = j.first; *w++ = j.count;
			*w++ = static_cast<uint8_t>(j.level) | uint32_t(j.levelMask) << 8 | uint32_t(j.castsShadow) << 16 | uint32_t(j.had) << 24;
			put(&j.bounds.min.x, 3); put(&j.bounds.max.x, 3);
			std::memcpy(w, j.keep, sizeof(j.keep)); w += FoliageGpuLayer::kLevels;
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
