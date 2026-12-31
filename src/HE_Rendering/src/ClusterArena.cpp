#include "HorizonRendering/ClusterArena.h"
#include <JobSystem/JobSystem.h>
#include <mutex>
#include "ContentManager/Assets.h"
#include "ContentManager/ClusterMesh.h"
#include "Diagnostics/Logger.h"
#include <Diagnostics/Profiler.h>
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace HE
{

namespace
{
	// The DAG's clusters into the arena. `local`: indices relative to the mesh's own first vertex (ensureSkinned); `unbounded`: culling spheres unbounded (a skinned mesh's bind pose says nothing about its pose).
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
			uint32_t u[6] = { firstIndex, c.triangleCount, c.section, 0, 0, static_cast<uint32_t>(std::max(self.depth, 0)) };   // last: DAG level
			std::memcpy(rec + 14, u, sizeof(u));
			static_assert(sizeof(rec) == ClusterArena::kRecordBytes, "HeCluster");
			const uint8_t* b = reinterpret_cast<const uint8_t*>(rec);
			records.insert(records.end(), b, b + sizeof(rec));
		}
		a.appendNodes(m);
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
		m.sourceIndices = m.lod0Count;
	}
}

namespace
{
	// Every vertex of a character's DAG is one of the mesh's own (ClusterBuild moves none there): its indices point at the
	// source vertices, so the clusters draw from the posed copy of the mesh's vertices and need none of their own. False when
	// a vertex finds no source.
	bool appendOnOwnVertices(ClusterArena& a, ClusterArena::Mesh& m, const ClusterMesh& dag, const std::string& name,
	                         const std::vector<float>& pos, const std::vector<float>& nrm, const std::vector<float>& uv)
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
		appendDag(a, m, dag, /*local=*/true, /*unbounded=*/true);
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
	if (!appendOnOwnVertices(*this, m, dag, asset->name, asset->vertices, asset->normals, asset->uvs))
	{
		m = Mesh{};
		return nullptr;
	}
	return &m;
}

const ClusterArena::Mesh* ClusterArena::ensureWhole(const UUID& id, const StaticMeshAsset* asset)
{
	if (auto it = meshes.find(id); it != meshes.end()) return it->second.clusterCount ? &it->second : nullptr;
	Mesh& m = meshes[id];
	ClusterMesh dag;
	if (!asset || asset->clusters.empty() || !decodeClusterMesh(asset->clusters, dag) || dag.clusters.empty()) return nullptr;
	appendDag(*this, m, dag, /*local=*/false, /*unbounded=*/false);
	dirty = true;
	return &m;
}

bool ClusterArena::restartsWithout(const UUID& id, const std::function<bool(const UUID&)>& loaded) const
{
	if (!meshes.count(id)) return false;
	if (loaded(id)) return true;
	size_t left = 0;
	for (const auto& [m, unused] : meshes) left += !loaded(m);
	return left * 2 > meshes.size();
}

const ClusterArena::Mesh* ClusterArena::ensure(const UUID& id, const StaticMeshAsset* asset)
{
	if (auto it = meshes.find(id); it != meshes.end()) return it->second.clusterCount ? &it->second : nullptr;
	if (records.empty() && m_pages.empty())   // the first mesh: streaming on unless HE_CLUSTER_STREAM=0, HE_CLUSTER_POOL_MB (512)
	{
		const char* e = std::getenv("HE_CLUSTER_STREAM");
		const char* mb = std::getenv("HE_CLUSTER_POOL_MB");
		stream.on = !(e && *e == '0');
		stream.budgetBytes = size_t((mb && std::atof(mb) > 0.0 ? std::atof(mb) : 512.0) * 1048576.0);
	}
	Mesh& m = meshes[id];
	auto dagp = std::make_shared<ClusterMesh>();
	ClusterMesh& dag = *dagp;
	const bool paged = asset && !asset->clusterPages.empty();
	if (paged && !stream.on)
	{
		// A head without its pages cannot be drawn whole as clusters: the mesh draws its own indices (HE_CLUSTER_STREAM=0).
		HE_LOG_INFO(RHI, "cluster DAG of '%s' is paged in its pack and streaming is off: drawn as a plain mesh", asset->name.c_str());
		return nullptr;
	}
	if (!asset || asset->clusters.empty() || !decodeClusterMesh(asset->clusters, dag, paged) || dag.clusters.empty()) return nullptr;
	if (paged && (asset->clusterPages.size() != dag.pages.size())) return nullptr;
	if (stream.on)
	{
		const uint32_t pageBase = static_cast<uint32_t>(m_pages.size());
		appendStreamed(id, m, dagp);
		if (paged)
			for (uint32_t p = 0; p < dag.pages.size(); ++p)
			{
				PageState& P = m_pages[pageBase + p];
				const ClusterPageRef& r = asset->clusterPages[p];
				if (r.size == 0) continue;
				P.entry = r.id; P.entrySize = r.size; P.entryHash = r.hash;
			}
		HE_LOG_INFO(RHI, "cluster DAG of '%s': %u clusters, %u groups, %zu pages streamed (%u resident, pools %.1f MB)", asset->name.c_str(),
		            m.clusterCount, static_cast<uint32_t>(dag.groups.size()), dag.pages.size(), stream.resident, double(poolBytes()) / 1048576.0);
		return &m;
	}
	appendDag(*this, m, dag, /*local=*/false, /*unbounded=*/false);
	dirty = true;
	HE_LOG_INFO(RHI, "cluster DAG of '%s': %u clusters, %u groups (arena %zu vertices)", asset->name.c_str(), m.clusterCount,
	            static_cast<uint32_t>(dag.groups.size()), verts.size() / 8);
	return &m;
}

// ── gpu-driven step 16: streaming ─────────────────────────────────────────────────────────────────────────────

namespace
{
	constexpr uint64_t kFreeDelay     = 4;    // ticks a freed range waits (frames in flight may still draw from it)
	constexpr uint64_t kKeepUsed      = 8;    // ticks a used page is safe from eviction
	constexpr size_t   kCommitBytes   = 1u << 20;   // decoded page geometry brought in per tick (vertices + indices)
	constexpr size_t   kStageBytes    = 8u << 20;   // page entries asked for or waiting for room: what a starved pool holds in RAM
	uint64_t nextGeneration() { static std::atomic<uint64_t> g{ 1 }; return g++; }
	uint32_t& word(std::vector<uint8_t>& records, uint32_t r, uint32_t w)
	{
		return *reinterpret_cast<uint32_t*>(records.data() + size_t(r) * ClusterArena::kRecordBytes + w * 4);
	}
}

struct ClusterArena::PageSink
{
	struct Arrival { uint32_t page; bool ok; std::vector<uint8_t> bytes; std::vector<float> verts; std::vector<uint32_t> tris; };
	std::mutex           mutex;
	std::vector<Arrival> got;
};

ClusterArena::ClusterArena() : generation(nextGeneration()), m_sink(std::make_shared<PageSink>()) {}

bool ClusterArena::selectRecord(const uint8_t* rec, float t, bool* wantPage)
{
	float selfErr, parentErr, parentR;
	uint32_t miss;
	std::memcpy(&parentR, rec + 11 * 4, 4);
	std::memcpy(&selfErr, rec + 12 * 4, 4);
	std::memcpy(&parentErr, rec + 13 * 4, 4);
	std::memcpy(&miss, rec + 17 * 4, 4);
	const bool full = selfErr > t && (parentR < 0.0f || parentErr <= t);
	if (wantPage) *wantPage = full && (miss & kMissSelf);
	if (miss & kMissSelf) return false;
	return selfErr > t && (parentR < 0.0f || (miss & kMissRefined) || parentErr <= t);
}

void ClusterArena::setMissing(uint32_t record, uint32_t bit, bool missing)
{
	uint32_t& w = word(records, record, 17);
	if (bit == kMissRefined && ((w & bit) != 0) != missing)
	{
		const uint32_t g = m_groupOf[record], step = missing ? (1u << 16) : 0u - (1u << 16);
		nodes[g].count += step;
		nodes[m_nodeOf[g]].count += step;
	}
	w = missing ? (w | bit) : (w & ~bit);
	recordsDirty = true;
}

namespace
{
	// `s` grows to hold the sphere (c, r) as well (radius < 0: empty).
	void addSphere(float s[4], const float c[3], float r)
	{
		if (s[3] < 0.0f) { s[0] = c[0]; s[1] = c[1]; s[2] = c[2]; s[3] = r; return; }
		const float d[3] = { c[0] - s[0], c[1] - s[1], c[2] - s[2] };
		const float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (l + r <= s[3]) return;
		if (l + s[3] <= r) { s[0] = c[0]; s[1] = c[1]; s[2] = c[2]; s[3] = r; return; }
		const float R = 0.5f * (l + r + s[3]), t = (R - s[3]) / l;
		for (int k = 0; k < 3; ++k) s[k] += d[k] * t;
		s[3] = R * 1.00001f;   // rounding must not leave the older sphere outside
	}
}

void ClusterArena::appendNodes(Mesh& m)
{
	struct Rec { float cull[4], self[4], parent[4], selfErr, parentErr; uint32_t u[6]; };
	static_assert(sizeof(Rec) == kRecordBytes);
	static_assert(sizeof(Node) == 64, "HeNode");
	auto rec = [&](uint32_t k) { Rec r; std::memcpy(&r, records.data() + size_t(m.clusterFirst + k) * kRecordBytes, sizeof r); return r; };
	auto empty = [](uint32_t first) { return Node{ { 0, 0, 0, -1 }, { 0, 0, 0, -1 }, { 0, 0, 0, -1 }, 0.0f, FLT_MAX, first, 0 }; };
	std::vector<Node> groups;
	std::vector<uint32_t> key;   // per group: section << 16 | DAG level
	m_groupOf.resize(records.size() / kRecordBytes);
	Rec last{};
	for (uint32_t k = 0; k < m.clusterCount; ++k)
	{
		const Rec r = rec(k);
		if (k == 0 || std::memcmp(r.self, last.self, sizeof r.self) != 0 || r.selfErr != last.selfErr || r.u[2] != last.u[2] || r.u[5] != last.u[5])
		{
			groups.push_back(empty(m.clusterFirst + k));
			key.push_back(r.u[2] << 16 | r.u[5]);
			std::memcpy(groups.back().self, r.self, sizeof r.self);
			groups.back().selfError = r.selfErr;
		}
		Node& g = groups.back();
		addSphere(g.cull, r.cull, r.cull[3]);
		addSphere(g.finer, r.parent[3] >= 0.0f ? r.parent : r.self, r.parent[3] >= 0.0f ? r.parent[3] : r.self[3]);
		g.finerError = std::min(g.finerError, r.parent[3] >= 0.0f ? r.parentErr : 0.0f);
		g.count += 1u + ((r.u[3] & kMissRefined) ? (1u << 16) : 0u);
		m_groupOf[m.clusterFirst + k] = static_cast<uint32_t>(groups.size() - 1);   // relative until the nodes are counted
		last = r;
	}
	std::vector<Node> top;
	std::vector<uint32_t> above(groups.size());
	for (uint32_t g = 0; g < groups.size(); ++g)
	{
		if (top.empty() || (top.back().count & 0xFFFFu) == kNodeGroups || key[g] != key[g - 1]) top.push_back(empty(g));
		Node& n = top.back();
		addSphere(n.cull, groups[g].cull, groups[g].cull[3]);
		addSphere(n.self, groups[g].self, groups[g].self[3]);
		addSphere(n.finer, groups[g].finer, groups[g].finer[3]);
		n.selfError  = std::max(n.selfError, groups[g].selfError);
		n.finerError = std::min(n.finerError, groups[g].finerError);
		n.count += 1u + (groups[g].count & 0xFFFF0000u);
		above[g] = static_cast<uint32_t>(top.size() - 1);
	}
	m.nodeFirst = static_cast<uint32_t>(nodes.size());
	m.nodeCount = static_cast<uint32_t>(top.size());
	m.groupCount = static_cast<uint32_t>(groups.size());
	const uint32_t groupFirst = m.nodeFirst + m.nodeCount;
	for (Node& n : top) n.first += groupFirst;
	nodes.insert(nodes.end(), top.begin(), top.end());
	nodes.insert(nodes.end(), groups.begin(), groups.end());
	m_nodeOf.resize(nodes.size(), 0);
	for (uint32_t g = 0; g < groups.size(); ++g) m_nodeOf[groupFirst + g] = m.nodeFirst + above[g];
	for (uint32_t k = 0; k < m.clusterCount; ++k) m_groupOf[m.clusterFirst + k] += groupFirst;
}

void ClusterArena::release(std::vector<Range>& freeList, Range r)
{
	if (!r.count) return;
	auto it = std::lower_bound(freeList.begin(), freeList.end(), r.first, [](const Range& a, uint32_t f) { return a.first < f; });
	it = freeList.insert(it, r);
	if (it + 1 != freeList.end() && it->first + it->count == (it + 1)->first) { it->count += (it + 1)->count; freeList.erase(it + 1); }
	if (it != freeList.begin() && (it - 1)->first + (it - 1)->count == it->first) { (it - 1)->count += it->count; freeList.erase(it); }
}

bool ClusterArena::alloc(bool indexPool, uint32_t count, bool force, uint32_t& first)
{
	std::vector<Range>& fl = indexPool ? m_freeIndices : m_freeVerts;
	for (size_t k = 0; k < fl.size(); ++k)
		if (fl[k].count >= count)
		{
			first = fl[k].first;
			fl[k].first += count; fl[k].count -= count;
			if (!fl[k].count) fl.erase(fl.begin() + static_cast<std::ptrdiff_t>(k));
			return true;
		}
	// Grow the pool by a large step (the backend then uploads it whole, so that stays rare), within the budget unless forced.
	const size_t unit = indexPool ? 4 : 32, have = indexPool ? indices.size() : verts.size() / 8;
	const size_t step = std::max<size_t>({ count, have / 2, (size_t(4) << 20) / unit });
	size_t grow = step;
	if (poolBytes() + grow * unit > stream.budgetBytes)
	{
		const size_t left = stream.budgetBytes > poolBytes() ? (stream.budgetBytes - poolBytes()) / unit : 0;
		if (left < count && !force) return false;
		// Near the budget (both pools share it): half of what is left, so the steps halve too. Page by page every frame of the
		// streaming uploaded the whole arena again. Forced (the roots, past the budget): what is needed only.
		grow = std::max<size_t>(count, left / 2);
	}
	{
		HE_PROFILE_SCOPE_N("ClusterArena::Grow");   // a reallocation copies the whole pool
		if (indexPool) indices.resize(have + grow); else verts.resize((have + grow) * 8);   // not filled (NoInitAllocator)
	}
	release(fl, { static_cast<uint32_t>(have), static_cast<uint32_t>(grow) });
	dirty = true;
	return alloc(indexPool, count, false, first) || (force && alloc(indexPool, count, true, first));
}

void ClusterArena::appendStreamed(const UUID& id, Mesh& m, const std::shared_ptr<ClusterMesh>& dagp)
{
	const ClusterMesh& dag = *dagp;
	const uint32_t meshIndex = static_cast<uint32_t>(m_dags.size()), pageBase = static_cast<uint32_t>(m_pages.size());
	m.clusterFirst = static_cast<uint32_t>(records.size() / kRecordBytes);
	m.clusterCount = static_cast<uint32_t>(dag.clusters.size());
	m_dags.push_back({ dagp, m.clusterFirst, id });
	// The pools reach the DAGs' whole size when every page is resident. Capacity only, so what stays paged out is never touched
	// (the working set keeps the saving), but a page load's growth no longer reallocates and copies the pool on the main thread.
	{
		for (const ClusterMesh::Cluster& c : dag.clusters) { m_wholeVerts += size_t(c.vertexCount) * 8; m_wholeIndices += size_t(c.triangleCount) * 3; }
		const size_t cap = stream.budgetBytes / 4;   // each pool in 4-byte units, as alloc's budget
		auto reserveFor = [cap](auto& pool, size_t want) {
			want = std::min(want, cap);
			if (want > pool.capacity()) pool.reserve(std::max(want, pool.capacity() + pool.capacity() / 2));
		};
		reserveFor(verts, m_wholeVerts);
		reserveFor(indices, m_wholeIndices);
	}
	m_pages.resize(m_pages.size() + dag.pages.size());
	for (uint32_t p = 0; p < dag.pages.size(); ++p) { m_pages[pageBase + p].mesh = meshIndex; m_pages[pageBase + p].local = p; }
	for (uint32_t k = 0; k < dag.clusters.size(); ++k)
	{
		const ClusterMesh::Cluster& c = dag.clusters[k];
		if (m.sectionClusters.size() <= c.section) m.sectionClusters.resize(c.section + 1, 0);
		++m.sectionClusters[c.section];
		const ClusterMesh::Group& self = dag.groups[c.group];
		const ClusterMesh::Group* parent = c.refined >= 0 ? &dag.groups[c.refined] : nullptr;
		float rec[20] = { c.center[0], c.center[1], c.center[2], c.radius,
		                  self.center[0], self.center[1], self.center[2], self.radius,
		                  parent ? parent->center[0] : 0.0f, parent ? parent->center[1] : 0.0f,
		                  parent ? parent->center[2] : 0.0f, parent ? parent->radius : -1.0f,
		                  self.error, parent ? parent->error : 0.0f };
		const uint32_t u[6] = { 0u, c.triangleCount, c.section, kMissSelf | (parent ? kMissRefined : 0u), pageBase + self.page,
		                        static_cast<uint32_t>(std::max(self.depth, 0)) };   // last word: DAG level (the Cluster LOD view)
		std::memcpy(rec + 14, u, sizeof(u));
		const uint8_t* b = reinterpret_cast<const uint8_t*>(rec);
		records.insert(records.end(), b, b + sizeof(rec));
		m_pages[pageBase + self.page].own.push_back(m.clusterFirst + k);
		if (parent) m_pages[pageBase + parent->page].dependents.push_back(m.clusterFirst + k);
	}
	appendNodes(m);   // before the first page comes in: setMissing keeps the nodes' counts
	const std::vector<std::vector<uint32_t>> need = dag.coarserPages();
	for (uint32_t p = 0; p < need.size(); ++p)
		for (uint32_t q : need[p])
		{
			m_pages[pageBase + p].needs.push_back(pageBase + q);
			m_pages[pageBase + q].neededBy.push_back(pageBase + p);
		}
	std::vector<uint8_t> roots(dag.pages.size(), 0);
	for (const ClusterMesh::Group& g : dag.groups) if (g.error >= 3.0e38f) roots[g.page] = 1;
	dag.closeResidency(roots);
	const bool whole = poolBytes() < stream.budgetBytes / 2;
	for (uint32_t p = 0; p < roots.size(); ++p)
	{
		m_pages[pageBase + p].root = roots[p] != 0;
		if (roots[p]) loadPage(pageBase + p, /*force=*/true);
	}
	if (whole)   // (a page loads its needs first)
		for (uint32_t p = 0; p < roots.size(); ++p) loadPage(pageBase + p, false);
	// The fallback run per section (a backend whose index pool is full draws it): the root cut, which never leaves.
	std::vector<uint32_t> run;
	m.lod0First.assign(m.sectionClusters.size(), 0);
	m.lod0Count.assign(m.sectionClusters.size(), 0);
	m.sourceIndices.assign(m.sectionClusters.size(), 0);
	for (uint32_t k = 0; k < m.clusterCount; ++k)
		if (dag.clusters[k].refined < 0) m.sourceIndices[dag.clusters[k].section] += dag.clusters[k].triangleCount * 3;
	for (uint32_t s = 0; s < m.sectionClusters.size(); ++s)
	{
		run.clear();
		for (uint32_t k = 0; k < m.clusterCount; ++k)
		{
			const uint32_t r = m.clusterFirst + k;
			if (dag.clusters[k].section != s || !selectRecord(records.data() + size_t(r) * kRecordBytes, 3.0e38f, nullptr)) continue;
			const uint32_t first = word(records, r, 14), n = word(records, r, 15) * 3;
			run.insert(run.end(), indices.begin() + first, indices.begin() + first + n);
		}
		uint32_t at = 0;
		if (!run.empty() && alloc(true, static_cast<uint32_t>(run.size()), true, at))
		{
			std::copy(run.begin(), run.end(), indices.begin() + at);
			geoLog.push_back({ ++geoVersion, true, at, static_cast<uint32_t>(run.size()) });
			m.lod0First[s] = at;
			m.lod0Count[s] = static_cast<uint32_t>(run.size());
		}
	}
	dirty = true;   // the records grew
}

bool ClusterArena::loadPage(uint32_t gp, bool force)
{
	PageState& P = m_pages[gp];
	if (P.resident) return true;
	if (P.loading) return false;   // a cycle of needs (a DAG ClusterBuild did not write): never resident
	P.loading = true;
	bool ok = true;
	for (uint32_t q : P.needs) ok = ok && (m_pages[q].resident || loadPage(q, force));
	P.loading = false;
	if (!ok) return false;
	const Dag& D = m_dags[P.mesh];
	const ClusterMesh& dag = *D.dag;
	if (dag.pages[P.local].empty()) return false;   // a paged page not read yet (bytesReady asks for it)
	uint32_t nv = 0, ni = 0;
	for (uint32_t r : P.own) { const ClusterMesh::Cluster& c = dag.clusters[r - D.clusterFirst]; nv += c.vertexCount; ni += c.triangleCount * 3; }
	// No room: evict until the ranges coming back would hold the page. They come back kFreeDelay ticks later (frames in
	// flight may still draw from them), so the page waits; the caller stops loading this tick.
	auto room = [&](bool idx, uint32_t count, uint32_t& first) {
		if (alloc(idx, count, force, first)) return true;
		uint64_t pending = 0;   // ranges already on their way back count as room
		for (const DelayedFree& d : m_delayed) pending += idx ? d.i.count : d.v.count;
		for (uint64_t freed = pending; freed < count;)
		{
			const uint32_t v = victim(gp);
			if (v == ~0u) break;
			freed += idx ? m_pages[v].idxCount : m_pages[v].vertCount;
			evictPage(v);
		}
		return false;
	};
	uint32_t vf = 0, ifirst = 0;
	if (!room(false, nv, vf)) return false;
	if (!room(true, ni, ifirst)) { release(m_freeVerts, { vf, nv }); return false; }
	PageState& Q = P;
	Q.vertFirst = vf; Q.vertCount = nv; Q.idxFirst = ifirst; Q.idxCount = ni;
	uint32_t v = vf, ix = ifirst;
	if (!Q.readVerts.empty())   // decoded by its read job
	{
		std::memcpy(&verts[size_t(vf) * 8], Q.readVerts.data(), Q.readVerts.size() * sizeof(float));
		for (uint32_t k = 0; k < ni; ++k) indices[ifirst + k] = vf + Q.readTris[k];
		for (uint32_t r : Q.own)
		{
			const ClusterMesh::Cluster& c = dag.clusters[r - D.clusterFirst];
			word(records, r, 14) = ix;
			ix += c.triangleCount * 3;
		}
	}
	else
	for (uint32_t r : Q.own)
	{
		const ClusterMesh::Cluster& c = dag.clusters[r - D.clusterFirst];
		for (uint32_t k = 0; k < c.vertexCount; ++k)
		{
			float p[3], n[3], uv[2];
			dag.vertex(c, k, p, n, uv);
			float* o = &verts[size_t(v + k) * 8];
			o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = n[0]; o[4] = n[1]; o[5] = n[2]; o[6] = uv[0]; o[7] = uv[1];
		}
		word(records, r, 14) = ix;
		for (uint32_t t = 0; t < c.triangleCount; ++t)
		{
			uint32_t tri[3];
			dag.triangle(c, t, tri);
			for (uint32_t k : tri) indices[ix++] = v + k;
		}
		v += c.vertexCount;
	}
	geoLog.push_back({ ++geoVersion, false, vf, nv });
	geoLog.push_back({ ++geoVersion, true, ifirst, ni });
	for (uint32_t r : Q.own) setMissing(r, kMissSelf, false);
	for (uint32_t r : Q.dependents) setMissing(r, kMissRefined, false);
	if (Q.entrySize)
	{
		// Copied into the pools (read again after an eviction). A job frees the read's buffers: freed here, the heap handing the
		// memory back to the system cost 0.45-1.1 ms in one first-residency tick.
		globalPool().post([v = std::move(Q.readVerts), t = std::move(Q.readTris), b = std::move(m_dags[P.mesh].dag->pages[P.local])] {},
		                  "ClusterPageFree", 1, JobPriority::Low);
		m_staged -= Q.entrySize;
	}
	Q.resident = true;
	Q.lastUsed = m_frame;
	++stream.loads; ++stream.resident;
	changedMeshes.push_back(D.id);
	return true;
}

void ClusterArena::evictPage(uint32_t gp)
{
	PageState& P = m_pages[gp];
	for (uint32_t r : P.own) setMissing(r, kMissSelf, true);
	for (uint32_t r : P.dependents) setMissing(r, kMissRefined, true);
	m_delayed.push_back({ m_frame + kFreeDelay, { P.vertFirst, P.vertCount }, { P.idxFirst, P.idxCount } });
	P.resident = false;
	P.vertCount = P.idxCount = 0;
	++stream.evictions; --stream.resident;
	changedMeshes.push_back(m_dags[P.mesh].id);
}

// The least recently used page that may leave: not a root, no finer page that needs it resident, not used lately, not
// the page being loaded or one of its needs. ~0u when nothing can go.
uint32_t ClusterArena::victim(uint32_t keep) const
{
	uint32_t best = ~0u;
	for (uint32_t p = 0; p < m_pages.size(); ++p)
	{
		const PageState& P = m_pages[p];
		if (!P.resident || P.root || p == keep || P.lastUsed + kKeepUsed > m_frame) continue;
		if (std::find(m_pages[keep].needs.begin(), m_pages[keep].needs.end(), p) != m_pages[keep].needs.end()) continue;
		bool needed = false;
		for (uint32_t q : P.neededBy) needed |= m_pages[q].resident;
		if (!needed && (best == ~0u || P.lastUsed < m_pages[best].lastUsed)) best = p;
	}
	return best;
}

bool ClusterArena::tick(const uint32_t* used, const uint32_t* wanted, size_t words)
{
	++m_frame;
	const uint64_t before = stream.loads + stream.evictions;
	for (size_t k = 0; k < m_delayed.size();)
		if (m_delayed[k].frame <= m_frame)
		{
			release(m_freeVerts, m_delayed[k].v);
			release(m_freeIndices, m_delayed[k].i);
			m_delayed[k] = m_delayed.back();
			m_delayed.pop_back();
		}
		else ++k;
	if (!stream.on) return false;
	drainArrivals();
	const size_t n = std::min<size_t>(words * 32, m_pages.size());
	stream.wanted = 0;
	std::vector<uint32_t> want;
	for (size_t p = 0; p < n; ++p)
	{
		const bool u = used && (used[p / 32] >> (p % 32)) & 1u, w = wanted && (wanted[p / 32] >> (p % 32)) & 1u;
		if (u)
		{
			m_pages[p].lastUsed = m_frame;
			for (uint32_t q : m_pages[p].needs) m_pages[q].lastUsed = m_frame;   // its coarser side stays with it
		}
		if (w && !m_pages[p].resident && !m_pages[p].failed) want.push_back(static_cast<uint32_t>(p));
	}
	stream.wanted = static_cast<uint32_t>(want.size());
	size_t committed = 0;
	for (uint32_t p : want)
	{
		if (committed >= kCommitBytes) break;
		if (!bytesReady(p)) continue;   // its entry (or one of its closure's) is being read
		const size_t logged = geoLog.size();
		if (!loadPage(p, false)) { ++stream.starved; break; }   // no room before the evicted ranges come back
		for (size_t k = logged; k < geoLog.size(); ++k) committed += size_t(geoLog[k].count) * (geoLog[k].indices ? 4 : 32);
	}
	// Keep the log short: a consumer that fell behind copies the pools whole.
	if (geoLog.size() > 4096) { geoLog.erase(geoLog.begin(), geoLog.end() - 2048); }
	return stream.loads + stream.evictions != before;
}

bool ClusterArena::bytesReady(uint32_t gp)
{
	bool ready = true;
	std::vector<uint32_t> todo{ gp };
	std::vector<uint32_t> seen;
	while (!todo.empty())
	{
		const uint32_t p = todo.back();
		todo.pop_back();
		if (std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
		seen.push_back(p);
		PageState& P = m_pages[p];
		if (P.resident) continue;
		for (uint32_t q : P.needs) todo.push_back(q);
		if (!m_dags[P.mesh].dag->pages[P.local].empty()) continue;
		ready = false;
		if (P.failed) { m_pages[gp].failed = true; continue; }   // a page whose closure cannot come cannot come either
		if (P.requested) continue;
		if (m_staged + P.entrySize > kStageBytes) continue;   // enough waiting already: asked for once some of it is in
		auto read = pageReader && P.entrySize ? pageReader(P.entry) : std::function<std::vector<uint8_t>()>{};
		if (!read) { P.failed = m_pages[gp].failed = true; ++stream.readFailures; continue; }
		P.requested = true;
		m_staged += P.entrySize;
		++stream.reading;
		// The head's clusters never change after ensure(); the job reads them (not its pages) through its own reference.
		// It also decodes the page (loadPage then copies, the main thread's part of a page stays a memcpy).
		std::vector<uint32_t> own;
		for (uint32_t r : P.own) own.push_back(r - m_dags[P.mesh].clusterFirst);
		globalPool().post([sink = m_sink, read = std::move(read), p, local = P.local, dag = std::shared_ptr<const ClusterMesh>(m_dags[P.mesh].dag),
		                   own = std::move(own), size = P.entrySize, hash = P.entryHash]
		{
			PageSink::Arrival a{ p, false, read(), {}, {} };
			a.ok = a.bytes.size() == size && clusterPageHash(a.bytes) == hash && clusterPageValid(*dag, local, a.bytes);
			if (a.ok)
			{
				ClusterMesh one;   // the grid and this one page: ClusterMesh's decoders read only those
				std::memcpy(one.posOrigin, dag->posOrigin, sizeof one.posOrigin);
				one.posStep = dag->posStep; one.uvStep = dag->uvStep;
				one.pages.resize(local + 1);
				one.pages[local].swap(a.bytes);
				uint32_t base = 0;
				for (uint32_t ci : own)
				{
					const ClusterMesh::Cluster& c = dag->clusters[ci];
					for (uint32_t k = 0; k < c.vertexCount; ++k)
					{
						float v[8];
						one.vertex(c, k, v, v + 3, v + 6);
						a.verts.insert(a.verts.end(), v, v + 8);
					}
					for (uint32_t t = 0; t < c.triangleCount; ++t)
					{
						uint32_t tri[3];
						one.triangle(c, t, tri);
						for (uint32_t k : tri) a.tris.push_back(base + k);
					}
					base += c.vertexCount;
				}
				one.pages[local].swap(a.bytes);
			}
			std::lock_guard<std::mutex> lock(sink->mutex);
			sink->got.push_back(std::move(a));
		}, "ClusterPageRead", 1, JobPriority::Low);
	}
	return ready;
}

void ClusterArena::drainArrivals()
{
	std::vector<PageSink::Arrival> got;
	{
		std::lock_guard<std::mutex> lock(m_sink->mutex);
		got.swap(m_sink->got);
	}
	for (PageSink::Arrival& a : got)
	{
		PageState& P = m_pages[a.page];
		P.requested = false;
		--stream.reading;
		ClusterMesh& dag = *m_dags[P.mesh].dag;
		if (!a.ok)
		{
			m_staged -= P.entrySize;
			P.failed = true;
			++stream.readFailures;
			HE_LOG_WARN(RHI, "cluster page %u of a paged DAG is unreadable or of another build; that part draws coarser", P.local);
			continue;
		}
		dag.pages[P.local] = std::move(a.bytes);
		P.readVerts = std::move(a.verts);
		P.readTris = std::move(a.tris);
		++stream.reads;
	}
}

void ClusterTables::build(const std::vector<uint32_t>& bucketOf, uint32_t buckets,
                          const std::function<const ClusterArena::Mesh*(uint32_t)>& meshOf, size_t listEntries)
{
	slotBase.assign(buckets, ~0u);
	slotCount.assign(buckets, 0);
	slotCap.clear();
	work.clear();
	slots = 0;
	meshOfBucket.assign(buckets, nullptr);
	std::vector<const ClusterArena::Mesh*>& mesh = meshOfBucket;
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
	// Past the budget, every slot gets what it needs up to one shared cap (water-filling): a mesh drawn once keeps room
	// for its finest cut, a bucket of many far instances (which pick few clusters each) gives up its worst case. An even
	// scale-down took the near mesh's clusters away and tore holes in it (30 000 spheres beside one 5 000-cluster mesh).
	if (need > listEntries && slots > 0)
	{
		std::vector<uint32_t> sorted = slotCap;
		std::sort(sorted.begin(), sorted.end());
		size_t left = listEntries, cap = 1;
		for (size_t i = 0; i < sorted.size(); ++i)
		{
			const size_t share = left / (sorted.size() - i);
			if (sorted[i] > share) { cap = std::max<size_t>(1, share); break; }
			left -= sorted[i];
			cap = sorted[i];
		}
		for (uint32_t& c : slotCap) c = static_cast<uint32_t>(std::min<size_t>(c, cap));
	}
	slotStart.assign(slots, 0);
	listTotal = 0;
	for (uint32_t k = 0; k < slots; ++k) { slotStart[k] = static_cast<uint32_t>(listTotal); listTotal += slotCap[k]; }
}

ClusterTables::Rows ClusterTables::layoutRows(const std::vector<uint32_t>& bucketOf) const
{
	const uint32_t buckets = static_cast<uint32_t>(meshOfBucket.size());
	Rows r;
	r.rowCount.assign(slots, 0);
	r.slotRow.assign(slots, 0);
	r.works.assign(work.size() * 8, 0);
	r.info.assign(size_t(slots) * 4, 0);
	r.workOf.assign(bucketOf.size(), -1);
	std::vector<uint32_t> perBucket(buckets, 0);
	for (size_t k = 0; k < work.size(); ++k)
	{
		const Work& w = work[k];
		const uint32_t b = bucketOf[w.instance];
		uint32_t* x = &r.works[k * 8];
		const ClusterArena::Mesh& m = *meshOfBucket[b];
		x[0] = w.instance; x[1] = m.nodeFirst; x[2] = m.nodeCount; x[3] = w.slotBase;
		r.nodes += m.nodeCount; r.groups += m.groupCount; r.clusters += m.clusterCount;
		x[4] = perBucket[b]++; x[5] = slotCount[b];
		r.workOf[w.instance] = static_cast<int32_t>(k);
	}
	for (uint32_t b = 0; b < buckets; ++b)
	{
		if (!drawsBucket(b)) continue;
		const ClusterArena::Mesh& m = *meshOfBucket[b];
		for (uint32_t s = 0; s < slotCount[b]; ++s)
		{
			const uint32_t k = slotBase[b] + s;
			r.info[k * 4]     = r.rowTotal;
			r.info[k * 4 + 1] = m.lod0First[s];
			r.info[k * 4 + 2] = m.lod0Count[s];
			r.rowCount[k]     = perBucket[b];
			r.slotRow[k]      = r.rowTotal;
			r.rowTotal       += perBucket[b];
			r.fullIndices    += uint64_t(perBucket[b]) * m.sourceIndices[s];
		}
	}
	return r;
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
	                            return e && std::atof(e) > 0.0 ? float(std::atof(e)) : 0.25f; }();
	return t;
}

float cascadeTexelsPerUnit(const glm::mat4& vp, int res)
{
	// clip x = dot(row 0, p) + w; the map spans clip x -1..1 over `res` texels.
	return 0.5f * static_cast<float>(res) * glm::length(glm::vec3(vp[0][0], vp[1][0], vp[2][0]));
}

}
