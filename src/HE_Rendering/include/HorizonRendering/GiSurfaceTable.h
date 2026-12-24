// What a GI reflection ray SEES where it hits: the materials of every mesh in the ray tracing scene with
// their textures, in a form all five backends can bind without bindless resources.
//
//   giTris[].w       the triangle's mesh UVs and its material slot (packGiTriangleAttributes), in lanes the
//                    traversal never reads
//   giMats[]         one GiMaterialGpu per material slot; an instance names the first of its run and how many
//   uGiTiles         ONE texture array: every texture a material shows, scaled to a small sRGB tile with mips
//
// The CPU side is here once, a backend only uploads the table and the tiles it is told about. Without it a hit
// had one flat colour per object, which a textured material cannot give: whole scenes reflected white
// (docs/gi-reflection-textures-2026-12-22.md).
//
// Per frame: begin(), addObject() for every instance, then materials() / takeDirtyTiles().
#pragma once

#include "../HE_RENDERING_API.h"
#include "GiBlasStore.h"
#include "GiBvh.h"
#include "RenderObject.h"

#include <Types/UUID.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class ContentManager;

namespace HE
{
struct GiLandscape;

// std430 / structured buffer, 9 x 16 bytes, mirrored by GiMat in every reflection kernel. A colour is
// tile(uv * uvXf.xy + uvXf.zw)[channel] * mul + add; layer < 0 = no texture, `add` alone.
struct GiMaterialGpu
{
	glm::vec4 base{ 0.0f, 0.0f, 0.0f, -1.0f };   // rgb mul, w = tile layer
	glm::vec4 baseUv{ 0.0f };                    // scale xy, offset zw, on the triangle's packed UV
	glm::vec4 baseAdd{ 1.0f, 1.0f, 1.0f, 0.0f }; // rgb add, w = channel (0 rgb, 1..4 one lane) + 8 when the mean is meant
	glm::vec4 emis{ 0.0f, 0.0f, 0.0f, -1.0f };
	glm::vec4 emisUv{ 0.0f };
	glm::vec4 emisAdd{ 0.0f };
	glm::vec4 mask{ 1.0f, 0.0f, 0.0f, -1.0f };   // mul, add, cutoff (0 = solid), tile layer
	glm::vec4 maskUv{ 0.0f };
	glm::vec4 misc{ 0.0f, 0.0f, 0.0f, 0.5f };    // x = the mask's channel code, y = the slot's end in triangles of
	                                             // the index buffer (Metal's ray query knows no slot), z = metallic, w = roughness
};
static_assert(sizeof(GiMaterialGpu) == 144, "GiMat is 9 vec4 in the kernels");

// A static mesh's BVH with its UVs and slots packed into it (both vertex layouts the backends upload). Invalid
// when the mesh is not loaded or has no triangles.
HE_RENDERING_API GiBvh buildMeshGiBvh(const ContentManager* cm, const UUID& meshId, GiBvhRefitCache& cache);
// The same for many meshes met for the first time (a level's first frame has hundreds, 2 ms each): built on several
// threads and added to `store` in the order of `meshIds`, so the store is what one after the other would have made it.
// Leaves out what is in the store, not loaded, or was built before (GiBvhRefitCache::firstBuild).
HE_RENDERING_API void addNewMeshGiBvhs(const ContentManager* cm, const std::vector<UUID>& meshIds, GiBvhRefitCache& cache,
                                       GiBlasStore& store);

class HE_RENDERING_API GiSurfaceTable
{
public:
	static constexpr uint32_t kTileSize = 256;
	static constexpr uint32_t kTileMips = 9;
	static constexpr uint32_t kMaxTiles = 256;   // D3D11 / GL / Vulkan guarantee at least this many layers

	// A new frame: forgets last frame's table and turns waiting textures into tiles, for a few milliseconds
	// (a scene's textures then arrive over some frames; until then the material shows without them). May LOAD a
	// texture: hold no asset pointer across it.
	void begin(ContentManager* cm);

	// The object's materials, as `first | count << 24` for the instance, negative when one has holes. `range` = the mesh's BLAS (its UV range).
	// Objects that look alike share a run. May load the mesh's own material.
	int32_t addObject(const RenderObject& obj, const UUID& meshId, const GiBlasRange& range,
	                  const std::vector<GiLandscape>* landscapes);
	// One colour for the whole object, linear: the mean of its materials by the area each covers, tint included. The
	// probes' diffuse bounce uses it: a probe gathers whole walls, not bricks. `run` = what addObject() returned.
	glm::vec3 meanAlbedo(const RenderObject& obj, int32_t run) const;
	// The tile landscape's ground, which is no object: its material's MEAN colour (it has no mesh UV to read a
	// picture with), a plain grey-green without one. An index into materials().
	int32_t addGround(const UUID& materialId);
	// That ground in one colour, for the probes. `autoLand` = its landscape entry when it has an auto landscape material.
	glm::vec3 groundAlbedo(int32_t material, const GiLandscape* autoLand) const;
	// The factor on top of the material's colour that is the OBJECT's: its tint, and the object's own colour
	// when it has no material at all.
	static glm::vec3 objectTint(const RenderObject& obj) { return glm::vec3(obj.instanceTint); }

	const std::vector<GiMaterialGpu>& materials() const { return m_gpu; }   // never empty after begin()

	// Tiles. `tileCapacity` = layers the backend's array needs (grows by doubling); one with a different size is
	// created anew and wants every tile again: markAllDirty(). takeDirtyTiles() names what to write.
	uint32_t tileCapacity() const { return m_capacity; }
	void     markAllDirty();
	std::vector<uint32_t> takeDirtyTiles();
	// RGBA8 sRGB, level 0 (kTileSize²) first, kTileMips levels, tightly packed.
	const std::vector<uint8_t>& tilePixels(uint32_t layer) const { return m_tiles[layer].pixels; }

	void invalidateTexture(const UUID& textureId);   // its pixels changed
	void clear();

private:
	struct Tile
	{
		UUID        id;
		std::string path;
		uint32_t    slice = 0;
		enum class State : uint8_t { Waiting, Ready, Failed } state = State::Waiting;
		bool                 dirty = false;
		std::vector<uint8_t> pixels;
	};
	struct Material   // resolved once a frame, before the mesh's UV range is folded in
	{
		GiMaterialGpu gpu;
		bool          known = false;   // false = the material is not loaded
	};

	int      tileFor(const UUID& id, const std::string& path, uint32_t slice);
	Material resolve(const UUID& materialId, const RenderObject& obj);
	UUID     meshMaterial(const UUID& meshId);
	const std::vector<float>& sectionAreas(const UUID& meshId);
	glm::vec3 meanOf(const GiMaterialGpu& m) const;
	bool     loadTile(Tile& t);

	ContentManager*                       m_cm = nullptr;
	std::vector<GiMaterialGpu>            m_gpu;
	std::unordered_map<std::string, int>  m_runs;       // key of a look -> first | count << 24, this frame
	std::string                           m_key;        // scratch
	std::unordered_map<UUID, Material>    m_materials;  // this frame, without per-entity parameters
	std::unordered_map<UUID, UUID>        m_meshMaterial;
	std::unordered_map<UUID, std::vector<float>> m_sectionAreas;
	std::unordered_map<int32_t, glm::vec3> m_runMean;   // by the run's first entry, this frame
	std::vector<Tile>                     m_tiles;
	std::unordered_map<std::string, int>  m_tileOf;
	uint32_t                              m_capacity = 0;
	uint64_t                              m_epoch    = 0;
};
} // namespace HE
