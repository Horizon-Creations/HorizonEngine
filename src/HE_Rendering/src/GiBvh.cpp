#include <HorizonRendering/GiBvh.h>
#include <ContentManager/ClusterMesh.h>
#include <ContentManager/ContentManager.h>
#include <Diagnostics/EngineProfiler.h>   // meshStreamCounters

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace HE
{
namespace
{
struct BuildTri
{
	glm::vec3 v0, v1, v2;
	glm::vec3 centroid;
	glm::vec3 bmin, bmax;
	uint32_t  source = 0;   // triangle number in the index buffer
};

void growNodeBounds(GiBvhNode& node, const std::vector<BuildTri>& tris,
                    const std::vector<uint32_t>& order, int first, int count)
{
	glm::vec3 bmin(std::numeric_limits<float>::max());
	glm::vec3 bmax(-std::numeric_limits<float>::max());
	for (int i = first; i < first + count; ++i)
	{
		const BuildTri& t = tris[order[static_cast<size_t>(i)]];
		bmin = glm::min(bmin, t.bmin);
		bmax = glm::max(bmax, t.bmax);
	}
	node.boundsMin = bmin;
	node.boundsMax = bmax;
}

// Recursive median split over `order[first..first+count)`. Nodes are appended
// depth-first with both children adjacent (left = leftFirst, right = +1), the
// layout giBvhIntersect() and the GLSL kernel expect.
void subdivide(std::vector<GiBvhNode>& nodes, uint32_t nodeIdx,
               const std::vector<BuildTri>& tris, std::vector<uint32_t>& order,
               int leafSize)
{
	GiBvhNode& node = nodes[nodeIdx];
	if (node.triCount <= leafSize) return; // small enough → leaf

	// Longest centroid-extent axis; a degenerate spread (all centroids equal)
	// cannot be split meaningfully → keep as (possibly oversized) leaf.
	glm::vec3 cmin(std::numeric_limits<float>::max());
	glm::vec3 cmax(-std::numeric_limits<float>::max());
	for (int i = node.leftFirst; i < node.leftFirst + node.triCount; ++i)
	{
		const glm::vec3& c = tris[order[static_cast<size_t>(i)]].centroid;
		cmin = glm::min(cmin, c);
		cmax = glm::max(cmax, c);
	}
	const glm::vec3 extent = cmax - cmin;
	int axis = 0;
	if (extent.y > extent.x) axis = 1;
	if (extent.z > extent[static_cast<glm::length_t>(axis)]) axis = 2;
	if (extent[static_cast<glm::length_t>(axis)] <= 1e-12f) return;

	const int first = node.leftFirst, count = node.triCount;
	const int mid   = count / 2;
	std::nth_element(order.begin() + first, order.begin() + first + mid,
	                 order.begin() + first + count,
	                 [&](uint32_t a, uint32_t b)
	                 { return tris[a].centroid[static_cast<glm::length_t>(axis)]
	                        < tris[b].centroid[static_cast<glm::length_t>(axis)]; });

	const uint32_t leftIdx = static_cast<uint32_t>(nodes.size());
	// Repurpose this node as internal: children adjacent, triCount = 0.
	nodes[nodeIdx].leftFirst = static_cast<int32_t>(leftIdx);
	nodes[nodeIdx].triCount  = 0;

	GiBvhNode left{};  left.leftFirst  = first;       left.triCount  = mid;
	GiBvhNode right{}; right.leftFirst = first + mid; right.triCount = count - mid;
	nodes.push_back(left);
	nodes.push_back(right);
	growNodeBounds(nodes[leftIdx],     tris, order, first,       mid);
	growNodeBounds(nodes[leftIdx + 1], tris, order, first + mid, count - mid);

	subdivide(nodes, leftIdx,     tris, order, leafSize);
	subdivide(nodes, leftIdx + 1, tris, order, leafSize);
}
} // namespace

GiBvh buildGiBvh(const float* positions, size_t vertexCount, size_t strideFloats,
                 const uint32_t* indices, size_t indexCount, int leafSize,
                 std::vector<uint32_t>* sourceTriangles)
{
	if (sourceTriangles) sourceTriangles->clear();
	GiBvh bvh;
	if (!positions || !indices || vertexCount == 0 || indexCount < 3) return bvh;
	leafSize = std::max(1, leafSize);

	const size_t triCount = indexCount / 3;
	std::vector<BuildTri> tris;
	tris.reserve(triCount);
	for (size_t t = 0; t < triCount; ++t)
	{
		const uint32_t i0 = indices[t * 3 + 0], i1 = indices[t * 3 + 1], i2 = indices[t * 3 + 2];
		if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) continue; // corrupt index → skip
		BuildTri bt;
		bt.v0 = glm::vec3(positions[i0 * strideFloats], positions[i0 * strideFloats + 1], positions[i0 * strideFloats + 2]);
		bt.v1 = glm::vec3(positions[i1 * strideFloats], positions[i1 * strideFloats + 1], positions[i1 * strideFloats + 2]);
		bt.v2 = glm::vec3(positions[i2 * strideFloats], positions[i2 * strideFloats + 1], positions[i2 * strideFloats + 2]);
		bt.centroid = (bt.v0 + bt.v1 + bt.v2) * (1.0f / 3.0f);
		bt.bmin = glm::min(bt.v0, glm::min(bt.v1, bt.v2));
		bt.bmax = glm::max(bt.v0, glm::max(bt.v1, bt.v2));
		bt.source = static_cast<uint32_t>(t);
		tris.push_back(bt);
	}
	if (tris.empty()) return bvh;

	std::vector<uint32_t> order(tris.size());
	for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;

	GiBvhNode root{};
	root.leftFirst = 0;
	root.triCount  = static_cast<int32_t>(tris.size());
	bvh.nodes.push_back(root);
	growNodeBounds(bvh.nodes[0], tris, order, 0, root.triCount);
	subdivide(bvh.nodes, 0, tris, order, leafSize);

	// De-index into leaf order: leaves reference [leftFirst, leftFirst+triCount)
	// directly in this array — no second indirection in the kernel.
	bvh.triangles.reserve(tris.size());
	if (sourceTriangles) sourceTriangles->reserve(tris.size());
	for (uint32_t src : order)
	{
		GiBvhTriangle out;
		out.v0 = glm::vec4(tris[src].v0, 0.0f);
		out.v1 = glm::vec4(tris[src].v1, 0.0f);
		out.v2 = glm::vec4(tris[src].v2, 0.0f);
		bvh.triangles.push_back(out);
		if (sourceTriangles) sourceTriangles->push_back(tris[src].source);
	}
	return bvh;
}

bool refitGiBvh(const std::vector<GiBvhNode>& nodes, const std::vector<uint32_t>& sourceTriangles,
                const float* positions, size_t vertexCount, size_t strideFloats,
                const uint32_t* indices, size_t indexCount, GiBvh& out)
{
	if (!positions || !indices || nodes.empty() || sourceTriangles.empty()) return false;
	const size_t triCount = indexCount / 3;
	std::vector<GiBvhTriangle> tris(sourceTriangles.size());
	std::vector<glm::vec3>     bmin(sourceTriangles.size()), bmax(sourceTriangles.size());
	for (size_t i = 0; i < sourceTriangles.size(); ++i)
	{
		const size_t t = sourceTriangles[i];
		if (t >= triCount) return false;
		const uint32_t i0 = indices[t * 3 + 0], i1 = indices[t * 3 + 1], i2 = indices[t * 3 + 2];
		if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) return false;
		const glm::vec3 v0(positions[i0 * strideFloats], positions[i0 * strideFloats + 1], positions[i0 * strideFloats + 2]);
		const glm::vec3 v1(positions[i1 * strideFloats], positions[i1 * strideFloats + 1], positions[i1 * strideFloats + 2]);
		const glm::vec3 v2(positions[i2 * strideFloats], positions[i2 * strideFloats + 1], positions[i2 * strideFloats + 2]);
		tris[i].v0 = glm::vec4(v0, 0.0f);
		tris[i].v1 = glm::vec4(v1, 0.0f);
		tris[i].v2 = glm::vec4(v2, 0.0f);
		bmin[i] = glm::min(v0, glm::min(v1, v2));
		bmax[i] = glm::max(v0, glm::max(v1, v2));
	}
	// Nodes are appended depth-first, a parent before both of its children, so one backwards pass sees every
	// child's bounds before its parent needs them.
	std::vector<GiBvhNode> fitted = nodes;
	for (size_t n = fitted.size(); n-- > 0;)
	{
		GiBvhNode& node = fitted[n];
		if (node.triCount > 0)
		{
			if (node.leftFirst < 0 || static_cast<size_t>(node.leftFirst) + static_cast<size_t>(node.triCount) > tris.size())
				return false;
			glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
			for (int i = node.leftFirst; i < node.leftFirst + node.triCount; ++i)
			{
				lo = glm::min(lo, bmin[static_cast<size_t>(i)]);
				hi = glm::max(hi, bmax[static_cast<size_t>(i)]);
			}
			node.boundsMin = lo;
			node.boundsMax = hi;
		}
		else
		{
			const size_t l = static_cast<size_t>(node.leftFirst);
			if (node.leftFirst < 0 || l + 1 >= fitted.size() || l <= n) return false;
			node.boundsMin = glm::min(fitted[l].boundsMin, fitted[l + 1].boundsMin);
			node.boundsMax = glm::max(fitted[l].boundsMax, fitted[l + 1].boundsMax);
		}
	}
	out.nodes     = std::move(fitted);
	out.triangles = std::move(tris);
	return true;
}

namespace
{
// A rebuilt mesh whose index buffer is unchanged is the refit case; anything else (a different level, a
// different mesh under the same id) must rebuild. The hash covers every index, so a collision needs two index
// buffers of the same size and vertex count that agree on a 64-bit FNV.
uint64_t topologyKey(const uint32_t* indices, size_t indexCount, size_t vertexCount, int leafSize)
{
	uint64_t h = 0xcbf29ce484222325ULL;
	for (size_t i = 0; i < indexCount; ++i) h = (h ^ indices[i]) * 0x100000001b3ULL;
	h = (h ^ static_cast<uint64_t>(indexCount)) * 0x100000001b3ULL;
	h = (h ^ static_cast<uint64_t>(vertexCount)) * 0x100000001b3ULL;
	return (h ^ static_cast<uint64_t>(leafSize)) * 0x100000001b3ULL;
}
// A tree older than this many refits is rebuilt: vertices that keep moving (a sculpt drag) leave it loose.
constexpr int    kMaxRefits  = 24;
// Memory bound: a re-stitched landscape rebuilds a few dozen chunks at a time, ~170 KB of tree each.
constexpr size_t kMaxEntries = 192;
} // namespace

GiBvh GiBvhRefitCache::build(const UUID& meshId, const float* positions, size_t vertexCount, size_t strideFloats,
                             const uint32_t* indices, size_t indexCount, int leafSize)
{
	if (!positions || !indices || vertexCount == 0 || indexCount < 3) return {};
	++m_tick;
	// HE_GI_BVH_REFIT=0: every build is a full build (the A/B switch of the pixel check, and a way out).
	static const bool refitOn = [] { const char* v = std::getenv("HE_GI_BVH_REFIT"); return !(v && v[0] == '0'); }();
	const uint64_t key = topologyKey(indices, indexCount, vertexCount, std::max(1, leafSize));
	const auto it = m_entries.find(meshId);
	if (refitOn && it != m_entries.end() && it->second.topologyKey == key && it->second.refits < kMaxRefits)
	{
		GiBvh out;
		if (refitGiBvh(it->second.nodes, it->second.sourceTriangles, positions, vertexCount, strideFloats,
		               indices, indexCount, out))
		{
			it->second.nodes   = out.nodes;   // the next refit starts from the fitted bounds
			it->second.lastUse = m_tick;
			++it->second.refits;
			++m_refits;
			return out;
		}
	}
	++m_rebuilds;
	std::vector<uint32_t> source;
	GiBvh bvh = buildGiBvh(positions, vertexCount, strideFloats, indices, indexCount, leafSize, &source);
	if (!bvh.valid()) return bvh;
	if (it != m_entries.end() || m_seen.count(meshId))
	{
		Entry& e = m_entries[meshId];
		e.topologyKey     = key;
		e.nodes           = bvh.nodes;
		e.sourceTriangles = std::move(source);
		e.refits          = 0;
		e.lastUse         = m_tick;
		if (m_entries.size() > kMaxEntries)
		{
			auto oldest = m_entries.begin();
			for (auto i = m_entries.begin(); i != m_entries.end(); ++i)
				if (i->second.lastUse < oldest->second.lastUse) oldest = i;
			m_entries.erase(oldest);
		}
	}
	else
	{
		if (m_seen.size() > 65536) m_seen.clear();
		m_seen.insert(meshId);
	}
	return bvh;
}

namespace
{
// Slab test — identical formulation to the GLSL kernel (inf-safe: IEEE inf
// from 1/0 component dirs resolves correctly through min/max).
inline bool aabbHit(const glm::vec3& bmin, const glm::vec3& bmax,
                    const glm::vec3& origin, const glm::vec3& invDir,
                    float tMin, float tMax)
{
	const glm::vec3 t0 = (bmin - origin) * invDir;
	const glm::vec3 t1 = (bmax - origin) * invDir;
	const glm::vec3 lo = glm::min(t0, t1);
	const glm::vec3 hi = glm::max(t0, t1);
	const float tNear = std::max(std::max(lo.x, lo.y), std::max(lo.z, tMin));
	const float tFar  = std::min(std::min(hi.x, hi.y), std::min(hi.z, tMax));
	return tNear <= tFar;
}

// Möller-Trumbore, both faces (occluders are two-sided for shadow/GI rays —
// matches Metal, which builds BLASes without any culling flags).
inline bool triHit(const GiBvhTriangle& tri, const glm::vec3& origin, const glm::vec3& dir,
                   float tMin, float tMax, float& tOut)
{
	const glm::vec3 e1 = glm::vec3(tri.v1) - glm::vec3(tri.v0);
	const glm::vec3 e2 = glm::vec3(tri.v2) - glm::vec3(tri.v0);
	const glm::vec3 p  = glm::cross(dir, e2);
	const float det    = glm::dot(e1, p);
	if (std::fabs(det) < 1e-9f) return false; // parallel
	const float invDet = 1.0f / det;
	const glm::vec3 s  = origin - glm::vec3(tri.v0);
	const float u = glm::dot(s, p) * invDet;
	if (u < 0.0f || u > 1.0f) return false;
	const glm::vec3 q = glm::cross(s, e1);
	const float v = glm::dot(dir, q) * invDet;
	if (v < 0.0f || u + v > 1.0f) return false;
	const float t = glm::dot(e2, q) * invDet;
	if (t <= tMin || t >= tMax) return false;
	tOut = t;
	return true;
}
} // namespace

bool giBvhIntersect(const GiBvh& bvh, const glm::vec3& origin, const glm::vec3& dir,
                    float tMin, float tMax, bool anyHit, float& tOut, uint32_t& triOut)
{
	if (!bvh.valid()) return false;
	const glm::vec3 invDir(1.0f / dir.x, 1.0f / dir.y, 1.0f / dir.z);

	// Fixed-depth stack, same bound the GLSL kernel uses. Median-split depth is
	// ~log2(N)+leaf slack; 64 covers far beyond any real mesh in this engine.
	uint32_t stack[64];
	int      sp = 0;
	stack[sp++] = 0;

	bool  hit   = false;
	float bestT = tMax;

	while (sp > 0)
	{
		const GiBvhNode& node = bvh.nodes[stack[--sp]];
		if (!aabbHit(node.boundsMin, node.boundsMax, origin, invDir, tMin, bestT))
			continue;
		if (node.triCount > 0) // leaf
		{
			for (int i = 0; i < node.triCount; ++i)
			{
				const uint32_t triIdx = static_cast<uint32_t>(node.leftFirst + i);
				float t;
				if (triHit(bvh.triangles[triIdx], origin, dir, tMin, bestT, t))
				{
					hit    = true;
					bestT  = t;
					tOut   = t;
					triOut = triIdx;
					if (anyHit) return true;
				}
			}
		}
		else if (sp + 2 <= static_cast<int>(sizeof(stack) / sizeof(stack[0])))
		{
			stack[sp++] = static_cast<uint32_t>(node.leftFirst);
			stack[sp++] = static_cast<uint32_t>(node.leftFirst + 1);
		}
	}
	return hit;
}

float giStandInError()
{
	static const float e = [] { const char* v = std::getenv("HE_GI_STANDIN_M"); return v && *v ? static_cast<float>(std::atof(v)) : 0.02f; }();
	return e;
}

GiBvh buildGiMeshBvh(::ContentManager& cm, const UUID& meshId, GiBvhRefitCache& cache, float maxError)
{
	const StaticMeshAsset* asset = cm.getStaticMesh(meshId);
	if (!asset || asset->indices.empty()) return {};
	const size_t full = asset->indices.size() / 3;
	auto count = [](size_t tris)
	{
		meshStreamCounters().blasBuilds.fetch_add(1, std::memory_order_relaxed);
		meshStreamCounters().blasTris.fetch_add(tris, std::memory_order_relaxed);
	};
	ClusterMesh dag;
	if (maxError > 0.0f && !asset->clusters.empty() && decodeClusterMesh(asset->clusters, dag, /*partial=*/true) && dag.sourceTriangles == full)
	{
		std::vector<const ClusterMesh::Cluster*> cut;
		size_t tris = 0, verts = 0;
		for (const ClusterMesh::Cluster& c : dag.clusters)
			if (dag.selected(c, maxError)) { cut.push_back(&c); tris += c.triangleCount; verts += c.vertexCount; }
		bool ok = !cut.empty() && tris * 4 < full * 3;
		std::vector<float> pos;
		std::vector<uint32_t> idx;
		pos.reserve(ok ? verts * 3 : 0); idx.reserve(ok ? tris * 3 : 0);
		for (size_t k = 0; ok && k < cut.size(); ++k)
		{
			const ClusterMesh::Cluster& c = *cut[k];
			std::vector<uint8_t>& page = dag.pages[c.page];
			if (page.empty() && c.page < asset->clusterPages.size())   // a packed DAG's page: its own entry in the mount
			{
				const auto read = cm.detachedMountedEntryReader(asset->clusterPages[c.page].id);
				if (read) page = read();
				if (!clusterPageValid(dag, c.page, page)) page.clear();
			}
			if (page.empty()) { ok = false; break; }
			const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
			for (uint32_t v = 0; v < c.vertexCount; ++v)
			{
				float p[3], n[3], uv[2];
				dag.vertex(c, v, p, n, uv);
				pos.insert(pos.end(), p, p + 3);
			}
			for (uint32_t t = 0; t < c.triangleCount; ++t)
			{
				uint32_t tri[3];
				dag.triangle(c, t, tri);
				for (uint32_t i : tri) idx.push_back(base + i);
			}
		}
		if (ok)
		{
			count(tris);
			return buildGiBvh(pos.data(), pos.size() / 3, 3, idx.data(), idx.size());
		}
	}
	count(full);
	// The two layouts the mesh uploads take: cooked = interleaved 8 floats (position first), loose = tightly packed positions.
	if (asset->cooked && !asset->interleaved.empty())
		return cache.build(meshId, asset->interleaved.data(), asset->vertexCount, 8, asset->indices.data(), asset->indices.size());
	if (!asset->vertices.empty())
		return cache.build(meshId, asset->vertices.data(), asset->vertices.size() / 3, 3, asset->indices.data(), asset->indices.size());
	return {};
}
} // namespace HE
