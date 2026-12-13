#pragma once
// gpu-driven step 12: the runtime side of cluster LOD every backend shares. The arena holds every used mesh's CLOD
// (ClusterMesh) decoded once into one vertex/index/record set (the GPU copies are the backend's); the tables say, per
// selection site and bucket list, which buckets draw clusters and where their draw slots and list entries go.
#include "../HE_RENDERING_API.h"
#include <Types/UUID.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <glm/glm.hpp>
#include <unordered_map>
#include <vector>

struct StaticMeshAsset;
struct SkeletalMeshAsset;

namespace HE
{

struct HE_RENDERING_API ClusterArena
{
	// One cluster's record on the GPU (MSL HeCluster, GLSL HeCluster): cull sphere, own group sphere, parent group sphere
	// (radius -1 = source triangles), own and parent error, first index, triangles, section, three pads.
	static constexpr size_t kRecordBytes = 80;

	struct Mesh
	{
		uint32_t clusterFirst = 0, clusterCount = 0;
		std::vector<uint32_t> sectionClusters;
		std::vector<uint32_t> lod0First, lod0Count;   // per section: its source triangles as one run of `indices`
		uint32_t sourceVertices = 0;                  // a skinned mesh's vertex count its indices are for (ensureSkinned)
	};
	std::unordered_map<UUID, Mesh> meshes;   // decoded; a mesh whose DAG cannot be used maps to clusterCount 0
	std::vector<float>    verts;             // 8 floats per vertex: position, normal, UV (the geometry pool's layout)
	std::vector<uint32_t> indices;           // into verts
	std::vector<uint8_t>  records;           // kRecordBytes per cluster
	bool dirty = false;                      // grown since the backend last uploaded it

	// The mesh's clusters, decoding `asset`'s DAG on first use; null without a usable one.
	const Mesh* ensure(const UUID& id, const StaticMeshAsset* asset);

	// gpu-driven step 14, an arena of skinned meshes only (a backend keeps it apart from the static one): the DAG with its
	// indices pointing at the mesh's own vertices (a character binds its posed copy of the whole mesh as the vertex
	// buffer), so it adds no vertices. A cluster's culling sphere is unbounded: it holds the bind pose only, so a character
	// is culled whole by its pose's box. Null without a DAG whose every vertex finds its source.
	const Mesh* ensureSkinned(const UUID& id, const SkeletalMeshAsset* asset);
	// The same for a static mesh drawn from its own vertices (GPU foliage: the pose is an instance attribute of the plain
	// pipelines), with bounded culling spheres.
	const Mesh* ensureOwnVertices(const UUID& id, const StaticMeshAsset* asset);
	void clear() { *this = ClusterArena{}; dirty = true; }
};

struct HE_RENDERING_API ClusterTables
{
	struct Work { uint32_t instance, clusterFirst, clusterCount, slotBase; };   // one per instance of a cluster bucket
	std::vector<uint32_t> slotBase, slotCount;   // per bucket (slotBase ~0 = draws no clusters)
	std::vector<uint32_t> slotCap;               // list entries per slot (one view)
	std::vector<uint32_t> slotStart;             // first entry of each slot within a view's list
	std::vector<Work>     work;
	uint32_t slots = 0;                          // per view
	size_t   listTotal = 0;                      // entries over all slots of one view

	// `meshOf(b)`: bucket b's arena mesh, null when the bucket draws whole. A slot's list holds what it can need at most
	// (instances x clusters of its section), scaled down evenly past `listEntries`.
	void build(const std::vector<uint32_t>& bucketOf, uint32_t buckets,
	           const std::function<const ClusterArena::Mesh*(uint32_t)>& meshOf, size_t listEntries);
	bool drawsBucket(uint32_t b) const { return b < slotBase.size() && slotBase[b] != ~0u; }
};

// HE_CLUSTER_LIST_ENTRIES, else 1M: the list size per view (the overflow witness shrinks it).
HE_RENDERING_API size_t clusterListEntries();
// Step 15 A2: a sun cascade cuts its clusters by its own texels, so its cut follows no camera and a kept cascade stays
// valid. HE_CLUSTER_SHADOW_TEXELS, else 1/8 texel (step 12 found coarser visible); texels per world unit of an
// orthographic cascade `vp` (GL clip) drawn at `res`.
HE_RENDERING_API float clusterShadowTexels();
HE_RENDERING_API float cascadeTexelsPerUnit(const glm::mat4& vp, int res);

}
