// CPU laboratory for ClusterBuild (topic 384, PC-B): builds the DAG and prints what each cut keeps, by area and by a rendered picture.
//   clodlab <mesh.bin> [key=value ...]     .bin from exp.py: u32 nv, u32 ni, nv * {pos3 nrm3 uv2}, ni * u32
// mode=0 clusterlod as the branch has it, 1 ClusterDag.h. mask wn wuv sloppy add ratio dil stats move grow img
// img=1: per distance a 4x4 supersampled picture of cut and full mesh (side view, 60 deg, 1080 lines): coverage ratio and RMSE (0..255)
// over the pixels either touches; "ctl" = the full mesh moved by a third of a pixel, the noise a still picture has anyway.
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <numeric>
#include <string>
#include <thread>
#include <vector>
#include "meshoptimizer.h"
#define CLUSTERLOD_IMPLEMENTATION
#include "clusterlod.h"
#include "ClusterDag.h"
using Vtx = ClusterDag::Vtx;
struct Tri { float p[3][3], n[3][3]; };
struct C { int group, refined; std::vector<Tri> t; double a; };
struct G { float error; int depth; size_t trisIn; };
static double area(const Tri& t)
{
	double x[3], y[3];
	for (int j = 0; j < 3; ++j) x[j] = t.p[1][j] - t.p[0][j], y[j] = t.p[2][j] - t.p[0][j];
	const double cx = x[1] * y[2] - x[2] * y[1], cy = x[2] * y[0] - x[0] * y[2], cz = x[0] * y[1] - x[1] * y[0];
	return .5 * std::sqrt(cx * cx + cy * cy + cz * cz);
}
struct Img { int w = 0, h = 0; std::vector<float> cov, lum; };
static const int SS = 4;
static float gLo[3], gHi[3];
static Img render(const std::vector<const Tri*>& ts, double dist, double jitter)
{
	// Camera on -z looking +z at the box centre, 12 degrees down.
	const double c[3] = {(gLo[0] + gHi[0]) / 2, (gLo[1] + gHi[1]) / 2, (gLo[2] + gHi[2]) / 2};
	const double R = std::sqrt(std::pow(gHi[0] - gLo[0], 2) + std::pow(gHi[1] - gLo[1], 2) + std::pow(gHi[2] - gLo[2], 2)) / 2;
	const double px = 1080 / (2 * std::tan(.5236)), a = .2094, ca = std::cos(a), sa = std::sin(a);
	const int half = std::min(700, int(R / std::max(dist - R, dist * .3) * px) + 2);
	const int W = 2 * half * SS;
	std::vector<float> z(size_t(W) * W, FLT_MAX), l(size_t(W) * W, 0.f);
	for (const Tri* t : ts)
	{
		double s[3][3];
		bool ok = true;
		for (int k = 0; k < 3; ++k)
		{
			const double x = t->p[k][0] - c[0], y = t->p[k][1] - c[1], zz = t->p[k][2] - c[2];
			const double yy = y * ca + zz * sa, d = zz * ca - y * sa + dist;
			if (d < .05) { ok = false; break; }
			s[k][0] = (x / d * px + half + jitter) * SS; s[k][1] = (-yy / d * px + half + jitter) * SS; s[k][2] = d;
		}
		if (!ok) continue;
		const double A = (s[1][0] - s[0][0]) * (s[2][1] - s[0][1]) - (s[1][1] - s[0][1]) * (s[2][0] - s[0][0]);
		if (A == 0) continue;
		const int x0 = std::max(0, int(std::floor(std::min({s[0][0], s[1][0], s[2][0]})))), x1 = std::min(W - 1, int(std::ceil(std::max({s[0][0], s[1][0], s[2][0]}))));
		const int y0 = std::max(0, int(std::floor(std::min({s[0][1], s[1][1], s[2][1]})))), y1 = std::min(W - 1, int(std::ceil(std::max({s[0][1], s[1][1], s[2][1]}))));
		for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x)
		{
			const double X = x + .5, Y = y + .5;
			const double b1 = ((X - s[0][0]) * (s[2][1] - s[0][1]) - (Y - s[0][1]) * (s[2][0] - s[0][0])) / A;
			const double b2 = ((s[1][0] - s[0][0]) * (Y - s[0][1]) - (s[1][1] - s[0][1]) * (X - s[0][0])) / A, b0 = 1 - b1 - b2;
			if (b0 < 0 || b1 < 0 || b2 < 0) continue;
			const double d = b0 * s[0][2] + b1 * s[1][2] + b2 * s[2][2];
			float& zr = z[size_t(y) * W + x];
			if (d >= zr) continue;
			zr = float(d);
			double n[3]; for (int k = 0; k < 3; ++k) n[k] = b0 * t->n[0][k] + b1 * t->n[1][k] + b2 * t->n[2][k];
			const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-9;
			if (n[2] > 0) for (double& q : n) q = -q;
			l[size_t(y) * W + x] = float(60 + 170 * std::max(0., (.5 * n[0] + .7 * n[1] - .5 * n[2]) / len));
		}
	}
	Img im; im.w = im.h = 2 * half; im.cov.assign(size_t(im.w) * im.w, 0); im.lum = im.cov;
	for (int y = 0; y < W; ++y) for (int x = 0; x < W; ++x) if (z[size_t(y) * W + x] < FLT_MAX)
	{ im.cov[size_t(y / SS) * im.w + x / SS] += 1.f / (SS * SS); im.lum[size_t(y / SS) * im.w + x / SS] += l[size_t(y) * W + x] / (SS * SS); }
	return im;
}
static void compare(const Img& a, const Img& b, double& ratio, double& rmse)
{
	double ca = 0, cb = 0, s = 0; size_t n = 0;
	for (size_t i = 0; i < a.cov.size(); ++i) { ca += a.cov[i]; cb += b.cov[i]; if (a.cov[i] > 0 || b.cov[i] > 0) { s += std::pow(a.lum[i] - b.lum[i], 2); ++n; } }
	ratio = 100 * cb / ca; rmse = std::sqrt(s / std::max<size_t>(n, 1));
}
static void bmp(const Img& im, const std::string& path)
{
	FILE* f = std::fopen(path.c_str(), "wb");
	std::fprintf(f, "P5\n%d %d\n255\n", im.w, im.h);
	for (float v : im.lum) std::fputc(int(std::min(255.f, v)), f);
	std::fclose(f);
}
int main(int argc, char** argv)
{
	std::map<std::string, double> o = {{"mode", 1}, {"mask", 24}, {"wn", 2}, {"wuv", .5}, {"sloppy", 1}, {"add", 1}, {"dil", 0}, {"ratio", .5}, {"stats", 0}, {"fac", 2}, {"move", 1}, {"grow", 2}, {"img", 0}, {"out", 0}, {"from", 20}, {"gr", 0.7}, {"gg", 3}, {"pk", 1.6}};
	std::string tag;
	for (int i = 2; i < argc; ++i)
	{
		std::string s = argv[i];
		const size_t e = s.find('=');
		o[s.substr(0, e)] = std::atof(s.c_str() + e + 1);
		tag += " " + s;
	}
	FILE* f = std::fopen(argv[1], "rb");
	if (!f) return 1;
	unsigned nv = 0, ni = 0;
	std::fread(&nv, 4, 1, f); std::fread(&ni, 4, 1, f);
	std::vector<Vtx> s(nv); std::vector<unsigned> I(ni);
	std::fread(s.data(), sizeof(Vtx), nv, f); std::fread(I.data(), 4, ni, f); std::fclose(f);
	std::vector<unsigned> remap(nv);
	const size_t u = meshopt_generateVertexRemap(remap.data(), I.data(), ni, s.data(), nv, sizeof(Vtx));
	std::vector<Vtx> v(u);
	meshopt_remapVertexBuffer(v.data(), s.data(), nv, sizeof(Vtx), remap.data());
	std::vector<unsigned> idx(ni);
	meshopt_remapIndexBuffer(idx.data(), I.data(), ni, remap.data());
	for (int k = 0; k < 3; ++k) { gLo[k] = FLT_MAX; gHi[k] = -FLT_MAX; for (auto& x : v) gLo[k] = std::min(gLo[k], x.p[k]), gHi[k] = std::max(gHi[k], x.p[k]); }
	clodConfig cfg = clodDefaultConfig(128);
	cfg.optimize_bounds = true;
	cfg.simplify_error_merge_additive = float(o["add"]);
	cfg.simplify_fallback_sloppy = o["sloppy"] > 0; cfg.simplify_ratio = float(o["ratio"]);
	cfg.simplify_error_factor_sloppy = float(o["fac"]);
	std::vector<unsigned char> lock(u, 0);
	std::vector<C> cl; std::vector<G> gr;
	auto emit = [&](clodGroup g, const clodCluster* c, size_t n) -> int {
		const int id = int(gr.size());
		size_t in = 0;
		for (size_t i = 0; i < n; ++i)
		{
			C x{id, c[i].refined, {}, 0};
			for (size_t k = 0; k < c[i].index_count; k += 3)
			{
				Tri t;
				for (int e = 0; e < 3; ++e) { std::memcpy(t.p[e], v[c[i].indices[k + e]].p, 12); std::memcpy(t.n[e], v[c[i].indices[k + e]].n, 12); }
				x.t.push_back(t); x.a += area(t);
			}
			in += x.t.size();
			cl.push_back(std::move(x));
		}
		gr.push_back({g.simplified.error, g.depth, in});
		return id;
	};
	const auto t0 = std::chrono::steady_clock::now();
	if (o["mode"] < 1)
	{
		const float w[3] = {float(o["wn"]), float(o["wn"]), float(o["wn"])};
		cfg.simplify_dilate_borders = o["dil"] > 0;
		clodMesh m{};
		m.indices = idx.data(); m.index_count = ni; m.vertex_count = u;
		m.vertex_positions = v[0].p; m.vertex_positions_stride = sizeof(Vtx);
		m.vertex_attributes = v[0].n; m.vertex_attributes_stride = sizeof(Vtx);
		m.vertex_lock = lock.data(); m.attribute_weights = w; m.attribute_count = 3; m.attribute_protect_mask = unsigned(o["mask"]);
		clodBuild(cfg, m, emit);
	}
	else
	{
		ClusterDag::Options opt;
		opt.moveVertices = o["move"] > 0; opt.normalWeight = float(o["wn"]); opt.uvWeight = float(o["wuv"]); opt.errorPeak = float(o["pk"]); opt.gentleRatio = float(o["gr"]); opt.gentleGain = float(o["gg"]); 
		ClusterDag::Builder b(cfg, opt, v);
		b.run(idx.data(), ni, lock.data(), emit);
	}
	const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	double full = 0; size_t dag = 0; int deep = 0;
	for (auto& c : cl) { if (c.refined < 0) full += c.a; dag += c.t.size(); }
	for (auto& g : gr) deep = std::max(deep, g.depth);
	std::string out;
	char line[400];
	std::snprintf(line, sizeof line, "%s%s: %u tris, DAG %zu tris %zu clusters depth %d, %.1f s\n", argv[1] + std::string(argv[1]).find_last_of("\\/") + 1, tag.c_str(), ni / 3, dag, cl.size(), deep, sec);
	out += line;
	if (o["stats"] > 0)
		for (int d = 0; d <= deep; ++d)
		{
			std::vector<float> e; size_t stuck = 0, tr = 0;
			for (auto& g : gr) if (g.depth == d) { tr += g.trisIn; if (g.error >= FLT_MAX) ++stuck; else e.push_back(g.error); }
			std::sort(e.begin(), e.end());
			std::snprintf(line, sizeof line, "  level %2d: groups %4zu stuck %3zu tris %7zu error mm p10 %7.2f p50 %7.2f p90 %7.2f\n", d, e.size() + stuck, stuck, tr,
				e.empty() ? 0 : 1000 * e[e.size() / 10], e.empty() ? 0 : 1000 * e[e.size() / 2], e.empty() ? 0 : 1000 * e[e.size() * 9 / 10]);
			out += line;
		}
	std::vector<const Tri*> all;
	for (auto& c : cl) if (c.refined < 0) for (auto& t : c.t) all.push_back(&t);
	out += o["img"] > 0 ? "   dist |  tris   % | area % | cover % | rmse | ctl rmse\n" : "  tris% (area%):";
	const std::vector<double> dist = {5., 10., 20., 40., 80., 160., 320.};
	std::vector<std::string> part(dist.size());
	std::vector<std::thread> th;
	for (size_t di = 0; di < dist.size(); ++di) th.emplace_back([&, di] {
		const double d = dist[di], e = d * 2 * std::tan(.5236) / 1080;
		char line[400];
		double a = 0; std::vector<const Tri*> cut;
		for (auto& c : cl) if ((c.refined < 0 || gr[c.refined].error <= e) && gr[c.group].error > e) { a += c.a; for (auto& t : c.t) cut.push_back(&t); }
		if (o["img"] <= 0) { std::snprintf(line, sizeof line, " %3.0f: %5.1f (%5.1f)", d, 300. * cut.size() / ni, 100 * a / full); part[di] = line; return; }
		if (d < o["from"]) return;
		double r, q, r2, q2;
		const Img fi = render(all, d, 0), ci = render(cut, d, 0);
		compare(fi, ci, r, q); compare(fi, render(all, d, .3333), r2, q2);
		std::snprintf(line, sizeof line, "  %5.0f | %7zu %5.1f | %5.1f | %5.1f | %5.1f | %5.1f\n", d, cut.size(), 300. * cut.size() / ni, 100 * a / full, r, q, q2);
		part[di] = line;
		if (o["out"] > 0)
		{
			const std::string base = "F:/hw384x/clod/img/" + std::string(argv[1] + std::string(argv[1]).find_last_of("\\/") + 1) + "_" + std::to_string(int(o["out"])) + "_" + std::to_string(int(d));
			bmp(fi, base + "_full.pgm"); bmp(ci, base + "_cut.pgm");
		}
	});
	for (auto& t : th) t.join();
	for (auto& p : part) out += p;
	std::printf("%s\n", out.c_str());
}
