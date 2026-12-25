#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <array>
#include "Types/Defines.h"
#include "Types/Enums.h"
#include "Types/UUID.h"
#include "Scripting/ScriptTypes.h"
#include "Audio/AudioEdit.h"
#include "MaterialGraph/MatGiTexture.h"

// One precompiled material shader variant for a specific graphics backend (baked at
// export time so the shipped game never cross-compiles). `vertex`/`fragment` hold the
// backend-native source (MSL / HLSL / desktop-GLSL text) or, for Vulkan, raw SPIR-V bytes.
struct MaterialShaderVariant
{
	uint8_t     backend = 0; // HE::RendererBackend
	std::string vertex;
	std::string fragment;
	// The SAME fragment paired with the screen-space UI quad vertex
	// (MaterialShaderLibrary::uiVertex) — one variant serves the mesh path and the
	// in-game UI path at once (docs/he-apps-plan.md A3b). Without it a packaged
	// build could draw a graph material on a mesh but not on a widget, because the
	// UI vertex would still have to be cross-compiled at load; that is the whole
	// difference between "an app may ship without glslang" and "an app without
	// glslang has no materials".
	//
	// Empty is legal and means exactly one thing: fall back to cross-compiling the
	// UI vertex (a pak baked before this field existed, or a backend whose UI
	// vertex failed to compile at export time).
	std::string uiVertex;
	// The clustered-lighting twin of `fragment` (MaterialShaderLibrary::fragmentClustered,
	// Thema 117): point/spot lights from the cluster lists instead of the 8-light
	// window. A backend takes it only while it binds those lists and opens the
	// cluster gate itself; otherwise — and when this is empty (a pak baked before
	// the field existed, or a backend whose clustered pair failed at export) — the
	// plain `fragment` draws, exactly as before. Separate fields rather than a
	// second variant record so "which one is baked" can never be guessed wrong.
	std::string fragmentClustered;
	// The vertex stage `fragmentClustered` pairs with when `vertex` cannot: only GL,
	// whose clustered program is GLSL 4.30 on both stages while `vertex` is 4.10.
	// Empty = pair `fragmentClustered` with `vertex` (Metal / HLSL / SPIR-V).
	std::string vertexClustered;
	// The deferred twin of `fragment` (the material's G-buffer tail, customShaderGBufGlsl),
	// for the backends that take it (OpenGL, Metal): it pairs with `vertex`, the same
	// vertex the plain draw uses, and never clusters. Empty = the deferred path
	// cross-compiles the G-buffer fragment at load, as it did before the field existed
	// (a pak baked earlier, a material without a G-buffer tail, a backend not baked for).
	std::string fragmentGBuffer;
	// The instanced twin of `vertex` (Thema 182): the same stage reading each instance's
	// model matrix from the instance buffer, so a GeometryPass batch draws in ONE call.
	// It pairs with `fragment`, with `fragmentClustered` (Metal) and with `fragmentGBuffer`.
	// `vertexInstancedClustered` is the same stage at GLSL 4.30 for the clustered pair on
	// GL (empty elsewhere). Empty = no baked twin: GL then draws such a batch per instance
	// with the plain program, Metal cross-compiles the twin at load, as before the fields.
	std::string vertexInstanced;
	std::string vertexInstancedClustered;
	// The skinned twin of `vertex` (MaterialShaderLibrary::skinnedVertex): the same stage
	// blending the vertex by the joint palette, for a skeletal mesh with this material. It
	// pairs with `fragment` and, except on GL, with `fragmentClustered`;
	// `vertexSkinnedClustered` is GL's 4.30 form. Baked for every backend. Empty (a pak
	// baked before the fields) = the renderer cross-compiles it at load, or draws the
	// character with the built-in shader where there is no translator.
	std::string vertexSkinned;
	std::string vertexSkinnedClustered;
};

namespace HE
{
	// PSHD chunk (de)serialization — the single source of truth for the precompiled-
	// shader byte layout, shared by the exporter (encode) and the runtime (decode).
	HE_API std::vector<uint8_t> encodeMaterialShaderVariants(const std::vector<MaterialShaderVariant>& v);
	HE_API std::vector<MaterialShaderVariant> decodeMaterialShaderVariants(const std::vector<uint8_t>& bytes);
}

// One precompiled particle color/alpha-over-life shader variant for a specific
// graphics backend — the particle-system analogue of MaterialShaderVariant, baked
// at export time (CHUNK_PPSD). Only ever produced for OpenGL/Metal (GL+Metal-first);
// `vertex`/`fragment` are hand-templated backend-native source text (see
// HorizonRendering::ParticleShaderTemplates) with the graph's resolved color/alpha
// literals spliced in by HE::generateParticleShaderSource — no cross-compile step,
// so unlike MaterialShaderVariant there is no SPIR-V-bytes-in-a-string case.
struct ParticleShaderVariant
{
	uint8_t     backend = 0; // HE::RendererBackend
	std::string vertex;
	std::string fragment;
};

namespace HE
{
	// PPSD chunk (de)serialization — same shape/purpose as encode/decodeMaterialShaderVariants.
	HE_API std::vector<uint8_t> encodeParticleShaderVariants(const std::vector<ParticleShaderVariant>& v);
	HE_API std::vector<ParticleShaderVariant> decodeParticleShaderVariants(const std::vector<uint8_t>& bytes);
}

struct ContentAsset
{
	// Stable identity — written into the META chunk on save and reused on
	// load, so scene references (e.g. MeshComponent::meshAssetId) survive
	// engine restarts. Never regenerate for an asset that already has one.
	HE::UUID      id;
	std::string   name;
	std::string   path;
	HE::AssetType type = HE::AssetType::Unknown;

	// ABSOLUTE path of the file this asset was imported FROM (.gltf / .png /
	// .wav / .ttf …), empty for assets authored in the editor. Written by
	// Importer::writeAsset and persisted in the META chunk's optional tail.
	//
	// Without it a re-import means finding the file in the OS dialog again, and
	// the result lands wherever that dialog started rather than next to the asset
	// it should replace — a SECOND asset with a new UUID, while every scene still
	// references the old one. Absolute on purpose: sources usually live outside
	// the content tree (a DCC scratch folder), so there is no root to be relative
	// to. That also means it does not survive moving the project to another
	// machine — a stale source is reported as "source is gone", never followed
	// blindly.
	std::string   sourcePath;
};

struct RuntimeAsset : public ContentAsset {};

// One material slot of a mesh: a contiguous run of the index buffer and the
// material it is drawn with. A multi-material glTF imports as one section per
// material (chunk MSEC); everything that existed before sections did is one
// section over the whole buffer.
//
// The material reference has the same dual form as the mesh-level one below:
// `materialPath` for loose/editor assets, `materialId` baked in its place by the
// packer. An EMPTY reference (both fields null) means "the mesh's own material" —
// StaticMeshAsset::materialPath / materialId, or the entity's MaterialComponent
// where a draw carries one — which is what a primitive without a glTF material
// and a slot the user has not assigned yet both resolve to.
struct MeshSection
{
	uint32_t    indexOffset = 0;  // first index into `indices`
	uint32_t    indexCount  = 0;  // number of indices (triangles × 3)
	std::string materialPath;     // content-relative; "" = the mesh's own material
	HE::UUID    materialId;       // pack-time baked from materialPath; {} for loose/editor assets
};

// Which texture bakes the exporter may apply to a static mesh whose materials
// only show textures (chunk MBKE). The exporter applies at most ONE form per
// mesh, in this order: vertex colours, merged textures, one UV texture.
struct MeshBakeSettings
{
	bool vertexColors  = false;  // sample the texture into per-vertex colours (OpenGL/Metal exports only)
	bool mergeTextures = true;   // lossless: pack the section textures into one atlas
	bool uvTexture     = true;   // resample every section into one UV texture (tiling resolved, may be larger)

	bool operator==(const MeshBakeSettings& o) const
	{
		return vertexColors == o.vertexColors && mergeTextures == o.mergeTextures && uvTexture == o.uvTexture;
	}
	bool operator!=(const MeshBakeSettings& o) const { return !(*this == o); }

	uint8_t toByte() const
	{
		return static_cast<uint8_t>((vertexColors ? 1u : 0u) | (mergeTextures ? 2u : 0u) | (uvTexture ? 4u : 0u));
	}
	// Bits above 2 are ignored, so a newer file with more switches still reads.
	static MeshBakeSettings fromByte(uint8_t b)
	{
		MeshBakeSettings s;
		s.vertexColors  = (b & 1u) != 0;
		s.mergeTextures = (b & 2u) != 0;
		s.uvTexture     = (b & 4u) != 0;
		return s;
	}
};

struct StaticMeshAsset : public RuntimeAsset
{
	MeshBakeSettings bake;       // chunk MBKE; the defaults when absent
	// The mesh's own material: what every renderer resolved before sections
	// existed and what a whole-mesh draw (a one-section asset, an entity under a
	// whole-mesh override, a section with an empty reference) still resolves.
	// Kept equal to `sections[0]`'s material by the importer and the loader;
	// whoever edits slot 0 (the inspector) mirrors it back here so those paths
	// do not drift.
	std::string            materialPath;
	HE::UUID               materialId;   // pack-time baked from materialPath; {} for loose/editor assets
	// The material slots (chunk MSEC), in index-buffer order, contiguous and
	// covering `indices` exactly. EMPTY for an asset that never carried a table:
	// the built-in primitives, terrain chunks, anything assembled in memory. That
	// is not an error state but the legacy shape — draw it as one section over
	// the whole buffer with the mesh's own material; meshSectionsOf() below
	// spells that out. The loader never leaves it empty: a file without MSEC
	// comes back as exactly that one section.
	std::vector<MeshSection> sections;
	std::vector<float>     vertices;
	std::vector<uint32_t>  indices;
	std::vector<float>     normals;
	std::vector<float>     uvs;

	// Pack-time COOKED GPU-ready form (CHUNK_MVBO). When `cooked` is true,
	// `interleaved` holds vertexCount*8 floats (pos3+norm3+uv2 — the exact layout
	// both backends upload) and boundsMin/Max hold the precomputed AABB; the SoA
	// arrays above are then empty. Loose/editor assets are not cooked (SoA path).
	bool                   cooked      = false;
	std::vector<float>     interleaved;            // vertexCount * 8
	uint32_t               vertexCount = 0;
	float                  boundsMin[3] = { 0.0f, 0.0f, 0.0f };
	float                  boundsMax[3] = { 0.0f, 0.0f, 0.0f };

	// Detail levels kept inside this file (chunks MLDI/MLOD, HAsset.h), LOD1 first.
	// `lods` is the index. `lodBlobs` holds the level files verbatim, parallel to `lods`,
	// so every writer that copies the asset round-trips them without decoding them.
	// The ContentManager registers each level as a StaticMeshAsset of its own UUID
	// when this mesh loads. A pak carries the index only: there the levels are
	// entries of their own, and `lodBlobs` is empty.
	struct Lod
	{
		HE::UUID id;
		float    worldError = 0.0f;   // object-space metres against LOD0
		uint32_t triangles  = 0;
	};
	std::vector<Lod>                  lods;
	std::vector<std::vector<uint8_t>> lodBlobs;
};

// One joint in the skeleton hierarchy.
// inverseBindMatrix is column-major (16 floats, glm::mat4 layout).
struct SkeletonJoint
{
	std::string            name;
	int32_t                parent          = -1; // -1 = root
	std::array<float, 16>  inverseBindMatrix = {};
};

struct SkeletalMeshAsset : public RuntimeAsset
{
	// Same contract as StaticMeshAsset: the mesh's own material, equal to slot 0.
	std::string                 materialPath;
	HE::UUID                    materialId;   // pack-time baked; {} for loose/editor assets
	// The same MSEC table the static asset carries — the importer writes one per
	// glTF material here too, and the skinned draw path reads it exactly like
	// the static one (one draw per slot on every backend, the entity's
	// per-slot overrides applied — RenderExtractor::resolveEntitySlots).
	std::vector<MeshSection>    sections;
	std::vector<float>          vertices;
	std::vector<uint32_t>       indices;
	std::vector<float>          normals;
	std::vector<float>          uvs;
	std::vector<uint32_t>       boneIDs;      // 4 joints per vertex, flat
	std::vector<float>          boneWeights;  // 4 weights per vertex, flat
	std::vector<SkeletonJoint>  skeleton;     // joint hierarchy
};

namespace HE
{
	// The section table a draw (or an inspector) iterates for either mesh type.
	// An asset whose `sections` is empty — the built-in primitives, terrain
	// chunks, anything assembled in memory rather than loaded — is exactly what
	// every mesh was before sections existed: one section over the whole index
	// buffer, drawn with the mesh's own material. Spelled out here once so no
	// draw path invents its own reading of "no table".
	template<typename Mesh>
	std::vector<MeshSection> meshSectionsOf(const Mesh& mesh)
	{
		if (!mesh.sections.empty()) return mesh.sections;
		MeshSection whole;
		whole.indexOffset  = 0;
		whole.indexCount   = static_cast<uint32_t>(mesh.indices.size());
		whole.materialPath = mesh.materialPath;
		whole.materialId   = mesh.materialId;
		return { whole };
	}

	// True when `sections` describes `indexCount` indices exactly: contiguous
	// from 0, no gaps, no overlap, summing to the buffer. (An empty section is
	// allowed — an empty mesh's one section has zero indices.) The loader refuses
	// a table that fails this and falls back to the one-section shape, so a
	// per-section draw never indexes past the buffer.
	HE_API bool meshSectionsCover(const std::vector<MeshSection>& sections, size_t indexCount);

	// MSEC chunk (de)serialization — the single source of truth for the section
	// byte layout (documented at HAsset::CHUNK_MSEC), shared by saveAsset, the
	// loader and the packer's reference rewrite. decode is bounds-checked and
	// answers false for a truncated table; it does NOT validate the ranges —
	// that is meshSectionsCover's job, once the index count is known.
	HE_API std::vector<uint8_t> encodeMeshSections(const std::vector<MeshSection>& sections);
	HE_API bool decodeMeshSections(const std::vector<uint8_t>& bytes, std::vector<MeshSection>& out);

	// MLDI / MLOD chunk (de)serialization (layout at HAsset::CHUNK_MLDI). decode is
	// bounds-checked and answers false for a truncated chunk.
	HE_API std::vector<uint8_t> encodeMeshLodIndex(const std::vector<StaticMeshAsset::Lod>& lods);
	HE_API bool decodeMeshLodIndex(const std::vector<uint8_t>& bytes, std::vector<StaticMeshAsset::Lod>& out);
	HE_API std::vector<uint8_t> encodeMeshLodBlobs(const std::vector<std::vector<uint8_t>>& blobs);
	HE_API bool decodeMeshLodBlobs(const std::vector<uint8_t>& bytes, std::vector<std::vector<uint8_t>>& out);

	// MGIT chunk (de)serialization: a version byte, the scalars, then every MatGiPin in order.
	// decode is all or nothing: a truncated or newer chunk leaves `out` alone.
	HE_API std::vector<uint8_t> encodeMatGiSurface(const MatGiSurface& s);
	HE_API bool decodeMatGiSurface(const std::vector<uint8_t>& bytes, MatGiSurface& out);

	// LOD slot mapping: which slot of the LOD0 mesh each section of a LOD-k
	// mesh stands in for. The ENTITY's material slots are LOD0's — that is the
	// table the inspector shows and the one MaterialComponent::slotOverrides
	// indexes — while every LOD level is an asset of its own with its own
	// section table, imported from its own file and in whatever order that
	// file listed its materials. out[i] is the LOD0 slot section i maps to, or
	// -1 when there is none.
	//
	// Matched by material reference first (the same non-null materialId, or the
	// same non-empty materialPath — two EMPTY references do not match, they are
	// "whatever the mesh's own material is" on two different meshes), by index
	// where the reference finds no partner, and -1 past LOD0's slot count. So a
	// LOD whose sections are LOD0's in another order maps by name, a LOD whose
	// materials are duplicates of its own maps by position, and a LOD with more
	// slots than LOD0 keeps its extra ones to itself.
	//
	// The mapping only routes per-entity overrides: a LOD asset's own section
	// materials stay authoritative for that LOD (a coarser level may well carry
	// a cheaper material on purpose). The one exception is a slot that resolves
	// to NO material at all — that one takes the LOD0 slot's rather than
	// drawing flat grey (see RenderExtractor).
	HE_API std::vector<int32_t> lodSlotMap(const std::vector<MeshSection>& lodSections,
	                                       const std::vector<MeshSection>& lod0Sections);
}

struct MaterialAsset : public RuntimeAsset
{
	std::string                  shaderPath;
	std::vector<std::string>     texturePaths;
	// Pack-time baked UUID equivalents (index-parallel to texturePaths). Empty for
	// loose/editor assets. Populated from the MTLU chunk when a packed asset is read.
	HE::UUID                     shaderId;
	std::vector<HE::UUID>        textureIds;

	// PBR scalars (metallic-roughness workflow). baseColor multiplies the
	// albedo (texture or flat); metallic/roughness drive the lighting. Appended
	// to the MTRL chunk after the texture list — materials written before these
	// existed load with the defaults.
	float baseColor[3] = { 1.0f, 1.0f, 1.0f };
	float metallic     = 0.0f;
	float roughness    = 0.5f;
	// Surface opacity (1 = fully opaque). Below 1 the object is drawn in the
	// sorted, alpha-blended transparency pass instead of the opaque pass.
	// Appended after the PBR scalars (same backward-compatible MTRL tail).
	float opacity      = 1.0f;
	// Disable backface culling for this material. Needed for terrain/quads
	// that must be visible from below (e.g. at grazing camera angles).
	bool doubleSided   = false;

	// Material-system M1/M3: canonical-GLSL fragment source (Vulkan semantics).
	// Empty → the material renders with the engine's built-in PBR uber-shader. When set,
	// the renderer cross-compiles it (glslang→SPIR-V→SPIRV-Cross), caches the resulting
	// pipeline per source hash, and selects it for this material's draws. Interface:
	//   layout(location=0) in vec3 vNormal;  layout(location=1) in vec3 vColor;
	//   layout(location=2) in vec2 vUV;      layout(location=0) out vec4 oColor;
	// With a node graph (below) this is the GENERATED artifact — the runtime only ever
	// reads this string; hand-written GLSL remains the escape hatch when no graph exists.
	std::string customShaderFragGlsl;

	// Material-system M3: the node graph (JSON, see HE::MaterialGraph) — the SOURCE OF
	// TRUTH the material editor edits. The editor regenerates customShaderFragGlsl from
	// it on every change; shaders are not a user-facing asset type.
	std::string nodeGraphJson;

	// Blend mode baked from the graph's Output node (HE::MatBlendMode as uint8):
	// 0 Opaque, 1 Masked (shader discards — stays in the opaque pass), 2 Translucent
	// (routed into the sorted alpha-blend pass regardless of the scalar opacity).
	uint8_t blendMode = 0;

	// Translucent sort priority baked from the graph's Output node (-8..8, 0 default):
	// blended draws are ordered by it first, the lower priority drawn first, and back
	// to front within one priority (RenderSorter::blendedBefore). A material that lies ON
	// another translucent surface — foam and spray on water — gives itself a higher
	// priority than that surface, whatever their draws' origins say. Derived at load
	// like blendMode; a packaged material keeps it in the MTRL tail.
	int8_t  sortPriority = 0;

	// Domain baked from the graph's Output node (HE::MatDomain as uint8):
	// 0 Surface (geometry in the world), 1 User Interface (widgets, screen
	// space, unlit by construction). Derived at load like blendMode, so it is
	// not part of the on-disk format — the graph is.
	uint8_t domain = 0;

	// World-Position-Offset vertex BODY (canonical GLSL statements, ends in `vec3 heWpo`),
	// generated when the graph's WPO pin is connected. Empty → the standard shared vertex.
	// The renderers wrap it per backend (MaterialShaderLibrary::customVertex) and key the
	// pipeline on fragment+vertex together.
	std::string customShaderVertGlsl;

	// Displacement for GPU tessellation (MatShaderGen::displacementBody: settings line,
	// declarations, statements ending in `float heDisp`), generated when the graph's
	// Displacement pin is connected. Empty → no tessellation. Regenerated at load like
	// customShaderVertGlsl and serialized as the LAST MTRL tail field, which the packer
	// passes on verbatim. Backends without tessellation ignore it (the fallback).
	std::string customShaderDispGlsl;

	// Deferred G-buffer fragment variant (MatShaderGen::glslGBuffer): the same graph
	// evaluation with an MRT emit tail instead of heLitP. Regenerated from the graph
	// at load and on every editor change like customShaderFragGlsl, AND serialized as
	// the last MTRL tail field — the packer ships it byte-verbatim, so packaged
	// materials (graph stripped) still render deferred. Empty for hand-written
	// escape-hatch shaders: the deferred path then routes those draws through the
	// forward extra pass.
	std::string customShaderGBufGlsl;

	// CPU approximation of the graph's BaseColor/Emissive outputs (HE::
	// matGraphApproxSurface), for consumers that shade per INSTANCE with no
	// material evaluation — the GI ray kernels colour TLAS/BVH hits with these.
	// approx*Slot ≥ 0 = the pin is driven directly by that HeParams vec4 slot:
	// read the CURRENT slot value (live under param edits and per-entity
	// overrides); the float[3] is then only the fallback. Refreshed with the
	// codegen (regenerate/sync) and serialized in the MTRL tail so packaged
	// materials (graph stripped) keep their reflected colour. Older files load
	// with the neutral defaults below = the pre-approx behaviour.
	float   approxBaseColor[3] = { 1.0f, 1.0f, 1.0f };
	float   approxEmissive[3]  = { 0.0f, 0.0f, 0.0f };
	int32_t approxBaseColorSlot = -1;
	int32_t approxEmissiveSlot  = -1;
	// Scalar folds (constants only) — the GI bounce loop's per-instance
	// mirror-ness. Plain materials use the asset metallic/roughness instead.
	float   approxMetallic  = 0.0f;
	float   approxRoughness = 0.5f;
	// BaseColor driven by a Landscape Layer Blend: the layers folded separately,
	// in weightmap-channel order (HE::kMatApproxLayerColors × rgb). Count 0 =
	// not layer-blended → approxBaseColor is the whole answer. A landscape's GI
	// hit blends these by the terrain's AVERAGE painted weights, so a terrain
	// painted all-grass reflects grass instead of the average of every layer.
	float   approxLayerColor[4][3] = {};
	int32_t approxLayerCount       = 0;
	// The textures behind BaseColor, Emissive and the mask, which a GI reflection reads at the hit, and
	// the parameters behind Metallic and Roughness. Refreshed with the fold above; an asset file does
	// not carry it (the graph does), a packed one does, in its own chunk MGIT.
	HE::MatGiSurface gi;

	// Exposed graph parameters (Param nodes), 4 floats per HeParams UBO slot, in slot
	// order. Generated alongside customShaderFragGlsl; the renderer uploads this per
	// material — editing a parameter VALUE never recompiles the shader.
	std::vector<float> shaderParamData;

	// Parameter names in slot order (parallel to shaderParamData's vec4 slots) — lets
	// runtime code / scripts set a parameter BY NAME (setMaterialParam). Generated with
	// shaderParamData from the graph's Param nodes. Empty for hand-written shaders.
	std::vector<std::string> graphParamNames;

	// Parameter widget kinds (HE::MatParamKind as uint8) in slot order, parallel to
	// graphParamNames — lets typed editors (central panel, entity Details) render the
	// right widget (color picker / float / vec2 / vec4 / bool) without the node graph.
	std::vector<uint8_t> graphParamTypes;

	// Parameter METADATA in slot order, parallel to graphParamNames (all appended to the
	// MTRL tail — older materials load with empty vectors → plain widgets, no groups):
	// - graphParamMinMax: 2 floats per slot (min, max); min < max → slider UI.
	// - graphParamGroups/Tooltips: panel group header ("" = ungrouped) + hover help.
	std::vector<float>       graphParamMinMax;
	std::vector<std::string> graphParamGroups;
	std::vector<std::string> graphParamTooltips;

	// ── Material INSTANCE ("ein Master-Material, viele Varianten") ─────────────────
	// Non-empty parentMaterialPath marks this asset as an instance of that material: it
	// has NO graph of its own — ContentManager::syncMaterialInstance copies the parent's
	// generated shader (same source hash → the SAME cached pipeline, zero recompiles) and
	// re-applies this instance's overrides. instanceOverriddenParams lists BY NAME which
	// param slots keep the instance's own value; everything else follows the parent.
	// Static-switch overrides bake a different PERMUTATION: sync regenerates the shader
	// from the parent's graph with the override map (own hash → own cached pipeline).
	std::string              parentMaterialPath;
	std::vector<std::string> instanceOverriddenParams;
	std::vector<std::string> instanceSwitchNames;   // switch overrides: name…
	std::vector<uint8_t>     instanceSwitchValues;  // …+ value 0/1 (parallel)

	// Project textures the node graph's Texture Sample nodes reference, in slot order
	// (heTexP0..). Loose assets keep paths; packing bakes them to graphTextureIds (MTLU).
	std::vector<std::string> graphTexturePaths;
	std::vector<HE::UUID>    graphTextureIds;

	// Landscape paint layers this material declares, in weightmap-CHANNEL order
	// (generated from its Landscape Layer Blend node). Non-empty = a landscape
	// material: the Landscape tool lists exactly these as its paintable layers,
	// so the material is the single source of truth for what a layer means and
	// the terrain only stores the weights.
	std::vector<std::string> graphLayerNames;

	// The LandscapeFoliageLayer a Landscape Foliage node names for this material
	// (Thema 327); {} = none. Generated from the graph with graphLayerNames, and the
	// LAST MTRL tail field (after customShaderDispGlsl, which the packer passes on
	// verbatim). A UUID, not a path: the packer bakes only the refs it knows. Carried
	// by a material instance like graphLayerNames; the Landscape tool's Apply reads it.
	HE::UUID foliageSetId{};

	// Precompiled per-backend shaders baked into the .hpak at export time (CHUNK_PSHD).
	// Empty for loose editor assets → the renderer cross-compiles customShaderFragGlsl at
	// runtime; when present, the renderer uses the variant for the active backend directly
	// (no glslang/SPIRV-Cross at runtime). The exporter fills only the chosen backends.
	std::vector<MaterialShaderVariant> precompiledShaders;
};

// A reusable material sub-graph (node editor "Material Function"): its FnInput/FnOutput
// nodes are the interface; a material's FunctionCall node inlines it at codegen time.
struct MaterialFunctionAsset : public RuntimeAsset
{
	std::string nodeGraphJson;
};

// A particle emitter authored via the Particle Graph Editor (HE::ParticleGraph):
// Emitter Output + const/random/math nodes. ParticleSystemComponent references one
// by UUID (particleAssetId) instead of embedding emitter config inline — the same
// asset-instead-of-inline-fields move Material made for MaterialComponent.
struct ParticleGraphAsset : public RuntimeAsset
{
	std::string nodeGraphJson;
	std::vector<ParticleShaderVariant> precompiledShaders; // CHUNK_PPSD — pack-time only, see ParticleShaderVariant
};

// An authored Animator State Machine (states + transitions + default param
// values, HE::AnimatorStateMachineGraph) — referenced by
// AnimatorStateMachineComponent::stateMachineAssetId instead of embedding the
// graph inline, the same asset-instead-of-inline-fields move Material and
// ParticleSystem made for their own components.
struct AnimatorStateMachineAsset : public RuntimeAsset
{
	std::string graphJson;
	// The sync graph (CHUNK_ASSY): a HorizonCode graph fired once per frame, per
	// animated entity, immediately before the transitions are evaluated. Its only
	// job is to read the character and write `params` — Unreal's AnimBP
	// EventGraph, in the role that matters.
	//
	// It lives on the ASSET, so two characters sharing a state machine share the
	// sync logic. Node code must therefore ask for its own owner and never for
	// "the player", or the same state machine stops working on an NPC.
	//
	// Empty = no sync graph, which is every asset written before this existed.
	std::string syncGraphJson;
};

// A UI widget tree (UMG-style widget editor asset). The JSON is the source of
// truth (HE::UIWidgetTree round-trips it); the WidgetManager instantiates a live
// widget from it at runtime (widgets exist outside the entity world).
struct UIWidgetAsset : public RuntimeAsset
{
	std::string treeJson;
	std::string graphJson; // Blueprint-style logic graph (HorizonCode::Graph)
};

// A standalone HorizonCode class: a visual-scripting graph not bound to a widget
// or scene. Authored in the HorizonCode editor, referenced by other graphs.
struct HorizonCodeClassAsset : public RuntimeAsset
{
	std::string graphJson;  // HorizonCode::Graph
	// Engine base class this graph derives from. Decides the event catalog the
	// editor offers and how the runtime hosts the instance. Empty = plain Object
	// (pre-existing assets carry no CHUNK_HCBC and keep loading as before).
	// Known values: "Entity", "PlayerCharacter", "Player" — see
	// HorizonCode::engineClasses() for the chain they form.
	std::string baseClass;
	// The components an instance of this class brings with it (CHUNK_HCCP), in
	// the prefab payload format: EntityHost::spawn instantiates this subtree and
	// binds its root to the new instance. Empty = the class has no body of its
	// own, which is what a plain Object and a Player normally are.
	std::vector<uint8_t> componentBlob;
	// A native C++ class (CHUNK_HCNC): its class name and its header, relative to
	// the project's Source/. Both empty = a HorizonCode graph class.
	std::string nativeClass;
	std::string nativeHeader;
};

// A named logical input (e.g. "Jump", "MoveForward"). JSON payload:
//   { "valueType": "Button" | "Axis" }
// Button actions surface Pressed/Released events in HorizonCode graphs; Axis
// actions surface a per-frame Axis event with a Float value.
struct InputActionAsset : public RuntimeAsset
{
	std::string json;
};

// Key bindings that drive InputAction states. JSON payload:
//   { "entries": [ { "action": "<content-relative InputAction path>",
//                    "keys":  ["Space", ...],                                  // Button form
//                    "axes":  [{"positive":"W","negative":"S","scale":1.0}] } ] } // Axis form
// Key names are SDL scancode names (SDL_GetScancodeFromName).
struct InputMappingContextAsset : public RuntimeAsset
{
	std::string json;
};

// User-defined struct / enum type definitions (see HE::TypeRegistry). The JSON
// is the CHUNK_STDF / CHUNK_ENDF payload; loading one of these registers the
// parsed definition in the TypeRegistry as a side effect.
struct StructTypeAsset : public RuntimeAsset
{
	std::string json;
};

struct EnumTypeAsset : public RuntimeAsset
{
	std::string json;
};

// Savegame field schema: which typed fields (incl. struct/enum refs) a save of
// this template carries, with defaults. Same JSON shape as CHUNK_STDF
// (TypeRegistry::structFromJson round-trips it); consumed by HE::impl::save.
struct SaveGameTemplateAsset : public RuntimeAsset
{
	std::string json;
};

// What an application looks like: colour roles in light and dark, size steps,
// shadows. JSON in the same shape HE::uiThemeToJson writes (docs/he-apps-plan.md
// D1) — stored as text like every other authored graph, so a merge conflict in
// it is readable.
struct ThemeAsset : public RuntimeAsset
{
	std::string json;
};

// Which joints of a skeleton an animation layer is allowed to touch, by joint
// NAME (HE::BoneMask round-trips the JSON). An asset rather than a field on the
// layer because one "UpperBody" is shared by every layer of every humanoid in a
// project — see BoneMask/BoneMask.h for the whole argument.
struct BoneMaskAsset : public RuntimeAsset
{
	std::string json;
};

// An authored camera shake: one HE::ShakeInstance's description (amplitudes,
// frequency, duration, blends, seed) as JSON. The struct lives in HorizonScene
// with the shake maths, so it is parsed there (HE::shakeFromJson) — the asset
// layer only carries the text, as it does for a bone mask.
struct CameraShakeAsset : public RuntimeAsset
{
	std::string json;
};

// The texts of the game, a key per row and a language per column (HE::loc::Table round-trips the JSON).
// Imported from a .csv; every string table there is counts, none has to be referenced.
struct StringTableAsset : public RuntimeAsset
{
	std::string json;
};

// N clips placed in a 1D or 2D parameter space, mixed by where the parameters
// stand (HE::BlendSpace round-trips the JSON). The samples name their clips by
// UUID, so a blend space is an asset that references other assets — see
// BlendSpace/BlendSpace.h.
struct BlendSpaceAsset : public RuntimeAsset
{
	std::string json;
};

struct SceneAsset : public RuntimeAsset
{
	std::vector<std::string> objectPaths;
	std::vector<HE::UUID>    objectIds;   // pack-time baked, index-parallel to objectPaths; empty for loose
};

struct ScriptAsset : public RuntimeAsset
{
	std::string    sourceCode;
	// Scripting language of sourceCode. Lua by default so pre-existing .hasset
	// files (which carry no language chunk) keep loading as Lua. Persisted as a
	// 1-byte CHUNK_SLNG; the asset is the single source of truth for language.
	HE::ScriptLanguage language = HE::ScriptLanguage::Lua;
};

// What `AudioAsset::audioData` holds. PCM16 is the decoded form (.wav imports);
// Vorbis keeps the source .ogg bytes verbatim, and the AudioEngine decodes them
// on the fly while the voice plays — ten music tracks are ~40 MB as Vorbis where
// they were ~400 MB as PCM, in the pak and in RAM alike. Persisted as an int32
// in CHUNK_AUMI (absent in old files → PCM16), the bytes in CHUNK_PCMD or
// CHUNK_OGGD by encoding, so an engine that predates Vorbis sees no PCM chunk
// and skips the clip instead of playing Ogg pages as samples. Mp3 and Flac are
// the same shape (the source file's bytes verbatim, streamed by the mixer) with
// their own chunks, CHUNK_MP3D / CHUNK_FLCD, for the same reason.
enum class AudioEncoding : uint8_t { PCM16 = 0, Vorbis = 1, Mp3 = 2, Flac = 3 };

// True for every encoding the mixer decodes while a voice plays (all but PCM16).
inline bool audioIsCompressed(AudioEncoding e) { return e != AudioEncoding::PCM16; }

struct AudioAsset : public RuntimeAsset
{
	// PCM16: interleaved int16 frames. Vorbis / Mp3 / Flac: the complete source stream.
	std::vector<uint8_t> audioData;
	int                  sampleRate = 0;
	int                  channels   = 0;
	AudioEncoding        encoding   = AudioEncoding::PCM16;
	// Trim, volume curve, bus and EQ — applied on playback, never baked into
	// audioData (CHUNK_AUED; default when the chunk is absent). See AudioEdit.h.
	HE::AudioEdit        edit;
};

// Frame count of a PCM16 clip (0 for a compressed one — its length is only
// known to the decoder, see AudioEngine::getSoundLengthFrames / decodeToPcm16).
inline size_t audioPcmFrameCount(const AudioAsset& a)
{
	if (a.encoding != AudioEncoding::PCM16 || a.channels <= 0) return 0;
	return a.audioData.size() / (sizeof(int16_t) * static_cast<size_t>(a.channels));
}

struct FontAsset : public RuntimeAsset
{
	std::vector<uint8_t> fontData;
	int                  size = 0;
};

// GPU pixel format of a TextureAsset's `data`. RGBA8 is the raw/editor form; the
// others are pack-time cook targets (block-compressed), chosen by the export
// target's GPU family (see HpakWriter cookTexture / EditorUI auto-selection):
//   ASTC_4x4 — Apple-Silicon Metal (the only family it samples).
//   BC7      — desktop D3D11/D3D12/Vulkan + OpenGL 4.2+ (Windows/Linux); best RGBA quality.
//   BC3      — DXT5; the universal desktop fallback, incl. macOS OpenGL 4.1 (S3TC),
//              which samples neither ASTC nor BC7.
//   BC1      — DXT1, opaque RGB at 8 bytes per block (half of BC3). Albedo without alpha.
//   BC4      — one channel (R), 8 bytes per block. Single-channel data: roughness, height, AO.
//   BC5      — two channels (R, G), 16 bytes per block. Tangent-space normals as XY: it
//              stores NO Z, so a normal read as .xyz gets z = 0 (reconstruct it in the
//              shader). Sampled as (r, g, 0, 1); BC4 as (r, 0, 0, 1).
// Every block format covers a 4x4 texel block; the block size is
// textureFormatBlockBytes() (8 for BC1/BC4, 16 for the rest), so a level's byte size is
// ceil(w/4)*ceil(h/4)*blockBytes (textureLevelBytes) and the row stride is
// ceil(w/4)*blockBytes. Levels are concatenated in `data` exactly like the RGBA8 mip
// chain (level 0 first), so a backend that can't sample the format just ignores it.
// The value is written as the TXMI format byte: new formats are only ever APPENDED.
enum class TextureFormat : uint8_t { RGBA8 = 0, ASTC_4x4 = 1, BC7 = 2, BC3 = 3,
                                     BC1 = 4, BC4 = 5, BC5 = 6 };

// True for the block-compressed TextureFormat values (all cover a 4x4 texel block).
inline bool textureFormatIsBlock4x4(TextureFormat f)
{
	return f == TextureFormat::ASTC_4x4 || f == TextureFormat::BC7 || f == TextureFormat::BC3
	    || f == TextureFormat::BC1      || f == TextureFormat::BC4 || f == TextureFormat::BC5;
}

// Bytes per 4x4 block: 8 for BC1/BC4, 16 for ASTC/BC7/BC3/BC5, 0 for RGBA8 (not a block
// format; four bytes per texel instead).
inline uint32_t textureFormatBlockBytes(TextureFormat f)
{
	if (!textureFormatIsBlock4x4(f)) return 0;
	return (f == TextureFormat::BC1 || f == TextureFormat::BC4) ? 8u : 16u;
}

// Bytes of ONE mip level of w x h texels in format `f` (RGBA8: w*h*4).
inline size_t textureLevelBytes(TextureFormat f, uint32_t w, uint32_t h)
{
	const uint32_t bb = textureFormatBlockBytes(f);
	if (bb == 0) return static_cast<size_t>(w) * h * 4;
	return static_cast<size_t>((w + 3) / 4) * ((h + 3) / 4) * bb;
}

inline const char* textureFormatName(TextureFormat f)
{
	switch (f)
	{
	case TextureFormat::RGBA8:    return "RGBA8";
	case TextureFormat::ASTC_4x4: return "ASTC 4x4";
	case TextureFormat::BC7:      return "BC7";
	case TextureFormat::BC3:      return "BC3";
	case TextureFormat::BC1:      return "BC1";
	case TextureFormat::BC4:      return "BC4";
	case TextureFormat::BC5:      return "BC5";
	}
	return "unknown";
}

struct TextureAsset : public RuntimeAsset
{
	// Pixel bytes. For mipLevels > 1 the levels are concatenated (level 0
	// full-resolution first, then each halved level). Every backend reads level
	// 0 as the leading width*height*channels bytes, so appended mips are
	// backward-compatible (ignored by consumers that don't sample them).
	std::vector<uint8_t> data;     // raw pixel bytes (RGBA8 unless channels says otherwise)
	// Fixed-width on purpose: these go into the TXMI chunk verbatim, and as size_t
	// the on-disk layout differed between 32- and 64-bit builds (a pak written by
	// one was unreadable by the other). See HAsset::readTextureHeader, which still
	// reads the old 64-bit layout.
	uint32_t             width    = 0;
	uint32_t             height   = 0;
	uint32_t             channels = 0;

	// Pack-time cook metadata (CHUNK_TXMI tail; absent → the defaults below, so
	// old assets keep loading unchanged).
	uint32_t             mipLevels = 1;                       // levels stored in `data`
	TextureFormat        format    = TextureFormat::RGBA8;
	bool                 srgb      = false;                   // sample as sRGB (color) vs linear (data)

	// Texture ARRAY slices (Thema 158; a Texture Array Sample node reads them as one
	// sampler2DArray). 1 = an ordinary 2D texture. The slices are stored one after
	// the other, EACH with its own full mip chain (slice 0 levels 0..n-1, then
	// slice 1 …) — D3D's subresource order, and slice 0 stays the leading bytes,
	// so a consumer that knows nothing of arrays reads slice 0 as a 2D texture.
	// Built RGBA8 (HE::buildTextureArray); the pack-time cook can turn it into a
	// block format, every slice and level encoded on its own. Written to the TXMI tail only
	// when > 1, so every 2D asset keeps its exact bytes.
	uint32_t             layers    = 1;

	// Mean LINEAR colour of every slice, three floats per slice (CHUNK_TXSM), baked at pack
	// time when an array is cooked to a format the CPU cannot read (BC7, ASTC). Empty on
	// every loose asset and every 2D texture: the means are then read from the pixels.
	std::vector<float>   sliceMeans;
};

struct ShaderAsset : public RuntimeAsset
{
	std::string sourceCode;
};

// A CBOR-encoded snapshot of an entity subtree (root + descendants).
// Created by SceneSerializer::serializeSubtree and instantiated via
// SceneSerializer::instantiatePrefab. The format is identical to the
// full scene binary format but limited to the captured subtree.
struct PrefabAsset : public RuntimeAsset
{
	std::vector<uint8_t> data; // CBOR payload
};

// ── Animation ─────────────────────────────────────────────────────────────────

enum class AnimPathType : uint8_t
{
	Translation = 0,
	Rotation    = 1,   // quaternion, stored as xyzw (glTF convention)
	Scale       = 2,
};

// One animated property stream: times + values for a single joint and path.
// Translation/Scale: 3 floats per keyframe; Rotation: 4 floats per keyframe (xyzw).
struct AnimationChannel
{
	uint32_t           jointIndex = 0;
	AnimPathType       path       = AnimPathType::Translation;
	std::vector<float> times;   // keyframe timestamps in seconds
	std::vector<float> values;  // 3 or 4 floats per key depending on path
};

// A named event with a timestamp on the clip's timeline: the footstep, the
// moment the sword becomes dangerous, the frame the smoke puff belongs on.
//
// Two forms, as in Unreal, and the duration is what tells them apart:
//   duration == 0 — a NOTIFY. Fires once, as the playhead sweeps over `time`.
//   duration >  0 — a NOTIFY STATE. Fires Begin on entry and End on exit, so a
//                   hit window, an invulnerability or a trail can be opened and
//                   closed by the animation that motivates them.
//
// The name is the entire payload. There is no registry of names on purpose: a
// clip is authored against the graph that listens to it, and a mistyped name
// fires nothing rather than failing to load. animator.notifiesOf is the answer
// to "what does this clip actually carry".
struct AnimationNotify
{
	std::string name;
	float       time     = 0.0f;   // seconds on the clip's timeline
	float       duration = 0.0f;   // > 0 makes it a notify STATE
};

struct AnimationClipAsset : public RuntimeAsset
{
	float                         duration = 0.0f;  // total clip length in seconds
	std::vector<AnimationChannel> channels;

	// Events on the timeline, in no guaranteed order — the firing walk compares
	// every entry against the span, so sorting them would buy nothing and an
	// editor that reorders the list must not change what fires.
	// Stored in CHUNK_ANOT; a file written before notifies existed simply has
	// none, which is also the default.
	std::vector<AnimationNotify>  notifies;

	// Does this clip's root bone carry motion that belongs on the entity?
	//
	// Per CLIP, next to RootMotionComponent's per ENTITY: an idle with a pinned
	// root should not get the same treatment as a roll, and the entity should not
	// have to be re-configured between the two.
	//
	// Defaults to TRUE and not false: nothing sets it yet (the glTF importer does
	// not know, and the per-clip editor toggle is still to come), so a default of
	// false would mean root motion never fires for any clip that exists today.
	// Stored in CHUNK_ANOT, which old files simply do not have — for them this
	// default is also the answer.
	bool                          hasRootMotion = true;
};

// ── Property Animation ────────────────────────────────────────────────────────
// Animates scalar properties of TransformComponent (position/rotation/scale)
// and MaterialAsset (baseColor, metallic, roughness, opacity) on a per-entity basis.

// Stored as a byte in PANM and in a Sequence's JSON, so new targets go at the
// END and existing values never move.
enum class PropTarget : uint8_t
{
    PosX = 0, PosY, PosZ,
    RotX, RotY, RotZ,
    ScaleX, ScaleY, ScaleZ,
    MatColorR, MatColorG, MatColorB,
    MatMetallic, MatRoughness, MatOpacity,
    // CameraComponent::fovDegrees — for camera moves in a cinematic Sequence.
    CameraFov,
    // Draw or not: the `visible` flag of every renderable the entity has (mesh,
    // skinned mesh, light, particles, rope, trail). NOT InactiveComponent — a
    // hidden actor keeps its script and collider. A switch, not a value: it is
    // sampled as a STEP (PropertyAnimationSystem::isStepTarget), >= 0.5 is on.
    Visible,
};
// The last target this build knows. A byte past it in a file is a newer build's
// target, and a reader drops that track rather than casting it into an enum
// value with no enumerator.
inline constexpr PropTarget kLastPropTarget = PropTarget::Visible;

// One animated scalar stream: times + one float value per keyframe.
struct PropertyAnimChannel
{
    PropTarget         target = PropTarget::PosX;
    std::vector<float> times;
    std::vector<float> values; // one float per keyframe
};

struct PropertyAnimClipAsset : public RuntimeAsset
{
    float                             duration = 0.0f;
    std::vector<PropertyAnimChannel>  channels;
};

// ── Cinematic Sequence ────────────────────────────────────────────────────────
// Several actors, camera cuts, skeletal clips, events and sound on ONE clock —
// the layer above a PropertyAnimClip, which is one entity animating itself.
// Design: docs/sequencer-cinematics-plan.md. Stored as JSON in CHUNK_SEQU
// (Sequence/SequenceJson.h says why JSON); evaluated by HE::SequenceEval.

enum class SequenceTrackKind : uint8_t
{
    Property  = 0,   // one scalar channel on one actor (`channel`)
    Skeletal  = 1,   // clip sections on one actor's skeleton (`sections`)
    CameraCut = 2,   // which camera is live, and how it gets there (`cuts`)
    Event     = 3,   // named notifies, fired while playing (`events`)
    Audio     = 4,   // sounds started while playing (`audio`)
};

// "No actor": a track, cut or section that names nobody.
inline constexpr uint16_t kSequenceNoBinding = 0xFFFF;

// An actor the sequence drives. Tracks refer to it by `slot`, never by index,
// so removing a binding does not silently re-aim every track after it.
// Resolved by EntityIdComponent UUID; `name` is only the label the editor shows
// when the actor is missing. A null `entityId` is a slot the player fills at
// runtime (the spawned player character).
struct SequenceBinding
{
    uint16_t    slot = 0;
    std::string name;
    HE::UUID    entityId;
};

struct SequenceSkeletalSection
{
    HE::UUID clipId;
    float    start      = 0.0f;   // sequence time the section begins …
    float    end        = 0.0f;   // … and ends
    float    clipOffset = 0.0f;   // clip time at `start`
    float    playRate   = 1.0f;
    bool     loop       = false;  // wrap the clip, or hold its last frame
};

// The same three curves, in the same order, as HE::BlendCurve (HorizonScene/
// CameraPose.h), which HE_Core cannot include. SequenceEval.cpp static_asserts
// that the two lists agree.
enum class SequenceBlendCurve : uint8_t { Linear = 0, SmoothStep = 1, EaseOut = 2 };

struct SequenceCameraCut
{
    float              time    = 0.0f;
    uint16_t           binding = kSequenceNoBinding;   // none = back to the gameplay camera
    float              blendIn = 0.0f;                 // seconds; 0 = a hard cut
    SequenceBlendCurve curve   = SequenceBlendCurve::SmoothStep;
};

// Plays at the track's actor (spatial), or flat when the track has none — the
// cutscene's music and narration belong to nobody's position.
struct SequenceAudioSection
{
    HE::UUID assetId;
    float    start  = 0.0f;
    float    volume = 1.0f;
    float    pitch  = 1.0f;
};

// One track. Only the payload that matches `kind` is meaningful; the others
// stay empty. Flat rather than a variant so a track can be built, copied and
// compared without visiting it.
struct SequenceTrack
{
    SequenceTrackKind                    kind    = SequenceTrackKind::Property;
    uint16_t                             binding = kSequenceNoBinding;
    PropertyAnimChannel                  channel;    // Property
    std::vector<SequenceSkeletalSection> sections;   // Skeletal
    std::vector<SequenceCameraCut>       cuts;       // CameraCut
    std::vector<AnimationNotify>         events;     // Event — the notify struct, fired by the notify rule
    std::vector<SequenceAudioSection>    audio;      // Audio
};

struct SequenceAsset : public RuntimeAsset
{
    float                        duration  = 0.0f;
    float                        frameRate = 30.0f;   // snapping in the editor only; evaluation is continuous
    std::vector<SequenceBinding> bindings;
    std::vector<SequenceTrack>   tracks;
};

// ── LandscapeFoliageLayer ────────────────────────────────────────────────────
// An authored foliage rule set for a landscape (docs/landscape-foliage-layer-
// entwurf-2026-10-29.md): which meshes grow, how dense, on what slope, at what
// height, gated by which paint channel. An entry is a FoliageLayer (HE_Scene)
// minus its per-scene state — seed, density mask, visibility, dirty flag — and
// "apply" later copies entries into the terrain's FoliageComponent, so the
// scatter, clusters, LODs and pooling stay the one existing path. The defaults
// below are FoliageLayer's own, so an entry that says nothing is a default layer.
// HE_Core cannot see HE_Scene, so the struct is spelled out here; a parity test
// in step 4 pins the two against each other.
//
// Stored as ONE JSON document in CHUNK_LFOL (LandscapeFoliage/LandscapeFoliageLayerJson.h),
// parsed once at load like the Sequence: every asset it names (meshes, materials)
// is a {"hi","lo"} UUID, never a path, because the pack writer rewrites paths only
// inside Mesh/Material/Scene/ParticleSystem blobs and the reference scan only sees
// UUIDs spelled that way inside a JSON payload chunk.
struct LandscapeFoliageLod
{
    HE::UUID meshAssetId;
    HE::UUID materialAssetId;
    float    distance = 50.0f;
    float    density  = 1.0f;
};

struct LandscapeFoliageEntry
{
    std::string name;                       // the layer's inspector label
    HE::UUID    meshAssetId;
    HE::UUID    materialAssetId;            // null = the layer's own default
    std::vector<LandscapeFoliageLod> lods;  // <= kLandscapeFoliageMaxLods

    // The role channel of the landscape material that gates the entry
    // (FoliageLayer::weightLayer): -1 ignore the paint, 0..7 a channel.
    int   paintLayer = -1;
    float slopeMin   = 0.0f;
    float slopeMax   = 1.0f;
    float heightMin  = -10000.0f;
    float heightMax  =  10000.0f;

    float density        = 0.1f;            // instances per m²
    float minScale       = 0.8f;
    float maxScale       = 1.2f;
    float drawDistance   = 80.0f;
    float bucketSize     = 32.0f;
    bool  castsShadow    = true;
    bool  contributesAO  = true;
    float shadowDistance = 0.0f;
    float lodHysteresis  = 2.0f;
};

inline constexpr size_t kLandscapeFoliageMaxEntries = 32;  // FoliageComponent::kMaxLayers
inline constexpr size_t kLandscapeFoliageMaxLods    = 7;   // FoliageLayer::kMaxLods
inline constexpr int    kLandscapeFoliageMaxPaintLayer = 7;

struct LandscapeFoliageLayerAsset : public RuntimeAsset
{
    std::string description;
    // One slider on the whole set ("make this biome sparser"), multiplied into
    // every entry's density when applied. There is no per-entry weight: a share
    // between entries on one channel is their density ratio.
    float densityScale = 1.0f;
    std::vector<LandscapeFoliageEntry> entries;
};
