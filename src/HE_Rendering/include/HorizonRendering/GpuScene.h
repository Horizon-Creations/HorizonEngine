#pragma once
#include "../HE_RENDERING_API.h"
#include "RenderWorld.h"
#include <Types/UUID.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

// ─── The GPU's copy of the static mesh objects (gpu-driven step 4) ────────────
// RenderWorld::objects[0, meshObjectCount) as flat tables a shader can index: one
// GpuInstance per object, the per-entity material params (64 floats each) and the
// section list of multi-section meshes in tables of their own. update() brings the
// tables up to date from the extractor's dirty list (RenderWorld::dirtyObjects) and
// reports the byte ranges that changed, so a backend uploads only those: a frame in
// which nothing moved uploads nothing.
//
// Backend-free bookkeeping, like FrameUploadRing: the backend owns the GPU buffers
// and copies dirtyRanges() of each table into them. Nothing draws from the tables
// before GPU culling (step 7); until then they are the data that step builds on.
namespace HE
{
	// 144 bytes. Rows of the affine model matrix (3x4) so the w row never travels.
	struct GpuInstance
	{
		glm::vec4 world[3]{};
		glm::vec4 prevWorld[3]{};   // last frame's, for velocity; equals world when it did not move
		glm::vec3 boundsMin{ 0.0f };
		uint32_t  meshId = 0;       // dense id (GpuSceneMirror::meshIdOf), 0 = none
		glm::vec3 boundsMax{ 0.0f };
		uint32_t  materialId = 0;   // dense id, 0 = the mesh's own material
		uint32_t  flags = 0;        // kInst* below
		int32_t   paramIndex = -1;  // entry in params(), -1 = the material's own block
		uint32_t  sectionFirst = 0; // first entry in sections()
		uint16_t  sectionCount = 0; // 0 = one draw over the whole mesh
		uint16_t  anchor = 0;       // tile anchor of a large world (step 17 fills it; 0 = the origin)
	};
	static_assert(sizeof(GpuInstance) == 144, "GpuInstance is mirrored by shader structs");

	constexpr uint32_t kInstCastsShadow    = 1u << 0;
	constexpr uint32_t kInstReceivesShadow = 1u << 1;
	constexpr uint32_t kInstBoundsValid    = 1u << 2;
	constexpr uint32_t kInstContributesAO  = 1u << 3;

	struct GpuSection
	{
		uint32_t indexOffset = 0;
		uint32_t indexCount  = 0;
		uint32_t materialId  = 0;   // dense id, 0 = the mesh's own
		uint32_t pad         = 0;
	};
	static_assert(sizeof(GpuSection) == 16, "GpuSection is mirrored by shader structs");

	// Per instance, parallel to the instances (same index): what only some objects set and the draw still reads.
	struct GpuInstanceExtra
	{
		glm::vec4 tint{ 1.0f };                          // RenderObject::instanceTint
		glm::vec4 layerWeights{ 1.0f, 0.0f, 0.0f, 0.0f }; // RenderObject::landscapeLayerWeights
		uint32_t  weightmapId = 0;                       // dense texture id of RenderObject::weightmapTextureId, 0 = none
		uint32_t  pad[3]{};
	};
	static_assert(sizeof(GpuInstanceExtra) == 48, "GpuInstanceExtra is mirrored by shader structs");

	// Per mesh id (GpuSceneMirror::meshIdOf), where its geometry sits in the backend's geometry pool (step 5):
	// what an indexed indirect draw needs. resident 0 = not uploaded yet (or replaced by a sculpt): nothing to draw.
	struct GpuMeshEntry
	{
		uint32_t firstIndex = 0;   // in uint32 indices from the start of the pool's index buffer
		uint32_t indexCount = 0;
		int32_t  baseVertex = 0;   // in vertices from the start of the pool's vertex buffer
		uint32_t resident   = 0;
		bool operator==(const GpuMeshEntry&) const = default;
	};
	static_assert(sizeof(GpuMeshEntry) == 16, "GpuMeshEntry is mirrored by shader structs");

	constexpr size_t kGpuParamFloats = 64;   // one HeParams block, RenderObject::paramOverride

	// Exported per member, like RenderWorld's: the backend static libraries include this header.
	class GpuSceneMirror
	{
	public:
		struct Range { size_t offset = 0, bytes = 0; };
		enum Table { Instances, Params, Sections, Extras, Meshes, TableCount };

		// After the frame's walk (and the backend's bound refine): the tables follow the world. The dirty list
		// only covers one walk (RenderWorld::walkSerial): a walk this mirror did not see means a full rebuild,
		// a second call for the same walk changes nothing.
		HE_RENDERING_API void update(const RenderWorld& world);
		// HE_EXTRACT_VERIFY: the tables equal a fresh build from `world` (previous matrices aside). Logs the first
		// difference.
		HE_RENDERING_API bool matchesRebuild(const RenderWorld& world) const;

		HE_RENDERING_API const void* data(Table t) const;
		HE_RENDERING_API size_t      bytes(Table t) const;
		// What changed in the last update(), in bytes, sorted and merged.
		const std::vector<Range>& dirtyRanges(Table t) const { return m_dirty[t]; }
		// Sum of dirtyRanges() over all tables: what an upload of the last update() moves.
		HE_RENDERING_API size_t uploadBytes() const;

		const std::vector<GpuInstance>& instances() const { return m_inst; }
		const std::vector<float>&       params() const    { return m_params; }
		const std::vector<GpuSection>&  sections() const  { return m_sections; }
		const std::vector<GpuInstanceExtra>& extras() const { return m_extra; }

		// The mesh table (step 5). After update(): every mesh id not yet resident is asked of `lookup` (the backend's
		// mesh cache, which must not load anything); what it knows becomes resident and goes into dirtyRanges(Meshes).
		using MeshLookup = std::function<bool(const HE::UUID&, GpuMeshEntry&)>;
		HE_RENDERING_API void resolveMeshes(const MeshLookup& lookup);
		// A mesh the backend dropped (sculpt): not resident until resolveMeshes() finds it again.
		HE_RENDERING_API void invalidateMesh(const HE::UUID& id);
		// HE_EXTRACT_VERIFY, right after resolveMeshes(): the table says what the cache says. Logs the first difference.
		HE_RENDERING_API bool meshesMatch(const MeshLookup& lookup) const;
		const std::vector<GpuMeshEntry>& meshes() const { return m_meshes; }

		// Dense ids, stable for the mirror's lifetime (grow only). The material table (step 6) replaces the
		// material ids with its own.
		HE_RENDERING_API uint32_t meshIdOf(const HE::UUID& id);
		HE_RENDERING_API uint32_t materialIdOf(const HE::UUID& id);
		HE_RENDERING_API uint32_t textureIdOf(const HE::UUID& id);

	private:
		void rebuildAll(const RenderWorld& world);
		void writeSlot(uint32_t slot, const RenderObject& o, bool keepPrev);

		uint64_t                 m_serial = 0;
		bool                     m_built  = false;
		std::vector<GpuInstance> m_inst;
		std::vector<GpuInstanceExtra> m_extra;
		std::vector<uint32_t>    m_entity;          // per slot: which entity it was written for
		std::vector<float>       m_params;          // kGpuParamFloats per entry
		std::vector<int32_t>     m_freeParams;
		std::vector<GpuSection>  m_sections;
		size_t                   m_sectionGarbage = 0;
		std::vector<uint32_t>    m_prevPending;     // moved last update: prevWorld catches up this one
		std::vector<uint32_t>    m_boundsPending;   // written with an invalid bound: re-read until a refine fills it
		std::vector<uint32_t>    m_touchedInst, m_touchedParams, m_touchedSections, m_touchedExtra;
		std::vector<Range>       m_dirty[TableCount];
		std::unordered_map<HE::UUID, uint32_t> m_meshIds, m_materialIds, m_textureIds;
		std::vector<GpuMeshEntry> m_meshes;       // index = mesh id; [0] = none
		std::vector<HE::UUID>     m_meshUuid;     // index = mesh id
		std::vector<uint32_t>     m_meshPending;  // ids not resident yet
		std::vector<uint32_t>     m_touchedMeshes;
	};
}
