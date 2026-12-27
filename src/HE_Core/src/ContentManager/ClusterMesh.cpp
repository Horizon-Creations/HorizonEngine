#include "ContentManager/ClusterMesh.h"
#include "Hpak/HpakFormat.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace HE
{
namespace
{
	// Chunk layout (little-endian, all POD): u32 version (1), u32 sourceTriangles, u32 sourceVertices,
	// f32 posOrigin[3], f32 posStep, u32 groupCount, Group[groupCount], u32 clusterCount, Cluster[clusterCount],
	// u32 pageCount, then per page u32 size + bytes. Group and Cluster are written field by field (no padding;
	// a cluster's section is a u16 and its vertex and triangle counts are u8, as clusterlod's 128 caps allow).
	// Version 2: local indices packed to 7 bits. Version 3: same layout, a group's error is its distance from the source
	// (ClusterBuild's additive merge); a v2 chunk's errors are up to 2x too small, so it is dropped like a stale one.
	// Version 4: same layout again, built by ClusterDag (loose pieces keep their area, building parts really get coarser);
	// a v3 chunk still draws correctly, only with more triangles, so it loads.
	constexpr uint32_t kOldestVersion = 3;
	bool knownVersion(uint32_t v) { return v >= kOldestVersion && v <= kClusterMeshVersion; }

	template<typename T> void put(std::vector<uint8_t>& b, const T& v)
	{
		const auto* p = reinterpret_cast<const uint8_t*>(&v);
		b.insert(b.end(), p, p + sizeof(T));
	}
	struct In
	{
		const std::vector<uint8_t>& b;
		size_t o = 0;
		bool ok = true;
		template<typename T> T get()
		{
			T v{};
			if (!ok || b.size() - o < sizeof(T)) { ok = false; return v; }
			std::memcpy(&v, b.data() + o, sizeof(T));
			o += sizeof(T);
			return v;
		}
	};

	float clamp1(float v) { return std::min(1.0f, std::max(-1.0f, v)); }
}

void octEncode(const float n[3], uint32_t out[2])
{
	const float l1 = std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]);
	float x = l1 > 0.0f ? n[0] / l1 : 0.0f, y = l1 > 0.0f ? n[1] / l1 : 0.0f;
	if (n[2] < 0.0f)
	{
		const float ox = x, oy = y;
		x = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
		y = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
	}
	constexpr float m = float((1u << kClusterNormalBits) - 1u);
	out[0] = static_cast<uint32_t>(std::lround((clamp1(x) * 0.5f + 0.5f) * m));
	out[1] = static_cast<uint32_t>(std::lround((clamp1(y) * 0.5f + 0.5f) * m));
}

void octDecode(const uint32_t in[2], float n[3])
{
	constexpr float m = float((1u << kClusterNormalBits) - 1u);
	float x = in[0] / m * 2.0f - 1.0f, y = in[1] / m * 2.0f - 1.0f;
	const float z = 1.0f - std::fabs(x) - std::fabs(y);
	if (z < 0.0f)
	{
		const float ox = x;
		x = (1.0f - std::fabs(y)) * (ox >= 0.0f ? 1.0f : -1.0f);
		y = (1.0f - std::fabs(ox)) * (y >= 0.0f ? 1.0f : -1.0f);
	}
	const float l = std::sqrt(x * x + y * y + z * z);
	n[0] = x / l; n[1] = y / l; n[2] = z / l;
}

namespace
{
	uint32_t readBits(const uint8_t* p, uint64_t bit, uint32_t count)
	{
		uint32_t v = 0;
		for (uint32_t i = 0; i < count; ++i, ++bit)
			v |= static_cast<uint32_t>((p[bit >> 3] >> (bit & 7)) & 1u) << i;
		return v;
	}
}

void ClusterMesh::vertex(const Cluster& c, uint32_t v, float pos[3], float normal[3], float uv[2]) const
{
	const uint8_t* p = pages[c.page].data() + c.offset;
	uint64_t bit = uint64_t(v) * vertexBits(c);
	for (int k = 0; k < 3; ++k)
	{
		pos[k] = posOrigin[k] + static_cast<float>(static_cast<int64_t>(c.origin[k]) + readBits(p, bit, c.bits[k])) * posStep;
		bit += c.bits[k];
	}
	for (int k = 0; k < 2; ++k)
	{
		uv[k] = static_cast<float>(static_cast<int64_t>(c.uvOrigin[k]) + readBits(p, bit, c.bits[3 + k])) * uvStep;
		bit += c.bits[3 + k];
	}
	const uint32_t o[2] = { readBits(p, bit, kClusterNormalBits), readBits(p, bit + kClusterNormalBits, kClusterNormalBits) };
	octDecode(o, normal);
}

void ClusterMesh::triangle(const Cluster& c, uint32_t t, uint32_t out[3]) const
{
	const uint8_t* p = pages[c.page].data() + c.offset + vertexBytes(c);
	for (uint32_t k = 0; k < 3; ++k) out[k] = readBits(p, uint64_t(t * 3 + k) * 7u, 7u);
}

void ClusterMesh::vertexKey(const Cluster& c, uint32_t v, int64_t pos[3], int64_t uv[2], uint32_t normal[2]) const
{
	const uint8_t* p = pages[c.page].data() + c.offset;
	uint64_t bit = uint64_t(v) * vertexBits(c);
	for (int k = 0; k < 3; ++k) { pos[k] = int64_t(c.origin[k]) + readBits(p, bit, c.bits[k]); bit += c.bits[k]; }
	for (int k = 0; k < 2; ++k) { uv[k] = int64_t(c.uvOrigin[k]) + readBits(p, bit, c.bits[3 + k]); bit += c.bits[3 + k]; }
	normal[0] = readBits(p, bit, kClusterNormalBits);
	normal[1] = readBits(p, bit + kClusterNormalBits, kClusterNormalBits);
}

std::vector<uint32_t> clusterVertexSources(const ClusterMesh& cm, const float* positions, const float* normals,
                                           const float* uvs, size_t vertexCount)
{
	// ClusterBuild's quantisation (its `grid` and octEncode) of every source vertex, then a lookup per DAG vertex.
	struct Key
	{
		int64_t q[5]; uint32_t n[2];
		bool operator==(const Key& o) const { return std::memcmp(this, &o, sizeof(Key)) == 0; }
	};
	struct Hash
	{
		size_t operator()(const Key& k) const
		{
			uint64_t h = 1469598103934665603ull;
			for (int64_t v : k.q) h = (h ^ uint64_t(v)) * 1099511628211ull;
			for (uint32_t v : k.n) h = (h ^ v) * 1099511628211ull;
			return size_t(h);
		}
	};
	std::unordered_map<Key, uint32_t, Hash> byKey;
	byKey.reserve(vertexCount);
	for (size_t i = 0; i < vertexCount; ++i)
	{
		Key k{};
		for (int a = 0; a < 3; ++a) k.q[a] = std::llround((positions[i * 3 + a] - cm.posOrigin[a]) / cm.posStep);
		for (int a = 0; a < 2; ++a) k.q[3 + a] = uvs ? std::llround(uvs[i * 2 + a] / cm.uvStep) : 0;
		const float up[3] = { 0.0f, 0.0f, 1.0f };
		octEncode(normals ? &normals[i * 3] : up, k.n);
		byKey.try_emplace(k, static_cast<uint32_t>(i));   // the lowest index wins
	}
	std::vector<uint32_t> out;
	for (const ClusterMesh::Cluster& c : cm.clusters)
		for (uint32_t v = 0; v < c.vertexCount; ++v)
		{
			Key k{};
			cm.vertexKey(c, v, k.q, k.q + 3, k.n);
			const auto it = byKey.find(k);
			out.push_back(it != byKey.end() ? it->second : ~0u);
		}
	return out;
}

std::vector<std::vector<uint32_t>> ClusterMesh::coarserPages() const
{
	std::vector<std::vector<uint32_t>> need(pages.size());
	for (const Cluster& c : clusters)
	{
		if (c.refined < 0) continue;
		const uint32_t fine = groups[c.refined].page, coarse = groups[c.group].page;
		if (fine != coarse && std::find(need[fine].begin(), need[fine].end(), coarse) == need[fine].end())
			need[fine].push_back(coarse);
	}
	return need;
}

void ClusterMesh::closeResidency(std::vector<uint8_t>& resident) const
{
	resident.resize(pages.size(), 0);
	const std::vector<std::vector<uint32_t>> need = coarserPages();
	std::vector<uint32_t> todo;
	for (uint32_t p = 0; p < resident.size(); ++p) if (resident[p]) todo.push_back(p);
	while (!todo.empty())
	{
		const uint32_t p = todo.back();
		todo.pop_back();
		for (uint32_t q : need[p]) if (!resident[q]) { resident[q] = 1; todo.push_back(q); }
	}
}

std::vector<uint8_t> encodeClusterMesh(const ClusterMesh& cm)
{
	std::vector<uint8_t> b;
	put(b, cm.version); put(b, cm.sourceTriangles); put(b, cm.sourceVertices);
	for (float f : cm.posOrigin) put(b, f);
	put(b, cm.posStep); put(b, cm.uvStep);
	put(b, static_cast<uint32_t>(cm.groups.size()));
	for (const auto& g : cm.groups)
	{
		for (float f : g.center) put(b, f);
		put(b, g.radius); put(b, g.error); put(b, g.depth); put(b, g.page);
	}
	put(b, static_cast<uint32_t>(cm.clusters.size()));
	for (const auto& c : cm.clusters)
	{
		put(b, c.group); put(b, c.refined);
		for (float f : c.center) put(b, f);
		put(b, c.radius);
		for (int32_t i : c.origin) put(b, i);
		for (int32_t i : c.uvOrigin) put(b, i);
		for (uint8_t i : c.bits) put(b, i);
		put(b, static_cast<uint16_t>(c.section)); put(b, c.page); put(b, c.offset);
		put(b, static_cast<uint8_t>(c.vertexCount)); put(b, static_cast<uint8_t>(c.triangleCount));
	}
	put(b, static_cast<uint32_t>(cm.pages.size()));
	for (const auto& p : cm.pages)
	{
		put(b, static_cast<uint32_t>(p.size()));
		b.insert(b.end(), p.begin(), p.end());
	}
	return b;
}

uint32_t clusterMeshVersion(const std::vector<uint8_t>& bytes)
{
	In in{ bytes };
	return in.get<uint32_t>();
}

bool clusterMeshSource(const std::vector<uint8_t>& bytes, uint32_t& triangles, uint32_t& vertices)
{
	In in{ bytes };
	if (!knownVersion(in.get<uint32_t>())) return false;
	triangles = in.get<uint32_t>();
	vertices  = in.get<uint32_t>();
	return in.ok;
}

namespace
{
	// `bytes`: the cluster's page.
	bool clusterValid(const ClusterMesh::Cluster& c, const std::vector<uint8_t>& bytes)
	{
		for (uint8_t w : c.bits) if (w > 24) return false;
		if (c.vertexCount > 128) return false;
		const uint64_t end = uint64_t(c.offset) + ClusterMesh::vertexBytes(c) + ClusterMesh::triangleBytes(c);
		if (end > bytes.size()) return false;
		const uint8_t* p = bytes.data() + c.offset + ClusterMesh::vertexBytes(c);
		for (uint32_t k = 0; k < c.triangleCount * 3; ++k)
			if (readBits(p, uint64_t(k) * 7u, 7u) >= c.vertexCount) return false;
		return true;
	}
	bool clusterValid(const ClusterMesh& cm, const ClusterMesh::Cluster& c) { return clusterValid(c, cm.pages[c.page]); }
}

bool clusterPageValid(const ClusterMesh& cm, uint32_t page, const std::vector<uint8_t>& bytes)
{
	if (page >= cm.pages.size()) return false;
	for (const auto& c : cm.clusters)
		if (c.page == page && !clusterValid(c, bytes)) return false;
	return true;
}

bool decodeClusterMesh(const std::vector<uint8_t>& bytes, ClusterMesh& out)
{
	return decodeClusterMesh(bytes, out, false);
}

bool decodeClusterMesh(const std::vector<uint8_t>& bytes, ClusterMesh& out, bool partial)
{
	In in{ bytes };
	ClusterMesh cm;
	cm.version = in.get<uint32_t>();
	if (!knownVersion(cm.version)) return false;
	cm.sourceTriangles = in.get<uint32_t>(); cm.sourceVertices = in.get<uint32_t>();
	for (float& f : cm.posOrigin) f = in.get<float>();
	cm.posStep = in.get<float>(); cm.uvStep = in.get<float>();
	const uint32_t groupCount = in.get<uint32_t>();
	if (!in.ok || groupCount > bytes.size() / 28) return false;
	cm.groups.resize(groupCount);
	for (auto& g : cm.groups)
	{
		for (float& f : g.center) f = in.get<float>();
		g.radius = in.get<float>(); g.error = in.get<float>(); g.depth = in.get<int32_t>(); g.page = in.get<uint32_t>();
	}
	const uint32_t clusterCount = in.get<uint32_t>();
	if (!in.ok || clusterCount > bytes.size() / 65) return false;
	cm.clusters.resize(clusterCount);
	for (auto& c : cm.clusters)
	{
		c.group = in.get<uint32_t>(); c.refined = in.get<int32_t>();
		for (float& f : c.center) f = in.get<float>();
		c.radius = in.get<float>();
		for (int32_t& i : c.origin) i = in.get<int32_t>();
		for (int32_t& i : c.uvOrigin) i = in.get<int32_t>();
		for (uint8_t& i : c.bits) i = in.get<uint8_t>();
		c.section = in.get<uint16_t>(); c.page = in.get<uint32_t>(); c.offset = in.get<uint32_t>();
		c.vertexCount = in.get<uint8_t>(); c.triangleCount = in.get<uint8_t>();
	}
	const uint32_t pageCount = in.get<uint32_t>();
	if (!in.ok || pageCount > bytes.size() / 4) return false;
	cm.pages.resize(pageCount);
	for (auto& p : cm.pages)
	{
		const uint32_t n = in.get<uint32_t>();
		if (!in.ok || bytes.size() - in.o < n) return false;
		p.assign(bytes.begin() + static_cast<std::ptrdiff_t>(in.o), bytes.begin() + static_cast<std::ptrdiff_t>(in.o + n));
		in.o += n;
	}
	if (!in.ok) return false;
	for (const auto& g : cm.groups)
		if (g.page >= pageCount) return false;
	for (const auto& c : cm.clusters)
	{
		if (c.group >= groupCount || c.page >= pageCount) return false;
		if (c.refined >= static_cast<int32_t>(groupCount) || c.refined < -1) return false;
		if (partial && cm.pages[c.page].empty()) continue;
		if (!clusterValid(cm, c)) return false;
	}
	out = std::move(cm);
	return true;
}

HE::UUID clusterPageId(const HE::UUID& mesh, uint32_t page)
{
	const uint64_t key[4] = { mesh.hi, mesh.lo, page, 0x47504c43u /* CLPG */ };
	const auto* b = reinterpret_cast<const uint8_t*>(key);
	uint64_t salted[4] = { key[0] ^ 0x9e3779b97f4a7c15ull, key[1], key[2], key[3] };
	return HE::UUID{ Hpak::hash64(b, sizeof(key)), Hpak::hash64(reinterpret_cast<const uint8_t*>(salted), sizeof(salted)) };
}

uint64_t clusterPageHash(const std::vector<uint8_t>& bytes) { return Hpak::hash64(bytes.data(), bytes.size()); }

bool splitClusterPages(const std::vector<uint8_t>& clod, const HE::UUID& mesh, std::vector<uint8_t>& cldh,
                       std::vector<std::pair<HE::UUID, std::vector<uint8_t>>>& pages)
{
	ClusterMesh cm;
	if (!decodeClusterMesh(clod, cm)) return false;
	std::vector<uint8_t> roots(cm.pages.size(), 0);
	for (const ClusterMesh::Group& g : cm.groups) if (g.error >= 3.0e38f) roots[g.page] = 1;
	cm.closeResidency(roots);
	std::vector<ClusterPageRef> refs(cm.pages.size());
	std::vector<std::pair<HE::UUID, std::vector<uint8_t>>> out;
	for (uint32_t p = 0; p < cm.pages.size(); ++p)
	{
		if (roots[p]) continue;
		refs[p] = { clusterPageId(mesh, p), static_cast<uint32_t>(cm.pages[p].size()), clusterPageHash(cm.pages[p]) };
		out.emplace_back(refs[p].id, std::move(cm.pages[p]));
		cm.pages[p].clear();
	}
	if (out.empty()) return false;
	cldh = encodeClusterHead(encodeClusterMesh(cm), refs);
	pages = std::move(out);
	return true;
}

std::vector<uint8_t> encodeClusterHead(const std::vector<uint8_t>& head, const std::vector<ClusterPageRef>& refs)
{
	std::vector<uint8_t> b;
	put(b, static_cast<uint32_t>(head.size()));
	b.insert(b.end(), head.begin(), head.end());
	put(b, static_cast<uint32_t>(refs.size()));
	for (const ClusterPageRef& r : refs) { put(b, r.id.hi); put(b, r.id.lo); put(b, r.size); put(b, r.hash); }
	return b;
}

bool decodeClusterHead(const std::vector<uint8_t>& cldh, std::vector<uint8_t>& head, std::vector<ClusterPageRef>& refs)
{
	In in{ cldh };
	const uint32_t n = in.get<uint32_t>();
	if (!in.ok || cldh.size() - in.o < n) return false;
	std::vector<uint8_t> h(cldh.begin() + static_cast<std::ptrdiff_t>(in.o), cldh.begin() + static_cast<std::ptrdiff_t>(in.o + n));
	in.o += n;
	const uint32_t count = in.get<uint32_t>();
	if (!in.ok || count > (cldh.size() - in.o) / 28) return false;
	std::vector<ClusterPageRef> r(count);
	for (ClusterPageRef& x : r) { x.id.hi = in.get<uint64_t>(); x.id.lo = in.get<uint64_t>(); x.size = in.get<uint32_t>(); x.hash = in.get<uint64_t>(); }
	if (!in.ok) return false;
	head = std::move(h);
	refs = std::move(r);
	return true;
}

std::atomic<bool>& clusterLodActive()
{
	static std::atomic<bool> active{ false };
	return active;
}

} // namespace HE
