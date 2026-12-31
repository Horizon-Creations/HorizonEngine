#pragma once
// gpu-driven step 12: the runtime side of cluster LOD every backend shares. The arena holds every used mesh's CLOD
// (ClusterMesh) decoded once into one vertex/index/record set (the GPU copies are the backend's); the tables say, per
// selection site and bucket list, which buckets draw clusters and where their draw slots and list entries go.
#include "../HE_RENDERING_API.h"
#include <Types/UUID.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <glm/glm.hpp>
#include <unordered_map>
#include <vector>

struct StaticMeshAsset;
struct SkeletalMeshAsset;
namespace HE { struct ClusterMesh; }

namespace HE
{

// A vector's resize without a value leaves the new elements unwritten. The pools grow by megabytes inside their reserve, and
// zero-filling that was first-touch page faults in the streaming tick (0.5-1.4 ms). A free range is never drawn.
template <class T> struct NoInitAllocator : std::allocator<T>
{
	template <class U> struct rebind { using other = NoInitAllocator<U>; };
	NoInitAllocator() = default;
	template <class U> NoInitAllocator(const NoInitAllocator<U>&) noexcept {}   // MSVC's debug containers rebind from it
	template <class U> void construct(U* p) noexcept { ::new (static_cast<void*>(p)) U; }
};

struct HE_RENDERING_API ClusterArena
{
	// One cluster's record on the GPU (MSL HeCluster, GLSL HeCluster): cull sphere, own group sphere, parent group sphere
	// (radius -1 = source triangles), own and parent error, first index, triangles, section, three pads.
	static constexpr size_t kRecordBytes = 80;

	// One node of the walk over a mesh's groups (PC-E of topic 384; GLSL and HLSL HeNode): a cluster group, or up to kNodeGroups
	// consecutive groups of one section and DAG level. A selection tests a node before it looks at anything below it. Bounds over
	// what is below: `cull` the clusters' spheres; `self` the groups' error spheres and their largest error; `finer` the spheres
	// of the groups they were simplified from and those groups' smallest error (0 with source triangles below). `count`: bits 0-15
	// the entries from `first` on (nodes, or clusters for a group), 16-31 the clusters below that stand in for a missing page.
	struct Node
	{
		float    cull[4], self[4], finer[4];
		float    selfError, finerError;
		uint32_t first, count;
	};
	static constexpr uint32_t kNodeGroups = 16;
	std::vector<Node> nodes;   // per mesh: its nodes, then its groups; uploaded with the records

	struct Mesh
	{
		uint32_t clusterFirst = 0, clusterCount = 0;
		uint32_t nodeFirst = 0, nodeCount = 0;        // where a walk starts
		uint32_t groupCount = 0;
		std::vector<uint32_t> sectionClusters;
		std::vector<uint32_t> lod0First, lod0Count;   // per section: its source triangles as one run of `indices` (streamed: its root cut)
		std::vector<uint32_t> sourceIndices;          // per section: indices of its source triangles (what a full draw needs)
		uint32_t sourceVertices = 0;                  // a skinned mesh's vertex count its indices are for (ensureSkinned)
	};
	std::unordered_map<UUID, Mesh> meshes;   // decoded; a mesh whose DAG cannot be used maps to clusterCount 0
	std::vector<float, NoInitAllocator<float>>       verts;     // 8 floats per vertex: position, normal, UV (the geometry pool's layout)
	std::vector<uint32_t, NoInitAllocator<uint32_t>> indices;   // into verts
	std::vector<uint8_t>  records;           // kRecordBytes per cluster
	bool dirty = false;                      // grown since the backend last uploaded it

	// The mesh's clusters, decoding `asset`'s DAG on first use; null without a usable one.
	const Mesh* ensure(const UUID& id, const StaticMeshAsset* asset);

	// gpu-driven step 16, cluster streaming (the meshes of ensure() only; ensureSkinned/ensureWhole stay whole,
	// shortcut: a character's or a plant's DAG is small next to the scenery, stream them too when one is not). Every
	// record is resident; a page's vertices and indices sit in verts/indices (pools with free ranges then) only while the
	// page is resident. A record's pad words: [0] what is missing (kMissSelf: its own group's page, the cluster is not
	// drawn; kMissRefined: the page of the group it was simplified from, it draws in that group's place, the cut of
	// ClusterMesh::selectedResident), [1] its own page's id (over all meshes: the feedback's bit). The resident set stays
	// closed toward the coarse side: a page loads with the pages its groups were simplified into, and leaves only after
	// the finer pages that need it. A mesh comes in whole while the pools are under half the budget (a scene that fits
	// looks as without streaming), else with its root pages (never replaced) and the rest on demand.
	static constexpr uint32_t kMissSelf = 1u;
	static constexpr uint32_t kMissRefined = 2u;   // one declarator each: MSVC gives the second of a pair C2487 in an exported class
	struct Streaming
	{
		bool     on = false;
		size_t   budgetBytes = 0;                         // verts + indices pools
		uint64_t loads = 0, evictions = 0, starved = 0;   // pages; starved: a wanted page found no room
		uint32_t wanted = 0, resident = 0;                // the last feedback's wanted-but-missing pages; resident pages
		uint64_t reads = 0, readFailures = 0;             // step 16d: page entries read from a pak, and refused ones
		uint32_t reading = 0;                             // page entries on their way
	};
	Streaming stream;
	// Geometry written in place since a version (a consumer keeps the version it last applied; vertex ranges in
	// vertices, index ranges in indices). A consumer whose version fell out of the log copies the pools whole.
	struct GeoRange { uint64_t version; bool indices; uint32_t first, count; };
	std::vector<GeoRange> geoLog;
	uint64_t geoVersion = 0;
	bool     recordsDirty = false;   // records changed in place: upload them whole as a fresh buffer (a frame in flight keeps its snapshot)
	uint64_t generation;             // new per arena (clear() included): a feedback stamped with another is dropped
	std::vector<UUID> changedMeshes; // meshes whose resident pages changed (a kept shadow map draws them again)
	uint32_t pageCount() const { return static_cast<uint32_t>(m_pages.size()); }
	size_t   poolBytes() const { return verts.size() * 4 + indices.size() * 4; }
	// gpu-driven step 16d: a packed mesh's pages outside its head (StaticMeshAsset::clusterPages) are read from the pak
	// when a view wants them: a reader for one entry (ContentManager::detachedMountedEntryReader), asked on the main
	// thread, the function it returns run on the job pool. Checked against the head's size and hash; a page that fails is
	// not asked again and draws coarser. An evicted paged page drops its bytes. Unset: only the head's pages draw. Kept
	// through clear().
	std::function<std::function<std::vector<uint8_t>()>(const UUID&)> pageReader;
	// One frame's feedback, a bit per page (used: a drawn cluster lies on it; wanted: a cluster of the full cut lies on it
	// and it is missing), read back from a finished frame of this arena's generation; null for a frame without one. Call
	// once per frame: it also releases ranges freed frames ago. Loads wanted pages (with their closure) and evicts the
	// least recently used ones to make room. True when anything changed.
	bool tick(const uint32_t* used, const uint32_t* wanted, size_t words);
	// The kernels' rule on one record with plain errors (tests; the kernels project them first): drawn, and whether its
	// page is wanted.
	static bool selectRecord(const uint8_t* record, float threshold, bool* wantPage);
	// The same for a node: false when nothing below it can be drawn or wanted.
	static bool keepNode(const Node& n, float threshold)
	{
		return n.selfError > threshold && ((n.count >> 16) != 0 || n.finerError <= threshold);
	}
	// Builds `m`'s nodes from its records (they lie group by group). Called by the ensure functions.
	void appendNodes(Mesh& m);

	struct PageState
	{
		uint32_t mesh = 0;                            // m_dags index
		uint32_t vertFirst = 0, vertCount = 0, idxFirst = 0, idxCount = 0;
		bool     resident = false, root = false, loading = false;
		bool     requested = false, failed = false;     // step 16d: its entry is being read / could not be used
		uint32_t local = 0;                             // the page's index in its mesh's DAG
		UUID     entry;                                 // its pak entry; zero: the page is in the head
		uint32_t entrySize = 0;
		uint64_t entryHash = 0;
		std::vector<float>    readVerts;              // a read page decoded by its job (8 floats a vertex, in `own` order)
		std::vector<uint32_t> readTris;               // and its triangles' vertices, page-local; both dropped once loaded
		uint64_t lastUsed = 0;
		std::vector<uint32_t> own, dependents;        // records: clusters on the page, clusters simplified from its groups
		std::vector<uint32_t> needs, neededBy;        // page ids: coarser pages it needs, finer ones that need it
	};
	const std::vector<PageState>& pages() const { return m_pages; }
private:
	struct Range { uint32_t first, count; };
	struct DelayedFree { uint64_t frame; Range v, i; };
	struct Dag { std::shared_ptr<ClusterMesh> dag; uint32_t clusterFirst; UUID id; };
	struct PageSink;                      // arrivals of page entries (ClusterArena.cpp); a job keeps it, never `this`
	std::shared_ptr<PageSink> m_sink;
	size_t m_staged = 0;   // entry bytes asked for or read and not loaded yet (kStageBytes caps it)
	std::vector<Dag> m_dags;
	std::vector<PageState> m_pages;
	std::vector<Range> m_freeVerts, m_freeIndices;
	std::vector<DelayedFree> m_delayed;
	std::vector<uint32_t> m_groupOf, m_nodeOf;     // per record its group's entry in `nodes`; per entry of `nodes` the node above it
	uint64_t m_frame = 0;
	size_t m_wholeVerts = 0, m_wholeIndices = 0;   // what every appended DAG's pages hold together (floats / indices): the pools' reserve
	void appendStreamed(const UUID& id, Mesh& m, const std::shared_ptr<ClusterMesh>& dag);
	bool bytesReady(uint32_t page);   // its page and its closure's bytes are here; asks for the missing ones
	void drainArrivals();
	bool loadPage(uint32_t page, bool force);
	void evictPage(uint32_t page);
	uint32_t victim(uint32_t keep) const;
	bool alloc(bool indexPool, uint32_t count, bool force, uint32_t& first);
	void setMissing(uint32_t record, uint32_t bit, bool missing);
	static void release(std::vector<Range>& freeList, Range r);
public:
	ClusterArena();

	// gpu-driven step 14, an arena of skinned meshes only (a backend keeps it apart from the static one): the DAG with its
	// indices pointing at the mesh's own vertices (a character binds its posed copy of the whole mesh as the vertex
	// buffer), so it adds no vertices. A cluster's culling sphere is unbounded: it holds the bind pose only, so a character
	// is culled whole by its pose's box. Null without a DAG whose every vertex finds its source.
	const Mesh* ensureSkinned(const UUID& id, const SkeletalMeshAsset* asset);
	// A static mesh's DAG whole, outside the streaming, with its vertices (GPU foliage: an arena of its own, bound in place of
	// the geometry pool; ClusterBuild lets loose leaves grow between levels, so the mesh's own vertices are not enough).
	const Mesh* ensureWhole(const UUID& id, const StaticMeshAsset* asset);
	// Whether the arena has to start again because the backend dropped mesh `id` (it cannot drop one alone, and every mesh
	// in it is decoded and uploaded anew then). Not for a mesh that was only unloaded (LODSystem's streamed levels): it
	// comes back as it was, so its data stays, until more than half the arena's meshes are such leftovers.
	// shortcut: a file reimported while its mesh is unloaded draws its old clusters until the next start; ask the asset's hash when that happens.
	bool restartsWithout(const UUID& id, const std::function<bool(const UUID&)>& loaded) const;
	void clear(){ auto reader = std::move(pageReader); *this = ClusterArena{}; pageReader = std::move(reader); dirty = true; }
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
	std::vector<const ClusterArena::Mesh*> meshOfBucket;   // build()'s meshOf, per bucket

	// `meshOf(b)`: bucket b's arena mesh, null when the bucket draws whole. A slot's list holds what it can need at most
	// (instances x clusters of its section), scaled down evenly past `listEntries`.
	void build(const std::vector<uint32_t>& bucketOf, uint32_t buckets,
	           const std::function<const ClusterArena::Mesh*(uint32_t)>& meshOf, size_t listEntries);
	bool drawsBucket(uint32_t b) const { return b < slotBase.size() && slotBase[b] != ~0u; }

	// gpu-driven step 24: what a select dispatch needs beside the work list, the same on every backend. Draws are laid out in
	// "rows": per slot one draw per instance of its bucket, the slots in order, so a bucket's draws are one run of a view's
	// rows; an instance's draw in each slot of its bucket is the slot's first row + its ordinal among the bucket's instances.
	struct Rows
	{
		std::vector<uint32_t> rowCount, slotRow;   // per slot: draws (its bucket's instances), first draw within a view
		std::vector<int32_t>  workOf;              // per prefix object: its work item, -1 without clusters
		std::vector<uint32_t> works;                // 8 words per work item: instance, nodeFirst, nodeCount, slotBase, ordinal, sections, 0, 0
		uint64_t              nodes = 0, groups = 0, clusters = 0;   // over all work items: what the walk's lists hold at most per view
		std::vector<uint32_t> info;                 // 4 words per slot: first row, its source run's first index, its count, 0
		uint32_t              rowTotal = 0;         // draws per view
		uint64_t              fullIndices = 0;      // indices the instances' whole meshes would need (a cut has no more): the pool's first size
	};
	// After build(), over the same `bucketOf`.
	Rows layoutRows(const std::vector<uint32_t>& bucketOf) const;
};

// HE_CLUSTER_LIST_ENTRIES, else 1M: the list size per view (the overflow witness shrinks it).
HE_RENDERING_API size_t clusterListEntries();
// Step 15 A2: a sun cascade cuts its clusters by its own texels, so its cut follows no camera and a kept cascade stays
// valid. HE_CLUSTER_SHADOW_TEXELS, else 1/4 texel (against 1/8: the same picture within 10 % of its error, a third less
// time for a redrawn shadow; 1/2 doubles the large differences in a grain field, step 48); texels per world unit of an
// orthographic cascade `vp` (GL clip) drawn at `res`.
HE_RENDERING_API float clusterShadowTexels();
HE_RENDERING_API float cascadeTexelsPerUnit(const glm::mat4& vp, int res);

}
