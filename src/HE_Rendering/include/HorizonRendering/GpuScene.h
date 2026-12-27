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
class ContentManager;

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
		uint32_t materialId = 0;   // the mesh's own material (an instance's materialId 0 draws with it)
		uint32_t pad[3]{};
		bool operator==(const GpuMeshEntry&) const = default;
	};
	static_assert(sizeof(GpuMeshEntry) == 32, "GpuMeshEntry is mirrored by shader structs");

	constexpr size_t kGpuParamFloats = 64;   // one HeParams block, RenderObject::paramOverride

	// ── Materials (step 6) ────────────────────────────────────────────────────
	// Which path a material draws in. Opaque and Masked: the GPU path (culled and drawn indirect from the tables,
	// textures from the bindless table). Translucent: sorted back to front on the CPU, drawn forward. Classic:
	// what moves or grows its vertices (world position offset, tessellation displacement) and the UI domain keep
	// the per-draw path, their bounds padded where they move.
	enum class GpuMaterialClass : uint8_t { Opaque = 0, Masked = 1, Translucent = 2, Classic = 3 };
	// blendMode as MaterialAsset::blendMode (0 opaque, 1 masked, 2 translucent), domain as MaterialAsset::domain.
	HE_RENDERING_API GpuMaterialClass gpuMaterialClass(uint8_t blendMode, float opacity, bool vertexOffset,
	                                                   bool displacement, uint8_t domain);

	// The texture slots of a material, in the order its shaders name them: 0 = heTex0 (the material's base color),
	// 1..4 = heTexP0..3 (the node graph's project textures).
	constexpr size_t kGpuMaterialTextures = 8;

	// One per material id. Texture slots hold dense texture ids (GpuSceneMirror::textureIdOf): the index into the
	// backend's bindless texture table, 0 = none (the shader samples its default).
	struct GpuMaterialEntry
	{
		glm::vec4 baseColorOpacity{ 1.0f };
		float     metallic   = 0.0f;
		float     roughness  = 0.5f;
		uint32_t  flags      = 0;    // class in kMatClassMask, kMat* below
		uint32_t  paramCount = 0;    // vec4 slots of params that the material set (the rest are 0)
		uint32_t  textures[kGpuMaterialTextures]{};
		float     params[kGpuParamFloats]{};   // the material's own HeParams block (an instance's override wins)
		bool operator==(const GpuMaterialEntry&) const = default;
	};
	static_assert(sizeof(GpuMaterialEntry) == 320, "GpuMaterialEntry is mirrored by shader structs");
	constexpr uint32_t kMatClassMask   = 3u;
	constexpr uint32_t kMatDoubleSided = 1u << 2;
	constexpr uint32_t kMatResident    = 1u << 31;

	// What a backend's lookup tells the mirror about a material (read from the ContentManager, never loading).
	struct GpuMaterialFacts
	{
		float    baseColor[3] = { 1.0f, 1.0f, 1.0f };
		float    opacity      = 1.0f;
		float    metallic     = 0.0f;
		float    roughness    = 0.5f;
		uint8_t  blendMode    = 0;
		uint8_t  domain       = 0;
		bool     doubleSided  = false;
		bool     vertexOffset = false;
		bool     displacement = false;
		HE::UUID textures[kGpuMaterialTextures];   // resident texture assets, {} = none
		const float* params = nullptr;              // the material's shaderParamData
		size_t   paramFloats = 0;
	};

	// Exported per member, like RenderWorld's: the backend static libraries include this header.
	class GpuSceneMirror
	{
	public:
		struct Range { size_t offset = 0, bytes = 0; };
		enum Table { Instances, Params, Sections, Extras, Meshes, Materials, TableCount };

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
		// Counts the walks in which an object of the prefix changed anything but its transform (drawSignature), or the
		// prefix changed size. A frame where things only moved (a floating-origin shift moves all) leaves it, and the GPU
		// cull buckets built for it, and the Hi-Z history that goes with them, stay.
		uint64_t drawVersion() const { return m_drawVersion; }

		const std::vector<GpuInstance>& instances() const { return m_inst; }
		// The objects that moved in the last update (prevWorld differs from world): what draws a velocity of its own.
		const std::vector<uint32_t>& movedObjects() const { return m_prevPending; }
		glm::mat4 prevModel(uint32_t slot) const
		{
			const glm::vec4* r = m_inst[slot].prevWorld;
			return glm::transpose(glm::mat4(r[0], r[1], r[2], glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)));
		}
		const std::vector<float>&       params() const    { return m_params; }
		const std::vector<GpuSection>&  sections() const  { return m_sections; }
		const std::vector<GpuInstanceExtra>& extras() const { return m_extra; }

		// The mesh table (step 5). After update(): every mesh id not yet resident is asked of `lookup` (the backend's
		// mesh cache, which must not load anything); what it knows becomes resident and goes into dirtyRanges(Meshes).
		// `material` = the mesh's own material asset when resident; `materialComing` = it names one that is not resident
		// yet (the mesh is asked again each frame until it is).
		using MeshLookup = std::function<bool(const HE::UUID&, GpuMeshEntry&, HE::UUID& material, bool& materialComing)>;
		HE_RENDERING_API void resolveMeshes(const MeshLookup& lookup);
		// A mesh the backend dropped (sculpt): not resident until resolveMeshes() finds it again.
		HE_RENDERING_API void invalidateMesh(const HE::UUID& id);
		// HE_EXTRACT_VERIFY, right after resolveMeshes(): the table says what the cache says. Logs the first difference.
		HE_RENDERING_API bool meshesMatch(const MeshLookup& lookup) const;
		const std::vector<GpuMeshEntry>& meshes() const { return m_meshes; }

		// The material table (step 6), every frame after resolveMeshes(): each material id the tables name is
		// asked of `lookup` (resident materials only); an entry that changed (a param edit, a texture that came)
		// goes into dirtyRanges(Materials). Not resident: the entry is 0 and the draw stays classic.
		using MaterialLookup = std::function<bool(const HE::UUID&, GpuMaterialFacts&)>;
		HE_RENDERING_API void resolveMaterials(const MaterialLookup& lookup);
		// HE_EXTRACT_VERIFY: the table says what the lookup says now. Logs the first difference.
		HE_RENDERING_API bool materialsMatch(const MaterialLookup& lookup);
		const std::vector<GpuMaterialEntry>& materials() const { return m_materials; }
		// The texture asset behind a dense texture id ({} for 0 or unknown): what the backend's bindless table
		// puts in that slot.
		const std::vector<HE::UUID>& textureUuids() const { return m_textureUuid; }
		// The dense id of an asset the tables already name, 0 if none (never adds one).
		uint32_t materialIdFind(const HE::UUID& id) const { const auto it = m_materialIds.find(id); return it == m_materialIds.end() ? 0u : it->second; }
		uint32_t meshIdFind(const HE::UUID& id) const     { const auto it = m_meshIds.find(id);     return it == m_meshIds.end()     ? 0u : it->second; }
		// A draw's {material, its mesh's material} for the bindless material variant: the draw material (the mesh's own
		// when the draw names none) must be resident and Opaque or Masked. false = the draw stays classic.
		HE_RENDERING_API bool bindlessDrawIds(const HE::UUID& material, const HE::UUID& mesh, uint32_t ids[2]) const;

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
		glm::dvec3               m_origin{ 0.0 };   // the world origin of the last update
		std::vector<uint64_t>    m_drawSig;         // drawSignature per slot
		uint64_t                 m_drawVersion = 0;
		glm::vec3                m_shift{ 0.0f };   // this update's origin minus the last one's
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
		std::vector<uint32_t>     m_meshMaterialPending;   // resident, own material not yet
		std::vector<uint32_t>     m_touchedMeshes;
		std::vector<GpuMaterialEntry> m_materials;   // index = material id; [0] = none
		std::vector<HE::UUID>     m_materialUuid;
		std::vector<HE::UUID>     m_textureUuid;     // index = texture id; [0] = none
		GpuMaterialEntry entryOf(const GpuMaterialFacts& f);
	};

	// The GPU cull buckets (camera and shadow, Metal and Vulkan) depend on everything of an object but where it is: its
	// signature hashes that (GpuSceneMirror::drawVersion).
	HE_RENDERING_API uint64_t drawSignature(const RenderObject& o);

	// The lookups every backend hands the mirror, from the ContentManager alone (nothing loads): a material's facts,
	// its textures by asset (baked UUID, else the resident path's id).
	HE_RENDERING_API GpuSceneMirror::MaterialLookup contentMaterialLookup(::ContentManager& cm);
	// The material columns of a MeshLookup answer, the same way: the mesh's own material when resident, `coming` when it
	// names one that is not yet. `cm` may be null (nothing known, nothing coming).
	HE_RENDERING_API void contentMeshMaterial(::ContentManager* cm, const HE::UUID& mesh, HE::UUID& material, bool& coming);
}
