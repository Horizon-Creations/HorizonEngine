#include "ContentManager/ContentManager.h"
#include "ContentManager/ClusterMesh.h"
#include "ContentManager/AssetFile.h"
#include <Platform/ProjectWriteGate.h>
#include <Platform/BuildProfile.h>   // HE_FEATURE_ENV_OVERRIDES: HE_ENGINE_CONTENT_EDITABLE
#include <cstdint>
#include "MaterialGraph/MaterialGraph.h" // instance sync: switch-permutation regenerate
#include "MaterialGraph/AutoLandscapeMaterial.h" // the three auto landscape array paths
#include "Trails/TrailClipmap.h"           // the runtime trail texture answers its own path in loadAsset
#include "Renderer/UIFont.h"           // uiRasterizeIcon: the editor icon textures
#include "ContentManager/HAsset.h"
#include "ContentManager/GpuArrayCook.h"     // editor: texture arrays cooked for the GPU on load
#include "ContentManager/AssetRefRetarget.h" // move/rename: carry path references over
#include "Sequence/SequenceJson.h"        // CHUNK_SEQU <-> SequenceAsset
#include "LandscapeFoliage/LandscapeFoliageLayerJson.h" // CHUNK_LFOL <-> LandscapeFoliageLayerAsset
#include "Hpak/HpakReader.h"

namespace
{
// A graph texture that is made at runtime and changes (the landscape's trail clipmap, kTrailTexturePath) must reach the
// renderers by ID: they cache a path-referenced texture under its path, and IRenderer::InvalidateTexture only drops
// id-keyed entries, so a texture bound by path would stay at its first upload. Every material that lists it gets
// its fixed id next to the path (`graphTextureIds` is parallel to `graphTexturePaths`; a baked pak already carries ids
// and is left alone), and the texture is made right away so the first request finds it.
void bindRuntimeTextureIds(ContentManager& cm, MaterialAsset& m)
{
    for (size_t i = 0; i < m.graphTexturePaths.size(); ++i)
        if (m.graphTexturePaths[i] == HE::kTrailTexturePath)
        {
            if (m.graphTextureIds.size() < m.graphTexturePaths.size()) m.graphTextureIds.resize(m.graphTexturePaths.size());
            m.graphTextureIds[i] = HE::kTrailTextureId;
            HE::TrailClipmap::ensureTexture(cm);
        }
}
} // namespace

#include "Hpak/ProjectExporter.h"        // sceneUuidForPath + the reserved pak entry names
#include "JobSystem/JobSystem.h"
#include "Diagnostics/Logger.h"
#include "Diagnostics/Profiler.h"
#include "Diagnostics/GlobalState.h" // engineContentCacheDir() — the third "Engine/" resolution tier
#include <nlohmann/json.hpp>             // parse the pak's __asset_index__ / __asset_types__
#include <Types/TypeRegistry.h>          // struct/enum defs mirror into the registry on load
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <type_traits>
#include <optional>
#include <unordered_set>

// ─── Internal helpers ─────────────────────────────────────────────────────────

// A mesh without texture coordinates (the built-in cube, or imported geometry that
// carried none) leaves vUV = (0,0) at every vertex — which collapses UV-space material
// nodes (Noise/FBM/Checker/TextureSample) and any texturing to a single point (e.g. noise
// renders solid black). Generate box-projection UVs from position + normal so such meshes
// still look right: each vertex projects onto the plane of its dominant normal axis
// (triplanar-style), giving every cube face a clean unwrap. No-op when UVs already match.
static void ensureMeshUVs(StaticMeshAsset& m)
{
    const size_t vcount = m.vertices.size() / 3;
    if (vcount == 0 || m.uvs.size() == vcount * 2) return;

    m.uvs.assign(vcount * 2, 0.0f);
    const bool haveN = m.normals.size() == vcount * 3;
    for (size_t i = 0; i < vcount; ++i)
    {
        const float px = m.vertices[i * 3 + 0];
        const float py = m.vertices[i * 3 + 1];
        const float pz = m.vertices[i * 3 + 2];
        float ax = 0.0f, ay = 0.0f, az = 1.0f; // default to Z-projection when no normals
        if (haveN)
        {
            ax = std::fabs(m.normals[i * 3 + 0]);
            ay = std::fabs(m.normals[i * 3 + 1]);
            az = std::fabs(m.normals[i * 3 + 2]);
        }
        float u, v;
        if (ax >= ay && ax >= az)      { u = pz; v = py; } // X-facing face
        else if (ay >= ax && ay >= az) { u = px; v = pz; } // Y-facing face
        else                           { u = px; v = py; } // Z-facing face
        // Unit primitives span [-0.5, 0.5] → map to [0, 1]; larger meshes just tile.
        m.uvs[i * 2 + 0] = u + 0.5f;
        m.uvs[i * 2 + 1] = v + 0.5f;
    }
}

// META layout: uint16 type, uint64 id.hi, uint64 id.lo, string name, string path,
// and — appended, optional — string sourcePath.
//
// The import source lives in META rather than in a chunk of its own because it is
// the same KIND of fact as name and path: what this asset is, not what it points
// at. That distinction is already load-bearing elsewhere —
// AssetRefScan::hassetHoldsRef skips META wholesale ("the asset's OWN name and
// path") so that a query for a folder does not report every asset inside it as a
// referrer of itself. A source like /Users/me/Art/Meshes/rock.fbx sitting in any
// OTHER chunk would be scanned as reference text, and a "who still uses
// Meshes/?" delete query would substring-match it and name an innocent asset.
//
// Appending is safe for the four readers outside this function that parse META by
// hand (Importer::existingUUID, AssetRefScan::assetUuidOfFile,
// HpakWriter::metaFromHasset, EngineContentPublish::readAssetUuid): every one of
// them reads a prefix and stops. Nothing rebuilds META from parsed fields — the
// move/rename rewrite (AssetRefRetarget::retargetBlob) copies each chunk through
// whole — so the tail survives the operations that touch an asset in place.
//
// One place drops it ON PURPOSE: the packer (HpakWriter's stripImportSourceForPack)
// blanks sourcePath in every packed asset. It is an absolute path on the author's
// machine, it means nothing on a player's, and shipping it hands out their user
// name and directory layout. Only editor Reimport ever reads the field, so a
// packed asset that carries an empty one loses nothing.
static std::vector<uint8_t> buildMetaChunk(const RuntimeAsset& a)
{
    std::vector<uint8_t> buf;
    HAsset::Writer::appendPOD(buf, static_cast<uint16_t>(a.type));
    HAsset::Writer::appendPOD(buf, a.id.hi);
    HAsset::Writer::appendPOD(buf, a.id.lo);
    HAsset::Writer::appendString(buf, a.name);
    HAsset::Writer::appendString(buf, a.path);
    HAsset::Writer::appendString(buf, a.sourcePath);
    return buf;
}

// fileVersion: v1 META has no UUID — idOut stays invalid and the caller
// must generate (and ideally persist) a fresh one.
//
// sourceOut is an append-only TAIL, not a new format version: every asset written
// before it existed simply runs out of bytes there, and the bounds-checked
// readString leaves the string empty instead of failing the whole parse. Treating
// a missing tail as a parse failure would make every pre-existing .hasset in
// every project unloadable. Same idiom the MTRL chunk has used for its own
// growing tail.
static bool readMetaChunk(const HAsset::Reader::Chunk& c, uint16_t fileVersion,
                          HE::UUID& idOut, std::string& nameOut, std::string& pathOut,
                          std::string* sourceOut = nullptr)
{
    size_t off = sizeof(uint16_t); // type already known from file header
    if (fileVersion >= 2)
    {
        if (!HAsset::Reader::readPOD(c.data, off, idOut.hi)) return false;
        if (!HAsset::Reader::readPOD(c.data, off, idOut.lo)) return false;
    }
    if (!HAsset::Reader::readString(c.data, off, nameOut)) return false;
    if (!HAsset::Reader::readString(c.data, off, pathOut)) return false;
    if (sourceOut && !HAsset::Reader::readString(c.data, off, *sourceOut))
        sourceOut->clear();
    return true;
}

// The material sections of a loaded static or skeletal mesh. A file without an
// MSEC chunk is every mesh written before sections existed — it comes back as
// exactly ONE section over the whole index buffer, with the MREF/MRFU material,
// so it draws as it always did. A table that does not cover the index buffer
// (truncated chunk, a hand-edited file, a future bug) gets the same treatment
// with a warning instead of a per-section draw that reads past the buffer.
template<typename Mesh>
static void readMeshSections(const HAsset::Reader& reader, Mesh& a, const std::string& relativePath)
{
	const auto* c = reader.findChunk(HAsset::CHUNK_MSEC);
	if (c)
	{
		if (HE::decodeMeshSections(c->data, a.sections)
		    && HE::meshSectionsCover(a.sections, a.indices.size()))
			return;
		HE_LOG_WARN(Asset, "ContentManager: '%s' carries a section table that does not cover its "
			"%zu indices — drawing it as one section", relativePath.c_str(), a.indices.size());
	}
	a.sections.clear();
	MeshSection whole;
	whole.indexOffset  = 0;
	whole.indexCount   = static_cast<uint32_t>(a.indices.size());
	whole.materialPath = a.materialPath;
	whole.materialId   = a.materialId;
	a.sections.push_back(std::move(whole));
}

// The geometry, material and bake chunks of a static mesh — shared by the mesh
// itself and by each detail level inside it (CHUNK_MLOD), which is a complete
// static-mesh file of its own.
static void readStaticMeshChunks(const HAsset::Reader& reader, StaticMeshAsset& a, const std::string& relativePath)
{
	if (const auto* c = reader.findChunk(HAsset::CHUNK_MREF)) { size_t o=0; HAsset::Reader::readString(c->data,o,a.materialPath); }
	if (const auto* c = reader.findChunk(HAsset::CHUNK_MRFU)) { size_t o=0; HAsset::Reader::readPOD(c->data,o,a.materialId.hi); HAsset::Reader::readPOD(c->data,o,a.materialId.lo); }
	if (const auto* c = reader.findChunk(HAsset::CHUNK_INDX)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.indices); }
	if (const auto* c = reader.findChunk(HAsset::CHUNK_MVBO))
	{
		// Cooked (pack-time) form: interleaved GPU-ready vertices + baked AABB.
		size_t o = 0;
		HAsset::Reader::readPOD(c->data, o, a.vertexCount);
		for (int i = 0; i < 3; ++i) HAsset::Reader::readPOD(c->data, o, a.boundsMin[i]);
		for (int i = 0; i < 3; ++i) HAsset::Reader::readPOD(c->data, o, a.boundsMax[i]);
		HAsset::Reader::readVec(c->data, o, a.interleaved);
		a.cooked = a.vertexCount > 0 && a.interleaved.size() == static_cast<size_t>(a.vertexCount) * 8;
	}
	else
	{
		// Raw SoA form (loose/editor assets).
		if (const auto* c = reader.findChunk(HAsset::CHUNK_VERT)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.vertices); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_NORM)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.normals); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_TEXC)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.uvs); }
		// Object-space AABB, so the extractor can cull against real bounds (the
		// cooked path already carries a baked AABB). Cheap one-time scan on load.
		if (!a.vertices.empty())
		{
			a.boundsMin[0] = a.boundsMin[1] = a.boundsMin[2] =  1e30f;
			a.boundsMax[0] = a.boundsMax[1] = a.boundsMax[2] = -1e30f;
			for (size_t v = 0; v + 2 < a.vertices.size(); v += 3)
				for (int k = 0; k < 3; ++k)
				{
					a.boundsMin[k] = std::min(a.boundsMin[k], a.vertices[v + k]);
					a.boundsMax[k] = std::max(a.boundsMax[k], a.vertices[v + k]);
				}
		}
		ensureMeshUVs(a); // loose meshes with no TEXC chunk get box-projected UVs
	}
	readMeshSections(reader, a, relativePath);
	if (const auto* c = reader.findChunk(HAsset::CHUNK_MBKE))
		if (!c->data.empty()) a.bake = MeshBakeSettings::fromByte(c->data[0]);
}

// A static mesh's body (everything but META): the geometry, sections and detail levels. Touches nothing of the
// ContentManager, so a load worker runs it (gpu-driven step 5: the parse off the main thread).
static void readStaticMeshBody(const HAsset::Reader& reader, StaticMeshAsset& a, const std::string& relativePath)
{
	readStaticMeshChunks(reader, a, relativePath);
	// The detail levels inside the file: the index, and in a loose file the levels'
	// own bytes. They are registered under their own UUIDs once this one is.
	if (const auto* c = reader.findChunk(HAsset::CHUNK_MLDI)) HE::decodeMeshLodIndex(c->data, a.lods);
	if (const auto* c = reader.findChunk(HAsset::CHUNK_MLOD)) HE::decodeMeshLodBlobs(c->data, a.lodBlobs);
	// A DAG built from other geometry (the mesh was edited or reimported since) is dropped, not drawn.
	uint32_t tris = 0, verts = 0;
	if (const auto* c = reader.findChunk(HAsset::CHUNK_CLOD); c && c->data.empty()) a.clustersOff = true;
	else if (c && HE::clusterMeshSource(c->data, tris, verts))
	{
		const uint32_t haveVerts = a.cooked ? a.vertexCount : static_cast<uint32_t>(a.vertices.size() / 3);
		if (tris == a.indices.size() / 3 && verts == haveVerts) a.clusters = c->data;
		else HE_LOG_WARN(Asset, "ContentManager: '%s' carries a cluster DAG of other geometry; ignored", relativePath.c_str());
	}
	else if (c)
		HE_LOG_WARN(Asset, "ContentManager: '%s' carries a cluster DAG of an older format; ignored (asset_compiler --clusters "
		            "rebuilds it)", relativePath.c_str());
	// A pack's DAG with its pages apart: the head, and the table of the page entries.
	if (const auto* c = reader.findChunk(HAsset::CHUNK_CLDH); c && a.clusters.empty())
	{
		std::vector<uint8_t> head;
		std::vector<HE::ClusterPageRef> refs;
		const uint32_t haveVerts = a.cooked ? a.vertexCount : static_cast<uint32_t>(a.vertices.size() / 3);
		if (HE::decodeClusterHead(c->data, head, refs) && HE::clusterMeshSource(head, tris, verts)
		    && tris == a.indices.size() / 3 && verts == haveVerts)
		{ a.clusters = std::move(head); a.clusterPages = std::move(refs); }
		else HE_LOG_WARN(Asset, "ContentManager: '%s' carries a paged cluster DAG it cannot use; ignored", relativePath.c_str());
	}
}

// ─── sniffAssetTypeFromFile ───────────────────────────────────────────────────
HE::AssetType ContentManager::sniffAssetTypeFromFile(const std::string& path) const
{
	uint16_t type = 0;
	return HAsset::readAssetTypeFromFile(path, type) ? static_cast<HE::AssetType>(type)
	                                                 : HE::AssetType::Unknown;
}

// ─── parseAndRegisterAsset ────────────────────────────────────────────────────
// Shared core: parse an already-opened reader and register the asset.
// relativePath is stored as asset.path and keyed in m_pathToUUID.
// fullPath is only used for mtime (empty string → skip mtime).
HE::UUID ContentManager::parseAndRegisterAsset(const std::string& relativePath,
                                                const std::string& fullPath,
                                                HAsset::Reader&    reader,
                                                StaticMeshAsset*   preParsedMesh)
{
	// The main-thread half of every async load (pollAsyncResults) and of every loose load:
	// name it, so the timeline shows what a finished read still costs the frame.
	HE_PROFILE_SCOPE_N("ParseAndRegisterAsset");
	const HE::AssetType type = static_cast<HE::AssetType>(reader.assetType());

	const auto* metaChunk = reader.findChunk(HAsset::CHUNK_META);
	if (!metaChunk) return HE::UUID();

	HE::UUID    id;
	std::string assetName, assetPath, assetSource;
	if (!readMetaChunk(*metaChunk, reader.header().version, id, assetName, assetPath, &assetSource))
		return HE::UUID();

	if (id == HE::UUID{})
	{
		id = HE::UUID::generate();
		HE_LOG_WARN(Asset, "%s",
			("ContentManager: asset has no persisted UUID (pre-v2 file), generated transient id: " + relativePath).c_str());
	}

	SlotHandle handle{};

	// assetSource is carried into the seven types an importer can produce, and only
	// those: everything else here (scenes, scripts, widgets, graphs, type
	// definitions…) is authored in the editor and can never have a source file.
	// Carrying it is not cosmetic — saveAsset rebuilds META from the in-memory
	// asset, so a material imported from a .hmat and then edited in the Material
	// Editor would lose the source it came from on the next save.
	switch (type)
	{
	case HE::AssetType::StaticMesh:
	{
		// The body parsed on the load worker when it came that way, else here.
		StaticMeshAsset a{};
		if (preParsedMesh) a = std::move(*preParsedMesh);
		else               readStaticMeshBody(reader, a, relativePath);
		a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		a.sourcePath = assetSource;
		if (!a.lodBlobs.empty() && a.lodBlobs.size() != a.lods.size())
		{
			HE_LOG_WARN(Asset, "ContentManager: '%s' carries %zu level index entries for %zu levels — the levels are ignored",
			            relativePath.c_str(), a.lods.size(), a.lodBlobs.size());
			a.lods.clear();
			a.lodBlobs.clear();
		}
		if (m_onStaticMeshLoaded) m_onStaticMeshLoaded(a);
		handle = m_staticMeshAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::SkeletalMesh:
	{
		SkeletalMeshAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		a.sourcePath = assetSource;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MREF)) { size_t o=0; HAsset::Reader::readString(c->data,o,a.materialPath); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MRFU)) { size_t o=0; HAsset::Reader::readPOD(c->data,o,a.materialId.hi); HAsset::Reader::readPOD(c->data,o,a.materialId.lo); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_VERT)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.vertices); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_INDX)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.indices); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_NORM)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.normals); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_TEXC)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.uvs); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_BONE)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.boneIDs); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_BWGT)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.boneWeights); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SKEL))
		{
			size_t o=0; uint32_t count=0;
			HAsset::Reader::readPOD(c->data,o,count);
			a.skeleton.resize(count);
			for (auto& j : a.skeleton)
			{
				HAsset::Reader::readString(c->data,o,j.name);
				HAsset::Reader::readPOD(c->data,o,j.parent);
				for (float& f : j.inverseBindMatrix) HAsset::Reader::readPOD(c->data,o,f);
			}
		}
		readMeshSections(reader, a, relativePath);
		// The static mesh's rule: a DAG of other geometry is dropped, not drawn.
		uint32_t tris = 0, verts = 0;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_CLOD); c && HE::clusterMeshSource(c->data, tris, verts))
		{
			if (tris == a.indices.size() / 3 && verts == a.vertices.size() / 3) a.clusters = c->data;
			else HE_LOG_WARN(Asset, "ContentManager: '%s' carries a cluster DAG of other geometry; ignored", relativePath.c_str());
		}
		else if (c)
			HE_LOG_WARN(Asset, "ContentManager: '%s' carries a cluster DAG of an older format; ignored (asset_compiler --clusters "
			            "rebuilds it)", relativePath.c_str());
		handle = m_skeletalMeshAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Texture:
	{
		TextureAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		a.sourcePath = assetSource;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_TXMI))
		{
			size_t o=0;
			// Handles both the current uint32 layout and the legacy size_t one.
			HAsset::readTextureHeader(c->data,o,a.width,a.height,a.channels);
			// Cook tail (mipLevels, format, srgb) — guarded so pre-cook TXMI
			// chunks (width/height/channels only) keep their defaults.
			if (o + sizeof(uint32_t) <= c->data.size()) HAsset::Reader::readPOD(c->data,o,a.mipLevels);
			if (o + 1 <= c->data.size()) { uint8_t f=0; HAsset::Reader::readPOD(c->data,o,f); a.format = static_cast<TextureFormat>(f); }
			if (o + 1 <= c->data.size()) { uint8_t s=0; HAsset::Reader::readPOD(c->data,o,s); a.srgb = s != 0; }
			// Array slices (Thema 158) — only written when > 1.
			if (o + sizeof(uint32_t) <= c->data.size()) HAsset::Reader::readPOD(c->data,o,a.layers);
			if (a.mipLevels == 0) a.mipLevels = 1;
			if (a.layers == 0) a.layers = 1;
		}
		// Moved, not copied: the reader dies with this call, and the payload is the
		// largest single buffer a registration touches on the main thread.
		reader.takeChunkData(HAsset::CHUNK_PIXL, a.data);
		// Baked slice means (cooked arrays only). Dropped when the count disagrees with the
		// slice count, so a stale chunk can never feed the GI a wrong colour.
		if (const auto* c = reader.findChunk(HAsset::CHUNK_TXSM))
		{
			size_t o = 0;
			if (HAsset::Reader::readVec(c->data, o, a.sliceMeans) &&
			    a.sliceMeans.size() != static_cast<size_t>(a.layers) * 3)
				a.sliceMeans.clear();
		}
		handle = m_textureAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Material:
	{
		MaterialAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		a.sourcePath = assetSource;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MTRL))
		{
			size_t o=0;
			HAsset::Reader::readString(c->data,o,a.shaderPath);
			HAsset::Reader::readVec(c->data,o,a.texturePaths);
			HAsset::Reader::readPOD(c->data,o,a.baseColor[0]);
			HAsset::Reader::readPOD(c->data,o,a.baseColor[1]);
			HAsset::Reader::readPOD(c->data,o,a.baseColor[2]);
			HAsset::Reader::readPOD(c->data,o,a.metallic);
			HAsset::Reader::readPOD(c->data,o,a.roughness);
			HAsset::Reader::readPOD(c->data,o,a.opacity);
			// Optional custom shader + node graph + exposed-parameter data (appended after
			// the PBR tail; absent in older materials → bounds-checked reader defaults).
			HAsset::Reader::readString(c->data,o,a.customShaderFragGlsl);
			HAsset::Reader::readString(c->data,o,a.nodeGraphJson);
			uint32_t paramFloats = 0;
			if (HAsset::Reader::readPOD(c->data,o,paramFloats) && paramFloats <= 16 * 4)
			{
				a.shaderParamData.resize(paramFloats);
				for (uint32_t i = 0; i < paramFloats; ++i)
					HAsset::Reader::readPOD(c->data,o,a.shaderParamData[i]);
			}
			HAsset::Reader::readVec(c->data,o,a.graphTexturePaths); // node-graph textures (paths)
			HAsset::Reader::readVec(c->data,o,a.graphParamNames);  // param names (slot order)
			HAsset::Reader::readVec(c->data,o,a.graphParamTypes);  // param widget kinds (slot order)
			// Param metadata + material-instance tail (absent in older files → defaults).
			HAsset::Reader::readVec(c->data,o,a.graphParamMinMax);       // 2 floats per slot
			HAsset::Reader::readVec(c->data,o,a.graphParamGroups);
			HAsset::Reader::readVec(c->data,o,a.graphParamTooltips);
			HAsset::Reader::readString(c->data,o,a.parentMaterialPath);  // non-empty = instance
			HAsset::Reader::readVec(c->data,o,a.instanceOverriddenParams);
			HAsset::Reader::readVec(c->data,o,a.instanceSwitchNames);
			HAsset::Reader::readVec(c->data,o,a.instanceSwitchValues);
			HAsset::Reader::readPOD(c->data,o,a.blendMode);              // 0 opaque/1 masked/2 translucent
			HAsset::Reader::readString(c->data,o,a.customShaderVertGlsl);// WPO vertex body
			HAsset::Reader::readVec(c->data,o,a.graphLayerNames);        // landscape paint layers
			// Deferred G-buffer fragment variant (append-only tail; absent in older
			// files → empty → forward-routed in deferred). For assets WITH a graph
			// the load-time regeneration overwrites it anyway; the serialized copy
			// is what lets PACKAGED materials (graph stripped) render deferred.
			HAsset::Reader::readString(c->data,o,a.customShaderGBufGlsl);
			// GI-hit approximation (absent in older files → the neutral in-struct
			// defaults, i.e. white/black = the pre-approx look). readPOD leaves
			// `out` untouched at EOF, so the partial-tail case is safe too.
			for (int k = 0; k < 3; ++k) HAsset::Reader::readPOD(c->data,o,a.approxBaseColor[k]);
			for (int k = 0; k < 3; ++k) HAsset::Reader::readPOD(c->data,o,a.approxEmissive[k]);
			HAsset::Reader::readPOD(c->data,o,a.approxBaseColorSlot);
			HAsset::Reader::readPOD(c->data,o,a.approxEmissiveSlot);
			HAsset::Reader::readPOD(c->data,o,a.approxMetallic);
			HAsset::Reader::readPOD(c->data,o,a.approxRoughness);
			// Landscape layer split (appended after the scalars; absent → count 0
			// = "not layer-blended", i.e. approxBaseColor alone, as before).
			for (int i = 0; i < 4; ++i)
				for (int k = 0; k < 3; ++k) HAsset::Reader::readPOD(c->data,o,a.approxLayerColor[i][k]);
			HAsset::Reader::readPOD(c->data,o,a.approxLayerCount);
			// Tessellation displacement (Thema 207): appended after the approx block,
			// absent in older files → empty = no tessellation.
			HAsset::Reader::readString(c->data,o,a.customShaderDispGlsl);
			// Landscape foliage set (Thema 327): after the displacement body, absent in
			// older files → {} = none (readPOD leaves it untouched at EOF).
			HAsset::Reader::readPOD(c->data,o,a.foliageSetId.hi);
			HAsset::Reader::readPOD(c->data,o,a.foliageSetId.lo);
			// Translucent sort priority: after the foliage set, absent in older files → 0.
			HAsset::Reader::readPOD(c->data,o,a.sortPriority);
		}
		// Baked graph-texture UUIDs live in MTLU alongside shaderId/textureIds.
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MTLU))
		{
			size_t o=0;
			HAsset::Reader::readPOD(c->data,o,a.shaderId.hi);
			HAsset::Reader::readPOD(c->data,o,a.shaderId.lo);
			HAsset::Reader::readVec(c->data,o,a.textureIds);
			HAsset::Reader::readVec(c->data,o,a.graphTextureIds); // baked node-graph textures
		}
		if (const auto* c = reader.findChunk(HAsset::CHUNK_PSHD)) // precompiled shaders (packed)
			a.precompiledShaders = HE::decodeMaterialShaderVariants(c->data);
		bindRuntimeTextureIds(*this, a);
		handle = m_materialAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Scene:
	{
		SceneAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SCNE)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.objectPaths); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SCNU)) { size_t o=0; HAsset::Reader::readVec(c->data,o,a.objectIds); }
		handle = m_sceneAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Script:
	{
		ScriptAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SRC))
			a.sourceCode.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SLNG); c && !c->data.empty())
			a.language = static_cast<HE::ScriptLanguage>(c->data[0]); // absent → default Lua
		handle = m_scriptAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::MaterialFunction:
	{
		MaterialFunctionAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MGRF))
			a.nodeGraphJson.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_materialFunctionAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Widget:
	{
		UIWidgetAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_UIWT))
			a.treeJson.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		if (const auto* c = reader.findChunk(HAsset::CHUNK_UIWG))
			a.graphJson.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_widgetAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::HorizonCodeClass:
	{
		HorizonCodeClassAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_HCGR))
			a.graphJson.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		if (const auto* c = reader.findChunk(HAsset::CHUNK_HCBC)) // absent → plain Object
			a.baseClass.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		// The engine class was called PlayerController before the Engine API rework
		// (Thema 360); such a class loads as a Player, and saving it writes the new name.
		if (a.baseClass == "PlayerController")
		{
			a.baseClass = "Player";
			HE_LOG_INFO(Asset, "%s", ("'" + relativePath + "': base class PlayerController is now "
			                          "Player (loaded as Player; save the class to keep it)").c_str());
		}
		if (const auto* c = reader.findChunk(HAsset::CHUNK_HCCP)) // absent → no components
			a.componentBlob = c->data;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_HCNC)) // absent → a graph class
		{
			const std::string v(reinterpret_cast<const char*>(c->data.data()), c->data.size());
			const auto nl = v.find('\n');
			a.nativeClass  = v.substr(0, nl);
			a.nativeHeader = nl == std::string::npos ? std::string() : v.substr(nl + 1);
		}
		handle = m_hcClassAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::InputAction:
	{
		InputActionAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_IACT))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_inputActionAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::InputMappingContext:
	{
		InputMappingContextAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_IMAP))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_inputMappingAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::ParticleSystem:
	{
		ParticleGraphAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_PTGR))
			a.nodeGraphJson.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		if (const auto* c = reader.findChunk(HAsset::CHUNK_PPSD)) // precompiled shaders (packed)
			a.precompiledShaders = HE::decodeParticleShaderVariants(c->data);
		handle = m_particleGraphAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::AnimatorStateMachine:
	{
		AnimatorStateMachineAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_ASMG))
			a.graphJson.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		if (const auto* c = reader.findChunk(HAsset::CHUNK_ASSY))
			a.syncGraphJson.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_animatorStateMachineAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::StructType:
	{
		StructTypeAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_STDF))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		// Side effect: the TypeRegistry mirrors every loaded definition, so lazy
		// pak loads keep it fresh too (same for EnumType below).
		//
		// The display name is the FILE STEM, not the name persisted in CHUNK_META
		// (TypeRegistry's own contract, and what TypeAssetPanel writes back on
		// save). Renaming an asset only renames the file — the META name keeps
		// whatever it was created as, so trusting it showed every renamed type as
		// "NewStruct"/"NewEnum" in the type dropdowns after the next project load.
		{
			HE::StructDef def;
			def.name = std::filesystem::path(relativePath).stem().string();
			def.assetPath = relativePath;
			if (HE::TypeRegistry::structFromJson(a.json, def))
				HE::TypeRegistry::instance().registerStruct(std::move(def));
		}
		handle = m_structTypeAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::EnumType:
	{
		EnumTypeAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_ENDF))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		{
			HE::EnumDef def;
			def.name = std::filesystem::path(relativePath).stem().string();
			def.assetPath = relativePath;
			if (HE::TypeRegistry::enumFromJson(a.json, def))
				HE::TypeRegistry::instance().registerEnum(std::move(def));
		}
		handle = m_enumTypeAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::SaveGameTemplate:
	{
		SaveGameTemplateAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SGTP))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_saveTemplateAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Theme:
	{
		ThemeAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_THEM))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_themeAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::BoneMask:
	{
		BoneMaskAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_BMSK))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_boneMaskAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::CameraShake:
	{
		CameraShakeAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_CSHK))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_cameraShakeAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::BlendSpace:
	{
		BlendSpaceAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_BLSP))
			a.json.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_blendSpaceAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Audio:
	{
		AudioAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		a.sourcePath = assetSource;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_AUMI))
		{ size_t o=0; HAsset::Reader::readPOD(c->data,o,a.sampleRate); HAsset::Reader::readPOD(c->data,o,a.channels); }
		// The data chunk decides the encoding, not AUMI: a file written before
		// Vorbis existed has an 8-byte AUMI and a PCMD chunk, and either chunk
		// alone says unambiguously what the bytes are.
		if (const auto* c = reader.findChunk(HAsset::CHUNK_OGGD))
		{ a.audioData = c->data; a.encoding = AudioEncoding::Vorbis; }
		else if (const auto* c = reader.findChunk(HAsset::CHUNK_MP3D))
		{ a.audioData = c->data; a.encoding = AudioEncoding::Mp3; }
		else if (const auto* c = reader.findChunk(HAsset::CHUNK_FLCD))
		{ a.audioData = c->data; a.encoding = AudioEncoding::Flac; }
		else if (const auto* c = reader.findChunk(HAsset::CHUNK_PCMD))
		{ a.audioData = c->data; a.encoding = AudioEncoding::PCM16; }
		// No chunk = never edited (or written before edits existed) = default.
		if (const auto* c = reader.findChunk(HAsset::CHUNK_AUED))
		{
			if (!a.edit.fromChunkText(std::string(reinterpret_cast<const char*>(c->data.data()), c->data.size())))
				HE_LOG_WARN(Asset, "Audio '%s': unreadable edit chunk, playing it unedited",
				               relativePath.c_str());
		}
		handle = m_audioAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Font:
	{
		FontAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		a.sourcePath = assetSource;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_FNTI)) { size_t o=0; HAsset::Reader::readPOD(c->data,o,a.size); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_FNTD)) a.fontData = c->data;
		handle = m_fontAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Shader:
	{
		ShaderAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SRC))
			a.sourceCode.assign(reinterpret_cast<const char*>(c->data.data()), c->data.size());
		handle = m_shaderAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Prefab:
	{
		// The CBOR subtree is opaque here on purpose: decoding it needs the
		// component types, which live in HE_Scene — a layer HE_Core must not
		// depend on. SceneSerializer::instantiatePrefab is the only thing that
		// ever looks inside, and it is handed these bytes verbatim.
		PrefabAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		reader.takeChunkData(HAsset::CHUNK_PFAB, a.data);
		handle = m_prefabAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::AnimationClip:
	{
		AnimationClipAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		a.sourcePath = assetSource;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_ANIM))
		{
			size_t o = 0;
			HAsset::Reader::readPOD(c->data, o, a.duration);
			uint32_t channelCount = 0;
			HAsset::Reader::readPOD(c->data, o, channelCount);
			a.channels.resize(channelCount);
			size_t unsortedChannels = 0;
			for (auto& ch : a.channels)
			{
				uint8_t pathByte = 0;
				HAsset::Reader::readPOD(c->data, o, ch.jointIndex);
				HAsset::Reader::readPOD(c->data, o, pathByte);
				ch.path = static_cast<AnimPathType>(pathByte);
				HAsset::Reader::readVec(c->data, o, ch.times);
				HAsset::Reader::readVec(c->data, o, ch.values);
				if (!std::is_sorted(ch.times.begin(), ch.times.end())) ++unsortedChannels;
			}
			// The sampler finds its keyframe by binary search, which assumes the
			// times ascend (glTF demands it). A file that breaks that still plays,
			// just from the wrong keys — said once here rather than never.
			if (unsortedChannels)
				HE_LOG_WARN(Asset, "Animation clip '%s': %zu channel(s) have keyframe times "
				                   "out of order — those channels will sample the wrong keys",
				            assetName.c_str(), unsortedChannels);
		}
		if (const auto* c = reader.findChunk(HAsset::CHUNK_ANOT))
		{
			size_t  o    = 0;
			uint8_t flag = 0;
			// readPOD leaves the field alone and the offset unmoved when the bytes
			// are not there, so a truncated chunk keeps the struct's defaults
			// instead of taking a guess.
			if (HAsset::Reader::readPOD(c->data, o, flag)) a.hasRootMotion = (flag != 0);

			// The count was written (as zero) from the very first ANOT chunk, so
			// a clip saved by the build that only knew hasRootMotion still reads
			// as a well-formed empty list rather than a short chunk.
			uint32_t notifyCount = 0;
			if (HAsset::Reader::readPOD(c->data, o, notifyCount))
			{
				a.notifies.reserve(notifyCount);
				for (uint32_t i = 0; i < notifyCount; ++i)
				{
					AnimationNotify n;
					// Bail on the first short read instead of appending halves: a
					// truncated file gives the notifies it could prove, and the
					// clip still plays.
					if (!HAsset::Reader::readString(c->data, o, n.name))     break;
					if (!HAsset::Reader::readPOD(c->data, o, n.time))        break;
					if (!HAsset::Reader::readPOD(c->data, o, n.duration))    break;
					a.notifies.push_back(std::move(n));
				}
			}
		}
		handle = m_animClipAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::PropertyAnimClip:
	{
		// No chunk is an empty clip, not a failure: a stub from the Content
		// Browser's create menu is META alone, and the Sequencer's job is to
		// put tracks into it.
		PropertyAnimClipAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_PANM))
		{
			size_t o = 0;
			HAsset::Reader::readPOD(c->data, o, a.duration);
			uint32_t channelCount = 0;
			HAsset::Reader::readPOD(c->data, o, channelCount);
			a.channels.reserve(channelCount);
			for (uint32_t i = 0; i < channelCount; ++i)
			{
				PropertyAnimChannel ch;
				uint8_t targetByte = 0;
				// Stop at the first short read rather than appending a channel
				// with times and no values — the runtime would sample it and
				// index past the end.
				if (!HAsset::Reader::readPOD(c->data, o, targetByte)) break;
				ch.target = static_cast<PropTarget>(targetByte);
				HAsset::Reader::readVec(c->data, o, ch.times);
				HAsset::Reader::readVec(c->data, o, ch.values);
				if (ch.times.size() != ch.values.size()) break;
				a.channels.push_back(std::move(ch));
			}
		}
		handle = m_propAnimClipAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::Sequence:
	{
		// No chunk is an empty sequence (a stub from the Content Browser, or a
		// file older than the chunk). A chunk that does not parse is a FAILED
		// load, not an empty sequence: registering it empty would let the next
		// editor save overwrite the author's file with nothing.
		SequenceAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_SEQU))
		{
			const std::string text(reinterpret_cast<const char*>(c->data.data()), c->data.size());
			int dropped = 0;
			if (!HE::sequenceFromJson(text, a, &dropped))
			{
				HE_LOG_ERROR(Asset, "Sequence '%s': the SEQU chunk is not a readable JSON "
				                    "document — not loaded, so a save cannot overwrite it",
				             relativePath.c_str());
				return HE::UUID();
			}
			if (dropped > 0)
				HE_LOG_WARN(Asset, "Sequence '%s': %d entr%s this build cannot use (unknown "
				                   "track kind or target, keys without values) — skipped",
				            relativePath.c_str(), dropped, dropped == 1 ? "y" : "ies");
		}
		handle = m_sequenceAssets.insert(std::move(a)); break;
	}
	case HE::AssetType::LandscapeFoliageLayer:
	{
		// Same rule as the Sequence: no chunk is an empty set (a stub, or a file
		// from before the chunk), a chunk that does not parse is a FAILED load so
		// a save cannot overwrite the author's rules with nothing.
		LandscapeFoliageLayerAsset a{}; a.id = id; a.type = type; a.name = assetName; a.path = relativePath;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_LFOL))
		{
			const std::string text(reinterpret_cast<const char*>(c->data.data()), c->data.size());
			std::string why;
			if (!HE::landscapeFoliageLayerFromJson(text, a, &why))
			{
				HE_LOG_ERROR(Asset, "LandscapeFoliageLayer '%s': the LFOL chunk is not readable (%s) "
				                    "— not loaded, so a save cannot overwrite it",
				             relativePath.c_str(), why.c_str());
				return HE::UUID();
			}
			for (const std::string& problem : HE::validateLandscapeFoliageLayer(a))
				HE_LOG_WARN(Asset, "LandscapeFoliageLayer '%s': %s", relativePath.c_str(), problem.c_str());
		}
		handle = m_landscapeFoliageLayerAssets.insert(std::move(a)); break;
	}
	default:
		return HE::UUID();
	}

	m_handleToUUID[id]         = handle;
	m_assetTypeIndex[id]       = type;
	m_pathToUUID[relativePath] = id;
	m_peekMissing.erase(relativePath);   // an asset written after a failed peek (an import) is asked for again
	m_peekMissingIds.erase(id);
	if (type == HE::AssetType::StaticMesh || type == HE::AssetType::Material) ++m_meshMaterialRevision;
	if (type == HE::AssetType::StaticMesh) registerMeshLods(id);
	if (!fullPath.empty())
	{
		std::error_code ec;
		auto mtime = std::filesystem::last_write_time(fullPath, ec);
		if (!ec) m_pathMtime[relativePath] = mtime;
	}
	// Material INSTANCES derive their effective shader/params from their parent —
	// runs after the registry maps above so the recursive parent load is safe.
	if (type == HE::AssetType::Material)
	{
		if (const MaterialAsset* m = getMaterial(id); m && !m->parentMaterialPath.empty())
			syncMaterialInstance(id);
		// BASE materials with a node graph: regenerate the baked GLSL from the graph
		// (the source of truth) so assets saved under an older codegen automatically
		// pick up shader-library upgrades (e.g. heLit → heLitP shadowing) without a
		// manual re-save. Skipped when precompiled per-backend blobs are present
		// (packed builds — the blobs were compiled from the baked GLSL and must
		// stay consistent with it).
		else if (m && !m->nodeGraphJson.empty() && m->precompiledShaders.empty())
		{
			// Only once every function it calls is on this machine: regenerating around a
			// function that is still downloading would bake the "missing function" magenta
			// into the material. The GLSL saved with the asset stays until then — it is the
			// graph's own output, regenerating only refreshes it after a codegen upgrade.
			if (graphFunctionsReady(m->nodeGraphJson))
				regenerateMaterialFromGraph(id);
		}
	}
	// Whatever this asset points at and has not arrived yet: start those downloads now.
	prefetchRemoteReferences(id);
	return id;
}

// ─── Graph → material codegen helpers (shared by base + instance regeneration) ─
// Function-graph resolution for HE::generateFragment. `fnStore` OWNS the parsed
// graphs and must outlive the call: generateFragment keeps the raw pointers the
// loader hands back. `cm` supplies loadAsset/getMaterialFunction.
static HE::MatFunctionLoader makeMatFunctionLoader(
	ContentManager& cm, std::map<std::string, HE::MaterialGraph>& fnStore)
{
	return [&cm, &fnStore](const std::string& path) -> const HE::MaterialGraph*
	{
		if (auto it = fnStore.find(path); it != fnStore.end()) return &it->second;
		const MaterialFunctionAsset* fn = cm.getMaterialFunction(cm.loadAsset(path));
		if (!fn || fn->nodeGraphJson.empty()) return nullptr;
		HE::MaterialGraph fg;
		if (!HE::materialGraphFromJson(fn->nodeGraphJson, fg)) return nullptr;
		return &(fnStore[path] = std::move(fg));
	};
}

// Replace a material's exposed-parameter arrays with a fresh codegen result (slot
// order = gen.params order). `preserved` (optional) supplies values to keep BY NAME:
// regenerateMaterialFromGraph passes the material's current values (a user edits
// values without recompiling), syncMaterialInstance passes nullptr because it
// re-applies only its explicitly overridden slots afterwards.
static void applyGraphParams(MaterialAsset& m, const HE::MatShaderGen& gen,
                             const std::map<std::string, std::array<float, 4>>* preserved)
{
	m.graphParamNames.clear(); m.graphParamTypes.clear();
	m.graphParamMinMax.clear(); m.graphParamGroups.clear();
	m.graphParamTooltips.clear(); m.shaderParamData.clear();
	for (const auto& slot : gen.params)
	{
		m.graphParamNames.push_back(slot.name);
		m.graphParamTypes.push_back(static_cast<uint8_t>(slot.kind));
		m.graphParamMinMax.insert(m.graphParamMinMax.end(), { slot.minV, slot.maxV });
		m.graphParamGroups.push_back(slot.group);
		m.graphParamTooltips.push_back(slot.tooltip);
		const std::array<float, 4>* keep = nullptr;
		if (preserved)
			if (auto it = preserved->find(slot.name); it != preserved->end()) keep = &it->second;
		if (keep) m.shaderParamData.insert(m.shaderParamData.end(), keep->begin(), keep->end());
		else      m.shaderParamData.insert(m.shaderParamData.end(), slot.value, slot.value + 4);
	}
}

// Bake the graph's CPU-approximated BaseColor/Emissive into the asset (see
// MaterialAsset::approxBaseColor): constants as folded, Param-driven pins as the
// slot index into shaderParamData so consumers read the LIVE value. Runs with
// the codegen (regenerate/sync) — graphParamNames must already be final.
static void applyApproxSurface(MaterialAsset& m, const HE::MaterialGraph& g,
                               const std::map<std::string, bool>* switchOverrides = nullptr)
{
	const HE::MatApproxSurface ap = HE::matGraphApproxSurface(g, switchOverrides);
	for (int k = 0; k < 3; ++k)
	{
		m.approxBaseColor[k] = ap.baseColor[k];
		m.approxEmissive[k]  = ap.emissive[k];
	}
	m.approxMetallic  = ap.metallic;
	m.approxRoughness = ap.roughness;
	// The asset (and the MTRL tail) keeps four layer colours; a blend with more
	// layers reaches the GI fold through approxBaseColor for 4..7.
	m.approxLayerCount = std::min(ap.layerCount, HE::kMatApproxLayerColors);
	for (int i = 0; i < HE::kMatApproxLayerColors; ++i)
		for (int k = 0; k < 3; ++k) m.approxLayerColor[i][k] = ap.layerColor[i][k];
	auto slotOf = [&](const std::string& name) -> int32_t
	{
		if (name.empty()) return -1;
		for (size_t i = 0; i < m.graphParamNames.size(); ++i)
			if (m.graphParamNames[i] == name) return static_cast<int32_t>(i);
		return -1;
	};
	m.approxBaseColorSlot = slotOf(ap.baseColorParam);
	m.approxEmissiveSlot  = slotOf(ap.emissiveParam);
}

// Snapshot a material's current param values by name (slot i ↔ floats [i*4, i*4+4)).
static std::map<std::string, std::array<float, 4>> snapshotGraphParams(const MaterialAsset& m)
{
	std::map<std::string, std::array<float, 4>> values;
	for (size_t i = 0; i < m.graphParamNames.size(); ++i)
		if (i * 4 + 3 < m.shaderParamData.size())
			values[m.graphParamNames[i]] = { m.shaderParamData[i*4+0], m.shaderParamData[i*4+1],
			                                 m.shaderParamData[i*4+2], m.shaderParamData[i*4+3] };
	return values;
}

// Re-run the graph → GLSL codegen for a BASE material at load time. Mirrors
// syncMaterialInstance's regeneration half: param VALUES are preserved by name
// (users edit values without recompiling, so the baked shaderParamData can
// legitimately differ from the graph's node defaults).
void ContentManager::regenerateMaterialFromGraph(HE::UUID materialId)
{
	MaterialAsset* mat = getMaterialMutable(materialId);
	if (!mat || mat->nodeGraphJson.empty()) return;

	HE::MaterialGraph g;
	if (!HE::materialGraphFromJson(mat->nodeGraphJson, g)) return;

	const std::map<std::string, std::array<float, 4>> oldValues = snapshotGraphParams(*mat);

	// Function graphs resolve through this manager; storage must outlive the call.
	std::map<std::string, HE::MaterialGraph> fnStore;
	HE::MatFunctionLoader loader = makeMatFunctionLoader(*this, fnStore);
	const HE::MatShaderGen gen = HE::generateFragment(g, loader, nullptr);
	if (gen.glsl.empty()) return;

	// Re-fetched for the reason spelled out in syncMaterialInstance: the
	// function loader inside generateFragment goes through this manager, and
	// loadAsset decides the pool from the FILE's own type.
	mat = getMaterialMutable(materialId);
	if (!mat) return;

	mat->customShaderFragGlsl = gen.glsl;
	mat->customShaderGBufGlsl = gen.glslGBuffer;
	mat->customShaderVertGlsl = gen.vertexBody;
	mat->customShaderDispGlsl = gen.displacementBody;
	mat->blendMode            = gen.blendMode;
	mat->domain               = gen.domain;
	mat->sortPriority         = gen.sortPriority;
	mat->graphTexturePaths    = gen.textures;
	mat->graphTextureIds.clear();
	bindRuntimeTextureIds(*this, *mat);
	mat->graphLayerNames      = gen.layerNames;   // landscape paint layers
	mat->foliageSetId         = gen.foliageSetId; // landscape foliage set (metadata node)
	applyGraphParams(*mat, gen, &oldValues);      // keep every user-edited value
	applyApproxSurface(*mat, g);                  // GI-hit colours (needs final param slots)
}

// ─── Material instances ───────────────────────────────────────────────────────
void ContentManager::syncMaterialInstance(HE::UUID instanceId)
{
	// Instance chains (instance of an instance) are legal; a cycle would recurse
	// forever through loadAsset → guard with a small depth cap.
	static thread_local int s_depth = 0;
	if (s_depth > 8) { HE_LOG_WARN(Asset, "%s",
		"ContentManager: material-instance chain too deep / cyclic — sync aborted"); return; }
	s_depth++;

	// The parent path is COPIED out of the instance before anything is loaded,
	// and both pointers are taken AFTER. Loading the parent inserts into
	// m_materialAssets — the very pool the instance lives in, which is a dense
	// vector — so the old code's `inst` pointed at moved memory for the whole
	// rest of this function, and the string it handed to loadAsset died inside
	// that call. This fires on the ordinary path: opening a project whose
	// material instance is registered before its parent, which is most of them.
	std::string parentPath;
	if (const MaterialAsset* seed = getMaterial(instanceId))
		parentPath = seed->parentMaterialPath;
	if (parentPath.empty()) { s_depth--; return; }

	const HE::UUID parentId = loadAsset(parentPath);
	MaterialAsset*       inst   = getMaterialMutable(instanceId);
	const MaterialAsset* parent = getMaterial(parentId);
	if (!inst || !parent) { s_depth--; return; }

	// Preserve the instance's current values for slots it overrides (matched BY NAME,
	// so parent slot reordering can't mis-assign them).
	auto overridden = [&](const std::string& nm)
	{
		return std::find(inst->instanceOverriddenParams.begin(),
		                 inst->instanceOverriddenParams.end(), nm)
		       != inst->instanceOverriddenParams.end();
	};
	const std::map<std::string, std::array<float, 4>> oldValues = snapshotGraphParams(*inst);

	if (!inst->instanceSwitchNames.empty() && !parent->nodeGraphJson.empty())
	{
		// Switch overrides → REGENERATE from the parent's graph with the override map.
		// The resulting source differs from the parent's → its own pipeline-cache entry;
		// identical override sets across instances share one entry (hash-keyed).
		HE::MaterialGraph g;
		if (HE::materialGraphFromJson(parent->nodeGraphJson, g))
		{
			std::map<std::string, bool> ov;
			for (size_t i = 0; i < inst->instanceSwitchNames.size() &&
			                    i < inst->instanceSwitchValues.size(); ++i)
				ov[inst->instanceSwitchNames[i]] = inst->instanceSwitchValues[i] != 0;
			// Function graphs resolve through this manager; storage must outlive the call.
			std::map<std::string, HE::MaterialGraph> fnStore;
			HE::MatFunctionLoader loader = makeMatFunctionLoader(*this, fnStore);
			const HE::MatShaderGen gen = HE::generateFragment(g, loader, &ov);
			// The loader above resolves material functions THROUGH this manager,
			// so it loads. A function path normally names a MaterialFunction, a
			// different pool — but loadAsset takes the type from the FILE, not
			// from the caller, so a path that names a material lands in this one
			// and moves both pointers. Re-fetching costs two lookups and closes
			// the case entirely.
			inst   = getMaterialMutable(instanceId);
			parent = getMaterial(parentId);
			if (!inst || !parent) { s_depth--; return; }
			inst->customShaderFragGlsl = gen.glsl;
			inst->customShaderGBufGlsl = gen.glslGBuffer;
			// nullptr: start from the permutation's defaults — the overridden slots are
			// re-applied from oldValues below, the rest must follow the parent.
			applyGraphParams(*inst, gen, nullptr);
			inst->graphTexturePaths = gen.textures;
			inst->graphTextureIds.clear();
			bindRuntimeTextureIds(*this, *inst);
			inst->graphLayerNames      = gen.layerNames; // landscape paint layers
			inst->foliageSetId         = gen.foliageSetId;
			inst->blendMode            = gen.blendMode;
			inst->sortPriority         = gen.sortPriority;
			inst->domain               = gen.domain;
			inst->customShaderVertGlsl = gen.vertexBody;
			inst->customShaderDispGlsl = gen.displacementBody;
			applyApproxSurface(*inst, g, &ov); // GI-hit colours FOR THE PERMUTATION (switches taken)
			// A regenerated permutation invalidates any parent-baked shaders.
			inst->precompiledShaders.clear();
		}
	}
	else
	{
		// Pure param overrides: byte-identical shader → the SAME cached pipeline.
		inst->customShaderFragGlsl = parent->customShaderFragGlsl;
		inst->customShaderGBufGlsl = parent->customShaderGBufGlsl;
		inst->graphParamNames      = parent->graphParamNames;
		inst->graphParamTypes      = parent->graphParamTypes;
		inst->graphParamMinMax     = parent->graphParamMinMax;
		inst->graphParamGroups     = parent->graphParamGroups;
		inst->graphParamTooltips   = parent->graphParamTooltips;
		inst->graphTexturePaths    = parent->graphTexturePaths;
		inst->graphTextureIds      = parent->graphTextureIds;
		// Same shader = same layer declaration. Without this an INSTANCE of a
		// landscape material advertised no paint layers at all, so the Landscape
		// panel refused to paint with it ("needs a material with a Landscape
		// Layer Blend node") even though its shader samples the weightmap.
		inst->graphLayerNames      = parent->graphLayerNames;
		inst->foliageSetId         = parent->foliageSetId; // same graph = same foliage set
		inst->shaderParamData      = parent->shaderParamData;
		inst->precompiledShaders   = parent->precompiledShaders;
		inst->blendMode            = parent->blendMode;
		inst->sortPriority         = parent->sortPriority;
		inst->customShaderVertGlsl = parent->customShaderVertGlsl;
		inst->customShaderDispGlsl = parent->customShaderDispGlsl;
		// Same shader = same fold; the slots stay valid because the param layout
		// is copied verbatim above — an overridden colour slot then reads the
		// INSTANCE's value live (exactly the point of the slot indirection).
		for (int k = 0; k < 3; ++k)
		{
			inst->approxBaseColor[k] = parent->approxBaseColor[k];
			inst->approxEmissive[k]  = parent->approxEmissive[k];
		}
		inst->approxBaseColorSlot = parent->approxBaseColorSlot;
		inst->approxEmissiveSlot  = parent->approxEmissiveSlot;
		inst->approxMetallic      = parent->approxMetallic;
		inst->approxRoughness     = parent->approxRoughness;
		inst->approxLayerCount    = parent->approxLayerCount;
		for (int i = 0; i < 4; ++i)
			for (int k = 0; k < 3; ++k)
				inst->approxLayerColor[i][k] = parent->approxLayerColor[i][k];
	}
	// Re-apply the instance's own values on overridden slots.
	for (size_t i = 0; i < inst->graphParamNames.size(); ++i)
	{
		if (!overridden(inst->graphParamNames[i])) continue;
		auto it = oldValues.find(inst->graphParamNames[i]);
		if (it == oldValues.end() || i * 4 + 3 >= inst->shaderParamData.size()) continue;
		for (int k = 0; k < 4; ++k) inst->shaderParamData[i * 4 + k] = it->second[k];
	}
	// Base surface state follows the parent (instances only vary params/switches).
	for (int k = 0; k < 3; ++k) inst->baseColor[k] = parent->baseColor[k];
	inst->metallic = parent->metallic; inst->roughness = parent->roughness;
	inst->opacity  = parent->opacity;  inst->doubleSided = parent->doubleSided;
	s_depth--;
}

size_t ContentManager::regenerateRvtMaterials()
{
	size_t n = 0;
	for (const HE::UUID& id : enumerateIds(HE::AssetType::Material))
	{
		const MaterialAsset* m = getMaterial(id);
		if (!m || !m->parentMaterialPath.empty() || m->nodeGraphJson.empty() || !m->precompiledShaders.empty()) continue;
		if (m->nodeGraphJson.find("RVT Write") == std::string::npos && m->nodeGraphJson.find("RVT Read") == std::string::npos) continue;
		const std::string path = m->path;
		regenerateMaterialFromGraph(id);
		syncMaterialInstancesOf(path);
		++n;
	}
	return n;
}

void ContentManager::syncMaterialInstancesOf(const std::string& parentRelPath)
{
	for (const HE::UUID& id : enumerateIds(HE::AssetType::Material))
		if (const MaterialAsset* m = getMaterial(id); m && m->parentMaterialPath == parentRelPath)
			syncMaterialInstance(id);
}

// ─── resolveAbsolutePath / toContentRelativePath ──────────────────────────────
// The reserved "Engine/" prefix addresses m_engineContentRoot instead of the
// project's m_contentRoot (mirrors Unreal's /Engine/ vs /Game/). Engine
// defaults are read-only from a project's point of view: editing one and
// hitting Save does NOT touch the shared default — it writes a per-project
// override to "<contentRoot>/Engine/<rest>" (a plain subfolder of the
// project's own Content/, so the existing Content folder tree/scan already
// sees it — see refreshEngineFolder's merge for how the Content Browser
// shows it back under the "Engine" tree instead). Reads prefer the override
// when one exists, else fall back to the shared default — same identity
// (UUID/path), just a different physical file backing it for this project.
//
// HE_ENGINE_CONTENT_EDITABLE=1 is the engine-authoring escape hatch: with it
// set, saves of "Engine/..." paths go straight to the shared default instead
// of creating an override — that's how the default library itself gets
// built/edited, since there's no other path from the same graph editors.
static constexpr char kEnginePrefix[] = "Engine/";
static constexpr size_t kEnginePrefixLen = sizeof(kEnginePrefix) - 1;

bool ContentManager::isEngineContentDevMode()
{
	// Engine authoring is a dev tree's business (HE_FEATURE_ENV_OVERRIDES).
#if HE_FEATURE_ENV_OVERRIDES
	const char* v = std::getenv("HE_ENGINE_CONTENT_EDITABLE");
	return v && *v && std::atoi(v) != 0;
#else
	return false;
#endif
}

std::string ContentManager::resolveAbsolutePath(const std::string& relativePath) const
{
	if (!m_engineContentRoot.empty() && relativePath.rfind(kEnginePrefix, 0) == 0)
	{
		// A project override (plain "Content/Engine/..." file) shadows the
		// shared default when present.
		const std::string overridePath = m_contentRoot + "/" + relativePath;
		if (std::filesystem::exists(overridePath)) return overridePath;
		const std::string defaultPath = m_engineContentRoot + "/" + relativePath.substr(kEnginePrefixLen);
		if (std::filesystem::exists(defaultPath)) return defaultPath;
		// Neither the override nor the shipped default has this file — it may
		// have been fetched once by the EngineContent SFTP sync (HE_ContentSync)
		// into the shared, per-machine download cache, in which case every
		// project on this machine can use it from here on without re-downloading.
		// Checked LAST: a real shipped default always wins over a cached copy.
		const std::string cachedPath =
			GlobalState::engineContentCacheDir().string() + "/" + relativePath.substr(kEnginePrefixLen);
		if (std::filesystem::exists(cachedPath)) return cachedPath;
		return defaultPath; // preserves prior behaviour: the canonical location even when absent
	}
	return m_contentRoot + "/" + relativePath;
}

std::string ContentManager::resolveSavePath(const std::string& relativePath) const
{
	if (!m_engineContentRoot.empty() && relativePath.rfind(kEnginePrefix, 0) == 0 && isEngineContentDevMode())
		return m_engineContentRoot + "/" + relativePath.substr(kEnginePrefixLen);
	// Normal mode (and every non-"Engine/" path, always): the project's own
	// Content root — for "Engine/..." this IS the override location.
	return m_contentRoot + "/" + relativePath;
}

namespace {

// `absolutePath` relative to `root`, or empty when it is not below it (the
// relative path then starts with '.') or the paths cannot be related.
std::filesystem::path relativeBelowRoot(const std::string& absolutePath,
                                        const std::filesystem::path& root)
{
	std::error_code ec;
	std::filesystem::path rel = std::filesystem::relative(absolutePath, root, ec);
	if (ec || rel.empty() || rel.native()[0] == '.') return {};
	return rel;
}

} // namespace

bool ContentManager::isEngineDefaultPath(const std::string& absolutePath) const
{
	if (m_engineContentRoot.empty()) return false;
	return !relativeBelowRoot(absolutePath, m_engineContentRoot).empty();
}

bool ContentManager::isEngineOverridePath(const std::string& absolutePath) const
{
	if (m_contentRoot.empty()) return false;
	const std::string overrideRoot = m_contentRoot + "/" + kEnginePrefix; // "<contentRoot>/Engine/"
	return !relativeBelowRoot(absolutePath, overrideRoot).empty();
}

std::string ContentManager::toContentRelativePath(const std::string& absolutePath) const
{
	namespace fs = std::filesystem;
	if (!m_engineContentRoot.empty())
	{
		const fs::path rel = relativeBelowRoot(absolutePath, m_engineContentRoot);
		if (!rel.empty())
			return std::string(kEnginePrefix) + rel.generic_string();
	}
	// The SFTP download cache is a third EngineContent root (see
	// resolveAbsolutePath), so a path inside it is an "Engine/..." path too.
	// Without this branch anything opened from the cache — every asset the
	// Content Browser just downloaded and auto-opened — produced an EMPTY
	// relative path here, and an empty path loads nothing: the tab opened and
	// stayed blank. Checked after the shipped default, mirroring the read-side
	// precedence exactly.
	{
		const fs::path cacheRoot = GlobalState::engineContentCacheDir();
		if (!cacheRoot.empty())
		{
			const fs::path rel = relativeBelowRoot(absolutePath, cacheRoot);
			if (!rel.empty())
				return std::string(kEnginePrefix) + rel.generic_string();
		}
	}
	return relativeBelowRoot(absolutePath, m_contentRoot).generic_string(); // empty when outside both roots
}

// ─── loadAsset ────────────────────────────────────────────────────────────────
HE::UUID ContentManager::loadAsset(const std::string& relativePath)
{
	HE_PROFILE_SCOPE_N("ContentManager::load");
	if (const auto loaded = m_pathToUUID.find(relativePath); loaded != m_pathToUUID.end())
		return loaded->second;
	// The landscape's trail clipmap is a runtime texture with no file (Trails/TrailClipmap.h): answer it
	// here, untouched, so a material that asks before the first scene tick finds it.
	if (relativePath == HE::kTrailTexturePath)
		return HE::TrailClipmap::ensureTexture(*this);

	// Packed build: resolve the content path to a mounted-pak UUID via the asset
	// index, then load that entry synchronously (registers it under its embedded
	// path). This is what makes a HorizonCode-created widget — referenced only by
	// path, never reached by the scene's UUID reference closure — resolve in a
	// pak-only build. Loose files on disk still take the path below.
	if (const auto it = m_pakPathIndex.find(relativePath); it != m_pakPathIndex.end())
	{
		const HE::UUID id = it->second;
		if (isLoaded(id)) { m_pathToUUID[relativePath] = id; return id; }
		const auto bytes = readMountedEntry(id);
		if (!bytes.empty())
		{
			const HE::UUID rid = loadAssetFromMemory(bytes);
			if (rid != HE::UUID{}) { m_pathToUUID[relativePath] = rid; return rid; }
		}
	}

	// A remote-only EngineContent asset referenced BY PATH (a material's texture or texture
	// array, its parent or node-graph function, a mesh's material …): there is no UUID here
	// to find the remote entry by, so look it up by path. The download is asked for, in the
	// background, and this load reports "not there yet" like every async miss — the caller
	// asks again next frame, and gets the asset once it has landed. A file that already
	// exists locally (real, override, cached) is never shadowed by this.
	if (requestRemotePath(relativePath))
		return HE::UUID{};

	const std::string fullPath = resolveAbsolutePath(relativePath);

	HAsset::Reader reader;
	// A big loose RGBA8 texture array comes cooked for the GPU when the editor asked for it (GpuArrayCook.h).
	std::vector<uint8_t> gpuCooked;
	const bool opened = HE::readGpuCookedArray(fullPath, gpuCooked) ? reader.openData(gpuCooked)
	                                                                 : reader.open(fullPath);
	if (!opened)
	{
		// The most-reported "why is my asset not there" path: the reference is
		// fine, the file simply is not where the content root says it should be.
		HE_LOG_ERROR(Asset, "Cannot load asset '%s': no readable .hasset at '%s'",
		             relativePath.c_str(), fullPath.c_str());
		return HE::UUID();
	}

	const HE::UUID id = parseAndRegisterAsset(relativePath, fullPath, reader);
	if (id == HE::UUID{})
		HE_LOG_ERROR(Asset, "Asset '%s' opened but could not be parsed or registered",
		             relativePath.c_str());
	else
		HE_LOG_DEBUG(Asset, "Loaded asset '%s'", relativePath.c_str());
	return id;
}

// ─── Load interest (who still wants an in-flight load) ────────────────────────
ContentManager::LoadRequester ContentManager::LoadRequester::from(const HE::AsyncLoadOptions& options)
{
	LoadRequester r;
	r.priority = options.priority;
	if (options.cancel.cancellable()) r.tokens.push_back(options.cancel);
	else                              r.pinned = true;
	return r;
}

void ContentManager::LoadInterest::join(const LoadRequester& r)
{
	std::lock_guard<std::mutex> lock(m);
	if (r.pinned) who.pinned = true;
	if (static_cast<int>(r.priority) < static_cast<int>(who.priority))
	{
		who.priority = r.priority;
		// Already queued (a prefetch asked at Low, the camera now needs it): the lane
		// it was queued in is not changed by the field above.
		for (const HE::JobHandle& j : jobs) j.promote(who.priority);
	}
	if (who.pinned || r.tokens.empty()) return;
	// Drop tokens that are already cancelled, so an asset re-requested by every
	// streamed-in-and-out zone does not grow this list forever. Never leaves it
	// empty: the joining tokens come next.
	who.tokens.erase(std::remove_if(who.tokens.begin(), who.tokens.end(),
	                                [](const HE::CancelToken& t) { return t.cancelled(); }),
	                 who.tokens.end());
	// And no duplicates: a scene with 10 000 meshes sharing one material asks
	// for it 10 000 times under the same token.
	for (const HE::CancelToken& t : r.tokens)
		if (std::find(who.tokens.begin(), who.tokens.end(), t) == who.tokens.end())
			who.tokens.push_back(t);
}

bool ContentManager::LoadInterest::stale() const
{
	std::lock_guard<std::mutex> lock(m);
	if (who.pinned || who.tokens.empty()) return false;
	for (const HE::CancelToken& t : who.tokens)
		if (!t.cancelled()) return false;
	return true;
}

ContentManager::LoadRequester ContentManager::LoadInterest::snapshot() const
{
	std::lock_guard<std::mutex> lock(m);
	return who;
}

// ─── loadAssetAsync ───────────────────────────────────────────────────────────
void ContentManager::loadAssetAsync(const std::string& relativePath,
                                     std::function<void(HE::UUID)> callback)
{
	loadPathAsync(relativePath, std::move(callback), LoadRequester::from({}));
}

void ContentManager::loadAssetAsync(const std::string& relativePath,
                                     std::function<void(HE::UUID)> callback,
                                     const HE::AsyncLoadOptions& options)
{
	loadPathAsync(relativePath, std::move(callback), LoadRequester::from(options));
}

void ContentManager::loadPathAsync(const std::string& relativePath,
                                    std::function<void(HE::UUID)> callback,
                                    const LoadRequester& requester)
{
	if (const auto loaded = m_pathToUUID.find(relativePath); loaded != m_pathToUUID.end())
	{
		if (callback) callback(loaded->second);
		return;
	}

	// Packed build: a path that only exists in a mounted pak streams by UUID (the
	// worker-thread disk read below would fail — there's no loose file).
	if (const auto it = m_pakPathIndex.find(relativePath); it != m_pakPathIndex.end())
	{
		loadUuidAsync(it->second, std::move(callback), requester);
		return;
	}

	{
		std::unique_lock<std::mutex> lock(m_pendingMutex);
		if (m_pendingPaths.count(relativePath))
		{
			// Already in flight — coalesce, but count this requester in: the job
			// must not be dropped while it still wants the asset.
			if (const auto it = m_loadInterest.find(relativePath); it != m_loadInterest.end())
				it->second->join(requester);
			return;
		}
		m_pendingPaths.insert(relativePath);
		m_pendingProgress[relativePath] = std::make_shared<AsyncProgress>();
	}

	auto interest = std::make_shared<LoadInterest>();
	interest->join(requester);
	m_loadInterest[relativePath] = interest;
	launchPathLoad(relativePath, resolveAbsolutePath(relativePath), std::move(callback),
	               std::move(interest));
}

namespace {

// Worker side of a finished read: split the .hasset into its chunks here and
// drop the flat copy, so pollAsyncResults on the main thread starts at the
// parse. Null when the bytes are no .hasset; they stay put, and the main thread
// rejects them as before.
std::shared_ptr<HAsset::Reader> splitChunks(std::vector<uint8_t>& bytes)
{
	auto reader = std::make_shared<HAsset::Reader>();
	if (!reader->openData(bytes)) return nullptr;
	std::vector<uint8_t>().swap(bytes);
	return reader;
}

// …and a static mesh's body parsed there too, the bulk of what registering one costs (vertex arrays, sections,
// detail levels). Null for every other type.
std::shared_ptr<StaticMeshAsset> preparseMesh(const HAsset::Reader* reader, const std::string& relativePath)
{
	if (!reader || static_cast<HE::AssetType>(reader->assetType()) != HE::AssetType::StaticMesh) return nullptr;
	auto mesh = std::make_shared<StaticMeshAsset>();
	readStaticMeshBody(*reader, *mesh, relativePath);
	return mesh;
}

// Above this many decoded-but-unregistered bytes a background (Low) load does not
// start: it waits for the main thread to take results. 256 MB holds a few hundred
// typical assets, far more than the 16-per-frame poll drains in a second, and is
// small enough that a world jump cannot pile the whole request list into RAM.
constexpr std::uint64_t kAsyncBacklogBytes = 256ull << 20;
// …but never for longer than this: a process that does not poll must not freeze a worker.
constexpr auto kAsyncBacklogMaxWait = std::chrono::seconds(10);

// The synthetic m_pendingPaths key of a UUID-addressed load, e.g. "pak://12-34":
// `scheme` keeps it apart from real relative paths and from the other scheme.
std::string uuidCoalesceKey(const char* scheme, HE::UUID id)
{
	return std::string(scheme) + std::to_string(id.hi) + "-" + std::to_string(id.lo);
}

} // namespace

// The result goes to the sink, its size to the backlog (under the sink's mutex, so
// the main thread never sees the entry without its bytes).
void ContentManager::pushAsyncResult(AsyncSink& sink, AsyncResult&& result)
{
	std::unique_lock<std::mutex> lock(sink.mutex);
	sink.backlogBytes.fetch_add(result.bytes, std::memory_order_relaxed);
	sink.results.push(std::move(result));
}

// Top of a background job's body: hold back while the main thread has a pile of
// results to work through. Only Low loads wait — an asset someone needs now
// (promoted, or asked for at a higher priority) goes through — and only while the
// load is still wanted.
void ContentManager::awaitBacklogRoom(AsyncSink& sink, const LoadInterest& interest)
{
	if (sink.backlogBytes.load(std::memory_order_relaxed) < kAsyncBacklogBytes) return;
	HE_PROFILE_SCOPE_N("AssetBacklogWait");
	const auto until = std::chrono::steady_clock::now() + kAsyncBacklogMaxWait;
	for (;;)
	{
		if (sink.backlogBytes.load(std::memory_order_relaxed) < kAsyncBacklogBytes) return;
		if (interest.snapshot().priority != HE::JobPriority::Low) return;
		if (interest.stale() || std::chrono::steady_clock::now() >= until) return;
		std::unique_lock<std::mutex> lock(sink.mutex);
		sink.drained.wait_for(lock, std::chrono::milliseconds(20), [&] {
			return sink.backlogBytes.load(std::memory_order_relaxed) < kAsyncBacklogBytes;
		});
	}
}

void ContentManager::launchPathLoad(const std::string& relativePath, const std::string& fullPath,
                                     std::function<void(HE::UUID)> callback,
                                     std::shared_ptr<LoadInterest> interest)
{
	std::shared_ptr<AsyncProgress> progress;
	{
		std::unique_lock<std::mutex> lock(m_pendingMutex);
		auto& cell = m_pendingProgress[relativePath];
		if (!cell) cell = std::make_shared<AsyncProgress>();
		cell->bytesRead.store(0, std::memory_order_relaxed);   // a relaunch starts over
		cell->bytesTotal.store(0, std::memory_order_relaxed);
		progress = cell;
	}

	HE::JobDesc desc;
	desc.name     = "AssetLoad";
	desc.kind     = HE::JobKind::Io;   // a blocking file read, plus a cheap split
	desc.priority = interest->snapshot().priority;
	desc.stale    = [interest] { return interest->stale(); };
	// Dropped before it started: still report, or the coalesce key would stay in
	// m_pendingPaths forever and swallow every later request for this asset.
	desc.onCancelled = [relativePath, fullPath, sink = m_asyncSink, cb = callback]
	{
		AsyncResult result;
		result.relativePath = relativePath;
		result.fullPath     = fullPath;
		result.callback     = cb;
		result.cancelled    = true;
		pushAsyncResult(*sink, std::move(result));
	};

	// Captures the sink, the progress cell and the interest, never `this` — the
	// job may outlive this ContentManager.
	HE::JobHandle handle = globalPool().schedule([relativePath, fullPath, sink = m_asyncSink, progress, interest,
	                       cb = std::move(callback)]() mutable
	{
		awaitBacklogRoom(*sink, *interest);
		AsyncResult result;
		result.relativePath = relativePath;
		result.fullPath     = fullPath;
		result.callback     = std::move(cb);

		// A big loose RGBA8 texture array is read as the GPU wants it when the editor asked for that
		// (GpuArrayCook.h): the cooked file from the cache, or encoded here on the worker, once.
		const bool gpuCooked = HE::readGpuCookedArray(fullPath, result.fileBytes);
		std::ifstream f;
		if (!gpuCooked) f.open(fullPath, std::ios::binary | std::ios::ate);
		if (gpuCooked)
		{
			progress->bytesTotal.store(result.fileBytes.size(), std::memory_order_relaxed);
			progress->bytesRead.store(result.fileBytes.size(), std::memory_order_relaxed);
			result.bytes = result.fileBytes.size();
			result.asset = splitChunks(result.fileBytes);
			result.mesh  = preparseMesh(result.asset.get(), relativePath);
		}
		else if (f)
		{
			// Read in blocks rather than in one istreambuf_iterator gulp: the caller
			// gets a live byte count (asyncProgress → the editor's progress bar for a
			// heavy mesh), and a sized single allocation beats the iterator's repeated
			// grow-and-copy on a several-hundred-megabyte asset.
			const std::streamoff end = f.tellg();
			const std::uint64_t total = end > 0 ? static_cast<std::uint64_t>(end) : 0;
			progress->bytesTotal.store(total, std::memory_order_relaxed);
			f.seekg(0, std::ios::beg);
			result.fileBytes.resize(static_cast<size_t>(total));
			constexpr std::uint64_t kBlock = 4ull << 20; // 4 MiB
			std::uint64_t done = 0;
			while (done < total)
			{
				// A several-hundred-megabyte read is worth abandoning half-way when
				// everyone who wanted it has gone.
				if (done > 0 && interest->stale())
				{
					result.cancelled = true;
					std::vector<uint8_t>().swap(result.fileBytes);
					break;
				}
				const std::uint64_t n = std::min(kBlock, total - done);
				if (!f.read(reinterpret_cast<char*>(result.fileBytes.data() + done),
				            static_cast<std::streamsize>(n)))
				{
					result.fileBytes.resize(static_cast<size_t>(done + (std::uint64_t)f.gcount()));
					break;
				}
				done += n;
				progress->bytesRead.store(done, std::memory_order_relaxed);
			}
			if (result.fileBytes.empty() && !result.cancelled) result.failed = true;
			result.bytes = result.fileBytes.size();   // before the split empties it
			if (!result.failed && !result.cancelled) result.asset = splitChunks(result.fileBytes);
			result.mesh = preparseMesh(result.asset.get(), relativePath);
		}
		else
		{
			result.failed = true;
		}

		pushAsyncResult(*sink, std::move(result));
	}, std::move(desc));
	{
		std::lock_guard<std::mutex> lock(interest->m);
		interest->jobs.assign(1, std::move(handle));
	}
}

// ─── pollAsyncResults ─────────────────────────────────────────────────────────
std::vector<HE::UUID> ContentManager::pollAsyncResults(size_t maxRegistrations)
{
	return pollAsyncResults(maxRegistrations, 0.0);
}

std::vector<HE::UUID> ContentManager::pollAsyncResults(size_t maxRegistrations, double budgetMs)
{
	// Drain remote-materialization completions FIRST, on this (main) thread —
	// see registerRemoteAsset()/loadAssetAsync(UUID)'s remote branch and
	// RemoteReadySink's comment in the header for why this cannot happen inside
	// materialize's own completion callback. A success re-enters loadAssetAsync,
	// which now resolves through the normal (just-updated) disk registry and
	// queues a real async read — that read's own AsyncResult surfaces on a LATER
	// pollAsyncResults() call, not this one. That needs the count of completed
	// jobs taken HERE, before the drain re-queues anything: a worker can finish
	// a small file before this function reaches the loop below (seen on Linux CI,
	// test_landscape_reload), and "the next call" would silently become "this one".
	size_t available = 0;
	{
		// Meshes held back for their material and texture (below) queue again once those are in. Checked outside
		// the sink's lock: the check may start loads.
		std::vector<AsyncResult> again;
		for (size_t i = 0; i < m_meshesWaiting.size();)
		{
			if (!meshDepsReady(m_meshesWaiting[i])) { ++i; continue; }
			again.push_back(std::move(m_meshesWaiting[i]));
			m_meshesWaiting.erase(m_meshesWaiting.begin() + static_cast<std::ptrdiff_t>(i));
		}
		std::unique_lock<std::mutex> lock(m_asyncSink->mutex);
		for (AsyncResult& r : again)
		{
			m_asyncSink->backlogBytes.fetch_add(r.bytes, std::memory_order_relaxed);
			m_asyncSink->results.push(std::move(r));
		}
		available = m_asyncSink->results.size();
	}
	{
		std::vector<PendingRemoteReady> remoteReady;
		{
			std::lock_guard<std::mutex> lock(m_remoteReadySink->mutex);
			remoteReady.swap(m_remoteReadySink->ready);
		}
		for (auto& r : remoteReady)
		{
			{
				std::unique_lock<std::mutex> lock(m_pendingMutex);
				m_pendingPaths.erase(r.coalesceKey);
			}
			if (r.success)
			{
				m_diskRegistry[r.id] = r.relativePath;
				m_remoteAssets.erase(r.id);
				m_remoteByPath.erase(r.relativePath);
				m_remoteArrived.insert(r.relativePath);
				// A file appeared under an EngineContent root: whoever remembered the
				// path as "not there" (a renderer's graph-texture miss, Thema 210) looks
				// once more. Costs one fresh file index per download.
				noteContentChanged();
				loadAssetAsync(r.id, r.callback);
			}
			else if (r.callback)
			{
				r.callback(HE::UUID{});
			}
		}
	}

	// Take completed jobs one at a time, so the clock can stop the drain between
	// two of them; leave the rest queued so a burst is spread over frames
	// (registration/parse runs on this thread). Only what was queued when the
	// call began: results that land meanwhile (a dependency expandFrontier just
	// asked for) wait for the next call, as they always have. Dropped loads parse
	// nothing and do not count against the budget.
	using Clock = std::chrono::steady_clock;
	const Clock::time_point start = Clock::now();
	size_t toRegister = 0;
	size_t handled    = 0;

	std::vector<HE::UUID> registered;
	for (; available > 0 && toRegister < maxRegistrations; --available)
	{
		if (budgetMs > 0.0 && toRegister > 0 &&
		    std::chrono::duration<double, std::milli>(Clock::now() - start).count() >= budgetMs)
			break;
		AsyncResult r;
		{
			std::unique_lock<std::mutex> lock(m_asyncSink->mutex);
			if (m_asyncSink->results.empty()) break;
			r = std::move(m_asyncSink->results.front());
			m_asyncSink->results.pop();
			m_asyncSink->backlogBytes.fetch_sub(r.bytes, std::memory_order_relaxed);
		}
		m_asyncSink->drained.notify_all();   // a Low load held back by the backlog may start
		++handled;
		if (!r.cancelled) ++toRegister;

		std::shared_ptr<LoadInterest> interest;
		if (const auto it = m_loadInterest.find(r.relativePath); it != m_loadInterest.end())
			interest = it->second;

		if (r.cancelled)
		{
			// The job gave up because nobody wanted the asset any more. Someone may
			// have asked again since (a zone streamed out and straight back in):
			// then start it over under the same key instead of failing them.
			if (interest && !interest->stale())
			{
				if (r.pakId != HE::UUID{})
				{
					if (launchPakLoad(r.pakId, r.relativePath, r.callback, interest))
					{
						++m_asyncPollStats.restarted;
						continue;
					}
				}
				else
				{
					launchPathLoad(r.relativePath, r.fullPath, r.callback, interest);
					++m_asyncPollStats.restarted;
					continue;
				}
			}
			++m_asyncPollStats.dropped;
			{
				std::unique_lock<std::mutex> lock(m_pendingMutex);
				m_pendingPaths.erase(r.relativePath);
				m_pendingProgress.erase(r.relativePath);
			}
			m_loadInterest.erase(r.relativePath);
			HE_LOG_DEBUG(Asset, "Async load of '%s' dropped: no requester wants it any more",
			             r.relativePath.c_str());
			if (r.callback) r.callback(HE::UUID{});
			continue;
		}

		// A streamed static or skeletal mesh arrives together with its material and that material's base texture: a renderer
		// that met it first would load them on the frame's path, or draw it grey for a few frames. Its load stays
		// pending (isAsyncPending, coalescing) while it waits.
		const bool skeletal = r.asset && static_cast<HE::AssetType>(r.asset->assetType()) == HE::AssetType::SkeletalMesh;
		if ((r.mesh || skeletal) && !meshDepsReady(r))
		{
			m_meshesWaiting.push_back(std::move(r));
			continue;
		}

		{
			std::unique_lock<std::mutex> lock(m_pendingMutex);
			m_pendingPaths.erase(r.relativePath);
			m_pendingProgress.erase(r.relativePath); // the worker's cell dies with it
		}
		m_loadInterest.erase(r.relativePath);

		HE::UUID id;
		if (!r.failed && (r.asset || !r.fileBytes.empty()))
		{
			// Normally split on the worker already (splitChunks); a blob that did
			// not split there gets the same check here and fails it the same way.
			HAsset::Reader local;
			HAsset::Reader* split = r.asset.get();
			if (!split && local.openData(r.fileBytes)) split = &local;
			if (split)
			{
				HAsset::Reader& reader = *split;
				// Register under the asset's REAL embedded META path, not the
				// synthetic "pak://hi-lo" coalesce key, so a path-based resolver
				// (loadAsset(materialPath)) hits the m_pathToUUID cache instead of
				// falling through to a disk read that fails in a pak-only build.
				std::string registerPath = r.relativePath;
				if (registerPath.rfind("pak://", 0) == 0)
				{
					if (const auto* meta = reader.findChunk(HAsset::CHUNK_META))
					{
						HE::UUID mid; std::string mname, mpath;
						if (readMetaChunk(*meta, reader.header().version, mid, mname, mpath) && !mpath.empty())
							registerPath = mpath;
					}
				}
				id = parseAndRegisterAsset(registerPath, r.fullPath, reader, r.mesh.get());
			}
		}

		if (id != HE::UUID{})
		{
			registered.push_back(id);
			// Reference-graph frontier: stream this asset's baked UUID dependencies
			// (mesh→material, material→textures) so the closure loads with pure UUID
			// traversal — no path lookups. No-op for loose assets (empty ref UUIDs).
			// The dependencies are wanted by whoever wanted this asset, no longer.
			expandFrontier(id, interest ? interest->snapshot() : LoadRequester::from({}));
			// A material that was downloaded (not merely read from disk): the instances
			// registered while it was still remote could not derive anything from it —
			// their sync returned early — so they follow it now.
			if (!m_remoteArrived.empty() && m_remoteArrived.erase(r.relativePath)
			    && assetType(id) == HE::AssetType::Material)
				syncMaterialInstancesOf(r.relativePath);
		}
		++(id != HE::UUID{} ? m_asyncPollStats.registered : m_asyncPollStats.failed);
		if (r.callback) r.callback(id);
	}
	m_asyncPollStats.lastPollMs      = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
	m_asyncPollStats.lastPollHandled = handled;
	m_asyncPollStats.lastPollLeft    = available;
	return registered;
}

// Resident, or never coming (no pak or file knows it, its load failed): either way the mesh need not wait. Asks
// for what is missing (residentOrRequest).
// Their loads are wanted by whoever wanted the mesh, like the frontier's; a mesh nobody wants any more waits for nothing.
bool ContentManager::meshDepsReady(const AsyncResult& r)
{
	const auto it = m_loadInterest.find(r.relativePath);
	if (it != m_loadInterest.end() && it->second->stale()) return true;
	const LoadRequester who = it != m_loadInterest.end() ? it->second->snapshot() : LoadRequester::from({});
	// A static mesh's refs come from its worker-parsed body; a skeletal mesh is parsed here on the main thread, so its
	// material refs and section table are read from the chunks (gpu-driven step 9: no load on the frame's path either).
	HE::UUID materialId; std::string materialPath; std::vector<MeshSection> sections;
	if (r.mesh) { materialId = r.mesh->materialId; materialPath = r.mesh->materialPath; sections = r.mesh->sections; }
	else if (r.asset)
	{
		const HAsset::Reader& reader = *r.asset;
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MREF)) { size_t o=0; HAsset::Reader::readString(c->data,o,materialPath); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MRFU)) { size_t o=0; HAsset::Reader::readPOD(c->data,o,materialId.hi); HAsset::Reader::readPOD(c->data,o,materialId.lo); }
		if (const auto* c = reader.findChunk(HAsset::CHUNK_MSEC)) HE::decodeMeshSections(c->data, sections);
	}
	// Every material the mesh draws with (its own and each section's) and every texture those sample: the base
	// texture and the graph's project textures. Each is resident, or loading (wait), or never coming (go anyway).
	bool ready = true;
	const auto need = [&](HE::UUID id, const std::string& path) {
		bool pending = false;
		const HE::UUID got = residentOrRequest(id, path, &pending, who);
		if (got == HE::UUID{} && pending) ready = false;
		return got;
	};
	const auto material = [&](HE::UUID id, const std::string& path) {
		const MaterialAsset* mat = getMaterial(need(id, path));
		if (!mat) return;
		need(mat->textureIds.empty() ? HE::UUID{} : mat->textureIds[0], mat->texturePaths.empty() ? std::string{} : mat->texturePaths[0]);
		const size_t n = std::max(mat->graphTextureIds.size(), mat->graphTexturePaths.size());
		for (size_t i = 0; i < n; ++i)
			need(i < mat->graphTextureIds.size() ? mat->graphTextureIds[i] : HE::UUID{},
			     i < mat->graphTexturePaths.size() ? mat->graphTexturePaths[i] : std::string{});
	};
	material(materialId, materialPath);
	for (const MeshSection& sec : sections)
		if (!sec.materialPath.empty() || sec.materialId != HE::UUID{}) material(sec.materialId, sec.materialPath);
	return ready;
}

// ─── isAsyncPending ───────────────────────────────────────────────────────────
bool ContentManager::isAsyncPending(const std::string& relativePath) const
{
	std::unique_lock<std::mutex> lock(m_pendingMutex);
	return m_pendingPaths.count(relativePath) > 0;
}

bool ContentManager::isLoadPending(HE::UUID id) const
{
	std::string key;
	if (m_pakResidency.count(id)) key = uuidCoalesceKey("pak://", id);
	else if (const auto d = m_diskRegistry.find(id); d != m_diskRegistry.end()) key = d->second;
	else return false;
	std::unique_lock<std::mutex> lock(m_pendingMutex);
	return m_pendingPaths.count(key) > 0;
}

uint64_t ContentManager::storedBytes(HE::UUID id) const
{
	if (const auto p = m_pakResidency.find(id); p != m_pakResidency.end())
		return m_mounts[p->second].reader ? m_mounts[p->second].reader->entrySize(id) : 0;
	const auto d = m_diskRegistry.find(id);
	if (d == m_diskRegistry.end()) return 0;
	if (m_storedBytesEpoch != m_contentEpoch) { m_storedBytes.clear(); m_storedBytesEpoch = m_contentEpoch; }
	const auto [it, fresh] = m_storedBytes.try_emplace(id, 0);
	if (fresh)
	{
		std::error_code ec;
		const auto bytes = std::filesystem::file_size(resolveAbsolutePath(d->second), ec);
		if (!ec) it->second = static_cast<uint64_t>(bytes);
	}
	return it->second;
}

size_t ContentManager::asyncInFlightCount() const
{
	std::unique_lock<std::mutex> lock(m_pendingMutex);
	return m_pendingPaths.size();
}

std::vector<std::string> ContentManager::asyncInFlightPaths(size_t max) const
{
	std::vector<std::string> paths;
	{
		std::unique_lock<std::mutex> lock(m_pendingMutex);
		paths.assign(m_pendingPaths.begin(), m_pendingPaths.end());
	}
	// Sorted before cut, so the same loads show from frame to frame rather than
	// whichever the hash set happens to hand out first. Only the first `max` have
	// to be in order (the keys of a set are distinct, so the cut is unambiguous).
	const size_t keep = std::min(max, paths.size());
	std::partial_sort(paths.begin(), paths.begin() + static_cast<std::ptrdiff_t>(keep), paths.end());
	paths.resize(keep);
	return paths;
}

// ─── asyncProgress ────────────────────────────────────────────────────────────
bool ContentManager::asyncProgress(const std::string& relativePath,
                                    std::uint64_t& bytesRead, std::uint64_t& bytesTotal) const
{
	std::shared_ptr<AsyncProgress> cell;
	{
		std::unique_lock<std::mutex> lock(m_pendingMutex);
		const auto it = m_pendingProgress.find(relativePath);
		if (it == m_pendingProgress.end()) return false;
		cell = it->second; // keep it alive past the lock
	}
	bytesRead  = cell->bytesRead.load(std::memory_order_relaxed);
	bytesTotal = cell->bytesTotal.load(std::memory_order_relaxed);
	return true;
}

// ─── loadAssetAsync (by UUID, from a mounted pak) ─────────────────────────────
void ContentManager::loadAssetAsync(HE::UUID id, std::function<void(HE::UUID)> callback)
{
	loadUuidAsync(id, std::move(callback), LoadRequester::from({}));
}

void ContentManager::loadAssetAsync(HE::UUID id, std::function<void(HE::UUID)> callback,
                                     const HE::AsyncLoadOptions& options)
{
	loadUuidAsync(id, std::move(callback), LoadRequester::from(options));
}

void ContentManager::loadUuidAsync(HE::UUID id, std::function<void(HE::UUID)> callback,
                                    const LoadRequester& requester)
{
	if (isLoaded(id))
	{
		if (callback) callback(id);
		return;
	}

	const auto it = m_pakResidency.find(id);
	if (it == m_pakResidency.end())
	{
		// Not in any mounted pak — fall back to loose content on disk via the
		// registry (async path-based load; coalesced by path).
		if (const auto d = m_diskRegistry.find(id); d != m_diskRegistry.end())
		{
			// The file this entry names may have been removed since it was indexed (a stale cached
			// copy the sync dropped). When the manifest can bring it back, forget the entry and take
			// the remote route below instead of failing a load that can never succeed.
			std::error_code ec;
			if (!m_remoteAssets.count(id) || std::filesystem::exists(resolveAbsolutePath(d->second), ec))
			{
				loadPathAsync(d->second, std::move(callback), requester);
				return;
			}
			m_diskRegistry.erase(d);
		}
		// A remote-only EngineContent asset (see registerRemoteAsset): materialize
		// it first, then load it the normal way. Coalesced by the same synthetic-key
		// mechanism as the pak branch below, on its own "remote://" namespace so it
		// cannot collide with a pak UUID or a real relative path.
		if (const auto r = m_remoteAssets.find(id); r != m_remoteAssets.end())
		{
			const std::string coalesceKey = uuidCoalesceKey("remote://", id);
			{
				std::unique_lock<std::mutex> lock(m_pendingMutex);
				if (m_pendingPaths.count(coalesceKey))
				{
					// Already materializing — like the pak branch, this caller's
					// callback is not chained; it can retry or poll isLoaded().
					if (callback) callback(HE::UUID{});
					return;
				}
				m_pendingPaths.insert(coalesceKey);
			}

			const std::string relativePath = r->second.relativePath;
			const auto&       materialize  = r->second.materialize;
			// Captures the sink, never `this` — materialize's completion can fire
			// long after this ContentManager is gone (a network download outlives a
			// closed project). See RemoteReadySink's comment in the header.
			auto sink = m_remoteReadySink;
			materialize([sink, id, relativePath, coalesceKey, callback](bool success)
			{
				std::lock_guard<std::mutex> lock(sink->mutex);
				sink->ready.push_back(PendingRemoteReady{ id, relativePath, coalesceKey, success, callback });
			});
			return;
		}
		if (callback) callback(HE::UUID{}); // unknown UUID
		return;
	}
	// Coalesce by a synthetic per-UUID key so it shares the pending set with the
	// path-based overload without colliding with real relative paths.
	const std::string coalesceKey = uuidCoalesceKey("pak://", id);
	{
		std::unique_lock<std::mutex> lock(m_pendingMutex);
		if (m_pendingPaths.count(coalesceKey))
		{
			// Already in flight: join it (see loadPathAsync).
			if (const auto in = m_loadInterest.find(coalesceKey); in != m_loadInterest.end())
				in->second->join(requester);
			return;
		}
		m_pendingPaths.insert(coalesceKey);
	}

	auto interest = std::make_shared<LoadInterest>();
	interest->join(requester);
	m_loadInterest[coalesceKey] = interest;
	launchPakLoad(id, coalesceKey, std::move(callback), std::move(interest));
}

bool ContentManager::launchPakLoad(HE::UUID id, const std::string& coalesceKey,
                                    std::function<void(HE::UUID)> callback,
                                    std::shared_ptr<LoadInterest> interest)
{
	const auto it = m_pakResidency.find(id);
	if (it == m_pakResidency.end()) return false;   // unmounted since: caller fails it
	const MountedPak& mount = m_mounts[it->second];

	// Capture everything the worker needs by value — it must not touch the shared
	// mount reader (single ifstream, not thread-safe), so it opens its own. With
	// the mount's table of contents: reading and hashing the whole table again in
	// every job made streaming a pak quadratic in its entry count (Thema 153).
	const std::string       path = mount.path;
	const bool              enc  = mount.encrypted;
	std::array<uint8_t, 32> key  = mount.key;
	std::shared_ptr<const HpakReader::Toc> toc = mount.reader->sharedToc();

	// Two jobs, as the read and the decode wait for different things: the read (Io
	// kind, limited separately) for the disk, the decode (decrypt + decompress, an
	// ordinary CPU job) for a core. One job doing both held a worker through the
	// whole read, so a Low cap's worth of slow reads left nobody to decode what
	// had been read. The read hands the stored bytes over in `stage`.
	struct PakStage
	{
		HpakReader::StoredEntry stored;
		bool                    read    = false;   // stored holds the entry
		bool                    stopped = false;   // nobody wanted it any more
		// Neither read nor stopped: the pak could not be opened/read, or the read threw.
	};
	auto stage = std::make_shared<PakStage>();

	HE::JobDesc readDesc;
	readDesc.name     = "AssetReadPak";
	readDesc.kind     = HE::JobKind::Io;
	readDesc.priority = interest->snapshot().priority;
	readDesc.stale    = [interest] { return interest->stale(); };
	// No onCancelled here: a read dropped before it started cancels the decode job
	// behind it, and that one reports for both.
	HE::JobHandle readJob = globalPool().schedule([id, path, toc, stage, sink = m_asyncSink, interest]
	{
		awaitBacklogRoom(*sink, *interest);
		// Worker-local, safe for concurrent reads across jobs. A package replaced
		// on disk since the mount no longer matches the shared table: then read
		// the new one in full, as every job did before.
		try
		{
			HpakReader reader;
			if (reader.openShared(path, toc) || reader.open(path))
				stage->read = reader.readStoredStoppable(
					id, stage->stored, [&interest] { return interest->stale(); }, &stage->stopped);
		}
		catch (const std::exception& e)
		{
			HE_LOG_ERROR(Pak, "Reading a package entry threw: %s", e.what());
			stage->read = false;
		}
	}, std::move(readDesc));

	HE::JobDesc desc;
	desc.name     = "AssetLoadPak";
	desc.priority = interest->snapshot().priority;
	desc.after    = { readJob };
	desc.stale    = [interest] { return interest->stale(); };
	// Dropped before it started, or the read in front of it was: the key must come
	// back to be released, exactly as for a loose load.
	desc.onCancelled = [id, coalesceKey, sink = m_asyncSink, cb = callback]
	{
		AsyncResult result;
		result.relativePath = coalesceKey;
		result.callback     = cb;
		result.cancelled    = true;
		result.pakId        = id;
		pushAsyncResult(*sink, std::move(result));
	};

	// Captures the sink, never `this` — the job may outlive this ContentManager.
	// Once started it can still be dropped: the read asks the interest between
	// 4 MiB blocks, the decode before each decode step and between 4 MiB windows
	// of a zstd decode. A dropped load reports `cancelled`, so the coalesce key
	// comes back.
	HE::JobHandle handle = globalPool().schedule([id, enc, key, stage, coalesceKey, sink = m_asyncSink, interest,
	                       cb = std::move(callback)]() mutable
	{
		AsyncResult result;
		result.relativePath = coalesceKey;
		result.callback     = std::move(cb);
		result.pakId        = id;

		if (stage->read)
		{
			bool stopped = false;
			auto data = HpakReader::decodeStored(id, std::move(stage->stored), enc ? key.data() : nullptr,
			                                     [&interest] { return interest->stale(); }, &stopped);
			if (!data.empty())
			{
				result.fileBytes = std::move(data); // decoded .hasset
				result.bytes     = result.fileBytes.size();
				result.asset     = splitChunks(result.fileBytes);
				result.mesh      = preparseMesh(result.asset.get(), result.relativePath);
			}
			else if (stopped) result.cancelled = true;
			else              result.failed    = true;
		}
		else if (stage->stopped) result.cancelled = true;
		else                     result.failed    = true;

		pushAsyncResult(*sink, std::move(result));
	}, std::move(desc));
	{
		std::lock_guard<std::mutex> lock(interest->m);
		interest->jobs.clear();
		interest->jobs.push_back(std::move(readJob));
		interest->jobs.push_back(std::move(handle));
	}
	return true;
}

// ─── registerRemoteAsset ───────────────────────────────────────────────────────
void ContentManager::registerRemoteAsset(HE::UUID id, std::string relativePath,
                                          std::function<void(std::function<void(bool)>)> materialize)
{
	// Already resolvable some other way — a real local/override/mounted file
	// always wins, and there is nothing for a materializer to add.
	if (isLoaded(id)) return;
	if (const auto d = m_diskRegistry.find(id); d != m_diskRegistry.end())
	{
		// The index only says what the folders held WHEN THEY WERE SCANNED. The EngineContent sync
		// removes a cached file the server has a newer copy of ("downloads again when it is used"),
		// often right after the startup scan: the id then still maps to a file that is gone, and
		// skipping the registration here left that asset with no way to ever be fetched — every
		// load of it ended in "Cannot load asset … no readable .hasset". Only a file that is really
		// there counts as resolvable.
		std::error_code ec;
		if (std::filesystem::exists(resolveAbsolutePath(d->second), ec)) return;
		m_diskRegistry.erase(d);
	}

	RemoteAssetEntry entry;
	m_remoteByPath[relativePath] = id;
	entry.relativePath = std::move(relativePath);
	entry.materialize   = std::move(materialize);
	m_remoteAssets[id]  = std::move(entry);
}

// ─── Remote references ───────────────────────────────────────────────────────
bool ContentManager::requestRemotePath(const std::string& path)
{
	if (m_remoteByPath.empty()) return false;
	const auto it = m_remoteByPath.find(path);
	if (it == m_remoteByPath.end() || !m_remoteAssets.count(it->second)) return false;
	// A real local, override or cached file always wins over the remote copy.
	std::error_code ec;
	if (std::filesystem::exists(resolveAbsolutePath(path), ec)) return false;
	loadAssetAsync(it->second);   // coalesced: asking again while it downloads is a no-op
	return true;
}

bool ContentManager::graphFunctionsReady(const std::string& nodeGraphJson)
{
	if (m_remoteByPath.empty()) return true;   // nothing is remote: the old behaviour exactly
	HE::MaterialGraph g;
	if (!HE::materialGraphFromJson(nodeGraphJson, g)) return true;
	bool ready = true;
	for (const HE::MatGraphNode& n : g.nodes)
		if (n.type == HE::MatNodeType::FunctionCall && !n.s.empty() && !isLoaded(n.s))
			if (requestRemotePath(n.s)) ready = false;
	return ready;
}

void ContentManager::prefetchRemoteReferences(HE::UUID id)
{
	if (m_remoteAssets.empty()) return;
	// Collected first, requested after: a request can touch the asset pools this reads.
	std::vector<std::string> paths;
	std::vector<HE::UUID>    ids;
	auto path = [&](const std::string& p) { if (!p.empty()) paths.push_back(p); };
	auto uid  = [&](HE::UUID u)           { if (u != HE::UUID{}) ids.push_back(u); };
	auto sections = [&](const auto* a)
	{
		path(a->materialPath); uid(a->materialId);
		for (const MeshSection& s : a->sections) { path(s.materialPath); uid(s.materialId); }
	};
	switch (assetType(id))
	{
	case HE::AssetType::Material:
		if (const MaterialAsset* m = getMaterial(id))
		{
			path(m->shaderPath);          uid(m->shaderId);
			path(m->parentMaterialPath);
			for (const std::string& p : m->texturePaths)      path(p);
			for (HE::UUID t : m->textureIds)                  uid(t);
			for (const std::string& p : m->graphTexturePaths) path(p);
			for (HE::UUID t : m->graphTextureIds)             uid(t);
			// The functions the graph calls (a FunctionCall stores the asset's path).
			if (!m->nodeGraphJson.empty())
			{
				HE::MaterialGraph g;
				if (HE::materialGraphFromJson(m->nodeGraphJson, g))
					for (const HE::MatGraphNode& n : g.nodes)
						if (n.type == HE::MatNodeType::FunctionCall) path(n.s);
			}
		}
		break;
	case HE::AssetType::StaticMesh:   if (const auto* a = getStaticMesh(id))   sections(a); break;
	case HE::AssetType::SkeletalMesh: if (const auto* a = getSkeletalMesh(id)) sections(a); break;
	default: break;
	}
	for (const std::string& p : paths) requestRemotePath(p);
	for (HE::UUID u : ids)
		if (m_remoteAssets.count(u) && !isLoaded(u)) loadAssetAsync(u);
}

// ─── forgetDiskAsset ─────────────────────────────────────────────────────────
bool ContentManager::forgetDiskAsset(HE::UUID id)
{
	return m_diskRegistry.erase(id) > 0;
}

// ─── streamMountedAssets ──────────────────────────────────────────────────────
size_t ContentManager::streamMountedAssets(const std::unordered_set<HE::UUID>& exclude)
{
	// Reserved pak entries are NOT streamable assets: the asset path index, the
	// asset TYPE index, the scene index and the user-type index are JSON metadata
	// blobs read directly by their known UUID (via readMountedEntry), never parsed
	// as .hasset — as is the packed GameInstance graph. Streaming any of them would
	// burn an async job on a guaranteed parse failure. EVERY reserved name from
	// ProjectExporter.h belongs in this list; kTypeIndexEntry was missing and only
	// went unnoticed because the exporter omits it for a project without any
	// Struct/Enum/SaveGameTemplate asset. (kSceneIndexEntry mirrors
	// HE::impl::scene::kSceneIndexEntry.)
	const HE::UUID assetIdx = sceneUuidForPath(kAssetPathIndexEntry);
	const HE::UUID typeIdx  = sceneUuidForPath(kAssetTypeIndexEntry);
	const HE::UUID sceneIdx = sceneUuidForPath(kSceneIndexEntry);
	const HE::UUID userTypes = sceneUuidForPath(kTypeIndexEntry);
	const HE::UUID giIdx    = sceneUuidForPath(kGameInstanceEntry);
	size_t submitted = 0;
	for (const auto& [id, mountIdx] : m_pakResidency)
	{
		(void)mountIdx;
		if (isLoaded(id) || exclude.count(id) ||
		    id == assetIdx || id == typeIdx || id == sceneIdx ||
		    id == userTypes || id == giIdx) continue;
		loadAssetAsync(id);
		++submitted;
	}
	return submitted;
}

// ─── Dual-mode reference resolution ───────────────────────────────────────────
const MaterialAsset* ContentManager::resolveMaterialRef(HE::UUID bakedId, const std::string& path)
{
	if (bakedId != HE::UUID{})
	{
		ensureResident(bakedId);          // no-op when already streamed in
		return getMaterial(bakedId);
	}
	if (!path.empty())
		return getMaterial(loadAsset(path)); // editor / loose-content fallback
	return nullptr;
}

HE::UUID ContentManager::residentOrRequest(HE::UUID bakedId, const std::string& path, bool* pending)
{
	return residentOrRequest(bakedId, path, pending, LoadRequester::from({}));
}

HE::UUID ContentManager::residentOrRequest(HE::UUID bakedId, const std::string& path, bool* pending,
                                           const LoadRequester& who)
{
	if (pending) *pending = false;
	if (bakedId != HE::UUID{})
	{
		if (isLoaded(bakedId)) return bakedId;
		// An id whose load failed once is not asked again: it would start a job every frame.
		if (m_peekMissingIds.count(bakedId)) return HE::UUID{};
		auto failed = [this, bakedId](HE::UUID got) { if (got == HE::UUID{}) m_peekMissingIds.insert(bakedId); };
		if (m_pakResidency.count(bakedId))                                    loadUuidAsync(bakedId, failed, who);
		else if (const std::string p = pathForId(bakedId); !p.empty())       { if (!isAsyncPending(p)) loadPathAsync(p, failed, who); }
		else                                                                  return HE::UUID{};   // nothing knows it
		if (pending) *pending = true;
		return HE::UUID{};
	}
	if (path.empty()) return HE::UUID{};
	if (const auto it = m_pathToUUID.find(path); it != m_pathToUUID.end()) return it->second;
	if (m_peekMissing.count(path)) return HE::UUID{};
	if (!isAsyncPending(path))
		loadPathAsync(path, [this, path](HE::UUID id) { if (id == HE::UUID{}) m_peekMissing.insert(path); }, who);
	if (pending) *pending = true;
	return HE::UUID{};
}

// The three auto landscape arrays must be exactly as deep: the material takes V = depth / 4 from
// each array on its own, so an Albedo array of 13 slices beside a 5-slice Normal array would pair
// a grass variant with another layer's normal map. They are written together by landscape_tex_gen;
// a mixed set (a stale download, a half-copied folder) is reported once, by the renderer's own
// path to the texture, so all five backends say it the same way.
static void noteLandscapeArrayDepth(const std::string& path, const TextureAsset* t)
{
	if (!t || t->layers == 0) return;
	// One set per texture group: Forest's arrays are checked against each other, not against Mountains'.
	static std::atomic<uint32_t> depth[HE::kAutoLandscapeGroupCount][3] = {};
	static std::atomic<bool> warned[HE::kAutoLandscapeGroupCount] = {};
	int i = 0;
	const int g = HE::autoLandscapeGroupOfArray(path.c_str(), &i);
	if (g < 0) return;
	depth[g][i].store(t->layers);
	const uint32_t a = depth[g][0].load(), b = depth[g][1].load(), c = depth[g][2].load();
	if (a && b && c && (a != b || b != c) && !warned[g].exchange(true))
		HE_LOG_WARN(Asset, "Auto landscape arrays (%s) differ in depth (Albedo %u, Normal %u, Mask %u slices): "
		            "the variants of a layer will not line up across the maps",
		            HE::kAutoLandscapeGroups[g].name, a, b, c);
}

const TextureAsset* ContentManager::resolveTextureRef(HE::UUID bakedId, const std::string& path)
{
	if (bakedId != HE::UUID{})
	{
		ensureResident(bakedId);
		return getTexture(bakedId);
	}
	if (!path.empty())
	{
		const TextureAsset* t = getTexture(loadAsset(path));
		noteLandscapeArrayDepth(path, t);
		return t;
	}
	return nullptr;
}

// ─── expandFrontier (reference-graph closure via baked UUID refs) ─────────────
void ContentManager::expandFrontier(HE::UUID id, const LoadRequester& requester)
{
	auto enqueue = [&](HE::UUID dep) {
		// loadUuidAsync itself skips already-resident + non-mounted UUIDs and
		// coalesces duplicates, so this is safe to call unconditionally.
		if (dep != HE::UUID{} && !isLoaded(dep)) loadUuidAsync(dep, {}, requester);
	};
	// A mesh pulls its own material AND every section's — a two-material glTF
	// streams both, not just the one MRFU names (which is section 0's anyway).
	auto enqueueMeshRefs = [&](const auto* a) {
		if (!a) return;
		enqueue(a->materialId);
		for (const MeshSection& s : a->sections) enqueue(s.materialId);
	};
	switch (assetType(id))
	{
	case HE::AssetType::StaticMesh:
		enqueueMeshRefs(getStaticMesh(id));
		break;
	case HE::AssetType::SkeletalMesh:
		enqueueMeshRefs(getSkeletalMesh(id));
		break;
	case HE::AssetType::Material:
		if (const auto* a = getMaterial(id))
		{
			enqueue(a->shaderId);
			for (HE::UUID t : a->textureIds) enqueue(t);
		}
		break;
	case HE::AssetType::Sequence:
		// The clips and sounds a cutscene plays: a scene names only the sequence
		// (SceneSystems::collectAssetRefs), and a clip still streaming when its
		// section comes up is an actor that does not move.
		if (const auto* a = getSequence(id))
		{
			std::vector<HE::UUID> refs;
			HE::sequenceAssetRefs(*a, refs);
			for (HE::UUID r : refs) enqueue(r);
		}
		break;
	case HE::AssetType::LandscapeFoliageLayer:
		// The meshes and materials the rules name: applying the set needs them,
		// and the set itself is only requested when something wants to apply it.
		if (const auto* a = getLandscapeFoliageLayer(id))
		{
			std::vector<HE::UUID> refs;
			HE::landscapeFoliageLayerAssetRefs(*a, refs);
			for (HE::UUID r : refs) enqueue(r);
		}
		break;
	default:
		break;
	}
}

// ─── readMountedEntry (raw, non-asset payload) ────────────────────────────────
std::vector<uint8_t> ContentManager::readMountedEntry(HE::UUID id)
{
	const auto it = m_pakResidency.find(id);
	if (it == m_pakResidency.end()) return {};
	MountedPak& mount = m_mounts[it->second];
	if (!mount.reader) return {};
	return mount.reader->readEntry(id, mount.encrypted ? mount.key.data() : nullptr);
}

std::function<std::vector<uint8_t>()> ContentManager::detachedMountedEntryReader(HE::UUID id) const
{
	const auto it = m_pakResidency.find(id);
	if (it == m_pakResidency.end()) return {};
	const MountedPak& mount = m_mounts[it->second];
	if (!mount.reader) return {};
	// By value, like launchPakLoad: the function must not reach back into this.
	return [id, path = mount.path, enc = mount.encrypted, key = mount.key,
	        toc = mount.reader->sharedToc()]
	{
		HpakReader reader;
		if (!reader.openShared(path, toc) && !reader.open(path)) return std::vector<uint8_t>{};
		return reader.readEntry(id, enc ? key.data() : nullptr);
	};
}

// ─── saveAsset ────────────────────────────────────────────────────────────────
// The chunk encoding of every savable type, shared by saveAsset (the asset's own
// file) and writeAssetTo (a copy somewhere else). False for a type with no
// encoding here — nothing has been written at that point.
static bool encodeAssetChunks(RuntimeAsset& asset, HAsset::Writer& w)
{
	// META chunk — common to all
	{ auto m = buildMetaChunk(asset); w.addChunk(HAsset::CHUNK_META, m.data(), m.size()); }
	// A mesh's level index straight after META: the disk scan reads the two and stops.
	// Only with the levels' files beside it, so a level is never named without its geometry.
	if (asset.type == HE::AssetType::StaticMesh)
		if (const auto& a = static_cast<const StaticMeshAsset&>(asset); !a.lods.empty() && a.lodBlobs.size() == a.lods.size())
		{ auto b = HE::encodeMeshLodIndex(a.lods); w.addChunk(HAsset::CHUNK_MLDI, b.data(), b.size()); }

	switch (asset.type)
	{
	case HE::AssetType::StaticMesh:
	{
		auto& a = static_cast<StaticMeshAsset&>(asset);
		{ std::vector<uint8_t> b; HAsset::Writer::appendString(b,a.materialPath); w.addChunk(HAsset::CHUNK_MREF,b.data(),b.size()); }
		// MSEC only when the asset carries a table: an in-memory mesh without one
		// saves byte-for-byte as before sections existed, and loads back as the
		// one section it always was.
		if (!a.sections.empty())
		{ auto b = HE::encodeMeshSections(a.sections); w.addChunk(HAsset::CHUNK_MSEC,b.data(),b.size()); }
		// MBKE only when a switch differs from its default, so an untouched mesh
		// saves byte-for-byte as before the bake switches existed.
		if (a.bake != MeshBakeSettings{})
		{ const uint8_t b = a.bake.toByte(); w.addChunk(HAsset::CHUNK_MBKE,&b,1); }
		{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.indices);    w.addChunk(HAsset::CHUNK_INDX,b.data(),b.size()); }
		if (a.cooked)
		{
			// Round-trip the cooked form (its SoA arrays are empty) — defensive:
			// the editor edits loose (raw) assets, but never lose geometry here.
			std::vector<uint8_t> b;
			HAsset::Writer::appendPOD(b, a.vertexCount);
			for (int i = 0; i < 3; ++i) HAsset::Writer::appendPOD(b, a.boundsMin[i]);
			for (int i = 0; i < 3; ++i) HAsset::Writer::appendPOD(b, a.boundsMax[i]);
			HAsset::Writer::appendVec(b, a.interleaved);
			w.addChunk(HAsset::CHUNK_MVBO, b.data(), b.size());
		}
		else
		{
			{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.vertices); w.addChunk(HAsset::CHUNK_VERT,b.data(),b.size()); }
			{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.normals);  w.addChunk(HAsset::CHUNK_NORM,b.data(),b.size()); }
			{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.uvs);      w.addChunk(HAsset::CHUNK_TEXC,b.data(),b.size()); }
		}
		if (!a.lods.empty() && a.lodBlobs.size() == a.lods.size())
		{ auto b = HE::encodeMeshLodBlobs(a.lodBlobs); w.addChunk(HAsset::CHUNK_MLOD,b.data(),b.size()); }
		// A head without its pages is never written as CLOD (it would read as a DAG with empty pages): back as CLDH.
		if (a.clustersOff) w.addChunk(HAsset::CHUNK_CLOD, nullptr, 0);
		else if (a.clustersDerived) {}
		else if (!a.clusters.empty() && a.clusterPages.empty()) w.addChunk(HAsset::CHUNK_CLOD, a.clusters.data(), a.clusters.size());
		else if (!a.clusters.empty())
		{ auto b = HE::encodeClusterHead(a.clusters, a.clusterPages); w.addChunk(HAsset::CHUNK_CLDH, b.data(), b.size()); }
		break;
	}
	case HE::AssetType::SkeletalMesh:
	{
		auto& a = static_cast<SkeletalMeshAsset&>(asset);
		{ std::vector<uint8_t> b; HAsset::Writer::appendString(b,a.materialPath); w.addChunk(HAsset::CHUNK_MREF,b.data(),b.size()); }
		if (!a.sections.empty()) // same rule as the static mesh above
		{ auto b = HE::encodeMeshSections(a.sections); w.addChunk(HAsset::CHUNK_MSEC,b.data(),b.size()); }
		{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.vertices);    w.addChunk(HAsset::CHUNK_VERT,b.data(),b.size()); }
		{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.indices);     w.addChunk(HAsset::CHUNK_INDX,b.data(),b.size()); }
		{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.normals);     w.addChunk(HAsset::CHUNK_NORM,b.data(),b.size()); }
		{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.uvs);         w.addChunk(HAsset::CHUNK_TEXC,b.data(),b.size()); }
		{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.boneIDs);     w.addChunk(HAsset::CHUNK_BONE,b.data(),b.size()); }
		{ std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.boneWeights); w.addChunk(HAsset::CHUNK_BWGT,b.data(),b.size()); }
		if (!a.skeleton.empty())
		{
			std::vector<uint8_t> b;
			HAsset::Writer::appendPOD(b, static_cast<uint32_t>(a.skeleton.size()));
			for (const auto& j : a.skeleton)
			{
				HAsset::Writer::appendString(b, j.name);
				HAsset::Writer::appendPOD(b, j.parent);
				for (float f : j.inverseBindMatrix) HAsset::Writer::appendPOD(b, f);
			}
			w.addChunk(HAsset::CHUNK_SKEL, b.data(), b.size());
		}
		if (!a.clusters.empty()) w.addChunk(HAsset::CHUNK_CLOD, a.clusters.data(), a.clusters.size());
		break;
	}
	case HE::AssetType::Texture:
	{
		auto& a = static_cast<TextureAsset&>(asset);
		{ std::vector<uint8_t> b; HAsset::appendTextureHeader(b,a.width,a.height,a.channels);
		  HAsset::Writer::appendPOD(b, a.mipLevels);
		  HAsset::Writer::appendPOD(b, static_cast<uint8_t>(a.format));
		  HAsset::Writer::appendPOD(b, static_cast<uint8_t>(a.srgb ? 1 : 0));
		  // Array slice count only for arrays: a 2D texture keeps its exact old bytes.
		  if (a.layers > 1) HAsset::Writer::appendPOD(b, a.layers);
		  w.addChunk(HAsset::CHUNK_TXMI,b.data(),b.size()); }
		w.addChunk(HAsset::CHUNK_PIXL, a.data.data(), a.data.size());
		if (!a.sliceMeans.empty())
		{
			std::vector<uint8_t> b; HAsset::Writer::appendVec(b, a.sliceMeans);
			w.addChunk(HAsset::CHUNK_TXSM, b.data(), b.size());
		}
		break;
	}
	case HE::AssetType::Material:
	{
		// ⚠ FIELD-SYNCHRONISED WITH rewriteRefsForPack's MTRL branch (HpakWriter.cpp):
		// the packer re-serializes this chunk by walking the field order below to find
		// byte offsets (it copies the scalar tail verbatim rather than parsing it).
		// Adding/removing/reordering a field here without mirroring it there makes the
		// packer cut at the wrong offsets — packed materials then lose params or their
		// WPO vertex body, silently (all reads are bounds-checked and just stop early).
		auto& a = static_cast<MaterialAsset&>(asset);
		std::vector<uint8_t> b; HAsset::Writer::appendString(b,a.shaderPath); HAsset::Writer::appendVec(b,a.texturePaths);
		HAsset::Writer::appendPOD(b,a.baseColor[0]); HAsset::Writer::appendPOD(b,a.baseColor[1]); HAsset::Writer::appendPOD(b,a.baseColor[2]);
		HAsset::Writer::appendPOD(b,a.metallic); HAsset::Writer::appendPOD(b,a.roughness);
		HAsset::Writer::appendPOD(b,a.opacity);
		HAsset::Writer::appendString(b,a.customShaderFragGlsl); // optional custom shader (back-compatible tail)
		HAsset::Writer::appendString(b,a.nodeGraphJson);        // optional node graph (source of truth)
		HAsset::Writer::appendPOD(b,static_cast<uint32_t>(a.shaderParamData.size()));
		for (float f : a.shaderParamData) HAsset::Writer::appendPOD(b,f); // exposed params (HeParams)
		HAsset::Writer::appendVec(b,a.graphTexturePaths);                 // node-graph textures (paths)
		HAsset::Writer::appendVec(b,a.graphParamNames);                   // param names (slot order)
		HAsset::Writer::appendVec(b,a.graphParamTypes);                   // param widget kinds (slot order)
		HAsset::Writer::appendVec(b,a.graphParamMinMax);                  // slider ranges (2/slot)
		HAsset::Writer::appendVec(b,a.graphParamGroups);                  // panel groups
		HAsset::Writer::appendVec(b,a.graphParamTooltips);                // hover help
		HAsset::Writer::appendString(b,a.parentMaterialPath);             // instance parent
		HAsset::Writer::appendVec(b,a.instanceOverriddenParams);          // overridden slots (names)
		HAsset::Writer::appendVec(b,a.instanceSwitchNames);               // switch overrides…
		HAsset::Writer::appendVec(b,a.instanceSwitchValues);              // …(name + 0/1)
		HAsset::Writer::appendPOD(b,a.blendMode);                         // blend mode
		HAsset::Writer::appendString(b,a.customShaderVertGlsl);           // WPO vertex body
		HAsset::Writer::appendVec(b,a.graphLayerNames);                   // landscape paint layers
		// Deferred G-buffer fragment variant — post-v9 tail, which the packer
		// (HpakWriter's MTRL branch) copies byte-verbatim into shipped paks, so
		// packaged games can build the G-buffer pipeline without the node graph.
		HAsset::Writer::appendString(b,a.customShaderGBufGlsl);
		// GI-hit approximation (matGraphApproxSurface) — packaged materials
		// (graph stripped) keep their reflected colour through this tail.
		for (int k = 0; k < 3; ++k) HAsset::Writer::appendPOD(b,a.approxBaseColor[k]);
		for (int k = 0; k < 3; ++k) HAsset::Writer::appendPOD(b,a.approxEmissive[k]);
		HAsset::Writer::appendPOD(b,a.approxBaseColorSlot);
		HAsset::Writer::appendPOD(b,a.approxEmissiveSlot);
		HAsset::Writer::appendPOD(b,a.approxMetallic);
		HAsset::Writer::appendPOD(b,a.approxRoughness);
		// Landscape layer split — lets a terrain's GI hit weight the layers by its
		// own paint instead of settling for their average.
		for (int i = 0; i < 4; ++i)
			for (int k = 0; k < 3; ++k) HAsset::Writer::appendPOD(b,a.approxLayerColor[i][k]);
		HAsset::Writer::appendPOD(b,a.approxLayerCount);
		// Tessellation displacement body — after the approx block, which the packer
		// re-folds and then copies everything behind it verbatim, so this ships too.
		HAsset::Writer::appendString(b,a.customShaderDispGlsl);
		// Landscape foliage set — behind the displacement body, so the packer's
		// verbatim copy of everything after the approx block ships it too.
		HAsset::Writer::appendPOD(b,a.foliageSetId.hi);
		HAsset::Writer::appendPOD(b,a.foliageSetId.lo);
		// Translucent sort priority — the last field, so the packer's verbatim tail copy ships it.
		HAsset::Writer::appendPOD(b,a.sortPriority);
		w.addChunk(HAsset::CHUNK_MTRL,b.data(),b.size());
		break;
	}
	case HE::AssetType::Scene:
	{
		auto& a = static_cast<SceneAsset&>(asset);
		std::vector<uint8_t> b; HAsset::Writer::appendVec(b,a.objectPaths);
		w.addChunk(HAsset::CHUNK_SCNE,b.data(),b.size());
		break;
	}
	case HE::AssetType::Script:
	{
		auto& a = static_cast<ScriptAsset&>(asset);
		w.addChunk(HAsset::CHUNK_SRC, a.sourceCode.data(), a.sourceCode.size());
		const uint8_t lang = static_cast<uint8_t>(a.language);
		w.addChunk(HAsset::CHUNK_SLNG, &lang, 1);
		break;
	}
	case HE::AssetType::MaterialFunction:
	{
		auto& a = static_cast<MaterialFunctionAsset&>(asset);
		w.addChunk(HAsset::CHUNK_MGRF, a.nodeGraphJson.data(), a.nodeGraphJson.size());
		break;
	}
	case HE::AssetType::Widget:
	{
		auto& a = static_cast<UIWidgetAsset&>(asset);
		w.addChunk(HAsset::CHUNK_UIWT, a.treeJson.data(), a.treeJson.size());
		if (!a.graphJson.empty())
			w.addChunk(HAsset::CHUNK_UIWG, a.graphJson.data(), a.graphJson.size());
		break;
	}
	case HE::AssetType::HorizonCodeClass:
	{
		auto& a = static_cast<HorizonCodeClassAsset&>(asset);
		if (!a.graphJson.empty())
			w.addChunk(HAsset::CHUNK_HCGR, a.graphJson.data(), a.graphJson.size());
		if (!a.baseClass.empty())
			w.addChunk(HAsset::CHUNK_HCBC, a.baseClass.data(), a.baseClass.size());
		if (!a.componentBlob.empty())
			w.addChunk(HAsset::CHUNK_HCCP, a.componentBlob.data(), a.componentBlob.size());
		if (!a.nativeClass.empty())
		{
			const std::string v = a.nativeClass + "\n" + a.nativeHeader;
			w.addChunk(HAsset::CHUNK_HCNC, v.data(), v.size());
		}
		break;
	}
	case HE::AssetType::InputAction:
	{
		auto& a = static_cast<InputActionAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_IACT, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::InputMappingContext:
	{
		auto& a = static_cast<InputMappingContextAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_IMAP, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::ParticleSystem:
	{
		auto& a = static_cast<ParticleGraphAsset&>(asset);
		w.addChunk(HAsset::CHUNK_PTGR, a.nodeGraphJson.data(), a.nodeGraphJson.size());
		break;
	}
	case HE::AssetType::AnimatorStateMachine:
	{
		auto& a = static_cast<AnimatorStateMachineAsset&>(asset);
		w.addChunk(HAsset::CHUNK_ASMG, a.graphJson.data(), a.graphJson.size());
		// Only when there is one — an absent chunk is how every asset written
		// before the sync graph existed keeps loading unchanged.
		if (!a.syncGraphJson.empty())
			w.addChunk(HAsset::CHUNK_ASSY, a.syncGraphJson.data(), a.syncGraphJson.size());
		break;
	}
	case HE::AssetType::StructType:
	{
		auto& a = static_cast<StructTypeAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_STDF, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::EnumType:
	{
		auto& a = static_cast<EnumTypeAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_ENDF, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::SaveGameTemplate:
	{
		auto& a = static_cast<SaveGameTemplateAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_SGTP, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::Theme:
	{
		auto& a = static_cast<ThemeAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_THEM, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::BoneMask:
	{
		auto& a = static_cast<BoneMaskAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_BMSK, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::CameraShake:
	{
		auto& a = static_cast<CameraShakeAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_CSHK, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::BlendSpace:
	{
		auto& a = static_cast<BlendSpaceAsset&>(asset);
		if (!a.json.empty())
			w.addChunk(HAsset::CHUNK_BLSP, a.json.data(), a.json.size());
		break;
	}
	case HE::AssetType::Audio:
	{
		auto& a = static_cast<AudioAsset&>(asset);
		{
			std::vector<uint8_t> b;
			HAsset::Writer::appendPOD(b,a.sampleRate); HAsset::Writer::appendPOD(b,a.channels);
			// Third field is new; old readers stop after channels (readPOD is bounds-checked).
			HAsset::Writer::appendPOD(b, static_cast<int32_t>(a.encoding));
			w.addChunk(HAsset::CHUNK_AUMI,b.data(),b.size());
		}
		uint32_t dataChunk = HAsset::CHUNK_PCMD;
		switch (a.encoding)
		{
		case AudioEncoding::Vorbis: dataChunk = HAsset::CHUNK_OGGD; break;
		case AudioEncoding::Mp3:    dataChunk = HAsset::CHUNK_MP3D; break;
		case AudioEncoding::Flac:   dataChunk = HAsset::CHUNK_FLCD; break;
		case AudioEncoding::PCM16:  break;
		}
		w.addChunk(dataChunk, a.audioData.data(), a.audioData.size());
		// Only when something was edited: an untouched clip keeps the exact
		// chunk list it had before edits existed.
		if (!a.edit.isDefault())
		{
			const std::string text = a.edit.toChunkText();
			w.addChunk(HAsset::CHUNK_AUED, text.data(), text.size());
		}
		break;
	}
	case HE::AssetType::Font:
	{
		auto& a = static_cast<FontAsset&>(asset);
		{ std::vector<uint8_t> b; HAsset::Writer::appendPOD(b,a.size); w.addChunk(HAsset::CHUNK_FNTI,b.data(),b.size()); }
		w.addChunk(HAsset::CHUNK_FNTD, a.fontData.data(), a.fontData.size());
		break;
	}
	case HE::AssetType::Shader:
	{
		auto& a = static_cast<ShaderAsset&>(asset);
		w.addChunk(HAsset::CHUNK_SRC, a.sourceCode.data(), a.sourceCode.size());
		break;
	}
	case HE::AssetType::Prefab:
	{
		// Written unconditionally, like Audio's PCMD: a prefab whose blob went
		// missing is not a smaller prefab, it is an entity subtree that spawns
		// nothing — and an empty chunk says so on the next load instead of the
		// file quietly keeping whatever bytes it had before.
		auto& a = static_cast<PrefabAsset&>(asset);
		w.addChunk(HAsset::CHUNK_PFAB, a.data.data(), a.data.size());
		break;
	}
	case HE::AssetType::AnimationClip:
	{
		auto& a = static_cast<AnimationClipAsset&>(asset);
		std::vector<uint8_t> b;
		HAsset::Writer::appendPOD(b, a.duration);
		HAsset::Writer::appendPOD(b, static_cast<uint32_t>(a.channels.size()));
		for (const auto& ch : a.channels)
		{
			HAsset::Writer::appendPOD(b, ch.jointIndex);
			HAsset::Writer::appendPOD(b, static_cast<uint8_t>(ch.path));
			HAsset::Writer::appendVec(b, ch.times);
			HAsset::Writer::appendVec(b, ch.values);
		}
		w.addChunk(HAsset::CHUNK_ANIM, b.data(), b.size());

		std::vector<uint8_t> n;
		HAsset::Writer::appendPOD(n, static_cast<uint8_t>(a.hasRootMotion ? 1 : 0));
		HAsset::Writer::appendPOD(n, static_cast<uint32_t>(a.notifies.size()));
		for (const auto& nf : a.notifies)
		{
			HAsset::Writer::appendString(n, nf.name);
			HAsset::Writer::appendPOD(n, nf.time);
			HAsset::Writer::appendPOD(n, nf.duration);
		}
		w.addChunk(HAsset::CHUNK_ANOT, n.data(), n.size());
		break;
	}
	case HE::AssetType::PropertyAnimClip:
	{
		// Written even when empty, so a clip whose tracks were all removed
		// reads back as an empty clip of that length rather than a stub.
		auto& a = static_cast<PropertyAnimClipAsset&>(asset);
		std::vector<uint8_t> b;
		HAsset::Writer::appendPOD(b, a.duration);
		HAsset::Writer::appendPOD(b, static_cast<uint32_t>(a.channels.size()));
		for (const auto& ch : a.channels)
		{
			HAsset::Writer::appendPOD(b, static_cast<uint8_t>(ch.target));
			HAsset::Writer::appendVec(b, ch.times);
			HAsset::Writer::appendVec(b, ch.values);
		}
		w.addChunk(HAsset::CHUNK_PANM, b.data(), b.size());
		break;
	}
	case HE::AssetType::Sequence:
	{
		// Written even when empty, for the clip's reason: a sequence whose tracks
		// were all removed keeps its length and bindings rather than turning back
		// into a stub.
		const std::string text = HE::sequenceToJson(static_cast<SequenceAsset&>(asset));
		w.addChunk(HAsset::CHUNK_SEQU, text.data(), text.size());
		break;
	}
	case HE::AssetType::LandscapeFoliageLayer:
	{
		// Written even when empty, like the sequence: a set whose entries were all
		// removed keeps its description and scale rather than turning into a stub.
		const std::string text =
			HE::landscapeFoliageLayerToJson(static_cast<LandscapeFoliageLayerAsset&>(asset));
		w.addChunk(HAsset::CHUNK_LFOL, text.data(), text.size());
		break;
	}
	default:
		return false;
	}
	return true;
}

// Encode + write, without the notification and without the log line: the part
// saveAsset and writeAssetTo have in common.
static bool writeAssetFile(RuntimeAsset& asset, const std::string& fullPath)
{
	// First write of a fresh asset — mint its permanent identity now so the
	// META chunk never hits disk without one.
	if (asset.id == HE::UUID{})
		asset.id = HE::UUID::generate();

	HAsset::Writer w;
	if (!encodeAssetChunks(asset, w)) return false;

	// The override location (Content/Engine/<rest>) may not exist yet on the
	// first save of a given engine default — unlike ordinary project saves,
	// which are always into an already-browsed (thus already-existing) folder.
	{
		std::error_code ec;
		std::filesystem::create_directories(std::filesystem::path(fullPath).parent_path(), ec);
	}
	return w.write(fullPath, static_cast<uint16_t>(asset.type));
}

std::vector<uint8_t> HE::encodeAssetBytes(RuntimeAsset& asset)
{
	if (asset.id == HE::UUID{}) asset.id = HE::UUID::generate();
	HAsset::Writer w;
	if (!encodeAssetChunks(asset, w)) return {};
	return w.toBytes(static_cast<uint16_t>(asset.type));
}

bool ContentManager::writeAssetTo(RuntimeAsset& asset, const std::string& fullPath) const
{
	if (fullPath.empty()) return false;
	if (!writeAssetFile(asset, fullPath))
	{
		HE_LOG_WARN(Asset, "Could not write a copy of asset '%s' to '%s'",
		            asset.path.c_str(), fullPath.c_str());
		return false;
	}
	HE_LOG_DEBUG(Asset, "Wrote a copy of asset '%s' to '%s'", asset.path.c_str(), fullPath.c_str());
	return true;
}

// The two halves of a save that HE::saveAssetFile shares with saveAsset: the export
// gate, and the write with its log lines.
static bool saveRefusedByExport(const RuntimeAsset& asset)
{
	// An export is reading the project's files (ProjectWriteGate.h). The edit stays
	// in memory — the asset is still dirty and saves once the export is over.
	if (!HE::ProjectWriteGate::refuse("save this asset")) return false;
	HE_LOG_INFO(Asset, "ContentManager: not saving '%s' — an export is running", asset.path.c_str());
	return true;
}

static bool writeAssetFileLogged(RuntimeAsset& asset, const std::string& fullPath)
{
	if (!writeAssetFile(asset, fullPath))
	{
		// Losing a save silently is the worst possible failure mode in an editor.
		HE_LOG_ERROR(Asset, "Failed to write asset '%s' to '%s' — the change was NOT saved",
		             asset.path.c_str(), fullPath.c_str());
		return false;
	}
	HE_LOG_INFO(Asset, "Saved asset '%s' (type %u) to '%s'",
	            asset.path.c_str(), static_cast<unsigned>(static_cast<uint16_t>(asset.type)), fullPath.c_str());
	return true;
}

bool HE::saveAssetFile(RuntimeAsset& asset, const std::string& contentRoot)
{
	if (saveRefusedByExport(asset)) return false;
	// resolveSavePath of a manager without an engine content root.
	return writeAssetFileLogged(asset, contentRoot + "/" + asset.path);
}

bool ContentManager::saveAsset(RuntimeAsset& asset)
{
	if (saveRefusedByExport(asset)) return false;
	const std::string fullPath = resolveSavePath(asset.path);
	if (!m_engineContentRoot.empty() && asset.path.rfind(kEnginePrefix, 0) == 0 && !isEngineContentDevMode())
		HE_LOG_INFO(Asset, "%s",
			("ContentManager: '" + asset.path + "' is an engine default — saved a project-local copy to " + fullPath).c_str());

	if (!writeAssetFileLogged(asset, fullPath)) return false;
	noteContentChanged();   // may be the file somebody looked for and did not find

	// What was just written IS the loaded copy, so pollHotReload must not take it
	// for an outside edit: that unloaded, re-parsed and re-invalidated the asset
	// after every save (CORE-204). Stat the file the poll stats, which for an
	// "Engine/" path is not always the one written (resolveAbsolutePath vs
	// resolveSavePath). Only paths the poll already watches: a freshly created
	// asset was never watched, and starting now would change what it reloads.
	if (auto watched = m_pathMtime.find(asset.path); watched != m_pathMtime.end())
	{
		std::error_code ec;
		const auto mtime = std::filesystem::last_write_time(resolveAbsolutePath(asset.path), ec);
		if (!ec) watched->second = mtime;
	}

	// Tell whoever is listening that this asset's bytes changed. Fired only on a
	// successful write, so a collaboration session never publishes a save that
	// did not happen. ContentManager itself stays unaware of who listens.
	if (m_onAssetSaved) m_onAssetSaved(asset.path, fullPath);
	// A mesh's detail levels follow what was saved: the slots they draw with (a slot
	// edit on the base is a slot edit on every level). Last, because registering a
	// level that was not yet may move the pool `asset` lives in.
	if (asset.type == HE::AssetType::StaticMesh && getStaticMesh(asset.id) == &asset)
		registerMeshLods(asset.id);
	return true;
}

// ─── Shader-variant chunk codecs (PSHD / PPSD) ───────────────────────────────
// The single source of truth for the precompiled-shader byte layout, shared by
// the exporter (encode) and the runtime loader above (decode). Material (PSHD)
// and particle (PPSD) variants have identical wire shapes and differ only in the
// C++ type they carry (see MaterialShaderVariant / ParticleShaderVariant in
// Assets.h), so one template serves both — a layout change stays in one place.
namespace
{
// Does this variant type carry a UI vertex? Material does (A3b — one variant serves the
// mesh and the UI path), Particle does not. Detected instead of specialised so the two
// codecs stay ONE function: the layout lives in one place, which is the point of the
// template.
template<typename Variant>
inline constexpr bool kHasUIVertex = requires(Variant v) { v.uiVertex; };
// …and the clustered-lighting pair (Thema 117)? Material only, detected the same way.
template<typename Variant>
inline constexpr bool kHasClustered = requires(Variant v) { v.fragmentClustered; v.vertexClustered; };
// …and the deferred G-buffer fragment + the instanced vertex twins? Material only.
template<typename Variant>
inline constexpr bool kHasGBuffer = requires(Variant v) { v.fragmentGBuffer; v.vertexInstanced; v.vertexInstancedClustered; };

// A record grew a field, and the record is repeated — so a reader that stops early
// mis-parses everything AFTER it, not just the tail. Hence a version, and hence it is
// written where an old blob can never be mistaken for it: v1 starts with the variant
// COUNT, and encode returns {} for an empty list, so a leading 0 is impossible in v1
// and marks "versioned header follows".
constexpr uint8_t kShaderVariantVersionMark = 0;
// v2 = + uiVertex per record. v3 = + a TAIL after the last record holding each
// record's clustered pair (fragmentClustered, vertexClustered) in record order — a
// tail rather than two more per-record strings so a v2 reader, which walks the
// records and stops, still parses a v3 blob correctly (it just never sees the tail).
// v4 = + a second tail after the clustered one: each record's fragmentGBuffer,
// vertexInstanced and vertexInstancedClustered, in record order. A v3 reader stops
// after its own tail and never sees it.
constexpr uint8_t kShaderVariantVersion     = 4;

template<typename Variant>
std::vector<uint8_t> encodeShaderVariants(const std::vector<Variant>& vars)
{
	// No variants → no blob, so the exporter's `if (!pshd.empty())` guard skips the
	// chunk entirely (rather than baking a count-0 PSHD that decodes to nothing).
	if (vars.empty()) return {};
	std::vector<uint8_t> b;
	if constexpr (kHasUIVertex<Variant>)
	{
		HAsset::Writer::appendPOD(b, kShaderVariantVersionMark);
		HAsset::Writer::appendPOD(b, kShaderVariantVersion);
	}
	const size_t count = std::min<size_t>(vars.size(), 255);
	HAsset::Writer::appendPOD(b, static_cast<uint8_t>(count));
	for (size_t i = 0; i < count; ++i)
	{
		const auto& v = vars[i];
		HAsset::Writer::appendPOD(b, v.backend);
		HAsset::Writer::appendString(b, v.vertex);
		HAsset::Writer::appendString(b, v.fragment);
		if constexpr (kHasUIVertex<Variant>) HAsset::Writer::appendString(b, v.uiVertex);
	}
	if constexpr (kHasClustered<Variant>)
		for (size_t i = 0; i < count; ++i)
		{
			HAsset::Writer::appendString(b, vars[i].fragmentClustered);
			HAsset::Writer::appendString(b, vars[i].vertexClustered);
		}
	if constexpr (kHasGBuffer<Variant>)
		for (size_t i = 0; i < count; ++i)
		{
			HAsset::Writer::appendString(b, vars[i].fragmentGBuffer);
			HAsset::Writer::appendString(b, vars[i].vertexInstanced);
			HAsset::Writer::appendString(b, vars[i].vertexInstancedClustered);
		}
	return b;
}

template<typename Variant>
std::vector<Variant> decodeShaderVariants(const std::vector<uint8_t>& bytes)
{
	std::vector<Variant> out;
	size_t o = 0; uint8_t count = 0;
	if (!HAsset::Reader::readPOD(bytes, o, count)) return out;
	uint8_t version = 1;
	if (count == kShaderVariantVersionMark)
	{
		// Versioned header: the 0 was the mark, the real count follows the version.
		if (!HAsset::Reader::readPOD(bytes, o, version)) return out;
		if (!HAsset::Reader::readPOD(bytes, o, count))   return out;
	}
	out.reserve(count);
	for (uint8_t i = 0; i < count; ++i)
	{
		Variant v;
		if (!HAsset::Reader::readPOD(bytes, o, v.backend))     break;
		if (!HAsset::Reader::readString(bytes, o, v.vertex))   break;
		if (!HAsset::Reader::readString(bytes, o, v.fragment)) break;
		if constexpr (kHasUIVertex<Variant>)
		{
			// v1 paks simply have no UI vertex; the renderer then cross-compiles it,
			// exactly as it did before the field existed.
			if (version >= 2 && !HAsset::Reader::readString(bytes, o, v.uiVertex)) break;
		}
		out.push_back(std::move(v));
	}
	// Whether every tail so far was read whole: a torn one leaves `o` mid-record, and the
	// next tail would read garbage from there.
	bool tailsIntact = out.size() == count;
	if constexpr (kHasClustered<Variant>)
	{
		// v1/v2 paks have no tail: every clustered pair stays empty and the renderer
		// draws the plain fragment, as before. A torn tail leaves the rest empty too.
		// Indexed by out.size(), not count — the record loop may have stopped early.
		if (version >= 3 && tailsIntact)
			for (auto& v : out)
			{
				std::string frag, vert;
				if (!HAsset::Reader::readString(bytes, o, frag)) { tailsIntact = false; break; }
				if (!HAsset::Reader::readString(bytes, o, vert)) { tailsIntact = false; break; }
				v.fragmentClustered = std::move(frag);
				v.vertexClustered   = std::move(vert);
			}
	}
	if constexpr (kHasGBuffer<Variant>)
	{
		// v1..v3 paks have no G-buffer tail: the deferred path cross-compiles, as before.
		if (version >= 4 && tailsIntact)
			for (auto& v : out)
			{
				std::string gb, vi, vic;
				if (!HAsset::Reader::readString(bytes, o, gb))  break;
				if (!HAsset::Reader::readString(bytes, o, vi))  break;
				if (!HAsset::Reader::readString(bytes, o, vic)) break;
				v.fragmentGBuffer          = std::move(gb);
				v.vertexInstanced          = std::move(vi);
				v.vertexInstancedClustered = std::move(vic);
			}
	}
	return out;
}
} // namespace

namespace HE
{
std::vector<uint8_t> encodeMaterialShaderVariants(const std::vector<MaterialShaderVariant>& vars)
{ return encodeShaderVariants(vars); }
std::vector<MaterialShaderVariant> decodeMaterialShaderVariants(const std::vector<uint8_t>& bytes)
{ return decodeShaderVariants<MaterialShaderVariant>(bytes); }

// ─── Mesh sections (CHUNK_MSEC) ───────────────────────────────────────────────
bool meshSectionsCover(const std::vector<MeshSection>& sections, size_t indexCount)
{
	if (sections.empty()) return false;
	uint64_t next = 0;
	for (const MeshSection& s : sections)
	{
		if (s.indexOffset != next) return false;        // gap or overlap
		next += s.indexCount;
	}
	return next == indexCount;
}

std::vector<int32_t> lodSlotMap(const std::vector<MeshSection>& lodSections,
                                const std::vector<MeshSection>& lod0Sections)
{
	std::vector<int32_t> out(lodSections.size(), -1);
	for (size_t i = 0; i < lodSections.size(); ++i)
	{
		const MeshSection& s = lodSections[i];
		// By reference: the same baked id, or the same loose path. An empty
		// reference names nothing, so it cannot find a partner this way.
		for (size_t j = 0; j < lod0Sections.size() && out[i] < 0; ++j)
		{
			const MeshSection& t = lod0Sections[j];
			const bool sameId   = s.materialId != HE::UUID{} && s.materialId == t.materialId;
			const bool samePath = !s.materialPath.empty() && s.materialPath == t.materialPath;
			if (sameId || samePath) out[i] = static_cast<int32_t>(j);
		}
		// By position, while LOD0 has a slot there.
		if (out[i] < 0 && i < lod0Sections.size()) out[i] = static_cast<int32_t>(i);
	}
	return out;
}

std::vector<uint8_t> encodeMeshSections(const std::vector<MeshSection>& sections)
{
	std::vector<uint8_t> b;
	HAsset::Writer::appendPOD(b, static_cast<uint32_t>(sections.size()));
	for (const MeshSection& s : sections)
	{
		HAsset::Writer::appendPOD(b, s.indexOffset);
		HAsset::Writer::appendPOD(b, s.indexCount);
		HAsset::Writer::appendString(b, s.materialPath);
		HAsset::Writer::appendPOD(b, s.materialId.hi);
		HAsset::Writer::appendPOD(b, s.materialId.lo);
	}
	return b;
}

bool decodeMeshSections(const std::vector<uint8_t>& bytes, std::vector<MeshSection>& out)
{
	out.clear();
	size_t   o     = 0;
	uint32_t count = 0;
	if (!HAsset::Reader::readPOD(bytes, o, count)) return false;
	// Each entry is at least 4+4+4+8+8 bytes, so a count the chunk cannot hold
	// is rejected before it reserves anything.
	if (static_cast<uint64_t>(count) * 28 > bytes.size() - o) return false;
	out.reserve(count);
	for (uint32_t i = 0; i < count; ++i)
	{
		MeshSection s;
		if (!HAsset::Reader::readPOD(bytes, o, s.indexOffset))   return false;
		if (!HAsset::Reader::readPOD(bytes, o, s.indexCount))    return false;
		if (!HAsset::Reader::readString(bytes, o, s.materialPath)) return false;
		if (!HAsset::Reader::readPOD(bytes, o, s.materialId.hi)) return false;
		if (!HAsset::Reader::readPOD(bytes, o, s.materialId.lo)) return false;
		out.push_back(std::move(s));
	}
	return true;
}
std::vector<uint8_t> encodeMeshLodIndex(const std::vector<StaticMeshAsset::Lod>& lods)
{
	std::vector<uint8_t> b;
	HAsset::Writer::appendPOD(b, static_cast<uint32_t>(lods.size()));
	for (const StaticMeshAsset::Lod& l : lods)
	{
		HAsset::Writer::appendPOD(b, l.id.hi);
		HAsset::Writer::appendPOD(b, l.id.lo);
		HAsset::Writer::appendPOD(b, l.worldError);
		HAsset::Writer::appendPOD(b, l.triangles);
	}
	return b;
}

bool decodeMeshLodIndex(const std::vector<uint8_t>& bytes, std::vector<StaticMeshAsset::Lod>& out)
{
	out.clear();
	size_t   o     = 0;
	uint32_t count = 0;
	if (!HAsset::Reader::readPOD(bytes, o, count)) return false;
	if (static_cast<uint64_t>(count) * 24 > bytes.size() - o) return false;
	out.resize(count);
	for (StaticMeshAsset::Lod& l : out)
		if (!HAsset::Reader::readPOD(bytes, o, l.id.hi) || !HAsset::Reader::readPOD(bytes, o, l.id.lo) ||
		    !HAsset::Reader::readPOD(bytes, o, l.worldError) || !HAsset::Reader::readPOD(bytes, o, l.triangles))
			return false;
	return true;
}

std::vector<uint8_t> encodeMeshLodBlobs(const std::vector<std::vector<uint8_t>>& blobs)
{
	std::vector<uint8_t> b;
	HAsset::Writer::appendPOD(b, static_cast<uint32_t>(blobs.size()));
	for (const std::vector<uint8_t>& blob : blobs)
	{
		HAsset::Writer::appendPOD(b, static_cast<uint64_t>(blob.size()));
		b.insert(b.end(), blob.begin(), blob.end());
	}
	return b;
}

bool decodeMeshLodBlobs(const std::vector<uint8_t>& bytes, std::vector<std::vector<uint8_t>>& out)
{
	out.clear();
	size_t   o     = 0;
	uint32_t count = 0;
	if (!HAsset::Reader::readPOD(bytes, o, count)) return false;
	if (static_cast<uint64_t>(count) * 8 > bytes.size() - o) return false;
	out.resize(count);
	for (std::vector<uint8_t>& blob : out)
	{
		uint64_t size = 0;
		if (!HAsset::Reader::readPOD(bytes, o, size) || size > bytes.size() - o) return false;
		blob.assign(bytes.begin() + static_cast<std::ptrdiff_t>(o), bytes.begin() + static_cast<std::ptrdiff_t>(o + size));
		o += static_cast<size_t>(size);
	}
	return true;
}

std::vector<uint8_t> encodeParticleShaderVariants(const std::vector<ParticleShaderVariant>& vars)
{ return encodeShaderVariants(vars); }
std::vector<ParticleShaderVariant> decodeParticleShaderVariants(const std::vector<uint8_t>& bytes)
{ return decodeShaderVariants<ParticleShaderVariant>(bytes); }
} // namespace HE

// ─── Typed getters ───────────────────────────────────────────────────────────
template<typename T>
static const T* lookupAsset(const std::unordered_map<HE::UUID, SlotHandle>& index,
                            const SlotMap<T>& map, HE::UUID id)
{
	auto it = index.find(id);
	if (it == index.end()) return nullptr;
	// SlotHandles are per-SlotMap, so the same {index,generation} can be valid in
	// several maps. Confirm the stored asset really carries this UUID, otherwise a
	// wrong-type lookup (e.g. getStaticMesh on a material id) would alias.
	const T* a = map.get(it->second);
	return (a && a->id == id) ? a : nullptr;
}

// Mutable twin of lookupAsset — same UUID re-check against SlotHandle aliasing.
template<typename T>
static T* lookupAssetMutable(const std::unordered_map<HE::UUID, SlotHandle>& index,
                             SlotMap<T>& map, HE::UUID id)
{
	auto it = index.find(id);
	if (it == index.end()) return nullptr;
	T* a = map.get(it->second);
	return (a && a->id == id) ? a : nullptr; // reject wrong-type aliasing
}

const StaticMeshAsset*    ContentManager::getStaticMesh(HE::UUID id) const    { return lookupAsset(m_handleToUUID, m_staticMeshAssets, id); }
const SkeletalMeshAsset*  ContentManager::getSkeletalMesh(HE::UUID id) const  { return lookupAsset(m_handleToUUID, m_skeletalMeshAssets, id); }
StaticMeshAsset*          ContentManager::getStaticMeshMutable(HE::UUID id)   { ++m_meshMaterialRevision; return lookupAssetMutable(m_handleToUUID, m_staticMeshAssets, id); }
TextureAsset*             ContentManager::getTextureMutable(HE::UUID id)      { return lookupAssetMutable(m_handleToUUID, m_textureAssets, id); }
SkeletalMeshAsset*        ContentManager::getSkeletalMeshMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_skeletalMeshAssets, id); }
const TextureAsset*       ContentManager::getTexture(HE::UUID id) const       { return lookupAsset(m_handleToUUID, m_textureAssets, id); }
const MaterialAsset*      ContentManager::getMaterial(HE::UUID id) const      { return lookupAsset(m_handleToUUID, m_materialAssets, id); }
const AudioAsset*         ContentManager::getAudio(HE::UUID id) const         { return lookupAsset(m_handleToUUID, m_audioAssets, id); }
AudioAsset*               ContentManager::getAudioMutable(HE::UUID id)             { return lookupAssetMutable(m_handleToUUID, m_audioAssets, id); }
const FontAsset*          ContentManager::getFont(HE::UUID id) const          { return lookupAsset(m_handleToUUID, m_fontAssets, id); }
const ScriptAsset*        ContentManager::getScript(HE::UUID id) const        { return lookupAsset(m_handleToUUID, m_scriptAssets, id); }
const MaterialFunctionAsset* ContentManager::getMaterialFunction(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_materialFunctionAssets, id); }
MaterialFunctionAsset*    ContentManager::getMaterialFunctionMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_materialFunctionAssets, id); }
const UIWidgetAsset*      ContentManager::getWidget(HE::UUID id) const        { return lookupAsset(m_handleToUUID, m_widgetAssets, id); }
UIWidgetAsset*            ContentManager::getWidgetMutable(HE::UUID id)       { return lookupAssetMutable(m_handleToUUID, m_widgetAssets, id); }
const HorizonCodeClassAsset* ContentManager::getHorizonCodeClass(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_hcClassAssets, id); }
HorizonCodeClassAsset*    ContentManager::getHorizonCodeClassMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_hcClassAssets, id); }
const InputActionAsset*   ContentManager::getInputAction(HE::UUID id) const   { return lookupAsset(m_handleToUUID, m_inputActionAssets, id); }
InputActionAsset*         ContentManager::getInputActionMutable(HE::UUID id)  { return lookupAssetMutable(m_handleToUUID, m_inputActionAssets, id); }
const InputMappingContextAsset* ContentManager::getInputMappingContext(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_inputMappingAssets, id); }
InputMappingContextAsset* ContentManager::getInputMappingContextMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_inputMappingAssets, id); }
const ParticleGraphAsset* ContentManager::getParticleGraph(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_particleGraphAssets, id); }
ParticleGraphAsset*       ContentManager::getParticleGraphMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_particleGraphAssets, id); }
const AnimatorStateMachineAsset* ContentManager::getAnimatorStateMachine(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_animatorStateMachineAssets, id); }
AnimatorStateMachineAsset* ContentManager::getAnimatorStateMachineMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_animatorStateMachineAssets, id); }
const ShaderAsset*        ContentManager::getShader(HE::UUID id) const        { return lookupAsset(m_handleToUUID, m_shaderAssets, id); }
const PrefabAsset*        ContentManager::getPrefab(HE::UUID id) const        { return lookupAsset(m_handleToUUID, m_prefabAssets, id); }
const AnimationClipAsset*      ContentManager::getAnimationClip(HE::UUID id) const      { return lookupAsset(m_handleToUUID, m_animClipAssets,     id); }
AnimationClipAsset*            ContentManager::getAnimationClipMutable(HE::UUID id)     { return lookupAssetMutable(m_handleToUUID, m_animClipAssets, id); }
const PropertyAnimClipAsset*   ContentManager::getPropertyAnimClip(HE::UUID id) const   { return lookupAsset(m_handleToUUID, m_propAnimClipAssets, id); }
PropertyAnimClipAsset*         ContentManager::getPropertyAnimClipMutable(HE::UUID id)  { return lookupAssetMutable(m_handleToUUID, m_propAnimClipAssets, id); }
const SequenceAsset*           ContentManager::getSequence(HE::UUID id) const           { return lookupAsset(m_handleToUUID, m_sequenceAssets, id); }
SequenceAsset*                 ContentManager::getSequenceMutable(HE::UUID id)          { return lookupAssetMutable(m_handleToUUID, m_sequenceAssets, id); }
const LandscapeFoliageLayerAsset* ContentManager::getLandscapeFoliageLayer(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_landscapeFoliageLayerAssets, id); }
LandscapeFoliageLayerAsset*       ContentManager::getLandscapeFoliageLayerMutable(HE::UUID id)    { return lookupAssetMutable(m_handleToUUID, m_landscapeFoliageLayerAssets, id); }
const ThemeAsset*            ContentManager::getTheme(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_themeAssets, id); }
ThemeAsset*                  ContentManager::getThemeMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_themeAssets, id); }
const BoneMaskAsset*         ContentManager::getBoneMask(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_boneMaskAssets, id); }
BoneMaskAsset*               ContentManager::getBoneMaskMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_boneMaskAssets, id); }
const CameraShakeAsset*      ContentManager::getCameraShake(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_cameraShakeAssets, id); }
CameraShakeAsset*            ContentManager::getCameraShakeMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_cameraShakeAssets, id); }
const BlendSpaceAsset*       ContentManager::getBlendSpace(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_blendSpaceAssets, id); }
BlendSpaceAsset*             ContentManager::getBlendSpaceMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_blendSpaceAssets, id); }
const SaveGameTemplateAsset* ContentManager::getSaveGameTemplate(HE::UUID id) const { return lookupAsset(m_handleToUUID, m_saveTemplateAssets, id); }
SaveGameTemplateAsset*       ContentManager::getSaveGameTemplateMutable(HE::UUID id) { return lookupAssetMutable(m_handleToUUID, m_saveTemplateAssets, id); }
const StructTypeAsset*    ContentManager::getStructType(HE::UUID id) const    { return lookupAsset(m_handleToUUID, m_structTypeAssets, id); }
StructTypeAsset*          ContentManager::getStructTypeMutable(HE::UUID id)   { return lookupAssetMutable(m_handleToUUID, m_structTypeAssets, id); }
const EnumTypeAsset*      ContentManager::getEnumType(HE::UUID id) const      { return lookupAsset(m_handleToUUID, m_enumTypeAssets, id); }
EnumTypeAsset*            ContentManager::getEnumTypeMutable(HE::UUID id)     { return lookupAssetMutable(m_handleToUUID, m_enumTypeAssets, id); }
MaterialAsset*            ContentManager::getMaterialMutable(HE::UUID id)     { ++m_meshMaterialRevision; return lookupAssetMutable(m_handleToUUID, m_materialAssets, id); }

// The parameter slot named `name` (graphParamNames is in slot order), -1 when the
// material has no such parameter.
static int graphParamSlot(const MaterialAsset& m, const std::string& name)
{
	for (size_t i = 0; i < m.graphParamNames.size(); ++i)
		if (m.graphParamNames[i] == name) return static_cast<int>(i);
	return -1;
}

bool ContentManager::setMaterialParam(HE::UUID id, const std::string& name,
                                      const float* values, int count)
{
	if (!values || count < 1) return false;
	MaterialAsset* a = getMaterialMutable(id);
	if (!a) return false;
	const int slot = graphParamSlot(*a, name);
	if (slot < 0) return false;
	// Each parameter occupies one vec4 (4 floats) in shaderParamData, in slot order.
	const size_t base = (size_t)slot * 4;
	if (a->shaderParamData.size() < base + 4) a->shaderParamData.resize(base + 4, 0.0f);
	for (int i = 0; i < count && i < 4; ++i) a->shaderParamData[base + i] = values[i];
	return true;
}

bool ContentManager::getMaterialParam(HE::UUID id, const std::string& name, float out[4]) const
{
	const MaterialAsset* a = getMaterial(id);
	if (!a) return false;
	const int slot = graphParamSlot(*a, name);
	if (slot < 0) return false;
	const size_t base = (size_t)slot * 4;
	for (int i = 0; i < 4; ++i)
		out[i] = (base + i < a->shaderParamData.size()) ? a->shaderParamData[base + i] : 0.0f;
	return true;
}

// ─── Runtime (in-memory) asset registration ──────────────────────────────────
template<typename T>
HE::UUID ContentManager::registerRuntimeAsset(SlotMap<T>& map, T asset, HE::AssetType type)
{
	if (asset.id == HE::UUID{})
		asset.id = HE::UUID::generate();
	asset.type = type;

	const HE::UUID    id   = asset.id;
	const std::string path = asset.path;

	SlotHandle handle = map.insert(std::move(asset));
	m_handleToUUID[id]   = handle;
	if (type == HE::AssetType::StaticMesh || type == HE::AssetType::Material) ++m_meshMaterialRevision;
	m_assetTypeIndex[id] = type;
	if (!path.empty())
		m_pathToUUID[path] = id; // virtual path, optional
	return id;
}

template<typename T>
bool ContentManager::replaceRuntimeAsset(SlotMap<T>& map, HE::UUID id, T asset)
{
	auto it = m_handleToUUID.find(id);
	if (it == m_handleToUUID.end())
		return false;
	T* existing = map.get(it->second);
	// Guard against a handle that is valid in a different SlotMap (the UUID
	// belongs to another asset type) — the stored id must match.
	if (!existing || !(existing->id == id))
		return false;

	// Only the payload changes; keep the asset's identity + (virtual) path.
	asset.id   = id;
	asset.type = existing->type;
	asset.name = existing->name;
	asset.path = existing->path;
	*existing  = std::move(asset);
	if constexpr (std::is_same_v<T, StaticMeshAsset> || std::is_same_v<T, MaterialAsset>) ++m_meshMaterialRevision;
	return true;
}

void ContentManager::registerMeshLods(HE::UUID baseId)
{
	const StaticMeshAsset* base = getStaticMesh(baseId);
	if (!base) return;
	for (const StaticMeshAsset::Lod& l : base->lods) m_lodBase[l.id] = baseId;
	if (base->lodBlobs.size() != base->lods.size()) return;
	// Copied out: inserting a level into the pool may move `base`.
	const std::vector<MeshSection> slots = base->sections;
	const std::string baseName = base->name, basePath = base->path, baseMaterial = base->materialPath;
	const HE::UUID    baseMaterialId = base->materialId;
	const size_t      count = base->lods.size();
	for (size_t i = 0; i < count; ++i)
	{
		base = getStaticMesh(baseId);
		if (!base) return;
		HAsset::Reader r;
		if (!r.openData(base->lodBlobs[i])) continue;
		const auto* meta = r.findChunk(HAsset::CHUNK_META);
		HE::UUID id; std::string name, metaPath;
		if (!meta || !readMetaChunk(*meta, r.header().version, id, name, metaPath) || id == HE::UUID{}) continue;
		StaticMeshAsset lvl{};
		lvl.id   = id;
		lvl.type = HE::AssetType::StaticMesh;
		lvl.name = baseName + "_LOD" + std::to_string(i + 1);
		readStaticMeshChunks(r, lvl, basePath + "#LOD" + std::to_string(i + 1));
		// The base's slots, by index: a level is the base simplified section by section
		// (AutoLod::buildLevel keeps one section per slot), and its file names no material.
		lvl.materialPath = baseMaterial;
		lvl.materialId   = baseMaterialId;
		for (size_t k = 0; k < lvl.sections.size() && !slots.empty(); ++k)
		{
			const MeshSection& slot = slots[std::min(k, slots.size() - 1)];
			lvl.sections[k].materialPath = slot.materialPath;
			lvl.sections[k].materialId   = slot.materialId;
		}
		m_lodBase[id] = baseId;
		if (isLoaded(id)) replaceRuntimeAsset(m_staticMeshAssets, id, std::move(lvl));
		else              registerRuntimeAsset(m_staticMeshAssets, std::move(lvl), HE::AssetType::StaticMesh);
	}
}

bool ContentManager::refreshMeshLods(HE::UUID baseId)
{
	StaticMeshAsset* base = getStaticMeshMutable(baseId);
	if (!base || base->path.empty()) return false;
	HAsset::Reader r;
	std::vector<StaticMeshAsset::Lod> lods;
	std::vector<std::vector<uint8_t>> blobs;
	if (r.open(resolveAbsolutePath(base->path)))
	{
		if (const auto* c = r.findChunk(HAsset::CHUNK_MLDI)) HE::decodeMeshLodIndex(c->data, lods);
		if (const auto* c = r.findChunk(HAsset::CHUNK_MLOD)) HE::decodeMeshLodBlobs(c->data, blobs);
	}
	if (blobs.size() != lods.size()) { lods.clear(); blobs.clear(); }
	base->lods     = std::move(lods);
	base->lodBlobs = std::move(blobs);
	const bool        any  = !base->lods.empty();
	const std::string path = base->path;   // registering the levels below may move `base`
	registerMeshLods(baseId);
	// The file is what memory now holds: not an outside edit for the hot reload.
	if (auto watched = m_pathMtime.find(path); watched != m_pathMtime.end())
	{
		std::error_code ec;
		const auto mtime = std::filesystem::last_write_time(resolveAbsolutePath(path), ec);
		if (!ec) watched->second = mtime;
	}
	return any;
}

HE::UUID ContentManager::registerStaticMesh(StaticMeshAsset asset)       { ensureMeshUVs(asset); return registerRuntimeAsset(m_staticMeshAssets,  std::move(asset), HE::AssetType::StaticMesh);    }
HE::UUID ContentManager::registerSkeletalMesh(SkeletalMeshAsset asset)   { return registerRuntimeAsset(m_skeletalMeshAssets, std::move(asset), HE::AssetType::SkeletalMesh); }
HE::UUID ContentManager::registerTexture(TextureAsset asset)             { return registerRuntimeAsset(m_textureAssets,     std::move(asset), HE::AssetType::Texture);       }
HE::UUID ContentManager::registerMaterial(MaterialAsset asset)           { return registerRuntimeAsset(m_materialAssets,    std::move(asset), HE::AssetType::Material);      }
HE::UUID ContentManager::registerPrefab(PrefabAsset asset)               { return registerRuntimeAsset(m_prefabAssets,      std::move(asset), HE::AssetType::Prefab);        }
HE::UUID ContentManager::registerAudio(AudioAsset asset)                 { return registerRuntimeAsset(m_audioAssets,       std::move(asset), HE::AssetType::Audio);         }
HE::UUID ContentManager::registerScript(ScriptAsset asset)               { return registerRuntimeAsset(m_scriptAssets,      std::move(asset), HE::AssetType::Script);        }
HE::UUID ContentManager::registerMaterialFunction(MaterialFunctionAsset asset) { return registerRuntimeAsset(m_materialFunctionAssets, std::move(asset), HE::AssetType::MaterialFunction); }
HE::UUID ContentManager::registerWidget(UIWidgetAsset asset) { return registerRuntimeAsset(m_widgetAssets, std::move(asset), HE::AssetType::Widget); }
HE::UUID ContentManager::registerHorizonCodeClass(HorizonCodeClassAsset asset) { return registerRuntimeAsset(m_hcClassAssets, std::move(asset), HE::AssetType::HorizonCodeClass); }
HE::UUID ContentManager::registerInputAction(InputActionAsset asset)                 { return registerRuntimeAsset(m_inputActionAssets,  std::move(asset), HE::AssetType::InputAction); }
HE::UUID ContentManager::registerInputMappingContext(InputMappingContextAsset asset) { return registerRuntimeAsset(m_inputMappingAssets, std::move(asset), HE::AssetType::InputMappingContext); }
HE::UUID ContentManager::registerParticleGraph(ParticleGraphAsset asset) { return registerRuntimeAsset(m_particleGraphAssets, std::move(asset), HE::AssetType::ParticleSystem); }
HE::UUID ContentManager::registerAnimatorStateMachine(AnimatorStateMachineAsset asset) { return registerRuntimeAsset(m_animatorStateMachineAssets, std::move(asset), HE::AssetType::AnimatorStateMachine); }
HE::UUID ContentManager::registerAnimationClip(AnimationClipAsset asset)       { return registerRuntimeAsset(m_animClipAssets,     std::move(asset), HE::AssetType::AnimationClip);     }
HE::UUID ContentManager::registerPropertyAnimClip(PropertyAnimClipAsset asset) { return registerRuntimeAsset(m_propAnimClipAssets, std::move(asset), HE::AssetType::PropertyAnimClip); }
HE::UUID ContentManager::registerStructType(StructTypeAsset asset) { return registerRuntimeAsset(m_structTypeAssets, std::move(asset), HE::AssetType::StructType); }
HE::UUID ContentManager::registerSaveGameTemplate(SaveGameTemplateAsset asset) { return registerRuntimeAsset(m_saveTemplateAssets, std::move(asset), HE::AssetType::SaveGameTemplate); }
HE::UUID ContentManager::registerTheme(ThemeAsset asset) { return registerRuntimeAsset(m_themeAssets, std::move(asset), HE::AssetType::Theme); }
HE::UUID ContentManager::registerBoneMask(BoneMaskAsset asset) { return registerRuntimeAsset(m_boneMaskAssets, std::move(asset), HE::AssetType::BoneMask); }
HE::UUID ContentManager::registerCameraShake(CameraShakeAsset asset) { return registerRuntimeAsset(m_cameraShakeAssets, std::move(asset), HE::AssetType::CameraShake); }
HE::UUID ContentManager::registerSequence(SequenceAsset asset) { return registerRuntimeAsset(m_sequenceAssets, std::move(asset), HE::AssetType::Sequence); }
HE::UUID ContentManager::registerLandscapeFoliageLayer(LandscapeFoliageLayerAsset asset) { return registerRuntimeAsset(m_landscapeFoliageLayerAssets, std::move(asset), HE::AssetType::LandscapeFoliageLayer); }
HE::UUID ContentManager::registerBlendSpace(BlendSpaceAsset asset) { return registerRuntimeAsset(m_blendSpaceAssets, std::move(asset), HE::AssetType::BlendSpace); }
HE::UUID ContentManager::registerEnumType(EnumTypeAsset asset)     { return registerRuntimeAsset(m_enumTypeAssets,   std::move(asset), HE::AssetType::EnumType);   }

bool ContentManager::replaceStaticMesh(HE::UUID id, StaticMeshAsset asset) { return replaceRuntimeAsset(m_staticMeshAssets, id, std::move(asset)); }
bool ContentManager::replaceTexture(HE::UUID id, TextureAsset asset)       { return replaceRuntimeAsset(m_textureAssets,    id, std::move(asset)); }
bool ContentManager::replaceMaterial(HE::UUID id, MaterialAsset asset)     { return replaceRuntimeAsset(m_materialAssets,   id, std::move(asset)); }
bool ContentManager::replacePrefab(HE::UUID id, PrefabAsset asset)         { return replaceRuntimeAsset(m_prefabAssets,     id, std::move(asset)); }

// ─── Pin bookkeeping ─────────────────────────────────────────────────────────
void ContentManager::pinAsset(HE::UUID id)
{
	++m_pinCounts[id];
}

void ContentManager::unpinAsset(HE::UUID id)
{
	auto it = m_pinCounts.find(id);
	if (it != m_pinCounts.end() && --it->second <= 0)
		m_pinCounts.erase(it);
}

bool ContentManager::isPinned(HE::UUID id) const
{
	auto it = m_pinCounts.find(id);
	return it != m_pinCounts.end() && it->second > 0;
}

// ─── unloadAsset ─────────────────────────────────────────────────────────────
bool ContentManager::unloadAsset(HE::UUID id)
{
	if (isPinned(id))
		return false; // active AssetRef handle(s) hold a pin — refuse eviction

	auto it = m_handleToUUID.find(id);
	if (it == m_handleToUUID.end())
		return false;
	const SlotHandle handle = it->second;

	// A mesh's detail levels came with its file and go with it: a reload registers
	// them again, and a level left behind would draw the old geometry.
	std::vector<HE::UUID> levels;
	if (const StaticMeshAsset* m = getStaticMesh(id); m && m->lodBlobs.size() == m->lods.size())
		for (const StaticMeshAsset::Lod& l : m->lods) levels.push_back(l.id);

	// Remove from whichever pool actually holds *this* asset. The id check guards
	// against the same SlotHandle being valid in another pool (see lookupAsset).
	// A pool anyPool does not visit would make unloadAsset() return false for its
	// type, which silently disables hot reload (pollHotReload unloads-then-reloads)
	// and leaks the slot on manual delete — hence the single list in the header.
	const bool removed = anyPool([&](auto& pool) -> bool
	{
		auto* a = pool.get(handle);
		if (!a || !(a->id == id)) return false;
		pool.remove(handle);
		return true;
	});
	if (!removed)
		return false;
	++m_meshMaterialRevision;   // any type: cheaper than asking which pool it was

	for (auto pit = m_pathToUUID.begin(); pit != m_pathToUUID.end(); ++pit)
		if (pit->second == id) { m_pathMtime.erase(pit->first); m_pathToUUID.erase(pit); break; }
	m_handleToUUID.erase(id);
	// The type index has TWO origins: loading an asset (this entry dies with the
	// load) and mounting a pak that ships an asset type index (that entry belongs
	// to the archive, not to the load). m_pakResidency is exactly the question
	// "can a mounted pak supply this UUID again?" — so it is the discriminator.
	// Dropping a pak asset's type here would make it undiscoverable forever:
	// discoverAssets would stop listing it, so nothing would ever ask
	// ensureResident to bring it back. Unload → discover → reload must be a loop.
	// A loose-content asset keeps the old behaviour; the content walk re-sniffs it.
	if (!m_pakResidency.count(id))
		m_assetTypeIndex.erase(id);
	for (const HE::UUID& l : levels)
		if (!isPinned(l)) unloadAsset(l);
	return true;
}

// ─── isLoaded ────────────────────────────────────────────────────────────────
bool ContentManager::isLoaded(HE::UUID id) const
{
	return m_handleToUUID.contains(id);
}

bool ContentManager::isLoaded(const std::string& relativePath) const
{
	return m_pathToUUID.contains(relativePath);
}

HE::UUID ContentManager::idForPath(const std::string& relativePath) const
{
	const auto it = m_pathToUUID.find(relativePath);
	return it == m_pathToUUID.end() ? HE::UUID{} : it->second;
}

// ─── Asset enumeration ───────────────────────────────────────────────────────
std::vector<HE::UUID> ContentManager::enumerateIds() const
{
	std::vector<HE::UUID> out;
	out.reserve(m_handleToUUID.size());
	for (const auto& [id, _] : m_handleToUUID)
		out.push_back(id);
	return out;
}

std::vector<HE::UUID> ContentManager::enumerateIds(HE::AssetType type) const
{
	std::vector<HE::UUID> out;
	for (const auto& [id, t] : m_assetTypeIndex)
		if (t == type)
			out.push_back(id);
	return out;
}

std::vector<HE::UUID> ContentManager::discoverAssets(HE::AssetType type)
{
	std::vector<HE::UUID>        out = enumerateIds(type);
	std::unordered_set<HE::UUID> seen(out.begin(), out.end());

	// The ids above may be pak entries that are known (mountPak read the pak's
	// asset type index) but NOT loaded. Every getXxx(id) accessor is a pure cache
	// lookup — it does not load — so handing those ids back unloaded would give
	// the caller a list of UUIDs whose assets all read as null, which is what
	// PlayerHost saw. Discovery therefore delivers usable assets, exactly like the
	// loose-content walk below, which has always ended in loadAsset(). Best-effort:
	// an id whose payload fails to load stays in the list (every caller null-checks
	// the accessor) rather than silently disappearing from the enumeration.
	// Safe against iterator invalidation: enumerateIds already returned a copy,
	// while ensureResident writes into m_assetTypeIndex.
	for (const HE::UUID& id : out)
		ensureResident(id);

	const std::string root = contentRoot();
	std::error_code ec;
	if (root.empty() || !std::filesystem::is_directory(root, ec)) return out;

	std::filesystem::recursive_directory_iterator it(root, ec), end;
	for (; it != end; it.increment(ec))
	{
		if (ec) break;
		if (!it->is_regular_file(ec) || it->path().extension() != ".hasset") continue;
		// The 32-byte header, not Reader::open(): that pulls every chunk payload
		// into memory, and this walk runs over the whole tree several times per
		// play start (PlayerHost, TypeRegistry) only to throw most files away.
		uint16_t fileType = 0;
		if (!HAsset::readAssetTypeFromFile(it->path().string(), fileType) ||
		    fileType != static_cast<uint16_t>(type)) continue;
		const std::string rel =
			std::filesystem::relative(it->path(), root, ec).generic_string();
		const HE::UUID id = loadAsset(rel);
		if (!(id == HE::UUID{}) && seen.insert(id).second) out.push_back(id);
	}
	return out;
}

// ─── assetType ───────────────────────────────────────────────────────────────
HE::AssetType ContentManager::assetType(HE::UUID id) const
{
	auto it = m_assetTypeIndex.find(id);
	return it != m_assetTypeIndex.end() ? it->second : HE::AssetType::Unknown;
}

// ─── pollHotReload ───────────────────────────────────────────────────────────
std::vector<HE::UUID> ContentManager::pollHotReload()
{
	namespace fs = std::filesystem;
	std::vector<HE::UUID> changed;

	// Snapshot paths — unloadAsset/loadAsset mutate m_pathMtime during the loop.
	std::vector<std::string> paths;
	paths.reserve(m_pathMtime.size());
	for (const auto& [p, _] : m_pathMtime)
		paths.push_back(p);

	for (const auto& relPath : paths)
	{
		const std::string fullPath = resolveAbsolutePath(relPath);
		std::error_code ec;
		const auto mtime = fs::last_write_time(fullPath, ec);
		if (ec) continue; // file deleted or inaccessible

		auto storedIt = m_pathMtime.find(relPath);
		if (storedIt == m_pathMtime.end() || mtime == storedIt->second)
			continue; // not in map yet or unchanged

		// Skip files that aren't valid .hasset yet (mid-write / partial save).
		// Avoids evicting the live asset before the new version is readable.
		if (sniffAssetTypeFromFile(fullPath) == HE::AssetType::Unknown) continue;

		// File changed — unload old entry (removes from m_pathMtime) then reload.
		auto pathIt = m_pathToUUID.find(relPath);
		if (pathIt == m_pathToUUID.end()) continue;
		if (!unloadAsset(pathIt->second))
		{
			// Pinned by a live AssetRef: the old copy has to stay. loadAsset would
			// only hand that copy back (the path is still loaded), and without the
			// new mtime every later poll would report the same file again. Take
			// the change as seen; a later edit of the file is picked up as usual.
			HE_LOG_INFO(Asset, "Hot reload: '%s' changed on disk but is in use — kept the loaded copy",
			            relPath.c_str());
			storedIt->second = mtime;
			continue;
		}

		const HE::UUID newId = loadAsset(relPath); // re-records mtime
		if (!(newId == HE::UUID{}))
			changed.push_back(newId);
	}
	return changed;
}

// ─── retargetAssetReferences ─────────────────────────────────────────────────
size_t ContentManager::retargetAssetReferences(const std::string& oldRel,
                                                const std::string& newRel,
                                                bool folder)
{
	// Both halves, in the order they must happen. Kept as one call for every
	// caller that is not a collaboration session and can afford to wait.
	retargetAssetReferencesInMemory(oldRel, newRel, folder);
	return retargetAssetReferencesOnDisk(oldRel, newRel, folder);
}

size_t ContentManager::retargetAssetReferencesOnDisk(const std::string& oldRel,
                                                     const std::string& newRel,
                                                     bool folder) const
{
	// One move is the degenerate batch. Kept as its own entry point because most
	// callers have exactly one and should not have to build a vector to say so.
	return retargetAssetReferencesOnDisk(
		std::vector<MoveSpec>{ MoveSpec{ oldRel, newRel, folder } });
}

size_t ContentManager::retargetAssetReferencesOnDisk(const std::vector<MoveSpec>& moves) const
{
	namespace fs = std::filesystem;
	if (m_contentRoot.empty() || moves.empty()) return 0;

	// Scene references are project-relative ("Content/Level.hescene"), so the
	// rules need the content directory's own name as their second form.
	const std::string contentDir = fs::path(m_contentRoot).filename().generic_string();
	std::vector<HE::AssetRefs::Rule> rules;
	std::string firstOld, lastNew;
	for (const MoveSpec& m : moves)
	{
		if (m.oldRelativePath.empty() || m.newRelativePath.empty() ||
		    m.oldRelativePath == m.newRelativePath) continue;
		const std::vector<HE::AssetRefs::Rule> one =
			HE::AssetRefs::moveRules(m.oldRelativePath, m.newRelativePath, m.folder, contentDir);
		rules.insert(rules.end(), one.begin(), one.end());
		if (firstOld.empty()) firstOld = m.oldRelativePath;
		lastNew = m.newRelativePath;
	}
	if (rules.empty()) return 0;

	// Engine DEFAULTS are read-only ground and never move; their project-local
	// overrides live under the content root, so one walk covers everything.
	size_t rewritten = HE::AssetRefs::retargetTree(m_contentRoot, rules);

	// The project manifest names the startup scene by the same project-relative
	// path a moved scene just invalidated.
	{
		std::error_code ec;
		const fs::path projectRoot = fs::path(m_contentRoot).parent_path();
		for (const auto& e : fs::directory_iterator(projectRoot, ec))
		{
			if (ec) break;
			std::error_code fec;
			if (!e.is_regular_file(fec) || fec || e.path().extension() != ".heproj") continue;
			std::string text;
			{
				std::ifstream f(e.path(), std::ios::binary);
				if (!f) continue;
				text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
			}
			if (!HE::AssetRefs::retargetJsonText(text, rules)) continue;
			// Temp + rename, like ProjectManager's own save of this very file: the
			// .heproj is the project — truncating it in place means a failed write
			// leaves a manifest that no longer opens, in exchange for a startup
			// scene path. Closed and checked BEFORE the rename, because the
			// destructor's flush happens after any `if (o)` written here would
			// have already reported success.
			const fs::path tmpPath = e.path().string() + ".tmp";
			{
				std::ofstream o(tmpPath, std::ios::binary | std::ios::trunc);
				if (!o) continue;
				o.write(text.data(), static_cast<std::streamsize>(text.size()));
				o.close();
				if (!o)
				{
					std::error_code rec;
					fs::remove(tmpPath, rec);
					continue;
				}
			}
			std::error_code rnec;
			fs::rename(tmpPath, e.path(), rnec);
			if (rnec)
			{
				std::error_code rec;
				fs::remove(tmpPath, rec);
				continue;
			}
			++rewritten;
		}
	}

	if (rewritten > 0)
	{
		const std::string what = moves.size() == 1
			? ("'" + firstOld + "' to '" + lastNew + "'")
			: (std::to_string(moves.size()) + " moved paths");
		HE_LOG_INFO(Asset, "ContentManager: retargeted %zu file(s) for %s", rewritten, what.c_str());
	}
	return rewritten;
}

void ContentManager::retargetAssetReferencesInMemory(const std::string& oldRel,
                                                     const std::string& newRel,
                                                     bool folder)
{
	namespace fs = std::filesystem;
	if (m_contentRoot.empty() || oldRel.empty() || newRel.empty() || oldRel == newRel)
		return;

	const std::string contentDir = fs::path(m_contentRoot).filename().generic_string();
	const std::vector<HE::AssetRefs::Rule> rules =
		HE::AssetRefs::moveRules(oldRel, newRel, folder, contentDir);
	if (rules.empty()) return;

	// Re-key the in-memory indices: every one of them is keyed by (or holds) the
	// path the file no longer has. Without this, loadAsset() of the new path would
	// register a SECOND copy of the same UUID, saveAsset() of an already-open
	// asset would write back to the vacated location, and ensureResident() would
	// look the moved file up where it used to be.
	auto rekeyMap = [&](auto& map)
	{
		using MapT = std::decay_t<decltype(map)>;
		MapT moved;
		for (auto it = map.begin(); it != map.end(); )
		{
			std::string key = it->first;
			if (HE::AssetRefs::retargetValue(key, rules))
			{
				moved.emplace(std::move(key), std::move(it->second));
				it = map.erase(it);
			}
			else ++it;
		}
		for (auto& [k, v] : moved) map[k] = std::move(v);
	};
	rekeyMap(m_pathToUUID);
	rekeyMap(m_pathMtime);
	for (auto& [id, path] : m_diskRegistry) HE::AssetRefs::retargetValue(path, rules);

	// …and the `path` an already-loaded asset carries, which is where saveAsset()
	// writes it back to.
	forEachPool([&](auto& pool)
	{
		for (auto& asset : pool) HE::AssetRefs::retargetValue(asset.path, rules);
	});
}

// ─── loadAssetFromMemory ─────────────────────────────────────────────────────
HE::UUID ContentManager::loadAssetFromMemory(const std::vector<uint8_t>& hassetData)
{
	HAsset::Reader reader;
	if (!reader.openData(hassetData)) return HE::UUID{};

	// Recover the embedded asset path so the registered asset keeps a sensible
	// path (and path→UUID key), then delegate to parseAndRegisterAsset — the
	// single, complete per-type parser. Previously this function carried its own
	// copy of the switch that only handled a subset of types, so SkeletalMesh /
	// Scene / Script / Font / Shader entries loaded from a .hpak were silently
	// dropped. There is now one parser shared by the disk and in-memory paths.
	std::string relativePath;
	if (const auto* metaChunk = reader.findChunk(HAsset::CHUNK_META))
	{
		HE::UUID id; std::string name;
		readMetaChunk(*metaChunk, reader.header().version, id, name, relativePath);
		// An engine default's embedded META path is bare (its own folder was its
		// content root when authored — mesh_gen/mat_gen style), not the "Engine/…"
		// path every caller of loadAsset()/idForPath() actually addresses it by
		// (see HpakWriter's metaInNamespace comment). The pak's asset-path-index
		// knows the real addressed path; prefer it so the FIRST load of this
		// asset — normally by UUID alone, e.g. a MaterialComponent reference,
		// never by path — registers under the right key instead of poisoning
		// m_pathToUUID with a bare name a project asset could collide with.
		if (id != HE::UUID{})
			if (const auto it = m_pakIdToAddressedPath.find(id); it != m_pakIdToAddressedPath.end())
				relativePath = it->second;
	}

	return parseAndRegisterAsset(relativePath, /*fullPath=*/std::string{}, reader);
}

// ─── loadPak ─────────────────────────────────────────────────────────────────
bool ContentManager::loadPak(const std::string& path, const uint8_t key[32])
{
	HpakReader reader;
	if (!reader.open(path)) return false;

	for (const auto& id : reader.enumerate())
	{
		if (isLoaded(id)) continue;
		auto data = reader.readEntry(id, key);
		if (!data.empty())
			loadAssetFromMemory(data);
	}
	return true;
}

// ─── mountPak / ensureResident (on-demand streaming) ──────────────────────────
// Special members live here (not in the header) because ContentManager owns
// std::unique_ptr<HpakReader> mounts and HpakReader is only complete in this TU.
ContentManager::ContentManager() { initDefaultAssets(); }
ContentManager::ContentManager(std::string contentPath)
	: m_contentRoot(std::move(contentPath)) { initDefaultAssets(); }
ContentManager::~ContentManager() = default;

namespace {

// "hi:lo" (two decimal numbers) as written into the pak's path and type indexes.
// Not-a-UUID text is reported as empty, never thrown: a bad entry is skipped.
std::optional<HE::UUID> parseHiLoId(const std::string& text)
{
	const auto colon = text.find(':');
	if (colon == std::string::npos) return std::nullopt;
	HE::UUID id{};
	try {
		id.hi = std::stoull(text.substr(0, colon));
		id.lo = std::stoull(text.substr(colon + 1));
	} catch (...) { return std::nullopt; }
	return id;
}

} // namespace

bool ContentManager::mountPak(const std::string& path, const uint8_t key[32])
{
	auto reader = std::make_unique<HpakReader>();
	if (!reader->open(path)) return false;

	MountedPak mount;
	mount.path      = path;
	mount.encrypted = (key != nullptr);
	if (key) std::memcpy(mount.key.data(), key, 32);

	const size_t index = m_mounts.size();
	// Register every UUID this archive provides. A later mount overwrites the
	// residency entry for an existing UUID → it shadows earlier mounts (overlay),
	// while new UUIDs are simply added.
	for (const auto& id : reader->enumerate())
		m_pakResidency[id] = index;

	// Merge this pak's asset path index (path → UUID) so loadAsset("<path>") can
	// resolve a pak-only asset. Later mounts overwrite (overlay priority), matching
	// the residency rule above. Best-effort: an older pak without the index (or a
	// mod pak) simply contributes nothing here.
	{
		const HE::UUID idxId = sceneUuidForPath(kAssetPathIndexEntry);
		if (reader->hasEntry(idxId))
		{
			const auto bytes = reader->readEntry(idxId, key);
			if (!bytes.empty())
			{
				const auto j = nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);
				if (j.is_object())
					for (auto it = j.begin(); it != j.end(); ++it)
					{
						if (!it.value().is_string()) continue;
						const std::optional<HE::UUID> id = parseHiLoId(it.value().get<std::string>());
						if (!id) continue;
						m_pakPathIndex[it.key()] = *id;
						m_pakIdToAddressedPath[*id] = it.key();
					}
			}
		}
	}

	// Merge this pak's asset TYPE index ("hi:lo" → HE::AssetType) so the manager
	// knows what a pak asset IS before anything loads it. Mounting used to
	// contribute residency and paths only, and a type was learned on load — so
	// enumerateIds(type)/discoverAssets(type) came back empty in a packaged game,
	// PlayerHost found no Player class to instantiate, no BeginPlay ran
	// and the game booted into an empty world. Later mounts overwrite (overlay
	// priority), matching the residency rule above. Best-effort like the path
	// index: an older pak (or a mod pak) without the entry contributes nothing.
	{
		const HE::UUID idxId = sceneUuidForPath(kAssetTypeIndexEntry);
		if (reader->hasEntry(idxId))
		{
			const auto bytes = reader->readEntry(idxId, key);
			if (!bytes.empty())
			{
				const auto j = nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);
				if (j.is_object())
					for (auto it = j.begin(); it != j.end(); ++it)
					{
						// Mirror image of the path index: here the "hi:lo" is the KEY
						// and the value is the AssetType as a number.
						if (!it.value().is_number_unsigned()) continue;
						const std::optional<HE::UUID> id = parseHiLoId(it.key());
						if (!id) continue;
						const auto t = static_cast<HE::AssetType>(it.value().get<uint32_t>());
						// Unknown says nothing a missing entry does not already say
						// (assetType() reports Unknown either way). A value from a
						// NEWER exporter that this build has no enumerator for is
						// kept as-is and simply never equals any type a caller asks
						// for — no range check needed to make that safe.
						if (t == HE::AssetType::Unknown) continue;
						m_assetTypeIndex[*id] = t;
					}
			}
		}
	}

	mount.reader = std::move(reader);
	m_mounts.push_back(std::move(mount));
	return true;
}

std::vector<ContentManager::MountedPakId> ContentManager::mountedPakIds() const
{
	std::vector<MountedPakId> out;
	out.reserve(m_mounts.size());
	for (const auto& m : m_mounts)
		out.push_back({ m.path, m.reader ? m.reader->tocHash() : 0 });
	return out;
}

size_t ContentManager::mountPakOverlays(const std::filesystem::path& dir)
{
	std::error_code ec;
	if (!std::filesystem::is_directory(dir, ec)) return 0;

	// Collect + sort by filename so mount order (= overlay priority) is
	// deterministic across platforms and directory-iteration orders.
	std::vector<std::filesystem::path> paks;
	for (const auto& p : std::filesystem::directory_iterator(dir, ec))
		if (p.is_regular_file(ec) && p.path().extension() == ".hpak")
			paks.push_back(p.path());
	std::sort(paks.begin(), paks.end(),
	          [](const auto& a, const auto& b) { return a.filename() < b.filename(); });

	size_t mounted = 0;
	for (const auto& p : paks)
		if (mountPak(p.string()))
			++mounted;
	return mounted;
}

// Index every .hasset under `root` into m_diskRegistry (UUID → relative path),
// each key prefixed with `pathPrefix` so loadAsset()/resolveAbsolutePath() route
// it back to the right root. Cheap header-only META sniff per file.
void ContentManager::scanDirInto(const std::string& rootStr, const std::string& pathPrefix)
{
	if (rootStr.empty()) return;
	std::error_code ec;
	const std::filesystem::path root(rootStr);
	if (!std::filesystem::is_directory(root, ec)) return;

	for (const auto& p : std::filesystem::recursive_directory_iterator(root, ec))
	{
		if (!p.is_regular_file(ec) || p.path().extension() != ".hasset") continue;

		// Stream just the header + chunk headers; read only the META payload and
		// skip everything else, so indexing stays cheap even for large assets.
		std::ifstream f(p.path(), std::ios::binary);
		if (!f) continue;
		HAsset::FileHeader hdr{};
		f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
		if (!f || std::memcmp(hdr.magic, HAsset::k_magic, 4) != 0) continue;

		for (uint32_t i = 0; i < hdr.chunk_count && f; ++i)
		{
			HAsset::ChunkHeader ch{};
			f.read(reinterpret_cast<char*>(&ch), sizeof(ch));
			if (!f) break;
			if (ch.id != HAsset::CHUNK_META)
			{
				f.seekg(static_cast<std::streamoff>(ch.size), std::ios::cur);
				continue;
			}
			HAsset::Reader::Chunk meta;
			meta.id = ch.id;
			meta.data.resize(static_cast<size_t>(ch.size));
			f.read(reinterpret_cast<char*>(meta.data.data()),
			       static_cast<std::streamsize>(ch.size));
			HE::UUID id; std::string name, metaPath;
			if (f && readMetaChunk(meta, hdr.version, id, name, metaPath) && id != HE::UUID{})
			{
				// Key by the file's ACTUAL location relative to its root (not the
				// META-embedded path) so moved/renamed files still resolve.
				const auto rel = std::filesystem::relative(p.path(), root, ec);
				if (!ec)
				{
					const std::string key = pathPrefix + rel.generic_string();
					m_diskRegistry[id] = key;
					// A static mesh's detail levels resolve to its file: their index is
					// the chunk right after META (encodeAssetChunks writes it there).
					HAsset::ChunkHeader next{};
					if (i + 1 < hdr.chunk_count && f.read(reinterpret_cast<char*>(&next), sizeof(next))
					    && next.id == HAsset::CHUNK_MLDI && next.size < (1u << 20))
					{
						std::vector<uint8_t> bytes(static_cast<size_t>(next.size));
						std::vector<StaticMeshAsset::Lod> lods;
						if (f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(next.size))
						    && HE::decodeMeshLodIndex(bytes, lods))
							for (const StaticMeshAsset::Lod& l : lods)
							{
								m_diskRegistry[l.id] = key;
								m_lodBase[l.id]      = id;
							}
					}
				}
			}
			break; // META handled — done with this file
		}
	}
}

void ContentManager::setContentRoot(std::string root)
{
	// Idempotent: re-opening the project that is already open must not throw its
	// content away and reload it. The editor's project-loaded callback fires on
	// every load, including a reload of the same project.
	if (root == m_contentRoot) return;
	const bool switching = !m_contentRoot.empty();
	m_contentRoot = std::move(root);
	if (switching) forgetProjectContent();
}

void ContentManager::forgetProjectContent()
{
	// Every pool, because the DATA is the old project's.
	forEachPool([](auto& pool) { pool.clear(); });

	// …and every index that pointed into them. m_pathToUUID is the one that
	// caused the bug; the rest would merely answer about assets that no longer
	// exist, which is its own kind of wrong.
	m_handleToUUID.clear();
	m_assetTypeIndex.clear();
	m_pathToUUID.clear();
	m_pathMtime.clear();
	// Pins are handles into pools that just went. Nothing can still hold a valid
	// one: a project switch tears the session down first, and an AssetRef that
	// outlived it was already dangling.
	m_pinCounts.clear();
	m_diskRegistry.clear();
	m_lodBase.clear();
	m_peekMissing.clear();
	m_peekMissingIds.clear();

	// Mounted archives belong to a build of a project, so they go too. In
	// practice this is a no-op both ways round: the editor mounts none, and the
	// packaged game sets its root once before mounting anything.
	m_mounts.clear();
	m_pakResidency.clear();
	m_pakPathIndex.clear();
	m_pakIdToAddressedPath.clear();

	// The built-ins are the MANAGER's, not the project's — the default cube, the
	// white texture, the default and terrain materials. Scenes reference them by
	// well-known UUID and nothing on disk backs them, so a reset that forgot them
	// would replace every built-in reference with a missing asset.
	initDefaultAssets();
}

size_t ContentManager::scanContentDirectory()
{
	m_diskRegistry.clear();
	m_peekMissing.clear();     // a rescan may have found what a peek missed
	m_peekMissingIds.clear();
	// Project content first, then engine defaults. A project override
	// (Content/Engine/...) is picked up by the FIRST scan as "Engine/<rest>"
	// (its content-relative path already carries the prefix), and the engine
	// scan writes the same "Engine/<rest>" key for the shared default it
	// shadows — identical value, so order is immaterial; resolveAbsolutePath
	// still prefers the override at load time. Engine defaults with no override
	// are what the engine scan uniquely adds — WITHOUT it, a scene that
	// references a built-in mesh/material by UUID falls back to the default
	// cube on reload (the UUID resolves to nothing on disk).
	scanDirInto(m_contentRoot, "");
	scanDirInto(m_engineContentRoot, std::string(kEnginePrefix));
	// EngineContent assets fetched by a previous SFTP sync (HE_ContentSync) —
	// same "Engine/<rest>" key shape as the shared default scan above, so which
	// scan happens to write a given UUID first is immaterial (see the two
	// scanDirInto calls' comment): resolveAbsolutePath() re-derives the actual
	// override/default/cache precedence from the filesystem every time anyway.
	scanDirInto(GlobalState::engineContentCacheDir().string(), std::string(kEnginePrefix));
	// A rescan is what the editor does after every refresh of its folder trees,
	// so this is where "the files may have changed" reaches the file index and
	// everything else that keys on the epoch.
	noteContentChanged();
	return m_diskRegistry.size();
}

ContentManager::AssetFileList ContentManager::assetFiles(HE::AssetType type) const
{
	FileIndex& ix = m_assetFileIndex;
	if (ix.epoch != m_contentEpoch || ix.contentRoot != m_contentRoot ||
	    ix.engineRoot != m_engineContentRoot)
	{
		// Every type in one pass: a header sniff costs the same whichever type
		// is wanted, and the next picker asks for another one.
		std::unordered_map<uint16_t, std::vector<AssetFileEntry>> fresh;
		auto walk = [&](const std::string& rootStr, const std::string& pathPrefix)
		{
			if (rootStr.empty()) return;
			std::error_code ec;
			std::filesystem::recursive_directory_iterator it(rootStr, ec), end;
			for (; it != end; it.increment(ec))
			{
				if (ec) break;
				if (!it->is_regular_file(ec)) continue;
				if (it->path().extension() != ".hasset") continue;
				const HE::AssetType t = sniffAssetTypeFromFile(it->path().string());
				if (t == HE::AssetType::Unknown) continue;
				AssetFileEntry e;
				e.label = it->path().stem().string();
				e.path  = pathPrefix + std::filesystem::relative(it->path(), rootStr, ec).generic_string();
				std::error_code sec;
				const auto sz = it->file_size(sec);
				e.bytes = sec ? 0 : static_cast<std::uint64_t>(sz);
				fresh[static_cast<uint16_t>(t)].push_back(std::move(e));
			}
		};
		walk(m_contentRoot, "");
		walk(m_engineContentRoot, std::string(kEnginePrefix));

		ix.byType.clear();
		for (auto& [t, list] : fresh)
			ix.byType.emplace(t, std::make_shared<const std::vector<AssetFileEntry>>(std::move(list)));
		ix.epoch       = m_contentEpoch;
		ix.contentRoot = m_contentRoot;
		ix.engineRoot  = m_engineContentRoot;
	}
	static const AssetFileList kNone = std::make_shared<const std::vector<AssetFileEntry>>();
	const auto it = ix.byType.find(static_cast<uint16_t>(type));
	return it != ix.byType.end() ? it->second : kNone;
}

ContentManager::AssetFileList ContentManager::sceneFiles() const
{
	FileIndex& ix = m_sceneFileIndex;
	if (ix.scenes && ix.epoch == m_contentEpoch && ix.contentRoot == m_contentRoot)
		return ix.scenes;

	std::vector<AssetFileEntry> out;
	if (!m_contentRoot.empty())
	{
		// Scenes live anywhere under the PROJECT root, not just Content/, and the
		// path a scene.load pin stores is project-relative ("Content/123.hescene")
		// because that is what the exporter packs it under and what the game's
		// loadSceneInto resolves.
		const std::filesystem::path projectRoot = std::filesystem::path(m_contentRoot).parent_path();
		std::error_code ec;
		std::filesystem::recursive_directory_iterator it(
			projectRoot, std::filesystem::directory_options::skip_permission_denied, ec), end;
		for (; !ec && it != end; it.increment(ec))
		{
			if (!it->is_regular_file(ec) || it->path().extension() != ".hescene") { ec.clear(); continue; }
			AssetFileEntry e;
			e.label = it->path().stem().string();
			e.path  = it->path().lexically_relative(projectRoot).generic_string();
			out.push_back(std::move(e));
		}
		std::sort(out.begin(), out.end(),
		          [](const AssetFileEntry& a, const AssetFileEntry& b) { return a.path < b.path; });
	}
	ix.scenes      = std::make_shared<const std::vector<AssetFileEntry>>(std::move(out));
	ix.epoch       = m_contentEpoch;
	ix.contentRoot = m_contentRoot;
	return ix.scenes;
}

bool ContentManager::releaseCpuPixels(HE::UUID id)
{
	if (!m_releaseCpuPixels) return false;
	TextureAsset* t = getTextureMutable(id);
	if (!t || t->data.empty()) return false;
	if (t->format == TextureFormat::RGBA8) return false;               // raw pixels: CPU code reads them
	if (t->layers > 1 && t->sliceMeans.empty()) return false;          // the GI means come from the pixels
	const auto it = m_pakResidency.find(id);                           // only what a pak can give back
	if (it == m_pakResidency.end() || !m_mounts[it->second].reader) return false;
	std::vector<uint8_t>().swap(t->data);                              // really free it, not just clear()
	m_pixelsReleased.insert(id);
	return true;
}

const TextureAsset* ContentManager::restoreCpuPixels(HE::UUID id)
{
	TextureAsset* t = getTextureMutable(id);
	if (!t || !t->data.empty() || m_pixelsReleased.count(id) == 0) return t;
	const auto it = m_pakResidency.find(id);
	if (it == m_pakResidency.end()) return t;
	MountedPak& mount = m_mounts[it->second];
	if (!mount.reader) return t;
	const std::vector<uint8_t> bytes = mount.reader->readEntry(id, mount.encrypted ? mount.key.data() : nullptr);
	HAsset::Reader reader;
	if (bytes.empty() || !reader.openData(bytes)) return t;
	reader.takeChunkData(HAsset::CHUNK_PIXL, t->data);
	m_pixelsReleased.erase(id);
	return t;
}

bool ContentManager::ensureResident(HE::UUID id)
{
	if (isLoaded(id)) return true;

	const auto it = m_pakResidency.find(id);
	if (it == m_pakResidency.end())
	{
		// Not in any mounted pak — fall back to loose content on disk.
		const auto d = m_diskRegistry.find(id);
		if (d != m_diskRegistry.end())
		{
			loadAsset(d->second);
			return isLoaded(id);
		}
		// A remote-only EngineContent asset (see registerRemoteAsset): materializing
		// it is a network operation, and ensureResident is synchronous/main-thread by
		// contract — waiting here would freeze the Editor on every reference to an
		// undownloaded default. Kick the same materialization loadAssetAsync() would
		// off in the background instead, and report "not resident YET", exactly what
		// this function already returns for any other not-yet-loaded UUID. A caller
		// that needs to know when it lands should call loadAssetAsync(id, callback).
		if (m_remoteAssets.count(id)) loadAssetAsync(id);
		return false;
	}

	MountedPak& mount = m_mounts[it->second];
	if (!mount.reader) return false;
	auto data = mount.reader->readEntry(id, mount.encrypted ? mount.key.data() : nullptr);
	if (data.empty()) return false;

	return loadAssetFromMemory(data) != HE::UUID{};
}

// ─── initDefaultAssets ───────────────────────────────────────────────────────
void ContentManager::initDefaultAssets()
{
	// ── Default cube mesh (kDefaultCubeMeshId) ────────────────────────────────
	// Unit cube: 24 vertices (6 faces × 4 verts), each with a unique normal so
	// that hard-edge face normals are preserved.  Identical geometry to the
	// OpenGL/Metal backend built-in fallback cubes.
	// Vertex order: pairs of opposite faces, interleaved per face pair.
	static const float kCubePos[] = {
		// +X                           // -X
		 0.5f,-0.5f,-0.5f,  -0.5f,-0.5f, 0.5f,
		 0.5f, 0.5f,-0.5f,  -0.5f, 0.5f, 0.5f,
		 0.5f, 0.5f, 0.5f,  -0.5f, 0.5f,-0.5f,
		 0.5f,-0.5f, 0.5f,  -0.5f,-0.5f,-0.5f,
		// +Y                           // -Y
		-0.5f, 0.5f,-0.5f,  -0.5f,-0.5f, 0.5f,
		-0.5f, 0.5f, 0.5f,  -0.5f,-0.5f,-0.5f,
		 0.5f, 0.5f, 0.5f,   0.5f,-0.5f,-0.5f,
		 0.5f, 0.5f,-0.5f,   0.5f,-0.5f, 0.5f,
		// +Z                           // -Z
		-0.5f,-0.5f, 0.5f,   0.5f,-0.5f,-0.5f,
		 0.5f,-0.5f, 0.5f,  -0.5f,-0.5f,-0.5f,
		 0.5f, 0.5f, 0.5f,  -0.5f, 0.5f,-0.5f,
		-0.5f, 0.5f, 0.5f,   0.5f, 0.5f,-0.5f,
	};
	static const float kCubeNrm[] = {
		// +X                     // -X
		 1,0,0,  -1,0,0,
		 1,0,0,  -1,0,0,
		 1,0,0,  -1,0,0,
		 1,0,0,  -1,0,0,
		// +Y                     // -Y
		 0,1,0,   0,-1,0,
		 0,1,0,   0,-1,0,
		 0,1,0,   0,-1,0,
		 0,1,0,   0,-1,0,
		// +Z                     // -Z
		 0,0,1,   0,0,-1,
		 0,0,1,   0,0,-1,
		 0,0,1,   0,0,-1,
		 0,0,1,   0,0,-1,
	};
	static const uint32_t kCubeIdx[] = {
		 0, 2, 4,  0, 4, 6,    1, 3, 5,  1, 5, 7,
		 8,10,12,  8,12,14,    9,11,13,  9,13,15,
		16,18,20, 16,20,22,   17,19,21, 17,21,23,
	};
	static constexpr int kCubeVerts = 24;

	StaticMeshAsset cube;
	cube.id   = HE::kDefaultCubeMeshId;
	cube.name = "DefaultCube";
	cube.path = "mem://default_cube";
	cube.vertices.assign(kCubePos, kCubePos + kCubeVerts * 3);
	cube.normals .assign(kCubeNrm, kCubeNrm + kCubeVerts * 3);
	cube.indices .assign(kCubeIdx, kCubeIdx + sizeof(kCubeIdx)/sizeof(kCubeIdx[0]));
	registerStaticMesh(std::move(cube));

	// ── Default billboard quad mesh (kDefaultQuadMeshId) ─────────────────────
	// 1×1 quad in the XY plane, normal +Z. Used as the default particle mesh.
	// CCW winding viewed from +Z; two triangles (0,1,2) and (0,2,3).
	static const float kQuadPos[] = {
		-0.5f,-0.5f, 0.0f,
		 0.5f,-0.5f, 0.0f,
		 0.5f, 0.5f, 0.0f,
		-0.5f, 0.5f, 0.0f,
	};
	static const float kQuadNrm[] = {
		0,0,1,  0,0,1,  0,0,1,  0,0,1,
	};
	static const float kQuadUV[] = {
		0,0,  1,0,  1,1,  0,1,
	};
	static const uint32_t kQuadIdx[] = { 0,1,2,  0,2,3 };

	StaticMeshAsset quad;
	quad.id   = HE::kDefaultQuadMeshId;
	quad.name = "DefaultQuad";
	quad.path = "mem://default_quad";
	quad.vertices.assign(kQuadPos, kQuadPos + 12);
	quad.normals .assign(kQuadNrm, kQuadNrm + 12);
	quad.uvs     .assign(kQuadUV,  kQuadUV  + 8);
	quad.indices .assign(kQuadIdx, kQuadIdx + 6);
	registerStaticMesh(std::move(quad));

	// ── Default snowflake mesh (kDefaultSnowflakeMeshId) ──────────────────────
	// Flat 6-pointed star in the XY plane (normal +Z): centre vertex + 12 rim verts
	// alternating outer/inner radius, 12 triangles fanned from the centre. Billboarded
	// by the weather system so snow reads as a flake shape instead of a square.
	{
		StaticMeshAsset flake;
		flake.id   = HE::kDefaultSnowflakeMeshId;
		flake.name = "DefaultSnowflake";
		flake.path = "mem://default_snowflake";
		flake.vertices = { 0.0f, 0.0f, 0.0f };
		flake.normals  = { 0.0f, 0.0f, 1.0f };
		flake.uvs      = { 0.5f, 0.5f };
		constexpr int kPoints = 6;
		for (int i = 0; i < kPoints * 2; ++i)
		{
			const float r   = (i % 2 == 0) ? 0.5f : 0.2f; // outer tip / inner notch
			const float ang = (3.14159265f / kPoints) * static_cast<float>(i);
			const float x = std::cos(ang) * r;
			const float y = std::sin(ang) * r;
			flake.vertices.insert(flake.vertices.end(), { x, y, 0.0f });
			flake.normals .insert(flake.normals.end(),  { 0.0f, 0.0f, 1.0f });
			flake.uvs     .insert(flake.uvs.end(),      { x + 0.5f, y + 0.5f });
		}
		for (uint32_t i = 0; i < kPoints * 2; ++i)
		{
			const uint32_t a = 1u + i;
			const uint32_t b = 1u + ((i + 1) % (kPoints * 2));
			flake.indices.insert(flake.indices.end(), { 0u, a, b });
		}
		registerStaticMesh(std::move(flake));
	}

	// ── Default white texture (kDefaultWhiteTextureId) ────────────────────────
	// 1×1 RGBA8 opaque white — neutral placeholder; multiplied with any colour
	// leaves it unchanged.
	TextureAsset white;
	white.id       = HE::kDefaultWhiteTextureId;
	white.name     = "DefaultWhite";
	white.path     = "mem://default_white";
	white.data     = { 255, 255, 255, 255 };
	white.width    = 1;
	white.height   = 1;
	white.channels = 4;
	registerTexture(std::move(white));

	// ── Default landscape weightmap (kDefaultLayer0WeightTextureId) ──────────
	// Bound for terrain chunks whose landscape has no painted weights yet, so a
	// layer-blend material shows layer 0 instead of an average or a black hole.
	TextureAsset w0;
	w0.id       = HE::kDefaultLayer0WeightTextureId;
	w0.name     = "DefaultLayer0Weight";
	w0.path     = "mem://default_layer0_weight";
	w0.data     = { 255, 0, 0, 0 };
	w0.width    = 1;
	w0.height   = 1;
	w0.channels = 4;
	registerTexture(std::move(w0));

	// ── Default material (kDefaultMaterialId) ─────────────────────────────────
	// PBR defaults: white base colour, non-metallic, mid roughness, fully opaque.
	MaterialAsset mat;
	mat.id         = HE::kDefaultMaterialId;
	mat.name       = "DefaultMaterial";
	mat.path       = "mem://default_material";
	registerMaterial(std::move(mat));

	// ── Default grid texture (kDefaultGridTextureId) ──────────────────────────
	// 128×128 RGBA8: cool light-grey cells with thin slate-blue grid lines and
	// accent corner dots. Tile-friendly; gives terrain a clean technical look.
	{
		constexpr int kGridSize = 128;
		constexpr int kCell     = 32; // 4 cells across the texture
		// Background: very light cool grey
		constexpr uint8_t kBgR = 228, kBgG = 231, kBgB = 238;
		// Primary grid lines: slate blue-grey
		constexpr uint8_t kLnR = 108, kLnG = 116, kLnB = 138;
		// Corner accent dots: slightly lighter than the line colour
		constexpr uint8_t kDtR = 148, kDtG = 155, kDtB = 172;
		std::vector<uint8_t> pixels;
		pixels.reserve(kGridSize * kGridSize * 4);
		for (int y = 0; y < kGridSize; ++y) {
			for (int x = 0; x < kGridSize; ++x) {
				// Single-pixel grid lines on every cell boundary
				bool edge = (x % kCell == 0) || (y % kCell == 0);
				// 3×3 accent dot at every cell corner
				bool corner = ((x % kCell) <= 1 && (x % kCell) >= 0) &&
				              ((y % kCell) <= 1 && (y % kCell) >= 0) &&
				              (x % kCell + y % kCell < 2);
				uint8_t r, g, b;
				if (corner)       { r = kDtR; g = kDtG; b = kDtB; }
				else if (edge)    { r = kLnR; g = kLnG; b = kLnB; }
				else              { r = kBgR; g = kBgG; b = kBgB; }
				pixels.push_back(r);
				pixels.push_back(g);
				pixels.push_back(b);
				pixels.push_back(255);
			}
		}
		TextureAsset grid;
		grid.id       = HE::kDefaultGridTextureId;
		grid.name     = "DefaultGridTexture";
		grid.path     = "mem://default_grid_tex";
		grid.data     = std::move(pixels);
		grid.width    = kGridSize;
		grid.height   = kGridSize;
		grid.channels = 4;
		registerTexture(std::move(grid));
	}

	// ── Default terrain material (kDefaultTerrainMaterialId) ─────────────────
	// Flat neutral grey, no texture — keeps terrain readable without visual noise.
	MaterialAsset terrainMat;
	terrainMat.id            = HE::kDefaultTerrainMaterialId;
	terrainMat.name          = "DefaultTerrainMaterial";
	terrainMat.path          = "mem://default_terrain_material";
	terrainMat.baseColor[0]  = 0.50f;
	terrainMat.baseColor[1]  = 0.52f;
	terrainMat.baseColor[2]  = 0.50f;
	terrainMat.roughness     = 0.8f;
	terrainMat.doubleSided   = true;
	registerMaterial(std::move(terrainMat));

	// ── Editor icons (kEditorIcon*TextureId / kEditorIcon*MaterialId) ────────
	// The billboards the scene view draws for lights, cameras and audio sources
	// (RenderExtractor::extractEditorIcons). Each texture is one glyph of the
	// engine's icon face, white on a dark 1-px halo, over a transparent ground;
	// each material is an UNLIT Translucent graph sampling it — unlit so a lamp
	// icon does not go black at night, translucent so its corners stay see-through.
	//
	// Rows are written bottom-up: the engine's textures put v = 0 at the bottom
	// (TextureImporter flips on load for the same reason) and the billboard quad
	// maps v = 0 to its lower edge, while stb rasterizes top-down.
	{
		struct IconDef { const char* glyph; const char* name; HE::UUID texId; HE::UUID matId; };
		static const IconDef kIcons[] = {
			{ "lightbulb",    "EditorIconPointLight",       HE::kEditorIconPointLightTextureId,       HE::kEditorIconPointLightMaterialId },
			{ "highlight",    "EditorIconSpotLight",        HE::kEditorIconSpotLightTextureId,        HE::kEditorIconSpotLightMaterialId },
			{ "wb_sunny",     "EditorIconDirectionalLight", HE::kEditorIconDirectionalLightTextureId, HE::kEditorIconDirectionalLightMaterialId },
			{ "videocam",     "EditorIconCamera",           HE::kEditorIconCameraTextureId,           HE::kEditorIconCameraMaterialId },
			{ "volume_up",    "EditorIconAudioSource",      HE::kEditorIconAudioSourceTextureId,      HE::kEditorIconAudioSourceMaterialId },
		};
		constexpr int px = HE::kEditorIconTextureSize;
		for (const IconDef& def : kIcons)
		{
			// Coverage of the glyph; an icon the face does not carry (never, the
			// names are checked by test_editor_icons) leaves a blank — still a
			// clickable quad, just an invisible one.
			std::vector<uint8_t> glyph;
			if (!HE::uiRasterizeIcon(def.glyph, px, glyph))
				glyph.assign(static_cast<size_t>(px) * px, 0);
			auto cov = [&](int x, int y) -> int {
				if (x < 0 || y < 0 || x >= px || y >= px) return 0;
				return glyph[static_cast<size_t>(y) * px + x];
			};
			std::vector<uint8_t> pixels(static_cast<size_t>(px) * px * 4, 0);
			for (int y = 0; y < px; ++y)
				for (int x = 0; x < px; ++x)
				{
					// Halo = the glyph dilated by one pixel; the glyph itself sits
					// on top of it. Straight (non-premultiplied) alpha, which is what
					// the Texture Sample node's A pin feeds the blend with.
					int halo = 0;
					for (int dy = -1; dy <= 1; ++dy)
						for (int dx = -1; dx <= 1; ++dx)
							halo = std::max(halo, cov(x + dx, y + dy));
					const float g = cov(x, y) / 255.0f;
					const float h = halo / 255.0f;
					const float a = std::max(g, h * 0.85f);
					// Between the dark halo (0.08) and the white glyph, by glyph coverage.
					const float c = 0.08f + (1.0f - 0.08f) * g;
					const uint8_t cb = static_cast<uint8_t>(std::lround(c * 255.0f));
					const size_t o = (static_cast<size_t>(px - 1 - y) * px + x) * 4; // bottom-up
					pixels[o + 0] = cb;
					pixels[o + 1] = cb;
					pixels[o + 2] = cb;
					pixels[o + 3] = static_cast<uint8_t>(std::lround(a * 255.0f));
				}
			TextureAsset tex;
			tex.id       = def.texId;
			tex.name     = std::string(def.name) + "Texture";
			tex.path     = "mem://" + std::string(def.name) + "_tex";
			tex.data     = std::move(pixels);
			tex.width    = px;
			tex.height   = px;
			tex.channels = 4;
			registerTexture(std::move(tex));

			// Unlit + Translucent: UV → Texture Sample (slot 0 = this material's
			// own texture, heTex0) × Vertex Color → BaseColor, its A → Opacity.
			// The UV node is not optional: an unconnected UV pin bakes to the
			// CONSTANT (0, 0), which samples the transparent corner over the
			// whole quad. Vertex Color is the draw's base colour times its
			// RenderObject::instanceTint — white for a camera or a speaker, the
			// light's hue for a light (extractEditorIcons) — so the white glyph
			// takes that colour and its dark halo stays dark.
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			g.findNode(out)->p[0] = 0.0f;                                        // unlit
			g.findNode(out)->p[1] = static_cast<float>(HE::MatBlendMode::Translucent);
			const int uv   = g.addNode(HE::MatNodeType::UV);
			const int smp  = g.addNode(HE::MatNodeType::TextureSample);
			const int vcol = g.addNode(HE::MatNodeType::VertexColor);
			const int mul  = g.addNode(HE::MatNodeType::Multiply);
			g.connect(uv,   0, smp, 0);
			g.connect(smp,  0, mul, 0);
			g.connect(vcol, 0, mul, 1);
			g.connect(mul,  0, out, HE::kMatOutputBaseColorPin);
			g.connect(smp,  1, out, HE::kMatOutputOpacityPin);
			const HE::MatShaderGen gen = HE::generateFragment(g);

			MaterialAsset mat;
			mat.id                   = def.matId;
			mat.name                 = std::string(def.name) + "Material";
			mat.path                 = "mem://" + std::string(def.name) + "_material";
			mat.textureIds           = { def.texId };
			mat.doubleSided          = true;   // seen from behind while orbiting past it
			mat.nodeGraphJson        = HE::materialGraphToJson(g);
			mat.customShaderFragGlsl = gen.glsl;
			mat.customShaderGBufGlsl = gen.glslGBuffer;
			mat.blendMode            = gen.blendMode;
			mat.domain               = gen.domain;
			registerMaterial(std::move(mat));
		}
	}
}