#include "HorizonRendering/ClusterArena.h"
#include "ContentManager/Assets.h"
#include "ContentManager/ClusterMesh.h"
#include "Diagnostics/Logger.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace HE
{

namespace
{
	// The DAG's clusters into the arena. `local`: indices relative to the mesh's own first vertex (ensureSkinned,
	// ensureOwnVertices); `unbounded`: culling spheres unbounded (a skinned mesh's bind pose says nothing about its pose).
	void appendDag(ClusterArena& a, ClusterArena::Mesh& m, const ClusterMesh& dag, bool local, bool unbounded)
	{
		auto& verts = a.verts; auto& indices = a.indices; auto& records = a.records;
		const uint32_t vertFirst = static_cast<uint32_t>(verts.size() / 8);
		m.clusterFirst = static_cast<uint32_t>(records.size() / ClusterArena::kRecordBytes);
		m.clusterCount = static_cast<uint32_t>(dag.clusters.size());
		for (const ClusterMesh::Cluster& c : dag.clusters)
		{
			if (m.sectionClusters.size() <= c.section) m.sectionClusters.resize(c.section + 1, 0);
			++m.sectionClusters[c.section];
			const uint32_t base = static_cast<uint32_t>(verts.size() / 8) - (local ? vertFirst : 0u);
			for (uint32_t v = 0; v < c.vertexCount; ++v)
			{
				float p[3], n[3], uv[2];
				dag.vertex(c, v, p, n, uv);
				verts.insert(verts.end(), { p[0], p[1], p[2], n[0], n[1], n[2], uv[0], uv[1] });
			}
			const uint32_t firstIndex = static_cast<uint32_t>(indices.size());
			for (uint32_t t = 0; t < c.triangleCount; ++t)
			{
				uint32_t tri[3];
				dag.triangle(c, t, tri);
				for (uint32_t k : tri) indices.push_back(base + k);
			}
			const ClusterMesh::Group& self = dag.groups[c.group];
			const ClusterMesh::Group* parent = c.refined >= 0 ? &dag.groups[c.refined] : nullptr;
			float rec[20] = { c.center[0], c.center[1], c.center[2], unbounded ? 1e30f : c.radius,
			                  self.center[0], self.center[1], self.center[2], self.radius,
			                  parent ? parent->center[0] : 0.0f, parent ? parent->center[1] : 0.0f,
			                  parent ? parent->center[2] : 0.0f, parent ? parent->radius : -1.0f,
			                  self.error, parent ? parent->error : 0.0f };
			uint32_t u[6] = { firstIndex, c.triangleCount, c.section, 0, 0, 0 };
			std::memcpy(rec + 14, u, sizeof(u));
			static_assert(sizeof(rec) == ClusterArena::kRecordBytes, "HeCluster");
			const uint8_t* b = reinterpret_cast<const uint8_t*>(rec);
			records.insert(records.end(), b, b + sizeof(rec));
		}
		// Each section's source triangles (the clusters that simplify nothing, refined < 0) once more as one run: a backend that cannot draw a
		// cut this frame (a full index pool) draws the section whole from it.
		m.lod0First.assign(m.sectionClusters.size(), 0);
		m.lod0Count.assign(m.sectionClusters.size(), 0);
		for (uint32_t s = 0; s < m.sectionClusters.size(); ++s)
		{
			m.lod0First[s] = static_cast<uint32_t>(indices.size());
			for (uint32_t k = 0; k < m.clusterCount; ++k)
			{
				const ClusterMesh::Cluster& c = dag.clusters[k];
				if (c.section != s || c.refined >= 0) continue;
				uint32_t first, tris;
				std::memcpy(&first, records.data() + size_t(m.clusterFirst + k) * ClusterArena::kRecordBytes + 14 * 4, 4);
				std::memcpy(&tris, records.data() + size_t(m.clusterFirst + k) * ClusterArena::kRecordBytes + 15 * 4, 4);
				for (uint32_t j = 0; j < tris * 3; ++j) indices.push_back(indices[first + j]);
			}
			m.lod0Count[s] = static_cast<uint32_t>(indices.size()) - m.lod0First[s];
		}
	}
}

namespace
{
	// Every DAG vertex is one of the mesh's own (the simplifier keeps source vertices): its indices point at the source
	// vertices, so the clusters draw from the mesh's own vertex buffer (or a character's posed copy of it) and need no
	// vertices of their own. False when a vertex finds no source.
	bool appendOnOwnVertices(ClusterArena& a, ClusterArena::Mesh& m, const ClusterMesh& dag, const std::string& name,
	                         const std::vector<float>& pos, const std::vector<float>& nrm, const std::vector<float>& uv, bool unbounded)
	{
		const size_t n = pos.size() / 3;
		const std::vector<uint32_t> src = clusterVertexSources(dag, pos.data(), nrm.size() >= n * 3 ? nrm.data() : nullptr,
		                                                       uv.size() >= n * 2 ? uv.data() : nullptr, n);
		if (std::find(src.begin(), src.end(), ~0u) != src.end())
		{
			HE_LOG_WARN(RHI, "cluster DAG of '%s': a vertex finds no source vertex, drawn whole", name.c_str());
			return false;
		}
		const size_t firstIndex = a.indices.size(), vertsBefore = a.verts.size();
		appendDag(a, m, dag, /*local=*/true, unbounded);
		for (size_t i = firstIndex; i < a.indices.size(); ++i) a.indices[i] = src[a.indices[i]];
		a.verts.resize(vertsBefore);
		m.sourceVertices = static_cast<uint32_t>(n);
		a.dirty = true;
		HE_LOG_INFO(RHI, "cluster DAG of '%s': %u clusters over its %zu vertices", name.c_str(), m.clusterCount, n);
		return true;
	}
}

const ClusterArena::Mesh* ClusterArena::ensureSkinned(const UUID& id, const SkeletalMeshAsset* asset)
{
	if (auto it = meshes.find(id); it != meshes.end()) return it->second.clusterCount ? &it->second : nullptr;
	Mesh& m = meshes[id];
	ClusterMesh dag;
	if (!asset || asset->clusters.empty() || !decodeClusterMesh(asset->clusters, dag) || dag.clusters.empty()) return nullptr;
	const size_t n = asset->vertices.size() / 3;
	if (asset->boneIDs.size() < n * 4 || asset->boneWeights.size() < n * 4) return nullptr;
	if (!appendOnOwnVertices(*this, m, dag, asset->name, asset->vertices, asset->normals, asset->uvs, /*unbounded=*/true))
	{
		m = Mesh{};
		return nullptr;
	}
	return &m;
}

const ClusterArena::Mesh* ClusterArena::ensureOwnVertices(const UUID& id, const StaticMeshAsset* asset)
{
	if (auto it = meshes.find(id); it != meshes.end()) return it->second.clusterCount ? &it->second : nullptr;
	Mesh& m = meshes[id];
	ClusterMesh dag;
	if (!asset || asset->clusters.empty() || !decodeClusterMesh(asset->clusters, dag) || dag.clusters.empty()) return nullptr;
	if (!appendOnOwnVertices(*this, m, dag, asset->name, asset->vertices, asset->normals, asset->uvs, /*unbounded=*/false))
	{
		m = Mesh{};
		return nullptr;
	}
	return &m;
}

const ClusterArena::Mesh* ClusterArena::ensure(const UUID& id, const StaticMeshAsset* asset)
{
	if (auto it = meshes.find(id); it != meshes.end()) return it->second.clusterCount ? &it->second : nullptr;
	Mesh& m = meshes[id];
	ClusterMesh dag;
	if (!asset || asset->clusters.empty() || !decodeClusterMesh(asset->clusters, dag) || dag.clusters.empty()) return nullptr;
	appendDag(*this, m, dag, /*local=*/false, /*unbounded=*/false);
	dirty = true;
	HE_LOG_INFO(RHI, "cluster DAG of '%s': %u clusters, %u groups (arena %zu vertices)", asset->name.c_str(), m.clusterCount,
	            static_cast<uint32_t>(dag.groups.size()), verts.size() / 8);
	return &m;
}

void ClusterTables::build(const std::vector<uint32_t>& bucketOf, uint32_t buckets,
                          const std::function<const ClusterArena::Mesh*(uint32_t)>& meshOf, size_t listEntries)
{
	slotBase.assign(buckets, ~0u);
	slotCount.assign(buckets, 0);
	slotCap.clear();
	work.clear();
	slots = 0;
	std::vector<const ClusterArena::Mesh*> mesh(buckets, nullptr);
	for (uint32_t b = 0; b < buckets; ++b)
	{
		mesh[b] = meshOf(b);
		if (!mesh[b]) continue;
		slotBase[b] = slots;
		slotCount[b] = static_cast<uint32_t>(mesh[b]->sectionClusters.size());
		slots += slotCount[b];
	}
	slotCap.assign(slots, 0);
	for (uint32_t i = 0; i < bucketOf.size(); ++i)
	{
		const uint32_t b = bucketOf[i];
		if (b >= buckets || !mesh[b]) continue;
		work.push_back({ i, mesh[b]->clusterFirst, mesh[b]->clusterCount, slotBase[b] });
		for (size_t k = 0; k < mesh[b]->sectionClusters.size(); ++k) slotCap[slotBase[b] + k] += mesh[b]->sectionClusters[k];
	}
	size_t need = 0;
	for (uint32_t c : slotCap) need += c;
	if (need > listEntries)
		for (uint32_t& c : slotCap) c = std::max<uint32_t>(1, static_cast<uint32_t>(uint64_t(c) * listEntries / need));
	slotStart.assign(slots, 0);
	listTotal = 0;
	for (uint32_t k = 0; k < slots; ++k) { slotStart[k] = static_cast<uint32_t>(listTotal); listTotal += slotCap[k]; }
}

size_t clusterListEntries()
{
	static const size_t n = [] { const char* e = std::getenv("HE_CLUSTER_LIST_ENTRIES");
	                             return e && std::atoll(e) > 0 ? size_t(std::atoll(e)) : size_t(1) << 20; }();
	return n;
}

float clusterShadowTexels()
{
	static const float t = [] { const char* e = std::getenv("HE_CLUSTER_SHADOW_TEXELS");
	                            return e && std::atof(e) > 0.0 ? float(std::atof(e)) : 0.125f; }();
	return t;
}

float cascadeTexelsPerUnit(const glm::mat4& vp, int res)
{
	// clip x = dot(row 0, p) + w; the map spans clip x -1..1 over `res` texels.
	return 0.5f * static_cast<float>(res) * glm::length(glm::vec3(vp[0][0], vp[1][0], vp[2][0]));
}

}
