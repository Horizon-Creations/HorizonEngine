#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include "../HE_RENDERING_API.h"
#include "FrustumCuller.h"
#include "GpuScene.h"
#include "RenderWorld.h"

// The buckets a GPU cull works on (gpu-driven step 23, D3D12 first; D3D11 and GL 4.5 follow). A bucket is the set of static
// mesh entities (objects[0, meshObjectCount), the GPU scene table's rows) one indirect draw stands for: the cull kernel
// appends the visible ones to the bucket's slice of a view's list and counts them in the draw's instance count. Built on the
// CPU, kept across frames, rebuilt only when an object, a mesh's residency or a material changes (GpuSceneMirror::drawVersion).
// Backend-free, like GpuSceneMirror: each backend owns the buffers and the draws.
namespace HE
{
	constexpr uint32_t kNoBucket = 0xFFFFFFFFu;

	struct CullBuckets
	{
		uint32_t              buckets = 0;
		std::vector<uint32_t> bucketOf;      // per prefix object: its bucket, kNoBucket = the GPU does not draw it
		std::vector<uint32_t> bucketMesh;    // per bucket: the GPU scene's mesh id
		std::vector<uint32_t> bucketCount;   // per bucket: its objects
		std::vector<uint32_t> bucketRep;     // per bucket: its first object (the draw state of a camera bucket comes from it)
		std::vector<uint32_t> bucketBase;    // per bucket: first slot of its slice in a view's list (prefix sum of bucketCount)
		std::vector<uint32_t> cpuPrefix;     // prefix objects the pass draws but no bucket takes: the CPU draws them
		uint32_t              bucketed = 0;  // objects in buckets, the length of a view's list
		bool operator==(const CullBuckets&) const = default;
		// Exported member by member (not the struct: the vectors would drag C4251 along): buildCameraBuckets below is inline and
		// runs in the backends, which are static libraries linked into the exes, outside this DLL.
		HE_RENDERING_API void     clear();
		HE_RENDERING_API uint32_t add(uint32_t mesh, uint32_t rep);   // a new bucket; the caller counts into bucketCount
		HE_RENDERING_API void     finish();                           // bucketBase and bucketed from bucketCount
	};

	// The shadow pass's buckets: one per mesh over the objects that cast. A caster whose mesh is not in the pool goes to
	// cpuPrefix (it draws as the placeholder cube there); a non-caster belongs to nobody. `maskedToCpu`: a Masked caster
	// (RenderObject::maskedShadow) also goes to cpuPrefix, a backend whose CPU shadow pass draws it through its material's mask.
	HE_RENDERING_API void buildShadowBuckets(const RenderWorld& world, std::span<const GpuInstance> inst,
	                                         std::span<const GpuMeshEntry> meshes, CullBuckets& out, bool maskedToCpu = false);

	// The camera passes' buckets: one per what GeometryPass batches by (mesh, materials, tint, shadow opt-out), over the
	// objects `drawable(obj)` takes; every other object of the prefix that the pass draws goes to cpuPrefix.
	template <class Drawable>
	void buildCameraBuckets(const RenderWorld& world, std::span<const GpuInstance> inst, std::span<const GpuMeshEntry> meshes,
	                        Drawable&& drawable, CullBuckets& out)
	{
		const uint32_t n = static_cast<uint32_t>(inst.size());
		out.clear();
		out.bucketOf.assign(n, kNoBucket);
		std::unordered_map<std::string, uint32_t> keyOf;
		std::string key;
		for (uint32_t i = 0; i < n; ++i)
		{
			const RenderObject& obj = world.objects[i];
			const uint32_t m = inst[i].meshId;
			if (m == 0 || m >= meshes.size() || !meshes[m].resident || !drawable(obj))
			{
				out.cpuPrefix.push_back(i);
				continue;
			}
			key.assign(reinterpret_cast<const char*>(&m), sizeof(m));
			key.append(reinterpret_cast<const char*>(&obj.materialAssetId), sizeof(obj.materialAssetId));
			key.append(reinterpret_cast<const char*>(&obj.instanceTint), sizeof(obj.instanceTint));
			key.push_back(obj.receivesShadow ? 1 : 0);
			// A mesh of several materials: its sections' ranges and materials; a graph material's per-entity values.
			for (const RenderSection& s : obj.sections)
			{
				key.append(reinterpret_cast<const char*>(&s.indexOffset), sizeof(s.indexOffset));
				key.append(reinterpret_cast<const char*>(&s.indexCount), sizeof(s.indexCount));
				key.append(reinterpret_cast<const char*>(&s.materialAssetId), sizeof(s.materialAssetId));
			}
			key.push_back('|');
			key.append(reinterpret_cast<const char*>(obj.paramOverride.data()), obj.paramOverride.size() * sizeof(obj.paramOverride[0]));
			auto [it, fresh] = keyOf.try_emplace(key, 0u);
			if (fresh) it->second = out.add(m, i);
			out.bucketOf[i] = it->second;
			++out.bucketCount[it->second];
		}
		out.finish();
	}

	// How many of the objects in buckets `frustum` sees: the CPU's answer the GPU's counts are compared with (HE_GPU_CULL_VERIFY).
	// `visible` is scratch, kept by the caller. `clusterSlotBase` (ClusterTables::slotBase, step 24): a bucket whose entry is
	// not ~0u draws its clusters, the cull kernel leaves its instances out of the count.
	HE_RENDERING_API uint32_t countVisibleBucketed(FrustumCuller& culler, const RenderWorld& world, const glm::mat4& viewProj,
	                                               const CullBuckets& buckets, std::vector<uint8_t>& visible,
	                                               std::span<const uint32_t> clusterSlotBase = {});
}
