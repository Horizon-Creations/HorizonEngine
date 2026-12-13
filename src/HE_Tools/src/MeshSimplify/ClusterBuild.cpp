#include "ClusterBuild.h"
#include "ContentManager/ContentManager.h"
#include "ContentManager/HAsset.h"
#include "Diagnostics/Logger.h"

#include <meshoptimizer.h>
// clusterlod ships as a demo header of meshoptimizer (MIT); this is its one implementation TU.
#define CLUSTERLOD_IMPLEMENTATION
#include <clusterlod.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <limits>

namespace ClusterBuild
{
namespace
{
	struct Vtx { float p[3], n[3], uv[2]; };

	struct RawCluster
	{
		uint32_t group; int32_t refined; clodBounds bounds; uint32_t section;
		std::vector<uint32_t> indices;   // into the welded vertex array
	};

	// The mesh as one welded vertex array (identical position/normal/uv merged), raw or cooked form.
	void weld(const StaticMeshAsset& m, std::vector<Vtx>& verts, std::vector<uint32_t>& indices)
	{
		const size_t n = m.cooked ? m.vertexCount : m.vertices.size() / 3;
		std::vector<Vtx> src(n);
		for (size_t i = 0; i < n; ++i)
		{
			Vtx& v = src[i];
			if (m.cooked)
				std::memcpy(&v, &m.interleaved[i * 8], sizeof(Vtx));
			else
			{
				std::memcpy(v.p, &m.vertices[i * 3], sizeof(v.p));
				if (i * 3 + 2 < m.normals.size()) std::memcpy(v.n, &m.normals[i * 3], sizeof(v.n));
				else v.n[0] = v.n[1] = 0.0f, v.n[2] = 1.0f;
				if (i * 2 + 1 < m.uvs.size()) std::memcpy(v.uv, &m.uvs[i * 2], sizeof(v.uv));
				else v.uv[0] = v.uv[1] = 0.0f;
			}
		}
		std::vector<uint32_t> remap(n);
		const size_t unique = meshopt_generateVertexRemap(remap.data(), m.indices.data(), m.indices.size(), src.data(), n, sizeof(Vtx));
		verts.resize(unique);
		meshopt_remapVertexBuffer(verts.data(), src.data(), n, sizeof(Vtx), remap.data());
		indices.resize(m.indices.size());
		meshopt_remapIndexBuffer(indices.data(), m.indices.data(), m.indices.size(), remap.data());
	}
}

HE::ClusterMesh build(const StaticMeshAsset& mesh)
{
	HE::ClusterMesh out;
	out.sourceTriangles = static_cast<uint32_t>(mesh.indices.size() / 3);
	out.sourceVertices  = mesh.cooked ? mesh.vertexCount : static_cast<uint32_t>(mesh.vertices.size() / 3);
	if (mesh.indices.size() < 3) return out;

	std::vector<Vtx> verts;
	std::vector<uint32_t> indices;
	weld(mesh, verts, indices);
	const std::vector<MeshSection> sections = HE::meshSectionsOf(mesh);

	// A position used by more than one section is locked in every section's build: the borders between
	// material slots stay where they are, so the sections' cuts meet without a crack.
	std::vector<uint32_t> posRemap(verts.size());
	meshopt_generatePositionRemap(posRemap.data(), verts[0].p, verts.size(), sizeof(Vtx));
	std::vector<uint32_t> owner(verts.size(), UINT32_MAX);
	std::vector<unsigned char> lock(verts.size(), 0);
	for (uint32_t s = 0; s < sections.size(); ++s)
		for (uint32_t i = sections[s].indexOffset; i < sections[s].indexOffset + sections[s].indexCount; ++i)
		{
			uint32_t& o = owner[posRemap[indices[i]]];
			if (o == UINT32_MAX) o = s;
			else if (o != s) o = UINT32_MAX - 1;   // shared
		}
	for (size_t v = 0; v < verts.size(); ++v)
		if (owner[posRemap[v]] == UINT32_MAX - 1) lock[v] = meshopt_SimplifyVertex_Lock;

	// Same setup as meshoptimizer's own Nanite demo: normals steer the simplifier, UV seams are protected.
	const float attributeWeights[3] = { 0.5f, 0.5f, 0.5f };
	clodConfig config = clodDefaultConfig(128);
	config.optimize_bounds = true;   // tight culling spheres for simplified clusters too
	// A level's error against the SOURCE, not against the level it was simplified from: the chain's deviations add up
	// (triangle inequality), max(previous, current) alone let a cut sit up to twice its error off the mesh (measured on an
	// icosphere in test_cluster_build), which broke the renderer's one-pixel bound.
	config.simplify_error_merge_additive = 1.0f;

	std::vector<RawCluster> raw;
	for (uint32_t s = 0; s < sections.size(); ++s)
	{
		if (sections[s].indexCount < 3) continue;
		clodMesh cm{};
		cm.indices = indices.data() + sections[s].indexOffset;
		cm.index_count = sections[s].indexCount;
		cm.vertex_count = verts.size();
		cm.vertex_positions = verts[0].p;
		cm.vertex_positions_stride = sizeof(Vtx);
		cm.vertex_attributes = verts[0].n;
		cm.vertex_attributes_stride = sizeof(Vtx);
		cm.vertex_lock = lock.data();
		cm.attribute_weights = attributeWeights;
		cm.attribute_count = 3;
		cm.attribute_protect_mask = (1u << 3) | (1u << 4);   // u, v
		clodBuild(config, cm, [&](clodGroup group, const clodCluster* clusters, size_t count) -> int {
			const uint32_t id = static_cast<uint32_t>(out.groups.size());
			HE::ClusterMesh::Group g;
			std::memcpy(g.center, group.simplified.center, sizeof(g.center));
			g.radius = group.simplified.radius;
			g.error  = group.simplified.error;
			g.depth  = group.depth;
			out.groups.push_back(g);
			for (size_t i = 0; i < count; ++i)
			{
				RawCluster rc{ id, clusters[i].refined, clusters[i].bounds, s, {} };
				rc.indices.assign(clusters[i].indices, clusters[i].indices + clusters[i].index_count);
				raw.push_back(std::move(rc));
			}
			return static_cast<int>(id);
		});
	}

	// One position grid and one UV grid for the whole mesh; each cluster then stores only the bits its own extent
	// on them needs. Positions: 2^18 steps over the mesh's largest extent (0.04 mm at 10 m); UVs: a quarter texel
	// of a 4096 texture.
	float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
	for (const Vtx& v : verts)
		for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v.p[k]); hi[k] = std::max(hi[k], v.p[k]); }
	const float extent = std::max({ hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] });
	for (int k = 0; k < 3; ++k) out.posOrigin[k] = lo[k];
	out.posStep = extent > 0.0f ? extent / 262143.0f : 1.0f;
	out.uvStep  = 1.0f / 16384.0f;
	auto grid = [&](const Vtx& v, int k) {
		return k < 3 ? static_cast<int64_t>(std::llround((v.p[k] - out.posOrigin[k]) / out.posStep))
		             : static_cast<int64_t>(std::llround(v.uv[k - 3] / out.uvStep));
	};
	// shortcut: a cluster spanning 2^24 UV steps (1024 texture repeats) would need a coarser UV grid; such a mesh
	// builds no DAG (writeToFile reports it) instead of storing wrong UVs.
	bool tooWide = false;
	auto bitsFor = [](int64_t range) { uint8_t b = 0; while (b < 24 && (int64_t(1) << b) <= range) ++b; return b; };

	// Pages: whole groups, coarsest level first (every section's roots land in page 0, the page step 16 keeps
	// resident).
	std::vector<uint32_t> order(out.groups.size());
	for (uint32_t g = 0; g < order.size(); ++g) order[g] = g;
	std::stable_sort(order.begin(), order.end(), [&](uint32_t x, uint32_t y) { return out.groups[x].depth > out.groups[y].depth; });
	std::vector<std::vector<uint32_t>> groupClusters(out.groups.size());
	for (uint32_t c = 0; c < raw.size(); ++c) groupClusters[raw[c].group].push_back(c);
	out.clusters.resize(raw.size());
	std::vector<uint32_t> localVerts(256);
	std::vector<unsigned char> localTris(128 * 3);
	// Fills the cluster record and returns its vertex count (into localVerts/localTris).
	auto layout = [&](uint32_t c) {
		const RawCluster& rc = raw[c];
		HE::ClusterMesh::Cluster& dst = out.clusters[c];
		const size_t uniq = meshopt_extractMeshletIndices(localVerts.data(), localTris.data(), rc.indices.data(), rc.indices.size());
		dst.group = rc.group; dst.refined = rc.refined; dst.section = rc.section;
		std::memcpy(dst.center, rc.bounds.center, sizeof(dst.center));
		dst.radius = rc.bounds.radius;
		dst.vertexCount = static_cast<uint32_t>(uniq);
		dst.triangleCount = static_cast<uint32_t>(rc.indices.size() / 3);
		int64_t qmin[5], qmax[5];
		for (int k = 0; k < 5; ++k) { qmin[k] = INT64_MAX; qmax[k] = INT64_MIN; }
		for (size_t i = 0; i < uniq; ++i)
			for (int k = 0; k < 5; ++k)
			{
				const int64_t q = grid(verts[localVerts[i]], k);
				qmin[k] = std::min(qmin[k], q); qmax[k] = std::max(qmax[k], q);
			}
		for (int k = 0; k < 3; ++k) dst.origin[k] = static_cast<int32_t>(qmin[k]);
		for (int k = 0; k < 2; ++k) dst.uvOrigin[k] = static_cast<int32_t>(qmin[3 + k]);
		for (int k = 0; k < 5; ++k)
		{
			if (qmax[k] - qmin[k] >= (int64_t(1) << 24)) tooWide = true;
			dst.bits[k] = bitsFor(qmax[k] - qmin[k]);
		}
		return uniq;
	};
	auto put = [](std::vector<uint8_t>& bytes, uint64_t& bit, uint32_t v, uint32_t count) {
		for (uint32_t i = 0; i < count; ++i, ++bit)
			if ((v >> i) & 1u) bytes[bit >> 3] |= static_cast<uint8_t>(1u << (bit & 7));
	};
	out.pages.emplace_back();
	for (uint32_t gi : order)
	{
		size_t groupBytes = 0;
		for (uint32_t c : groupClusters[gi])
		{
			layout(c);
			groupBytes += HE::ClusterMesh::vertexBytes(out.clusters[c]) + HE::ClusterMesh::triangleBytes(out.clusters[c]);
		}
		if (!out.pages.back().empty() && out.pages.back().size() + groupBytes > HE::kClusterPageBytes) out.pages.emplace_back();
		const uint32_t page = static_cast<uint32_t>(out.pages.size() - 1);
		out.groups[gi].page = page;
		std::vector<uint8_t>& bytes = out.pages.back();
		for (uint32_t c : groupClusters[gi])
		{
			const size_t uniq = layout(c);
			HE::ClusterMesh::Cluster& dst = out.clusters[c];
			dst.page = page;
			dst.offset = static_cast<uint32_t>(bytes.size());
			bytes.resize(bytes.size() + HE::ClusterMesh::vertexBytes(dst), 0);
			uint64_t bit = uint64_t(dst.offset) * 8;
			for (size_t i = 0; i < uniq; ++i)
			{
				const Vtx& v = verts[localVerts[i]];
				for (int k = 0; k < 3; ++k) put(bytes, bit, static_cast<uint32_t>(grid(v, k) - dst.origin[k]), dst.bits[k]);
				for (int k = 0; k < 2; ++k) put(bytes, bit, static_cast<uint32_t>(grid(v, 3 + k) - dst.uvOrigin[k]), dst.bits[3 + k]);
				uint32_t o[2];
				HE::octEncode(v.n, o);
				put(bytes, bit, o[0], HE::kClusterNormalBits);
				put(bytes, bit, o[1], HE::kClusterNormalBits);
			}
			const size_t triStart = bytes.size();
			bytes.resize(triStart + HE::ClusterMesh::triangleBytes(dst), 0);
			bit = uint64_t(triStart) * 8;
			for (size_t i = 0; i < raw[c].indices.size(); ++i) put(bytes, bit, localTris[i], 7u);
		}
	}
	if (sections.size() > 65535) tooWide = true;   // the record's section index is a u16
	if (tooWide) { out.groups.clear(); out.clusters.clear(); out.pages.clear(); }
	return out;
}

HE::ClusterMesh build(const SkeletalMeshAsset& mesh)
{
	StaticMeshAsset s;
	s.vertices = mesh.vertices; s.normals = mesh.normals; s.uvs = mesh.uvs; s.indices = mesh.indices;
	s.sections = mesh.sections; s.materialPath = mesh.materialPath; s.materialId = mesh.materialId;
	return build(s);
}

bool writeToFile(const std::filesystem::path& contentRoot, const std::string& meshPath, std::string* error)
{
	auto fail = [&](const std::string& why) { if (error) *error = why; return false; };
	ContentManager cm(contentRoot.string());
	const HE::UUID id = cm.loadAsset(meshPath);
	const StaticMeshAsset* mesh = cm.getStaticMesh(id);
	const SkeletalMeshAsset* skin = mesh ? nullptr : cm.getSkeletalMesh(id);
	if (!mesh && !skin) return fail("not a static or skeletal mesh: " + meshPath);
	const HE::ClusterMesh dag = mesh ? build(*mesh) : build(*skin);
	if (dag.clusters.empty()) return fail("no triangles, or UVs repeating over 1024 times in one cluster: " + meshPath);
	const std::vector<uint8_t> bytes = HE::encodeClusterMesh(dag);

	const std::filesystem::path file = contentRoot / meshPath;
	HAsset::Reader r;
	if (!r.open(file.string())) return fail("cannot read " + file.string());
	HAsset::Writer w;
	for (const HAsset::Reader::Chunk& c : r.chunks())
		if (c.id != HAsset::CHUNK_CLOD) w.addChunk(c.id, c.data.data(), c.data.size());
	w.addChunk(HAsset::CHUNK_CLOD, bytes.data(), bytes.size());
	if (!w.write(file.string(), r.assetType())) return fail("cannot write " + file.string());
	HE_LOG_INFO(Tool, "%s", ("ClusterBuild: " + meshPath + ": " + std::to_string(dag.clusters.size()) + " clusters, "
		+ std::to_string(dag.groups.size()) + " groups, " + std::to_string(dag.pages.size()) + " pages, "
		+ std::to_string(bytes.size()) + " bytes").c_str());
	return true;
}

} // namespace ClusterBuild
