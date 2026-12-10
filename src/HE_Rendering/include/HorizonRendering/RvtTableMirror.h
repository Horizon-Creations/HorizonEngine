#pragma once

// A partial update of an RVT page table (IRenderer::UpdateRvtPageTable): which texels a changed subtree covers, and, for a
// backend whose texture holds the entries rewritten (slot -> hot slice or cold), its own copy of the table with what the
// texture still lacks. OpenGL rewrites nothing and takes the rectangles alone; Vulkan and Metal hold both.

#include <Renderer/IRenderer.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace HE
{
// The rectangles of one root in a side-wide table: its entry, and the square under it at every finer mip.
template <class F>
void forEachRvtRootRect(uint32_t side, int mip, uint32_t x, uint32_t y, F&& f)
{
	for (int k = mip; k >= 0; --k)
	{
		const uint32_t span = 1u << (mip - k), ms = side >> k;
		const uint32_t x0 = x << (mip - k), y0 = y << (mip - k);
		if (x0 >= ms || y0 >= ms) continue;
		f(k, x0, y0, std::min(span, ms - x0), std::min(span, ms - y0));
	}
}

struct RvtTableMirror
{
	struct Root { uint8_t mip; uint16_t x, y; };
	uint32_t side = 0, mips = 0;
	std::vector<std::vector<uint32_t>> src;   // the manager's entries as given
	std::vector<Root> pending;                // without repeats: no root lies under another
	bool whole = true, changed = false;       // the texture lacks everything; something was noted since the last upload

	void noteWhole() { whole = changed = true; pending.clear(); }
	void noteRoot(int mip, int x, int y)
	{
		if (mip < 0 || mip >= int(mips) || uint32_t(x) >= (side >> mip) || uint32_t(y) >= (side >> mip)) return;
		changed = true;
		if (whole) return;
		for (const Root& r : pending)
			if (r.mip >= mip && (x >> (r.mip - mip)) == r.x && (y >> (r.mip - mip)) == r.y) return;
		pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const Root& r) {
			return r.mip < mip && (r.x >> (mip - r.mip)) == x && (r.y >> (mip - r.mip)) == y; }), pending.end());
		if (pending.size() >= 2048) { noteWhole(); return; }   // cheaper said as "everything"
		pending.push_back({ uint8_t(mip), uint16_t(x), uint16_t(y) });
	}
	// The subtrees of `roots` copied out of `table` (the whole table again, borrowed) and noted. False: another shape,
	// nothing copied.
	bool copyRoots(const std::vector<const std::vector<uint32_t>*>& table, const std::vector<IRenderer::RvtTableRoot>& roots)
	{
		if (table.size() != src.size()) return false;
		for (size_t m = 0; m < table.size(); ++m)
			if (!table[m] || table[m]->size() != src[m].size()) return false;
		for (const IRenderer::RvtTableRoot& root : roots)
		{
			if (root.mip >= mips) continue;
			forEachRvtRootRect(side, root.mip, root.x, root.y, [&](int k, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
				const uint32_t ms = side >> k;
				for (uint32_t y = y0; y < y0 + h; ++y)
					std::copy_n(table[size_t(k)]->begin() + size_t(y) * ms + x0, w, src[size_t(k)].begin() + size_t(y) * ms + x0);
			});
			noteRoot(root.mip, root.x, root.y);
		}
		return true;
	}
};

// Which entry of which table is each pool slot's own page, so that a slot which goes hot or cold notes that subtree (its
// entry and the ones falling back to it) and nothing else.
class RvtSlotPages
{
public:
	// After a table was set as a whole.
	void indexTable(const UUID& table, const RvtTableMirror& t, uint32_t slots)
	{
		if (m_at.size() < slots) m_at.resize(slots);
		for (size_t m = 0; m < t.src.size(); ++m)
		{
			const uint32_t ms = t.side >> m;
			for (size_t i = 0; i < t.src[m].size(); ++i)
				note(table, t.src[m][i], int(m), uint32_t(i % ms), uint32_t(i / ms));
		}
	}
	// After copyRoots.
	void indexRoots(const UUID& table, const RvtTableMirror& t, const std::vector<IRenderer::RvtTableRoot>& roots, uint32_t slots)
	{
		if (m_at.size() < slots) m_at.resize(slots);
		for (const IRenderer::RvtTableRoot& r : roots)
		{
			if (r.mip >= t.mips) continue;
			const uint32_t ms = t.side >> r.mip;
			if (r.x < ms && r.y < ms) note(table, t.src[r.mip][size_t(r.y) * ms + r.x], r.mip, r.x, r.y);
		}
	}
	// `tables`: a map UUID -> RvtTableMirror (or a type derived from it). A slot no table was told about is in no table.
	template <class Tables>
	void noteSlot(uint32_t slot, Tables& tables) const
	{
		if (slot >= m_at.size() || !m_at[slot].known) return;
		const At& at = m_at[slot];
		// A released table reads nothing, so it is noted nowhere (not "every table whole", as Metal did before it shared this): a
		// slot that moved on to another table is indexed again from that table's own SetRvtPageTable / UpdateRvtPageTable.
		if (const auto it = tables.find(at.table); it != tables.end()) it->second.noteRoot(at.mip, at.x, at.y);
	}

private:
	struct At { UUID table{}; uint8_t mip = 0; uint16_t x = 0, y = 0; bool known = false; };
	// An entry of its own page names this mip as its effective one; a fallback names a coarser one.
	void note(const UUID& table, uint32_t entry, int mip, uint32_t x, uint32_t y)
	{
		const uint32_t slot = entry & 0xFFFFFFu;
		if (entry != 0xFFFFFFFFu && ((entry >> 24) & 0x3Fu) == uint32_t(mip) && slot < m_at.size())
			m_at[slot] = { table, uint8_t(mip), uint16_t(x), uint16_t(y), true };
	}
	std::vector<At> m_at;
};
}
