#include <HorizonRendering/GiMirrorObjects.h>

#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/RenderWorld.h>

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>

#include <algorithm>
#include <cstdlib>
#include <map>

namespace HE
{
const GiMirrorObjects::Figure& GiMirrorObjects::figure(const UUID& skeletalMesh, ContentManager& cm)
{
	Figure& f = m_figures[skeletalMesh];
	const SkeletalMeshAsset* a = cm.getSkeletalMesh(skeletalMesh);
	if (!a) { f = {}; return f; }   // still loading, or gone
	if (f.source == a->vertices.data() && f.size == a->vertices.size()) return f;
	f        = {};
	f.source = a->vertices.data();
	f.size   = a->vertices.size();
	const size_t verts = a->vertices.size() / 3;
	if (verts == 0 || a->boneIDs.size() != verts * 4 || a->boneWeights.size() != verts * 4) return f;

	auto boneOf = [&](uint32_t v)
	{
		const float* w = &a->boneWeights[size_t(v) * 4];
		return a->boneIDs[size_t(v) * 4 + static_cast<size_t>(std::max_element(w, w + 4) - w)];
	};
	const std::vector<MeshSection> sections = meshSectionsOf(*a);
	// A triangle across a joint goes to every bone it touches: overlapping pieces, but no gap when the joint bends.
	std::map<uint32_t, std::vector<std::vector<uint32_t>>> indicesOf;   // bone -> section -> indices
	for (size_t s = 0; s < sections.size(); ++s)
		for (size_t i = sections[s].indexOffset, end = i + sections[s].indexCount; i + 2 < end && i + 2 < a->indices.size(); i += 3)
		{
			const uint32_t* t = &a->indices[i];
			if (std::max({ t[0], t[1], t[2] }) >= verts) continue;
			const uint32_t b[3] = { boneOf(t[0]), boneOf(t[1]), boneOf(t[2]) };
			for (int k = 0; k < 3; ++k)
			{
				if ((k > 0 && b[k] == b[0]) || (k > 1 && b[k] == b[1])) continue;
				auto& lists = indicesOf[b[k]];
				lists.resize(sections.size());
				lists[s].insert(lists[s].end(), t, t + 3);
			}
		}

	std::vector<std::pair<Piece, StaticMeshAsset>> cut;   // `a` dies with the first mesh that is registered
	for (const auto& [bone, lists] : indicesOf)
	{
		auto& [p, m] = cut.emplace_back();
		p.bone         = bone;
		m.type         = AssetType::StaticMesh;
		m.name         = "GI figure piece";
		m.materialPath = a->materialPath;
		m.materialId   = a->materialId;
		std::unordered_map<uint32_t, uint32_t> remap;
		for (size_t s = 0; s < lists.size(); ++s)
		{
			MeshSection sec = sections[s];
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
			RenderSection r;
			r.indexOffset = sec.indexOffset;
			r.indexCount  = sec.indexCount;
			p.ranges.push_back(r);
			m.sections.push_back(std::move(sec));
		}
	}
	for (auto& [p, m] : cut)
	{
		p.mesh = cm.registerStaticMesh(std::move(m));
		f.pieces.push_back(std::move(p));
	}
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
	{
		RenderObject& o = m_plants.emplace_back(rw.objects[p.object]);
		o.transform     = p.transform;
		o.instanceBlock = -1;
	}
}

void GiMirrorObjects::collect(const RenderWorld& rw, ContentManager* cm)
{
	static const bool on = [] { const char* v = std::getenv("HE_GI_MIRROR_EXTRAS"); return !(v && v[0] == '0'); }();
	m_all.clear();
	if (!on || !cm) return;
	collectPlants(rw);
	m_all = m_plants;
	for (const SkinnedRenderObject& s : rw.skinnedObjects)
	{
		if (glm::distance(glm::vec3(s.transform[3]), rw.camera.position) > kFigureRange) continue;
		for (const Piece& p : figure(s.meshAssetId, *cm).pieces)
		{
			if (p.bone >= s.boneMatrices.size()) continue;
			RenderObject& o = m_all.emplace_back(static_cast<const RenderObject&>(s));
			o.meshAssetId = p.mesh;
			o.transform   = s.transform * s.boneMatrices[p.bone];
			if (o.sections.size() != p.ranges.size()) o.sections.clear();
			for (size_t k = 0; k < o.sections.size(); ++k)
			{
				o.sections[k].indexOffset = p.ranges[k].indexOffset;
				o.sections[k].indexCount  = p.ranges[k].indexCount;
			}
		}
	}
}
} // namespace HE
