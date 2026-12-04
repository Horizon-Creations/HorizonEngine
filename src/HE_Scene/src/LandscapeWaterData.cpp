#include "HorizonScene/LandscapeWaterData.h"

#include <cmath>
#include <cstring>

namespace HE
{
namespace
{
void putU16(std::vector<uint8_t>& o, uint16_t v) { o.push_back(static_cast<uint8_t>(v)); o.push_back(static_cast<uint8_t>(v >> 8)); }
void putU32(std::vector<uint8_t>& o, uint32_t v) { for (int i = 0; i < 4; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i))); }
void putF32(std::vector<uint8_t>& o, float f) { uint32_t b; std::memcpy(&b, &f, 4); putU32(o, b); }
void putU64(std::vector<uint8_t>& o, uint64_t v) { for (int i = 0; i < 8; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i))); }
void putF64(std::vector<uint8_t>& o, double f) { uint64_t b; std::memcpy(&b, &f, 8); putU64(o, b); }

struct Reader
{
	const uint8_t* p;
	size_t n, pos = 0;
	bool ok = true;
	uint8_t u8() { if (pos + 1 > n) { ok = false; return 0; } return p[pos++]; }
	uint16_t u16() { if (pos + 2 > n) { ok = false; return 0; } const uint16_t v = static_cast<uint16_t>(p[pos] | (p[pos + 1] << 8)); pos += 2; return v; }
	uint32_t u32() { if (pos + 4 > n) { ok = false; return 0; } const uint32_t v = p[pos] | (p[pos + 1] << 8) | (p[pos + 2] << 16) | (static_cast<uint32_t>(p[pos + 3]) << 24); pos += 4; return v; }
	float f32() { const uint32_t b = u32(); float f; std::memcpy(&f, &b, 4); return f; }
	uint64_t u64() { const uint64_t lo = u32(); return lo | (static_cast<uint64_t>(u32()) << 32); }
	double f64() { const uint64_t b = u64(); double f; std::memcpy(&f, &b, 8); return f; }
};

bool fail(std::string* e, const char* why) { if (e) *e = why; return false; }
} // namespace

std::vector<uint8_t> encodeLandscapeWaterTable(const LandscapeWaterTable& t)
{
	std::vector<uint8_t> o;
	putU32(o, kLandscapeWaterMagic);
	bool editorState = t.nextId != 0;
	for (const LandscapeWaterBody& b : t.bodies) editorState = editorState || b.hasEditorState();
	putU32(o, editorState ? 2u : 1u);   // a table without lakes or streams stays readable by an older build
	putU32(o, 0);   // byteSize, patched below
	o.push_back(t.clipToGround ? 1 : 0);
	putF32(o, t.shoreOvershoot);
	o.push_back(t.tessellation ? 1 : 0);
	putU32(o, static_cast<uint32_t>(t.bodies.size()));
	for (const LandscapeWaterBody& b : t.bodies)
	{
		putU16(o, b.id);
		putF32(o, b.level);
		o.push_back(b.physics.enabled ? 1 : 0);
		putF32(o, b.physics.density);
		putF32(o, b.physics.linearDrag);
		putF32(o, b.physics.angularDrag);
		putF32(o, b.physics.flow.x);
		putF32(o, b.physics.flow.y);
		putF32(o, b.physics.splash);
		for (int i = 0; i < 3; ++i) putF32(o, b.underwaterFog.shallowColor[i]);
		for (int i = 0; i < 3; ++i) putF32(o, b.underwaterFog.deepColor[i]);
		putF32(o, b.underwaterFog.density);
		putF32(o, b.underwaterFog.falloff);
		putF32(o, b.underwaterCaustics.intensity);
		putF32(o, b.underwaterCaustics.scale);
		putF32(o, b.underwaterCaustics.speed);
		putF32(o, b.underwaterCaustics.depth);
		putF32(o, b.tessellation.height);
		putF32(o, b.tessellation.shoreWidth);
	}
	if (editorState)
		for (const LandscapeWaterBody& b : t.bodies)
		{
			putU64(o, b.sourceSpline.hi);
			putU64(o, b.sourceSpline.lo);
			o.push_back(static_cast<uint8_t>((b.flowAuto ? 1 : 0) | (b.stream ? 2 : 0) | (b.brushBed.enabled ? 4 : 0) | (b.digsBed ? 8 : 0)));
			putF32(o, b.streamDepth);
			putF32(o, b.brushBed.maxDepth);
			putF32(o, b.brushBed.slope);
			putF32(o, b.brushBed.roughness);
			putF32(o, b.dugDepth);
			putF32(o, b.dugBank);
			putU32(o, static_cast<uint32_t>(b.polygon.size()));
			for (const glm::dvec2& v : b.polygon) { putF64(o, v.x); putF64(o, v.y); }
		}
	if (editorState) putU16(o, t.nextId);
	const uint32_t size = static_cast<uint32_t>(o.size());
	for (int i = 0; i < 4; ++i) o[8 + static_cast<size_t>(i)] = static_cast<uint8_t>(size >> (8 * i));
	return o;
}

bool decodeLandscapeWaterTable(const uint8_t* data, size_t size, LandscapeWaterTable& out, std::string* error)
{
	out = LandscapeWaterTable{};
	if (size < kLandscapeWaterHeaderBytes) return fail(error, "water table shorter than its header");
	Reader r{ data, size };
	if (r.u32() != kLandscapeWaterMagic) return fail(error, "not a water table (bad magic)");
	const uint32_t version = r.u32();
	if (version != 1 && version != 2) return fail(error, "unknown water table version");
	if (r.u32() != size) return fail(error, "water table size does not match its blob");
	out.clipToGround = r.u8() != 0;
	out.shoreOvershoot = r.f32();
	out.tessellation = r.u8() != 0;
	const uint32_t count = r.u32();
	if (!r.ok) return fail(error, "water table is cut off");
	if (!std::isfinite(out.shoreOvershoot)) out.shoreOvershoot = water::kDefaultShoreOvershoot;
	out.shoreOvershoot = std::min(std::max(out.shoreOvershoot, 0.0f), water::kMaxShoreOvershoot);
	if (count > 65535u || size - r.pos < static_cast<size_t>(count) * kLandscapeWaterBodyBytes) return fail(error, "water table claims more bodies than it holds");
	out.bodies.reserve(count);
	for (uint32_t i = 0; i < count; ++i)
	{
		LandscapeWaterBody b;
		b.id = r.u16();
		b.level = r.f32();
		b.physics.enabled = r.u8() != 0;
		b.physics.density = r.f32();
		b.physics.linearDrag = r.f32();
		b.physics.angularDrag = r.f32();
		b.physics.flow.x = r.f32();
		b.physics.flow.y = r.f32();
		b.physics.splash = r.f32();
		for (int k = 0; k < 3; ++k) b.underwaterFog.shallowColor[k] = r.f32();
		for (int k = 0; k < 3; ++k) b.underwaterFog.deepColor[k] = r.f32();
		b.underwaterFog.density = r.f32();
		b.underwaterFog.falloff = r.f32();
		b.underwaterCaustics.intensity = r.f32();
		b.underwaterCaustics.scale = r.f32();
		b.underwaterCaustics.speed = r.f32();
		b.underwaterCaustics.depth = r.f32();
		b.tessellation.height = r.f32();
		b.tessellation.shoreWidth = r.f32();
		if (!r.ok) return fail(error, "water table is cut off");
		if (b.id == water::kNoBody) return fail(error, "water table has a body with id 0");
		if (!std::isfinite(b.level)) return fail(error, "water table has a body whose level is not a number");
		if (out.find(b.id)) return fail(error, "water table has a body id twice");
		b.physics = water::clampPhysics(b.physics);
		b.underwaterFog = water::clampUnderwaterFog(b.underwaterFog);
		b.underwaterCaustics = water::clampUnderwaterCaustics(b.underwaterCaustics);
		b.tessellation = water::clampTessellation(b.tessellation);
		out.bodies.push_back(b);
	}
	if (version >= 2)
		for (LandscapeWaterBody& b : out.bodies)
		{
			b.sourceSpline.hi = r.u64();
			b.sourceSpline.lo = r.u64();
			const uint8_t flags = r.u8();
			b.flowAuto = (flags & 1) != 0;
			b.stream = (flags & 2) != 0;
			b.brushBed.enabled = (flags & 4) != 0;
			b.digsBed = (flags & 8) != 0;
			b.streamDepth = r.f32();
			b.brushBed.maxDepth = r.f32();
			b.brushBed.slope = r.f32();
			b.brushBed.roughness = r.f32();
			b.dugDepth = r.f32();
			b.dugBank = r.f32();
			const uint32_t points = r.u32();
			if (!r.ok || points > 65535u || size - r.pos < static_cast<size_t>(points) * 16) return fail(error, "water table is cut off");
			b.polygon.resize(points);
			for (glm::dvec2& v : b.polygon)
			{
				v.x = r.f64();
				v.y = r.f64();
				if (!std::isfinite(v.x) || !std::isfinite(v.y)) return fail(error, "water table has a lake outline that is not a number");
			}
			b.brushBed = water::clampBrushBed(b.brushBed);
			b.streamDepth = std::isfinite(b.streamDepth) ? std::min(std::max(b.streamDepth, water::kMinStreamDepth), water::kMaxStreamDepth) : 0.3f;
			if (!std::isfinite(b.dugDepth) || !std::isfinite(b.dugBank)) { b.dugDepth = b.dugBank = 0.0f; b.digsBed = false; }
		}
	if (version >= 2) out.nextId = r.u16();
	if (!r.ok) return fail(error, "water table is cut off");
	return true;
}

water::Body landscapeBodyFromTable(const LandscapeWaterBody& row, double centreX, double centreZ)
{
	water::Body b;
	b.id = row.id;
	b.level = row.level;
	b.physics = row.physics;
	b.underwaterFog = row.underwaterFog;
	b.underwaterCaustics = row.underwaterCaustics;
	b.tessellation = row.tessellation;
	b.sourceSpline = row.sourceSpline;
	b.flowAuto = row.flowAuto;
	b.stream = row.stream;
	b.streamDepth = row.streamDepth;
	b.brushBed = row.brushBed;
	b.digsBed = row.digsBed;
	b.dugDepth = row.dugDepth;
	b.dugBank = row.dugBank;
	b.polygon.reserve(row.polygon.size());
	for (const glm::dvec2& v : row.polygon) b.polygon.emplace_back(static_cast<float>(v.x - centreX), static_cast<float>(v.y - centreZ));
	return b;
}

void landscapeBodyToTable(const water::Body& b, double centreX, double centreZ, LandscapeWaterBody& row)
{
	row.level = b.level;
	row.physics = b.physics;
	row.underwaterFog = b.underwaterFog;
	row.underwaterCaustics = b.underwaterCaustics;
	row.tessellation = b.tessellation;
	row.sourceSpline = b.sourceSpline;
	row.flowAuto = b.flowAuto;
	row.stream = b.stream;
	row.streamDepth = b.streamDepth;
	row.brushBed = b.brushBed;
	row.digsBed = b.digsBed;
	row.dugDepth = b.dugDepth;
	row.dugBank = b.dugBank;
	row.polygon.clear();
	row.polygon.reserve(b.polygon.size());
	for (const glm::vec2& v : b.polygon) row.polygon.emplace_back(centreX + v.x, centreZ + v.y);
}

bool landscapeWaterBodyEq(const LandscapeWaterBody& a, const LandscapeWaterBody& b)
{
	const auto sameRing = [](const std::vector<glm::dvec2>& x, const std::vector<glm::dvec2>& y)
	{
		// A region rounds an outline to float around its centre: a millimetre is the same outline.
		if (x.size() != y.size()) return false;
		for (size_t i = 0; i < x.size(); ++i)
			if (std::abs(x[i].x - y[i].x) > 1e-3 || std::abs(x[i].y - y[i].y) > 1e-3) return false;
		return true;
	};
	return a.id == b.id && a.level == b.level && a.physics == b.physics && a.underwaterFog == b.underwaterFog
	    && a.underwaterCaustics == b.underwaterCaustics && a.tessellation == b.tessellation && a.sourceSpline == b.sourceSpline
	    && a.flowAuto == b.flowAuto && a.stream == b.stream && a.streamDepth == b.streamDepth && a.brushBed == b.brushBed
	    && a.digsBed == b.digsBed && a.dugDepth == b.dugDepth && a.dugBank == b.dugBank && sameRing(a.polygon, b.polygon);
}

} // namespace HE
