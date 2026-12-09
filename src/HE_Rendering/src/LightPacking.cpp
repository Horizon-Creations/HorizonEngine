#include "HorizonRendering/LightPacking.h"
#include <Renderer/IRenderer.h>   // IRenderer::MaterialQualityLevel for the quality lane
#include <algorithm>
#include <cmath>
#include <cstring>

namespace HE
{

PackedLightArray BuildPackedLightArray(const RenderWorld& rw)
{
	PackedLightArray out;
	for (const LightData& l : rw.lights)
	{
		if (out.count >= kMaxLightWindow) break;
		if ((l.type != 1 && l.type != 2) || l.intensity <= 0.0f) continue;
		out.posRange [out.count] = glm::vec4(l.position, std::max(l.range, 1e-4f));
		out.colorType[out.count] = glm::vec4(l.color * l.intensity, static_cast<float>(l.type));
		out.dirCos   [out.count] = glm::vec4(l.direction, l.spotAngleCos);
		++out.count;
	}
	return out;
}

PackedLocalShadowLights BuildMaskedLocalLights(const RenderWorld& rw)
{
	PackedLocalShadowLights out;
	int localCount = 0;
	const int windowCount = std::min(static_cast<int>(rw.lights.size()), kMaxLightWindow);
	for (int li = 0; li < windowCount; ++li)
	{
		const LightData& l = rw.lights[li];
		if (l.type == 0) continue;
		if (localCount < kMaxMaskedLocalLights)
			out.posRange[localCount] = glm::vec4(l.position, std::max(l.range, 1e-4f));
		++localCount;
	}
	out.count = std::min(localCount, kMaxMaskedLocalLights);
	return out;
}

void FillMaterialLightWindow(const RenderWorld&               rw,
                             MaterialShaderLibrary::Lighting& out,
                             bool                             localShadowsActive)
{
	// The floating origin, for the materials' absolute World Position. Here because every backend's every fill calls this.
	out.worldOrigin[0] = static_cast<float>(rw.worldOrigin.x);
	out.worldOrigin[1] = static_cast<float>(rw.worldOrigin.y);
	out.worldOrigin[2] = static_cast<float>(rw.worldOrigin.z);
	const int lc = std::min(static_cast<int>(rw.lights.size()), kMaxLightWindow);
	for (int li = 0; li < lc; ++li)
	{
		const LightData& ld = rw.lights[li];
		out.lightPos[li][0] = ld.position.x;  out.lightPos[li][1] = ld.position.y;
		out.lightPos[li][2] = ld.position.z;  out.lightPos[li][3] = static_cast<float>(ld.type);
		out.lightDir[li][0] = ld.direction.x; out.lightDir[li][1] = ld.direction.y;
		out.lightDir[li][2] = ld.direction.z; out.lightDir[li][3] = ld.spotAngleCos;
		out.lightColor[li][0] = ld.color.r;   out.lightColor[li][1] = ld.color.g;
		out.lightColor[li][2] = ld.color.b;   out.lightColor[li][3] = ld.intensity;
		out.lightParams[li][0] = ld.range;
		// y = local shadow atlas base layer + 1 (0 = none) — the +1 keeps
		// zero-initialised Lighting fills (previews, UI) safe.
		out.lightParams[li][1] = (localShadowsActive && ld.shadowLayer >= 0)
			? static_cast<float>(ld.shadowLayer + 1) : 0.0f;
	}
	out.counts[0] = static_cast<float>(lc);
}

void FillMaterialWind(const ::EnvironmentSettings& env, MaterialShaderLibrary::Lighting& out)
{
	const float rad = glm::radians(env.windDirection);
	out.sunColor[3] = std::sin(rad);
	out.ambient[3]  = -std::cos(rad);
	out.camPos[3]   = std::max(env.windSpeed, 0.0f);
	// The material quality (0 Low .. 2 High) as counts.y, plus one: 0 stays "nobody
	// filled this" (previews, UI, a pass that skips this helper) and reads as High in the
	// shader, so a lane that is not written is full quality. Here and not in a helper of
	// its own because this is the one that every backend already calls at every pass that
	// animates a graph material, which are exactly the passes the Quality Level node and
	// the noise helpers' octave count are for.
	out.counts[1]   = static_cast<float>(IRenderer::MaterialQualityLevel()) + 1.0f;
}

namespace { float s_landscapeSeasonTint = 0.0f, s_landscapeRockRule = 0.0f; }   // SetLandscapeSeasonGroundTint, packed

void FillMaterialWeather(const ::EnvironmentSettings& env, MaterialShaderLibrary::Lighting& out)
{
    out.weather[0] = env.wetness;
    out.weather[1] = env.snowAmount;
    out.weather[2] = env.puddleAmount;
    out.weather[3] = env.snowCover;
    out.weather2[0] = env.puddleSize;
    // Stored + 1, like the quality lane above: 0 means "nobody filled this" (previews, UI) and the
    // Season node reads that as summer, the picture a material has without seasons.
    out.weather2[1] = env.season + 1.0f;
    out.weather2[2] = s_landscapeSeasonTint;
    out.weather2[3] = s_landscapeRockRule;
}

float PackLandscapeRockRule(float rockSlope, float rockBlend)
{
    const auto q = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 1023.0f)); };
    const uint32_t bits = 0x3F800000u | (q(rockSlope) << 10) | q(rockBlend);
    float f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

float PackLandscapeSeasonGroundTint(const glm::vec3& tint)
{
    if (glm::all(glm::lessThan(glm::abs(tint - glm::vec3(1.0f)), glm::vec3(1e-3f)))) return 0.0f;
    uint32_t bits = 0x3F800000u;   // 1.0: exponent 127, the channels in the mantissa
    for (int i = 0; i < 3; ++i)
    {
        const float l = std::clamp(std::log2(std::max(tint[i], 1e-6f)), -3.0f, 3.0f);
        const uint32_t q = static_cast<uint32_t>(std::lround((l + 3.0f) / 6.0f * 127.0f));
        bits |= q << (14 - 7 * i);
    }
    float f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

void SetLandscapeSeasonGroundTint(const glm::vec3& tint, float rockSlope, float rockBlend)
{
    s_landscapeSeasonTint = PackLandscapeSeasonGroundTint(tint);
    s_landscapeRockRule = PackLandscapeRockRule(rockSlope, rockBlend);
}

// The Lighting tail and the block the scene packs are the same three arrays: a size that
// drifts on either side would shear the rings across the shader's loop. And Metal hands
// the whole block over with setFragmentBytes, which stops at 4096 bytes — the next
// append to Lighting that crosses it fails here, not on a Mac at runtime.
using LightingTail = MaterialShaderLibrary::Lighting;
static_assert(sizeof(LightingTail::waterRipples) == sizeof(WaterRippleBlock::head), "WaterRippleBlock::head");
static_assert(sizeof(LightingTail::waterRippleA) == sizeof(WaterRippleBlock::a), "WaterRippleBlock::a");
static_assert(sizeof(LightingTail::waterRippleB) == sizeof(WaterRippleBlock::b), "WaterRippleBlock::b");
static_assert(sizeof(LightingTail::waterRippleA) / sizeof(LightingTail::waterRippleA[0]) ==
              static_cast<size_t>(kWaterRippleMax), "the preamble declares 16 rings");
static_assert(sizeof(LightingTail) <= 4096, "Metal setFragmentBytes limit for the HeLighting block");

void FillMaterialWater(const ::WaterRippleBlock& water, MaterialShaderLibrary::Lighting& out)
{
    std::memcpy(out.waterRipples, water.head, sizeof(out.waterRipples));
    std::memcpy(out.waterRippleA, water.a,    sizeof(out.waterRippleA));
    std::memcpy(out.waterRippleB, water.b,    sizeof(out.waterRippleB));
    // The count rides in head.x; a hand-built block must not send the shader past its arrays.
    out.waterRipples[0] = std::clamp(out.waterRipples[0], 0.0f, static_cast<float>(kWaterRippleMax));
}

void FillMaterialGIProbe(MaterialShaderLibrary::Lighting& out,
                         const glm::vec3&                 gridOrigin,
                         float                            probeSpacing,
                         const glm::ivec3&                gridCounts,
                         int                              probesPerRow,
                         float                            indirectIntensity,
                         bool                             atlasesBound)
{
	out.giGridOrigin[0] = gridOrigin.x;
	out.giGridOrigin[1] = gridOrigin.y;
	out.giGridOrigin[2] = gridOrigin.z;
	out.giGridOrigin[3] = probeSpacing;
	out.giGridCounts[0] = static_cast<float>(gridCounts.x);
	out.giGridCounts[1] = static_cast<float>(gridCounts.y);
	out.giGridCounts[2] = static_cast<float>(gridCounts.z);
	out.giGridCounts[3] = static_cast<float>(probesPerRow);
	out.giProbe[0]      = indirectIntensity;
	out.giProbe[1]      = atlasesBound ? 1.0f : 0.0f;
}

void FillMaterialClusterParams(const ClusterLightBuild& build, MaterialShaderLibrary::Lighting& out)
{
	for (int c = 0; c < 4; ++c)
	{
		out.clusterParams[c] = build.params[c];
		out.clusterCamFwd[c] = build.camFwd[c];
	}
}

ClusterLightBuild BuildClusterLights(const RenderWorld& rw,
                                     bool               localShadowsActive,
                                     bool               giMasksValid,
                                     bool               bottomLeftOrigin)
{
	ClusterLightBuild out;
	out.grid.assign(kClusterCount, glm::uvec2(0u, 0u));

	const glm::mat4 viewProj = rw.camera.projection * rw.camera.view;
	const glm::vec3 camPos   = rw.camera.position;
	const glm::vec3 camFwd   = -glm::normalize(glm::vec3(glm::inverse(rw.camera.view)[2]));
	const float sliceScale   = static_cast<float>(kClusterGridZ) / std::log(kClusterFar / kClusterNear);

	// Per-cell light lists, flattened below. A few hundred lights × a few
	// touched cells each — rebuilt fresh every frame, no GPU sync hazards.
	// Counting-sort layout instead of 3456 little vectors: each light records the cell box it
	// covers, a count per cell is summed from the boxes, and a second pass writes the indices.
	// The result is identical (indices per cell stay in light order) without a heap
	// allocation per touched cell; the call runs twice a frame on D3D11/D3D12.
	struct CellBox { uint32_t li; int16_t x0, x1, y0, y1, z0, z1; };
	std::vector<CellBox> boxes;
	boxes.reserve(64);
	size_t indexTotal = 0;

	// GI local-mask channel bookkeeping: the mask covers the first
	// kMaxMaskedLocalLights NON-directional lights of the first-kMaxLightWindow
	// window, counted exactly like BuildMaskedLocalLights / heLitP's localIdx.
	int extractorIndex = -1;
	int windowLocalIdx = 0;
	for (const LightData& l : rw.lights)
	{
		++extractorIndex;
		int maskChannel = -1;
		if (l.type != 0 && extractorIndex < kMaxLightWindow)
		{
			if (giMasksValid && windowLocalIdx < kMaxMaskedLocalLights) maskChannel = windowLocalIdx;
			++windowLocalIdx;
		}
		if (l.type == 0) continue; // directional stays in the window
		if (out.lightCount >= kMaxClusteredLights) { ++out.droppedLights; continue; }

		const float range = std::max(l.range, 1e-4f);
		// Depth slice span along the camera forward.
		const float viewZ = glm::dot(l.position - camPos, camFwd);
		const float zMin  = viewZ - range, zMax = viewZ + range;
		if (zMax < kClusterNear || zMin > kClusterFar) continue; // outside the grid
		auto slice = [&](float z) {
			return std::clamp(static_cast<int>(std::log(std::max(z, kClusterNear) / kClusterNear)
			                                   * sliceScale), 0, kClusterGridZ - 1);
		};
		const int z0 = slice(zMin), z1 = slice(zMax);

		// Screen rect from the 8 corners of the world-space bounding box. A
		// corner at/behind the near plane makes the projection unusable →
		// conservatively cover the whole screen for that light.
		float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
		bool fullRect = false;
		for (int c = 0; c < 8 && !fullRect; ++c)
		{
			const glm::vec3 corner = l.position + range * glm::vec3(
				(c & 1) ? 1.0f : -1.0f, (c & 2) ? 1.0f : -1.0f, (c & 4) ? 1.0f : -1.0f);
			const glm::vec4 clip = viewProj * glm::vec4(corner, 1.0f);
			if (clip.w <= kClusterNear) { fullRect = true; break; }
			// Top-left uv origin (Metal/D3D/Vulkan fragment coordinates) — flip
			// v so the scatter and the shader's cluster pick agree. GL's
			// gl_FragCoord starts bottom-left, so there the NDC v is already it.
			const float u = clip.x / clip.w * 0.5f + 0.5f;
			const float vUp = clip.y / clip.w * 0.5f + 0.5f;
			const float v = bottomLeftOrigin ? vUp : 1.0f - vUp;
			u0 = std::min(u0, u); u1 = std::max(u1, u);
			v0 = std::min(v0, v); v1 = std::max(v1, v);
		}
		int x0 = 0, x1 = kClusterGridX - 1, y0 = 0, y1 = kClusterGridY - 1;
		if (!fullRect)
		{
			if (u1 < 0.0f || u0 > 1.0f || v1 < 0.0f || v0 > 1.0f) continue; // off-screen
			x0 = std::clamp(static_cast<int>(u0 * kClusterGridX), 0, kClusterGridX - 1);
			x1 = std::clamp(static_cast<int>(u1 * kClusterGridX), 0, kClusterGridX - 1);
			y0 = std::clamp(static_cast<int>(v0 * kClusterGridY), 0, kClusterGridY - 1);
			y1 = std::clamp(static_cast<int>(v1 * kClusterGridY), 0, kClusterGridY - 1);
		}
		const size_t touched = static_cast<size_t>(z1 - z0 + 1)
		                     * static_cast<size_t>(y1 - y0 + 1)
		                     * static_cast<size_t>(x1 - x0 + 1);
		if (indexTotal + touched > static_cast<size_t>(kMaxClusterIndices))
		{
			++out.droppedLights; // whole light or nothing — see kMaxClusterIndices
			continue;
		}
		indexTotal += touched;

		const uint32_t li = static_cast<uint32_t>(out.lightCount++);
		out.lights.push_back(glm::vec4(l.position, static_cast<float>(l.type)));
		out.lights.push_back(glm::vec4(l.direction, l.spotAngleCos));
		out.lights.push_back(glm::vec4(l.color, l.intensity));
		out.lights.push_back(glm::vec4(range,
			(localShadowsActive && l.shadowLayer >= 0) ? static_cast<float>(l.shadowLayer + 1) : 0.0f,
			static_cast<float>(maskChannel + 1),
			0.0f));
		boxes.push_back({ li, static_cast<int16_t>(x0), static_cast<int16_t>(x1),
		                  static_cast<int16_t>(y0), static_cast<int16_t>(y1),
		                  static_cast<int16_t>(z0), static_cast<int16_t>(z1) });
	}

	// Flatten: per-cluster {offset, count} + one index list.
	uint32_t counts[kClusterCount] = {};
	for (const CellBox& b : boxes)
		for (int z = b.z0; z <= b.z1; ++z)
			for (int y = b.y0; y <= b.y1; ++y)
				for (int x = b.x0; x <= b.x1; ++x)
					++counts[(z * kClusterGridY + y) * kClusterGridX + x];
	uint32_t offsets[kClusterCount];
	uint32_t running = 0;
	for (int cIdx = 0; cIdx < kClusterCount; ++cIdx)
	{
		offsets[cIdx] = running;
		out.grid[cIdx] = glm::uvec2(running, counts[cIdx]);
		running += counts[cIdx];
	}
	out.indices.resize(running);
	uint32_t fill[kClusterCount] = {};
	for (const CellBox& b : boxes)
		for (int z = b.z0; z <= b.z1; ++z)
			for (int y = b.y0; y <= b.y1; ++y)
				for (int x = b.x0; x <= b.x1; ++x)
				{
					const int cIdx = (z * kClusterGridY + y) * kClusterGridX + x;
					out.indices[offsets[cIdx] + fill[cIdx]++] = b.li;
				}
	if (out.lights.empty())  out.lights.push_back(glm::vec4(0.0f)); // never a 0-byte buffer
	if (out.indices.empty()) out.indices.push_back(0u);

	out.params = glm::vec4(static_cast<float>(kClusterGridX), static_cast<float>(kClusterGridY),
	                       static_cast<float>(kClusterGridZ), sliceScale);
	out.camFwd = glm::vec4(camFwd, kClusterNear);
	return out;
}

DirectionalLightWindow BuildDirectionalLightWindow(const RenderWorld& rw)
{
	DirectionalLightWindow out;
	for (const LightData& l : rw.lights)
	{
		if (l.type != 0) continue;
		if (out.count >= kMaxLightWindow) break;
		out.pos   [out.count] = glm::vec4(l.position,  0.0f);
		out.dir   [out.count] = glm::vec4(l.direction, l.spotAngleCos);
		out.color [out.count] = glm::vec4(l.color,     l.intensity);
		out.params[out.count] = glm::vec4(l.range, -1.0f, 0.0f, 0.0f);
		++out.count;
	}
	return out;
}

void FillMaterialDirectionalWindow(const RenderWorld& rw, MaterialShaderLibrary::Lighting& out)
{
	const DirectionalLightWindow w = BuildDirectionalLightWindow(rw);
	for (int i = 0; i < kMaxLightWindow; ++i)
		for (int k = 0; k < 4; ++k)
		{
			const bool on = i < w.count;
			out.lightPos[i][k]    = on ? w.pos[i][k]   : 0.0f;
			out.lightDir[i][k]    = on ? w.dir[i][k]   : 0.0f;
			out.lightColor[i][k]  = on ? w.color[i][k] : 0.0f;
			// x = range; y = 0 ("no local atlas layer" in the heLitP window,
			// not BuildDirectionalLightWindow's built-in -1).
			out.lightParams[i][k] = (on && k == 0) ? w.params[i][0] : 0.0f;
		}
	out.counts[0] = static_cast<float>(w.count);
}

} // namespace HE
