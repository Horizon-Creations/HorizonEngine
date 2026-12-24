#include "HorizonRendering/GiSurfaceTable.h"
#include "HorizonRendering/GiInstanceSurface.h"
#include "HorizonRendering/GiLandscape.h"

#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ContentManager/TextureBlockDecode.h>
#include <Diagnostics/EngineProfiler.h>
#include <Diagnostics/Logger.h>
#include <Diagnostics/Profiler.h>
#include <JobSystem/JobSystem.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace HE
{

GiBvh buildMeshGiBvh(const ContentManager* cm, const UUID& meshId, GiBvhRefitCache& cache)
{
	const StaticMeshAsset* asset = cm ? cm->getStaticMesh(meshId) : nullptr;
	if (!asset || asset->indices.empty()) return {};
	meshStreamCounters().blasBuilds.fetch_add(1, std::memory_order_relaxed);
	meshStreamCounters().blasTris.fetch_add(asset->indices.size() / 3, std::memory_order_relaxed);

	// The two layouts ResolveMesh uploads: cooked = interleaved pos3 + normal3 + uv2, loose = one array each.
	std::vector<uint32_t> source;
	std::vector<uint32_t> sectionEnds;   // in triangles
	for (const MeshSection& s : asset->sections) sectionEnds.push_back((s.indexOffset + s.indexCount) / 3);
	const uint32_t* idx  = asset->indices.data();
	const size_t    nIdx = asset->indices.size();
	if (asset->cooked && !asset->interleaved.empty())
	{
		GiBvh bvh = cache.build(meshId, asset->interleaved.data(), asset->vertexCount, 8, idx, nIdx, 4, &source);
		packGiTriangleAttributes(bvh, source, asset->interleaved.data() + 6, asset->vertexCount, 8, idx, nIdx, sectionEnds);
		return bvh;
	}
	if (asset->vertices.empty()) return {};
	const size_t verts = asset->vertices.size() / 3;
	GiBvh bvh = cache.build(meshId, asset->vertices.data(), verts, 3, idx, nIdx, 4, &source);
	packGiTriangleAttributes(bvh, source, asset->uvs.size() >= verts * 2 ? asset->uvs.data() : nullptr, verts, 2,
	                         idx, nIdx, sectionEnds);
	return bvh;
}

void addNewMeshGiBvhs(const ContentManager* cm, const std::vector<UUID>& meshIds, GiBvhRefitCache& cache, GiBlasStore& store)
{
	if (!cm) return;
	std::vector<UUID> fresh;
	for (const UUID& id : meshIds)
		if (!store.find(id) && cm->getStaticMesh(id) && cache.firstBuild(id)) fresh.push_back(id);
	std::vector<GiBvh> built(fresh.size());
	parallel_for(fresh.size(), [&](size_t i)
	{
		GiBvhRefitCache none;   // the caller's belongs to its thread, and has nothing on a first build
		built[i] = buildMeshGiBvh(cm, fresh[i], none);
	}, "GI triangle trees", 1);
	for (size_t i = 0; i < fresh.size(); ++i) store.add(fresh[i], built[i]);
}

void GiSurfaceTable::clear()
{
	*this = GiSurfaceTable{};
}

void GiSurfaceTable::markAllDirty()
{
	for (Tile& t : m_tiles) t.dirty = t.state == Tile::State::Ready;
}

std::vector<uint32_t> GiSurfaceTable::takeDirtyTiles()
{
	std::vector<uint32_t> out;
	for (uint32_t i = 0; i < m_tiles.size(); ++i)
		if (m_tiles[i].dirty) { out.push_back(i); m_tiles[i].dirty = false; }
	return out;
}

void GiSurfaceTable::invalidateTexture(const UUID& textureId)
{
	// Named by path, the asset behind it may be this one: read those again too, it is a handful of tiles.
	for (Tile& t : m_tiles)
		if (t.id == textureId || t.id == UUID{}) t.state = Tile::State::Waiting;
}

bool GiSurfaceTable::loadTile(Tile& t)
{
	const TextureAsset* tex = m_cm->resolveTextureRef(t.id, t.path);
	if (!tex) return false;
	const UUID id       = tex->id;
	const bool released = tex->data.empty();   // a packed game frees them after the upload
	if (released) tex = m_cm->restoreCpuPixels(id);
	std::vector<uint8_t> px;
	const bool ok = tex && buildTextureTile(*tex, t.slice, kTileSize, px);
	if (released) m_cm->releaseCpuPixels(id);
	if (!ok) return false;
	t.pixels = std::move(px);
	return true;
}

void GiSurfaceTable::begin(ContentManager* cm)
{
	HE_PROFILE_SCOPE_N("GiSurfaceTable::begin");
	m_cm = cm;
	m_gpu.assign(1, GiMaterialGpu{});   // entry 0 = plain white: never an empty buffer
	m_runs.clear();
	m_runMean.clear();
	m_materials.clear();
	if (!cm) return;
	if (m_epoch != cm->contentEpoch())   // files came or went: ask again for what was missing
	{
		m_epoch = cm->contentEpoch();
		m_meshMaterial.clear();
		m_sectionAreas.clear();
		for (Tile& t : m_tiles)
			if (t.state == Tile::State::Failed) t.state = Tile::State::Waiting;
	}
	const auto start = std::chrono::steady_clock::now();
	for (size_t i = 0; i < m_tiles.size(); ++i)
	{
		Tile& t = m_tiles[i];
		if (t.state != Tile::State::Waiting) continue;
		t.state = loadTile(t) ? Tile::State::Ready : Tile::State::Failed;
		t.dirty = t.state == Tile::State::Ready;
		if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(4)) break;
	}
	uint32_t cap = std::max<uint32_t>(m_capacity, 16);
	while (cap < m_tiles.size()) cap *= 2;
	m_capacity = cap;
}

int GiSurfaceTable::tileFor(const UUID& id, const std::string& path, uint32_t slice)
{
	if (id == UUID{} && path.empty()) return -1;
	std::string key = id != UUID{} ? std::to_string(id.hi) + ":" + std::to_string(id.lo) : path;
	key += '#';
	key += std::to_string(slice);
	const auto it = m_tileOf.find(key);
	int layer = -1;
	if (it != m_tileOf.end()) layer = it->second;
	else
	{
		if (m_tiles.size() >= kMaxTiles)
		{
			// shortcut: past this many textures the rest reflects grey, evict unused tiles when a scene gets there
			static bool s_logged = false;
			if (!s_logged) HE_LOG_WARN(RHI, "GI reflections: more than %u textures, the rest reflects without its picture", kMaxTiles);
			s_logged = true;
			return -1;
		}
		layer = static_cast<int>(m_tiles.size());
		Tile t;
		t.id = id; t.path = path; t.slice = slice;
		m_tiles.push_back(std::move(t));
		m_tileOf.emplace(std::move(key), layer);
	}
	const Tile& t = m_tiles[static_cast<size_t>(layer)];
	// One waiting for NEW pixels shows the old ones; a layer past the array made this frame waits a frame.
	const bool shown = !t.pixels.empty() && t.state != Tile::State::Failed && static_cast<uint32_t>(layer) < m_capacity;
	return shown ? layer : -1;
}

UUID GiSurfaceTable::meshMaterial(const UUID& meshId)
{
	if (const auto it = m_meshMaterial.find(meshId); it != m_meshMaterial.end()) return it->second;
	const StaticMeshAsset* a = m_cm->getStaticMesh(meshId);
	if (!a) return {};
	UUID id = a->materialId;
	if (id == UUID{} && !a->materialPath.empty())
	{
		const std::string path = a->materialPath;   // the load may move `a`
		id = m_cm->loadAsset(path);
	}
	m_meshMaterial.emplace(meshId, id);
	return id;
}

const std::vector<float>& GiSurfaceTable::sectionAreas(const UUID& meshId)
{
	if (const auto it = m_sectionAreas.find(meshId); it != m_sectionAreas.end()) return it->second;
	static const std::vector<float> s_none;
	const StaticMeshAsset* a = m_cm->getStaticMesh(meshId);
	if (!a) return s_none;
	const bool   cooked = a->cooked && !a->interleaved.empty();
	const float* pos    = cooked ? a->interleaved.data() : a->vertices.data();
	const size_t stride = cooked ? 8 : 3;
	const size_t verts  = cooked ? a->vertexCount : a->vertices.size() / 3;
	auto at = [&](uint32_t i) { return glm::vec3(pos[i * stride], pos[i * stride + 1], pos[i * stride + 2]); };
	std::vector<float> areas;
	for (const MeshSection& s : a->sections)
	{
		float sum = 0.0f;
		for (size_t i = s.indexOffset; i + 2 < std::min<size_t>(size_t(s.indexOffset) + s.indexCount, a->indices.size()); i += 3)
		{
			const uint32_t v0 = a->indices[i], v1 = a->indices[i + 1], v2 = a->indices[i + 2];
			if (v0 < verts && v1 < verts && v2 < verts) sum += glm::length(glm::cross(at(v1) - at(v0), at(v2) - at(v0)));
		}
		areas.push_back(sum);
	}
	return m_sectionAreas.emplace(meshId, std::move(areas)).first->second;
}

glm::vec3 GiSurfaceTable::meanOf(const GiMaterialGpu& m) const
{
	const glm::vec3 add(m.baseAdd);
	if (m.base.w < 0.0f) return add;
	const std::vector<uint8_t>& px = m_tiles[static_cast<size_t>(m.base.w)].pixels;
	if (px.size() < 4) return add;
	const uint8_t* p = px.data() + px.size() - 4;   // the 1x1 level
	auto lin = [](uint8_t b) { const float c = b / 255.0f; return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
	const float v[4] = { lin(p[0]), lin(p[1]), lin(p[2]), p[3] / 255.0f };
	const int   ch   = static_cast<int>(m.baseAdd.w + 0.5f) & 7;
	const glm::vec3 t = ch == 0 ? glm::vec3(v[0], v[1], v[2]) : glm::vec3(v[ch - 1]);
	return t * glm::vec3(m.base) + add;
}

glm::vec3 GiSurfaceTable::meanAlbedo(const RenderObject& obj, int32_t run) const
{
	const auto it = m_runMean.find(run & 0xFFFFFF);
	return (it != m_runMean.end() ? it->second : obj.baseColor) * objectTint(obj);
}

glm::vec3 GiSurfaceTable::groundAlbedo(int32_t material, const GiLandscape* autoLand) const
{
	const glm::vec3 c = autoLand && autoLand->layerCount == kGiLandAuto
	                      ? giAutoLandscapeAlbedo(*autoLand, glm::vec3(0.0f, -1.0e9f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f))   // flat, no snow
	                      : meanOf(m_gpu[static_cast<size_t>(material)]);
	return glm::clamp(c, glm::vec3(0.0f), glm::vec3(1.0f));
}

GiSurfaceTable::Material GiSurfaceTable::resolve(const UUID& materialId, const RenderObject& obj)
{
	Material out;
	const MaterialAsset* ma = materialId != UUID{} ? m_cm->getMaterial(materialId) : nullptr;
	if (!ma) return out;
	out.known = true;

	// The flat answer first: what a pin without a texture shows (constants, live parameters, layer blends).
	RenderObject flat;
	flat.materialAssetId       = materialId;
	flat.paramOverride         = obj.paramOverride;
	flat.landscapeLayerWeights = obj.landscapeLayerWeights;
	const GiInstanceSurface s  = giInstanceSurface(flat, m_cm);
	GiMaterialGpu& g = out.gpu;
	g.baseAdd = glm::vec4(s.albedo, 0.0f);
	g.emisAdd = glm::vec4(s.emissive, 0.0f);
	g.misc.z  = s.metallic;
	g.misc.w  = s.roughness;

	auto textureOf = [&](int32_t slot, uint32_t slice) -> int
	{
		const bool mesh = slot == MatGiTexture::kMesh;
		const auto& ids   = mesh ? ma->textureIds   : ma->graphTextureIds;
		const auto& paths = mesh ? ma->texturePaths : ma->graphTexturePaths;
		const size_t i = mesh ? 0 : static_cast<size_t>(slot);
		return tileFor(i < ids.size() ? ids[i] : UUID{}, i < paths.size() ? paths[i] : std::string{}, slice);
	};
	if (ma->customShaderFragGlsl.empty())
	{
		// Plain material: its first texture times its colour.
		if (const int layer = textureOf(MatGiTexture::kMesh, 0); layer >= 0)
		{
			g.base    = glm::vec4(s.albedo, static_cast<float>(layer));
			g.baseUv  = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
			g.baseAdd = glm::vec4(0.0f);
		}
		return out;
	}
	auto show = [&](const MatGiTexture& t, glm::vec4& mul, glm::vec4& uv, glm::vec4& add)
	{
		glm::vec3 m(t.mul[0], t.mul[1], t.mul[2]);
		const size_t p = t.paramSlot >= 0 ? static_cast<size_t>(t.paramSlot) * 4 : 0;
		const std::vector<float>& params = obj.paramOverride.size() >= p + 3 ? obj.paramOverride : ma->shaderParamData;
		if (t.paramSlot >= 0 && params.size() >= p + 3) m *= glm::vec3(params[p], params[p + 1], params[p + 2]);
		const glm::vec3 a(t.add[0], t.add[1], t.add[2]);
		const int layer = textureOf(t.slot, t.slice);
		if (layer < 0) { add = glm::vec4(glm::max(m * 0.5f + a, glm::vec3(0.0f)), 0.0f); return; }   // not there (yet): mid grey stands in
		mul = glm::vec4(m, static_cast<float>(layer));
		uv  = glm::vec4(t.uv[0], t.uv[1], t.uv[2], t.uv[3]);
		add = glm::vec4(a, static_cast<float>(t.channel + (t.meanOnly ? 8 : 0)));
	};
	if (ma->gi.tex[kMatGiBase].used())     show(ma->gi.tex[kMatGiBase], g.base, g.baseUv, g.baseAdd);
	if (ma->gi.tex[kMatGiEmissive].used()) show(ma->gi.tex[kMatGiEmissive], g.emis, g.emisUv, g.emisAdd);
	if (const MatGiTexture& t = ma->gi.tex[kMatGiMask]; t.used() && ma->gi.maskCutoff > 0.0f)
	{
		glm::vec4 mul(0.0f, 0.0f, 0.0f, -1.0f), add(0.0f);
		show(t, mul, g.maskUv, add);
		if (mul.w >= 0.0f)
		{
			g.mask   = glm::vec4(mul.x, add.x, ma->gi.maskCutoff, mul.w);
			g.misc.x = add.w;
		}
	}
	return out;
}

int32_t GiSurfaceTable::addGround(const UUID& materialId)
{
	Material m;
	if (m_cm) m = resolve(materialId, RenderObject{});
	if (!m.known) m.gpu.baseAdd = glm::vec4(0.3f, 0.32f, 0.26f, 0.0f);
	if (m.gpu.base.w >= 0.0f && m.gpu.baseAdd.w < 8.0f) m.gpu.baseAdd.w += 8.0f;   // the mean, see GiMaterialGpu
	m.gpu.emis = m.gpu.mask = glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
	m_gpu.push_back(m.gpu);
	return static_cast<int32_t>(m_gpu.size()) - 1;
}

int32_t GiSurfaceTable::addObject(const RenderObject& obj, const UUID& meshId, const GiBlasRange& range,
                                  const std::vector<GiLandscape>* landscapes)
{
	if (!m_cm) return 1 << 24;
	auto append = [&](const auto& v) { m_key.append(reinterpret_cast<const char*>(&v), sizeof(v)); };
	m_key.clear();
	append(meshId);   // the UV range is the mesh's
	const bool land = obj.landscapeIndex >= 0;
	if (land) append(obj.landscapeIndex);
	if (obj.sections.empty()) append(obj.materialAssetId);
	else for (const RenderSection& s : obj.sections) append(s.materialAssetId);
	m_key.append(reinterpret_cast<const char*>(obj.paramOverride.data()), obj.paramOverride.size() * sizeof(float));
	if (const auto it = m_runs.find(m_key); it != m_runs.end()) return it->second;
	const std::string key = m_key;

	const int32_t first = static_cast<int32_t>(m_gpu.size());
	auto push = [&](const UUID& slotMaterial, uint32_t endTriangle)
	{
		const UUID id = slotMaterial != UUID{} ? slotMaterial : meshMaterial(meshId);
		Material m;
		if (!obj.paramOverride.empty() || land) m = resolve(id, obj);
		else if (const auto it = m_materials.find(id); it != m_materials.end()) m = it->second;
		else m_materials.emplace(id, m = resolve(id, obj));
		if (!m.known) m.gpu.baseAdd = glm::vec4(obj.baseColor, 0.0f);
		if (land)   // the paint or the pages answer first; this is what stands in for them
		{
			m.gpu.baseAdd = glm::vec4(giInstanceSurface(obj, m_cm, landscapes).albedo / glm::max(objectTint(obj), glm::vec3(1e-4f)), 0.0f);
			m.gpu.base    = glm::vec4(0.0f, 0.0f, 0.0f, -1.0f);
		}
		for (glm::vec4* uv : { &m.gpu.baseUv, &m.gpu.emisUv, &m.gpu.maskUv })   // packed UV -> mesh UV -> texture UV
			*uv = glm::vec4(range.uvExtent * glm::vec2(*uv), range.uvMin * glm::vec2(*uv) + glm::vec2(uv->z, uv->w));
		m.gpu.misc.y = static_cast<float>(endTriangle);
		m_gpu.push_back(m.gpu);
	};
	if (obj.sections.empty()) push(obj.materialAssetId, 0x7FFFFF);
	else
		for (const RenderSection& s : obj.sections)
		{
			if (m_gpu.size() - static_cast<size_t>(first) >= kGiMaxTriangleSlots) break;
			push(s.materialAssetId, (s.indexOffset + s.indexCount) / 3);
		}
	int32_t run = first | (static_cast<int32_t>(m_gpu.size()) - first) << 24;
	for (size_t i = static_cast<size_t>(first); i < m_gpu.size(); ++i)
		if (m_gpu[i].mask.z > 0.0f) run |= INT32_MIN;   // the software traversals ask a hit for holes only then
	m_runs.emplace(key, run);

	const std::vector<float>& areas = sectionAreas(meshId);
	glm::vec3 sum(0.0f);
	float     area = 0.0f;
	for (size_t i = static_cast<size_t>(first); i < m_gpu.size(); ++i)
	{
		const size_t slot = i - static_cast<size_t>(first);
		const float  w    = slot < areas.size() ? areas[slot] : 1.0f;
		sum  += meanOf(m_gpu[i]) * w;
		area += w;
	}
	// Never above 1: the bounce feeds back into the field it is lit by.
	m_runMean[first] = area > 0.0f ? glm::clamp(sum / area, glm::vec3(0.0f), glm::vec3(1.0f)) : meanOf(m_gpu[static_cast<size_t>(first)]);
	return run;
}

} // namespace HE
