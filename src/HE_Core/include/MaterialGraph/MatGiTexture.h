#pragma once
// What a graph material shows, for a consumer that can read a texture but not run the graph: a GI
// reflection hit, or the pre-pass that has to know how rough a mirror is. Folded on the CPU by
// matGraphApproxSurface (MaterialGraph.h) next to the flat colours of MatApproxSurface.
#include <cstdint>

namespace HE
{

// Which pins get a texture, in this order everywhere (MatGiSurface::tex, the MGIT chunk).
enum MatGiPin : int
{
	kMatGiBase     = 0,
	kMatGiEmissive = 1,
	kMatGiMask     = 2, // the opacity of a Masked material, compared with MatGiSurface::maskCutoff
	kMatGiPinCount = 3
};

// One pin as `texture(uv * scale + offset)[channel] * mul * parameter + add`.
struct MatGiTexture
{
	static constexpr int32_t kNone = -1; // no texture on this pin: the flat fold is the whole answer
	static constexpr int32_t kMesh = -2; // a Texture Sample without a texture reads the material's own first one

	int32_t slot       = kNone;          // index into MaterialAsset::graphTexturePaths / graphTextureIds
	float   uv[4]      = { 1.0f, 1.0f, 0.0f, 0.0f }; // scale xy, offset zw on the mesh UV
	float   mul[3]     = { 1.0f, 1.0f, 1.0f };
	float   add[3]     = { 0.0f, 0.0f, 0.0f };
	int32_t paramSlot  = -1;             // HeParams slot whose rgb is multiplied on top, read live (a tint)
	uint8_t channel    = 0;              // 0 = rgb, 1..4 = r, g, b or a on all three
	uint8_t slice      = 0;              // layer of a texture array
	uint8_t meanOnly   = 0;              // the UV does not follow the mesh UV: show the texture's mean

	bool used() const { return slot != kNone; }
};

struct MatGiSurface
{
	MatGiTexture tex[kMatGiPinCount];
	float        maskCutoff    = 0.0f;   // > 0: a place whose mask is below it is a hole
	// Where Metallic and Roughness come from: a HeParams slot that IS the pin (.x, read live), the fold, or neither
	// because the pin is a texture: then the asset's own plain field, which an importer fills, is the best guess.
	static constexpr int32_t kFolded = -1, kPlain = -2;
	int32_t      metallicSlot  = kFolded;
	int32_t      roughnessSlot = kFolded;
};

} // namespace HE
