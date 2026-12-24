#include "doctest.h"
#include "TestFsUtil.h"

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/HAsset.h>
#include <ContentManager/TextureBlockDecode.h>
#include <HorizonRendering/GiSurfaceTable.h>
#include <HorizonRendering/MaterialScalars.h>
#include <Hpak/HpakReader.h>
#include <Hpak/HpakWriter.h>
#include <MaterialGraph/MaterialGraph.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// What a GI reflection shows where its ray hits (docs/gi-reflection-textures-2026-12-22.md): the textures behind
// a graph material's pins, a triangle's UVs and material slot, and the table the kernels read them from. A scene
// of textured houses reflected plain white before.

using HE::MatNodeType;

namespace
{
int node(HE::MaterialGraph& g, MatNodeType t, std::vector<float> p = {}, const char* s = "")
{
	const int id = g.addNode(t);
	HE::MatGraphNode* n = g.findNode(id);
	for (size_t i = 0; i < p.size(); ++i) n->p[i] = p[i];
	n->s = s;
	return id;
}
// Output <- Texture Sample("tex") <- UV(2, 3, offset .25, .5), returned as { output, sample }.
std::pair<int, int> texturedGraph(HE::MaterialGraph& g)
{
	const int out = node(g, MatNodeType::Output);
	const int tex = node(g, MatNodeType::TextureSample, {}, "tex.hasset");
	const int uv  = node(g, MatNodeType::UV, { 2.0f, 3.0f, 0.25f, 0.5f });
	REQUIRE(g.connect(uv, 0, tex, 0));
	return { out, tex };
}
TextureAsset flatTexture(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb)
{
	TextureAsset t;
	t.type = HE::AssetType::Texture;
	t.width = w; t.height = h; t.channels = 4; t.srgb = srgb;
	for (uint32_t i = 0; i < w * h; ++i) t.data.insert(t.data.end(), { r, g, b, a });
	return t;
}
} // namespace

TEST_CASE("Material fold keeps the texture behind BaseColor, Emissive and the mask")
{
	HE::MaterialGraph g;
	const auto [out, tex] = texturedGraph(g);
	g.findNode(out)->p[1] = 1.0f;    // Masked
	g.findNode(out)->p[2] = 0.3f;    // cutoff
	// BaseColor = tex * tint(param) * 0.5 + 0.1
	const int tint = node(g, MatNodeType::ParamColor, { 1.0f, 0.5f, 0.25f }, "Tint");
	const int half = node(g, MatNodeType::ConstFloat, { 0.5f }), tenth = node(g, MatNodeType::ConstFloat, { 0.1f });
	const int m1 = node(g, MatNodeType::Multiply), m2 = node(g, MatNodeType::Multiply), add = node(g, MatNodeType::Add);
	REQUIRE(g.connect(tex, 0, m1, 0)); REQUIRE(g.connect(tint, 0, m1, 1));
	REQUIRE(g.connect(half, 0, m2, 0)); REQUIRE(g.connect(m1, 0, m2, 1));
	REQUIRE(g.connect(m2, 0, add, 0)); REQUIRE(g.connect(tenth, 0, add, 1));
	REQUIRE(g.connect(add, 0, out, HE::kMatOutputBaseColorPin));
	// Emissive = the red lane of it; mask = its alpha
	const int split = node(g, MatNodeType::SplitRGBA);
	REQUIRE(g.connect(tex, 0, split, 0));
	REQUIRE(g.connect(split, 0, out, HE::kMatOutputEmissivePin));
	REQUIRE(g.connect(tex, 1, out, HE::kMatOutputOpacityPin));

	const HE::MatApproxSurface ap = HE::matGraphApproxSurface(g);
	const HE::MatGiTexture& b = ap.tex[HE::kMatGiBase];
	REQUIRE(b.used());
	CHECK(ap.texPath[HE::kMatGiBase] == "tex.hasset");
	CHECK(ap.texParam[HE::kMatGiBase] == "Tint");          // read live, not baked in
	CHECK(b.uv[0] == 2.0f); CHECK(b.uv[1] == 3.0f); CHECK(b.uv[2] == 0.25f); CHECK(b.uv[3] == 0.5f);
	CHECK(b.mul[0] == doctest::Approx(0.5f)); CHECK(b.mul[2] == doctest::Approx(0.5f));
	CHECK(b.add[1] == doctest::Approx(0.1f));
	CHECK(b.channel == 0);
	CHECK(ap.tex[HE::kMatGiEmissive].channel == 1);
	CHECK(ap.tex[HE::kMatGiMask].channel == 4);
	CHECK(ap.maskCutoff == doctest::Approx(0.3f));
	CHECK(ap.baseColor[0] == 1.0f);   // the flat fold keeps its old answer for whoever reads only that

	HE::MatGiSurface s;
	CHECK(HE::matGiSurfaceOf(ap, { "other.hasset", "tex.hasset" }, { "X", "Tint" }, s));
	CHECK(s.tex[HE::kMatGiBase].slot == 1);
	CHECK(s.tex[HE::kMatGiBase].paramSlot == 1);
	CHECK(s.maskCutoff == doctest::Approx(0.3f));
	// Over the shader's texture budget: no slot, no texture, and no mask that would cut everything away.
	CHECK_FALSE(HE::matGiSurfaceOf(ap, {}, {}, s));
	CHECK(s.maskCutoff == 0.0f);

	// The chunk carries it; a cut one leaves the target alone.
	REQUIRE(HE::matGiSurfaceOf(ap, { "tex.hasset" }, { "Tint" }, s));
	std::vector<uint8_t> bytes = HE::encodeMatGiSurface(s);
	HE::MatGiSurface back;
	REQUIRE(HE::decodeMatGiSurface(bytes, back));
	CHECK(back.tex[HE::kMatGiBase].slot == 0);
	CHECK(back.tex[HE::kMatGiBase].add[1] == s.tex[HE::kMatGiBase].add[1]);
	CHECK(back.tex[HE::kMatGiMask].channel == 4);
	CHECK(back.maskCutoff == s.maskCutoff);
	bytes.pop_back();
	HE::MatGiSurface untouched;
	CHECK_FALSE(HE::decodeMatGiSurface(bytes, untouched));
	CHECK_FALSE(untouched.tex[HE::kMatGiBase].used());
}

TEST_CASE("Material fold: blends, unknown inputs and UVs that do not follow the mesh")
{
	auto baseOf = [](HE::MaterialGraph& g, int from, int pin, int out)
	{
		REQUIRE(g.connect(from, pin, out, HE::kMatOutputBaseColorPin));
		return HE::matGraphApproxSurface(g).tex[HE::kMatGiBase];
	};
	{   // two colours, the texture's red picks between them
		HE::MaterialGraph g;
		const auto [out, tex] = texturedGraph(g);
		const int a = node(g, MatNodeType::ConstColor, { 1.0f, 0.0f, 0.0f }), b = node(g, MatNodeType::ConstColor, { 0.0f, 0.5f, 0.0f });
		const int l = node(g, MatNodeType::Lerp);
		REQUIRE(g.connect(a, 0, l, 0)); REQUIRE(g.connect(b, 0, l, 1)); REQUIRE(g.connect(tex, 0, l, 2));
		const HE::MatGiTexture t = baseOf(g, l, 0, out);
		CHECK(t.channel == 1);
		CHECK(t.mul[0] == -1.0f); CHECK(t.add[0] == 1.0f);
		CHECK(t.mul[1] == 0.5f);  CHECK(t.add[1] == 0.0f);
	}
	{   // a per-pixel factor is left out, the picture stays
		HE::MaterialGraph g;
		const auto [out, tex] = texturedGraph(g);
		const int f = node(g, MatNodeType::Fresnel), m = node(g, MatNodeType::Multiply);
		REQUIRE(g.connect(f, 0, m, 0)); REQUIRE(g.connect(tex, 0, m, 1));
		const HE::MatGiTexture t = baseOf(g, m, 0, out);
		CHECK(t.used());
		CHECK(t.mul[0] == 1.0f);
	}
	{   // world position as UV: only the texture's mean makes sense at a hit
		HE::MaterialGraph g;
		const int out = node(g, MatNodeType::Output), tex = node(g, MatNodeType::TextureSample, {}, "t"), wp = node(g, MatNodeType::WorldPos);
		REQUIRE(g.connect(wp, 0, tex, 0));
		CHECK(baseOf(g, tex, 0, out).meanOnly == 1);
	}
	{   // an unwired UV reads one texel, as the shader does; a texture without a name is the material's own first one
		HE::MaterialGraph g;
		const int out = node(g, MatNodeType::Output), tex = node(g, MatNodeType::TextureSample);
		const HE::MatGiTexture t = baseOf(g, tex, 0, out);
		CHECK(t.slot == HE::MatGiTexture::kMesh);
		CHECK(t.uv[0] == 0.0f);
	}
}

TEST_CASE("A graph material's roughness comes from its graph, live and per object")
{
	MaterialAsset m;
	m.customShaderFragGlsl = "x";
	m.roughness = 0.5f; m.metallic = 0.0f;                  // the plain fields a graph never reads
	m.approxRoughness = 0.1f; m.approxMetallic = 1.0f;
	float metallic = -1.0f, roughness = -1.0f;
	HE::resolveMetallicRoughness(m, {}, metallic, roughness);
	CHECK(roughness == doctest::Approx(0.1f));
	CHECK(metallic == doctest::Approx(1.0f));
	m.gi.roughnessSlot = 1;
	m.shaderParamData = { 0, 0, 0, 0, 0.7f, 0, 0, 0 };
	HE::resolveMetallicRoughness(m, {}, metallic, roughness);
	CHECK(roughness == doctest::Approx(0.7f));
	HE::resolveMetallicRoughness(m, { 0, 0, 0, 0, 0.2f, 0, 0, 0 }, metallic, roughness);
	CHECK(roughness == doctest::Approx(0.2f));
	// A roughness TEXTURE: the fold has no answer, the field the importer filled is the better guess. Without it every
	// textured wall and plank traced reflections nobody sees (software kernel: 32 ms instead of 14).
	HE::MaterialGraph g;
	const auto [out, tex] = texturedGraph(g);
	REQUIRE(g.connect(tex, 0, out, HE::kMatOutputRoughnessPin));
	HE::MatGiSurface folded;
	REQUIRE(HE::matGiSurfaceOf(HE::matGraphApproxSurface(g), {}, {}, folded));   // true: the packer writes the chunk
	REQUIRE(HE::decodeMatGiSurface(HE::encodeMatGiSurface(folded), m.gi));       // the way a packed game gets it
	CHECK(m.gi.roughnessSlot == HE::MatGiSurface::kPlain);
	m.roughness = 0.9f;
	HE::resolveMetallicRoughness(m, {}, metallic, roughness);
	CHECK(roughness == doctest::Approx(0.9f));
	CHECK(metallic == doctest::Approx(1.0f));               // that pin still folds
	m.roughness = 0.5f;
	m.customShaderFragGlsl.clear();
	HE::resolveMetallicRoughness(m, {}, metallic, roughness);
	CHECK(roughness == doctest::Approx(0.5f));
}

TEST_CASE("GI triangles carry their UVs and material slot through build, refit and compaction")
{
	// 70 quads in a row, one slot each: past slot 63 the last one stands in. UVs run far outside 0..1.
	constexpr int kQuads = 70;
	std::vector<float> pos, uvs;
	std::vector<uint32_t> idx, ends;
	for (int q = 0; q < kQuads; ++q)
	{
		const uint32_t v = static_cast<uint32_t>(pos.size() / 3);
		const float x = static_cast<float>(q);
		pos.insert(pos.end(), { x, 0, 0, x + 1, 0, 0, x + 1, 0, 1, x, 0, 1 });
		uvs.insert(uvs.end(), { x * 2 - 5, -3, x * 2 - 3, -3, x * 2 - 3, 7, x * 2 - 5, 7 });
		idx.insert(idx.end(), { v, v + 1, v + 2, v, v + 2, v + 3 });
		ends.push_back(static_cast<uint32_t>(idx.size() / 3));
	}
	const HE::UUID id{ 7, 7 };
	HE::GiBvhRefitCache cache;
	auto check = [&](const HE::GiBvh& b, size_t first, const glm::vec2& mn, const glm::vec2& ext, const std::vector<HE::GiBvhTriangle>& tris)
	{
		for (size_t t = 0; t < b.triangles.size(); ++t)
		{
			glm::vec2 uv[3]; uint32_t slot = 0;
			HE::unpackGiTriangleAttributes(tris[first + t], uv, slot);
			const HE::GiBvhTriangle& p = tris[first + t];
			const int q = static_cast<int>(std::min({ p.v0.x, p.v1.x, p.v2.x }) + 0.5f);
			CHECK(slot == static_cast<uint32_t>(std::min(q, 63)));
			const glm::vec4 rows[3] = { p.v0, p.v1, p.v2 };
			for (int k = 0; k < 3; ++k)
			{
				const glm::vec2 got = mn + uv[k] * ext;
				CHECK(got.x == doctest::Approx(rows[k].x * 2 - 5).epsilon(0.001));
				CHECK(got.y == doctest::Approx(rows[k].z * 10 - 3).epsilon(0.001));
			}
		}
	};
	std::vector<uint32_t> source;
	HE::GiBlasStore store;
	for (int pass = 0; pass < 3; ++pass)   // full build, remembered build, refit
	{
		HE::GiBvh b = cache.build(id, pos.data(), pos.size() / 3, 3, idx.data(), idx.size(), 4, &source);
		REQUIRE(b.triangles.size() == kQuads * 2);
		HE::packGiTriangleAttributes(b, source, uvs.data(), uvs.size() / 2, 2, idx.data(), idx.size(), ends);
		check(b, 0, b.uvMin, b.uvExtent, b.triangles);
		const HE::GiBlasRange r = store.add(id, b);
		check(b, static_cast<size_t>(r.triOffset), r.uvMin, r.uvExtent, store.tris());
	}
	CHECK(cache.refits() == 1);
	// No UVs: slots stay, the UV is one point.
	HE::GiBvh b = HE::buildGiBvh(pos.data(), pos.size() / 3, 3, idx.data(), idx.size(), 4, &source);
	HE::packGiTriangleAttributes(b, source, nullptr, pos.size() / 3, 2, idx.data(), idx.size(), ends);
	CHECK(b.uvExtent == glm::vec2(0.0f));
	for (const HE::GiBvhTriangle& t : b.triangles) CHECK(std::isfinite(t.v0.w));
}

TEST_CASE("buildTextureTile: any size and colour space becomes one sRGB tile with its mips")
{
	std::vector<uint8_t> px;
	REQUIRE(HE::buildTextureTile(flatTexture(5, 3, 188, 10, 0, 128, true), 0, 8, px));
	REQUIRE(px.size() == (64 + 16 + 4 + 1) * 4);
	for (size_t i = 0; i < px.size(); i += 4)
	{
		CHECK(std::abs(px[i] - 188) <= 1);
		CHECK(std::abs(px[i + 1] - 10) <= 1);
		CHECK(px[i + 3] == 128);
	}
	// Linear 0.5 is stored sRGB-encoded (188), so one sRGB view reads both kinds right.
	REQUIRE(HE::buildTextureTile(flatTexture(8, 8, 128, 128, 128, 255, false), 0, 8, px));
	CHECK(std::abs(px[0] - 188) <= 1);
	// Black and white average in LINEAR light.
	TextureAsset c = flatTexture(8, 8, 0, 0, 0, 255, true);
	for (size_t i = 0; i < c.data.size(); i += 8) c.data[i] = c.data[i + 1] = c.data[i + 2] = 255;
	REQUIRE(HE::buildTextureTile(c, 0, 8, px));
	CHECK(std::abs(px[px.size() - 4] - 188) <= 1);
	c.data.resize(10);
	CHECK_FALSE(HE::buildTextureTile(c, 0, 8, px));
}

TEST_CASE("GiSurfaceTable: one run per look, textures per slot, live tint, holes and what is not there")
{
	ContentManager cm;
	const HE::UUID tex = cm.registerTexture(flatTexture(4, 4, 200, 100, 50, 255, true));
	auto graphMaterial = [&](bool textured)
	{
		MaterialAsset m;
		m.type = HE::AssetType::Material;
		m.customShaderFragGlsl = "x";
		m.approxBaseColor[0] = 0.2f; m.approxBaseColor[1] = 0.4f; m.approxBaseColor[2] = 0.6f;
		if (textured)
		{
			m.graphTextureIds = { tex };
			m.gi.tex[HE::kMatGiBase].slot = 0;
			m.gi.tex[HE::kMatGiBase].uv[0] = 4.0f;
			m.gi.tex[HE::kMatGiBase].paramSlot = 0;
			m.gi.tex[HE::kMatGiMask] = m.gi.tex[HE::kMatGiBase];
			m.gi.tex[HE::kMatGiMask].paramSlot = -1;
			m.gi.tex[HE::kMatGiMask].channel = 4;
			m.gi.maskCutoff = 0.5f;
			m.shaderParamData = { 0.5f, 0.25f, 1.0f, 0.0f };
		}
		return cm.registerMaterial(std::move(m));
	};
	const HE::UUID flat = graphMaterial(false), pic = graphMaterial(true);
	MaterialAsset plain;
	plain.type = HE::AssetType::Material;
	plain.baseColor[0] = 0.5f; plain.baseColor[1] = 0.5f; plain.baseColor[2] = 0.5f;
	plain.textureIds = { tex };
	const HE::UUID plainId = cm.registerMaterial(std::move(plain));

	StaticMeshAsset mesh;
	mesh.type = HE::AssetType::StaticMesh;
	mesh.materialId = plainId;
	const HE::UUID meshId = cm.registerStaticMesh(std::move(mesh));

	HE::GiBlasRange range;
	range.uvMin = { 1.0f, 2.0f }; range.uvExtent = { 10.0f, 20.0f };
	RenderObject house;
	house.meshAssetId = meshId;
	house.sections = { { 0, 6, flat }, { 6, 12, pic }, { 18, 3, HE::UUID{} } };   // the last slot: the mesh's own material

	HE::GiSurfaceTable t;
	t.begin(&cm);
	const int32_t first = t.addObject(house, meshId, range, nullptr);
	CHECK(((first >> 24) & 127) == 3);
	CHECK(first > 0);                                                  // no holes known yet
	CHECK(t.addObject(house, meshId, range, nullptr) == first);        // the same look: the same run
	CHECK(t.materials().size() == 4);
	// The texture is only asked for now: a grey stand-in until it is a tile, never white, and no holes yet.
	const HE::GiMaterialGpu waiting = t.materials()[static_cast<size_t>(first & 0xFFFFFF) + 1];
	CHECK(waiting.base.w == -1.0f);
	CHECK(waiting.baseAdd.x == doctest::Approx(0.25f));
	CHECK(waiting.mask.z == 0.0f);

	t.begin(&cm);
	const size_t at = static_cast<size_t>(t.addObject(house, meshId, range, nullptr) & 0xFFFFFF);
	const auto& m = t.materials();
	CHECK(m[at].base.w == -1.0f);
	CHECK(m[at].baseAdd.y == doctest::Approx(0.4f));
	CHECK(m[at].misc.y == 2.0f);                                       // where the slot ends, in triangles
	CHECK(m[at + 1].base.w == 0.0f);
	CHECK(m[at + 1].base.y == doctest::Approx(0.25f));                 // the live parameter
	CHECK(m[at + 1].baseUv.x == doctest::Approx(40.0f));               // packed UV -> mesh UV -> texture UV
	CHECK(m[at + 1].baseUv.z == doctest::Approx(4.0f));
	CHECK(m[at + 1].baseUv.w == doctest::Approx(2.0f));
	CHECK(m[at + 1].mask.z == doctest::Approx(0.5f));
	CHECK(m[at + 1].misc.x == 4.0f);
	CHECK(m[at + 2].base.w == 0.0f);                                   // the plain material shares the tile
	CHECK(m[at + 2].base.x == doctest::Approx(0.5f));                  // its colour once, not squared
	CHECK(t.takeDirtyTiles() == std::vector<uint32_t>{ 0 });
	CHECK(t.takeDirtyTiles().empty());
	CHECK(t.tilePixels(0).size() == 87381u * 4u);   // 256² + 128² + ... + 1
	CHECK(t.tileCapacity() == 16);

	// Its own parameters make it another look; an object without a material keeps its colour.
	RenderObject own;
	own.meshAssetId = meshId; own.materialAssetId = pic;
	own.paramOverride = { 1.0f, 0.0f, 0.0f, 0.0f };
	const int32_t o = t.addObject(own, meshId, range, nullptr);
	CHECK(((o >> 24) & 127) == 1);
	CHECK(o < 0);                                                      // it has holes: the traversal must ask
	CHECK(t.materials()[static_cast<size_t>(o & 0xFFFFFF)].base.x == doctest::Approx(1.0f));
	RenderObject bare;
	bare.baseColor = { 0.1f, 0.2f, 0.3f };
	const int32_t br = t.addObject(bare, HE::UUID{ 9, 9 }, range, nullptr);
	CHECK(t.materials()[static_cast<size_t>(br & 0xFFFFFF)].baseAdd.z == doctest::Approx(0.3f));

	// The ground: the mean of its material's picture; none: a plain grey-green.
	CHECK(t.materials()[static_cast<size_t>(t.addGround(pic))].baseAdd.w == 8.0f);
	CHECK(t.materials()[static_cast<size_t>(t.addGround({}))].base.w == -1.0f);

	// New pixels: the old tile shows until the new one is there.
	t.invalidateTexture(tex);
	t.begin(&cm);
	CHECK(t.takeDirtyTiles() == std::vector<uint32_t>{ 0 });
}

TEST_CASE("GiSurfaceTable: a probe bounces the object's mean colour, by area and with its textures")
{
	ContentManager cm;
	const HE::UUID tex = cm.registerTexture(flatTexture(4, 4, 188, 0, 0, 255, true));   // linear 0.5 red
	MaterialAsset pic;
	pic.type = HE::AssetType::Material;
	pic.customShaderFragGlsl = "x";
	pic.graphTextureIds = { tex };
	pic.gi.tex[HE::kMatGiBase].slot = 0;
	MaterialAsset blue;
	blue.type = HE::AssetType::Material;
	blue.baseColor[0] = blue.baseColor[1] = 0.0f; blue.baseColor[2] = 0.8f;
	const HE::UUID picId = cm.registerMaterial(std::move(pic)), blueId = cm.registerMaterial(std::move(blue));

	StaticMeshAsset mesh;   // two quads in the XZ plane, the first three times the second
	mesh.type     = HE::AssetType::StaticMesh;
	mesh.vertices = { 0, 0, 0, 3, 0, 0, 3, 0, 1, 0, 0, 1,   5, 0, 0, 6, 0, 0, 6, 0, 1, 5, 0, 1 };
	mesh.indices  = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
	mesh.sections.resize(2);
	mesh.sections[0].indexCount = 6;
	mesh.sections[1].indexOffset = 6; mesh.sections[1].indexCount = 6;
	const HE::UUID meshId = cm.registerStaticMesh(std::move(mesh));
	RenderObject o;
	o.meshAssetId  = meshId;
	o.sections     = { { 0, 6, picId }, { 6, 6, blueId } };
	o.instanceTint = { 0.5f, 1.0f, 1.0f, 1.0f };

	HE::GiSurfaceTable t;
	for (int frame = 0; frame < 2; ++frame)   // the first one asks for the texture
	{
		t.begin(&cm);
		const int32_t   run = t.addObject(o, meshId, {}, nullptr);
		const glm::vec3 c   = t.meanAlbedo(o, run);
		CHECK(c.b == doctest::Approx(0.25f * 0.8f + (frame ? 0.0f : 0.75f * 0.5f)).epsilon(0.02));
		CHECK(c.r == doctest::Approx(0.5f * 0.75f * 0.5f).epsilon(0.02));   // the tint halves it
	}
	// Nothing to ask: the object's own colour.
	o.baseColor = { 0.3f, 0.3f, 0.3f };
	CHECK(HE::GiSurfaceTable{}.meanAlbedo(o, 1 << 24).g == doctest::Approx(0.3f));
}

TEST_CASE("A packed graph material knows the textures its reflection reads")
{
	const auto dir = std::filesystem::temp_directory_path() / "he_gi_surface_pack";
	he_test::removeAllQuiet(dir);
	std::filesystem::create_directories(dir);
	ContentManager src(dir.string());
	TextureAsset tex = flatTexture(4, 4, 200, 100, 50, 255, true);
	tex.name = "tex"; tex.path = "tex.hasset";
	REQUIRE(src.saveAsset(tex));
	HE::MaterialGraph g;
	const auto [out, sample] = texturedGraph(g);
	REQUIRE(g.connect(sample, 0, out, HE::kMatOutputBaseColorPin));
	MaterialAsset mat;
	mat.type = HE::AssetType::Material; mat.name = "mat"; mat.path = "mat.hasset";
	mat.nodeGraphJson = HE::materialGraphToJson(g);
	mat.customShaderFragGlsl = "void main(){}";
	mat.graphTexturePaths = { "tex.hasset" };
	REQUIRE(src.saveAsset(mat));

	HpakWriter packer;
	REQUIRE(packer.addDirectory(dir, { Hpak::Codec::Store }) == 2);
	const std::string pak = (dir / "out.hpak").string();
	REQUIRE(packer.write(pak));
	HpakReader reader;
	REQUIRE(reader.open(pak));
	HAsset::Reader r;
	REQUIRE(r.openData(reader.readEntry(mat.id)));
	const auto* c = r.findChunk(HAsset::CHUNK_MGIT);
	REQUIRE(c != nullptr);
	HE::MatGiSurface s;
	REQUIRE(HE::decodeMatGiSurface(c->data, s));
	CHECK(s.tex[HE::kMatGiBase].slot == 0);
	CHECK(s.tex[HE::kMatGiBase].uv[1] == 3.0f);
}

TEST_CASE("GI reflection kernels: every copy reads a hit's material the same way")
{
	namespace fs = std::filesystem;
	const fs::path root = fs::path(__FILE__).parent_path().parent_path();
	if (!fs::exists(root / "src" / "HE_Rendering" / "shaders" / "gi_refl.comp")) { MESSAGE("renderer sources not found - kernel comparison skipped"); return; }
	auto read = [&](const fs::path& p)
	{
		std::ifstream f(root / "src" / "HE_Rendering" / p, std::ios::binary);
		std::stringstream ss; ss << f.rdbuf();
		std::string s = ss.str(), o;
		for (char ch : s) if (ch != '\r' && ch != '\t' && ch != ' ') o += ch;   // indentation differs between the files
		return o;
	};
	auto block = [](const std::string& s, const std::string& from, const std::string& to, size_t start = 0)
	{
		const size_t a = s.find(from, start);
		REQUIRE(a != std::string::npos);
		const size_t b = s.find(to, a);
		REQUIRE(b != std::string::npos);
		return s.substr(a, b - a);
	};
	const std::string vk = read("shaders/gi_scene.glsl");
	const std::string gl = read("src/Backends/OpenGL/OpenGLRenderer.cpp");
	const std::string d3d = read("src/Backends/D3D_Shared/HlslSources.h");
	const std::string ends = "gPixel.y+gPixel.x*t)";   // in the hole test, the last function of the block
	const std::string helpers = block(vk, "structGiHitUv{", ends);
	std::string glHelpers = block(gl, "structGiHitUv{", ends);   // GL keeps the landscape index in .z, the run in .w
	const size_t w = glHelpers.find("offsets.w;");
	REQUIRE(w != std::string::npos);
	glHelpers.replace(w, 10, "offsets.z;");
	CHECK(helpers == glHelpers);
	// The D3D12 ray query kernels are generated from the software ones: up to date (scripts/gen_gi_hw_hlsl.py)?
	const std::string shared = block(d3d, "structGiNode{", "//M\xC3\xB6ller-Trumbore"), march = block(d3d, "cbufferGiHfCB:", ")HLSL\";");
	for (const char* k : { "Shadow", "Probe", "Refl" })
	{
		const std::string K(k);
		std::string low = K;
		low[0] = static_cast<char>(low[0] + ('a' - 'A'));
		const std::string hw = read("shaders/gi_" + low + "_hw.hlsl");
		std::string body = block(d3d, "kGi" + K + "CSHLSL=R\"HLSL(", ")HLSL\";");
		body = body.substr(body.find('(') + 1);
		const std::string entry = "voidGi" + K + "CS(";
		REQUIRE(body.find(entry) != std::string::npos);
		body.replace(body.find(entry), entry.size(), "voidmain(");
		CHECK_MESSAGE(hw.find(shared) != std::string::npos, "run scripts/gen_gi_hw_hlsl.py: ", K);
		CHECK_MESSAGE(hw.find(march) != std::string::npos, "run scripts/gen_gi_hw_hlsl.py: ", K);
		CHECK_MESSAGE(hw.find(body) != std::string::npos, "run scripts/gen_gi_hw_hlsl.py: ", K);
	}
	// The struct, in every language: nine rows.
	for (const std::string& s : { vk, gl })
		CHECK(s.find("structGiMat{vec4base;vec4baseUv;vec4baseAdd;vec4emis;vec4emisUv;vec4emisAdd;vec4mask;vec4maskUv;vec4misc;};") != std::string::npos);
	const std::string metal = read("src/Backends/Metal/MetalRenderer.mm");
	const std::string row = "structGiMat{float4base;float4baseUv;float4baseAdd;float4emis;float4emisUv;float4emisAdd;float4mask;float4maskUv;float4misc;};";
	CHECK(d3d.find(row) != std::string::npos);
	const size_t hw = metal.find(row);
	REQUIRE(hw != std::string::npos);
	REQUIRE(metal.find(row, hw + 1) != std::string::npos);                    // its software kernel's own copy
	CHECK(block(metal, "staticfloat4giTile(", "staticboolgiHole(") .substr(0, 400) == block(metal, "staticfloat4giTile(", "staticboolgiHole(", hw + 5000).substr(0, 400));
}

TEST_CASE("addNewMeshGiBvhs: many meshes at once make the store that one after the other makes")
{
	ContentManager cm;
	std::vector<HE::UUID> ids;
	for (int m = 0; m < 20; ++m)
	{
		StaticMeshAsset mesh;
		mesh.type = HE::AssetType::StaticMesh;
		mesh.name = "strip" + std::to_string(m);
		mesh.path = "mem://" + mesh.name;
		for (uint32_t q = 0; q < 3u + static_cast<uint32_t>(m); ++q)
		{
			const float x = static_cast<float>(q), y = static_cast<float>(m) + std::sin(x);
			mesh.vertices.insert(mesh.vertices.end(), { x, y, 0, x + 1, y, 0, x, y, 1 });
			mesh.indices.insert(mesh.indices.end(), { q * 3, q * 3 + 1, q * 3 + 2 });
		}
		ids.push_back(cm.registerStaticMesh(mesh));
	}
	std::vector<HE::UUID> asked = ids;
	asked.push_back(ids[4]);                 // named twice, as every second house does
	asked.push_back(HE::UUID{ 9, 9 });       // not loaded: left for later, not remembered as empty

	HE::GiBvhRefitCache cacheA, cacheB;
	HE::GiBlasStore one, many;
	one.add(ids[2], HE::buildMeshGiBvh(&cm, ids[2], cacheA));
	many.add(ids[2], HE::buildMeshGiBvh(&cm, ids[2], cacheB));   // was there before
	for (const HE::UUID& id : ids) if (!one.find(id)) one.add(id, HE::buildMeshGiBvh(&cm, id, cacheA));
	HE::addNewMeshGiBvhs(&cm, asked, cacheB, many);

	CHECK(many.entries() == ids.size());
	CHECK(many.find(HE::UUID{ 9, 9 }) == nullptr);
	REQUIRE(one.nodes().size() == many.nodes().size());
	REQUIRE(one.tris().size() == many.tris().size());
	CHECK(std::memcmp(one.nodes().data(), many.nodes().data(), one.nodes().size() * sizeof(HE::GiBvhNode)) == 0);
	CHECK(std::memcmp(one.tris().data(), many.tris().data(), one.tris().size() * sizeof(HE::GiBvhTriangle)) == 0);
	for (const HE::UUID& id : ids)
	{
		REQUIRE(many.find(id));
		CHECK(many.find(id)->nodeOffset == one.find(id)->nodeOffset);
		CHECK(many.find(id)->triOffset == one.find(id)->triOffset);
	}

	// A mesh that is built again (a sculpted one) is not new: it stays with the cache that can refit it.
	for (HE::GiBvhRefitCache* cache : { &cacheA, &cacheB })
	{
		HE::buildMeshGiBvh(&cm, ids[7], *cache);
		HE::buildMeshGiBvh(&cm, ids[7], *cache);
	}
	CHECK(cacheA.refits() == cacheB.refits());
	many.erase(ids[7]);
	HE::addNewMeshGiBvhs(&cm, ids, cacheB, many);
	CHECK(many.find(ids[7]) == nullptr);
}
