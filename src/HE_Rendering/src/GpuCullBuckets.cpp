#include "HorizonRendering/GpuCullBuckets.h"

namespace HE
{
void CullBuckets::clear()
{
	buckets = 0; bucketed = 0;
	bucketOf.clear(); bucketMesh.clear(); bucketCount.clear(); bucketRep.clear(); bucketBase.clear(); cpuPrefix.clear();
}

uint32_t CullBuckets::add(uint32_t mesh, uint32_t rep)
{
	bucketMesh.push_back(mesh); bucketCount.push_back(0); bucketRep.push_back(rep);
	return buckets++;
}

void CullBuckets::finish()
{
	bucketBase.resize(buckets);
	bucketed = 0;
	for (uint32_t b = 0; b < buckets; ++b) { bucketBase[b] = bucketed; bucketed += bucketCount[b]; }
}

void buildShadowBuckets(const RenderWorld& world, std::span<const GpuInstance> inst, std::span<const GpuMeshEntry> meshes,
                        CullBuckets& out, bool maskedToCpu)
{
	const uint32_t n = static_cast<uint32_t>(inst.size());
	out.clear();
	out.bucketOf.assign(n, kNoBucket);
	std::vector<uint32_t> bucketOfMesh(meshes.size(), kNoBucket);
	for (uint32_t i = 0; i < n; ++i)
	{
		const RenderObject& obj = world.objects[i];
		if (!obj.castsShadow || obj.isCluster()) continue;   // the rule of every caster loop
		const uint32_t m = inst[i].meshId;
		if (m == 0 || m >= meshes.size() || !meshes[m].resident || (maskedToCpu && obj.maskedShadow))
		{
			out.cpuPrefix.push_back(i);
			continue;
		}
		uint32_t& b = bucketOfMesh[m];
		if (b == kNoBucket) b = out.add(m, i);
		out.bucketOf[i] = b;
		++out.bucketCount[b];
	}
	out.finish();
}

uint32_t countVisibleBucketed(FrustumCuller& culler, const RenderWorld& world, const glm::mat4& viewProj,
                              const CullBuckets& buckets, std::vector<uint8_t>& visible, std::span<const uint32_t> clusterSlotBase)
{
	culler.cull(world, viewProj, visible);
	uint32_t n = 0;
	for (size_t i = 0; i < buckets.bucketOf.size(); ++i)
	{
		const uint32_t b = buckets.bucketOf[i];
		n += b != kNoBucket && visible[i] && !(b < clusterSlotBase.size() && clusterSlotBase[b] != ~0u);
	}
	return n;
}
}
