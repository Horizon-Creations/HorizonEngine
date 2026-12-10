// CPU side of the auto-landscape entries of the GI landscape table — see
// GiLandscape.h (AUTO landscapes) for what the kernels do with them.
#include "HorizonRendering/GiLandscape.h"

#include <ContentManager/Assets.h>
#include <ContentManager/TextureArrayBuild.h>
#include <ContentManager/TextureBlockDecode.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace HE
{

int giAutoLandscapeParams(const MaterialAsset& ma,
                          const std::function<bool(const std::string& name, float& value)>& overrideValue,
                          GiLandscape& out, float puddleScale)
{
	// Live value of a named parameter: the per-entity override, else the
	// asset's slot (an instance carries its parent's full slot list with its
	// own overrides merged in, ContentManager::syncMaterialInstance).
	auto value = [&](const char* name, float& v) -> bool
	{
		if (overrideValue && overrideValue(name, v)) return true;
		for (size_t s = 0; s < ma.graphParamNames.size(); ++s)
			if (ma.graphParamNames[s] == name)
			{
				if (ma.shaderParamData.size() < s * 4 + 1) return false;
				v = ma.shaderParamData[s * 4];
				return true;
			}
		return false;
	};
	float rockSlope, rockBlend, dirtAmt, snowH, snowBlend, snowSlope, pudAmt, pudSlope;
	if (!value(kAutoLandscapeParamRockSlope, rockSlope)       ||
	    !value(kAutoLandscapeParamRockBlend, rockBlend)       ||
	    !value(kAutoLandscapeParamDirtAmount, dirtAmt)        ||
	    !value(kAutoLandscapeParamSnowHeight, snowH)          ||
	    !value(kAutoLandscapeParamSnowBlend, snowBlend)       ||
	    !value(kAutoLandscapeParamSnowMaxSlope, snowSlope)    ||
	    !value(kAutoLandscapeParamPuddleAmount, pudAmt)       ||
	    !value(kAutoLandscapeParamPuddleMaxSlope, pudSlope))
		return -1;

	int slot = -1;
	for (size_t i = 0; i < ma.graphTexturePaths.size(); ++i)
	{
		// The albedo array of ANY texture group (Forest and Grassland have their own arrays).
		int map = -1;
		if (autoLandscapeGroupOfArray(ma.graphTexturePaths[i].c_str(), &map) >= 0 && map == 0)
		{ slot = static_cast<int>(i); break; }
	}
	if (slot < 0 && ma.graphTexturePaths.empty() && !ma.graphTextureIds.empty()) slot = 0; // packed: ids only
	if (slot < 0) return -1;

	out.layerCount = kGiLandAuto;
	// Widths floored at the parameters' own minimums, so no smoothstep in the
	// kernels ever divides by zero.
	out.autoSlope = { rockSlope, std::max(rockBlend, 0.01f), std::clamp(dirtAmt, 0.0f, 1.0f),
	                  std::max(pudSlope, 0.002f) };
	out.autoSnow  = { snowH, std::max(snowBlend, 0.1f), snowSlope, 0.0f };
	// Puddle share of the flat ground, after the parameter's own description:
	// Puddle Amount 0.32 ≈ 1/5, 0.5 ≈ half, and nothing below ~0.2 (the noise
	// field seldom dips that low).
	out.autoWet.w = std::clamp((pudAmt * std::clamp(puddleScale, 0.0f, 1.0f) - 0.2f) / 0.6f, 0.0f, 1.0f);
	return slot;
}

bool giAutoLandscapeSliceMeans(const TextureAsset& t, GiLandscape& out, const AutoLandscapeSeasonLayout* seasons, float season)
{
	if (t.layers < 5) return false;
	// A cooked array carries its slice means (CHUNK_TXSM): BC7 and ASTC have no CPU decoder, so
	// they come from the pack, taken from the RGBA8 the encoder saw. Without them (a loose asset,
	// or an array cooked before the chunk existed) the means are read from the pixels: RGBA8 in
	// place, a block-compressed BC1/BC3/BC4/BC5 array expanded one small level of one slice at a
	// time (decoding the whole array costs ~440 ms for a 13-slice 2K BC3 array and the extractor
	// asks every frame: Thema 180 Schritt 6, docs/perf-audit/).
	const bool baked = t.sliceMeans.size() == static_cast<size_t>(t.layers) * 3;
	if (!baked)
	{
		if (!textureArrayPayloadValid(t)) return false;
		if (t.format != ::TextureFormat::RGBA8 && !textureFormatCpuDecodable(t.format)) return false;
	}
	const int depth = static_cast<int>(t.layers);
	auto meanOf = [&](int slice, glm::vec3& m) {
		if (slice < 0 || slice >= depth) return false;
		float c[3];
		if (baked)
			for (int i = 0; i < 3; ++i) c[i] = t.sliceMeans[static_cast<size_t>(slice) * 3 + i];
		else if (!textureArraySliceMean(t, static_cast<uint32_t>(slice), c))
			return false;
		m = glm::vec3(c[0], c[1], c[2]);
		return true;
	};
	// Variant 0 of each block. Without seasons the arrays hold 4 * V + 1 slices (Thema 180 Schritt 3: V = 1 is
	// slices 0..4 as ever, V = 3 has Grass at 0, Dirt at 3, Rock at 6, Snow at 9); with seasons the material reads
	// V = depth / blocks (AutoLandscapeMaterial.h, Seasons), and so does this. WetGround is the last slice either way.
	const int blocks = seasons ? seasons->blocks : kAutoLandscapeRoleCount;
	const int V = std::max(1, (depth - 1) / blocks);
	// MF_Season's weights (the Season node, MaterialGraph.cpp): one tent per season around the year.
	float wgt[kAutoLandscapeSeasonCount] = { 0.0f, 1.0f, 0.0f, 0.0f };
	if (seasons)
	{
		float s = std::isfinite(season) ? season - 4.0f * std::floor(season / 4.0f) : 1.0f;
		if (s >= 4.0f) s = 0.0f;
		for (int k = 0; k < kAutoLandscapeSeasonCount; ++k)
		{
			const float d = std::fabs(s - static_cast<float>(k));
			wgt[k] = std::max(0.0f, 1.0f - std::min(d, 4.0f - d));
		}
	}
	glm::vec3 tint(0.0f);
	for (int k = 0; k < kAutoLandscapeSeasonCount; ++k)
		tint += wgt[k] * glm::vec3(kAutoLandscapeSeasonTint[k][0], kAutoLandscapeSeasonTint[k][1], kAutoLandscapeSeasonTint[k][2]);

	glm::vec3 mean[5];
	for (int r = 0; r < kAutoLandscapeRoleCount; ++r)
	{
		if (!seasons)
		{
			if (!meanOf(std::min(r * V, depth - 1), mean[r])) return false;
			continue;
		}
		glm::vec3 m(0.0f);
		for (int k = 0; k < kAutoLandscapeSeasonCount; ++k)
		{
			if (wgt[k] <= 0.0f) continue;
			glm::vec3 b;
			if (!meanOf(seasons->block[r][k] * V, b)) return false;
			m += wgt[k] * b;
		}
		mean[r] = seasons->tint[r] ? m * tint : m;
	}
	// The forest's fallen leaves: the material covers role 0 in patches with leafRole's variant, by an amount of
	// autumn + half of winter, about half the floor at autumn's peak. The share of the floor here follows the
	// material's smoothstep against its noise (edges 0.15..0.95), the leaves tinted like the material tints them.
	if (seasons && seasons->leafRole >= 0)
	{
		const float amount = wgt[2] + 0.5f * wgt[3];
		const float cover = std::clamp((amount * 0.65f - 0.15f) / 0.8f, 0.0f, 1.0f);
		glm::vec3 leaf;
		if (cover > 0.0f && meanOf(seasons->block[seasons->leafRole][1] * V + seasons->leafVariant, leaf))
			mean[0] = glm::mix(mean[0], leaf * tint, cover);
	}
	if (!meanOf(depth - 1, mean[4])) return false;
	for (int i = 0; i < 4; ++i) out.layerColor[i] = glm::vec4(mean[i], 0.0f);
	// A puddle is half wet rim, half standing water (the graph darkens water
	// to 0.35 of the wet ground): 0.5 × (1 + 0.35).
	const glm::vec3 wet = mean[static_cast<int>(AutoLandscapeLayer::WetGround)] * 0.675f;
	out.autoWet = glm::vec4(wet, out.autoWet.w);
	return true;
}

} // namespace HE
