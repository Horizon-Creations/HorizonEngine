#pragma once
// The cluster DAG build loop (topic 384, PC-B). It is clusterlod's clodBuild with the engine's own simplification step in the
// middle; clustering, partitioning and border locking are clusterlod's. Include after <clusterlod.h> with
// CLUSTERLOD_IMPLEMENTATION defined (ClusterBuild.cpp is the one TU).
//
// Why an own step, measured on Catania's meshes:
// * clusterlod gives the normal weight relative to the extent of the simplified group (meshopt_SimplifyErrorAbsolute scales it
//   back to metres), so rounding a 5 mm bevel in a 5 m group read as a 2.5 m error: a castle hall kept 96 % of its triangles at
//   80 m. Here the weight is relative to the group's mean triangle size, and UVs are weighted in metres of texture slide
//   instead of locking every seam.
// * Separate stalks and leaves vanish one by one under edge collapse, so a field lost three quarters of its area at 80 m. The
//   small loose pieces a step leaves grow until the group's area is what it was (Cook et al. 2007, "Stochastic simplification
//   of aggregate detail"). A piece that touches another group's border is never moved, so cuts stay crack-free.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ClusterDag
{

struct Vtx { float p[3], n[3], uv[2]; };

struct Options
{
	bool  moveVertices = true;     // let loose pieces grow; off for a mesh whose clusters must reuse its own vertices
	float normalWeight = 2.0f;     // error of a full normal change, in mean triangle sizes of the group
	float uvWeight     = 0.5f;     // error of a texture slide, in parts of its length on the surface
	float errorPeak    = 1.6f;     // the worst deviation of a step, in errors the simplifier reports
	float gentleRatio  = 0.7f;    // the milder reduction tried besides config.simplify_ratio ...
	float gentleGain   = 3.0f;     // ... and taken where its error is this many times smaller
};

struct Builder
{
	const clodConfig config;
	const Options    opt;
	std::vector<Vtx>& verts;                    // positions of loose pieces move in place: copy them in `emit`
	clodMesh mesh{};
	std::vector<unsigned int>  remap;           // position twins -> one vertex
	std::vector<unsigned char> locks;

	// One group's loose pieces (connected over shared positions).
	struct Piece
	{
		double area = 0.0, areaAfter = 0.0;
		bool   locked = false;
		float  center[3] = {}, axis[3][3] = {}, extent[3] = {};   // principal axes, longest first; extents along them
	};
	std::vector<Piece>        pieces;
	std::vector<unsigned int> pieceOf;          // per vertex_count, by canonical vertex; valid for the current group only
	std::vector<unsigned int> parent;
	struct Moved { unsigned int v; float p[3]; };
	std::vector<Moved>    moved;
	std::vector<uint64_t> edges;                // directed edges of the pieces that grow, sorted
	std::vector<float>    offset;               // per canonical vertex: summed outline normals, their length

	Builder(const clodConfig& c, const Options& o, std::vector<Vtx>& v) : config(c), opt(o), verts(v) {}

	double triArea(const unsigned int* t) const
	{
		const float *a = verts[t[0]].p, *b = verts[t[1]].p, *c = verts[t[2]].p;
		const double x[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, y[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
		const double n[3] = { x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0] };
		return 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	}
	double triUvArea(const unsigned int* t) const
	{
		const float *a = verts[t[0]].uv, *b = verts[t[1]].uv, *c = verts[t[2]].uv;
		return 0.5 * std::fabs(double(b[0] - a[0]) * (c[1] - a[1]) - double(b[1] - a[1]) * (c[0] - a[0]));
	}
	unsigned int root(unsigned int x)
	{
		while (parent[x] != x) x = parent[x] = parent[parent[x]];
		return x;
	}

	void findPieces(const std::vector<unsigned int>& idx)
	{
		for (unsigned int v : idx) parent[remap[v]] = remap[v];
		for (size_t i = 0; i < idx.size(); i += 3)
		{
			const unsigned int r = root(remap[idx[i]]);
			parent[root(remap[idx[i + 1]])] = r;
			parent[root(remap[idx[i + 2]])] = r;
		}
		pieces.clear();
		for (unsigned int v : idx) pieceOf[remap[v]] = ~0u;
		for (size_t i = 0; i < idx.size(); i += 3)
		{
			const unsigned int r = root(remap[idx[i]]);
			if (pieceOf[r] == ~0u) { pieceOf[r] = static_cast<unsigned int>(pieces.size()); pieces.emplace_back(); }
			Piece& p = pieces[pieceOf[r]];
			p.area += triArea(&idx[i]);
			for (int k = 0; k < 3; ++k) p.locked |= (locks[remap[idx[i + k]]] & meshopt_SimplifyVertex_Lock) != 0;
		}
		for (unsigned int v : idx) pieceOf[remap[v]] = pieceOf[root(remap[v])];
		measure(idx);
	}

	// Centre, principal axes and extents of every unlocked piece.
	void measure(const std::vector<unsigned int>& idx)
	{
		struct Sum { double n = 0, m[3] = {}, c[6] = {}; };
		std::vector<Sum> sum(pieces.size());
		for (unsigned int v : idx)
		{
			Sum& s = sum[pieceOf[remap[v]]];
			const float* p = verts[v].p;
			s.n += 1;
			for (int k = 0; k < 3; ++k) s.m[k] += p[k];
		}
		for (Sum& s : sum) for (double& m : s.m) m /= std::max(s.n, 1.0);
		for (unsigned int v : idx)
		{
			Sum& s = sum[pieceOf[remap[v]]];
			const float* p = verts[v].p;
			const double d[3] = { p[0] - s.m[0], p[1] - s.m[1], p[2] - s.m[2] };
			s.c[0] += d[0] * d[0]; s.c[1] += d[1] * d[1]; s.c[2] += d[2] * d[2];
			s.c[3] += d[0] * d[1]; s.c[4] += d[0] * d[2]; s.c[5] += d[1] * d[2];
		}
		for (size_t i = 0; i < pieces.size(); ++i)
			if (!pieces[i].locked)
			{
				for (int k = 0; k < 3; ++k) pieces[i].center[k] = static_cast<float>(sum[i].m[k]);
				principalAxes(sum[i].c, pieces[i].axis);
			}
		std::vector<float> lo(pieces.size() * 3, FLT_MAX), hi(pieces.size() * 3, -FLT_MAX);
		for (unsigned int v : idx)
		{
			const unsigned int i = pieceOf[remap[v]];
			const Piece& q = pieces[i];
			if (q.locked) continue;
			for (int a = 0; a < 3; ++a)
			{
				const float d = dotFrom(verts[v].p, q, a);
				lo[i * 3 + a] = std::min(lo[i * 3 + a], d);
				hi[i * 3 + a] = std::max(hi[i * 3 + a], d);
			}
		}
		for (size_t i = 0; i < pieces.size(); ++i)
			if (!pieces[i].locked)
				for (int a = 0; a < 3; ++a) pieces[i].extent[a] = std::max(0.0f, hi[i * 3 + a] - lo[i * 3 + a]);
	}

	static float dotFrom(const float p[3], const Piece& q, int a)
	{
		return (p[0] - q.center[0]) * q.axis[a][0] + (p[1] - q.center[1]) * q.axis[a][1] + (p[2] - q.center[2]) * q.axis[a][2];
	}

	// Eigenvectors of a symmetric 3x3 (xx yy zz xy xz yz), the largest eigenvalue first (cyclic Jacobi).
	static void principalAxes(const double c[6], float axis[3][3])
	{
		double a[3][3] = { { c[0], c[3], c[4] }, { c[3], c[1], c[5] }, { c[4], c[5], c[2] } };
		double v[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		for (int sweep = 0; sweep < 8; ++sweep)
			for (int p = 0; p < 2; ++p)
				for (int q = p + 1; q < 3; ++q)
				{
					if (std::fabs(a[p][q]) < 1e-30) continue;
					const double th = (a[q][q] - a[p][p]) / (2.0 * a[p][q]);
					const double t = (th >= 0 ? 1.0 : -1.0) / (std::fabs(th) + std::sqrt(th * th + 1.0));
					const double co = 1.0 / std::sqrt(t * t + 1.0), si = t * co;
					for (int k = 0; k < 3; ++k) { const double x = a[k][p], y = a[k][q]; a[k][p] = co * x - si * y; a[k][q] = si * x + co * y; }
					for (int k = 0; k < 3; ++k) { const double x = a[p][k], y = a[q][k]; a[p][k] = co * x - si * y; a[q][k] = si * x + co * y; }
					for (int k = 0; k < 3; ++k) { const double x = v[k][p], y = v[k][q]; v[k][p] = co * x - si * y; v[k][q] = si * x + co * y; }
				}
		int o[3] = { 0, 1, 2 };
		std::sort(o, o + 3, [&](int x, int y) { return a[x][x] > a[y][y]; });
		for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) axis[i][k] = static_cast<float>(v[k][o[i]]);
	}

	// A piece's width: a curved leaf bulges far off its axis, so its area over its length counts too.
	static float width(const Piece& p)
	{
		return p.extent[0] > 0.0f ? std::min(p.extent[1], static_cast<float>(p.area / p.extent[0])) : 0.0f;
	}
	// The width at `f` times the area: across first, so a stalk gets wider and not longer, until it is as wide as long.
	static float widthGrown(const Piece& p, float f)
	{
		const float w = width(p);
		return std::min(w * f, std::sqrt(w * f * p.extent[0]));
	}

	// Grows the pieces `grow` names to about `f` times their area: an open sheet (blade, leaf) moves its outline outwards in
	// its own plane, a closed one (stalk, grain) is scaled across its axis. Position twins move alike. Returns what their
	// area still has to grow by (a bent sheet's outline gives a little less than its length says).
	float growPieces(const std::vector<unsigned int>& idx, float f, const std::vector<char>& grow)
	{
		edges.clear();
		for (size_t i = 0; i < idx.size(); i += 3)
			if (grow[pieceOf[remap[idx[i]]]])
				for (int e = 0; e < 3; ++e)
					edges.push_back(uint64_t(remap[idx[i + e]]) << 32 | remap[idx[i + (e + 1) % 3]]);
		std::sort(edges.begin(), edges.end());
		auto open = [&](unsigned int a, unsigned int b) { return !std::binary_search(edges.begin(), edges.end(), uint64_t(b) << 32 | a); };

		std::vector<double> perimeter(pieces.size(), 0.0), areaNow(pieces.size(), 0.0);
		for (unsigned int v : idx) { float* o = &offset[size_t(remap[v]) * 4]; o[0] = o[1] = o[2] = o[3] = 0.0f; }
		for (size_t i = 0; i < idx.size(); i += 3)
		{
			const unsigned int piece = pieceOf[remap[idx[i]]];
			if (!grow[piece]) continue;
			areaNow[piece] += triArea(&idx[i]);
			for (int e = 0; e < 3; ++e)
			{
				const unsigned int a = remap[idx[i + e]], b = remap[idx[i + (e + 1) % 3]];
				if (!open(a, b)) continue;
				const float *va = verts[idx[i + e]].p, *vb = verts[idx[i + (e + 1) % 3]].p, *vc = verts[idx[i + (e + 2) % 3]].p;
				float ev[3], cv[3], n[3];
				for (int k = 0; k < 3; ++k) { ev[k] = vb[k] - va[k]; cv[k] = va[k] - vc[k]; }
				const float l2 = ev[0] * ev[0] + ev[1] * ev[1] + ev[2] * ev[2], l = std::sqrt(l2);
				const float along = l2 > 0.0f ? (cv[0] * ev[0] + cv[1] * ev[1] + cv[2] * ev[2]) / l2 : 0.0f;
				for (int k = 0; k < 3; ++k) n[k] = cv[k] - ev[k] * along;   // away from the third corner, in the triangle's plane
				const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
				perimeter[piece] += l;
				if (!(nl > 0.0f)) continue;
				for (const unsigned int v : { a, b })
				{
					float* o = &offset[size_t(v) * 4];
					for (int k = 0; k < 3; ++k) o[k] += n[k] / nl * l;
					o[3] += l;
				}
			}
		}
		moved.clear();
		for (unsigned int v : idx)
		{
			const unsigned int r = remap[v], i = pieceOf[r];
			if (!grow[i]) continue;
			const Piece& p = pieces[i];
			const float* q = verts[v].p;
			Moved m{ v, { q[0], q[1], q[2] } };
			if (perimeter[i] > 1.5 * p.extent[0])   // an open sheet's outline is twice its length; a closed piece has next to none
			{
				const float* o = &offset[size_t(r) * 4];
				if (o[3] > 0.0f)
				{
					// The new area over the outline, less where the piece is about as wide as long (all sides move there).
					const double grown = areaNow[i] * (f - 1.0);
					const float d = static_cast<float>(2.0 * grown / (perimeter[i] + std::sqrt(perimeter[i] * perimeter[i] + 16.0 * grown)));
					const float n[3] = { o[0] / o[3], o[1] / o[3], o[2] / o[3] };
					const float nn = std::max(0.3f, n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);   // averaged, then stretched into a mitre
					for (int k = 0; k < 3; ++k) m.p[k] += n[k] * d / nn;
				}
			}
			else
			{
				const float room = p.extent[1] > 0.0f ? std::max(1.0f, p.extent[0] / p.extent[1]) : 1.0f;
				const float across = std::min(f, room), all = std::sqrt(f / across), s[3] = { all, across * all, across * all };
				const float d[3] = { dotFrom(q, p, 0), dotFrom(q, p, 1), dotFrom(q, p, 2) };
				for (int k = 0; k < 3; ++k)
					m.p[k] = p.center[k] + d[0] * s[0] * p.axis[0][k] + d[1] * s[1] * p.axis[1][k] + d[2] * s[2] * p.axis[2][k];
			}
			moved.push_back(m);
		}
		for (const Moved& m : moved) std::memcpy(verts[m.v].p, m.p, sizeof(m.p));
		double before = 0.0, after = 0.0;
		for (double a : areaNow) before += a;
		for (size_t i = 0; i < idx.size(); i += 3) if (grow[pieceOf[remap[idx[i]]]]) after += triArea(&idx[i]);
		return after > 0.0 ? static_cast<float>(before * f / after) : 1.0f;
	}

	template <typename Emit> void run(const unsigned int* indices, size_t indexCount, const unsigned char* vertexLock, Emit&& emit);

private:
	// After an edge collapse: the pieces small against its error get back the area they, and the ones it removed, lost (their
	// growth `f`). Returns the error with that growth. An explicit thinning step (drop every second piece, widen the rest) was
	// tried too: its error came out above the collapse's in every group of the wheat, the tree and the hall.
	float planRegrowth(const std::vector<unsigned int>& simplified, float error, std::vector<char>& grow, float& f)
	{
		grow.assign(pieces.size(), 0);
		f = 1.0f;
		for (size_t i = 0; i < simplified.size(); i += 3)
			pieces[pieceOf[remap[simplified[i]]]].areaAfter += triArea(&simplified[i]);
		double before = 0.0, after = 0.0;
		for (size_t i = 0; i < pieces.size(); ++i)
		{
			const Piece& p = pieces[i];
			if (p.locked || width(p) > 4.0f * error) continue;
			before += p.area; after += p.areaAfter;
			grow[i] = p.areaAfter > 0.0;
		}
		if (after <= 0.0 || before <= after * 1.02) return error;
		f = static_cast<float>(std::min(before / after, 4.0));
		float out = error;
		for (size_t i = 0; i < pieces.size(); ++i)
			if (grow[i]) out = std::max(out, 0.5f * (widthGrown(pieces[i], f) - width(pieces[i])));   // how far its outline moves
		return out;
	}
};

template <typename Emit> void Builder::run(const unsigned int* indices, size_t indexCount, const unsigned char* vertexLock, Emit&& emit)
{
	const size_t count = verts.size();
	mesh.indices = indices; mesh.index_count = indexCount; mesh.vertex_count = count;
	mesh.vertex_positions = verts[0].p;  mesh.vertex_positions_stride = sizeof(Vtx);
	mesh.vertex_attributes = verts[0].n; mesh.vertex_attributes_stride = sizeof(Vtx);
	mesh.vertex_lock = vertexLock; mesh.attribute_count = 5;
	float weights[5] = {};
	mesh.attribute_weights = weights;
	remap.resize(count);
	meshopt_generatePositionRemap(remap.data(), mesh.vertex_positions, count, sizeof(Vtx));
	locks.assign(count, 0);
	pieceOf.resize(count); parent.resize(count);
	offset.assign(opt.moveVertices ? count * 4 : 0, 0.0f);

	auto output = [&](const clod::Cluster* group, size_t n, const std::vector<unsigned int>& idx, const clodBounds& b, int depth) {
		struct Ctx { std::remove_reference_t<Emit>* emit; } ctx{ &emit };
		return clod::outputGroup(config, mesh, group, n, idx, b, depth, &ctx,
			[](void* c, clodGroup g, const clodCluster* cl, size_t k) { return (*static_cast<Ctx*>(c)->emit)(g, cl, k); });
	};

	std::vector<unsigned int> clusterIndices, pendingIndices, merged, simplified, milder;
	std::vector<clod::Cluster> clusters, pending;
	std::vector<char> growing;
	clod::clusterize(clusters, clusterIndices, config, mesh, indices, indexCount);
	for (clod::Cluster& c : clusters) c.bounds = clod::boundsCompute(mesh, clusterIndices.data() + c.index_offset, c.index_count, 0.0f);

	int depth = 0;
	while (clusters.size() > 1)
	{
		const std::vector<unsigned int> offsets = clod::partition(clusters, config, mesh, clusterIndices, remap);
		pending.clear(); pendingIndices.clear();
		clod::lockBoundary(locks, clusters.data(), offsets.data(), offsets.size() - 1, clusterIndices, remap, vertexLock);
		for (size_t i = 0; i + 1 < offsets.size(); ++i)
		{
			const clod::Cluster* group = clusters.data() + offsets[i];
			const size_t groupSize = offsets[i + 1] - offsets[i];
			merged.clear();
			for (size_t j = 0; j < groupSize; ++j)
				merged.insert(merged.end(), clusterIndices.begin() + static_cast<std::ptrdiff_t>(group[j].index_offset),
				              clusterIndices.begin() + static_cast<std::ptrdiff_t>(group[j].index_offset + group[j].index_count));
			const size_t target = static_cast<size_t>(double(merged.size() / 3) * config.simplify_ratio) * 3;
			clodBounds bounds = clod::boundsMerge(&group[0].bounds, groupSize, sizeof(clod::Cluster));

			// The weights in the simplifier's unit, the extent of what it is given.
			double area = 0.0, uvArea = 0.0;
			float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX }, hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (size_t k = 0; k < merged.size(); k += 3) { area += triArea(&merged[k]); uvArea += triUvArea(&merged[k]); }
			for (unsigned int v : merged) for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], verts[v].p[k]); hi[k] = std::max(hi[k], verts[v].p[k]); }
			const double extent = std::max({ hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1e-12f });
			const double triSize = std::sqrt(area / double(merged.size() / 3));
			weights[0] = weights[1] = weights[2] = static_cast<float>(opt.normalWeight * triSize / extent);
			weights[3] = weights[4] = uvArea > 1e-20 ? static_cast<float>(opt.uvWeight * std::sqrt(area / uvArea) / extent) : 0.0f;

			float error = 0.0f, grow = 1.0f;
			clod::simplify(simplified, config, mesh, merged, locks, target, &error);
			// A group of plates and small stones often gives a third of its triangles for next to nothing and the half only by
			// flattening a stone: take the cheap part then, the next level goes on from there.
			float gentle = 0.0f;
			clod::simplify(milder, config, mesh, merged, locks, static_cast<size_t>(double(merged.size() / 3) * opt.gentleRatio) * 3, &gentle);
			if (milder.size() <= merged.size() * config.simplify_threshold && gentle * opt.gentleGain < error) { simplified.swap(milder); error = gentle; }
			if (opt.moveVertices)
			{
				findPieces(merged);
				error = planRegrowth(simplified, error, growing, grow);
			}
			if (simplified.size() > merged.size() * config.simplify_threshold)
			{
				bounds.error = FLT_MAX;   // stuck: these clusters are never replaced
				output(group, groupSize, clusterIndices, bounds, depth);
				continue;
			}
			// The error against the source, not against the level it was simplified from: the steps' deviations add up at most
			// (triangle inequality). The simplifier reports a mean over the quadrics, the worst point lies further off (1.6
			// times on test_cluster_build's sphere).
			bounds.error += error * opt.errorPeak;
			const int refined = output(group, groupSize, clusterIndices, bounds, depth);
			// The group's clusters are out, so its loose pieces may move now.
			if (grow > 1.0f)
			{
				const float rest = growPieces(simplified, grow, growing);
				if (rest > 1.02f) growPieces(simplified, std::min(rest, 1.5f), growing);
				for (unsigned int v : simplified)
				{
					const float* p = verts[v].p;
					const float d[3] = { p[0] - bounds.center[0], p[1] - bounds.center[1], p[2] - bounds.center[2] };
					bounds.radius = std::max(bounds.radius, std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
				}
			}
			const size_t first = pending.size();
			clod::clusterize(pending, pendingIndices, config, mesh, simplified.data(), simplified.size(), refined);
			for (size_t j = first; j < pending.size(); ++j) pending[j].bounds = bounds;
		}
		clusters.swap(pending);
		clusterIndices.swap(pendingIndices);
		++depth;
	}
	if (!clusters.empty())
	{
		clodBounds bounds = clusters[0].bounds;
		bounds.error = FLT_MAX;
		output(clusters.data(), clusters.size(), clusterIndices, bounds, depth);
	}
}

} // namespace ClusterDag
