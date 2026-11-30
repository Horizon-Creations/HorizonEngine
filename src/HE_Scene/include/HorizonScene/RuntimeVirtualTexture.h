#pragma once
// Runtime Virtual Textures (Thema 333, docs/rvt-design-2026-11-04.md): the CPU side.
//
// A landscape material is expensive per pixel (layer blend, auto rules, texture bombing). An RVT paints
// it ONCE, top-down, into small "pages" of a shared pool and the landscape then only reads the pages
// through a page table. This file is the bookkeeping, with no GPU in it:
//
//   VolumeLayout   the geometry of one volume (a square world rect cut into pages, with a mip chain)
//   RvtManager     many volumes sharing one page pool: which pages the camera needs, which of them must
//                  be (re)painted THIS frame (and nothing else), LRU eviction, dirty rects, and the
//                  page-table texels the shader samples
//
// Segmenting a landscape = one volume per tile or region, all in the same pool (global budget).
// The producer (renderer, step 2) paints exactly the PageRender list update() returns; the consumer
// (landscape shader, step 3) samples the table from pageTable().
#include <glm/vec2.hpp>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace HE::rvt
{

struct VolumeDesc
{
	glm::vec2 origin{0.0f};           // world XZ of the min corner
	float     sizeM          = 512.0f;   // edge of the square the volume must cover (metres)
	int       pageSize       = 128;      // payload texels per page side
	int       border         = 4;        // extra texels on every side, painted too, so bilinear/aniso never leave the page
	float     finestMetersPerTexel = 0.25f;   // mip 0
};

struct PageKey
{
	uint16_t volume = 0;
	uint8_t  mip    = 0;
	uint16_t x      = 0;
	uint16_t y      = 0;
	uint64_t pack() const { return (uint64_t(volume) << 40) | (uint64_t(mip) << 32) | (uint64_t(x) << 16) | y; }
	bool operator==(const PageKey& o) const { return pack() == o.pack(); }
};

// Geometry of one volume. mip 0 is the finest; the top mip is a single page for the whole volume.
class VolumeLayout
{
public:
	VolumeLayout() = default;
	explicit VolumeLayout(const VolumeDesc& d);

	const VolumeDesc& desc() const { return m_desc; }
	int      mipCount() const { return m_mipCount; }
	int      pagesPerSide(int mip) const { return m_pages0 >> mip; }
	uint64_t pageCount(int mip) const { return uint64_t(pagesPerSide(mip)) * uint64_t(pagesPerSide(mip)); }
	float    extentM() const { return m_extentM; }                 // >= desc.sizeM: pages0 is a power of two
	float    texelMeters(int mip) const { return m_desc.finestMetersPerTexel * float(1 << mip); }
	float    pageMeters(int mip) const { return texelMeters(mip) * float(m_desc.pageSize); }
	int      physicalPageSize() const { return m_desc.pageSize + 2 * m_desc.border; }

	// World rect of a page's payload / of the part that is painted (payload + border).
	void pageRect(int mip, int x, int y, glm::vec2& mn, glm::vec2& mx, bool withBorder) const;
	// The page of `mip` that contains a world point (clamped to the volume).
	void pageAt(int mip, glm::vec2 world, int& x, int& y) const;
	// The sharpest mip whose texel is not finer than `metersPerPixel` (clamped).
	int  mipForMetersPerPixel(float metersPerPixel) const;

private:
	VolumeDesc m_desc;
	int        m_pages0   = 1;
	int        m_mipCount = 1;
	float      m_extentM  = 0.0f;
};

struct ViewDesc
{
	glm::vec2 cameraXZ{0.0f};
	// Half extent (metres) around the camera that is served by mip 0. Mip m serves the square of half
	// extent nearRadiusM * 2^m, so every mip needs about the same number of pages.
	float     nearRadiusM = 64.0f;
	// Pages the GPU reported as sampled (the feedback of the lookup, RvtLookup.h: the mip each pixel WANTS), on top of the
	// square above: they are wanted like the square's, and so is every coarser page above them (the fallback chain the shader
	// would read while a fine one is still missing). Keys of other volumes are ignored. Empty = the square alone.
	std::vector<PageKey> requested;
	// How long ago each of them was last reported, in whatever steps the caller counts (parallel to requested; empty = all
	// just now). Missing pages are painted youngest report first, then nearest: a camera that outruns the painting left a
	// trail of pages it asked for and never got, behind it and nearer than anything it looks at now, and nearest-first
	// alone kept painting that trail. The square's pages nobody reported come after every reported one.
	// kRvtReportOutOfView = no pixel renewed the report for longer than a page in view goes without one: kept while nothing
	// in view needs its slot (it goes after the pages nobody names at all), and never painted. At 300 m/s that trail held the
	// pool against the ground ahead.
	std::vector<uint16_t> requestedAge;
};
constexpr uint16_t kRvtReportOutOfView = 0xFFFF;

// One volume and the view it is looked at through, for updateAll().
struct VolumeView
{
	uint16_t volume = 0;
	ViewDesc view;
};

// The pool has three layers per page (colour; normal; AO + roughness): a page is stale per layer, so a changed roughness
// repaints the AO/roughness layer of the page and leaves the colour and normal layers as they are. Bit k = layer k.
constexpr uint8_t kRvtLayerCount = 3;
constexpr uint8_t kRvtAllLayers  = (1u << kRvtLayerCount) - 1u;

// One page the producer has to paint now.
struct PageRender
{
	PageKey   key;
	uint32_t  slot = 0;              // index into the pool (array slice)
	glm::vec2 rectMin{0.0f};         // world rect to paint, border included
	glm::vec2 rectMax{0.0f};
	bool      repaint = false;       // false: first paint; true: it was resident but dirty
	uint8_t   layers = kRvtAllLayers;// which layers to paint: all on a first paint, the stale ones on a repaint
};

struct Stats
{
	uint32_t poolSlots     = 0;
	uint32_t resident      = 0;
	uint32_t dirty         = 0;              // pages with at least one stale layer
	uint32_t dirtyLayer[kRvtLayerCount] = { 0, 0, 0 };   // pages whose layer k is stale
	uint32_t pinned        = 0;
	uint32_t renderedLastUpdate = 0;
	uint32_t wantedMissing = 0;      // still missing after the per-frame budget
	uint32_t evictions     = 0;      // total
	uint32_t starved       = 0;      // requests that found no evictable slot (pool too small for the view)
	uint64_t totalRendered = 0;
};

// No resident page / entry value: 0xFFFFFFFF. Otherwise slot | effectiveMip << 24 (slot < 2^24, mip < 32).
constexpr uint32_t kPageTableInvalid = 0xFFFFFFFFu;
inline uint32_t packPageTableEntry(uint32_t slot, int effectiveMip) { return (slot & 0xFFFFFFu) | (uint32_t(effectiveMip) << 24); }
inline uint32_t pageTableSlot(uint32_t e) { return e & 0xFFFFFFu; }
// Bit 30 (the mip byte's bit 6) is the debug view's "this page is stale" mark: set only by pageTable(.., markStale = true), which
// the driver asks for while the editor's RVT debug view is on, so a normal table never carries it. A mip is < 32, so the mark
// never collides with it, and every backend's table upload keeps the mip byte as it is (`eff << 24`), so it reaches the shader.
// 0xFFFFFFFF stays unique: a real entry never has slot 0xFFFFFF.
constexpr uint32_t kPageTableStale = 1u << 30;
inline int      pageTableMip(uint32_t e) { return int((e >> 24) & 0x3Fu); }
inline bool     pageTableStale(uint32_t e) { return e != kPageTableInvalid && (e & kPageTableStale) != 0; }

class RvtManager
{
public:
	// poolSlots = how many physical pages exist (budget / bytes per page). maxRendersPerFrame caps update().
	// pinnedMips: the coarsest mips of every volume that never get evicted (whole-volume fallback).
	RvtManager(uint32_t poolSlots, uint32_t maxRendersPerFrame, int pinnedMips = 2);

	uint16_t addVolume(const VolumeDesc& d);
	void     removeVolume(uint16_t id);               // frees its pages
	bool     hasVolume(uint16_t id) const { return id < m_volumes.size() && m_volumes[id].live; }
	const VolumeLayout& layout(uint16_t id) const { return m_volumes[id].layout; }

	// Everything the camera needs at this view; returns what must be painted now (<= maxRendersPerFrame,
	// no fallback chain first, then dirty/missing nearest the camera). Resident, clean, in-view pages cost nothing:
	// a frame in which nothing changed returns an empty list. The pages are assumed painted by the caller.
	std::vector<PageRender> update(uint16_t volume, const ViewDesc& view);
	// The same for SEVERAL volumes in one pool (a landscape cut into tiles, one volume each). Two phases, which one-by-one
	// update() calls cannot do: first every wanted page of every volume is touched (so no volume's allocation evicts a page
	// another volume needs this frame), then the wants of all of them are ranked together (pages with nothing to fall back
	// on first, coarsest first, then by distance to the camera) and paid for from ONE per-frame budget. Call it once per
	// frame instead of update().
	std::vector<PageRender> updateAll(const std::vector<VolumeView>& views);
	// Pages the last updateAll/update wanted for this volume that are still not resident (the budget, or a full pool).
	uint32_t missing(uint16_t volume) const { return volume < m_missing.size() ? m_missing[volume] : 0; }
	void beginFrame() { ++m_frame; m_stats.renderedLastUpdate = 0; }
	void setMaxRendersPerFrame(uint32_t n) { m_maxRenders = n; }   // the paint budget; takes effect with the next update
	// A larger budget for the pages pixels reported within the view's time (ViewDesc::requestedAge): what a fast camera looks
	// at may take this many, the square around the camera and the first cover keep the plain budget. 0 = the plain one.
	void setMaxReportedRendersPerFrame(uint32_t n) { m_maxReported = n; }
	// At most one page a frame whose edge is `metres` or more (0 = no limit): such a page draws kilometres of ground at once.
	void setWidePageMeters(float metres) { m_wideM = metres; }

	// A content change in a world rect (paint stroke, sculpt, parameter): resident pages that overlap it
	// (border included) become dirty. Returns how many. `layers` (bit k = layer k) says which of the page's layers the change
	// touches: only those are stale afterwards (and repainted), the others keep their picture. Default: all three.
	uint32_t invalidateRect(uint16_t volume, glm::vec2 mn, glm::vec2 mx, uint8_t layers = kRvtAllLayers);
	uint32_t invalidateVolume(uint16_t volume, uint8_t layers = kRvtAllLayers);   // material recompiled, switch/parameter changed
	void     dropVolumePages(uint16_t volume);         // tile unloaded: pages are free again at once
	// The volume's square moves by `deltaPages` mip-0 pages (its anchor moved; the layout stays): returns a NEW volume id that
	// holds every page that lands on a page of the moved square at the same mip (its slot and picture kept, no repaint), the
	// old id is gone. Dropped (slot free): pages of a mip the move is not a whole number of pages at, pages that fall outside,
	// and the outermost ring of the old square (its border was painted against the old edge). A new id, so feedback still
	// reporting old coordinates is ignored.
	uint16_t moveVolume(uint16_t volume, glm::ivec2 deltaPages);

	bool     isResident(const PageKey& k) const { return m_pages.count(k.pack()) != 0; }
	bool     isDirty(const PageKey& k) const;                  // any layer stale
	uint8_t  dirtyLayers(const PageKey& k) const;              // the stale layers of a resident page (0 = clean or not resident)
	// Best resident page for (mip,x,y): the page itself or its nearest resident coarser ancestor.
	uint32_t resolve(uint16_t volume, int mip, int x, int y) const;
	// The page table of one mip, row-major (y * pagesPerSide + x), with the fallback filled in.
	// `markStale` (the RVT debug view only): the entry of a page that is resident but dirty gets kPageTableStale.
	std::vector<uint32_t> pageTable(uint16_t volume, int mip, bool markStale = false) const;
	// The kept table itself (no copy), and what changed in it since the last take: the roots of the subtrees that were
	// re-resolved (a page painted for the first time or evicted at (mip, x, y) changes that entry and the entries under it at
	// every finer mip, nothing else). False: the whole table has to be taken (a new, moved or reset volume, or too many roots
	// to be worth listing). Either way the list starts empty again. A volume's table is 21 MB once the finest level has 2048
	// pages a side, and copying and uploading all of it for eight changed pages a frame was 3.8 ms of every frame of a flight.
	const std::vector<uint32_t>& pageTableRef(uint16_t volume, int mip) const { return m_volumes[volume].table[size_t(mip)]; }
	struct TableRoot { uint8_t mip = 0; uint16_t x = 0, y = 0; };
	bool takeTableRoots(uint16_t volume, std::vector<TableRoot>& roots);
	// Bumped whenever residency changes (a page appeared/vanished): the GPU copy of the table is stale.
	uint64_t tableVersion(uint16_t volume) const { return m_volumes[volume].tableVersion; }
	// Bumped whenever a page becomes dirty or is repainted. Not part of tableVersion (a normal table does not show it); the
	// driver adds it to the version it compares while the debug view is on, so the stale marks follow an invalidation.
	uint64_t dirtyVersion() const { return m_dirtyVersion; }

	Stats stats() const;
	uint32_t freeSlots() const { return uint32_t(m_freeSlots.size()); }
	uint32_t poolSlots() const { return m_poolSlots; }
	// More slots (the renderer's pool grew to match, IRenderer::GrowRvtPoolSlots): the new ones are free, every page stays.
	void     growPool(uint32_t poolSlots);

private:
	struct Page { uint32_t slot = 0; uint64_t lastUsed = 0; uint8_t dirty = 0; bool pinned = false; };   // dirty: stale layers (bit k)
	// `table` is the page table of every mip, kept up to date page by page (refreshSubtree): rebuilding all of it on every
	// residency change cost O(pages0^2) per change, a hitch per page once the finest level has ~1000 pages a side.
	struct Volume
	{
		VolumeLayout layout; bool live = false; uint64_t tableVersion = 0; std::vector<std::vector<uint32_t>> table;
		std::vector<TableRoot> roots;     // takeTableRoots
		bool rootsWhole = true;
	};

	void resetTable(Volume& v);
	// Re-resolves the entries under (mip,x,y) at that mip and every finer one, top-down: a page appeared or vanished there.
	void refreshSubtree(uint16_t volume, int mip, int x, int y);
	// The whole table at once, coarsest mip first: each entry is its own page or its parent's entry (after a move).
	void rebuildTable(uint16_t volume);
	bool acquireSlot(uint32_t& slot);                 // free slot, else evict the least recently used
	bool isPinnedMip(const Volume& v, int mip) const { return mip >= v.layout.mipCount() - m_pinnedMips; }

	std::vector<Volume>                     m_volumes;
	std::unordered_map<uint64_t, Page>      m_pages;
	std::vector<uint32_t>                   m_freeSlots;
	std::vector<uint32_t>                   m_missing;           // per volume, from the last update
	uint32_t m_poolSlots, m_maxRenders;
	uint32_t m_maxReported = 0;
	float    m_wideM = 0.0f;
	int      m_pinnedMips;
	uint64_t m_frame = 1;
	uint64_t m_dirtyVersion = 0;
	mutable Stats m_stats;
};

} // namespace HE::rvt
