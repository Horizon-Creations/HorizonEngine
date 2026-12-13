#include "ContentManager/ClusterMesh.h"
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
	constexpr uint32_t kVersion = 3;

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
	put(b, kVersion); put(b, cm.sourceTriangles); put(b, cm.sourceVertices);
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

bool clusterMeshSource(const std::vector<uint8_t>& bytes, uint32_t& triangles, uint32_t& vertices)
{
	In in{ bytes };
	if (in.get<uint32_t>() != kVersion) return false;
	triangles = in.get<uint32_t>();
	vertices  = in.get<uint32_t>();
	return in.ok;
}

bool decodeClusterMesh(const std::vector<uint8_t>& bytes, ClusterMesh& out)
{
	In in{ bytes };
	ClusterMesh cm;
	if (in.get<uint32_t>() != kVersion) return false;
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
		for (uint8_t w : c.bits) if (w > 24) return false;
		if (c.vertexCount > 128) return false;
		const uint64_t end = uint64_t(c.offset) + ClusterMesh::vertexBytes(c) + ClusterMesh::triangleBytes(c);
		if (end > cm.pages[c.page].size()) return false;
		for (uint32_t t = 0; t < c.triangleCount; ++t)
		{
			uint32_t idx[3];
			cm.triangle(c, t, idx);
			if (idx[0] >= c.vertexCount || idx[1] >= c.vertexCount || idx[2] >= c.vertexCount) return false;
		}
	}
	out = std::move(cm);
	return true;
}

std::atomic<bool>& clusterLodActive()
{
	static std::atomic<bool> active{ false };
	return active;
}

} // namespace HE
