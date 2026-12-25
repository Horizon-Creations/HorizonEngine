#include "ImporterCommon.h"
#include <Platform/ProjectWriteGate.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string_view>
#include "ContentManager/ContentManager.h"
#include "ContentManager/AssetFile.h"
#include "ContentManager/HAsset.h"
#include "Diagnostics/Logger.h"
// The whole importer set, because importSource() below is the one place that
// decides which of them a given file belongs to.
#include "AnimationClipImporter.h"
#include "AutoLod.h"
#include "AudioImporter.h"
#include "FontImporter.h"
#include "StringTableImporter.h"
#include "MaterialImporter.h"
#include "MeshImporter.h"
#include "SkeletalMeshImporter.h"
#include "TextureImporter.h"

// Declarations only — CGLTF_IMPLEMENTATION is defined exactly once, in
// MeshImporter.cpp, for the whole HorizonImporters link unit.
#include "cgltf.h"

#include <glm/glm.hpp>

namespace Importer
{

std::string toAssetPath(const std::filesystem::path& relativePath)
{
	std::string s = relativePath.generic_string();
	// Strip a leading "./" that std::filesystem::relative sometimes produces
	if (s.rfind("./", 0) == 0)
		s.erase(0, 2);
	return s;
}

ResolvedOutput resolveOutput(const std::string&           explicitPath,
                             const std::filesystem::path& relativeOutputDir,
                             const std::string&           derivedStem)
{
	ResolvedOutput out;
	out.path = explicitPath.empty()
		? toAssetPath(relativeOutputDir / (derivedStem + ".hasset"))
		: explicitPath;
	// The name is read back OFF the resolved path, not taken from derivedStem: a
	// re-import of a renamed asset would otherwise write the source's stem into
	// the META of a file called something else, and that name is what the engine
	// reports the asset as wherever the file name is not what is shown.
	out.name = std::filesystem::path(out.path).stem().string();
	return out;
}

bool gltfHasSkin(const std::filesystem::path& sourcePath)
{
	// Only glTF can carry a glTF skin; every other mesh source is answered here
	// without touching the file (an FBX is not small, and cgltf would read all of
	// it just to reject it).
	std::string ext = sourcePath.extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (ext != ".gltf" && ext != ".glb")
		return false;

	cgltf_options options{};
	cgltf_data*   data = nullptr;
	// cgltf_parse_file reads the JSON only — skins_count is filled in without
	// touching the (potentially large) .bin buffers or embedded images.
	if (cgltf_parse_file(&options, sourcePath.string().c_str(), &data) != cgltf_result_success)
		return false;
	const bool skinned = data->skins_count > 0;
	cgltf_free(data);
	return skinned;
}

namespace
{
// What one .hasset's META chunk says about itself. Everything is optional in the
// sense that a file which does not carry it leaves the field at its default —
// this is an answer ("no id", "no recorded source"), never an error.
struct MetaFields
{
	HE::UUID    id;
	std::string name;
	std::string path;
	std::string source;
};

// Reads META WITHOUT pulling the rest of the file into memory: HAsset::Reader::open
// materialises every chunk payload, so asking a mesh for its 16-byte id used to
// read its whole vertex buffer — and sourceFileOf() below is called once per FRAME
// by the Content Browser while a context menu is open, i.e. that whole payload was
// re-read every frame the user hovered a large asset. Same streaming shape as
// HE::AssetRefs::assetUuidOfFile, which exists for exactly this reason.
//
// Opened at the end so the real file size is known up front: every declared size in
// the file is untrusted and has to be bounded against it before a byte is
// allocated. Both HAsset readers carry that check with a comment saying a corrupt
// size would otherwise resize() to gigabytes; keeping the seek-past-payload shape
// means keeping the bound with it.
//
// readOneChunk is that streaming read, shared by readMetaFields, textureSrgbOf and
// meshSidecarAssets: the payload of the first chunk `chunkId` in `file`, every other
// payload seeked past. False for an unreadable or pre-v2 file (pre-v2 META has no UUID, so its
// name/path sit where the id would be — reading it with the v2 layout would hand
// back garbage rather than "nothing recorded") and for one without that chunk.
bool readOneChunk(const std::filesystem::path& file, uint32_t chunkId,
                  std::vector<uint8_t>& payload)
{
	std::ifstream f(file, std::ios::binary | std::ios::ate);
	if (!f.is_open()) return false;

	const std::streamoff fileEnd = f.tellg();
	if (fileEnd < static_cast<std::streamoff>(sizeof(HAsset::FileHeader))) return false;
	const uint64_t fileSize = static_cast<uint64_t>(fileEnd);
	f.seekg(0, std::ios::beg);

	HAsset::FileHeader hdr{};
	f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
	if (!f || std::memcmp(hdr.magic, HAsset::k_magic, 4) != 0) return false;
	if (hdr.version < 2) return false;

	uint64_t offset = sizeof(HAsset::FileHeader);
	for (uint32_t i = 0; i < hdr.chunk_count; ++i)
	{
		if (offset + sizeof(HAsset::ChunkHeader) > fileSize) return false;
		HAsset::ChunkHeader ch{};
		f.read(reinterpret_cast<char*>(&ch), sizeof(ch));
		if (!f) return false;
		offset += sizeof(HAsset::ChunkHeader);
		// Compared against the REMAINDER, never as offset + size, which can wrap:
		// size is an untrusted uint64 straight out of the file.
		if (ch.size > fileSize - offset) return false;

		if (ch.id != chunkId)
		{
			f.seekg(static_cast<std::streamoff>(ch.size), std::ios::cur);
			if (!f) return false;
			offset += ch.size;
			continue;
		}

		payload.assign(static_cast<size_t>(ch.size), 0);
		if (ch.size > 0)
			f.read(reinterpret_cast<char*>(payload.data()),
			       static_cast<std::streamsize>(ch.size));
		return static_cast<bool>(f);
	}
	return false;   // a well-formed file without that chunk
}

// Field order mirrors ContentManager's buildMetaChunk: type, hi, lo, name, path,
// source. The source is an append-only TAIL — an asset written before the field
// existed simply runs out of bytes there, which leaves `source` empty rather than
// failing the parse and making every existing .hasset look unreadable.
bool readMetaFields(const std::filesystem::path& file, MetaFields& out)
{
	std::vector<uint8_t> meta;
	if (!readOneChunk(file, HAsset::CHUNK_META, meta))
		return false;   // includes a well-formed file with no META: nothing recorded

	size_t off = sizeof(uint16_t); // skip asset type
	if (!HAsset::Reader::readPOD(meta, off, out.id.hi))   return false;
	if (!HAsset::Reader::readPOD(meta, off, out.id.lo))   return false;
	if (!HAsset::Reader::readString(meta, off, out.name)) return false;
	if (!HAsset::Reader::readString(meta, off, out.path)) return false;
	HAsset::Reader::readString(meta, off, out.source);    // optional tail
	return true;
}
} // namespace

static HE::UUID existingUUID(const std::filesystem::path& file)
{
	MetaFields meta;
	if (!readMetaFields(file, meta))
		return HE::UUID{};
	return meta.id;
}

HE::UUID assetIdOf(const std::filesystem::path& assetFile) { return existingUUID(assetFile); }

std::string sourceFileOf(const std::filesystem::path& assetFile)
{
	MetaFields meta;
	if (!readMetaFields(assetFile, meta))
		return {};
	return meta.source;
}

bool readAssetChunk(const std::filesystem::path& assetFile, uint32_t chunkId,
                    std::vector<uint8_t>& payload)
{
	return readOneChunk(assetFile, chunkId, payload);
}

// ─── Texture colour space ────────────────────────────────────────────────────

bool suggestTextureSrgb(const std::filesystem::path& path)
{
	std::string ext = path.extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (ext == ".hdr")
		return false;   // radiance, stored linear by definition

	std::string stem = path.stem().string();
	std::transform(stem.begin(), stem.end(), stem.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	// Split into tokens on the usual separators. The hint is not always last:
	// "rock_normal_2k" carries it in the middle, "T_Rock_N" at the end, so every
	// token but the first is checked. The first is the subject, not a map type:
	// "normal_test.png" is a test image.
	std::vector<std::string> tokens;
	{
		std::string cur;
		for (char c : stem)
		{
			if (c == '_' || c == '-' || c == '.' || c == ' ')
			{
				if (!cur.empty()) tokens.push_back(cur);
				cur.clear();
			}
			else
				cur += c;
		}
		if (!cur.empty()) tokens.push_back(cur);
	}

	static constexpr std::string_view kDataTokens[] = {
		"n", "nrm", "nor", "norm", "normal", "normals", "normalmap",
		"orm", "arm", "rma", "mra", "rough", "roughness", "gloss", "glossiness",
		"metal", "metallic", "metalness", "ao", "occlusion",
		"height", "disp", "displacement", "bump", "mask", "opacity",
	};
	auto isDataToken = [](std::string_view t) {
		for (std::string_view d : kDataTokens)
			if (t == d) return true;
		return false;
	};
	for (size_t i = 1; i < tokens.size(); ++i)
		if (isDataToken(tokens[i]))
			return false;

	// Separator-less names ("BrickNormal", "wallRoughness"): only the long,
	// unambiguous words, and only as the END of the stem. "n" or "ao" as a
	// suffix would claim "Lion" and "Cacao".
	static constexpr std::string_view kDataSuffixes[] = {
		"normal", "normalmap", "roughness", "metallic", "metalness",
		"occlusion", "height", "displacement",
	};
	for (std::string_view s : kDataSuffixes)
		if (stem.size() > s.size() &&
		    std::string_view(stem).substr(stem.size() - s.size()) == s)
			return false;

	return true;
}

std::optional<bool> textureSrgbOf(const std::filesystem::path& assetFile)
{
	std::vector<uint8_t> txmi;
	if (!readOneChunk(assetFile, HAsset::CHUNK_TXMI, txmi))
		return std::nullopt;

	size_t   o = 0;
	uint32_t w = 0, h = 0, c = 0;
	if (!HAsset::readTextureHeader(txmi, o, w, h, c))
		return std::nullopt;
	// Cook tail: mipLevels (u32), format (u8), srgb (u8) — the same order
	// ContentManager reads it in. A chunk from before the tail has no answer.
	uint32_t mips = 0; uint8_t format = 0, srgb = 0;
	if (!HAsset::Reader::readPOD(txmi, o, mips) ||
	    !HAsset::Reader::readPOD(txmi, o, format) ||
	    !HAsset::Reader::readPOD(txmi, o, srgb))
		return std::nullopt;
	return srgb != 0;
}

bool setTextureSrgb(const std::filesystem::path& assetFile,
                    const std::filesystem::path& contentRoot,
                    bool                         srgb)
{
	std::error_code ec;
	const std::string rel =
		toAssetPath(std::filesystem::relative(assetFile, contentRoot, ec));
	if (ec || rel.empty() || rel.rfind("..", 0) == 0)
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: " + assetFile.string() + " is not inside " + contentRoot.string()).c_str());
		return false;
	}

	if (textureSrgbOf(assetFile) == srgb)
		return true;   // nothing to write, and no reason to touch the file's mtime

	// A full load and save rather than poking the one byte: a TXMI chunk from
	// before the cook tail has no byte to poke, and the save writes the current
	// layout. The save keeps everything the load read (UUID, name, recorded
	// source, pixels), the same round trip writeAsset() relies on.
	ContentManager cm(contentRoot.string());
	const TextureAsset* loaded = cm.getTexture(cm.loadAsset(rel));
	if (!loaded)
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: " + assetFile.string() + " is not a texture asset").c_str());
		return false;
	}
	TextureAsset copy = *loaded;
	copy.srgb = srgb;
	if (!cm.saveAsset(copy))
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: failed to write " + assetFile.string()).c_str());
		return false;
	}
	HE_LOG_INFO(Tool, "%s",
		("Importer: " + rel + " is now " + (srgb ? "sRGB (colour)" : "linear (data)")).c_str());
	return true;
}

bool writeAsset(RuntimeAsset& asset, const std::filesystem::path& contentRoot,
                const std::filesystem::path& sourceFile)
{
	const std::filesystem::path target = contentRoot / asset.path;

	std::error_code ec;
	std::filesystem::create_directories(target.parent_path(), ec);

	// Re-import: keep the identity the asset already has on disk.
	if (asset.id == HE::UUID{})
		asset.id = existingUUID(target);

	// …and a mesh's detail levels with it (HAsset::CHUNK_MLOD): an importer builds the
	// mesh without them, and a scene names them by UUID. A re-import that had levels
	// regenerates them right after this write (MeshImporter) and reuses these ids.
	if (asset.type == HE::AssetType::StaticMesh)
	{
		auto& mesh = static_cast<StaticMeshAsset&>(asset);
		std::vector<uint8_t> index, blobs;
		if (mesh.lods.empty() && readAssetChunk(target, HAsset::CHUNK_MLDI, index)
		    && readAssetChunk(target, HAsset::CHUNK_MLOD, blobs))
		{
			std::vector<StaticMeshAsset::Lod> lods;
			std::vector<std::vector<uint8_t>> levelBytes;
			if (HE::decodeMeshLodIndex(index, lods) && HE::decodeMeshLodBlobs(blobs, levelBytes)
			    && lods.size() == levelBytes.size())
			{
				mesh.lods     = std::move(lods);
				mesh.lodBlobs = std::move(levelBytes);
			}
		}
	}

	if (!sourceFile.empty())
	{
		// Absolute, and with any "../" collapsed: the asset compiler is handed
		// relative paths from a command line whose working directory nothing later
		// remembers, so storing them verbatim records a source that resolves to a
		// different file — or to none — the next time anyone reads it.
		std::error_code srcEc;
		std::filesystem::path abs = std::filesystem::weakly_canonical(sourceFile, srcEc);
		if (srcEc || abs.empty())
		{
			abs = std::filesystem::absolute(sourceFile, srcEc);
			if (srcEc) abs = sourceFile;
		}
		asset.sourcePath = abs.generic_string();
	}
	else if (asset.sourcePath.empty())
	{
		// A rewrite with no source of its own must not erase the one already on
		// disk — sidecar writes (a mesh's generated material, an animation clip)
		// go through here too, and they would otherwise blank out the provenance
		// of an asset the user had imported directly.
		asset.sourcePath = sourceFileOf(target);
	}

	// The save of a fresh ContentManager(contentRoot), without building one: its
	// constructor rasterises the editor icons and generates their shaders first, and
	// this runs once per asset an import writes (TLS-101, see AssetFile.h).
	if (!HE::saveAssetFile(asset, contentRoot.string()))
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: failed to write " + target.string()).c_str());
		return false;
	}
	return true;
}

// ─── Shared glTF geometry path ───────────────────────────────────────────────

GltfPrimitiveAttributes appendPrimitive(const cgltf_primitive& prim,
                                        const glm::mat4&       world,
                                        float                  uniformScale,
                                        MeshVertexStreams      out,
                                        std::vector<uint32_t>& indices,
                                        int                    uvSet)
{
	if (prim.type != cgltf_primitive_type_triangles)
		return {};

	GltfPrimitiveAttributes attrs;
	const cgltf_accessor*   uv0 = nullptr;   // fallback when the wanted set is absent
	for (cgltf_size i = 0; i < prim.attributes_count; ++i)
	{
		const cgltf_attribute& attr = prim.attributes[i];
		switch (attr.type)
		{
		case cgltf_attribute_type_position: attrs.position = attr.data; break;
		case cgltf_attribute_type_normal:   attrs.normal   = attr.data; break;
		case cgltf_attribute_type_texcoord:
			if (attr.index == uvSet) { attrs.uv = attr.data; attrs.uvSet = uvSet; }
			if (attr.index == 0)     uv0 = attr.data;
			break;
		case cgltf_attribute_type_joints:   if (attr.index == 0) attrs.joints  = attr.data; break;
		case cgltf_attribute_type_weights:  if (attr.index == 0) attrs.weights = attr.data; break;
		default: break;
		}
	}
	// The material asks for a set this primitive does not carry. TEXCOORD_0 is the
	// only sane fallback — leaving the UVs at (0,0) would collapse the whole
	// primitive onto one texel — and the returned uvSet tells the caller to say so.
	if (!attrs.uv && uv0) { attrs.uv = uv0; attrs.uvSet = 0; }
	if (!attrs.position)
		return {};

	const uint32_t  baseVertex = static_cast<uint32_t>(out.positions.size() / 3);
	const glm::mat3 normalMat  = glm::transpose(glm::inverse(glm::mat3(world)));

	for (cgltf_size v = 0; v < attrs.position->count; ++v)
	{
		float p[3] = {};
		cgltf_accessor_read_float(attrs.position, v, p, 3);
		glm::vec3 wp = glm::vec3(world * glm::vec4(p[0], p[1], p[2], 1.0f)) * uniformScale;
		out.positions.insert(out.positions.end(), { wp.x, wp.y, wp.z });

		if (attrs.normal && v < attrs.normal->count)
		{
			float n[3] = {};
			cgltf_accessor_read_float(attrs.normal, v, n, 3);
			glm::vec3 wn = glm::normalize(normalMat * glm::vec3(n[0], n[1], n[2]));
			out.normals.insert(out.normals.end(), { wn.x, wn.y, wn.z });
		}
		else
			out.normals.insert(out.normals.end(), { 0.0f, 0.0f, 0.0f });

		if (attrs.uv && v < attrs.uv->count)
		{
			float uv[2] = {};
			cgltf_accessor_read_float(attrs.uv, v, uv, 2);
			// glTF puts the UV origin at the TOP-left; the engine is GL-style
			// BOTTOM-left (TextureImporter flips images on import, the Metal
			// backend flips V at sample time to match). Taking glTF's V verbatim
			// rendered every imported mesh's texture vertically mirrored.
			out.uvs.insert(out.uvs.end(), { uv[0], 1.0f - uv[1] });
		}
		else
			out.uvs.insert(out.uvs.end(), { 0.0f, 0.0f });
	}

	if (prim.indices)
	{
		for (cgltf_size i = 0; i < prim.indices->count; ++i)
			indices.push_back(baseVertex
				+ static_cast<uint32_t>(cgltf_accessor_read_index(prim.indices, i)));
	}
	else
	{
		for (cgltf_size i = 0; i < attrs.position->count; ++i)
			indices.push_back(baseVertex + static_cast<uint32_t>(i));
	}

	return attrs;
}

void appendSkinning(const GltfPrimitiveAttributes& attrs,
                    std::vector<uint32_t>&         boneIDs,
                    std::vector<float>&            boneWeights)
{
	if (!attrs.position)
		return;

	for (cgltf_size v = 0; v < attrs.position->count; ++v)
	{
		// Skinning: 4 joints + 4 weights per vertex
		uint32_t jids[4] = {};
		float    wts[4]  = { 1.0f, 0.0f, 0.0f, 0.0f };
		if (attrs.joints && v < attrs.joints->count)
		{
			float jf[4] = {};
			cgltf_accessor_read_float(attrs.joints, v, jf, 4);
			for (int k = 0; k < 4; ++k)
				jids[k] = static_cast<uint32_t>(jf[k]);
		}
		if (attrs.weights && v < attrs.weights->count)
			cgltf_accessor_read_float(attrs.weights, v, wts, 4);

		boneIDs.insert(boneIDs.end(), { jids[0], jids[1], jids[2], jids[3] });
		boneWeights.insert(boneWeights.end(), { wts[0], wts[1], wts[2], wts[3] });
	}
}

// ─── Material sections ───────────────────────────────────────────────────────

const cgltf_material* gltfPrimaryMaterial(const cgltf_data* data)
{
	if (!data) return nullptr;
	for (cgltf_size n = 0; n < data->nodes_count; ++n)
	{
		const cgltf_node& node = data->nodes[n];
		if (!node.mesh) continue;
		for (cgltf_size p = 0; p < node.mesh->primitives_count; ++p)
			if (node.mesh->primitives[p].material)
				return node.mesh->primitives[p].material;
	}
	for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
		for (cgltf_size p = 0; p < data->meshes[mi].primitives_count; ++p)
			if (data->meshes[mi].primitives[p].material)
				return data->meshes[mi].primitives[p].material;
	// Primitives without a material still get the file's first material bound
	// rather than nothing: a glTF that declares materials but leaves a primitive
	// unassigned would otherwise import a mesh with no material reference at all,
	// which blanks the MREF every scene resolves through.
	return data->materials_count > 0 ? &data->materials[0] : nullptr;
}

std::vector<MeshSection> buildMeshSections(const cgltf_data*                  data,
                                           const std::vector<BakedPrimitive>& baked,
                                           const cgltf_material*              primary,
                                           const std::vector<std::string>&    materialPaths,
                                           std::vector<uint32_t>&             indices)
{
	// Material pointers become indices into data->materials; null stays "none".
	const auto indexOf = [data](const cgltf_material* m) -> int {
		if (!m || !data || !data->materials) return BakedRange::kNoMaterial;
		return static_cast<int>(m - data->materials);
	};
	std::vector<BakedRange> ranges;
	ranges.reserve(baked.size());
	for (const BakedPrimitive& b : baked)
		ranges.push_back({ b.indexStart, b.indexCount, indexOf(b.material) });
	return buildMeshSections(ranges, indexOf(primary), materialPaths, indices);
}

std::vector<MeshSection> buildMeshSections(const std::vector<BakedRange>&  baked,
                                           int                             primaryIndex,
                                           const std::vector<std::string>& materialPaths,
                                           std::vector<uint32_t>&          indices)
{
	// One group per distinct material, in order of first appearance; the
	// primitives of a group keep their bake order inside it.
	struct Group
	{
		int                 material = BakedRange::kNoMaterial;
		std::vector<size_t> prims;   // indices into `baked`
	};
	std::vector<Group> groups;
	for (size_t i = 0; i < baked.size(); ++i)
	{
		if (static_cast<size_t>(baked[i].indexStart) + baked[i].indexCount > indices.size())
			return {};   // a record that does not describe this buffer — see below
		const int key = baked[i].materialIndex != BakedRange::kNoMaterial
			? baked[i].materialIndex : primaryIndex;
		auto it = std::find_if(groups.begin(), groups.end(),
		                       [key](const Group& g) { return g.material == key; });
		if (it == groups.end()) { groups.push_back({ key, {} }); it = groups.end() - 1; }
		it->prims.push_back(i);
	}

	// Regroup the index buffer so each section is one contiguous run. The
	// single-group case (every mesh imported before sections existed) copies the
	// ranges back in their original order — the buffer comes out unchanged.
	std::vector<uint32_t> regrouped;
	regrouped.reserve(indices.size());
	std::vector<MeshSection> sections;
	sections.reserve(groups.size());
	for (const Group& g : groups)
	{
		MeshSection s;
		s.indexOffset = static_cast<uint32_t>(regrouped.size());
		for (size_t pi : g.prims)
		{
			const BakedRange& b = baked[pi];
			regrouped.insert(regrouped.end(),
			                 indices.begin() + b.indexStart,
			                 indices.begin() + b.indexStart + b.indexCount);
		}
		s.indexCount = static_cast<uint32_t>(regrouped.size()) - s.indexOffset;
		if (g.material >= 0 && static_cast<size_t>(g.material) < materialPaths.size())
			s.materialPath = materialPaths[static_cast<size_t>(g.material)];
		sections.push_back(std::move(s));
	}
	// Every index the bake produced is accounted for by exactly one primitive
	// range — nothing else ever writes the buffer between the two. Should a
	// caller ever break that, no table at all (the mesh saves and loads as one
	// section) beats a table whose ranges point at a buffer it does not describe.
	if (regrouped.size() != indices.size())
		return {};
	indices = std::move(regrouped);
	return sections;
}

// ─── Source routing ──────────────────────────────────────────────────────────

namespace
{
enum class SourceKind { None, Mesh, Texture, Audio, Material, Font, StringTable };

// The mesh formats Assimp reads. Listed only when Assimp is compiled in — the
// pattern is what the Import Asset dialog offers, and offering .fbx in a build
// that then fails every .fbx is worse than not offering it. The same three
// extensions are spelled out once more in importBlockedReason(), which has to
// know them precisely in the build that does NOT have them (four now: .blend
// came with the Blender importer).
#ifdef HE_HAVE_ASSIMP
constexpr const char* kMeshPattern = "gltf;glb;fbx;obj;dae;blend";
#else
constexpr const char* kMeshPattern = "gltf;glb";
#endif

// One row per SourceFamily, in enum order: the dialog label, the extensions,
// and the importer they route to. The audio row mirrors
// AudioImporter::isSupportedSource (test_assimpimport pins the two together);
// texture and font rows are the lists their importers read.
struct SourceFamilyRow
{
	const char* label;
	const char* pattern;
	SourceKind  kind;
};
constexpr SourceFamilyRow kSourceFamilies[] = {
	{ "3D Models", kMeshPattern,               SourceKind::Mesh     },
	{ "Textures",  "png;jpg;jpeg;tga;bmp;hdr", SourceKind::Texture  },
	{ "Audio",     "wav;ogg;mp3;flac",          SourceKind::Audio    },
	{ "Materials", "hmat",                     SourceKind::Material },
	{ "Fonts",     "ttf;otf",                  SourceKind::Font     },
	{ "String Tables", "csv",                  SourceKind::StringTable },
};
static_assert(sizeof(kSourceFamilies) / sizeof(kSourceFamilies[0])
              == static_cast<size_t>(SourceFamily::Count),
              "one row per SourceFamily, in enum order");

// `sourcePath`'s extension lower-cased and without its dot — the form the
// patterns use. "" for a path without one.
std::string patternExtensionOf(const std::filesystem::path& sourcePath)
{
	std::string ext = sourcePath.extension().string();
	if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
	std::transform(ext.begin(), ext.end(), ext.begin(),
	               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return ext;
}

// Whether `ext` (dotless, lower-case) is one of the ';'-separated entries of
// `pattern`. A whole-token compare: "tga" must not match inside "gltf".
bool patternHasExtension(const char* pattern, const std::string& ext)
{
	if (ext.empty()) return false;
	std::string_view rest(pattern);
	while (!rest.empty())
	{
		const size_t           semi  = rest.find(';');
		const std::string_view token = rest.substr(0, semi);
		if (token == ext) return true;
		if (semi == std::string_view::npos) break;
		rest.remove_prefix(semi + 1);
	}
	return false;
}

SourceKind classifySource(const std::filesystem::path& sourcePath)
{
	const std::string ext = patternExtensionOf(sourcePath);
	for (const SourceFamilyRow& row : kSourceFamilies)
		if (patternHasExtension(row.pattern, ext))
			return row.kind;
	return SourceKind::None;
}

const SourceFamilyRow& familyRow(SourceFamily family)
{
	const size_t i = static_cast<size_t>(family);
	return kSourceFamilies[i < static_cast<size_t>(SourceFamily::Count) ? i : 0];
}
} // namespace

bool isImportableSource(const std::filesystem::path& sourcePath)
{
	return classifySource(sourcePath) != SourceKind::None;
}

bool isTextureSource(const std::filesystem::path& sourcePath)
{
	return classifySource(sourcePath) == SourceKind::Texture;
}

const char* sourceFamilyLabel(SourceFamily family)   { return familyRow(family).label; }
const char* sourceFamilyPattern(SourceFamily family) { return familyRow(family).pattern; }

const char* allSourcesPattern()
{
	// Joined once and kept: the dialog holds the pointer across its own lifetime.
	static const std::string joined = []
	{
		std::string all;
		for (const SourceFamilyRow& row : kSourceFamilies)
		{
			if (!all.empty()) all += ';';
			all += row.pattern;
		}
		return all;
	}();
	return joined.c_str();
}

const char* importBlockedReason(const std::filesystem::path& sourcePath)
{
	const std::string ext = patternExtensionOf(sourcePath);
#ifndef HE_HAVE_ASSIMP
	if (ext == "fbx" || ext == "obj" || ext == "dae" || ext == "blend")
		return "FBX, OBJ, COLLADA and Blender files need Assimp, which this build of the "
		       "editor was made without (HE_ENABLE_ASSIMP=OFF). Export the model as "
		       "glTF/GLB, or rebuild with Assimp.";
#else
	(void)ext;
#endif
	return "";
}

namespace
{
	std::atomic<bool> s_autoLodOnImport{ false };
}
bool autoLodOnImport() { return s_autoLodOnImport.load(std::memory_order_relaxed); }
void setAutoLodOnImport(bool on) { s_autoLodOnImport.store(on, std::memory_order_relaxed); }

bool importSource(const std::filesystem::path& sourcePath,
                  const std::filesystem::path& contentRoot,
                  const std::filesystem::path& relativeOutputDir,
                  const OutputTargets&         outputs,
                  const ImportOptions&         options)
{
	// The project's files are being read by an export (ProjectWriteGate.h).
	if (HE::ProjectWriteGate::refuse("import a file")) return false;

	switch (classifySource(sourcePath))
	{
	case SourceKind::Mesh:
		if (gltfHasSkin(sourcePath))
		{
			// Rigged source: MeshImporter drops the skeleton and the JOINTS_0 /
			// WEIGHTS_0 attributes and registers bind-pose geometry as a StaticMesh,
			// so the mesh could never afterwards be picked as a SkeletalMesh.
			if (!SkeletalMeshImporter::import(sourcePath, contentRoot, relativeOutputDir,
			                                  SkeletalMeshImporter::ImportSettings{}, outputs))
				return false;
			// The animations usually live in the same glTF and become their own
			// assets (referenced by the AnimatorStateMachine). They are NOT sidecars
			// of the mesh: nothing on the mesh names them, so a re-import cannot
			// redirect them the way it redirects the material — see reimport().
			AnimationClipImporter::importAndWrite(sourcePath, contentRoot, relativeOutputDir);
			return true;
		}
	{
		MeshImporter::ImportSettings settings;
		settings.generateLods = options.generateLods.value_or(autoLodOnImport());
		settings.lodRatios    = options.lodRatios;
		settings.lodFoliage   = options.lodFoliage;
		return MeshImporter::import(sourcePath, contentRoot, relativeOutputDir,
		                            settings, outputs)                           != nullptr;
	}
	case SourceKind::Texture:
	{
		TextureImporter::ImportSettings settings;
		settings.srgb = options.textureSrgb.value_or(suggestTextureSrgb(sourcePath));
		return TextureImporter::import(sourcePath, contentRoot, relativeOutputDir,
		                               settings, outputs)                         != nullptr;
	}
	case SourceKind::Audio:
		return AudioImporter::import(sourcePath, contentRoot, relativeOutputDir,
		                             AudioImporter::ImportSettings{}, outputs)    != nullptr;
	case SourceKind::Material:
		return MaterialImporter::import(sourcePath, contentRoot, relativeOutputDir,
		                                outputs)                                  != nullptr;
	case SourceKind::Font:
		// 0 = "whatever FontImporter bakes at by default" — spelling the number out
		// here is how the two would drift apart.
		return FontImporter::import(sourcePath, contentRoot, relativeOutputDir,
		                            /*bakeSize=*/0, outputs)                      != nullptr;
	case SourceKind::StringTable:
		return StringTableImporter::import(sourcePath, contentRoot, relativeOutputDir,
		                                   outputs)                               != nullptr;
	case SourceKind::None:
		HE_LOG_ERROR(Tool, "%s",
			("Importer: no importer for " + sourcePath.string()).c_str());
		return false;
	}
	return false;
}

bool reimport(const std::filesystem::path& assetFile,
              const std::filesystem::path& contentRoot)
{
	if (HE::ProjectWriteGate::refuse("reimport an asset")) return false;

	const std::string source = sourceFileOf(assetFile);
	if (source.empty())
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: " + assetFile.string() + " records no import source").c_str());
		return false;
	}

	std::error_code ec;
	if (!std::filesystem::is_regular_file(source, ec) || ec)
	{
		// The usual cause is a project opened on a different machine: the recorded
		// path is absolute and points into someone else's DCC folder. Saying so
		// beats silently importing nothing.
		HE_LOG_ERROR(Tool, "%s",
			("Importer: source file is gone: " + source).c_str());
		return false;
	}

	// The re-import writes back into the folder the asset lives in TODAY. Deriving
	// it from the source instead would recreate the asset wherever the source
	// happens to sit — a second copy with a second UUID, while every scene keeps
	// pointing at the first.
	std::filesystem::path relDir =
		std::filesystem::relative(assetFile.parent_path(), contentRoot, ec);
	if (ec)
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: cannot place " + assetFile.string() + " relative to " +
			 contentRoot.string() + ": " + ec.message()).c_str());
		return false;
	}
	if (relDir == ".") relDir.clear();
	// An asset outside the content root yields a "../.."-shaped relative path, and
	// following it would write the re-imported asset outside the project entirely.
	if (!relDir.empty() && *relDir.begin() == "..")
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: " + assetFile.string() + " is not inside " + contentRoot.string()).c_str());
		return false;
	}

	// The folder alone is not enough. Every importer names its output after the
	// SOURCE stem, so re-importing an asset the user renamed after importing it
	// (rock_v1.hasset → Rock.hasset) wrote a brand-new rock_v1.hasset with a new
	// uuid beside it and left Rock.hasset — the file every scene references —
	// untouched, while still reporting success. The asset that was clicked is the
	// one that has to be written, so its own path is handed down.
	OutputTargets outputs;
	outputs.asset = toAssetPath(std::filesystem::relative(assetFile, contentRoot, ec));
	if (ec || outputs.asset.empty())
	{
		HE_LOG_ERROR(Tool, "%s",
			("Importer: cannot place " + assetFile.string() + " relative to " +
			 contentRoot.string()).c_str());
		return false;
	}

	// The same trap one level down: a mesh import also writes a material and a
	// base-colour texture named after the source. Both are read back OFF the mesh
	// (MREF → MTRL, kept current by the rename retarget) instead of re-derived, so
	// a renamed sidecar is overwritten in place rather than duplicated. An empty
	// list is not a failure — it means this asset has no sidecars yet, e.g. a glTF
	// that has only NOW gained a base-colour texture, and those outputs are
	// legitimately new files under source-derived names.
	const std::vector<std::string> sidecars = meshSidecarAssets(assetFile, contentRoot);
	if (sidecars.size() > 0) outputs.material = sidecars[0];
	if (sidecars.size() > 1) outputs.texture  = sidecars[1];

	// A rigged glTF also produces its animation clips. Those are NOT sidecars —
	// no chunk on the mesh names them, and the clips record no source of their
	// own — so there is nothing to redirect them by, and a clip the user renamed
	// comes back under its old name as a second asset. That case cannot be told
	// apart from the legitimate one (the artist added an animation to the glTF),
	// so it is reported rather than refused: failing here would make Reimport
	// unusable for the ordinary "the source grew" workflow.
	std::vector<std::string> clipsBefore;
	if (classifySource(source) == SourceKind::Mesh && gltfHasSkin(source))
		for (const std::string& rel : AnimationClipImporter::outputPaths(source, relDir))
			if (std::filesystem::exists(contentRoot / rel, ec))
				clipsBefore.push_back(rel);

	// Re-importing a static mesh whose source has since been rigged rewrites it as
	// a SkeletalMesh in place, under the same file and the same uuid. That is the
	// intended outcome — the alternative is a second asset again — but it does
	// change what every reference to it resolves to.
	// A texture keeps the colour space it has: running it through importSource
	// bare would re-guess it from the name, and a texture the user set by hand
	// (or one a glTF import flagged, whose name says nothing) would flip back
	// with every reimport. Only a texture from before the flag has none to keep.
	ImportOptions options;
	if (classifySource(source) == SourceKind::Texture)
		options.textureSrgb = textureSrgbOf(assetFile);
	// A mesh that has an Auto-LOD chain keeps one: the levels are derived from LOD0,
	// so a changed source leaves them describing the old geometry. How many it had is
	// all the file records (the ratios are not stored), so the default run is cut — or,
	// for a chain longer than the default 3, regenerated on the same curve — to that
	// count. Neither is the foliage flag, so a chain made in foliage mode comes back
	// as a plain one — the file has nowhere to say which it was; re-run the dialog on
	// LOD0 to get it back. The MeshImporter drops the old levels the shorter run no
	// longer rewrites, so the chain never mixes old and new geometry.
	if (classifySource(source) == SourceKind::Mesh)
	{
		const size_t levels = AutoLod::levelCount(contentRoot, outputs.asset);
		if (levels > 0)
		{
			options.generateLods = true;
			if (levels <= options.lodRatios.size())
				options.lodRatios.resize(levels);
			else
				// Same step/floor (0.5 / 0.1) the default 3-entry lodRatios comes from
				// (AutoLodDialog::Options' own defaults) — a chain longer than that is
				// regenerated on it instead of being silently capped to 3, which used to
				// drop LOD4+ as stale even though the old chain was still live.
				options.lodRatios = AutoLod::ratiosFor(static_cast<int>(levels), 0.5f, 0.1f);
		}
	}

	if (!importSource(source, contentRoot, relDir, outputs, options))
		return false;

	if (classifySource(source) == SourceKind::Mesh && gltfHasSkin(source))
	{
		for (const std::string& rel : AnimationClipImporter::outputPaths(source, relDir))
		{
			if (std::find(clipsBefore.begin(), clipsBefore.end(), rel) != clipsBefore.end())
				continue;
			if (!std::filesystem::exists(contentRoot / rel, ec))
				continue;
			HE_LOG_WARN(Tool, "%s",
				("Importer: reimport of " + assetFile.filename().string()
				 + " created a new animation clip " + rel
				 + " — if you renamed that clip, the renamed one is now stale").c_str());
		}
	}
	return true;
}

// ─── Re-import bookkeeping ───────────────────────────────────────────────────

std::vector<std::string> meshSidecarAssets(const std::filesystem::path& meshAsset,
                                           const std::filesystem::path& contentRoot)
{
	std::vector<std::string> out;

	// Streamed, not HAsset::Reader::open: the up-to-date probe runs this once per
	// source file on every asset-compiler pass, and Reader::open materialises every
	// payload — the whole vertex and index buffer of each mesh, to read one string
	// (TLS-102). readOneChunk seeks past everything but the chunk asked for.
	std::vector<uint8_t> mref;
	// Only the two mesh asset types carry MREF, so every other asset type leaves
	// here with an empty list. Deliberately MREF only, not the section table:
	// reimport() reads this list POSITIONALLY (material first, then its base-colour
	// texture), so the other sections' materials cannot be spliced in here without
	// shifting the texture redirect onto a material. They are named after their
	// glTF material, which is stable across re-imports, so they need no redirect;
	// what they lack is the up-to-date probe below noticing when one is deleted.
	if (!readOneChunk(meshAsset, HAsset::CHUNK_MREF, mref))
		return out;

	std::string materialPath;
	size_t      off = 0;
	if (!HAsset::Reader::readString(mref, off, materialPath) || materialPath.empty())
		return out;
	out.push_back(materialPath);

	// …and the textures that material references, written by the same import.
	std::vector<uint8_t> mtrl;
	if (!readOneChunk(contentRoot / materialPath, HAsset::CHUNK_MTRL, mtrl))
		return out;  // gone — the caller already sees the missing material

	std::string              shaderPath;    // read past it: never a file on disk
	std::vector<std::string> texturePaths;
	size_t                   moff = 0;
	if (!HAsset::Reader::readString(mtrl, moff, shaderPath)) return out;
	if (!HAsset::Reader::readVec(mtrl, moff, texturePaths))  return out;
	const auto add = [&out](const std::string& tex)
	{
		if (!tex.empty() && std::find(out.begin(), out.end(), tex) == out.end())
			out.push_back(tex);
	};
	for (const std::string& tex : texturePaths)
		add(tex);
	// …and the NODE-GRAPH textures, which is where an imported PBR material keeps its
	// normal / ORM / emissive maps — texturePaths above holds only the legacy heTex0
	// slot (the base colour). Without them, importOutputsUpToDate calls a mesh current
	// after its normal map was deleted, and the asset compiler never regenerates it.
	//
	// Reading them means walking the MTRL tail up to that field, so the offsets below
	// MIRROR ContentManager's Material branch (both the reader and buildMaterialChunk).
	// A field inserted there before graphTexturePaths has to be inserted here too — a
	// mismatch makes this read a different field, which the bounds-checked readers
	// answer with an empty list rather than a crash: sidecars silently stop being
	// tracked. Everything up to graphTexturePaths is skipped, not interpreted.
	float    skipF = 0.0f;
	uint32_t paramFloats = 0;
	std::string skipS;
	for (int k = 0; k < 6; ++k)                                      // baseColor rgb, metallic, roughness, opacity
		if (!HAsset::Reader::readPOD(mtrl, moff, skipF)) return out;
	if (!HAsset::Reader::readString(mtrl, moff, skipS)) return out;  // customShaderFragGlsl
	if (!HAsset::Reader::readString(mtrl, moff, skipS)) return out;  // nodeGraphJson
	if (!HAsset::Reader::readPOD(mtrl, moff, paramFloats)) return out;
	// Same bound ContentManager applies — a corrupt count must not walk the offset
	// past the buffer (the readers would then simply stop, but the cap keeps the
	// two sides reading the same bytes).
	if (paramFloats > 16 * 4) return out;
	for (uint32_t i = 0; i < paramFloats; ++i)
		if (!HAsset::Reader::readPOD(mtrl, moff, skipF)) return out;
	std::vector<std::string> graphTextures;
	if (!HAsset::Reader::readVec(mtrl, moff, graphTextures)) return out;
	for (const std::string& tex : graphTextures)
		add(tex);

	return out;
}

bool importOutputsUpToDate(const std::filesystem::path&    source,
                           const std::filesystem::path&    contentRoot,
                           const std::filesystem::path&    primaryOutput,
                           const std::vector<std::string>& extraOutputs)
{
	std::error_code ec;
	const auto srcTime = std::filesystem::last_write_time(source, ec);
	if (ec) return false;

	const auto current = [&srcTime](const std::filesystem::path& output)
	{
		std::error_code e;
		const auto outTime = std::filesystem::last_write_time(output, e);
		return !e && outTime >= srcTime;
	};

	if (!current(primaryOutput))
		return false;
	for (const std::string& rel : meshSidecarAssets(primaryOutput, contentRoot))
		if (!current(contentRoot / rel))
			return false;
	for (const std::string& rel : extraOutputs)
		if (!current(contentRoot / rel))
			return false;
	return true;
}

} // namespace Importer
