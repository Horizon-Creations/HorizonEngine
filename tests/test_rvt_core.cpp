#include "doctest.h"
#include <HorizonRendering/RvtTableMirror.h>
#include <HorizonScene/RuntimeVirtualTexture.h>
#include <algorithm>
#include <set>
#include <unordered_map>

// Runtime Virtual Textures, the CPU side (Thema 333, step 1): the layout of a volume, which pages a camera
// needs, that a frame in which nothing changed paints nothing, dirty rects, the shared pool and the page table.

using namespace HE::rvt;

namespace
{
	// 512 m square, 128-texel pages of 0.25 m texels = 32 m pages at mip 0; 16 x 16 pages, 5 mips.
	VolumeDesc square512()
	{
		VolumeDesc d;
		d.origin = { 0.0f, 0.0f };
		d.sizeM = 512.0f;
		return d;
	}
	ViewDesc viewAt(float x, float z, float near = 64.0f)
	{
		ViewDesc v;
		v.cameraXZ = { x, z };
		v.nearRadiusM = near;
		return v;
	}
	size_t countMip(const std::vector<PageRender>& r, int mip)
	{
		return size_t(std::count_if(r.begin(), r.end(), [&](const PageRender& p) { return p.key.mip == mip; }));
	}
}

TEST_CASE("RVT layout: a power-of-two page grid with a mip chain down to one page")
{
	const VolumeLayout L(square512());
	CHECK(L.pagesPerSide(0) == 16);
	CHECK(L.mipCount() == 5);
	CHECK(L.pagesPerSide(4) == 1);
	CHECK(L.pageMeters(0) == doctest::Approx(32.0f));
	CHECK(L.pageMeters(4) == doctest::Approx(512.0f));
	CHECK(L.extentM() == doctest::Approx(512.0f));
	CHECK(L.physicalPageSize() == 136);

	// A volume that is not a power of two rounds its grid up (the extra is simply empty).
	VolumeDesc d = square512();
	d.sizeM = 600.0f;
	const VolumeLayout R(d);
	CHECK(R.pagesPerSide(0) == 32);
	CHECK(R.mipCount() == 6);
	CHECK(R.extentM() == doctest::Approx(1024.0f));

	glm::vec2 mn, mx;
	L.pageRect(0, 2, 3, mn, mx, false);
	CHECK(mn.x == doctest::Approx(64.0f)); CHECK(mn.y == doctest::Approx(96.0f)); CHECK(mx.x == doctest::Approx(96.0f));
	L.pageRect(0, 2, 3, mn, mx, true);       // 4 texels of 0.25 m on every side
	CHECK(mn.x == doctest::Approx(63.0f)); CHECK(mx.y == doctest::Approx(129.0f));

	int x = 0, y = 0;
	L.pageAt(0, { 70.0f, 100.0f }, x, y);
	CHECK(x == 2); CHECK(y == 3);
	L.pageAt(0, { -50.0f, 9999.0f }, x, y);   // outside: clamped to the edge page
	CHECK(x == 0); CHECK(y == 15);

	CHECK(L.mipForMetersPerPixel(0.1f) == 0);
	CHECK(L.mipForMetersPerPixel(0.5f) == 1);
	CHECK(L.mipForMetersPerPixel(1.0f) == 2);
	CHECK(L.mipForMetersPerPixel(1000.0f) == 4);
}

TEST_CASE("RVT: the first frame paints the view coarsest first, and a frame with no change paints nothing")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame();
	const auto first = m.update(v, viewAt(256, 256));
	// The camera square of mip m has half extent 64 * 2^m: 5 x 5 pages at mips 0 and 1, then the volume shrinks it.
	CHECK(countMip(first, 0) == 25);
	CHECK(countMip(first, 1) == 25);
	CHECK(countMip(first, 2) == 16);
	CHECK(countMip(first, 3) == 4);
	CHECK(countMip(first, 4) == 1);
	CHECK(first.size() == 71);
	CHECK(first.front().key.mip == 4);       // the whole volume is covered before any detail
	std::set<uint64_t> keys;
	for (const PageRender& p : first) keys.insert(p.key.pack());
	CHECK(keys.size() == first.size());      // no page twice
	CHECK(m.stats().resident == 71);

	// Nothing moved, nothing changed: the producer has nothing to do, the table is not re-uploaded.
	const uint64_t ver = m.tableVersion(v);
	for (int f = 0; f < 5; ++f)
	{
		m.beginFrame();
		CHECK(m.update(v, viewAt(256, 256)).empty());
	}
	CHECK(m.tableVersion(v) == ver);
}

TEST_CASE("RVT page table: the table kept page by page equals resolve() of every entry after fills, evictions and drops")
{
	// A small pool so the walk evicts; two volumes so one's changes must not touch the other's table.
	RvtManager m(40, 16);
	const uint16_t a = m.addVolume(square512());
	VolumeDesc d2 = square512(); d2.origin = { 1000.0f, 0.0f };
	const uint16_t b = m.addVolume(d2);
	const auto check = [&](uint16_t v) {
		const VolumeLayout& L = m.layout(v);
		for (int mip = 0; mip < L.mipCount(); ++mip)
		{
			const std::vector<uint32_t> t = m.pageTable(v, mip);
			const int n = L.pagesPerSide(mip);
			REQUIRE(t.size() == size_t(n) * size_t(n));
			for (int y = 0; y < n; ++y)
				for (int x = 0; x < n; ++x)
					if (t[size_t(y) * size_t(n) + size_t(x)] != m.resolve(v, mip, x, y))
					{
						FAIL_CHECK("volume " << v << " mip " << mip << " page " << x << "," << y);
						return;
					}
		}
	};
	uint32_t seed = 12345u;
	const auto rnd = [&](float lo, float hi) { seed = seed * 1664525u + 1013904223u; return lo + (hi - lo) * float(seed >> 8) / float(1u << 24); };
	for (int f = 0; f < 60; ++f)
	{
		m.beginFrame();
		ViewDesc va = viewAt(rnd(0, 512), rnd(0, 512), 40.0f);
		va.requested = { PageKey{ a, 0, uint16_t(rnd(0, 16)), uint16_t(rnd(0, 16)) } };
		m.updateAll({ VolumeView{ a, va }, VolumeView{ b, viewAt(1000.0f + rnd(0, 512), rnd(0, 512), 40.0f) } });
		if (f % 7 == 0) check(a);
		if (f % 11 == 0) check(b);
		if (f == 30) m.dropVolumePages(b);
	}
	check(a);
	check(b);
	m.removeVolume(a);
	const uint16_t c = m.addVolume(square512());   // reuses a's id: a fresh, empty table
	check(c);
}

TEST_CASE("RVT page table: a reader that copies only the subtrees takeTableRoots names holds the whole table")
{
	// What a renderer does with IRenderer::UpdateRvtPageTable (HE::RvtTableMirror): its own copy of the table, brought up to
	// date from the named subtrees alone, and its texture, written from the pending rectangles alone. A small pool, so pages
	// are evicted as well as painted.
	RvtManager m(40, 16);
	const uint16_t v = m.addVolume(square512());
	const VolumeLayout& L = m.layout(v);
	HE::RvtTableMirror mine;
	mine.side = uint32_t(L.pagesPerSide(0));
	mine.mips = uint32_t(L.mipCount());
	mine.src.resize(mine.mips);
	std::vector<std::vector<uint32_t>> texture;
	const auto takeAll = [&] {
		for (int mip = 0; mip < L.mipCount(); ++mip) mine.src[size_t(mip)] = m.pageTableRef(v, mip);
		mine.noteWhole();
	};
	const auto upload = [&] {
		if (mine.whole) texture = mine.src;
		else
			for (const auto& r : mine.pending)
				HE::forEachRvtRootRect(mine.side, r.mip, r.x, r.y, [&](int k, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
					const uint32_t n = mine.side >> k;
					for (uint32_t y = y0; y < y0 + h; ++y)
						std::copy_n(mine.src[size_t(k)].begin() + y * n + x0, w, texture[size_t(k)].begin() + y * n + x0);
				});
		mine.pending.clear();
		mine.whole = mine.changed = false;
	};
	std::vector<RvtManager::TableRoot> roots;
	CHECK_FALSE(m.takeTableRoots(v, roots));   // a new volume: everything
	takeAll();
	upload();
	uint32_t seed = 777u;
	const auto rnd = [&](float lo, float hi) { seed = seed * 1664525u + 1013904223u; return lo + (hi - lo) * float(seed >> 8) / float(1u << 24); };
	size_t named = 0, wholes = 0;
	for (int f = 0; f < 80; ++f)
	{
		m.beginFrame();
		ViewDesc view = viewAt(rnd(0, 512), rnd(0, 512), 40.0f);
		view.requested = { PageKey{ v, 0, uint16_t(rnd(0, 16)), uint16_t(rnd(0, 16)) } };
		m.updateAll({ VolumeView{ v, view } });
		if (f == 40) m.dropVolumePages(v);   // resets the table: the next take says "everything"
		if (f % 3 != 0) continue;            // several frames' changes in one take
		if (!m.takeTableRoots(v, roots)) { ++wholes; takeAll(); }
		else
		{
			std::vector<const std::vector<uint32_t>*> table;
			for (int mip = 0; mip < L.mipCount(); ++mip) table.push_back(&m.pageTableRef(v, mip));
			std::vector<IRenderer::RvtTableRoot> rr;
			for (const RvtManager::TableRoot& r : roots) rr.push_back({ r.mip, r.x, r.y });
			named += rr.size();
			REQUIRE(mine.copyRoots(table, rr));
		}
		upload();
		for (int mip = 0; mip < L.mipCount(); ++mip) REQUIRE(texture[size_t(mip)] == m.pageTable(v, mip));
	}
	CHECK(named > 20);
	CHECK(wholes >= 1);
	// Nothing changed since the last take: an empty list, not "everything".
	m.takeTableRoots(v, roots);   // what the last frames left
	CHECK(m.takeTableRoots(v, roots));
	CHECK(roots.empty());
}

TEST_CASE("RVT table mirror: pending roots hold no repeats, and a slot that changes notes its own page only")
{
	HE::RvtTableMirror t;
	t.side = 64;
	t.mips = 7;
	for (uint32_t n = 64; n; n >>= 1) t.src.emplace_back(size_t(n) * n, 0xFFFFFFFFu);
	t.whole = false;
	t.noteRoot(0, 1, 1);
	t.noteRoot(1, 0, 0);   // covers (0; 1, 1), which goes
	t.noteRoot(0, 0, 1);   // under (1; 0, 0): nothing to add
	REQUIRE(t.pending.size() == 1);
	CHECK(t.pending[0].mip == 1);

	t.src[0][2 * 64 + 3] = 5u;                // slot 5: the own page of (0; 3, 2)
	t.src[0][0] = 7u | (2u << 24);            // slot 7: only a coarser page standing in here
	const HE::UUID id{};
	HE::RvtSlotPages slots;
	slots.indexTable(id, t, 8);
	std::unordered_map<HE::UUID, HE::RvtTableMirror> tables{ { id, t } };
	HE::RvtTableMirror& held = tables.at(id);
	held.pending.clear();
	held.changed = false;
	slots.noteSlot(7, tables);                // nothing it knows of reads differently
	CHECK_FALSE(held.changed);
	slots.noteSlot(5, tables);
	REQUIRE(held.pending.size() == 1);
	CHECK((held.pending[0].mip == 0 && held.pending[0].x == 3 && held.pending[0].y == 2));

	// The slot's table released: another table, which names none of its pages, is not sent again.
	std::unordered_map<HE::UUID, HE::RvtTableMirror> others;
	HE::RvtTableMirror& other = others[HE::UUID{ 1, 2 }];
	other.whole = false;
	slots.noteSlot(5, others);
	CHECK_FALSE(other.changed);

	for (int i = 0; i < 2100; ++i) held.noteRoot(0, i % 64, i / 64);
	CHECK(held.whole);                        // past a couple of thousand roots it is cheaper to say "everything"
}

TEST_CASE("RVT feedback: a reported page far outside the camera square is painted with its ancestors, then nothing")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame();
	m.update(v, viewAt(16, 16, 16.0f));                // the camera in a corner, a small square
	ViewDesc fb = viewAt(16, 16, 16.0f);
	fb.requested = { PageKey{ v, 0, 14, 14 }, PageKey{ v, 0, 14, 14 },   // a far mip-0 page, reported twice
	                 PageKey{ v, 0, 99, 0 }, PageKey{ uint16_t(v + 1), 0, 1, 1 } };   // out of range / another volume: dropped
	m.beginFrame();
	const auto r = m.update(v, fb);
	std::set<uint64_t> keys;
	for (const PageRender& p : r) keys.insert(p.key.pack());
	CHECK(keys.size() == r.size());
	CHECK(keys.count(PageKey{ v, 0, 14, 14 }.pack()) == 1);
	CHECK(keys.count(PageKey{ v, 1, 7, 7 }.pack()) == 1);      // its parent, outside mip 1's square too
	CHECK(keys.count(PageKey{ v, 2, 3, 3 }.pack()) == 1);
	CHECK(r.size() == 3);                                      // mip 3 and 4 were already in the square's fill
	for (const PageRender& p : r)                              // the table now points the far pixel at its own page
		if (p.key.mip == 0) CHECK(m.resolve(v, 0, 14, 14) == packPageTableEntry(p.slot, 0));

	// Still reported, nothing changed: nothing to paint, the table stays.
	const uint64_t ver = m.tableVersion(v);
	for (int f = 0; f < 3; ++f) { m.beginFrame(); CHECK(m.update(v, fb).empty()); }
	CHECK(m.tableVersion(v) == ver);
}

TEST_CASE("RVT: the per-frame budget spreads the first fill, coarse pages first")
{
	RvtManager m(1000, 10);
	const uint16_t v = m.addVolume(square512());
	size_t total = 0;
	for (int f = 0; f < 20 && total < 71; ++f)
	{
		m.beginFrame();
		const auto r = m.update(v, viewAt(256, 256));
		CHECK(r.size() <= 10);
		if (f == 0)
		{
			// 5 pages at mips 4 and 3, then the nearest-first rest: never a mip 0 page before the coverage exists.
			for (size_t i = 0; i < 5; ++i) CHECK(r[i].key.mip >= 3);
			CHECK(m.stats().wantedMissing == 61);
		}
		total += r.size();
	}
	CHECK(total == 71);
	m.beginFrame();
	CHECK(m.update(v, viewAt(256, 256)).empty());
}

TEST_CASE("RVT: moving the camera paints only the pages that came into view")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame(); m.update(v, viewAt(256, 256));
	m.beginFrame();
	const auto r = m.update(v, viewAt(288, 256));    // one mip-0 page to the right
	CHECK(r.size() == 5);                            // a new column of 5 pages at mip 0, nothing coarser changed
	CHECK(countMip(r, 0) == 5);
	for (const PageRender& p : r) CHECK_FALSE(p.repaint);
}

TEST_CASE("RVT: a dirty rect re-paints exactly the pages it touches, once")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame(); m.update(v, viewAt(256, 256));

	CHECK(m.invalidateRect(v, { 1000, 1000 }, { 1010, 1010 }) == 0);     // outside the volume

	// A stroke in the middle of one page: that page at every mip (5 mips), nothing else.
	CHECK(m.invalidateRect(v, { 240, 240 }, { 245, 245 }) == 5);
	CHECK(m.stats().dirty == 5);
	m.beginFrame();
	const uint64_t ver = m.tableVersion(v);
	const auto r = m.update(v, viewAt(256, 256));
	CHECK(r.size() == 5);
	for (const PageRender& p : r) { CHECK(p.repaint); CHECK(p.rectMin.x <= 240.0f); CHECK(p.rectMax.x >= 245.0f); }
	CHECK(m.tableVersion(v) == ver);                 // a repaint does not change residency
	CHECK(m.stats().dirty == 0);
	m.beginFrame();
	CHECK(m.update(v, viewAt(256, 256)).empty());

	// A stroke on a page edge reaches into the neighbour through the border texels.
	CHECK(m.invalidateRect(v, { 255.5f, 240 }, { 255.9f, 245 }) >= 2);
	CHECK(m.isDirty({ v, 0, 7, 7 }));
	CHECK(m.isDirty({ v, 0, 8, 7 }));
	CHECK_FALSE(m.isDirty({ v, 0, 9, 7 }));

	// A parameter or material change dirties the whole volume.
	CHECK(m.invalidateVolume(v) == m.stats().resident);
}

TEST_CASE("RVT: a page is stale per layer, and a repaint names exactly the stale layers")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame();
	for (const PageRender& p : m.update(v, viewAt(256, 256))) CHECK(p.layers == kRvtAllLayers);   // first paint: everything
	const uint32_t resident = m.stats().resident;

	// Layer 1 (normal) only, whole volume: every page is dirty, in that layer alone.
	CHECK(m.invalidateVolume(v, 1u << 1) == resident);
	CHECK(m.stats().dirty == resident);
	CHECK(m.stats().dirtyLayer[0] == 0);
	CHECK(m.stats().dirtyLayer[1] == resident);
	CHECK(m.stats().dirtyLayer[2] == 0);
	CHECK(m.dirtyLayers({ v, 0, 7, 7 }) == (1u << 1));

	// A rect in layer 2 on top: the page under it carries both, its neighbours only layer 1.
	CHECK(m.invalidateRect(v, { 240, 240 }, { 245, 245 }, 1u << 2) == 5);
	CHECK(m.dirtyLayers({ v, 0, 7, 7 }) == ((1u << 1) | (1u << 2)));
	CHECK(m.dirtyLayers({ v, 0, 6, 7 }) == (1u << 1));
	CHECK(m.stats().dirtyLayer[2] == 5);
	CHECK(m.stats().dirty == resident);              // still one page count, not one per layer

	// The repaint of a page asks for the layers that are stale, nothing more, and clears them.
	m.beginFrame();
	const auto r = m.update(v, viewAt(256, 256));
	REQUIRE(r.size() == resident);
	int withLayer2 = 0;
	for (const PageRender& p : r)
	{
		CHECK(p.repaint);
		CHECK((p.layers & (1u << 0)) == 0);          // nobody marked the colour layer: it is never repainted
		CHECK((p.layers & (1u << 1)) != 0);          // every page was stale in layer 1
		if (p.layers & (1u << 2)) ++withLayer2;
		if (p.key.mip == 0) CHECK(p.layers == ((p.key.x == 7 && p.key.y == 7) ? ((1u << 1) | (1u << 2)) : (1u << 1)));
	}
	CHECK(withLayer2 == 5);                          // the stroke's page at each of the 5 mips
	CHECK(m.stats().dirty == 0);
	CHECK(m.stats().dirtyLayer[1] == 0);
	m.beginFrame();
	CHECK(m.update(v, viewAt(256, 256)).empty());

	// A layer mask of 0 (or bits outside the three layers) marks nothing and is no news.
	const uint64_t dv = m.dirtyVersion();
	CHECK(m.invalidateVolume(v, 0) == 0);
	CHECK(m.invalidateRect(v, { 0, 0 }, { 512, 512 }, 0x80) == 0);
	CHECK(m.dirtyVersion() == dv);
	// Marking a layer a page already has stale is no news either; adding a new one is.
	CHECK(m.invalidateVolume(v, 1u << 0) == resident);
	const uint64_t dv1 = m.dirtyVersion();
	CHECK(dv1 > dv);
	CHECK(m.invalidateVolume(v, 1u << 0) == resident);
	CHECK(m.dirtyVersion() == dv1);
	CHECK(m.invalidateVolume(v, 1u << 2) == resident);
	CHECK(m.dirtyVersion() > dv1);

	// The debug view's stale mark follows "any layer".
	const std::vector<uint32_t> marked = m.pageTable(v, 0, true);
	for (uint32_t e : marked) CHECK(pageTableStale(e));
}

TEST_CASE("RVT: the debug view's stale mark rides in bit 30 of the table entry, only on request, and follows the dirty flag")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame(); m.update(v, viewAt(256, 256));
	const std::vector<uint32_t> clean = m.pageTable(v, 0);
	const uint64_t dv0 = m.dirtyVersion();

	// Nothing dirty: the marked table is the plain one.
	CHECK(m.pageTable(v, 0, /*markStale=*/true) == clean);

	CHECK(m.invalidateRect(v, { 240, 240 }, { 245, 245 }) == 5);
	CHECK(m.dirtyVersion() > dv0);                    // the driver's cue to upload the table again
	CHECK(m.invalidateRect(v, { 240, 240 }, { 245, 245 }) == 5);   // already dirty: counted, no news
	const uint64_t dv1 = m.dirtyVersion();
	CHECK(m.invalidateRect(v, { 240, 240 }, { 245, 245 }) == 5);
	CHECK(m.dirtyVersion() == dv1);

	// Without the request the table does not change (every backend decodes it as it always did).
	CHECK(m.pageTable(v, 0) == clean);
	const std::vector<uint32_t> marked = m.pageTable(v, 0, true);
	int stale = 0;
	for (size_t i = 0; i < marked.size(); ++i)
	{
		CHECK(marked[i] != kPageTableInvalid);
		CHECK((marked[i] & ~kPageTableStale) == clean[i]);   // only that one bit differs
		CHECK(pageTableMip(marked[i]) == pageTableMip(clean[i]));
		CHECK(pageTableSlot(marked[i]) == pageTableSlot(clean[i]));
		if (pageTableStale(marked[i])) ++stale;
	}
	CHECK(stale == 1);                                 // the one mip-0 page under the stroke
	CHECK(pageTableStale(m.pageTable(v, 0, true)[size_t(7) * 16 + 7]));

	// A repaint clears it.
	m.beginFrame(); m.update(v, viewAt(256, 256));
	CHECK(m.dirtyVersion() > dv1);
	for (uint32_t e : m.pageTable(v, 0, true)) CHECK_FALSE(pageTableStale(e));
	for (int mip = 0; mip < 5; ++mip)
		for (uint32_t e : m.pageTable(v, mip, true)) CHECK_FALSE(pageTableStale(e));
	CHECK(pageTableStale(kPageTableInvalid) == false);   // "no page" is never a stale page
}

TEST_CASE("RVT: a full pool evicts the least recently used page, never one the view needs or a pinned one")
{
	RvtManager m(80, 100000);                         // 71 pages for the view, 9 spare
	const uint16_t v = m.addVolume(square512());
	m.beginFrame(); m.update(v, viewAt(256, 256));
	CHECK(m.freeSlots() == 9);

	m.beginFrame();
	m.update(v, viewAt(40, 40));                      // a far corner: many new pages, the old ones are stale
	CHECK(m.stats().evictions > 0);
	CHECK(m.stats().starved == 0);
	for (int y = 0; y <= 3; ++y)
		for (int x = 0; x <= 3; ++x)
			CHECK(pageTableMip(m.resolve(v, 0, x, y)) == 0);     // everything the new view needs is there at full detail
	// Pages both views share (here: all of mip 2, one of mip 1) were touched by the new view, so they were
	// not among the victims even though they are as old as the stale ones.
	for (int y = 0; y <= 2; ++y)
		for (int x = 0; x <= 2; ++x)
		{
			CHECK(pageTableMip(m.resolve(v, 1, x, y)) == 1);
			CHECK(pageTableMip(m.resolve(v, 2, x, y)) == 2);
		}
	CHECK(m.stats().evictions == 15);                 // 24 new pages, 9 free slots
	CHECK(m.isResident({ v, 4, 0, 0 }));              // the pinned whole-volume page survived
	CHECK(m.isResident({ v, 3, 1, 1 }));
}

TEST_CASE("RVT: a pool too small for the view starves instead of evicting what the view needs")
{
	RvtManager m(10, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame();
	m.update(v, viewAt(256, 256));
	const Stats s = m.stats();
	CHECK(s.resident == 10);
	CHECK(s.starved > 0);
	CHECK(s.wantedMissing > 0);
	CHECK(m.isResident({ v, 4, 0, 0 }));              // the coverage pages went in first
}

TEST_CASE("RVT: a pool that grew takes the pages it starved for, and keeps every page it had")
{
	RvtManager m(10, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame();
	m.update(v, viewAt(256, 256));
	const Stats before = m.stats();
	REQUIRE(before.starved > 0);
	const std::vector<uint32_t> table0 = m.pageTable(v, 4);
	m.growPool(200);
	CHECK(m.poolSlots() == 200);
	CHECK(m.freeSlots() == 190);
	CHECK(m.pageTable(v, 4) == table0);              // nothing that was resident moved
	m.growPool(100);                                 // never shrinks
	CHECK(m.poolSlots() == 200);
	m.beginFrame();
	m.update(v, viewAt(256, 256));
	const Stats after = m.stats();
	CHECK(after.starved == before.starved);          // the view fits now: no request found the pool full
	CHECK(after.resident > 10);
	CHECK(after.wantedMissing == 0);
}

TEST_CASE("RVT: a moved volume keeps the pages that land on its new grid, with their slots, and frees the rest")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());
	m.beginFrame();
	m.update(v, viewAt(256, 256, 1024.0f));            // every page of every mip
	REQUIRE(m.stats().resident == 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2 + 1);
	const uint32_t slot88 = m.pageTable(v, 0)[8 * 16 + 8] & 0xFFFFFFu;
	const uint32_t slot1 = m.pageTable(v, 1)[4 * 8 + 4] & 0xFFFFFFu;

	const uint16_t w = m.moveVolume(v, { 4, -2 });     // 128 m east, 64 m south
	CHECK(w != v);
	CHECK_FALSE(m.hasVolume(v));
	CHECK(m.stats().resident + m.freeSlots() == m.poolSlots());   // every slot is a page or free, none twice
	CHECK((m.pageTable(w, 0)[10 * 16 + 4] & 0xFFFFFFu) == slot88); // mip 0 (8, 8) is (4, 10) now, same picture
	CHECK((m.pageTable(w, 1)[5 * 8 + 2] & 0xFFFFFFu) == slot1);    // mip 1 moves by (2, -1)
	CHECK_FALSE(m.isResident(PageKey{ w, 0, 11, 9 }));             // was (15, 7): the old edge ring is dropped
	CHECK_FALSE(m.isResident(PageKey{ w, 2, 3, 0 }));              // 2 pages south at mip 2 is half a page: mip 2 dropped
	CHECK_FALSE(m.isResident(PageKey{ w, 0, 15, 5 }));             // east strip: nothing there before
	// The rebuilt table is the one resolve() gives entry by entry.
	const VolumeLayout L(square512());
	for (int mip = 0; mip < L.mipCount(); ++mip)
	{
		const std::vector<uint32_t> t = m.pageTable(w, mip);
		const int n = L.pagesPerSide(mip);
		for (int y = 0; y < n; ++y)
			for (int x = 0; x < n; ++x) REQUIRE(t[size_t(y) * size_t(n) + size_t(x)] == m.resolve(w, mip, x, y));
	}
	// The moved square fills in what it lacks and wants nothing twice.
	m.beginFrame();
	m.update(w, viewAt(256, 256, 1024.0f));
	CHECK(m.stats().resident == 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2 + 1);
	CHECK(m.stats().resident + m.freeSlots() == m.poolSlots());
}

TEST_CASE("RVT: wide pages are painted one a frame")
{
	RvtManager m(1000, 100000);
	m.setWidePageMeters(256.0f);                       // mip 3 (256 m, 4 pages) and mip 4 (512 m, 1 page)
	const uint16_t v = m.addVolume(square512());
	for (int frame = 0; frame < 5; ++frame)
	{
		m.beginFrame();
		const std::vector<PageRender> r = m.update(v, viewAt(256, 256, 1024.0f));
		CHECK(countMip(r, 3) + countMip(r, 4) == 1);
		if (frame == 0) CHECK(countMip(r, 0) == 256);    // the rest is not held up
	}
	m.beginFrame();
	CHECK(m.update(v, viewAt(256, 256, 1024.0f)).empty());   // all five there after five frames
}

TEST_CASE("RVT: reported pages are painted youngest report first, an out-of-view report is not painted, and reports have their own budget")
{
	RvtManager m(1000, 100000);
	const uint16_t v = m.addVolume(square512());       // mip 0: 16 x 16 pages of 32 m
	m.beginFrame();
	m.update(v, viewAt(16, 16, 1.0f));                  // the camera's own page of every mip: nothing is bare afterwards
	m.setMaxRendersPerFrame(1);

	// Near the camera but reported long ago, against far and reported just now: the trail of a fast camera loses.
	ViewDesc view = viewAt(16, 16, 1.0f);
	view.requested    = { PageKey{ v, 0, 2, 0 }, PageKey{ v, 0, 15, 15 } };
	view.requestedAge = { 3, 0 };
	m.beginFrame();
	std::vector<PageRender> r = m.update(v, view);
	REQUIRE(r.size() == 1);
	CHECK(r[0].key.x * (1 << r[0].key.mip) >= 8);       // the young report or an ancestor of it: the far side, not the near page

	// A report no pixel renewed is not painted at all.
	view.requested    = { PageKey{ v, 0, 5, 9 } };
	view.requestedAge = { kRvtReportOutOfView };
	m.beginFrame();
	CHECK(m.update(v, view).empty());

	// Reports may take the larger budget; the square's own pages stay at the plain one.
	m.setMaxReportedRendersPerFrame(3);
	view = viewAt(400, 16, 1.0f);                       // a new square: mip 0-2 pages nobody reported
	view.requested    = { PageKey{ v, 0, 9, 9 }, PageKey{ v, 0, 9, 10 }, PageKey{ v, 0, 10, 9 }, PageKey{ v, 0, 10, 10 } };
	view.requestedAge = { 0, 0, 0, 0 };
	m.beginFrame();
	r = m.update(v, view);
	REQUIRE(r.size() == 3);
	for (const PageRender& p : r)                       // all three under the reported block, none at the camera
	{
		glm::vec2 mn, mx;
		m.layout(v).pageRect(p.key.mip, p.key.x, p.key.y, mn, mx, false);
		CHECK(mn.x < 11 * 32.0f);
		CHECK(mx.x > 9 * 32.0f);
		CHECK(mx.y > 9 * 32.0f);                        // the camera's row is y < 32
	}
}

TEST_CASE("RVT: a report nobody renewed holds no slot against a page in view")
{
	// The two coarsest mips whole (pinned, 5 pages), the camera's page of the three finer ones, and one reported page with its
	// two ancestors below those: a pool of 11, full.
	RvtManager m(11, 100000);
	const uint16_t v = m.addVolume(square512());
	ViewDesc view = viewAt(16, 16, 1.0f);
	view.requested    = { PageKey{ v, 0, 5, 9 } };
	view.requestedAge = { 0 };
	m.beginFrame();
	m.update(v, view);
	REQUIRE(m.stats().resident == 11);
	REQUIRE(m.freeSlots() == 0);
	REQUIRE(m.stats().starved == 0);

	// The camera has left that page behind (its report is out of view) and looks at another: it and its two ancestors get the three slots.
	view.requested    = { PageKey{ v, 0, 5, 9 }, PageKey{ v, 0, 15, 15 } };
	view.requestedAge = { kRvtReportOutOfView, 0 };
	m.beginFrame();
	const std::vector<PageRender> r = m.update(v, view);
	CHECK(r.size() == 3);
	CHECK(m.stats().starved == 0);
	CHECK(m.stats().wantedMissing == 0);
}

TEST_CASE("RVT page table: every entry falls back to the nearest resident coarser page")
{
	RvtManager m(1000, 5);                            // only the 5 pinned coverage pages in frame one
	const uint16_t v = m.addVolume(square512());
	for (int mip = 0; mip < 5; ++mip)
		for (uint32_t e : m.pageTable(v, mip)) CHECK(e == kPageTableInvalid);   // nothing painted yet

	m.beginFrame(); m.update(v, viewAt(256, 256));
	CHECK(m.stats().resident == 5);
	const auto t0 = m.pageTable(v, 0);
	REQUIRE(t0.size() == 256);
	for (uint32_t e : t0) { CHECK(e != kPageTableInvalid); CHECK(pageTableMip(e) == 3); }   // the 2x2 mip is the finest there is
	// Mip 3's own 2x2 pages point to themselves; slots are distinct.
	std::set<uint32_t> slots;
	for (uint32_t e : m.pageTable(v, 3)) { CHECK(pageTableMip(e) == 3); slots.insert(pageTableSlot(e)); }
	CHECK(slots.size() == 4);

	// Once the fine pages arrive the table points at them.
	for (int f = 0; f < 30; ++f) { m.beginFrame(); m.update(v, viewAt(256, 256)); }
	CHECK(pageTableMip(m.resolve(v, 0, 8, 8)) == 0);
	CHECK(pageTableMip(m.resolve(v, 0, 0, 0)) >= 2);  // far from the camera only a coarse page exists
}

TEST_CASE("RVT segmentation: volumes share one pool, a dropped tile gives its slots back")
{
	RvtManager m(200, 100000);
	VolumeDesc a = square512();
	VolumeDesc b = square512();
	b.origin = { 512.0f, 0.0f };                      // the neighbouring tile
	const uint16_t va = m.addVolume(a), vb = m.addVolume(b);
	CHECK(va != vb);
	m.beginFrame();
	m.update(va, viewAt(500, 256));                   // the camera is at the shared edge: both tiles are in view
	m.update(vb, viewAt(500, 256));
	CHECK(m.stats().resident > 71);
	const uint32_t usedBoth = m.stats().resident;

	std::set<uint32_t> slots;                         // one pool: no slot is used by two pages
	for (int mip = 0; mip < 5; ++mip)
	{
		for (uint32_t e : m.pageTable(va, mip)) if (e != kPageTableInvalid && pageTableMip(e) == mip) slots.insert(pageTableSlot(e));
		for (uint32_t e : m.pageTable(vb, mip)) if (e != kPageTableInvalid && pageTableMip(e) == mip) slots.insert(pageTableSlot(e));
	}
	CHECK(slots.size() == usedBoth);

	m.removeVolume(vb);                               // the tile unloads
	CHECK(m.stats().resident < usedBoth);
	CHECK(m.freeSlots() == 200 - m.stats().resident);
	CHECK_FALSE(m.hasVolume(vb));
	CHECK(m.addVolume(b) == vb);                      // the id is reused, the new tile starts empty
	CHECK(m.pageTable(vb, 4)[0] == kPageTableInvalid);
}

TEST_CASE("RVT segmentation: updateAll gives every volume its coverage first and pays one budget")
{
	RvtManager m(1000, 10);                           // ten pages a frame for BOTH volumes
	VolumeDesc a = square512();
	VolumeDesc b = square512();
	b.origin = { 512.0f, 0.0f };
	const uint16_t va = m.addVolume(a), vb = m.addVolume(b);
	m.beginFrame();
	const auto r = m.updateAll({ { va, viewAt(500, 256) }, { vb, viewAt(500, 256) } });
	REQUIRE(r.size() == 10);
	// Each volume has 71 wanted pages; the first ten are the coverage of BOTH (top mip first), not ten of the first volume.
	size_t topA = 0, topB = 0;
	for (const PageRender& p : r)
	{
		CHECK(p.key.mip >= 3);                        // nothing finer before every volume is covered
		if (p.key.mip == 4 && p.key.volume == va) ++topA;
		if (p.key.mip == 4 && p.key.volume == vb) ++topB;
	}
	CHECK(topA == 1);
	CHECK(topB == 1);
	CHECK(m.missing(va) + m.missing(vb) == m.stats().wantedMissing);
	CHECK(m.missing(va) > 0);
	CHECK(m.missing(vb) > 0);

	// The control: one update() per volume. The first volume spends the whole budget, the second has no coverage at all.
	RvtManager c(1000, 10);
	const uint16_t ca = c.addVolume(a), cb = c.addVolume(b);
	c.beginFrame();
	const auto ra = c.update(ca, viewAt(500, 256));
	const auto rb = c.update(cb, viewAt(500, 256));
	CHECK(ra.size() == 10);
	CHECK(rb.empty());
}

TEST_CASE("RVT segmentation: volumes that do not fit one pool settle instead of evicting each other forever")
{
	// The camera at the border of two volumes wants W pages in all; the pool holds 20 fewer. One-by-one updates would let A
	// evict the pages B still needs (not yet touched this frame) and B take them back next frame, for ever. updateAll protects
	// every wanted page first, so after the pool has filled a static view paints nothing and evicts nothing.
	uint32_t wanted = 0;
	{
		RvtManager big(10000, 10000);
		VolumeDesc a = square512(), b = square512();
		b.origin = { 512.0f, 0.0f };
		const uint16_t va = big.addVolume(a), vb = big.addVolume(b);
		big.beginFrame();
		big.updateAll({ { va, viewAt(500, 256) }, { vb, viewAt(500, 256) } });
		wanted = big.stats().resident;
	}
	REQUIRE(wanted > 60);
	RvtManager m(wanted - 20, 1000);
	VolumeDesc a = square512();
	VolumeDesc b = square512();
	b.origin = { 512.0f, 0.0f };
	const uint16_t va = m.addVolume(a), vb = m.addVolume(b);
	for (int f = 0; f < 3; ++f) { m.beginFrame(); m.updateAll({ { va, viewAt(500, 256) }, { vb, viewAt(500, 256) } }); }
	const uint32_t evictions = m.stats().evictions;
	CHECK(m.stats().resident == wanted - 20);         // the pool is full
	CHECK(m.stats().starved > 0);                     // and says so
	CHECK(m.missing(va) + m.missing(vb) == 20);
	uint32_t painted = 0;
	for (int f = 0; f < 10; ++f)
	{
		m.beginFrame();
		painted += uint32_t(m.updateAll({ { va, viewAt(500, 256) }, { vb, viewAt(500, 256) } }).size());
	}
	CHECK(painted == 0);                              // no ping-pong
	CHECK(m.stats().evictions == evictions);
}

TEST_CASE("RVT segmentation: dropping one volume frees exactly its slots and leaves the others")
{
	RvtManager m(1000, 1000);
	VolumeDesc a = square512();
	VolumeDesc b = square512();
	b.origin = { 512.0f, 0.0f };
	const uint16_t va = m.addVolume(a), vb = m.addVolume(b);
	m.beginFrame();
	m.updateAll({ { va, viewAt(500, 256) }, { vb, viewAt(500, 256) } });
	const uint32_t both = m.stats().resident;
	std::vector<uint32_t> tableB;
	for (uint32_t e : m.pageTable(vb, 0)) tableB.push_back(e);
	m.dropVolumePages(va);
	CHECK(m.stats().resident < both);
	CHECK(m.freeSlots() == 1000 - m.stats().resident);
	CHECK(m.pageTable(vb, 0) == tableB);              // the other volume's table is untouched
	for (uint32_t e : m.pageTable(va, 0)) CHECK(e == kPageTableInvalid);
}
