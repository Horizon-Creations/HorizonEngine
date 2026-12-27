#include "doctest.h"
#include "TestFsUtil.h"
#include "ClusterBuild.h"
#include <HorizonRendering/ClusterArena.h>
#include <HorizonRendering/GiBvh.h>
#include <ContentManager/ClusterMesh.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/HAsset.h>
#include <Hpak/HpakWriter.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

// gpu-driven step 11: the offline cluster LOD build and its chunk.
namespace
{
	// setenv/unsetenv are POSIX, MSVC has none of them: _putenv_s there (an empty value removes the variable).
	void setTestEnv(const char* name, const char* value)
	{
#ifdef _WIN32
		_putenv_s(name, value);
#else
		setenv(name, value, 1);
#endif
	}
	void clearTestEnv(const char* name)
	{
#ifdef _WIN32
		_putenv_s(name, "");
#else
		unsetenv(name);
#endif
	}

	// An icosphere of 20 * 4^level triangles; `bumps` dents it so the simplifier has error to measure.
	StaticMeshAsset icosphere(int level, bool bumps = true)
	{
		const float t = (1.0f + std::sqrt(5.0f)) / 2.0f;
		std::vector<float> v = { -1,t,0, 1,t,0, -1,-t,0, 1,-t,0, 0,-1,t, 0,1,t, 0,-1,-t, 0,1,-t, t,0,-1, t,0,1, -t,0,-1, -t,0,1 };
		std::vector<uint32_t> f = { 0,11,5, 0,5,1, 0,1,7, 0,7,10, 0,10,11, 1,5,9, 5,11,4, 11,10,2, 10,7,6, 7,1,8,
			3,9,4, 3,4,2, 3,2,6, 3,6,8, 3,8,9, 4,9,5, 2,4,11, 6,2,10, 8,6,7, 9,8,1 };
		for (int l = 0; l < level; ++l)
		{
			std::map<std::pair<uint32_t, uint32_t>, uint32_t> mid;
			auto m = [&](uint32_t a, uint32_t b) {
				auto key = std::minmax(a, b);
				if (auto it = mid.find(key); it != mid.end()) return it->second;
				const uint32_t id = static_cast<uint32_t>(v.size() / 3);
				for (int k = 0; k < 3; ++k) v.push_back((v[a * 3 + k] + v[b * 3 + k]) * 0.5f);
				return mid[key] = id;
			};
			std::vector<uint32_t> nf;
			for (size_t i = 0; i < f.size(); i += 3)
			{
				const uint32_t a = f[i], b = f[i + 1], c = f[i + 2], ab = m(a, b), bc = m(b, c), ca = m(c, a);
				nf.insert(nf.end(), { a,ab,ca, b,bc,ab, c,ca,bc, ab,bc,ca });
			}
			f.swap(nf);
		}
		StaticMeshAsset mesh;
		mesh.type = HE::AssetType::StaticMesh; mesh.name = "ico"; mesh.path = "ico.hasset";
		for (size_t i = 0; i < v.size(); i += 3)
		{
			const float l = std::sqrt(v[i] * v[i] + v[i + 1] * v[i + 1] + v[i + 2] * v[i + 2]);
			const float nx = v[i] / l, ny = v[i + 1] / l, nz = v[i + 2] / l;
			const float r = bumps ? 1.0f + 0.05f * std::sin(9.0f * nx) * std::cos(7.0f * ny + 3.0f * nz) : 1.0f;
			mesh.vertices.insert(mesh.vertices.end(), { nx * r, ny * r, nz * r });
			mesh.normals.insert(mesh.normals.end(), { nx, ny, nz });
			mesh.uvs.insert(mesh.uvs.end(), { nx * 0.5f + 0.5f, ny * 0.5f + 0.5f });
		}
		mesh.indices = f;
		return mesh;
	}

	using Pos = std::tuple<float, float, float>;
	using Tri = std::array<Pos, 3>;

	std::vector<Tri> cut(const HE::ClusterMesh& cm, float threshold)
	{
		std::vector<Tri> tris;
		for (const auto& c : cm.clusters)
		{
			if (!cm.selected(c, threshold)) continue;
			for (uint32_t t = 0; t < c.triangleCount; ++t)
			{
				uint32_t idx[3];
				cm.triangle(c, t, idx);
				Tri tri;
				for (int k = 0; k < 3; ++k)
				{
					float p[3], n[3], uv[2];
					cm.vertex(c, idx[k], p, n, uv);
					tri[k] = { p[0], p[1], p[2] };
				}
				tris.push_back(tri);
			}
		}
		return tris;
	}

	// Edges used by exactly one triangle (by decoded position): a closed surface has none.
	size_t openEdges(const std::vector<Tri>& tris)
	{
		std::map<std::pair<Pos, Pos>, int> use;
		for (const Tri& t : tris)
			for (int e = 0; e < 3; ++e)
			{
				const Pos a = t[e], b = t[(e + 1) % 3];
				if (a == b) continue;
				++use[std::minmax(a, b)];
			}
		size_t open = 0;
		for (const auto& [e, n] : use) open += n == 1;
		return open;
	}
}

TEST_CASE("ClusterBuild: the source cut is the mesh, the DAG is monotonic, cuts of a closed mesh stay closed")
{
	const StaticMeshAsset mesh = icosphere(5);   // 20480 triangles
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	REQUIRE(!cm.clusters.empty());
	CHECK(cm.sourceTriangles == 20480);

	// Below every error: exactly the source triangles, at their positions within the grid.
	const std::vector<Tri> source = cut(cm, -1.0f);
	CHECK(source.size() == 20480);
	const float tol = cm.posStep;   // half a step per axis, rounded up
	std::set<std::array<long long, 3>> want;
	auto key = [&](float x, float y, float z) {
		return std::array<long long, 3>{ std::llround(x / tol), std::llround(y / tol), std::llround(z / tol) };
	};
	for (size_t i = 0; i < mesh.vertices.size(); i += 3) want.insert(key(mesh.vertices[i], mesh.vertices[i + 1], mesh.vertices[i + 2]));
	size_t off = 0;
	for (const Tri& t : source)
		for (const Pos& p : t)
		{
			bool near = false;
			for (int dx = -1; dx <= 1 && !near; ++dx) for (int dy = -1; dy <= 1 && !near; ++dy) for (int dz = -1; dz <= 1 && !near; ++dz)
			{
				auto k = key(std::get<0>(p), std::get<1>(p), std::get<2>(p));
				k[0] += dx; k[1] += dy; k[2] += dz;
				near = want.count(k) > 0;
			}
			off += !near;
		}
	CHECK(off == 0);
	CHECK(openEdges(source) == 0);
	CHECK(openEdges(std::vector<Tri>(source.begin() + 1, source.end())) == 3);   // the checker sees a hole

	// Monotonic along `refined`: the coarser group's error and sphere contain the finer one's.
	size_t bad = 0;
	int maxDepth = 0;
	for (const auto& c : cm.clusters)
	{
		maxDepth = std::max(maxDepth, cm.groups[c.group].depth);
		if (c.refined < 0) continue;
		const auto& fine = cm.groups[c.refined];
		const auto& coarse = cm.groups[c.group];
		if (coarse.error < fine.error) ++bad;
		const float d = std::sqrt(std::pow(coarse.center[0] - fine.center[0], 2.0f) + std::pow(coarse.center[1] - fine.center[1], 2.0f)
		                          + std::pow(coarse.center[2] - fine.center[2], 2.0f));
		if (d + fine.radius > coarse.radius * 1.0001f + 1e-5f) ++bad;
	}
	CHECK(bad == 0);
	CHECK(maxDepth >= 4);

	// Every cut is closed and gets coarser as the threshold grows.
	size_t last = source.size();
	for (float t : { 0.0005f, 0.002f, 0.01f, 0.05f, 1.0f })
	{
		const std::vector<Tri> tris = cut(cm, t);
		INFO("threshold " << t << ": " << tris.size() << " triangles");
		CHECK(openEdges(tris) == 0);
		CHECK(tris.size() <= last);
		last = tris.size();
	}
	CHECK(last < 1000);

	// Pages: none over the limit, every group's clusters in its page.
	for (const auto& p : cm.pages) CHECK(p.size() <= HE::kClusterPageBytes);
	for (const auto& c : cm.clusters) CHECK(c.page == cm.groups[c.group].page);
	// A page needs only earlier pages (step 16 loads a page's needs first; no cycles), the roots are on the first.
	const auto need = cm.coarserPages();
	size_t later = 0;
	for (uint32_t p = 0; p < need.size(); ++p) for (uint32_t q : need[p]) later += q >= p;
	CHECK(later == 0);
	for (const auto& g : cm.groups) if (g.error >= 3.0e38f) CHECK(g.page == 0);
}

// gpu-driven step 16: a cut over the resident pages only, the coarser side closed, stays closed; a missing page's
// clusters never draw; everything resident is today's cut.
TEST_CASE("ClusterBuild: a cut over partly resident pages is closed and draws coarser instead of holes")
{
    const StaticMeshAsset mesh = icosphere(6);   // 81920 triangles: several pages
    const HE::ClusterMesh cm = ClusterBuild::build(mesh);
    REQUIRE(cm.pages.size() >= 3);
    auto cutIn = [&](float t, const std::vector<uint8_t>& res, size_t* missingDrawn) {
        std::vector<Tri> tris;
        for (const auto& c : cm.clusters)
        {
            if (!cm.selectedResident(c, t, res)) continue;
            if (missingDrawn && !res[c.page]) ++*missingDrawn;
            for (uint32_t k = 0; k < c.triangleCount; ++k)
            {
                uint32_t idx[3];
                cm.triangle(c, k, idx);
                Tri tri;
                for (int j = 0; j < 3; ++j) { float p[3], n[3], uv[2]; cm.vertex(c, idx[j], p, n, uv); tri[j] = { p[0], p[1], p[2] }; }
                tris.push_back(tri);
            }
        }
        return tris;
    };
    const std::vector<uint8_t> all(cm.pages.size(), 1);
    for (float t : { -1.0f, 0.0005f, 0.01f })
        CHECK(cutIn(t, all, nullptr).size() == cut(cm, t).size());

    // The roots alone (a page holding a never-replaced group) and random sets, closed toward the coarse side.
    std::vector<uint8_t> roots(cm.pages.size(), 0);
    for (const auto& g : cm.groups) if (g.error >= 3.0e38f) roots[g.page] = 1;
    cm.closeResidency(roots);
    uint32_t seed = 7;
    std::vector<std::vector<uint8_t>> sets = { roots };
    for (int s = 0; s < 6; ++s)
    {
        std::vector<uint8_t> r = roots;
        for (auto& b : r) { seed = seed * 1664525u + 1013904223u; b |= (seed >> 28) & 1u; }
        cm.closeResidency(r);
        sets.push_back(r);
    }
    for (const auto& r : sets)
        for (float t : { -1.0f, 0.0005f, 0.01f, 1.0f })
        {
            size_t missing = 0;
            const std::vector<Tri> tris = cutIn(t, r, &missing);
            INFO("threshold " << t << ", " << std::count(r.begin(), r.end(), 1) << " of " << r.size() << " pages: " << tris.size() << " triangles");
            CHECK(!tris.empty());
            CHECK(missing == 0);
            CHECK(openEdges(tris) == 0);
            CHECK(tris.size() <= cut(cm, t).size());   // never finer than the full cut
        }
    // Not closed: a fine page without its coarser one leaves a hole somewhere (the checker sees it), so the rule needs the closure.
    bool sawHole = false;
    for (uint32_t p = 0; p < cm.pages.size() && !sawHole; ++p)
    {
        std::vector<uint8_t> r(cm.pages.size(), 1);
        r[p] = 0;   // drop one page, keep the finer ones that need it
        bool needed = false;
        const auto need = cm.coarserPages();
        for (uint32_t q = 0; q < need.size(); ++q) needed |= q != p && std::find(need[q].begin(), need[q].end(), p) != need[q].end();
        if (needed) sawHole = openEdges(cutIn(0.0005f, r, nullptr)) > 0 || cutIn(0.0005f, r, nullptr).empty();
    }
    CHECK(sawHole);
}

namespace
{
	// The kernels' rule over a streamed arena (ClusterArena::selectRecord on plain errors): the triangles drawn from its
	// pools, and the feedback bits the camera's select would write.
	std::vector<Tri> arenaCut(const HE::ClusterArena& A, const HE::ClusterArena::Mesh& m, float t,
	                          std::vector<uint32_t>& used, std::vector<uint32_t>& wanted, size_t& drawnMissing)
	{
		std::vector<Tri> tris;
		used.assign((A.pageCount() + 31) / 32, 0u);
		wanted.assign(used.size(), 0u);
		for (uint32_t k = 0; k < m.clusterCount; ++k)
		{
			const uint8_t* rec = A.records.data() + size_t(m.clusterFirst + k) * HE::ClusterArena::kRecordBytes;
			uint32_t page, first, n;
			std::memcpy(&page, rec + 18 * 4, 4);
			std::memcpy(&first, rec + 14 * 4, 4);
			std::memcpy(&n, rec + 15 * 4, 4);
			bool want = false;
			const bool drawn = HE::ClusterArena::selectRecord(rec, t, &want);
			if (want) wanted[page / 32] |= 1u << (page % 32);
			if (!drawn) continue;
			used[page / 32] |= 1u << (page % 32);
			drawnMissing += !A.pages()[page].resident;
			for (uint32_t j = 0; j < n; ++j)
			{
				Tri tri;
				for (int c = 0; c < 3; ++c)
				{
					const float* v = &A.verts[size_t(A.indices[first + j * 3 + c]) * 8];
					tri[c] = { v[0], v[1], v[2] };
				}
				tris.push_back(tri);
			}
		}
		return tris;
	}
}

// gpu-driven step 16: the streamed arena under a small budget. Every frame's cut from the pools is closed and never
// draws a missing page, the resident set stays closed toward the coarse side, resident ranges never overlap, pages
// leave and come back as the threshold moves, and a held threshold settles with nothing left wanted.
TEST_CASE("ClusterArena: streamed pages under a small budget stay crack-free, evict and settle")
{
	StaticMeshAsset mesh = icosphere(6);
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	mesh.clusters = HE::encodeClusterMesh(cm);
	const HE::UUID id{ 16, 16 };

	size_t fullBytes = 0;
	{   // A budget that holds it: everything resident, the same cut as without streaming.
		setTestEnv("HE_CLUSTER_POOL_MB", "4096");
		HE::ClusterArena A;
		const HE::ClusterArena::Mesh* m = A.ensure(id, &mesh);
		REQUIRE(m);
		CHECK(A.stream.on);
		CHECK(A.stream.resident == cm.pages.size());
		std::vector<uint32_t> u, w;
		for (float t : { -1.0f, 0.0005f, 0.01f })
		{
			size_t miss = 0;
			const std::vector<Tri> tris = arenaCut(A, *m, t, u, w, miss);
			CHECK(tris.size() == cut(cm, t).size());
			CHECK(openEdges(tris) == 0);
			CHECK(std::count(w.begin(), w.end(), 0u) == long(w.size()));
		}
		for (const auto& p : A.pages()) fullBytes += size_t(p.vertCount) * 32 + size_t(p.idxCount) * 4;
	}

	// Two meshes (the DAG's pages go by level, so one mesh's fine cut needs nearly all of it: the budget is between
	// meshes): room for one whole and the other's coarse pages. The camera goes near one, then the other. 1.4x was
	// enough for the DAG Apple clang builds but not for Linux's (other float rounding in the simplifier, other page
	// sizes): the pool stood full with one page wanted (CI 2026-12-13); 1.5x keeps the budget below two meshes.
	const std::string mb = std::to_string(double(fullBytes) * 1.5 / 1048576.0);
	setTestEnv("HE_CLUSTER_POOL_MB", mb.c_str());
	HE::ClusterArena A;
	const HE::ClusterArena::Mesh* ma = A.ensure(id, &mesh);
	const HE::ClusterArena::Mesh* mbm = A.ensure(HE::UUID{ 16, 17 }, &mesh);
	clearTestEnv("HE_CLUSTER_POOL_MB");
	REQUIRE(ma); REQUIRE(mbm);
	INFO("budget " << mb << " MB, " << A.stream.resident << " of " << A.pageCount() << " pages resident at first");
	CHECK(A.stream.resident < A.pageCount());
	size_t openBad = 0, missingDrawn = 0, closureBad = 0, overlap = 0, overBudget = 0, walkMissed = 0, walkTested = 0, walkAll = 0;
	// The kernels' walk (cluster_select.comp stages 1 and 2) on plain errors: it must reach every cluster that is drawn or wanted.
	auto walk = [&](const HE::ClusterArena::Mesh& m, float t) {
		std::vector<uint8_t> reached(m.clusterCount, 0);
		for (uint32_t n = m.nodeFirst; n < m.nodeFirst + m.nodeCount; ++n)
		{
			++walkTested;
			const HE::ClusterArena::Node& top = A.nodes[n];
			if (!HE::ClusterArena::keepNode(top, t)) continue;
			for (uint32_t g = top.first; g < top.first + (top.count & 0xFFFFu); ++g)
			{
				++walkTested;
				const HE::ClusterArena::Node& group = A.nodes[g];
				if (!HE::ClusterArena::keepNode(group, t)) continue;
				for (uint32_t c = group.first; c < group.first + (group.count & 0xFFFFu); ++c, ++walkTested) reached[c - m.clusterFirst] = 1;
			}
		}
		walkAll += m.clusterCount;
		for (uint32_t k = 0; k < m.clusterCount; ++k)
		{
			bool want = false;
			const bool drawn = HE::ClusterArena::selectRecord(A.records.data() + size_t(m.clusterFirst + k) * HE::ClusterArena::kRecordBytes, t, &want);
			walkMissed += (drawn || want) && !reached[k];
		}
	};
	auto check = [&](float ta, float tb) {
		walk(*ma, ta); walk(*mbm, tb);
		std::vector<uint32_t> u, w, u2, w2;
		const std::vector<Tri> a = arenaCut(A, *ma, ta, u, w, missingDrawn), b = arenaCut(A, *mbm, tb, u2, w2, missingDrawn);
		for (size_t k = 0; k < u.size(); ++k) { u[k] |= u2[k]; w[k] |= w2[k]; }
		openBad += openEdges(a) != 0 || a.empty() || openEdges(b) != 0 || b.empty();
		const auto& P = A.pages();
		std::vector<std::pair<uint32_t, uint32_t>> vr, ir;
		for (const auto& p : P)
		{
			if (!p.resident) continue;
			for (uint32_t q : p.needs) closureBad += !P[q].resident;
			vr.push_back({ p.vertFirst, p.vertCount });
			ir.push_back({ p.idxFirst, p.idxCount });
		}
		for (const auto* m : { ma, mbm })
			for (uint32_t s = 0; s < m->lod0First.size(); ++s) ir.push_back({ m->lod0First[s], m->lod0Count[s] });
		for (auto* r : { &vr, &ir })
		{
			std::sort(r->begin(), r->end());
			for (size_t k = 1; k < r->size(); ++k) overlap += (*r)[k - 1].first + (*r)[k - 1].second > (*r)[k].first;
		}
		overBudget += A.poolBytes() > A.stream.budgetBytes + (size_t(1) << 20);   // + the forced roots
		A.tick(u.data(), w.data(), u.size());
		return std::count_if(w.begin(), w.end(), [](uint32_t x) { return x != 0; });
	};
	// Near one, near the other, three times, each held until nothing is wanted; then a sweep over both at once.
	const float fine = 0.0002f, far = 1.0f;
	long left = 0;
	int worst = 0;
	for (int round = 0; round < 6; ++round)
	{
		int frames = 0;
		for (; frames < 400; ++frames) if ((left = round % 2 ? check(far, fine) : check(fine, far)) == 0 && frames > 10) break;
		worst = std::max(worst, frames);
		CHECK(left == 0);
	}
	const float sweep[] = { 0.0002f, 0.0005f, 0.001f, 0.003f, 0.01f, 0.03f, 0.1f, 1.0f };
	for (int k = 0; k < 16; ++k)
		for (int f = 0; f < 12; ++f) check(sweep[k < 8 ? 7 - k : k - 8], sweep[k < 8 ? k : 15 - k]);
	MESSAGE("streamed arena: " << A.stream.loads << " loads, " << A.stream.evictions << " evictions, " << A.stream.starved
	        << " starved, settled within " << worst << " frames, pools " << A.poolBytes() / 1048576.0 << " of " << mb << " MB");
	MESSAGE("the walk tested " << walkTested << " nodes, groups and clusters where a plain loop tests " << walkAll);
	CHECK(walkMissed == 0);
	CHECK(walkTested < walkAll / 2);
	// Every sphere below a node lies inside the node's.
	size_t outside = 0;
	auto inside = [](const float* o, const float* i) {
		const float d[3] = { i[0] - o[0], i[1] - o[1], i[2] - o[2] };
		return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + i[3] <= o[3] * 1.0001f + 1e-5f;
	};
	for (uint32_t n = ma->nodeFirst; n < ma->nodeFirst + ma->nodeCount; ++n)
		for (uint32_t g = A.nodes[n].first; g < A.nodes[n].first + (A.nodes[n].count & 0xFFFFu); ++g)
		{
			outside += !inside(A.nodes[n].cull, A.nodes[g].cull) || !inside(A.nodes[n].self, A.nodes[g].self) || !inside(A.nodes[n].finer, A.nodes[g].finer);
			for (uint32_t c = A.nodes[g].first; c < A.nodes[g].first + (A.nodes[g].count & 0xFFFFu); ++c)
				outside += !inside(A.nodes[g].cull, reinterpret_cast<const float*>(A.records.data() + size_t(c) * HE::ClusterArena::kRecordBytes));
		}
	CHECK(outside == 0);
	CHECK(openBad == 0);
	CHECK(missingDrawn == 0);
	CHECK(closureBad == 0);
	CHECK(overlap == 0);
	CHECK(overBudget == 0);
	CHECK(A.stream.evictions > 0);
}

// gpu-driven step 24: a page load's growth must not copy the pools on the main thread (it cost 1.5-2.7 ms in a witness game), so
// appending a streamed DAG reserves the size of all its pages (capacity only: what stays paged out is never touched).
TEST_CASE("ClusterArena: appending a streamed DAG reserves its pages' whole size in the pools")
{
	StaticMeshAsset mesh = icosphere(6);
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	mesh.clusters = HE::encodeClusterMesh(cm);
	size_t nv = 0, ni = 0;
	for (const HE::ClusterMesh::Cluster& c : cm.clusters) { nv += size_t(c.vertexCount) * 8; ni += size_t(c.triangleCount) * 3; }
	setTestEnv("HE_CLUSTER_POOL_MB", "4096");
	HE::ClusterArena A;
	REQUIRE(A.ensure(HE::UUID{ 16, 40 }, &mesh));
	clearTestEnv("HE_CLUSTER_POOL_MB");
	CHECK(A.verts.capacity() >= nv);
	CHECK(A.indices.capacity() >= ni);
}

// gpu-driven step 49: the rays meet the DAG's cut at 2 cm instead of every source triangle. They start 5 cm off the drawn
// surface, so the stand-in must not shadow the mesh it stands for, and must still stop what the mesh stops.
TEST_CASE("GiBvh: a mesh with a DAG is traced as its cut, which shadows nothing the full mesh does not")
{
	StaticMeshAsset mesh = icosphere(6, /*bumps=*/false);   // convex: nothing but the surface itself could shadow it
	mesh.clusters = HE::encodeClusterMesh(ClusterBuild::build(mesh));
	const size_t full = mesh.indices.size() / 3;
	const std::vector<float> pos = mesh.vertices, nrm = mesh.normals;
	ContentManager cm(".");
	const HE::UUID id = cm.registerStaticMesh(std::move(mesh));
	HE::GiBvhRefitCache cache;
	const HE::GiBvh whole = HE::buildGiMeshBvh(cm, id, cache, 0.0f), cut = HE::buildGiMeshBvh(cm, id, cache, 0.02f);
	CHECK(whole.triangles.size() == full);
	REQUIRE(!cut.triangles.empty());
	CHECK(cut.triangles.size() * 4 < full);
	size_t shadowed = 0, leaks = 0, rays = 0;
	for (size_t v = 0; v + 2 < pos.size(); v += 3 * 7)
	{
		const glm::vec3 p(pos[v], pos[v + 1], pos[v + 2]), n(nrm[v], nrm[v + 1], nrm[v + 2]);
		const glm::vec3 side = glm::normalize(glm::cross(n, std::abs(n.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
		float t; uint32_t tri;
		for (const float tilt : { 0.0f, 0.5f, 3.0f })   // up to a sun near the horizon
		{
			++rays;
			shadowed += HE::giBvhIntersect(cut, p + n * 0.05f, glm::normalize(n + side * tilt), 0.02f, 1.0e4f, true, t, tri);
			leaks    += !HE::giBvhIntersect(cut, p + n * 0.05f, glm::normalize(-n + side * tilt * 0.1f), 0.02f, 1.0e4f, true, t, tri);
		}
	}
	CHECK(rays > 1000);
	CHECK(shadowed == 0);
	CHECK(leaks == 0);
}

// gpu-driven step 16d: a packed mesh's DAG with its pages apart. The pack writes the head (CHUNK_CLDH) and one entry per
// page outside the roots' closure; the game's arena reads them through the mount as the cut wants them, checks each, and
// the cut stays closed while they arrive. A re-save writes the head back as CLDH, never as a CLOD with empty pages.
TEST_CASE("ClusterArena: a pool that streams up to its budget grows in few steps")
{
	// Each growth makes the backend upload the whole arena; page by page near the budget it was one every frame.
	StaticMeshAsset mesh = icosphere(6);
	mesh.clusters = HE::encodeClusterMesh(ClusterBuild::build(mesh));
	size_t worst = 0;
	for (int mb = 40; mb <= 64; mb += 4)
	{
		setTestEnv("HE_CLUSTER_POOL_MB", std::to_string(mb).c_str());
		HE::ClusterArena A;
		for (uint64_t k = 0; k < 16; ++k) A.ensure(HE::UUID{ 16, 20 + k }, &mesh);
		clearTestEnv("HE_CLUSTER_POOL_MB");
		const std::vector<uint32_t> want((A.pageCount() + 31) / 32, ~0u);
		size_t grew = 0;
		for (int frame = 0; frame < 300; ++frame)
		{
			A.dirty = false;
			A.tick(want.data(), want.data(), want.size());
			grew += A.dirty;
		}
		worst = std::max(worst, grew);
		CHECK(A.stream.loads > 20);
		CHECK(A.poolBytes() > size_t(mb - 2) << 20);   // the budget is used
	}
	MESSAGE("grew in " << worst << " of 300 frames at worst");
	CHECK(worst <= 10);
}

TEST_CASE("ClusterArena: a packed DAG's pages come from the pack as the cut wants them")
{
	struct Dir { std::filesystem::path path = std::filesystem::temp_directory_path() / "he_cluster_paged";
		Dir() { he_test::removeAllQuiet(path); std::filesystem::create_directories(path); } ~Dir() { he_test::removeAllQuiet(path); } } dir;
	StaticMeshAsset src = icosphere(6);
	const HE::ClusterMesh cm = ClusterBuild::build(src);
	src.clusters = HE::encodeClusterMesh(cm);
	REQUIRE(cm.pages.size() > 4);
	{
		ContentManager w(dir.path.string());
		REQUIRE(w.saveAsset(src));
	}
	HE::UUID id{};
	{
		ContentManager cm2(dir.path.string());
		const StaticMeshAsset* m = cm2.getStaticMesh(cm2.loadAsset("ico.hasset"));
		REQUIRE(m);
		id = m->id;
		CHECK(m->clusterPages.empty());   // a loose file keeps its DAG whole
	}
	Hpak::PackSettings ps; ps.codec = Hpak::Codec::LZ4; ps.cook = true;
	HpakWriter packer; packer.addDirectory(dir.path, ps);
	const auto pak = std::filesystem::temp_directory_path() / "he_cluster_paged.hpak";
	REQUIRE(packer.write(pak.string()));
	ContentManager pc;
	REQUIRE(pc.mountPak(pak.string()));   // as the game does: the page entries stay readable by id
	REQUIRE(pc.ensureResident(id));
	const StaticMeshAsset* packed = pc.getStaticMesh(id);
	REQUIRE(packed);
	REQUIRE(packed->clusterPages.size() == cm.pages.size());
	size_t apart = 0, apartBytes = 0, wholeBytes = 0;
	for (uint32_t p = 0; p < cm.pages.size(); ++p)
	{
		wholeBytes += cm.pages[p].size();
		const HE::ClusterPageRef& r = packed->clusterPages[p];
		if (!r.size) continue;
		++apart; apartBytes += r.size;
		CHECK(r.id == HE::clusterPageId(id, p));
		auto read = pc.detachedMountedEntryReader(r.id);
		REQUIRE(read);
		CHECK(read() == cm.pages[p]);
	}
	MESSAGE("paged pack: " << apart << " of " << cm.pages.size() << " pages apart, " << apartBytes << " of " << wholeBytes << " page bytes");
	CHECK(apart > 0);
	CHECK(packed->clusters.size() + apartBytes < src.clusters.size() + 64 * cm.pages.size());
	HE::ClusterMesh head;
	CHECK_FALSE(HE::decodeClusterMesh(packed->clusters, head));   // not a whole DAG...
	CHECK(HE::decodeClusterMesh(packed->clusters, head, true));    // ...but a head

	// A re-save keeps the pages apart: CLDH, not a CLOD whose pages are empty.
	{
		StaticMeshAsset copy = *packed;
		copy.path = "resaved.hasset";
		ContentManager w(dir.path.string());
		REQUIRE(w.saveAsset(copy));
		HAsset::Reader r;
		REQUIRE(r.open((dir.path / "resaved.hasset").string()));
		CHECK(r.findChunk(HAsset::CHUNK_CLOD) == nullptr);
		CHECK(r.findChunk(HAsset::CHUNK_CLDH) != nullptr);
	}

	// The arena: only the head's pages at first, the rest read as the fine cut wants them, the cut closed throughout.
	setTestEnv("HE_CLUSTER_POOL_MB", "4096");
	HE::ClusterArena A;
	A.pageReader = [&pc](const HE::UUID& e) { return pc.detachedMountedEntryReader(e); };
	const HE::ClusterArena::Mesh* m = A.ensure(id, packed);
	clearTestEnv("HE_CLUSTER_POOL_MB");
	REQUIRE(m);
	CHECK(A.stream.resident == cm.pages.size() - apart);
	size_t open = 0, missing = 0;
	std::vector<uint32_t> u, w;
	int frames = 0;
	for (; frames < 2000; ++frames)
	{
		const std::vector<Tri> tris = arenaCut(A, *m, 0.0f, u, w, missing);
		open += openEdges(tris) != 0;
		A.tick(u.data(), w.data(), u.size());
		if (A.stream.wanted == 0 && A.stream.reading == 0 && frames > 2) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	MESSAGE("paged arena: " << A.stream.reads << " pages read in " << frames << " frames");
	CHECK(open == 0);
	CHECK(missing == 0);
	CHECK(A.stream.reads == apart);
	CHECK(A.stream.readFailures == 0);
	CHECK(A.stream.resident == cm.pages.size());
	CHECK(arenaCut(A, *m, 0.0f, u, w, missing).size() == cut(cm, 0.0f).size());

	// Under a budget that holds part of it, the camera near, then far, then near again: read pages leave the pools
	// (and RAM) and are read again, the cut stays closed and never draws a missing page.
	{
		size_t whole = 0;
		for (const auto& p : A.pages()) whole += size_t(p.vertCount) * 32 + size_t(p.idxCount) * 4;
		const std::string mbs = std::to_string(double(whole) * 0.6 / 1048576.0);
		setTestEnv("HE_CLUSTER_POOL_MB", mbs.c_str());
		HE::ClusterArena E;
		E.pageReader = A.pageReader;
		const HE::ClusterArena::Mesh* me = E.ensure(id, packed);
		const HE::ClusterArena::Mesh* me2 = E.ensure(HE::UUID{ id.hi, id.lo + 1 }, packed);   // a second instance's DAG
		clearTestEnv("HE_CLUSTER_POOL_MB");
		REQUIRE(me); REQUIRE(me2);
		size_t openE = 0, missingE = 0;
		for (int round = 0; round < 6; ++round)
			for (int f = 0; f < 120; ++f)
			{
				std::vector<uint32_t> u2, w2;
				const float ta = round % 2 ? 1.0f : 0.0002f, tb = round % 2 ? 0.0002f : 1.0f;
				const std::vector<Tri> a = arenaCut(E, *me, ta, u, w, missingE), b = arenaCut(E, *me2, tb, u2, w2, missingE);
				for (size_t k = 0; k < u.size(); ++k) { u[k] |= u2[k]; w[k] |= w2[k]; }
				openE += openEdges(a) != 0 || openEdges(b) != 0;
				E.tick(u.data(), w.data(), u.size());
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		MESSAGE("paged arena under " << mbs << " MB: " << E.stream.reads << " reads, " << E.stream.evictions << " evictions");
		CHECK(openE == 0);
		CHECK(missingE == 0);
		CHECK(E.stream.evictions > 0);
		CHECK(E.stream.reads > 2 * apart);   // pages read again after they left
		CHECK(E.stream.readFailures == 0);
	}

	// Pages asked for, then the arena cleared: what arrives late goes nowhere, the new arena starts clean.
	HE::ClusterArena B;
	B.pageReader = A.pageReader;
	setTestEnv("HE_CLUSTER_POOL_MB", "4096");
	const HE::ClusterArena::Mesh* mb = B.ensure(id, packed);
	clearTestEnv("HE_CLUSTER_POOL_MB");
	REQUIRE(mb);
	arenaCut(B, *mb, 0.0f, u, w, missing);
	B.tick(u.data(), w.data(), u.size());
	CHECK(B.stream.reading > 0);
	B.clear();
	CHECK(B.pageReader);   // kept through clear()
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	B.tick(nullptr, nullptr, 0);
	CHECK(B.stream.reads == 0);
	CHECK(B.pageCount() == 0);
	he_test::removeQuiet(pak);
}

// A page entry that does not match the head (another build's, a damaged one): not used, not asked again, the part of
// the mesh it holds draws coarser and nothing stays wanted.
TEST_CASE("ClusterArena: a page entry of another build is refused and that part draws coarser")
{
	StaticMeshAsset mesh = icosphere(6);
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	const HE::UUID id{ 77, 78 };
	std::vector<uint8_t> cldh;
	std::vector<std::pair<HE::UUID, std::vector<uint8_t>>> entries;
	REQUIRE(HE::splitClusterPages(HE::encodeClusterMesh(cm), id, cldh, entries));
	REQUIRE(HE::decodeClusterHead(cldh, mesh.clusters, mesh.clusterPages));
	std::unordered_map<HE::UUID, std::vector<uint8_t>> store(entries.begin(), entries.end());
	store[entries.back().first][0] ^= 0xff;   // one damaged page
	std::unordered_map<HE::UUID, int> asked;
	setTestEnv("HE_CLUSTER_POOL_MB", "4096");
	HE::ClusterArena A;
	A.pageReader = [&](const HE::UUID& e) -> std::function<std::vector<uint8_t>()> {
		++asked[e];
		const auto it = store.find(e);
		if (it == store.end()) return {};
		return [bytes = it->second] { return bytes; };
	};
	const HE::ClusterArena::Mesh* m = A.ensure(id, &mesh);
	clearTestEnv("HE_CLUSTER_POOL_MB");
	REQUIRE(m);
	size_t open = 0, missing = 0;
	std::vector<uint32_t> u, w;
	for (int f = 0; f < 2000; ++f)
	{
		const std::vector<Tri> tris = arenaCut(A, *m, 0.0f, u, w, missing);
		open += openEdges(tris) != 0;
		A.tick(u.data(), w.data(), u.size());
		if (A.stream.wanted == 0 && A.stream.reading == 0 && f > 2) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	CHECK(open == 0);
	CHECK(missing == 0);
	CHECK(A.stream.readFailures >= 1);
	CHECK(A.stream.wanted == 0);
	CHECK(asked[entries.back().first] == 1);   // not asked again
	CHECK(A.stream.reads + 1 == entries.size());
	CHECK(arenaCut(A, *m, 0.0f, u, w, missing).size() < cut(cm, 0.0f).size());   // coarser where it is missing

	// Streaming switched off: a paged mesh is no cluster mesh (it draws its own indices).
	setTestEnv("HE_CLUSTER_STREAM", "0");
	HE::ClusterArena off;
	CHECK(off.ensure(id, &mesh) == nullptr);
	CHECK(off.ensure(id, &mesh) == nullptr);
	clearTestEnv("HE_CLUSTER_STREAM");
}

// gpu-driven step 16: a level's pages are regions of the mesh (clusterlod builds a level's groups by spatial partition),
// so a camera close to one corner of a wide mesh needs part of its pages only: the cut and its closure.
TEST_CASE("ClusterBuild: a close-up cut of one corner of a wide mesh needs part of its pages only")
{
	StaticMeshAsset mesh;
	mesh.type = HE::AssetType::StaticMesh; mesh.name = "ground"; mesh.path = "ground.hasset";
	const int n = 400;   // 320000 triangles over 100 x 100 m, bumped so the simplifier has error to measure
	for (int y = 0; y <= n; ++y)
		for (int x = 0; x <= n; ++x)
		{
			const float px = x * 100.0f / n, py = y * 100.0f / n;
			mesh.vertices.insert(mesh.vertices.end(), { px, 0.3f * std::sin(px * 1.7f) * std::cos(py * 1.3f), py });
			mesh.normals.insert(mesh.normals.end(), { 0.0f, 1.0f, 0.0f });
			mesh.uvs.insert(mesh.uvs.end(), { px / 100.0f, py / 100.0f });
		}
	for (int y = 0; y < n; ++y)
		for (int x = 0; x < n; ++x)
		{
			const uint32_t a = y * (n + 1) + x, b = a + 1, c = a + (n + 1), d = c + 1;
			mesh.indices.insert(mesh.indices.end(), { a, c, b, b, c, d });
		}
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	REQUIRE(cm.pages.size() >= 20);
	// The kernels' metric (heClusterErr): error over the distance to the group's sphere, a camera 2 m over one corner,
	// one pixel at 1080 rows and 60 degrees.
	const float cam[3] = { 1.0f, 2.0f, 1.0f }, t = 1.0f / (0.5f * 1080.0f / std::tan(0.5236f));
	auto proj = [&](const HE::ClusterMesh::Group& g) {
		if (g.error >= 3.0e38f) return 3.0e38f;
		const float d = std::sqrt(std::pow(g.center[0] - cam[0], 2.0f) + std::pow(g.center[1] - cam[1], 2.0f) + std::pow(g.center[2] - cam[2], 2.0f));
		return g.error / std::max(d - g.radius, 1e-3f);
	};
	std::vector<uint8_t> need(cm.pages.size(), 0);
	size_t tris = 0;
	for (const auto& c : cm.clusters)
		if (proj(cm.groups[c.group]) > t && (c.refined < 0 || proj(cm.groups[c.refined]) <= t)) { need[c.page] = 1; tris += c.triangleCount; }
	for (const auto& g : cm.groups) if (g.error >= 3.0e38f) need[g.page] = 1;
	cm.closeResidency(need);
	size_t pages = 0, bytes = 0, all = 0;
	for (uint32_t p = 0; p < cm.pages.size(); ++p) { all += cm.pages[p].size(); if (need[p]) { ++pages; bytes += cm.pages[p].size(); } }
	MESSAGE("close-up cut: " << tris << " triangles, needs " << pages << " of " << cm.pages.size() << " pages, " << bytes * 100 / all << "% of the bytes");
	// Measured: 23 of 48 pages, 48% of the bytes (4 of the 24 source-level pages; the mid levels cover most of the ground
	// at one pixel). Groups re-sorted along a Morton curve within each level needed 63%: clusterlod's partition order is
	// the more local one, so pages keep it.
	CHECK(bytes * 100 < all * 55);
}

TEST_CASE("ClusterBuild: a simplified cluster stays within the error it is selected by")
{
	// A smooth unit sphere: every point's distance from the surface is |1 - |p||, measured at the corners, edge midpoints and
	// centroid of each triangle. A cluster simplified from group r is drawn once groups[r].error is under the threshold, so its
	// geometry must lie within that error of the source (plus the source's own chord error and the position grid).
	const StaticMeshAsset mesh = icosphere(5, /*bumps=*/false);
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	REQUIRE(!cm.clusters.empty());
	auto dev = [](const Tri& t) {
		float worst = 0.0f;
		auto at = [&](float x, float y, float z) { worst = std::max(worst, std::fabs(1.0f - std::sqrt(x * x + y * y + z * z))); };
		float sx = 0, sy = 0, sz = 0;
		for (int k = 0; k < 3; ++k)
		{
			const Pos& a = t[k]; const Pos& b = t[(k + 1) % 3];
			at(std::get<0>(a), std::get<1>(a), std::get<2>(a));
			at((std::get<0>(a) + std::get<0>(b)) * 0.5f, (std::get<1>(a) + std::get<1>(b)) * 0.5f, (std::get<2>(a) + std::get<2>(b)) * 0.5f);
			sx += std::get<0>(a); sy += std::get<1>(a); sz += std::get<2>(a);
		}
		at(sx / 3.0f, sy / 3.0f, sz / 3.0f);
		return worst;
	};
	float sourceDev = 0.0f;
	for (const Tri& t : cut(cm, -1.0f)) sourceDev = std::max(sourceDev, dev(t));
	const float slack = sourceDev + cm.posStep;
	float worstRatio = 0.0f;
	size_t over = 0, simplified = 0;
	for (const auto& c : cm.clusters)
	{
		if (c.refined < 0) continue;
		++simplified;
		const float err = cm.groups[c.refined].error;
		float d = 0.0f;
		for (uint32_t t = 0; t < c.triangleCount; ++t)
		{
			uint32_t idx[3];
			cm.triangle(c, t, idx);
			Tri tri;
			for (int k = 0; k < 3; ++k) { float p[3], n[3], uv[2]; cm.vertex(c, idx[k], p, n, uv); tri[k] = { p[0], p[1], p[2] }; }
			d = std::max(d, dev(tri));
		}
		worstRatio = std::max(worstRatio, (d - slack) / std::max(err, 1e-9f));
		over += d > err + slack;
	}
	MESSAGE("simplified clusters " << simplified << ", over their error " << over << ", worst deviation/error " << worstRatio
	        << " (source chord error " << sourceDev << ")");
	CHECK(over == 0);
}

TEST_CASE("ClusterBuild: a field of loose blades keeps its area at every cut, a character's DAG moves no vertex")
{
	// 6000 separate blades, two quads each, strewn over 4 x 4 m: edge collapse alone let them vanish one by one.
	StaticMeshAsset mesh;
	mesh.type = HE::AssetType::StaticMesh; mesh.name = "field"; mesh.path = "field.hasset";
	uint32_t seed = 1;
	auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
	for (int b = 0; b < 6000; ++b)
	{
		const float x = rnd() * 4.0f, z = rnd() * 4.0f, a = rnd() * 6.2831853f, w = 0.004f, h = 0.3f, lean = rnd() * 0.1f;
		const uint32_t v0 = static_cast<uint32_t>(mesh.vertices.size() / 3);
		for (int r = 0; r < 3; ++r)
			for (int s = 0; s < 2; ++s)
			{
				const float o = s ? w : -w, t = float(r) * 0.5f;
				mesh.vertices.insert(mesh.vertices.end(), { x + std::cos(a) * o - std::sin(a) * lean * t * t, t * h, z + std::sin(a) * o + std::cos(a) * lean * t * t });
				mesh.normals.insert(mesh.normals.end(), { -std::sin(a), 0.0f, std::cos(a) });
				mesh.uvs.insert(mesh.uvs.end(), { float(s), t });
			}
		for (uint32_t r = 0; r < 2; ++r)
			mesh.indices.insert(mesh.indices.end(), { v0 + r * 2, v0 + r * 2 + 1, v0 + r * 2 + 3, v0 + r * 2, v0 + r * 2 + 3, v0 + r * 2 + 2 });
	}
	auto area = [](const std::vector<Tri>& tris) {
		double sum = 0.0;
		for (const Tri& t : tris)
		{
			const auto& [ax, ay, az] = t[0]; const auto& [bx, by, bz] = t[1]; const auto& [cx, cy, cz] = t[2];
			const double ux = bx - ax, uy = by - ay, uz = bz - az, vx = cx - ax, vy = cy - ay, vz = cz - az;
			sum += 0.5 * std::sqrt((uy * vz - uz * vy) * (uy * vz - uz * vy) + (uz * vx - ux * vz) * (uz * vx - ux * vz) + (ux * vy - uy * vx) * (ux * vy - uy * vx));
		}
		return sum;
	};
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	const double full = area(cut(cm, -1.0f));
	size_t before = mesh.indices.size() / 3;
	for (float t : { 0.01f, 0.03f, 0.1f, 0.2f })   // a pixel at about 9, 28, 94 and 187 m (1080 lines, 60 degrees)
	{
		const std::vector<Tri> c = cut(cm, t);
		INFO("threshold " << t << ": " << c.size() << " triangles, area " << area(c) / full);
		CHECK(c.size() <= before);
		CHECK(area(c) > 0.8 * full);
		CHECK(area(c) < 1.2 * full);
		before = c.size();
	}
	CHECK(before < mesh.indices.size() / 3 / 12);
	// The same mesh as a character's: every vertex of its DAG is still one of the mesh's.
	SkeletalMeshAsset skin;
	skin.vertices = mesh.vertices; skin.normals = mesh.normals; skin.uvs = mesh.uvs; skin.indices = mesh.indices;
	const std::vector<uint32_t> src = HE::clusterVertexSources(ClusterBuild::build(skin), skin.vertices.data(), skin.normals.data(), skin.uvs.data(), skin.vertices.size() / 3);
	CHECK(std::count(src.begin(), src.end(), ~0u) == 0);
}

TEST_CASE("ClusterBuild: separate bevelled stones get coarser instead of keeping every bevel")
{
	// 400 boxes with 4 mm bevels, a face's UVs starting at zero: each edge is a normal and a UV seam. The simplifier's normal
	// error, read against the size of the whole group, kept 96 % of such a mesh's triangles at 80 m.
	StaticMeshAsset mesh;
	mesh.type = HE::AssetType::StaticMesh; mesh.name = "wall"; mesh.path = "wall.hasset";
	auto quad = [&](const std::array<std::array<float, 3>, 4>& p, const std::array<float, 3>& n) {
		const uint32_t v0 = static_cast<uint32_t>(mesh.vertices.size() / 3);
		for (int k = 0; k < 4; ++k)
		{
			mesh.vertices.insert(mesh.vertices.end(), p[k].begin(), p[k].end());
			mesh.normals.insert(mesh.normals.end(), n.begin(), n.end());
			mesh.uvs.insert(mesh.uvs.end(), { float(k == 1 || k == 2), float(k > 1) });
		}
		mesh.indices.insert(mesh.indices.end(), { v0, v0 + 1, v0 + 2, v0, v0 + 2, v0 + 3 });
	};
	const float e = 0.004f, half[3] = { 0.2f, 0.1f, 0.15f };
	for (int i = 0; i < 400; ++i)
	{
		const float c[3] = { float(i % 20) * 0.45f, float(i / 20) * 0.25f, 0.0f };
		for (int ax = 0; ax < 3; ++ax)
			for (int sgn = -1; sgn <= 1; sgn += 2)
			{
				const int u = (ax + 1) % 3, v = (ax + 2) % 3;
				auto at = [&](float du, float dv, float dn) {
					std::array<float, 3> p{};
					p[ax] = c[ax] + float(sgn) * (half[ax] - dn); p[u] = c[u] + du; p[v] = c[v] + dv;
					return p;
				};
				std::array<float, 3> n{};
				n[ax] = float(sgn);
				const float a = half[u] - e, b = half[v] - e;
				quad({ at(-a, -b, 0), at(a, -b, 0), at(a, b, 0), at(-a, b, 0) }, n);
				// The bevel towards +-u belongs to this face's side of the edge.
				for (int s = -1; s <= 1; s += 2)
				{
					std::array<float, 3> m{};
					m[ax] = float(sgn) * 0.7071f; m[u] = float(s) * 0.7071f;
					quad({ at(float(s) * a, -b, 0), at(float(s) * half[u], -b, e), at(float(s) * half[u], b, e), at(float(s) * a, b, 0) }, m);
				}
			}
	}
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	const size_t full = mesh.indices.size() / 3;
	const size_t at40m = cut(cm, 0.043f).size(), at160m = cut(cm, 0.171f).size();
	MESSAGE("bevelled wall: " << full << " triangles, " << at40m << " at 40 m, " << at160m << " at 160 m");
	// Before: 92.6 % at 40 m, 58.8 % at 160 m. Now 67 / 42 % on x64 and 77 / 48 % on arm64, whose fused multiply-adds group the
	// clusters another way.
	CHECK(at40m < full * 82 / 100);
	CHECK(at160m < full * 52 / 100);
}

TEST_CASE("ClusterBuild: a version 3 chunk still loads and packs as version 3")
{
	std::vector<uint8_t> old = HE::encodeClusterMesh(ClusterBuild::build(icosphere(5)));
	CHECK(HE::clusterMeshVersion(old) == HE::kClusterMeshVersion);
	const uint32_t three = 3, two = 2;
	std::memcpy(old.data(), &three, 4);
	HE::ClusterMesh cm;
	REQUIRE(HE::decodeClusterMesh(old, cm));
	CHECK(cm.version == 3);
	CHECK(HE::encodeClusterMesh(cm) == old);
	uint32_t tris = 0, verts = 0;
	CHECK(HE::clusterMeshSource(old, tris, verts));
	CHECK(tris == 20480);
	std::vector<uint8_t> head;
	std::vector<std::pair<HE::UUID, std::vector<uint8_t>>> pages;
	if (HE::splitClusterPages(old, HE::UUID{ 1, 2 }, head, pages))
	{
		std::vector<uint8_t> clod;
		std::vector<HE::ClusterPageRef> refs;
		REQUIRE(HE::decodeClusterHead(head, clod, refs));
		CHECK(HE::clusterMeshVersion(clod) == 3);
	}
	std::memcpy(old.data(), &two, 4);
	CHECK_FALSE(HE::decodeClusterMesh(old, cm));
}

TEST_CASE("ClusterBuild: two builds are byte-identical, the chunk round-trips and a truncated one is refused")
{
	const StaticMeshAsset mesh = icosphere(4);
	const std::vector<uint8_t> a = HE::encodeClusterMesh(ClusterBuild::build(mesh));
	const std::vector<uint8_t> b = HE::encodeClusterMesh(ClusterBuild::build(mesh));
	CHECK(a == b);
	HE::ClusterMesh back;
	REQUIRE(HE::decodeClusterMesh(a, back));
	CHECK(HE::encodeClusterMesh(back) == a);
	std::vector<uint8_t> cutShort(a.begin(), a.end() - 7);
	CHECK_FALSE(HE::decodeClusterMesh(cutShort, back));
}

TEST_CASE("ClusterBuild: sections meet without a crack at every cut")
{
	StaticMeshAsset mesh = icosphere(4);   // 5120 triangles; two material slots, split by triangle order
	const uint32_t half = static_cast<uint32_t>(mesh.indices.size() / 6) * 3;
	mesh.sections = { { 0, half, "a.hasset", {} }, { half, static_cast<uint32_t>(mesh.indices.size()) - half, "b.hasset", {} } };
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	bool both[2] = {};
	for (const auto& c : cm.clusters) both[c.section] = true;
	CHECK(both[0]);
	CHECK(both[1]);
	// Coarsest groups first: a later page never holds a coarser group (every section's roots are in page 0).
	for (const auto& a : cm.groups)
		for (const auto& b : cm.groups)
			if (a.page < b.page) CHECK(a.depth >= b.depth);
	for (float t : { -1.0f, 0.002f, 0.02f, 1.0f })
	{
		INFO("threshold " << t);
		CHECK(openEdges(cut(cm, t)) == 0);
	}
}

TEST_CASE("ClusterBuild: written into the mesh file, kept by a re-save; a mesh without it loads as before")
{
	struct Dir { std::filesystem::path path = std::filesystem::temp_directory_path() / "he_cluster_build";
		Dir() { he_test::removeAllQuiet(path); std::filesystem::create_directories(path); } ~Dir() { he_test::removeAllQuiet(path); } } dir;
	{
		ContentManager w(dir.path.string());
		StaticMeshAsset mesh = icosphere(3);
		REQUIRE(w.saveAsset(mesh));
		StaticMeshAsset plain = icosphere(1); plain.name = "plain"; plain.path = "plain.hasset";
		REQUIRE(w.saveAsset(plain));
	}
	std::string err;
	REQUIRE(ClusterBuild::writeToFile(dir.path, "ico.hasset", &err));
	HE::UUID icoId{};
	{
		ContentManager cm(dir.path.string());
		const StaticMeshAsset* m = cm.getStaticMesh(cm.loadAsset("ico.hasset"));
		REQUIRE(m);
		CHECK(m->indices.size() == 1280 * 3);
		icoId = m->id;
		HE::ClusterMesh dag;
		REQUIRE(HE::decodeClusterMesh(m->clusters, dag));
		CHECK(dag.sourceTriangles == 1280);
		StaticMeshAsset copy = *m;   // a re-save (the inspector) keeps the chunk
		REQUIRE(cm.saveAsset(copy));
		const StaticMeshAsset* plain = cm.getStaticMesh(cm.loadAsset("plain.hasset"));
		REQUIRE(plain);
		CHECK(plain->clusters.empty());
		CHECK(plain->indices.size() == 80 * 3);
	}
	HAsset::Reader r;
	REQUIRE(r.open((dir.path / "ico.hasset").string()));
	CHECK(r.findChunk(HAsset::CHUNK_CLOD) != nullptr);

	// A cooked pack (interleaved vertices) carries the DAG and still matches its source.
	Hpak::PackSettings ps; ps.codec = Hpak::Codec::Store; ps.cook = true;
	HpakWriter packer; packer.addDirectory(dir.path, ps);
	const auto pak = std::filesystem::temp_directory_path() / "he_cluster_build.hpak";
	REQUIRE(packer.write(pak.string()));
	{
		// Geometry edited after the build (a triangle less): the stale DAG is not handed out.
		ContentManager ed(dir.path.string());
		StaticMeshAsset edited = *ed.getStaticMesh(ed.loadAsset("ico.hasset"));
		edited.path = "edited.hasset"; edited.id = HE::UUID{};
		edited.indices.resize(edited.indices.size() - 3);
		edited.sections.clear();
		REQUIRE(ed.saveAsset(edited));
		ContentManager re(dir.path.string());
		const StaticMeshAsset* e = re.getStaticMesh(re.loadAsset("edited.hasset"));
		REQUIRE(e);
		CHECK(e->clusters.empty());
		he_test::removeQuiet(dir.path / "edited.hasset");
	}
	ContentManager pc;
	REQUIRE(pc.loadPak(pak.string()));
	const StaticMeshAsset* packed = pc.getStaticMesh(icoId);
	REQUIRE(packed);
	CHECK(packed->cooked);
	HE::ClusterMesh fromPak;
	CHECK(HE::decodeClusterMesh(packed->clusters, fromPak));
	he_test::removeQuiet(pak);
}

// gpu-driven step 14: a skinned mesh's DAG. Its vertices find their source vertex (and so their bones) again; the file
// keeps the chunk through a reload, a re-save and a pack; a DAG of other geometry is dropped.
// gpu-driven step 51: a mesh imported before the DAG gets one out of the project's derived data; its file is never written, a
// re-save adds nothing to it, "off" is remembered, and the pack ships the DAG.
TEST_CASE("ClusterBuild::derivedDag: made once beside the project, the mesh file untouched, off respected, packed")
{
	namespace fs = std::filesystem;
	struct Dir { fs::path path = fs::temp_directory_path() / "he_cluster_derived";
		Dir() { he_test::removeAllQuiet(path); fs::create_directories(path / "Content"); } ~Dir() { he_test::removeAllQuiet(path); } } dir;
	const fs::path content = dir.path / "Content", file = content / "ico.hasset", cache = ClusterBuild::derivedDagDir(content);
	auto bytesOf = [](const fs::path& p) { std::ifstream in(p, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()); };
	{ ContentManager w(content.string()); StaticMeshAsset m = icosphere(4); REQUIRE(w.saveAsset(m)); }
	const std::vector<uint8_t> before = bytesOf(file);
	CHECK(cache == dir.path / "Saved" / "ClusterDags");

	const std::vector<uint8_t> dag = ClusterBuild::derivedDag(content, "ico.hasset", cache);
	REQUIRE(!dag.empty());
	CHECK(HE::clusterMeshVersion(dag) == HE::kClusterMeshVersion);
	CHECK(bytesOf(file) == before);
	REQUIRE(std::distance(fs::directory_iterator(cache), fs::directory_iterator{}) == 1);
	const fs::path kept = fs::directory_iterator(cache)->path();
	const auto written = fs::last_write_time(kept);
	CHECK(ClusterBuild::derivedDag(content, "ico.hasset", cache) == dag);   // read, not built
	CHECK(fs::last_write_time(kept) == written);
	{ std::ofstream(kept, std::ios::binary | std::ios::trunc) << "torn"; }
	CHECK(ClusterBuild::derivedDag(content, "ico.hasset", cache) == dag);   // a torn file is made again

	std::vector<uint8_t> plain;
	{   // what the editor does: the loaded asset takes it, a save for another reason leaves it out of the file
		ContentManager cm(content.string());
		size_t asked = 0;
		cm.setOnStaticMeshLoaded([&](const StaticMeshAsset& m) { asked += ClusterBuild::wantsDerived(m); });
		StaticMeshAsset* m = cm.getStaticMeshMutable(cm.loadAsset("ico.hasset"));
		REQUIRE(m);
		CHECK(asked == 1);
		CHECK(ClusterBuild::keptDag(*m, cache) == dag);
		StaticMeshAsset moved = *m;
		moved.vertices[0] += 0.5f;
		CHECK(ClusterBuild::keptDag(moved, cache).empty());   // another geometry: not its DAG
		REQUIRE(cm.saveAsset(*m));   // a re-save writes the file anew by itself: the control
		plain = bytesOf(file);
		m->clusters = dag; m->clustersDerived = true;
		CHECK_FALSE(ClusterBuild::wantsDerived(*m));
		REQUIRE(cm.saveAsset(*m));
		CHECK(bytesOf(file) == plain);
	}
	{   // the pack: the entry carries the DAG (paged: its head), the source file still does not
		HpakWriter w;
		Hpak::PackSettings ps;
		ps.clusterDag = [&](const std::string& rel) { return ClusterBuild::derivedDag(content, rel, cache); };
		REQUIRE(w.addDirectory(content, ps) >= 1);
		REQUIRE(w.write((dir.path / "g.hpak").string()));
		CHECK(bytesOf(file) == plain);
		ContentManager loose(content.string()), game;
		const HE::UUID id = loose.loadAsset("ico.hasset");
		REQUIRE(game.mountPak((dir.path / "g.hpak").string()));
		REQUIRE(game.ensureResident(id));
		const StaticMeshAsset* m = game.getStaticMesh(id);
		REQUIRE(m);
		CHECK_FALSE(m->clusters.empty());
	}
	{   // the author switches it off: an empty chunk, and nobody makes one again
		ContentManager cm(content.string());
		StaticMeshAsset* m = cm.getStaticMeshMutable(cm.loadAsset("ico.hasset"));
		REQUIRE(m);
		m->clustersOff = true;
		REQUIRE(cm.saveAsset(*m));
	}
	{
		ContentManager cm(content.string());
		const StaticMeshAsset* m = cm.getStaticMesh(cm.loadAsset("ico.hasset"));
		REQUIRE(m);
		CHECK(m->clustersOff);
		CHECK(m->clusters.empty());
		CHECK(ClusterBuild::derivedDag(content, "ico.hasset", cache).empty());
	}
}

TEST_CASE("ClusterBuild: a skeletal mesh's DAG, its vertices' sources, kept by file and pack")
{
	struct Dir { std::filesystem::path path = std::filesystem::temp_directory_path() / "he_cluster_build_skin";
		Dir() { he_test::removeAllQuiet(path); std::filesystem::create_directories(path); } ~Dir() { he_test::removeAllQuiet(path); } } dir;
	const StaticMeshAsset ico = icosphere(3);
	SkeletalMeshAsset skin;
	skin.type = HE::AssetType::SkeletalMesh; skin.name = "skin"; skin.path = "skin.hasset";
	skin.vertices = ico.vertices; skin.normals = ico.normals; skin.uvs = ico.uvs; skin.indices = ico.indices;
	const size_t n = skin.vertices.size() / 3;
	for (size_t i = 0; i < n; ++i)
	{
		const float w = std::clamp(skin.vertices[i * 3 + 1] * 0.5f + 0.5f, 0.0f, 1.0f);   // blended by height
		skin.boneIDs.insert(skin.boneIDs.end(), { 0u, 1u, 0u, 0u });
		skin.boneWeights.insert(skin.boneWeights.end(), { 1.0f - w, w, 0.0f, 0.0f });
	}
	SkeletonJoint j0; j0.name = "a"; j0.parent = -1;
	SkeletonJoint j1; j1.name = "b"; j1.parent = 0;
	skin.skeleton = { j0, j1 };

	const HE::ClusterMesh dag = ClusterBuild::build(skin);
	REQUIRE_FALSE(dag.clusters.empty());
	const std::vector<uint32_t> src = HE::clusterVertexSources(dag, skin.vertices.data(), skin.normals.data(), skin.uvs.data(), n);
	size_t dagVerts = 0, missing = 0, off = 0;
	for (const auto& c : dag.clusters)
		for (uint32_t v = 0; v < c.vertexCount; ++v, ++dagVerts)
		{
			const uint32_t s = src[dagVerts];
			if (s >= n) { ++missing; continue; }
			float p[3], nn[3], uv[2];
			dag.vertex(c, v, p, nn, uv);
			for (int k = 0; k < 3; ++k) off += std::fabs(p[k] - skin.vertices[s * 3 + k]) > dag.posStep;
		}
	CHECK(src.size() == dagVerts);
	CHECK(missing == 0);
	CHECK(off == 0);
	// The renderer's skinned arena (step 14): the DAG's indices point at the mesh's own vertices, no vertices of its own.
	{
		HE::ClusterArena arena;
		const HE::UUID id{ 7, 7 };
		skin.clusters = HE::encodeClusterMesh(dag);
		const HE::ClusterArena::Mesh* am = arena.ensureSkinned(id, &skin);
		REQUIRE(am);
		CHECK(am->clusterCount == dag.clusters.size());
		CHECK(arena.verts.empty());
		size_t bad = 0, far = 0;
		for (uint32_t c = 0; c < am->clusterCount; ++c)
		{
			uint32_t u[6];
			std::memcpy(u, arena.records.data() + size_t(am->clusterFirst + c) * HE::ClusterArena::kRecordBytes + 14 * 4, sizeof(u));
			for (uint32_t t = 0; t < u[1]; ++t)
			{
				uint32_t tri[3];
				dag.triangle(dag.clusters[c], t, tri);
				for (int k = 0; k < 3; ++k)
				{
					const uint32_t i = arena.indices[u[0] + t * 3 + k];
					if (i >= n) { ++bad; continue; }
					float p[3], nn[3], uv[2];
					dag.vertex(dag.clusters[c], tri[k], p, nn, uv);
					for (int a = 0; a < 3; ++a) far += std::fabs(p[a] - skin.vertices[i * 3 + a]) > dag.posStep;
				}
			}
		}
		// The whole-section fallback runs (Vulkan's full pool): the source triangles, as the mesh's own indices.
		size_t lod0 = 0;
		for (uint32_t s = 0; s < am->lod0First.size(); ++s)
			for (uint32_t j = 0; j < am->lod0Count[s]; ++j, ++lod0) bad += arena.indices[am->lod0First[s] + j] >= n;
		CHECK(lod0 == skin.indices.size());
		CHECK(am->sourceVertices == n);
		CHECK(bad == 0);
		CHECK(far == 0);
		skin.clusters.clear();
		CHECK(arena.ensureSkinned(HE::UUID{ 8, 8 }, &skin) == nullptr);   // no DAG: drawn whole
	}
	// A static mesh whole, with the DAG's own vertices (GPU foliage): every index inside them, bounded culling spheres.
	{
		StaticMeshAsset st;
		st.vertices = skin.vertices; st.normals = skin.normals; st.uvs = skin.uvs; st.indices = skin.indices;
		st.clusters = HE::encodeClusterMesh(dag);
		HE::ClusterArena own;
		const HE::ClusterArena::Mesh* a = own.ensureWhole(HE::UUID{ 9, 9 }, &st);
		REQUIRE(a);
		CHECK(own.verts.size() == dagVerts * 8);
		CHECK(*std::max_element(own.indices.begin(), own.indices.end()) < dagVerts);
		size_t unbounded = 0;
		for (uint32_t c = 0; c < a->clusterCount; ++c)
		{
			float r;
			std::memcpy(&r, own.records.data() + size_t(c) * HE::ClusterArena::kRecordBytes + 3 * 4, 4);
			unbounded += r >= 1e29f;
		}
		CHECK(unbounded == 0);
		st.clusters.clear();
		CHECK(own.ensureWhole(HE::UUID{ 10, 10 }, &st) == nullptr);
	}
	// Negative control: other geometry finds nothing.
	std::vector<float> moved = skin.vertices;
	for (float& f : moved) f += 0.37f;
	const std::vector<uint32_t> none = HE::clusterVertexSources(dag, moved.data(), skin.normals.data(), skin.uvs.data(), n);
	CHECK(std::count(none.begin(), none.end(), ~0u) == static_cast<std::ptrdiff_t>(dagVerts));

	{
		ContentManager w(dir.path.string());
		REQUIRE(w.saveAsset(skin));
	}
	std::string err;
	REQUIRE(ClusterBuild::writeToFile(dir.path, "skin.hasset", &err));
	HE::UUID skinId{};
	{
		ContentManager cm(dir.path.string());
		const SkeletalMeshAsset* m = cm.getSkeletalMesh(cm.loadAsset("skin.hasset"));
		REQUIRE(m);
		skinId = m->id;
		CHECK(m->clusters == HE::encodeClusterMesh(dag));
		CHECK(m->boneWeights.size() == n * 4);
		SkeletalMeshAsset copy = *m;   // a re-save keeps the chunk
		REQUIRE(cm.saveAsset(copy));
		SkeletalMeshAsset edited = *m;   // a triangle less: the stale DAG is not handed out
		edited.path = "edited.hasset"; edited.id = HE::UUID{};
		edited.indices.resize(edited.indices.size() - 3);
		REQUIRE(cm.saveAsset(edited));
	}
	{
		ContentManager re(dir.path.string());
		const SkeletalMeshAsset* m = re.getSkeletalMesh(re.loadAsset("skin.hasset"));
		REQUIRE(m);
		CHECK_FALSE(m->clusters.empty());
		const SkeletalMeshAsset* e = re.getSkeletalMesh(re.loadAsset("edited.hasset"));
		REQUIRE(e);
		CHECK(e->clusters.empty());
		he_test::removeQuiet(dir.path / "edited.hasset");
	}
	Hpak::PackSettings ps; ps.codec = Hpak::Codec::Store; ps.cook = true;
	HpakWriter packer; packer.addDirectory(dir.path, ps);
	const auto pak = std::filesystem::temp_directory_path() / "he_cluster_build_skin.hpak";
	REQUIRE(packer.write(pak.string()));
	ContentManager pc;
	REQUIRE(pc.loadPak(pak.string()));
	const SkeletalMeshAsset* packed = pc.getSkeletalMesh(skinId);
	REQUIRE(packed);
	HE::ClusterMesh fromPak;
	CHECK(HE::decodeClusterMesh(packed->clusters, fromPak));
	he_test::removeQuiet(pak);
}

// Size and speed on a mesh of about a million triangles (step 11's acceptance: <= 20 B per source triangle before
// compression; the 10M build target is measured with HE_CLUSTER_BENCH=9 HE_CLUSTER_BENCH_COPIES=2, see the step doc).
TEST_CASE("ClusterBuild: bytes per source triangle on a 1.3M-triangle mesh")
{
	const char* env = std::getenv("HE_CLUSTER_BENCH");
#ifdef NDEBUG
	const int level = env ? std::atoi(env) : 8;   // 8: 1.31M triangles
#else
	const int level = env ? std::atoi(env) : 7;   // a Debug build: 328k triangles, the same layout costs
#endif
	StaticMeshAsset mesh = icosphere(level);
	// HE_CLUSTER_BENCH_COPIES=n: n spheres side by side in one mesh (two level-9 spheres = 10.5M triangles).
	if (const char* copies = std::getenv("HE_CLUSTER_BENCH_COPIES"))
	{
		const StaticMeshAsset one = mesh;
		for (int k = 1; k < std::atoi(copies); ++k)
		{
			const uint32_t base = static_cast<uint32_t>(mesh.vertices.size() / 3);
			for (size_t i = 0; i < one.vertices.size(); i += 3)
				mesh.vertices.insert(mesh.vertices.end(), { one.vertices[i] + 3.0f * float(k), one.vertices[i + 1], one.vertices[i + 2] });
			mesh.normals.insert(mesh.normals.end(), one.normals.begin(), one.normals.end());
			mesh.uvs.insert(mesh.uvs.end(), one.uvs.begin(), one.uvs.end());
			for (uint32_t i : one.indices) mesh.indices.push_back(i + base);
		}
	}
	const auto t0 = std::chrono::steady_clock::now();
	const HE::ClusterMesh cm = ClusterBuild::build(mesh);
	const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	const size_t bytes = HE::encodeClusterMesh(cm).size();
	const double perTri = double(bytes) / double(cm.sourceTriangles);
	size_t dagTris = 0;
	for (const auto& c : cm.clusters) dagTris += c.triangleCount;
	MESSAGE("cluster build: " << cm.sourceTriangles << " triangles, " << cm.clusters.size() << " clusters, "
	        << cm.pages.size() << " pages, DAG " << dagTris << " triangles, " << bytes << " B = " << perTri
	        << " B/triangle, " << secs << " s");
	// The 20 B budget is for the million-triangle mesh (19.18 B); the Debug build's quarter-size one measures 20.02.
	CHECK(perTri <= (level < 8 ? 20.5 : 20.0));
}

TEST_CASE("ClusterTables: past the list budget a mesh drawn once keeps its room; the many-instance bucket gives up its worst case")
{
	HE::ClusterArena::Mesh big, small;
	big.clusterCount = 5000; big.sectionClusters = { 5000 };
	small.clusterCount = 100; small.sectionClusters = { 100 };
	std::vector<uint32_t> bucketOf(30001, 1u);
	bucketOf[0] = 0u;   // one big mesh, 30 000 small ones: 3 005 000 entries wanted
	HE::ClusterTables t;
	t.build(bucketOf, 2, [&](uint32_t b) { return b == 0 ? &big : &small; }, size_t(1) << 20);
	REQUIRE(t.slotCap.size() == 2);
	CHECK(t.slotCap[t.slotBase[0]] == 5000);
	CHECK(t.slotCap[t.slotBase[1]] == (1u << 20) - 5000);
	CHECK(t.listTotal <= (size_t(1) << 20));
}

TEST_CASE("ClusterTables::layoutRows: a bucket's draws are one run of rows, an instance's row in each slot is the slot's row + its ordinal")
{
	// Bucket 0: a two-section mesh drawn by instances 0, 2, 3; bucket 1: whole (no mesh) with instance 1; bucket 2: one section, instance 4.
	HE::ClusterArena::Mesh two, one;
	two.clusterFirst = 0;  two.clusterCount = 30; two.sectionClusters = { 10, 20 };
	two.lod0First = { 100, 200 }; two.lod0Count = { 30, 60 }; two.sourceIndices = { 30, 60 };
	one.clusterFirst = 30; one.clusterCount = 5;  one.sectionClusters = { 5 };
	one.lod0First = { 300 }; one.lod0Count = { 15 }; one.sourceIndices = { 15 };
	const std::vector<uint32_t> bucketOf = { 0, 1, 0, 0, 2, 0xFFFFFFFFu };
	HE::ClusterTables t;
	t.build(bucketOf, 3, [&](uint32_t b) { return b == 0 ? &two : b == 2 ? &one : nullptr; }, size_t(1) << 20);
	const HE::ClusterTables::Rows r = t.layoutRows(bucketOf);
	REQUIRE(t.slots == 3);
	REQUIRE(r.rowCount.size() == 3);
	CHECK(r.rowCount == std::vector<uint32_t>({ 3, 3, 1 }));
	CHECK(r.slotRow == std::vector<uint32_t>({ 0, 3, 6 }));   // slots in order, each slot's draws one run
	CHECK(r.rowTotal == 7);
	// Work items follow the objects; the ordinal counts among the bucket's own instances.
	REQUIRE(t.work.size() == 4);
	CHECK(r.workOf == std::vector<int32_t>({ 0, -1, 1, 2, 3, -1 }));
	CHECK(r.works[0 * 8 + 4] == 0); CHECK(r.works[1 * 8 + 4] == 1); CHECK(r.works[2 * 8 + 4] == 2); CHECK(r.works[3 * 8 + 4] == 0);
	CHECK(r.works[0 * 8 + 5] == 2); CHECK(r.works[3 * 8 + 5] == 1);   // sections per work item
	// Per slot: its first row and the section's source run.
	CHECK(r.info[1 * 4 + 0] == 3); CHECK(r.info[1 * 4 + 1] == 200); CHECK(r.info[1 * 4 + 2] == 60);
	CHECK(r.fullIndices == 3 * 30 + 3 * 60 + 15);
}
