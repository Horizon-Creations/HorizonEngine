#include "HorizonRendering/GpuScene.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <Diagnostics/Log.h>
#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>

namespace HE
{
namespace
{
	void rowsOf(const glm::mat4& m, glm::vec4 (&rows)[3])
	{
		for (int r = 0; r < 3; ++r) rows[r] = glm::vec4(m[0][r], m[1][r], m[2][r], m[3][r]);
	}

	// Sorted, merged byte ranges of the touched entries of a table.
	void rangesOf(std::vector<uint32_t>& touched, size_t stride, std::vector<GpuSceneMirror::Range>& out)
	{
		out.clear();
		std::sort(touched.begin(), touched.end());
		touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
		for (const uint32_t i : touched)
		{
			const size_t at = size_t(i) * stride;
			if (!out.empty() && out.back().offset + out.back().bytes == at) out.back().bytes += stride;
			else out.push_back({ at, stride });
		}
		touched.clear();
	}
}

uint32_t GpuSceneMirror::meshIdOf(const HE::UUID& id)
{
	if (id == HE::UUID{}) return 0;
	const auto [it, added] = m_meshIds.try_emplace(id, static_cast<uint32_t>(m_meshIds.size() + 1));
	if (added)
	{
		if (m_meshes.empty()) { m_meshes.emplace_back(); m_meshUuid.emplace_back(); }   // id 0 = none
		m_meshes.emplace_back();
		m_meshUuid.push_back(id);
		m_meshPending.push_back(it->second);
	}
	return it->second;
}

void GpuSceneMirror::resolveMeshes(const MeshLookup& lookup)
{
	size_t keep = 0;
	for (const uint32_t m : m_meshPending)
	{
		GpuMeshEntry e;
		HE::UUID material;
		bool coming = false;
		if (lookup(m_meshUuid[m], e, material, coming))
		{
			e.resident   = 1;
			e.materialId = materialIdOf(material);
			m_meshes[m]  = e;
			m_touchedMeshes.push_back(m);
			if (coming) m_meshMaterialPending.push_back(m);
		}
		else m_meshPending[keep++] = m;
	}
	m_meshPending.resize(keep);
	// shortcut: a mesh whose material never comes (missing file) is asked every frame, one cache lookup; drop it after
	// the ContentManager's failed-load answer if a scene has many.
	keep = 0;
	for (const uint32_t m : m_meshMaterialPending)
	{
		if (!m_meshes[m].resident) continue;   // dropped (sculpt): back in m_meshPending
		GpuMeshEntry e;
		HE::UUID material;
		bool coming = false;
		if (lookup(m_meshUuid[m], e, material, coming) && material != HE::UUID{})
		{
			m_meshes[m].materialId = materialIdOf(material);
			m_touchedMeshes.push_back(m);
		}
		else if (coming) m_meshMaterialPending[keep++] = m;
	}
	m_meshMaterialPending.resize(keep);
	rangesOf(m_touchedMeshes, sizeof(GpuMeshEntry), m_dirty[Meshes]);
}

void GpuSceneMirror::invalidateMesh(const HE::UUID& id)
{
	const auto it = m_meshIds.find(id);
	if (it == m_meshIds.end() || !m_meshes[it->second].resident) return;
	m_meshes[it->second] = GpuMeshEntry{};   // uploaded with the next resolveMeshes(), resident or not
	m_meshPending.push_back(it->second);
	m_touchedMeshes.push_back(it->second);
}

bool GpuSceneMirror::meshesMatch(const MeshLookup& lookup) const
{
	for (size_t m = 1; m < m_meshes.size(); ++m)
	{
		GpuMeshEntry e;
		HE::UUID material;
		bool coming = false;
		const bool known = lookup(m_meshUuid[m], e, material, coming);
		if (known) { e.resident = 1; e.materialId = m_materialIds.count(material) ? m_materialIds.at(material) : 0u; }
		if (known ? m_meshes[m] == e : !m_meshes[m].resident) continue;
		HE_LOG_ERROR(RHI, "GpuScene verify: mesh %zu is %s in the table, %s in the cache (first index %u / %u)", m,
		             m_meshes[m].resident ? "resident" : "missing", known ? "resident" : "missing",
		             m_meshes[m].firstIndex, e.firstIndex);
		return false;
	}
	return true;
}

uint32_t GpuSceneMirror::materialIdOf(const HE::UUID& id)
{
	if (id == HE::UUID{}) return 0;
	const auto [it, added] = m_materialIds.try_emplace(id, static_cast<uint32_t>(m_materialIds.size() + 1));
	if (added)
	{
		if (m_materials.empty()) { m_materials.emplace_back(); m_materialUuid.emplace_back(); }   // id 0 = none
		m_materials.emplace_back();
		m_materialUuid.push_back(id);
	}
	return it->second;
}

uint32_t GpuSceneMirror::textureIdOf(const HE::UUID& id)
{
	if (id == HE::UUID{}) return 0;
	const auto [it, added] = m_textureIds.try_emplace(id, static_cast<uint32_t>(m_textureIds.size() + 1));
	if (added)
	{
		if (m_textureUuid.empty()) m_textureUuid.emplace_back();
		m_textureUuid.push_back(id);
	}
	return it->second;
}

GpuMaterialClass gpuMaterialClass(uint8_t blendMode, float opacity, bool vertexOffset, bool displacement, uint8_t domain)
{
	if (domain != 0 || vertexOffset || displacement) return GpuMaterialClass::Classic;
	if (blendMode == 2 || opacity < 1.0f)             return GpuMaterialClass::Translucent;
	return blendMode == 1 ? GpuMaterialClass::Masked : GpuMaterialClass::Opaque;
}

GpuMaterialEntry GpuSceneMirror::entryOf(const GpuMaterialFacts& f)
{
	GpuMaterialEntry e;
	e.baseColorOpacity = glm::vec4(f.baseColor[0], f.baseColor[1], f.baseColor[2], f.opacity);
	e.metallic  = f.metallic;
	e.roughness = f.roughness;
	e.flags = static_cast<uint32_t>(gpuMaterialClass(f.blendMode, f.opacity, f.vertexOffset, f.displacement, f.domain))
	        | (f.doubleSided ? kMatDoubleSided : 0u) | kMatResident;
	for (size_t t = 0; t < kGpuMaterialTextures; ++t) e.textures[t] = textureIdOf(f.textures[t]);
	const size_t n = f.params ? std::min(f.paramFloats, kGpuParamFloats) : 0;
	if (n) std::copy(f.params, f.params + n, e.params);
	e.paramCount = static_cast<uint32_t>((n + 3) / 4);
	return e;
}

void GpuSceneMirror::resolveMaterials(const MaterialLookup& lookup)
{
	// shortcut: every known material is asked each frame (a compare per material); fine for the hundreds a scene
	// names, replace with ContentManager change events if a scene names tens of thousands.
	std::vector<uint32_t> touched;
	for (size_t m = 1; m < m_materials.size(); ++m)
	{
		GpuMaterialFacts f;
		const GpuMaterialEntry e = lookup(m_materialUuid[m], f) ? entryOf(f) : GpuMaterialEntry{};
		if (e == m_materials[m]) continue;
		m_materials[m] = e;
		touched.push_back(static_cast<uint32_t>(m));
	}
	rangesOf(touched, sizeof(GpuMaterialEntry), m_dirty[Materials]);
}

bool GpuSceneMirror::materialsMatch(const MaterialLookup& lookup)
{
	for (size_t m = 1; m < m_materials.size(); ++m)
	{
		GpuMaterialFacts f;
		const GpuMaterialEntry e = lookup(m_materialUuid[m], f) ? entryOf(f) : GpuMaterialEntry{};
		if (e == m_materials[m]) continue;
		HE_LOG_ERROR(RHI, "GpuScene verify: material %zu differs from its asset (flags %08x / %08x)", m,
		             m_materials[m].flags, e.flags);
		return false;
	}
	return true;
}

GpuSceneMirror::MaterialLookup contentMaterialLookup(::ContentManager& cm)
{
	return [&cm](const HE::UUID& id, GpuMaterialFacts& f) {
		const MaterialAsset* m = cm.getMaterial(id);
		if (!m) return false;
		for (int k = 0; k < 3; ++k) f.baseColor[k] = m->baseColor[k];
		f.opacity      = m->opacity;
		f.metallic     = m->metallic;
		f.roughness    = m->roughness;
		f.blendMode    = m->blendMode;
		f.domain       = m->domain;
		f.doubleSided  = m->doubleSided;
		f.vertexOffset = !m->customShaderVertGlsl.empty();
		f.displacement = !m->customShaderDispGlsl.empty();
		// A texture by its baked id (packed) or the id its path is resident under (loose); not resident = none yet.
		auto texOf = [&cm](const std::vector<HE::UUID>& ids, const std::vector<std::string>& paths, size_t i) {
			const HE::UUID id = i < ids.size() ? ids[i] : HE::UUID{};
			if (id != HE::UUID{}) return cm.isLoaded(id) ? id : HE::UUID{};
			return i < paths.size() && !paths[i].empty() ? cm.idForPath(paths[i]) : HE::UUID{};
		};
		f.textures[0] = texOf(m->textureIds, m->texturePaths, 0);
		for (size_t t = 0; t + 1 < kGpuMaterialTextures; ++t)
			f.textures[t + 1] = texOf(m->graphTextureIds, m->graphTexturePaths, t);
		f.params      = m->shaderParamData.data();
		f.paramFloats = m->shaderParamData.size();
		return true;
	};
}

void contentMeshMaterial(::ContentManager* cm, const HE::UUID& mesh, HE::UUID& material, bool& coming)
{
	const StaticMeshAsset* m = cm ? cm->getStaticMesh(mesh) : nullptr;
	if (!m) return;
	material = m->materialId != HE::UUID{} ? m->materialId : cm->idForPath(m->materialPath);
	if (material != HE::UUID{} && !cm->isLoaded(material)) material = HE::UUID{};
	coming = material == HE::UUID{} && (m->materialId != HE::UUID{} || !m->materialPath.empty());
}

void GpuSceneMirror::writeSlot(uint32_t slot, const RenderObject& o, bool keepPrev)
{
	GpuInstance& g = m_inst[slot];
	const glm::vec4 oldWorld[3] = { g.world[0], g.world[1], g.world[2] };
	rowsOf(o.transform, g.world);
	// The same entity keeps the matrix it had as its previous one; a new one starts at rest.
	if (keepPrev && m_entity[slot] == o.entityId)
	{
		std::memcpy(g.prevWorld, oldWorld, sizeof g.prevWorld);
		// A floating-origin shift: last frame's place in this frame's coordinates (no velocity from the shift itself).
		for (int r = 0; r < 3; ++r) g.prevWorld[r].w -= m_shift[r];
		if (std::memcmp(g.prevWorld, g.world, sizeof g.world) != 0) m_prevPending.push_back(slot);
	}
	else std::memcpy(g.prevWorld, g.world, sizeof g.world);
	m_entity[slot] = o.entityId;
	const bool valid = o.worldBounds.isValid();
	g.boundsMin  = valid ? o.worldBounds.min : glm::vec3(0.0f);
	g.boundsMax  = valid ? o.worldBounds.max : glm::vec3(0.0f);
	g.meshId     = meshIdOf(o.meshAssetId);
	g.materialId = materialIdOf(o.materialAssetId);
	g.flags      = (o.castsShadow ? kInstCastsShadow : 0u) | (o.receivesShadow ? kInstReceivesShadow : 0u)
	             | (valid ? kInstBoundsValid : 0u) | (o.contributesAO ? kInstContributesAO : 0u);
	if (!valid) m_boundsPending.push_back(slot);

	// Params: one fixed-size entry, reused in place while the object keeps having one.
	if (!o.paramOverride.empty())
	{
		if (g.paramIndex < 0)
		{
			if (!m_freeParams.empty()) { g.paramIndex = m_freeParams.back(); m_freeParams.pop_back(); }
			else { g.paramIndex = static_cast<int32_t>(m_params.size() / kGpuParamFloats); m_params.resize(m_params.size() + kGpuParamFloats); }
		}
		float* dst = &m_params[size_t(g.paramIndex) * kGpuParamFloats];
		const size_t n = std::min(o.paramOverride.size(), kGpuParamFloats);
		std::copy(o.paramOverride.begin(), o.paramOverride.begin() + n, dst);
		std::fill(dst + n, dst + kGpuParamFloats, 0.0f);
		m_touchedParams.push_back(static_cast<uint32_t>(g.paramIndex));
	}
	else if (g.paramIndex >= 0) { m_freeParams.push_back(g.paramIndex); g.paramIndex = -1; }

	// Sections: in place when the count is the same, else a new run at the end; the old one is garbage
	// until the next full rebuild (taken once garbage is half the table).
	const size_t count = std::min<size_t>(o.sections.size(), 0xFFFF);
	if (count != g.sectionCount)
	{
		m_sectionGarbage += g.sectionCount;
		g.sectionFirst = count ? static_cast<uint32_t>(m_sections.size()) : 0;
		if (count) m_sections.resize(m_sections.size() + count);
		g.sectionCount = static_cast<uint16_t>(count);
	}
	for (size_t k = 0; k < count; ++k)
	{
		const RenderSection& s = o.sections[k];
		m_sections[g.sectionFirst + k] = { s.indexOffset, s.indexCount, materialIdOf(s.materialAssetId), 0u };
		m_touchedSections.push_back(static_cast<uint32_t>(g.sectionFirst + k));
	}
	m_touchedInst.push_back(slot);

	GpuInstanceExtra& x = m_extra[slot];
	const GpuInstanceExtra was = x;
	x.tint         = o.instanceTint;
	x.layerWeights = o.landscapeLayerWeights;
	x.weightmapId  = textureIdOf(o.weightmapTextureId);
	if (std::memcmp(&was, &x, sizeof x) != 0 || !keepPrev) m_touchedExtra.push_back(slot);
}

void GpuSceneMirror::rebuildAll(const RenderWorld& world)
{
	const uint32_t n = world.meshObjectCount;
	m_inst.assign(n, GpuInstance{});
	m_extra.assign(n, GpuInstanceExtra{});
	m_entity.assign(n, 0u);
	m_params.clear(); m_freeParams.clear();
	m_sections.clear(); m_sectionGarbage = 0;
	m_prevPending.clear(); m_boundsPending.clear();
	// shortcut: a full rebuild (a spawn, a destroy, an asset change) restarts every previous matrix at the
	// current one, so motion vectors of that one frame are zero; key prev by entity when step 7 reads them.
	for (uint32_t i = 0; i < n; ++i) writeSlot(i, world.objects[i], false);
	m_touchedInst.clear(); m_touchedParams.clear(); m_touchedSections.clear(); m_touchedExtra.clear();
	m_dirty[Extras]    = n ? std::vector<Range>{ { 0, m_extra.size() * sizeof(GpuInstanceExtra) } } : std::vector<Range>{};
	m_dirty[Instances] = n ? std::vector<Range>{ { 0, m_inst.size() * sizeof(GpuInstance) } } : std::vector<Range>{};
	m_dirty[Params]    = m_params.empty() ? std::vector<Range>{} : std::vector<Range>{ { 0, m_params.size() * sizeof(float) } };
	m_dirty[Sections]  = m_sections.empty() ? std::vector<Range>{} : std::vector<Range>{ { 0, m_sections.size() * sizeof(GpuSection) } };
}

void GpuSceneMirror::update(const RenderWorld& world)
{
	if (m_built && world.walkSerial == m_serial)
	{
		for (auto& d : m_dirty) d.clear();
		return;
	}
	m_shift  = glm::vec3(world.worldOrigin - m_origin);
	m_origin = world.worldOrigin;
	const bool missedWalk = !m_built || world.walkSerial != m_serial + 1;
	m_serial = world.walkSerial;
	m_built  = true;
	const uint32_t n = world.meshObjectCount;
	{
		bool changed = m_drawSig.size() != n;
		const auto check = [&](uint32_t i) {
			const uint64_t s = drawSignature(world.objects[i]);
			if (m_drawSig[i] != s) { m_drawSig[i] = s; changed = true; }
		};
		if (changed || missedWalk || world.objectsAllDirty)
		{
			m_drawSig.resize(n, 0);
			for (uint32_t i = 0; i < n && i < world.objects.size(); ++i) check(i);
		}
		else
			for (const uint32_t i : world.dirtyObjects) if (i < n) check(i);
		static std::atomic<uint64_t> versions{ 0 };   // unique across mirrors: a new scene's mirror never repeats a kept one
		if (changed) m_drawVersion = ++versions;
	}
	if (missedWalk || world.objectsAllDirty || n > world.objects.size() || m_sectionGarbage * 2 > m_sections.size() + 64)
	{
		rebuildAll(world);
		return;
	}
	// Fewer objects (a destroy): the tail goes, with its param entries and sections. More (a spawn): the new
	// slots are in the dirty list like any rebuilt one.
	for (size_t s = n; s < m_inst.size(); ++s)
	{
		if (m_inst[s].paramIndex >= 0) m_freeParams.push_back(m_inst[s].paramIndex);
		m_sectionGarbage += m_inst[s].sectionCount;
	}
	m_inst.resize(n);
	m_extra.resize(n);
	m_entity.resize(n, 0u);
	const auto gone = [n](uint32_t s) { return s >= n; };
	m_prevPending.erase(std::remove_if(m_prevPending.begin(), m_prevPending.end(), gone), m_prevPending.end());
	m_boundsPending.erase(std::remove_if(m_boundsPending.begin(), m_boundsPending.end(), gone), m_boundsPending.end());
	// Moved last time: the previous matrix catches up with the current one (unless rewritten below).
	std::vector<uint32_t> prev;
	prev.swap(m_prevPending);
	for (const uint32_t s : prev)
	{
		std::memcpy(m_inst[s].prevWorld, m_inst[s].world, sizeof m_inst[s].world);
		m_touchedInst.push_back(s);
	}
	for (const uint32_t s : world.dirtyObjects) writeSlot(s, world.objects[s], true);
	// Bounds a backend refined after the walk (a mesh that became resident).
	std::vector<uint32_t> pending;
	pending.swap(m_boundsPending);
	for (const uint32_t s : pending)
	{
		const HE::AABB& b = world.objects[s].worldBounds;
		if (!b.isValid()) { m_boundsPending.push_back(s); continue; }
		m_inst[s].boundsMin = b.min;
		m_inst[s].boundsMax = b.max;
		m_inst[s].flags |= kInstBoundsValid;
		m_touchedInst.push_back(s);
	}
	rangesOf(m_touchedInst, sizeof(GpuInstance), m_dirty[Instances]);
	rangesOf(m_touchedParams, kGpuParamFloats * sizeof(float), m_dirty[Params]);
	rangesOf(m_touchedSections, sizeof(GpuSection), m_dirty[Sections]);
	rangesOf(m_touchedExtra, sizeof(GpuInstanceExtra), m_dirty[Extras]);
}

bool GpuSceneMirror::matchesRebuild(const RenderWorld& world) const
{
	GpuSceneMirror fresh;
	fresh.m_meshIds     = m_meshIds;       // the same dense ids for the same assets
	fresh.m_materialIds = m_materialIds;
	fresh.m_textureIds  = m_textureIds;
	fresh.rebuildAll(world);
	if (fresh.m_inst.size() != m_inst.size())
	{
		HE_LOG_ERROR(RHI, "GpuScene verify: %zu instances kept, %zu rebuilt", m_inst.size(), fresh.m_inst.size());
		return false;
	}
	for (size_t i = 0; i < m_inst.size(); ++i)
	{
		const GpuInstance& a = m_inst[i];
		const GpuInstance& b = fresh.m_inst[i];
		const char* field = nullptr;
		if (std::memcmp(a.world, b.world, sizeof a.world) != 0) field = "world";
		else if (a.meshId != b.meshId || a.materialId != b.materialId || a.flags != b.flags) field = "ids/flags";
		else if ((b.flags & kInstBoundsValid) && (a.boundsMin != b.boundsMin || a.boundsMax != b.boundsMax)) field = "bounds";
		else if ((a.paramIndex < 0) != (b.paramIndex < 0)) field = "has params";
		else if (a.paramIndex >= 0 && std::memcmp(&m_params[size_t(a.paramIndex) * kGpuParamFloats],
		                                          &fresh.m_params[size_t(b.paramIndex) * kGpuParamFloats],
		                                          kGpuParamFloats * sizeof(float)) != 0) field = "params";
		else if (a.sectionCount != b.sectionCount) field = "section count";
		else if (std::memcmp(&m_extra[i], &fresh.m_extra[i], sizeof(GpuInstanceExtra)) != 0) field = "extras";
		else
			for (uint32_t k = 0; k < a.sectionCount && !field; ++k)
				if (std::memcmp(&m_sections[a.sectionFirst + k], &fresh.m_sections[b.sectionFirst + k], sizeof(GpuSection)) != 0)
					field = "sections";
		if (field)
		{
			HE_LOG_ERROR(RHI, "GpuScene verify: instance %zu differs in %s", i, field);
			return false;
		}
	}
	return true;
}

const void* GpuSceneMirror::data(Table t) const
{
	switch (t)
	{
	case Instances: return m_inst.data();
	case Params:    return m_params.data();
	case Sections:  return m_sections.data();
	case Extras:    return m_extra.data();
	case Meshes:    return m_meshes.data();
	case Materials: return m_materials.data();
	default:        return nullptr;
	}
}

size_t GpuSceneMirror::bytes(Table t) const
{
	switch (t)
	{
	case Instances: return m_inst.size() * sizeof(GpuInstance);
	case Params:    return m_params.size() * sizeof(float);
	case Sections:  return m_sections.size() * sizeof(GpuSection);
	case Extras:    return m_extra.size() * sizeof(GpuInstanceExtra);
	case Meshes:    return m_meshes.size() * sizeof(GpuMeshEntry);
	case Materials: return m_materials.size() * sizeof(GpuMaterialEntry);
	default:        return 0;
	}
}

size_t GpuSceneMirror::uploadBytes() const
{
	size_t sum = 0;
	for (const auto& t : m_dirty)
		for (const Range& r : t) sum += r.bytes;
	return sum;
}

bool GpuSceneMirror::bindlessDrawIds(const HE::UUID& material, const HE::UUID& mesh, uint32_t ids[2]) const
{
	const auto& mats = materials();
	const auto& ms   = meshes();
	const uint32_t meshId  = meshIdFind(mesh);
	const uint32_t meshMat = meshId < ms.size() ? ms[meshId].materialId : 0u;
	const uint32_t mat     = material != HE::UUID{} ? materialIdFind(material) : meshMat;
	if (mat == 0 || mat >= mats.size()) return false;
	const uint32_t f = mats[mat].flags;
	const auto cls = static_cast<GpuMaterialClass>(f & kMatClassMask);
	if (!(f & kMatResident) || (cls != GpuMaterialClass::Opaque && cls != GpuMaterialClass::Masked)) return false;
	ids[0] = mat;
	ids[1] = meshMat;
	return true;
}
uint64_t drawSignature(const RenderObject& o)
{
	uint64_t h = 1469598103934665603ull;
	const auto mix = [&h](const void* p, size_t n) {   // eight bytes a step: 30 000 objects every shift
		const unsigned char* b = static_cast<const unsigned char*>(p);
		for (; n >= 8; n -= 8, b += 8) { uint64_t w; std::memcpy(&w, b, 8); h = (h ^ w) * 1099511628211ull; h ^= h >> 29; }
		uint64_t w = 0;
		std::memcpy(&w, b, n);
		h = (h ^ w ^ (uint64_t(n) << 56)) * 1099511628211ull; h ^= h >> 29;
	};
	const auto put = [&mix](const auto& v) { mix(&v, sizeof v); };
	put(o.meshAssetId); put(o.materialAssetId); put(o.entityId); put(o.lod);
	put(o.baseColor); put(o.metallic); put(o.roughness); put(o.opacity); put(o.instanceTint);
	put(o.castsShadow); put(o.contributesAO); put(o.maskedShadow); put(o.receivesShadow);
	put(o.weightmapTextureId); put(o.landscapeLayerWeights); put(o.landscapeIndex); put(o.instanceBlock);
	for (const RenderSection& s : o.sections) { put(s.indexOffset); put(s.indexCount); put(s.materialAssetId); }
	put(o.sections.size());
	if (!o.paramOverride.empty()) mix(o.paramOverride.data(), o.paramOverride.size() * sizeof(float));
	put(o.paramOverride.size());
	return h;
}


}
