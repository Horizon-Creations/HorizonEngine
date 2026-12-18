#pragma once
#include "Backends/Vulkan/VulkanUploadAlloc.h"   // HE::vkup::RangeAllocator: API-free, coalescing first fit
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

// GPU-driven step 5: every static mesh's vertices and indices live in ONE vertex and ONE index buffer per backend,
// at offsets this pool hands out (docs/gpu-driven-step5-geometry-pool-2026-12-12.md). Backend-free: the backend owns
// the two GPU buffers and grows them to capacity() when an allocate() grew the pool (copying the old contents).
// A freed range is reused only after the frames that may still read it are done (release + tick).
namespace HE
{
	class GeometryPool
	{
	public:
		static constexpr uint64_t kVertexAlign = 32;   // the interleaved pos3+normal3+uv2 stride: base vertex stays whole
		static constexpr uint64_t kIndexAlign  = 4;    // uint32 indices

		struct Range
		{
			uint64_t vbOffset = 0, vbBytes = 0;
			uint64_t ibOffset = 0, ibBytes = 0;
			bool valid() const { return vbBytes != 0 && ibBytes != 0; }
			uint32_t baseVertex() const { return static_cast<uint32_t>(vbOffset / kVertexAlign); }
			uint32_t firstIndex() const { return static_cast<uint32_t>(ibOffset / 4); }
		};

		// HE_GEO_POOL_KB=<n> starts both buffers at n KB: the witness for the grow path (every scene grows then).
		explicit GeometryPool(uint64_t vertexCapacity = startBytes(16ull << 20), uint64_t indexCapacity = startBytes(8ull << 20))
			: m_vb(vertexCapacity), m_ib(indexCapacity) {}

		// Never fails for a non-zero size: a full pool grows (doubling) and says so through capacity().
		Range allocate(uint64_t vbBytes, uint64_t ibBytes)
		{
			Range r;
			if (vbBytes == 0 || ibBytes == 0) return r;
			r.vbOffset = take(m_vb, vbBytes, kVertexAlign);
			r.ibOffset = take(m_ib, ibBytes, kIndexAlign);
			r.vbBytes  = vbBytes;
			r.ibBytes  = ibBytes;
			m_highWater = std::max(m_highWater, m_vb.used() + m_ib.used());
			return r;
		}

		// The range goes back after `frames` more tick()s (the frames in flight that may still draw from it).
		void release(const Range& r, int frames)
		{
			if (r.valid()) m_retired.push_back({ r, frames });
		}
		void tick()
		{
			for (size_t i = 0; i < m_retired.size(); )
			{
				if (--m_retired[i].frames > 0) { ++i; continue; }
				const Range& r = m_retired[i].range;
				m_vb.free(r.vbOffset, alignUp(r.vbBytes, kVertexAlign));
				m_ib.free(r.ibOffset, alignUp(r.ibBytes, kIndexAlign));
				m_retired[i] = m_retired.back();
				m_retired.pop_back();
			}
		}

		uint64_t vertexCapacity() const { return m_vb.capacity(); }
		uint64_t indexCapacity() const  { return m_ib.capacity(); }
		uint64_t usedBytes() const      { return m_vb.used() + m_ib.used(); }
		uint64_t highWater() const      { return m_highWater; }   // most bytes ever in use at once
		size_t   pendingReleases() const { return m_retired.size(); }

	private:
		struct Retired { Range range; int frames = 0; };

		static uint64_t startBytes(uint64_t def)
		{
			const char* e = std::getenv("HE_GEO_POOL_KB");
			const uint64_t kb = e ? std::strtoull(e, nullptr, 10) : 0;
			return kb ? kb * 1024 : def;
		}

		static uint64_t alignUp(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

		static uint64_t take(vkup::RangeAllocator& a, uint64_t bytes, uint64_t align)
		{
			const uint64_t size = alignUp(bytes, align);
			uint64_t off = a.allocate(size, align);
			while (off == vkup::kFail)
			{
				a.grow(std::max(a.capacity() * 2, a.capacity() + size));
				off = a.allocate(size, align);
			}
			return off;
		}

		vkup::RangeAllocator m_vb, m_ib;
		std::vector<Retired> m_retired;
		uint64_t             m_highWater = 0;
	};
}
