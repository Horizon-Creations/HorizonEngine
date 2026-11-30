#include <HorizonScene/RuntimeVirtualTexture.h>
#include <algorithm>
#include <cmath>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace HE::rvt
{

// ── VolumeLayout ──────────────────────────────────────────────────────────────────────────────
VolumeLayout::VolumeLayout(const VolumeDesc& d) : m_desc(d)
{
	m_desc.pageSize = std::max(d.pageSize, 8);
	m_desc.border   = std::max(d.border, 0);
	m_desc.finestMetersPerTexel = std::max(d.finestMetersPerTexel, 1e-4f);
	const float pageM0 = m_desc.finestMetersPerTexel * float(m_desc.pageSize);
	const int   need   = std::max(1, int(std::ceil(std::max(d.sizeM, 1e-3f) / pageM0)));
	int p = 1;
	while (p < need) p <<= 1;               // a power of two, so every mip halves cleanly down to one page
	m_pages0 = p;
	m_mipCount = 1;
	while ((p >> (m_mipCount - 1)) > 1) ++m_mipCount;
	m_extentM = pageM0 * float(m_pages0);
}

void VolumeLayout::pageRect(int mip, int x, int y, glm::vec2& mn, glm::vec2& mx, bool withBorder) const
{
	const float pm = pageMeters(mip);
	const float bm = withBorder ? float(m_desc.border) * texelMeters(mip) : 0.0f;
	mn = m_desc.origin + glm::vec2(float(x) * pm - bm, float(y) * pm - bm);
	mx = m_desc.origin + glm::vec2(float(x + 1) * pm + bm, float(y + 1) * pm + bm);
}

void VolumeLayout::pageAt(int mip, glm::vec2 world, int& x, int& y) const
{
	const float pm = pageMeters(mip);
	const int   n  = pagesPerSide(mip);
	const glm::vec2 l = (world - m_desc.origin) / pm;
	x = std::clamp(int(std::floor(l.x)), 0, n - 1);
	y = std::clamp(int(std::floor(l.y)), 0, n - 1);
}

int VolumeLayout::mipForMetersPerPixel(float mpp) const
{
	const float ratio = std::max(mpp / m_desc.finestMetersPerTexel, 1.0f);
	return std::clamp(int(std::floor(std::log2(ratio))), 0, m_mipCount - 1);
}

// ── RvtManager ────────────────────────────────────────────────────────────────────────────────
RvtManager::RvtManager(uint32_t poolSlots, uint32_t maxRendersPerFrame, int pinnedMips)
	: m_poolSlots(poolSlots), m_maxRenders(maxRendersPerFrame), m_pinnedMips(std::max(pinnedMips, 0))
{
	m_freeSlots.reserve(poolSlots);
	for (uint32_t i = poolSlots; i > 0; --i) m_freeSlots.push_back(i - 1);   // slot 0 is handed out first
}

void RvtManager::growPool(uint32_t poolSlots)
{
	if (poolSlots <= m_poolSlots) return;
	// The new slots go under the free ones already there: what was free is still handed out first, lowest first.
	std::vector<uint32_t> added;
	for (uint32_t i = poolSlots; i > m_poolSlots; --i) added.push_back(i - 1);
	m_freeSlots.insert(m_freeSlots.begin(), added.begin(), added.end());
	m_poolSlots = poolSlots;
}

uint16_t RvtManager::addVolume(const VolumeDesc& d)
{
	for (size_t i = 0; i < m_volumes.size(); ++i)
		if (!m_volumes[i].live)
		{
			m_volumes[i].layout = VolumeLayout(d);
			m_volumes[i].live = true;
			++m_volumes[i].tableVersion;
			resetTable(m_volumes[i]);
			return uint16_t(i);
		}
	Volume v;
	v.layout = VolumeLayout(d);
	v.live = true;
	resetTable(v);
	m_volumes.push_back(std::move(v));
	return uint16_t(m_volumes.size() - 1);
}

void RvtManager::resetTable(Volume& v)
{
	v.table.resize(size_t(v.layout.mipCount()));
	for (int m = 0; m < v.layout.mipCount(); ++m) v.table[size_t(m)].assign(size_t(v.layout.pageCount(m)), kPageTableInvalid);
	v.roots.clear();
	v.rootsWhole = true;   // every entry is another one now
}

bool RvtManager::takeTableRoots(uint16_t volume, std::vector<TableRoot>& roots)
{
	roots.clear();
	if (!hasVolume(volume)) return false;
	Volume& v = m_volumes[volume];
	const bool listed = !v.rootsWhole;
	if (listed) roots.swap(v.roots);
	v.roots.clear();
	v.rootsWhole = false;
	return listed;
}

void RvtManager::refreshSubtree(uint16_t volume, int mip, int x, int y)
{
	Volume& v = m_volumes[volume];
	const int mips = v.layout.mipCount();
	if (v.table.size() != size_t(mips)) resetTable(v);
	// For takeTableRoots: this subtree is what changes. Past a few hundred a frame the whole table is the cheaper thing to say.
	if (!v.rootsWhole)
	{
		if (v.roots.size() < 512) v.roots.push_back({ uint8_t(mip), uint16_t(x), uint16_t(y) });
		else { v.roots.clear(); v.rootsWhole = true; }
	}
	// The top entry walks up for its own fallback; every finer one is its own page or its parent's entry, already final.
	v.table[size_t(mip)][size_t(y) * size_t(v.layout.pagesPerSide(mip)) + size_t(x)] = resolve(volume, mip, x, y);
	// Under a wide page (4^mip entries at mip 0: 4 M under the top page of a 2048-page volume) the pages that exist are found
	// once and laid over a plain copy of the parents; a lookup per entry was 25-40 ms for one page painted or evicted there.
	const bool bulk = (size_t(1) << (2 * mip)) > 4 * m_pages.size();
	std::vector<std::vector<std::pair<size_t, uint32_t>>> own;
	if (bulk)
	{
		own.resize(size_t(mip));
		for (const auto& kv : m_pages)
		{
			const int k = int((kv.first >> 32) & 0xFF);
			if (uint16_t(kv.first >> 40) != volume || k >= mip) continue;
			const int px = int((kv.first >> 16) & 0xFFFF), py = int(kv.first & 0xFFFF);
			if ((px >> (mip - k)) != x || (py >> (mip - k)) != y) continue;
			own[size_t(k)].push_back({ size_t(py) * size_t(v.layout.pagesPerSide(k)) + size_t(px), packPageTableEntry(kv.second.slot, k) });
		}
	}
	for (int k = mip - 1; k >= 0; --k)
	{
		const int span = 1 << (mip - k), n = v.layout.pagesPerSide(k), np = v.layout.pagesPerSide(k + 1);
		const std::vector<uint32_t>& up = v.table[size_t(k + 1)];
		std::vector<uint32_t>& t = v.table[size_t(k)];
		for (int yy = y * span; yy < (y + 1) * span; ++yy)
			for (int xx = x * span; xx < (x + 1) * span; ++xx)
			{
				const uint32_t parent = up[size_t(yy >> 1) * size_t(np) + size_t(xx >> 1)];
				if (bulk) { t[size_t(yy) * size_t(n) + size_t(xx)] = parent; continue; }
				const auto it = m_pages.find(PageKey{ volume, uint8_t(k), uint16_t(xx), uint16_t(yy) }.pack());
				t[size_t(yy) * size_t(n) + size_t(xx)] = it != m_pages.end() ? packPageTableEntry(it->second.slot, k) : parent;
			}
		if (bulk)
			for (const auto& e : own[size_t(k)]) t[e.first] = e.second;
	}
}

void RvtManager::removeVolume(uint16_t id)
{
	if (!hasVolume(id)) return;
	dropVolumePages(id);
	m_volumes[id].live = false;
}

void RvtManager::dropVolumePages(uint16_t volume)
{
	for (auto it = m_pages.begin(); it != m_pages.end();)
	{
		if (uint16_t(it->first >> 40) == volume) { m_freeSlots.push_back(it->second.slot); it = m_pages.erase(it); }
		else ++it;
	}
	if (hasVolume(volume)) { ++m_volumes[volume].tableVersion; resetTable(m_volumes[volume]); }
}

uint16_t RvtManager::moveVolume(uint16_t volume, glm::ivec2 deltaPages)
{
	if (!hasVolume(volume)) return volume;
	const VolumeLayout L = m_volumes[volume].layout;
	const uint16_t to = addVolume(L.desc());
	std::vector<std::pair<uint64_t, Page>> moved;
	for (auto it = m_pages.begin(); it != m_pages.end();)
	{
		if (uint16_t(it->first >> 40) != volume) { ++it; continue; }
		const int mip = int((it->first >> 32) & 0xFF), x = int((it->first >> 16) & 0xFFFF), y = int(it->first & 0xFFFF);
		const int n = L.pagesPerSide(mip), span = 1 << mip;
		const bool whole = deltaPages.x % span == 0 && deltaPages.y % span == 0;
		const int nx = x - deltaPages.x / span, ny = y - deltaPages.y / span;
		const bool edge = x == 0 || y == 0 || x == n - 1 || y == n - 1;
		if (whole && !edge && nx >= 0 && ny >= 0 && nx < n && ny < n)
			moved.push_back({ PageKey{ to, uint8_t(mip), uint16_t(nx), uint16_t(ny) }.pack(), it->second });
		else
			m_freeSlots.push_back(it->second.slot);
		it = m_pages.erase(it);
	}
	for (const auto& kv : moved) m_pages.emplace(kv.first, kv.second);
	m_volumes[volume].live = false;
	++m_volumes[volume].tableVersion;
	++m_volumes[to].tableVersion;
	rebuildTable(to);
	return to;
}

void RvtManager::rebuildTable(uint16_t volume)
{
	Volume& v = m_volumes[volume];
	const int mips = v.layout.mipCount();
	resetTable(v);
	std::vector<std::vector<std::pair<size_t, uint32_t>>> own(static_cast<size_t>(mips));
	for (const auto& kv : m_pages)
	{
		if (uint16_t(kv.first >> 40) != volume) continue;
		const int mip = int((kv.first >> 32) & 0xFF), x = int((kv.first >> 16) & 0xFFFF), y = int(kv.first & 0xFFFF);
		own[size_t(mip)].push_back({ size_t(y) * size_t(v.layout.pagesPerSide(mip)) + size_t(x), packPageTableEntry(kv.second.slot, mip) });
	}
	for (int m = mips - 1; m >= 0; --m)
	{
		std::vector<uint32_t>& t = v.table[size_t(m)];
		if (m + 1 < mips)
		{
			const int n = v.layout.pagesPerSide(m), np = v.layout.pagesPerSide(m + 1);
			const std::vector<uint32_t>& up = v.table[size_t(m + 1)];
			for (int y = 0; y < n; ++y)
				for (int x = 0; x < n; ++x) t[size_t(y) * size_t(n) + size_t(x)] = up[size_t(y >> 1) * size_t(np) + size_t(x >> 1)];
		}
		for (const auto& e : own[size_t(m)]) t[e.first] = e.second;
	}
}

bool RvtManager::acquireSlot(uint32_t& slot)
{
	if (!m_freeSlots.empty()) { slot = m_freeSlots.back(); m_freeSlots.pop_back(); return true; }
	// Least recently used, but never a page the current frame already wants and never a pinned one. A linear
	// scan: the pool holds a few thousand pages and update() evicts at most maxRendersPerFrame of them.
	auto victim = m_pages.end();
	for (auto it = m_pages.begin(); it != m_pages.end(); ++it)
	{
		if (it->second.pinned || it->second.lastUsed >= m_frame) continue;
		if (victim == m_pages.end() || it->second.lastUsed < victim->second.lastUsed) victim = it;
	}
	if (victim == m_pages.end()) return false;
	slot = victim->second.slot;
	const uint64_t vk = victim->first;
	const uint16_t vv = uint16_t(vk >> 40);
	++m_volumes[vv].tableVersion;
	m_pages.erase(victim);
	refreshSubtree(vv, int((vk >> 32) & 0xFF), int((vk >> 16) & 0xFFFF), int(vk & 0xFFFF));
	++m_stats.evictions;
	return true;
}

std::vector<PageRender> RvtManager::update(uint16_t volume, const ViewDesc& view)
{
	return updateAll({ VolumeView{ volume, view } });
}

std::vector<PageRender> RvtManager::updateAll(const std::vector<VolumeView>& views)
{
	std::vector<PageRender> out;
	struct Want { PageKey key; int group; uint32_t age; float dist; };
	constexpr uint32_t kUnreported = 0x10000;   // the camera square's own pages: after every reported one
	std::vector<Want> wants;
	m_missing.assign(m_volumes.size(), 0);

	// Phase 1: every volume's wanted pages are touched BEFORE anything is allocated, so a page one volume still needs this
	// frame can never be the victim of another volume's allocation.
	for (const VolumeView& vv : views)
	{
		const uint16_t volume = vv.volume;
		if (!hasVolume(volume)) continue;
		const ViewDesc& view = vv.view;
		Volume& v = m_volumes[volume];
		const VolumeLayout& L = v.layout;
		const glm::vec2 vmin = L.desc().origin, vmax = vmin + glm::vec2(L.extentM());
		// A page wanted twice (square and feedback, two feedback children) is ranked once, at its youngest report: -1 = resident
		// and clean, else its place in wants.
		std::unordered_map<uint64_t, int> seen;

		// One wanted page: touched if resident (not evictable this frame), queued if missing or dirty.
		const auto want = [&](int mip, int x, int y, uint32_t age) {
			PageKey k{ volume, uint8_t(mip), uint16_t(x), uint16_t(y) };
			const auto ins = seen.emplace(k.pack(), -1);
			if (!ins.second)
			{
				if (ins.first->second >= 0) wants[size_t(ins.first->second)].age = std::min(wants[size_t(ins.first->second)].age, age);
				return;
			}
			const bool pin = isPinnedMip(v, mip);
			glm::vec2 mn, mx;
			L.pageRect(mip, x, y, mn, mx, false);
			const glm::vec2 c = (mn + mx) * 0.5f;
			const float dist = std::max(std::abs(c.x - view.cameraXZ.x), std::abs(c.y - view.cameraXZ.y));
			auto it = m_pages.find(k.pack());
			if (it != m_pages.end())
			{
				it->second.lastUsed = m_frame;                      // needed: not evictable this frame
				it->second.pinned = pin;
				if (it->second.dirty) { ins.first->second = int(wants.size()); wants.push_back({ k, 1, age, dist }); }
			}
			else
			{
				// Nothing coarser to show in its place yet: these come first, coarsest first, so the whole view is covered at once.
				const bool bare = resolve(volume, mip, x, y) == kPageTableInvalid;
				ins.first->second = int(wants.size());
				wants.push_back({ k, bare ? 0 : 1, bare ? 0u : age, bare ? float(-mip) : dist });
			}
		};

		for (int mip = 0; mip < L.mipCount(); ++mip)
		{
			const bool pin = isPinnedMip(v, mip);
			const float h = view.nearRadiusM * float(1 << std::min(mip, 30));
			int x0 = 0, y0 = 0, x1 = L.pagesPerSide(mip) - 1, y1 = x1;
			if (!pin)
			{
				// The camera square of this mip, clipped to the volume; a volume the square does not touch needs nothing here.
				if (view.cameraXZ.x + h < vmin.x || view.cameraXZ.x - h > vmax.x ||
				    view.cameraXZ.y + h < vmin.y || view.cameraXZ.y - h > vmax.y) continue;
				L.pageAt(mip, view.cameraXZ - glm::vec2(h), x0, y0);
				L.pageAt(mip, view.cameraXZ + glm::vec2(h), x1, y1);
			}
			for (int y = y0; y <= y1; ++y)
				for (int x = x0; x <= x1; ++x) want(mip, x, y, kUnreported);
		}
		// The feedback: each reported page and its ancestors (out-of-range keys, e.g. from a volume that was rebuilt since, dropped).
		for (size_t i = 0; i < view.requested.size(); ++i)
		{
			const PageKey& r = view.requested[i];
			const uint32_t age = i < view.requestedAge.size() ? view.requestedAge[i] : 0u;
			if (r.volume != volume || r.mip >= L.mipCount() || r.x >= L.pagesPerSide(r.mip) || r.y >= L.pagesPerSide(r.mip)) continue;
			if (age == kRvtReportOutOfView) continue;   // below
			for (int m = r.mip, x = r.x, y = r.y; m < L.mipCount(); ++m, x >>= 1, y >>= 1) want(m, x, y, age);
		}
		// Reports no pixel has renewed: their pages stay if nothing needs the slot (the newest of what may go, so a camera that
		// turns back finds them), but they hold no slot against a page in view and are not painted. Painting them would evict
		// one another in turn once the pool is full.
		for (size_t i = 0; i < view.requested.size() && i < view.requestedAge.size(); ++i)
		{
			const PageKey& r = view.requested[i];
			if (view.requestedAge[i] != kRvtReportOutOfView || r.volume != volume || r.mip >= L.mipCount()) continue;
			if (seen.count(r.pack())) continue;
			if (auto it = m_pages.find(r.pack()); it != m_pages.end() && it->second.lastUsed + 1 < m_frame) it->second.lastUsed = m_frame - 1;
		}
	}

	// Phase 2: one ranking over all volumes, one budget.
	std::sort(wants.begin(), wants.end(), [](const Want& a, const Want& b) {
		return std::tie(a.group, a.age, a.dist, a.key.mip, a.key.volume) < std::tie(b.group, b.age, b.dist, b.key.mip, b.key.volume); });

	// A page a pixel asked for lately may use the larger budget (setMaxReportedRendersPerFrame); the square's own pages and
	// the first cover stop at the plain one.
	const uint32_t maxReported = std::max(m_maxRenders, m_maxReported);
	uint32_t missing = 0, wide = 0;
	for (const Want& w : wants)
	{
		Volume& v = m_volumes[w.key.volume];
		const VolumeLayout& L = v.layout;
		auto it = m_pages.find(w.key.pack());
		const bool repaint = it != m_pages.end();
		const bool tooWide = m_wideM > 0.0f && L.pageMeters(w.key.mip) >= m_wideM && wide > 0;
		const uint32_t limit = (w.group == 1 && w.age < kUnreported) ? maxReported : m_maxRenders;
		if (m_stats.renderedLastUpdate >= limit || tooWide) { if (!repaint) { ++missing; ++m_missing[w.key.volume]; } continue; }
		if (m_wideM > 0.0f && L.pageMeters(w.key.mip) >= m_wideM) ++wide;
		uint32_t slot = 0;
		uint8_t layers = kRvtAllLayers;                  // a first paint is every layer
		if (repaint)
		{
			slot = it->second.slot;
			if (it->second.dirty) { layers = it->second.dirty; ++m_dirtyVersion; }   // a repaint is the stale layers only
			it->second.dirty = 0;
		}
		else
		{
			if (!acquireSlot(slot)) { ++m_stats.starved; ++missing; ++m_missing[w.key.volume]; continue; }
			Page p; p.slot = slot; p.lastUsed = m_frame; p.pinned = isPinnedMip(v, w.key.mip);
			m_pages[w.key.pack()] = p;
			++v.tableVersion;
			refreshSubtree(w.key.volume, w.key.mip, w.key.x, w.key.y);
		}
		PageRender r;
		r.key = w.key; r.slot = slot; r.repaint = repaint; r.layers = layers;
		L.pageRect(w.key.mip, w.key.x, w.key.y, r.rectMin, r.rectMax, true);
		out.push_back(r);
		++m_stats.renderedLastUpdate;
		++m_stats.totalRendered;
	}
	m_stats.wantedMissing = missing;
	return out;
}

uint32_t RvtManager::invalidateRect(uint16_t volume, glm::vec2 mn, glm::vec2 mx, uint8_t layers)
{
	layers &= kRvtAllLayers;
	if (!hasVolume(volume) || layers == 0) return 0;
	const VolumeLayout& L = m_volumes[volume].layout;
	uint32_t n = 0;
	for (auto& kv : m_pages)
	{
		if (uint16_t(kv.first >> 40) != volume) continue;
		const int mip = int((kv.first >> 32) & 0xFF), x = int((kv.first >> 16) & 0xFFFF), y = int(kv.first & 0xFFFF);
		glm::vec2 pmn, pmx;
		L.pageRect(mip, x, y, pmn, pmx, true);
		if (pmx.x <= mn.x || pmn.x >= mx.x || pmx.y <= mn.y || pmn.y >= mx.y) continue;
		if ((kv.second.dirty | layers) != kv.second.dirty) ++m_dirtyVersion;   // news only when a layer turns stale that was not
		kv.second.dirty |= layers;
		++n;
	}
	return n;
}

uint32_t RvtManager::invalidateVolume(uint16_t volume, uint8_t layers)
{
	layers &= kRvtAllLayers;
	uint32_t n = 0;
	if (layers == 0) return 0;
	for (auto& kv : m_pages)
		if (uint16_t(kv.first >> 40) == volume)
		{
			if ((kv.second.dirty | layers) != kv.second.dirty) ++m_dirtyVersion;
			kv.second.dirty |= layers;
			++n;
		}
	return n;
}

bool RvtManager::isDirty(const PageKey& k) const
{
	return dirtyLayers(k) != 0;
}

uint8_t RvtManager::dirtyLayers(const PageKey& k) const
{
	auto it = m_pages.find(k.pack());
	return it == m_pages.end() ? uint8_t(0) : it->second.dirty;
}

uint32_t RvtManager::resolve(uint16_t volume, int mip, int x, int y) const
{
	if (!hasVolume(volume)) return kPageTableInvalid;
	const int mips = m_volumes[volume].layout.mipCount();
	for (int m = mip; m < mips; ++m, x >>= 1, y >>= 1)
	{
		auto it = m_pages.find(PageKey{ volume, uint8_t(m), uint16_t(x), uint16_t(y) }.pack());
		if (it != m_pages.end()) return packPageTableEntry(it->second.slot, m);
	}
	return kPageTableInvalid;
}

std::vector<uint32_t> RvtManager::pageTable(uint16_t volume, int mip, bool markStale) const
{
	// The kept table (refreshSubtree); test_rvt_core checks it against resolve() of every entry. The debug view's stale mark is
	// laid over a copy, entry by entry (only while that view is on).
	if (!hasVolume(volume) || mip >= m_volumes[volume].layout.mipCount()) return {};
	std::vector<uint32_t> t = m_volumes[volume].table[size_t(mip)];
	if (markStale)
	{
		const int n = m_volumes[volume].layout.pagesPerSide(mip);
		for (int y = 0; y < n; ++y)
			for (int x = 0; x < n; ++x)
			{
				uint32_t& e = t[size_t(y) * size_t(n) + size_t(x)];
				if (e == kPageTableInvalid) continue;
				// The page that actually holds the picture (the cell itself or its resident ancestor) is the one that is stale.
				const int em = pageTableMip(e);
				if (isDirty(PageKey{ volume, uint8_t(em), uint16_t(x >> (em - mip)), uint16_t(y >> (em - mip)) })) e |= kPageTableStale;
			}
	}
	return t;
}

Stats RvtManager::stats() const
{
	Stats s = m_stats;
	s.poolSlots = m_poolSlots;
	s.resident = uint32_t(m_pages.size());
	s.dirty = s.pinned = 0;
	for (uint8_t l = 0; l < kRvtLayerCount; ++l) s.dirtyLayer[l] = 0;
	for (const auto& kv : m_pages)
	{
		s.dirty += kv.second.dirty ? 1u : 0u;
		s.pinned += kv.second.pinned ? 1u : 0u;
		for (uint8_t l = 0; l < kRvtLayerCount; ++l) s.dirtyLayer[l] += (kv.second.dirty >> l) & 1u;
	}
	return s;
}

} // namespace HE::rvt
