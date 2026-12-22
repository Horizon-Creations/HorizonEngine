#include <HorizonRendering/GiMirrorObjects.h>

#include <HorizonRendering/CommandBuffer.h>
#include <HorizonRendering/RenderPass.h>
#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/RenderWorld.h>

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <Diagnostics/Log.h>
#include <Diagnostics/Profiler.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <numeric>

namespace HE
{
const GiMirrorObjects::Figure& GiMirrorObjects::figure(const UUID& skeletalMesh, ContentManager& cm, bool fine)
{
	const uint32_t weightSteps = fine ? kWeightSteps : 1;
	Figure& f = m_figures[fine][skeletalMesh];
	const SkeletalMeshAsset* a = cm.getSkeletalMesh(skeletalMesh);
	if (!a) { f = {}; return f; }   // still loading, or gone
	if (f.source == a->vertices.data() && f.size == a->vertices.size()) return f;
	f        = {};
	f.source = a->vertices.data();
	f.size   = a->vertices.size();
	const size_t verts = a->vertices.size() / 3;
	if (verts == 0 || a->boneIDs.size() != verts * 4 || a->boneWeights.size() != verts * 4) return f;

	HE_PROFILE_SCOPE_N("GiMirrorObjects::figure");

	// A vertex's weights in steps of 1 / weightSteps, by largest remainder: they still sum to one. Equal ones = a piece.
	std::map<Bones, uint32_t> pieceOf;
	std::vector<uint32_t>     piece(verts);
	for (size_t v = 0; v < verts; ++v)
	{
		const float*    w    = &a->boneWeights[v * 4];
		const uint32_t* id   = &a->boneIDs[v * 4];
		const float     sum  = std::max(w[0] + w[1] + w[2] + w[3], 1e-6f);
		float           left[4];
		uint32_t        n[4] = {};
		for (int k = 0; k < 4; ++k) left[k] = w[k] / sum * static_cast<float>(weightSteps);
		for (uint32_t step = 0; step < weightSteps; ++step)
		{
			const auto k = std::max_element(left, left + 4) - left;
			++n[k];
			left[k] -= 1.0f;
		}
		Bones b;
		for (int k = 0; k < 4; ++k) if (n[k]) b.emplace_back(id[k], n[k]);
		std::sort(b.begin(), b.end());
		piece[v] = pieceOf.try_emplace(std::move(b), static_cast<uint32_t>(pieceOf.size())).first->second;
	}
	const std::vector<MeshSection> sections = meshSectionsOf(*a);
	// A triangle between pieces goes to each of them: they overlap, but no gap opens when the joint bends.
	std::vector<std::vector<std::vector<uint32_t>>> indicesOf(pieceOf.size());   // piece -> section -> indices
	for (size_t s = 0; s < sections.size(); ++s)
		for (size_t i = sections[s].indexOffset, end = i + sections[s].indexCount; i + 2 < end && i + 2 < a->indices.size(); i += 3)
		{
			const uint32_t* t = &a->indices[i];
			if (std::max({ t[0], t[1], t[2] }) >= verts) continue;
			const uint32_t b[3] = { piece[t[0]], piece[t[1]], piece[t[2]] };
			for (int k = 0; k < 3; ++k)
			{
				if ((k > 0 && b[k] == b[0]) || (k > 1 && b[k] == b[1])) continue;
				auto& lists = indicesOf[b[k]];
				lists.resize(sections.size());
				lists[s].insert(lists[s].end(), t, t + 3);
			}
		}

	const std::string materialPath = a->materialPath;
	f.material = a->materialId;
	f.slots    = sections.size();
	std::vector<std::pair<Piece, StaticMeshAsset>> cut;   // `a` dies with the first mesh that is registered
	for (const auto& [bones, index] : pieceOf)
	{
		const auto& lists = indicesOf[index];
		if (lists.empty()) continue;   // vertices of no triangle
		auto& [p, m] = cut.emplace_back();
		p.bones        = bones;
		m.type         = AssetType::StaticMesh;
		m.name         = "GI figure piece";   // no material: a backend would upload its texture once per piece
		std::unordered_map<uint32_t, uint32_t> remap;
		for (size_t s = 0; s < lists.size(); ++s)
		{
			if (lists[s].empty()) continue;   // most pieces have one of the mesh's materials
			MeshSection sec;
			sec.indexOffset = static_cast<uint32_t>(m.indices.size());
			sec.indexCount  = static_cast<uint32_t>(lists[s].size());
			for (const uint32_t v : lists[s])
			{
				const auto [it, fresh] = remap.try_emplace(v, static_cast<uint32_t>(remap.size()));
				m.indices.push_back(it->second);
				if (!fresh) continue;
				m.vertices.insert(m.vertices.end(), &a->vertices[size_t(v) * 3], &a->vertices[size_t(v) * 3] + 3);
				if (a->normals.size() == verts * 3) m.normals.insert(m.normals.end(), &a->normals[size_t(v) * 3], &a->normals[size_t(v) * 3] + 3);
				if (a->uvs.size()     == verts * 2) m.uvs.insert(m.uvs.end(), &a->uvs[size_t(v) * 2], &a->uvs[size_t(v) * 2] + 2);
			}
			p.sections.push_back({ s, sec.indexOffset, sec.indexCount });
			m.sections.push_back(std::move(sec));
		}
	}
	for (auto& [p, m] : cut)
	{
		p.mesh = cm.registerStaticMesh(std::move(m));
		f.pieces.push_back(std::move(p));
	}
	if (f.material == UUID{} && !materialPath.empty()) f.material = cm.loadAsset(materialPath);
	HE_LOG_INFO(RHI, "GI figure cut into %zu pieces (weights in steps of 1/%u)", f.pieces.size(), weightSteps);
	return f;
}

void GiMirrorObjects::collectPlants(const RenderWorld& rw)
{
	const glm::vec3 cam = rw.camera.position;
	// They stand still: chosen anew when the camera has moved on, and now and then for what was planted or cut.
	if (m_plantsAge >= 0 && ++m_plantsAge < 16 && glm::distance(cam, m_plantsAt) < 2.0f) return;
	m_plantsAge = 0;
	m_plantsAt  = cam;
	m_plants.clear();

	struct Pick { float d2; uint32_t object; glm::mat4 transform; };
	std::vector<Pick> picks;
	auto consider = [&](uint32_t object, const glm::mat4& m)
	{
		const glm::vec3 d  = glm::vec3(m[3]) - cam;
		const float     d2 = glm::dot(d, d);
		if (d2 <= kPlantRange * kPlantRange) picks.push_back({ d2, object, m });
	};
	for (size_t i = 0; i < rw.objects.size(); ++i)
	{
		const RenderObject& o = rw.objects[i];
		if (o.opacity * o.instanceTint.a < RenderSorter::kOpaqueOpacityThreshold) continue;
		if (o.isCluster())
		{
			if (o.worldBounds.isValid()
			    && glm::distance(glm::clamp(cam, o.worldBounds.min, o.worldBounds.max), cam) > kPlantRange) continue;
			rw.instanceRun(o).forEach([&](const glm::mat4& m) { consider(static_cast<uint32_t>(i), m); });
		}
		// Neither shadow nor occlusion = a particle, an icon, a label: no thing of the scene.
		else if (!o.castsShadow && o.contributesAO && o.worldBounds.isValid() && glm::length(o.worldBounds.extents()) <= kPlantSize)
			consider(static_cast<uint32_t>(i), o.transform);
	}
	if (picks.size() > kMaxPlants)
	{
		std::nth_element(picks.begin(), picks.begin() + kMaxPlants, picks.end(), [](const Pick& a, const Pick& b) { return a.d2 < b.d2; });
		picks.resize(kMaxPlants);
	}
	m_plants.reserve(picks.size());
	for (const Pick& p : picks)
		m_plants.emplace_back(rw.objects[p.object]).transform = p.transform;
}

void GiMirrorObjects::collect(const RenderWorld& rw, ContentManager* cm, bool gi, bool mirrors)
{
	static const bool on = [] { const char* v = std::getenv("HE_GI_MIRROR_EXTRAS"); return !(v && v[0] == '0'); }();
	std::vector<RenderObject>& figures = m_figureWorld.objects;
	figures.clear();
	m_figureOrder.clear();
	if (!on || !cm || !mirrors) { m_plants.clear(); m_plantsAge = -1; }
	if (!on || !cm) return;
	auto add = [&](const SkinnedRenderObject& s, bool casting)
	{
		if ((gi && s.castsShadow) != casting) return;
		const float distance = glm::distance(glm::vec3(s.transform[3]), rw.camera.position);
		if (distance > kFigureRange) return;
		const bool    fine = gi && distance <= kFineRange;   // in a mirror alone the joints are not seen
		const Figure& f    = figure(s.meshAssetId, *cm, fine);
		RenderObject  base = s;
		base.castsShadow   = casting;
		base.sections.clear();
		if (base.materialAssetId == UUID{}) base.materialAssetId = f.material;   // a piece has none of its own
		for (const Piece& p : f.pieces)
		{
			RenderObject& o = figures.emplace_back(base);
			o.meshAssetId = p.mesh;
			// A bone without a matrix rests, as in the skinned draws (a character without an animator has one matrix).
			glm::mat4 skin(0.0f);
			for (const auto& [bone, steps] : p.bones)
				skin += (bone < s.boneMatrices.size() ? s.boneMatrices[bone] : glm::mat4(1.0f)) * (static_cast<float>(steps) / (fine ? kWeightSteps : 1));
			o.transform = s.transform * skin;
			if (s.sections.size() != f.slots) continue;   // one material for all of it
			for (const Section& at : p.sections)
			{
				RenderSection sec = s.sections[at.slot];
				if (sec.materialAssetId == UUID{}) sec.materialAssetId = f.material;
				sec.indexOffset = at.indexOffset;
				sec.indexCount  = at.indexCount;
				if (p.sections.size() > 1) { o.sections.push_back(sec); continue; }
				// The usual piece: one material, so it needs no table.
				if (sec.materialAssetId != o.materialAssetId) o.paramOverride.clear();   // as GeometryPass does
				o.materialAssetId = sec.materialAssetId;
				o.baseColor       = sec.baseColor;
				o.metallic        = sec.metallic;
				o.roughness       = sec.roughness;
				o.opacity         = sec.opacity;
			}
		}
	};
	for (const SkinnedRenderObject& s : rw.skinnedObjects) add(s, true);
	for (const SkinnedRenderObject& s : rw.skinnedObjects) add(s, false);
	if (mirrors) collectPlants(rw);
	if (!gi) return;
	m_figureOrder.resize(figures.size());
	std::iota(m_figureOrder.begin(), m_figureOrder.end(), 0u);
	std::stable_sort(m_figureOrder.begin(), m_figureOrder.end(),
	                 [&](uint32_t a, uint32_t b)
	                 {
	                     const UUID &x = figures[a].meshAssetId, &y = figures[b].meshAssetId;
	                     return x.hi != y.hi ? x.hi < y.hi : x.lo < y.lo;
	                 });
}

void GiMirrorObjects::recordFigures(CommandBuffer& out) const
{
	GeometryPass().execute(m_figureWorld, m_figureOrder, out);
}
} // namespace HE
