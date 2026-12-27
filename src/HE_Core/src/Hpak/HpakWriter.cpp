#include <Hpak/HpakWriter.h>
#include <Hpak/ReachFilter.h>
#include <ContentManager/ClusterMesh.h>
#include <cstdlib>
#include <Hpak/MeshBakePass.h>
#include <cstdint>
#include <Hpak/Aes256Gcm.h>
#include <ContentManager/Assets.h>  // MeshSection + the MSEC (de)coder
#include <ContentManager/HAsset.h>
#include <ContentManager/TextureArrayBuild.h> // slice math for cooked texture arrays
#include <ContentManager/TextureBlockDecode.h> // baked per-slice means (CHUNK_TXSM)
#include <MaterialGraph/MaterialGraph.h> // pack-time GI-hit approx re-fold
#include <MaterialGraph/RvtSplit.h>   // matRvtEnabled: the RVT switch the cook follows
#include <ContentManager/ContentManager.h> // rebakeRvtMaterial: a scratch manager regenerates the shader
#include <Types/Enums.h>
#ifdef HE_HAVE_LZ4
#  include <lz4.h>
#  include <lz4hc.h>
#endif
#ifdef HE_HAVE_ZSTD
#  include <zstd.h>
#endif
#ifdef HE_HAVE_ASTCENC
#  include <astcenc.h>
#endif
#ifdef HE_HAVE_BC7ENC
#  include <bc7enc/bc7enc.h>
#  include <mutex>
#endif
#ifdef HE_HAVE_STB_DXT
#  define STB_DXT_STATIC          // keep the encoder symbols local to this TU
#  define STB_DXT_IMPLEMENTATION  // emit the implementation here (single definition)
#  include <bc7enc/stb_dxt.h>
#endif
#include <algorithm>
#include <atomic>
#include <thread>
#include <iterator>
#include <fstream>
#include <filesystem>
#include <string>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <cstring>

#ifdef HE_HAVE_ASTCENC
// Encode one RGBA8 image to ASTC 4x4 (LDR). Returns empty on failure. Each 4x4
// block is 16 bytes; the output is ceil(w/4)*ceil(h/4)*16 bytes.
// `quality` is PackSettings::textureQuality: 0 the FAST preset (the historic
// setting), 1 MEDIUM, 2 THOROUGH. EXHAUSTIVE is deliberately not offered — it is
// an order of magnitude slower than THOROUGH for a difference no game texture
// shows.
static std::vector<uint8_t> encodeAstc4x4(const uint8_t* rgba, uint32_t w, uint32_t h,
                                          uint8_t quality)
{
    const float preset = quality >= 2 ? ASTCENC_PRE_THOROUGH
                       : quality == 1 ? ASTCENC_PRE_MEDIUM
                                      : ASTCENC_PRE_FAST;
    astcenc_config cfg{};
    if (astcenc_config_init(ASTCENC_PRF_LDR, 4, 4, 1, preset, 0, &cfg) != ASTCENC_SUCCESS)
        return {};
    astcenc_context* ctx = nullptr;
    if (astcenc_context_alloc(&cfg, 1, &ctx) != ASTCENC_SUCCESS) return {};

    astcenc_image img{};
    img.dim_x = w; img.dim_y = h; img.dim_z = 1;
    img.data_type = ASTCENC_TYPE_U8;
    void* slice = const_cast<uint8_t*>(rgba);
    void* slices[1] = { slice };
    img.data = slices;

    const astcenc_swizzle swz{ ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A };
    const size_t blocks = static_cast<size_t>((w + 3) / 4) * ((h + 3) / 4);
    std::vector<uint8_t> out(blocks * 16);
    const astcenc_error e = astcenc_compress_image(ctx, &img, &swz, out.data(), out.size(), 0);
    astcenc_context_free(ctx);
    if (e != ASTCENC_SUCCESS) return {};
    return out;
}
#endif

#if defined(HE_HAVE_BC7ENC) || defined(HE_HAVE_STB_DXT)
// Copy the 4x4 texel block at block coord (bx,by) out of an RGBA8 image into `out`
// (64 bytes = 16 px × RGBA). Texels past the image edge — when w/h isn't a multiple
// of 4, i.e. the small mip tail (2x2, 1x1) — clamp to the last valid texel so the
// encoders never read out of bounds and partial edge blocks stay sensible.
static void gatherRGBA8Block(const uint8_t* rgba, uint32_t w, uint32_t h,
                             uint32_t bx, uint32_t by, uint8_t out[64])
{
    for (uint32_t ty = 0; ty < 4; ++ty)
    {
        const uint32_t sy = std::min(by * 4 + ty, h - 1);
        for (uint32_t tx = 0; tx < 4; ++tx)
        {
            const uint32_t sx = std::min(bx * 4 + tx, w - 1);
            const uint8_t* p = rgba + (static_cast<size_t>(sy) * w + sx) * 4;
            uint8_t* d = out + (static_cast<size_t>(ty) * 4 + tx) * 4;
            d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = p[3];
        }
    }
}
#endif

#ifdef HE_HAVE_BC7ENC
// Encode one RGBA8 image to BC7 (16 B / 4x4 block). Empty on bad input. Output size
// is ceil(w/4)*ceil(h/4)*16 — the exact block layout the ASTC path uses, so the
// TextureAsset mip byte-math is identical (see TextureFormat).
// `quality` 0: 16 partitions, no uber (~3x faster than the encoder's default,
// negligible loss — the historic setting). 1: all 64 partitions. 2: 64 and uber
// level 1. Higher uber levels exist and are not offered: level 2+ is minutes per
// texture atlas for a change nobody can see.
static std::vector<uint8_t> encodeBc7(const uint8_t* rgba, uint32_t w, uint32_t h,
                                      uint8_t quality)
{
    if (!rgba || w == 0 || h == 0) return {};
    // bc7enc_compress_block_init() fills global tables once; guard the first call so
    // a worker-thread export can't race it. bc7enc_compress_block itself is stateless.
    static std::once_flag initFlag;
    std::call_once(initFlag, [] { bc7enc_compress_block_init(); });

    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params); // perceptual weights, all BC7 modes
    params.m_max_partitions = quality >= 1 ? BC7ENC_MAX_PARTITIONS : 16;
    params.m_uber_level     = quality >= 2 ? 1 : 0;

    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    std::vector<uint8_t> out(static_cast<size_t>(bw) * bh * 16);
    uint8_t block[64];
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx)
        {
            gatherRGBA8Block(rgba, w, h, bx, by, block);
            // Return value is "block had alpha", not success — it always writes a block.
            bc7enc_compress_block(out.data() + (static_cast<size_t>(by) * bw + bx) * 16,
                                  block, &params);
        }
    return out;
}
#endif

#ifdef HE_HAVE_STB_DXT
// Encode one RGBA8 image to BC3 (DXT5, 16 B / 4x4 block). Empty on bad input. BC3
// carries full alpha (unlike BC1) and is sampled by every desktop GPU incl. macOS
// OpenGL 4.1 (S3TC), the universal fallback where ASTC/BC7 aren't available.
// `quality` 0 takes stb_dxt's normal mode; 1 and 2 its high-quality one (the
// encoder has only the two, and the historic call already asked for the high
// one — so Fast is where this format gets faster, not where it gets worse).
static std::vector<uint8_t> encodeBc3(const uint8_t* rgba, uint32_t w, uint32_t h,
                                      uint8_t quality)
{
    if (!rgba || w == 0 || h == 0) return {};
    const int mode = quality >= 1 ? STB_DXT_HIGHQUAL : STB_DXT_NORMAL;
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    std::vector<uint8_t> out(static_cast<size_t>(bw) * bh * 16);
    uint8_t block[64];
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx)
        {
            gatherRGBA8Block(rgba, w, h, bx, by, block);
            stb_compress_dxt_block(out.data() + (static_cast<size_t>(by) * bw + bx) * 16,
                                   block, /*alpha=*/1, mode); // alpha → DXT5
        }
    return out;
}

// BC1 (DXT1, 8 B / 4x4 block): opaque RGB, the alpha channel is ignored. Half the size
// of BC3 for albedo that carries no alpha. Same `quality` mapping as encodeBc3.
static std::vector<uint8_t> encodeBc1(const uint8_t* rgba, uint32_t w, uint32_t h,
                                      uint8_t quality)
{
    if (!rgba || w == 0 || h == 0) return {};
    const int mode = quality >= 1 ? STB_DXT_HIGHQUAL : STB_DXT_NORMAL;
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    std::vector<uint8_t> out(static_cast<size_t>(bw) * bh * 8);
    uint8_t block[64];
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx)
        {
            gatherRGBA8Block(rgba, w, h, bx, by, block);
            stb_compress_dxt_block(out.data() + (static_cast<size_t>(by) * bw + bx) * 8,
                                   block, /*alpha=*/0, mode);
        }
    return out;
}

// BC4 (8 B / 4x4 block): ONE channel, the R of the RGBA8 mip (G, B, A are dropped).
// For single-channel data: roughness, height, AO, a mask. stb's BC4 has no quality
// knob, so the pack quality setting doesn't change its output.
static std::vector<uint8_t> encodeBc4(const uint8_t* rgba, uint32_t w, uint32_t h)
{
    if (!rgba || w == 0 || h == 0) return {};
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    std::vector<uint8_t> out(static_cast<size_t>(bw) * bh * 8);
    uint8_t block[64], r[16];
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx)
        {
            gatherRGBA8Block(rgba, w, h, bx, by, block);
            for (int t = 0; t < 16; ++t) r[t] = block[t * 4];
            stb_compress_bc4_block(out.data() + (static_cast<size_t>(by) * bw + bx) * 8, r);
        }
    return out;
}

// BC5 (16 B / 4x4 block): TWO channels, R and G of the RGBA8 mip, each its own BC4
// block. Tangent-space normals as XY. Z is not stored: a shader that reads .xyz gets
// z = 0 and has to rebuild it (sqrt(1 - x*x - y*y)).
static std::vector<uint8_t> encodeBc5(const uint8_t* rgba, uint32_t w, uint32_t h)
{
    if (!rgba || w == 0 || h == 0) return {};
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    std::vector<uint8_t> out(static_cast<size_t>(bw) * bh * 16);
    uint8_t block[64], rg[32];
    for (uint32_t by = 0; by < bh; ++by)
        for (uint32_t bx = 0; bx < bw; ++bx)
        {
            gatherRGBA8Block(rgba, w, h, bx, by, block);
            for (int t = 0; t < 16; ++t) { rg[t * 2] = block[t * 4]; rg[t * 2 + 1] = block[t * 4 + 1]; }
            stb_compress_bc5_block(out.data() + (static_cast<size_t>(by) * bw + bx) * 16, rg);
        }
    return out;
}
#endif

// Extract the asset UUID + embedded path + type from a raw .hasset blob.
// META layout: uint16_t type, uint64_t hi, uint64_t lo, string name, string path,
// and — appended, optional — string sourcePath (the import source; see
// ContentManager's buildMetaChunk). This reader stops before the tail, which is
// what makes appending to META safe; stripImportSourceForPack below is the one
// place that cares the field exists at all.
// `type` comes from the HAsset HEADER, not from META's leading uint16: the header
// field is what ContentManager::discoverAssets compares against, so it is the one
// the packed type index has to agree with.
static bool metaFromHasset(const std::vector<uint8_t>& data, HE::UUID& id,
                           std::string& path, uint16_t& type)
{
    HAsset::Reader r;
    if (!r.openData(data)) return false;
    const auto* meta = r.findChunk(HAsset::CHUNK_META);
    if (!meta) return false;
    type = r.assetType();
    size_t off = sizeof(uint16_t); // skip META's own copy of the asset type
    std::string name;
    if (!HAsset::Reader::readPOD(meta->data, off, id.hi))   return false;
    if (!HAsset::Reader::readPOD(meta->data, off, id.lo))   return false;
    if (!HAsset::Reader::readString(meta->data, off, name)) return false;
    if (!HAsset::Reader::readString(meta->data, off, path)) return false;
    return true;
}

// Blank the import SOURCE path in an asset about to be packed. The editor records
// where an asset was imported from (/Users/<name>/Art/Meshes/rock.fbx) so Reimport
// can find the file again — an absolute path on the AUTHOR's machine. It resolves
// to nothing on a player's, and shipping it verbatim inside every packed asset
// hands the author's user name and directory layout to anyone who opens the .hpak.
// So it is dropped here, exactly the way rewriteRefsForPack drops shaderPath and
// texturePaths: a packed asset carries what the runtime reads and nothing else.
//
// The field is BLANKED (length prefix zeroed, characters removed), not cut off at
// the end of the chunk. META's tail is append-only by design, and truncating would
// silently delete any field appended AFTER sourcePath later on — a corruption that
// could only ever show up in packaged builds.
//
// A byte splice rather than a Reader→Writer round-trip: this runs for every asset
// in the pack, hundred-megabyte meshes included, and copying one of those twice to
// shorten a string in its first chunk buys nothing. A blob that is truncated, not
// an .hasset, or carries no source tail is left exactly as it is.
static void stripImportSourceForPack(std::vector<uint8_t>& blob)
{
    if (blob.size() < sizeof(HAsset::FileHeader)) return;
    HAsset::FileHeader hdr{};
    std::memcpy(&hdr, blob.data(), sizeof(hdr));
    if (std::memcmp(hdr.magic, HAsset::k_magic, 4) != 0) return;

    size_t off = sizeof(HAsset::FileHeader);
    for (uint32_t i = 0; i < hdr.chunk_count; ++i)
    {
        if (off + sizeof(HAsset::ChunkHeader) > blob.size()) return;
        HAsset::ChunkHeader ch{};
        std::memcpy(&ch, blob.data() + off, sizeof(ch));
        const size_t payload = off + sizeof(HAsset::ChunkHeader);
        // Bounded against the REMAINDER, never as payload + size: the size is a
        // file value, so the sum can wrap and let a corrupt chunk past.
        if (ch.size > blob.size() - payload) return;
        const size_t chunkBytes = static_cast<size_t>(ch.size);
        if (ch.id != HAsset::CHUNK_META) { off = payload + chunkBytes; continue; }

        const std::vector<uint8_t> meta(blob.begin() + payload,
                                        blob.begin() + payload + chunkBytes);
        size_t      o = sizeof(uint16_t) + 2 * sizeof(uint64_t); // asset type + UUID
        std::string s;
        if (o > meta.size()) return;
        if (!HAsset::Reader::readString(meta, o, s)) return;  // name
        if (!HAsset::Reader::readString(meta, o, s)) return;  // path
        const size_t sourceAt = o;
        // Written before the tail existed → the read runs out of bytes here, and
        // there is nothing to strip.
        if (!HAsset::Reader::readString(meta, o, s)) return;
        if (s.empty()) return;

        // [sourceAt, sourceAt + 4) is the length prefix, [sourceAt + 4, o) the
        // characters; the prefix stays and reads as an empty string.
        blob.erase(blob.begin() + payload + sourceAt + sizeof(uint32_t),
                   blob.begin() + payload + o);
        const uint32_t emptyLen = 0;
        std::memcpy(blob.data() + payload + sourceAt, &emptyLen, sizeof(emptyLen));
        ch.size = chunkBytes - s.size();
        std::memcpy(blob.data() + off, &ch, sizeof(ch));
        return;
    }
}

// Skim a raw material .hasset just far enough for the pack-time approx re-fold
// to resolve INSTANCE parents: its nodeGraphJson + parentMaterialPath. Field
// order mirrors ContentManager's MTRL writer; a short (older) tail simply
// leaves parentOut empty.
static bool mtrlGraphAndParent(const std::vector<uint8_t>& blob,
                               std::string& graphJsonOut, std::string& parentOut)
{
    HAsset::Reader r;
    if (!r.openData(blob)) return false;
    const auto* c = r.findChunk(HAsset::CHUNK_MTRL);
    if (!c) return false;
    size_t o = 0;
    std::string str; std::vector<std::string> vs; std::vector<uint8_t> vb; std::vector<float> vf;
    float f; uint32_t n = 0;
    if (!HAsset::Reader::readString(c->data, o, str)) return false; // shaderPath
    if (!HAsset::Reader::readVec(c->data, o, vs))     return false; // texturePaths
    for (int i = 0; i < 6; ++i)
        if (!HAsset::Reader::readPOD(c->data, o, f))  return false; // PBR scalars
    if (!HAsset::Reader::readString(c->data, o, str)) return false; // customShaderFragGlsl
    if (!HAsset::Reader::readString(c->data, o, graphJsonOut)) return false;
    if (!HAsset::Reader::readPOD(c->data, o, n)) return true;       // pre-params tail ends here
    for (uint32_t i = 0; i < n && o + 4 <= c->data.size(); ++i)
        HAsset::Reader::readPOD(c->data, o, f);                     // shaderParamData (u32 count)
    HAsset::Reader::readVec(c->data, o, vs);   // graphTexturePaths
    HAsset::Reader::readVec(c->data, o, vs);   // graphParamNames
    HAsset::Reader::readVec(c->data, o, vb);   // graphParamTypes
    HAsset::Reader::readVec(c->data, o, vf);   // minmax
    HAsset::Reader::readVec(c->data, o, vs);   // groups
    HAsset::Reader::readVec(c->data, o, vs);   // tooltips
    HAsset::Reader::readString(c->data, o, parentOut);
    return true;
}

// Pack-time reference rewrite: resolve an asset's path-based refs to UUIDs and
// RE-serialize the asset with the path strings dropped — packed assets carry
// UUID refs only (loose editor .hasset files keep paths for debugging):
//   • StaticMesh/SkeletalMesh: MREF (material path) → replaced by MRFU (UUID);
//     MSEC (material sections) keeps its index ranges and gets each entry's
//     path swapped for its UUID in place.
//   • Material: MTRL keeps its PBR scalar tail byte-identical, but shaderPath and
//     texturePaths are written as empty strings; MTLU carries shaderId+textureIds.
//   • Scene: SCNE (object paths) → replaced by SCNU (UUIDs). (objectPaths has no
//     runtime consumer — verified before dropping.)
// A ref whose target isn't in the pack becomes a null UUID placeholder so the
// vectors stay index-parallel; the streaming frontier skips nulls. Assets of any
// other type are returned unchanged.
// RVT 2.0 (Thema 335): a material with an RVT Write / RVT Read node carries GLSL that was generated under whatever the RVT switch
// said when the file was last saved; the cook copies those bytes. So the cook asks the code generator again under the switch of THIS
// export (matRvtEnabled: off = the inline graph, the same shader a graph without the pair makes), by loading the blob into a scratch
// ContentManager (load-time regeneration is where the shader is made) and writing it back the way a save would. Returns false, and
// leaves `out` alone, for everything else: no RVT node in the blob, an asset that is not a material, or a material that calls a
// function (the scratch manager has none to give, so it keeps the GLSL it came with).
static bool rebakeRvtMaterial(const std::vector<uint8_t>& blob, std::vector<uint8_t>& out)
{
    auto has = [&](const char* needle) {
        const size_t n = std::strlen(needle);
        return std::search(blob.begin(), blob.end(), needle, needle + n) != blob.end();
    };
    if (!has("RVT Write") && !has("RVT Read")) return false;
    HAsset::Reader r;
    if (!r.openData(blob) || static_cast<HE::AssetType>(r.assetType()) != HE::AssetType::Material) return false;

    ContentManager scratch;
    const HE::UUID id = scratch.loadAssetFromMemory(blob);
    MaterialAsset* m = id != HE::UUID{} ? scratch.getMaterialMutable(id) : nullptr;
    if (!m || m->nodeGraphJson.empty() || !m->parentMaterialPath.empty()) return false;
    HE::MaterialGraph g;
    if (!HE::materialGraphFromJson(m->nodeGraphJson, g)) return false;
    for (const HE::MatGraphNode& n : g.nodes)
        if (n.type == HE::MatNodeType::FunctionCall) return false;

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path(ec) / ("he_rvt_rebake_" + std::to_string(reinterpret_cast<uintptr_t>(&scratch)) + ".hasset");
    if (ec) return false;
    const bool wrote = scratch.writeAssetTo(*m, tmp.string());
    bool ok = false;
    if (wrote)
    {
        std::ifstream f(tmp, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (!bytes.empty()) { out = std::move(bytes); ok = true; }
    }
    fs::remove(tmp, ec);
    return ok;
}

static std::vector<uint8_t> rewriteRefsForPack(
    const std::vector<uint8_t>& blob,
    const std::unordered_map<std::string, HE::UUID>& pathToUuid,
    const Hpak::PackSettings& settings,
    // Raw source blobs by addressed/META path — lets the approx re-fold walk a
    // material INSTANCE's parent chain to the nearest graph. Null = no lookup.
    const std::unordered_map<std::string, const std::vector<uint8_t>*>* blobByPath = nullptr,
    // Out: everything this call looked up OUTSIDE `blob` — the incremental cache
    // records it so an unchanged asset can be skipped only while all of it still holds.
    Hpak::PackDeps* deps = nullptr)
{
    HAsset::Reader r;
    if (!r.openData(blob)) return blob;
    const auto type = static_cast<HE::AssetType>(r.assetType());

    const bool isMesh      = type == HE::AssetType::StaticMesh || type == HE::AssetType::SkeletalMesh;
    const bool isMat       = type == HE::AssetType::Material;
    const bool isScene     = type == HE::AssetType::Scene;
    const bool isParticles = type == HE::AssetType::ParticleSystem;
    if (!isMesh && !isMat && !isScene && !isParticles) return blob; // no refs to rewrite

    auto resolve = [&](const std::string& p) -> HE::UUID {
        auto it = pathToUuid.find(p);
        const HE::UUID id = it != pathToUuid.end() ? it->second : HE::UUID{};
        if (deps && !p.empty()) deps->refs.emplace_back(p, id);
        return id;
    };

    HAsset::Writer w;
    for (const auto& c : r.chunks())
    {
        if (isMesh && c.id == HAsset::CHUNK_MREF)
        {
            // Replace the material path with its baked UUID.
            size_t o = 0; std::string matPath;
            HAsset::Reader::readString(c.data, o, matPath);
            const HE::UUID mid = matPath.empty() ? HE::UUID{} : resolve(matPath);
            std::vector<uint8_t> d;
            HAsset::Writer::appendPOD(d, mid.hi);
            HAsset::Writer::appendPOD(d, mid.lo);
            w.addChunk(HAsset::CHUNK_MRFU, d.data(), d.size());
            continue;
        }
        if (isMesh && c.id == HAsset::CHUNK_MSEC)
        {
            // Section materials: same bake as MREF, entry by entry, in place —
            // the path is dropped and its UUID written beside the index range.
            // A table the runtime cannot decode is passed through untouched; the
            // loader's coverage check turns it into the one-section fallback.
            std::vector<MeshSection> sections;
            if (!HE::decodeMeshSections(c.data, sections))
            {
                w.addChunk(c.id, c.data.data(), c.data.size());
                continue;
            }
            for (MeshSection& s : sections)
            {
                s.materialId = s.materialPath.empty() ? HE::UUID{} : resolve(s.materialPath);
                s.materialPath.clear();
            }
            const std::vector<uint8_t> d = HE::encodeMeshSections(sections);
            w.addChunk(HAsset::CHUNK_MSEC, d.data(), d.size());
            continue;
        }
        if (isMat && c.id == HAsset::CHUNK_MTRL)
        {
            // ⚠ FIELD-SYNCHRONISED WITH ContentManager::saveAsset's Material case
            // (the MTRL writer) — the skim below walks that exact field order to find
            // byte offsets. Insert/remove/reorder a field there without mirroring it
            // here and the packer copies the wrong byte ranges: the shipped material
            // silently gets garbage params / a missing WPO vertex body, with no error
            // anywhere (every read is bounds-checked and just stops early).
            // Read the two leading path fields, then copy the remaining scalar
            // tail (baseColor/metallic/roughness/opacity + any future additions)
            // byte-verbatim — no fragile re-serialization of the PBR values.
            size_t o = 0; std::string shaderPath; std::vector<std::string> texPaths;
            HAsset::Reader::readString(c.data, o, shaderPath);
            HAsset::Reader::readVec(c.data, o, texPaths);

            // Walk the scalar/string tail (PBR scalars, custom shader, node graph,
            // params) WITHOUT re-serializing it — we only need the byte offset where the
            // node-graph texture paths begin, so we can copy everything before verbatim.
            // graphTexturePaths is DROPPED (baked into MTLU as UUIDs) but graphParamNames
            // (which follows it) must be KEPT so shipped games can setMaterialParam by
            // name — so we re-emit an empty texturePaths vec + the real param names.
            size_t tailStart = o;
            std::string customShaderGlsl;
            std::string nodeGraphJson; // kept: the pack-time approx fold below needs it
            { float f; uint32_t n = 0;
              for (int i = 0; i < 6; ++i) HAsset::Reader::readPOD(c.data, o, f); // baseColor3+met+rough+opacity
              HAsset::Reader::readString(c.data, o, customShaderGlsl); // customShaderFragGlsl
              HAsset::Reader::readString(c.data, o, nodeGraphJson);
              if (HAsset::Reader::readPOD(c.data, o, n))  // param count + floats
                  for (uint32_t i = 0; i < n && o + 4 <= c.data.size(); ++i) HAsset::Reader::readPOD(c.data, o, f);
            }
            const size_t graphTexOffset = o;
            std::vector<std::string> graphTexPaths;
            HAsset::Reader::readVec(c.data, o, graphTexPaths); // node-graph textures (dropped)
            std::vector<std::string> graphParamNames;
            HAsset::Reader::readVec(c.data, o, graphParamNames); // param names (kept)
            std::vector<uint8_t> graphParamTypes;
            HAsset::Reader::readVec(c.data, o, graphParamTypes); // param widget kinds (kept)
            const size_t afterTypes = o; // everything after is copied verbatim below

            // Skim ahead (bounds-checked) to the WPO vertex body so PSHD can bake the
            // matching custom vertex. Layout after graphParamTypes: minmax, groups,
            // tooltips, parentPath, overriddenParams, switchNames, switchValues,
            // blendMode, customShaderVertGlsl.
            std::string customVertBody;
            std::string parentPath;    // instance parent — approx re-fold walks it
            std::vector<std::string> switchNames;  // instance switch permutation —
            std::vector<uint8_t>     switchValues; // the fold takes the same branches
            std::string customGBufGlsl; // the deferred tail: PSHD bakes its fragment too
            size_t afterGBuf = 0;      // end of customShaderGBufGlsl (approx tail follows)
            bool   tailReachedGBuf = false;
            {
                size_t o2 = afterTypes;
                std::vector<float> mm; std::vector<std::string> sv; std::vector<uint8_t> bv;
                uint8_t bm = 0;
                HAsset::Reader::readVec(c.data, o2, mm);   // minmax
                HAsset::Reader::readVec(c.data, o2, sv);   // groups
                HAsset::Reader::readVec(c.data, o2, sv);   // tooltips
                HAsset::Reader::readString(c.data, o2, parentPath);
                HAsset::Reader::readVec(c.data, o2, sv);   // overridden params
                HAsset::Reader::readVec(c.data, o2, switchNames);
                HAsset::Reader::readVec(c.data, o2, switchValues);
                HAsset::Reader::readPOD(c.data, o2, bm);   // blend mode
                HAsset::Reader::readString(c.data, o2, customVertBody);
                // Continue to the end of customShaderGBufGlsl — the GI-hit
                // approximation (approxBaseColor/…) sits after it and is
                // RE-COMPUTED at pack time below.
                tailReachedGBuf = HAsset::Reader::readVec(c.data, o2, sv)     // graphLayerNames
                               && HAsset::Reader::readString(c.data, o2, customGBufGlsl); // customShaderGBufGlsl
                afterGBuf = o2;
            }

            std::vector<uint8_t> mtrl;
            HAsset::Writer::appendString(mtrl, std::string{});           // shaderPath dropped
            HAsset::Writer::appendVec(mtrl, std::vector<std::string>{}); // texturePaths dropped
            mtrl.insert(mtrl.end(), c.data.begin() + tailStart, c.data.begin() + graphTexOffset); // scalar tail verbatim
            HAsset::Writer::appendVec(mtrl, std::vector<std::string>{}); // graphTexturePaths dropped (baked to MTLU)
            HAsset::Writer::appendVec(mtrl, graphParamNames);            // graphParamNames kept for runtime
            HAsset::Writer::appendVec(mtrl, graphParamTypes);            // graphParamTypes kept for runtime
            // Post-v9 tail (metadata, instance info, blend mode, WPO vertex body,
            // layer names, G-buffer GLSL): copy BYTE-VERBATIM so new fields ship
            // without the packer learning each one.
            //
            // EXCEPTION — the GI-hit approximation (the trailing approxBaseColor/
            // approxEmissive/slots/metallic/roughness block): the editor bakes it
            // only when a material is RE-SAVED, so files written before the
            // feature carry none and their packed reflections fell back to white.
            // The packer therefore RE-FOLDS it from the node graph right here
            // (matGraphApproxSurface — same call the editor uses) and re-emits a
            // fresh block; stale/missing source bytes are skipped. Material
            // INSTANCES carry no graph of their own — their fold walks the
            // parent chain (parentMaterialPath, capped) to the nearest ancestor
            // WITH a graph; the slot mapping still uses the INSTANCE's own
            // param-name table (copied from the parent at sync, so a Param-
            // driven colour resolves against the instance's overridden values
            // at runtime — exactly syncMaterialInstance's semantics). Only
            // hand-written-GLSL materials keep their tail verbatim.
            std::string foldGraphJson = nodeGraphJson;
            if (tailReachedGBuf && foldGraphJson.empty()
                && !parentPath.empty() && blobByPath)
            {
                std::string walk = parentPath;
                for (int depth = 0; depth < 8 && !walk.empty(); ++depth)
                {
                    const auto itp = blobByPath->find(walk);
                    const bool have = itp != blobByPath->end() && itp->second;
                    if (deps)
                        deps->parents.emplace_back(walk, have
                            ? Hpak::hash64(itp->second->data(), itp->second->size()) : 0ull);
                    if (!have) break;
                    std::string pj, pnext;
                    if (!mtrlGraphAndParent(*itp->second, pj, pnext)) break;
                    if (!pj.empty()) { foldGraphJson = pj; break; }
                    if (pnext == walk) break; // self-referential chain guard
                    walk = pnext;
                }
            }
            bool refold = false;
            HE::MatApproxSurface ap;
            if (tailReachedGBuf && !foldGraphJson.empty())
            {
                HE::MaterialGraph g;
                if (HE::materialGraphFromJson(foldGraphJson, g))
                {
                    // Switch-override instances: the fold takes the SAME
                    // branches codegen takes for this permutation, so a switch
                    // that swaps the BaseColor path reflects its own colour.
                    std::map<std::string, bool> swOv;
                    for (size_t i = 0; i < switchNames.size()
                                    && i < switchValues.size(); ++i)
                        swOv[switchNames[i]] = switchValues[i] != 0;
                    ap = HE::matGraphApproxSurface(g, swOv.empty() ? nullptr : &swOv);
                    refold = true;
                }
            }
            if (refold)
            {
                mtrl.insert(mtrl.end(), c.data.begin() + afterTypes, c.data.begin() + afterGBuf);
                auto slotOf = [&](const std::string& nm) -> int32_t
                {
                    if (nm.empty()) return -1;
                    for (size_t i = 0; i < graphParamNames.size(); ++i)
                        if (graphParamNames[i] == nm) return static_cast<int32_t>(i);
                    return -1;
                };
                for (int k = 0; k < 3; ++k) HAsset::Writer::appendPOD(mtrl, ap.baseColor[k]);
                for (int k = 0; k < 3; ++k) HAsset::Writer::appendPOD(mtrl, ap.emissive[k]);
                HAsset::Writer::appendPOD(mtrl, slotOf(ap.baseColorParam));
                HAsset::Writer::appendPOD(mtrl, slotOf(ap.emissiveParam));
                HAsset::Writer::appendPOD(mtrl, ap.metallic);
                HAsset::Writer::appendPOD(mtrl, ap.roughness);
                for (int i = 0; i < HE::kMatApproxLayerColors; ++i)
                    for (int k = 0; k < 3; ++k)
                        HAsset::Writer::appendPOD(mtrl, ap.layerColor[i][k]);
                const int32_t layerCount = std::min(ap.layerCount, HE::kMatApproxLayerColors);
                HAsset::Writer::appendPOD(mtrl, layerCount);
                // Skip the source's own approx block (92 B current, 40 B the
                // pre-landscape-split revision, 32 B the pre-metallic one, 0 B
                // pre-feature) and pass any FUTURE fields after it verbatim.
                const size_t rem  = c.data.size() - afterGBuf;
                const size_t skip = rem >= 92 ? 92 : (rem >= 40 ? 40 : (rem >= 32 ? 32 : rem));
                mtrl.insert(mtrl.end(), c.data.begin() + afterGBuf + skip, c.data.end());
            }
            else
                mtrl.insert(mtrl.end(), c.data.begin() + afterTypes, c.data.end());
            w.addChunk(HAsset::CHUNK_MTRL, mtrl.data(), mtrl.size());

            const HE::UUID sid = shaderPath.empty() ? HE::UUID{} : resolve(shaderPath);
            std::vector<HE::UUID> texIds; texIds.reserve(texPaths.size());
            for (const auto& tp : texPaths) texIds.push_back(resolve(tp));
            std::vector<HE::UUID> graphTexIds; graphTexIds.reserve(graphTexPaths.size());
            for (const auto& tp : graphTexPaths) graphTexIds.push_back(resolve(tp));
            std::vector<uint8_t> d;
            HAsset::Writer::appendPOD(d, sid.hi);
            HAsset::Writer::appendPOD(d, sid.lo);
            HAsset::Writer::appendVec(d, texIds);
            HAsset::Writer::appendVec(d, graphTexIds); // baked node-graph textures
            w.addChunk(HAsset::CHUNK_MTLU, d.data(), d.size());

            // Precompile this material's shader for the chosen backends (CHUNK_PSHD) so
            // the shipped game never cross-compiles. The editor supplies the compiler.
            //
            // Not for an instance with switch overrides: ContentManager::syncMaterialInstance
            // regenerates its shader from the PARENT's graph at load and discards whatever
            // PSHD it carries (the permutation differs from the GLSL stored here), so baking
            // it only ships bytes nothing reads. Its parent keeps its graph and its own PSHD.
            if (!customShaderGlsl.empty() && switchNames.empty()
                && settings.shaderBackends != 0 && settings.compileShaderVariants)
            {
                std::vector<uint8_t> pshd = settings.compileShaderVariants(
                    customShaderGlsl, customVertBody, tailReachedGBuf ? customGBufGlsl : std::string{},
                    settings.shaderBackends);
                if (!pshd.empty()) w.addChunk(HAsset::CHUNK_PSHD, pshd.data(), pshd.size());
            }
            continue;
        }
        if (isParticles && c.id == HAsset::CHUNK_PTGR)
        {
            // The node graph carries meshAssetId/materialAssetId as UUIDs already
            // (particleGraphToJson never stores paths) — nothing to rewrite, unlike
            // Material's MTRL. Pass through verbatim, then additionally bake the
            // color/alpha-over-life shader for the chosen backends (CHUNK_PPSD).
            w.addChunk(c.id, c.data.data(), c.data.size());
            if (settings.shaderBackends != 0 && settings.compileParticleShaderVariants)
            {
                const std::string json(reinterpret_cast<const char*>(c.data.data()), c.data.size());
                std::vector<uint8_t> ppsd = settings.compileParticleShaderVariants(json, settings.shaderBackends);
                if (!ppsd.empty()) w.addChunk(HAsset::CHUNK_PPSD, ppsd.data(), ppsd.size());
            }
            continue;
        }
        if (isScene && c.id == HAsset::CHUNK_SCNE)
        {
            size_t o = 0; std::vector<std::string> objPaths;
            HAsset::Reader::readVec(c.data, o, objPaths);
            std::vector<HE::UUID> objIds; objIds.reserve(objPaths.size());
            for (const auto& op : objPaths) objIds.push_back(resolve(op));
            std::vector<uint8_t> d;
            HAsset::Writer::appendVec(d, objIds);
            w.addChunk(HAsset::CHUNK_SCNU, d.data(), d.size());
            continue;
        }
        w.addChunk(c.id, c.data.data(), c.data.size()); // everything else verbatim
    }
    return w.toBytes(r.assetType());
}

void HpakWriter::addEntry(const HE::UUID& id, const std::vector<uint8_t>& hassetData,
                          const Hpak::PackSettings& settings)
{
    PendingEntry e;
    e.uuid     = id;
    e.origSize = static_cast<uint32_t>(hassetData.size());
    e.codec    = static_cast<uint8_t>(Hpak::Codec::Store);
    e.flags    = 0;
    std::memset(e.nonce, 0, sizeof(e.nonce));

    // Step 1: compress via the requested codec (falls back to Store on failure
    // or when the codec's library is unavailable at build time).
    const uint8_t* src     = hassetData.data();
    size_t         srcSize = hassetData.size();
    std::vector<uint8_t> compressed; // populated when a codec succeeds

    if (settings.codec == Hpak::Codec::LZ4 && srcSize > 0)
    {
#ifdef HE_HAVE_LZ4
        const int bound = LZ4_compressBound(static_cast<int>(srcSize));
        compressed.resize(static_cast<size_t>(bound));
        const int level  = settings.level > 0 ? settings.level : 9; // LZ4HC default
        const int written = LZ4_compress_HC(
            reinterpret_cast<const char*>(src),
            reinterpret_cast<char*>(compressed.data()),
            static_cast<int>(srcSize), bound, level);
        if (written > 0)
        {
            compressed.resize(static_cast<size_t>(written));
            src     = compressed.data();
            srcSize = compressed.size();
            e.codec = static_cast<uint8_t>(Hpak::Codec::LZ4);
        }
#endif
    }
    else if (settings.codec == Hpak::Codec::Zstd && srcSize > 0)
    {
#ifdef HE_HAVE_ZSTD
        const size_t bound = ZSTD_compressBound(srcSize);
        compressed.resize(bound);
        const int level = settings.level > 0 ? settings.level : 19; // ship default
        const size_t written = ZSTD_compress(
            compressed.data(), bound, src, srcSize, level);
        if (!ZSTD_isError(written) && written > 0)
        {
            compressed.resize(written);
            src     = compressed.data();
            srcSize = compressed.size();
            e.codec = static_cast<uint8_t>(Hpak::Codec::Zstd);
        }
#endif
    }

    // Step 2: encrypt (AES-256-GCM) if requested and a crypto backend is present.
    // The stored blob becomes ciphertext || 16-byte auth tag, with a fresh random
    // 96-bit nonce recorded in the entry. Obfuscation, not a security guarantee
    // (see Aes256Gcm.h). Falls back to storing plaintext if encryption fails.
    if (settings.encrypt && Hpak::cryptoAvailable())
    {
        uint8_t nonce[12];
        std::vector<uint8_t> ct;
        if (Hpak::randomBytes(nonce, sizeof(nonce)) &&
            Hpak::aesGcmEncrypt(settings.key, nonce, src, srcSize, ct))
        {
            e.flags |= Hpak::kFlagEncrypted;
            std::memcpy(e.nonce, nonce, sizeof(nonce));
            e.data = std::move(ct);
        }
        else
        {
            e.data.assign(src, src + srcSize);
        }
    }
    else
    {
        e.data.assign(src, src + srcSize);
    }

    // Step 3: integrity hash over the stored bytes
    e.contentHash = Hpak::hash64(e.data.data(), e.data.size());

    m_entries.push_back(std::move(e));
}

void HpakWriter::addPackedEntry(const HE::UUID& id, const HpakReader::StoredEntry& stored)
{
    PendingEntry e;
    e.uuid        = id;
    e.data        = stored.data;
    e.origSize    = stored.origSize;
    e.contentHash = stored.contentHash;
    e.codec       = stored.codec;
    e.flags       = stored.flags;
    std::memcpy(e.nonce, stored.nonce, sizeof(e.nonce));
    m_entries.push_back(std::move(e));
}

bool HpakWriter::addAlias(const HE::UUID& id, const HE::UUID& target)
{
    size_t owner = m_entries.size();
    for (size_t i = m_entries.size(); i-- > 0;)
        if (m_entries[i].uuid == target) { owner = i; break; }
    if (owner == m_entries.size()) return false;
    if (m_entries[owner].aliasOf >= 0)
        owner = static_cast<size_t>(m_entries[owner].aliasOf); // an alias of an alias shares the owner

    PendingEntry e;
    e.uuid        = id;
    e.origSize    = m_entries[owner].origSize;
    e.contentHash = m_entries[owner].contentHash;
    e.codec       = m_entries[owner].codec;
    e.flags       = m_entries[owner].flags;
    std::memcpy(e.nonce, m_entries[owner].nonce, sizeof(e.nonce));
    e.aliasOf     = static_cast<int64_t>(owner);
    m_entries.push_back(std::move(e));
    return true;
}

// A static mesh's detail levels (HAsset::CHUNK_MLOD) become entries of their own: the
// game loads a level by its UUID like any mesh (and the cook below gives it the same
// MVBO), so nothing at runtime has to know levels were ever inside another file. The
// base keeps its level index (MLDI), whose raw UUIDs are also what lets the reach
// filter follow a reached mesh to its levels. Each level gets the base's material
// slots, by index, written into its MSEC — the loose file leaves them empty — so the
// reference rewrite turns them into UUIDs like every other section. False (nothing
// changed) for a mesh without levels.
static bool splitMeshLods(std::vector<uint8_t>& baseBytes,
                          std::vector<std::pair<HE::UUID, std::vector<uint8_t>>>& levels)
{
    HAsset::Reader r;
    if (!r.openData(baseBytes)) return false;
    const auto* lodChunk = r.findChunk(HAsset::CHUNK_MLOD);
    if (!lodChunk) return false;
    std::vector<std::vector<uint8_t>> blobs;
    if (!HE::decodeMeshLodBlobs(lodChunk->data, blobs)) return false;

    std::vector<MeshSection> slots;
    if (const auto* c = r.findChunk(HAsset::CHUNK_MSEC)) HE::decodeMeshSections(c->data, slots);
    const auto* mref = r.findChunk(HAsset::CHUNK_MREF);

    for (const std::vector<uint8_t>& blob : blobs)
    {
        HAsset::Reader lr;
        if (!lr.openData(blob)) continue;
        HE::UUID id; std::string path; uint16_t type = 0;
        if (!metaFromHasset(blob, id, path, type) || id == HE::UUID{}) continue;
        HAsset::Writer w;
        for (const HAsset::Reader::Chunk& c : lr.chunks())
        {
            if (c.id == HAsset::CHUNK_MREF && mref) { w.addChunk(c.id, mref->data.data(), mref->data.size()); continue; }
            if (c.id == HAsset::CHUNK_MSEC)
            {
                std::vector<MeshSection> secs;
                if (HE::decodeMeshSections(c.data, secs) && !slots.empty())
                {
                    for (size_t k = 0; k < secs.size(); ++k)
                    {
                        const MeshSection& slot = slots[std::min(k, slots.size() - 1)];
                        secs[k].materialPath = slot.materialPath;
                        secs[k].materialId   = slot.materialId;
                    }
                    const auto b = HE::encodeMeshSections(secs);
                    w.addChunk(c.id, b.data(), b.size());
                    continue;
                }
            }
            w.addChunk(c.id, c.data.data(), c.data.size());
        }
        levels.emplace_back(id, w.toBytes(lr.assetType()));
    }

    HAsset::Writer base;
    for (const HAsset::Reader::Chunk& c : r.chunks())
        if (c.id != HAsset::CHUNK_MLOD) base.addChunk(c.id, c.data.data(), c.data.size());
    baseBytes = base.toBytes(r.assetType());
    return true;
}

// A static mesh's cluster DAG with its pages apart (gpu-driven step 16d, HAsset::CHUNK_CLDH): CLOD becomes the head and
// its page table, and every page outside the roots' closure an entry of its own (raw page bytes, HE::clusterPageId), so
// the game reads only the pages a view needs. False (blob untouched) for a mesh without a DAG or one with nothing to page.
static bool splitClusterChunk(std::vector<uint8_t>& blob, std::vector<std::pair<HE::UUID, std::vector<uint8_t>>>& pages)
{
    HAsset::Reader r;
    if (!r.openData(blob) || static_cast<HE::AssetType>(r.assetType()) != HE::AssetType::StaticMesh) return false;
    const auto* clod = r.findChunk(HAsset::CHUNK_CLOD);
    if (!clod) return false;
    HE::UUID id; std::string path; uint16_t type = 0;
    if (!metaFromHasset(blob, id, path, type) || id == HE::UUID{}) return false;
    std::vector<uint8_t> cldh;
    if (!HE::splitClusterPages(clod->data, id, cldh, pages)) return false;
    HAsset::Writer w;
    for (const HAsset::Reader::Chunk& c : r.chunks())
        if (c.id == HAsset::CHUNK_CLOD) w.addChunk(HAsset::CHUNK_CLDH, cldh.data(), cldh.size());
        else w.addChunk(c.id, c.data.data(), c.data.size());
    blob = w.toBytes(r.assetType());
    return true;
}

// A static mesh whose file has no cluster DAG, or an older builder's, gets the one settings.clusterDag has for it; before the
// input hash, so an incremental pack sees the mesh change when its DAG does. An empty CHUNK_CLOD is the mesh's "none wanted".
static void addDerivedClusters(std::vector<uint8_t>& blob, const std::string& relPath, const Hpak::PackSettings& settings)
{
    HAsset::Reader r;
    if (!settings.clusterDag || !r.openData(blob) || static_cast<HE::AssetType>(r.assetType()) != HE::AssetType::StaticMesh) return;
    const auto* clod = r.findChunk(HAsset::CHUNK_CLOD);
    if (r.findChunk(HAsset::CHUNK_CLDH) || (clod && (clod->data.empty() || HE::clusterMeshVersion(clod->data) >= HE::kClusterMeshVersion))) return;
    const std::vector<uint8_t> dag = settings.clusterDag(relPath);
    if (dag.empty()) return;
    HAsset::Writer w;
    for (const HAsset::Reader::Chunk& c : r.chunks())
        if (c.id != HAsset::CHUNK_CLOD) w.addChunk(c.id, c.data.data(), c.data.size());
    w.addChunk(HAsset::CHUNK_CLOD, dag.data(), dag.size());
    blob = w.toBytes(r.assetType());
}

static bool hasClusterChunk(const std::vector<uint8_t>& blob)
{
    HAsset::Reader r;
    return r.openData(blob) && r.findChunk(HAsset::CHUNK_CLOD) != nullptr;
}

// Box-downsample an RGBA8 image to half size (min 1px), averaging each 2x2 block
// (clamped on odd dimensions). Used to bake the mip chain at pack time.
static std::vector<uint8_t> halveRGBA8(const uint8_t* src, uint32_t w, uint32_t h,
                                       uint32_t& outW, uint32_t& outH)
{
    outW = std::max<uint32_t>(1, w / 2);
    outH = std::max<uint32_t>(1, h / 2);
    std::vector<uint8_t> out(static_cast<size_t>(outW) * outH * 4);
    for (uint32_t y = 0; y < outH; ++y)
    {
        const uint32_t y0 = std::min(y * 2, h - 1), y1 = std::min(y * 2 + 1, h - 1);
        for (uint32_t x = 0; x < outW; ++x)
        {
            const uint32_t x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1);
            for (int c = 0; c < 4; ++c)
            {
                const uint32_t s = src[(y0 * w + x0) * 4 + c] + src[(y0 * w + x1) * 4 + c]
                                 + src[(y1 * w + x0) * 4 + c] + src[(y1 * w + x1) * 4 + c];
                out[(y * outW + x) * 4 + c] = static_cast<uint8_t>((s + 2) / 4);
            }
        }
    }
    return out;
}

// Cook a full RGBA8 texture: bake the whole mip chain into PIXL (level 0 first,
// then each halved level) and record mipLevels in TXMI. The runtime uploads the
// levels directly (Metal gains mips it never had; GL drops glGenerateMipmap).
// Level 0 stays the leading bytes, so backends that don't read mips are unaffected.
// `targetFormat` is a HE::TextureFormat value: 0 keeps RGBA8, 1 ASTC_4x4, 2 BC7,
// 3 BC3, 4 BC1, 5 BC4, 6 BC5 — each mip is block-compressed to it (all encoding done
// here at pack time), degrading to RGBA8 whenever that encoder isn't built or a level
// fails to encode. BC4 keeps only R and BC5 only R and G of the source.
//
// A texture ARRAY (layers > 1) is only cooked when PackSettings::cookTextureArrays asks
// for it. It arrives with its mip chains already baked per slice
// (HE::buildTextureArray), so its levels are not rebuilt: every slice and level is
// encoded as it stands, `layers` and `mipLevels` are kept, and the payload is the
// slice-major concatenation HE::textureArraySliceBytes describes for `format`.
static std::vector<uint8_t> cookTexture(HAsset::Reader& r, uint8_t targetFormat,
                                        uint8_t quality, bool cookArrays)
{
    const HAsset::Reader::Chunk* tm = nullptr;
    const HAsset::Reader::Chunk* px = nullptr;
    for (const auto& c : r.chunks())
    {
        if      (c.id == HAsset::CHUNK_TXMI) tm = &c;
        else if (c.id == HAsset::CHUNK_PIXL) px = &c;
    }
    if (!tm || !px) return {};

    size_t o = 0;
    uint32_t width = 0, height = 0, channels = 0;
    // Shared codec: also accepts the legacy size_t layout of loose .hasset files
    // written by an older build (see HAsset::readTextureHeader).
    if (!HAsset::readTextureHeader(tm->data, o, width, height, channels)) return {};
    uint32_t existingMips = 1;
    if (o + sizeof(uint32_t) <= tm->data.size()) HAsset::Reader::readPOD(tm->data, o, existingMips);
    // The loose asset's cook tail continues with format + srgb. The format byte only
    // matters for arrays (a plain texture is cooked only from a single-level RGBA8
    // source, see below), but the sRGB flag is the importer's colour-vs-data decision
    // and MUST survive the cook: the runtime picks the sampler's pixel format from it.
    // Absent tail (pre-cook TXMI) → linear, as the loader defaults it.
    uint8_t srcFormat = 0, srgb = 0;
    if (o + 1 <= tm->data.size()) HAsset::Reader::readPOD(tm->data, o, srcFormat);
    if (o + 1 <= tm->data.size()) HAsset::Reader::readPOD(tm->data, o, srgb);
    uint32_t layers = 1;
    if (o + sizeof(uint32_t) <= tm->data.size()) HAsset::Reader::readPOD(tm->data, o, layers);
    if (layers == 0) layers = 1;

    // Block-compress each RGBA8 level to the requested format. The source stride is
    // width*4 and the encoded blocks concatenate the same way (the byte size per level
    // is HE::textureLevelBytes). Any missing encoder or failed level falls the whole
    // texture back to RGBA8 — the runtime then samples it uncompressed instead of a
    // broken format.
    auto encodeLevel = [targetFormat, quality](const uint8_t* src, uint32_t lw, uint32_t lh)
        -> std::vector<uint8_t>
    {
        (void)quality;   // unused when no encoder is built
        switch (targetFormat)
        {
#ifdef HE_HAVE_ASTCENC
        case 1: return encodeAstc4x4(src, lw, lh, quality);
#endif
#ifdef HE_HAVE_BC7ENC
        case 2: return encodeBc7(src, lw, lh, quality);
#endif
#ifdef HE_HAVE_STB_DXT
        case 3: return encodeBc3(src, lw, lh, quality);
        case 4: return encodeBc1(src, lw, lh, quality);
        case 5: return encodeBc4(src, lw, lh);
        case 6: return encodeBc5(src, lw, lh);
#endif
        default: return {}; // unknown / unbuilt encoder → RGBA8 fallback
        }
    };
    // Encode `slices` consecutive mip chains of `count` levels each, starting at w x h,
    // from tightly packed RGBA8 `src`. False when any level fails.
    // Slices are independent chains and the encoders are stateless, so an array's slices are
    // encoded on a few threads (a 13-slice 2048^2 BC7 array is minutes on one); the output
    // order stays slice-major. A single chain (a plain texture) is encoded inline.
    auto encodeChains = [&](const uint8_t* src, uint32_t slices, uint32_t count,
                            std::vector<uint8_t>& dst) -> bool
    {
        size_t chainBytes = 0;   // RGBA8 bytes of one slice's chain
        { uint32_t lw = width, lh = height;
          for (uint32_t l = 0; l < count; ++l)
          { chainBytes += static_cast<size_t>(lw) * lh * 4; lw = std::max<uint32_t>(1, lw >> 1); lh = std::max<uint32_t>(1, lh >> 1); } }
        auto encodeSlice = [&](uint32_t s, std::vector<uint8_t>& out) -> bool
        {
            size_t off = static_cast<size_t>(s) * chainBytes;
            uint32_t lw = width, lh = height;
            for (uint32_t l = 0; l < count; ++l)
            {
                std::vector<uint8_t> enc = encodeLevel(src + off, lw, lh);
                if (enc.empty()) return false;
                out.insert(out.end(), enc.begin(), enc.end());
                off += static_cast<size_t>(lw) * lh * 4;
                lw = std::max<uint32_t>(1, lw >> 1);
                lh = std::max<uint32_t>(1, lh >> 1);
            }
            return true;
        };
        std::vector<std::vector<uint8_t>> parts(slices);
        std::atomic<uint32_t> next{0};
        std::atomic<bool> failed{false};
        auto worker = [&]
        {
            for (uint32_t s; !failed && (s = next.fetch_add(1)) < slices;)
                if (!encodeSlice(s, parts[s])) failed = true;
        };
        const uint32_t threads = std::min<uint32_t>(slices, std::max(1u, std::thread::hardware_concurrency()));
        std::vector<std::thread> pool;
        for (uint32_t t = 1; t < threads; ++t) pool.emplace_back(worker);
        worker();
        for (auto& t : pool) t.join();
        if (failed) return false;
        for (const auto& p : parts) dst.insert(dst.end(), p.begin(), p.end());
        return true;
    };

    std::vector<uint8_t> levels;
    std::vector<float>   sliceMeans; // arrays only, see CHUNK_TXSM
    uint8_t  format = 0; // HE::TextureFormat value
    uint32_t count  = 1;
    if (layers > 1)
    {
        // Only an RGBA8 array that is to be compressed is touched; anything else ships
        // as it is (already cooked, already compressed, or no target set).
        if (!cookArrays || targetFormat == 0 || srcFormat != 0 || channels != 4 || width == 0 || height == 0)
            return {};
        count = std::max<uint32_t>(1, existingMips);
        if (px->data.size() != static_cast<size_t>(layers) * HE::textureArraySliceBytes(width, height, count))
            return {};
        // The CPU cannot read BC7 / ASTC back, and the GI landscape colours are the mean of
        // five slices — so the means leave here, computed from the RGBA8 the encoder sees.
        if (!HE::bakeTextureArraySliceMeans(px->data.data(), px->data.size(), width, height, count,
                                            layers, srgb != 0, sliceMeans)) return {};
        if (!encodeChains(px->data.data(), layers, count, levels)) return {};
        format = targetFormat;
    }
    else
    {
        // Only cook plain single-level RGBA8 base textures (skip already-cooked,
        // sub-2px, or non-RGBA8/odd-sized payloads — nothing to gain / can't halve).
        if (channels != 4 || width < 2 || height < 2 || existingMips > 1) return {};
        if (px->data.size() != static_cast<size_t>(width) * height * 4) return {};

        // Build the RGBA8 mip chain first (also the fallback if compression is unavailable).
        std::vector<uint8_t> rgbaLevels = px->data;  // level 0
        std::vector<uint8_t> prev       = px->data;
        uint32_t cw = static_cast<uint32_t>(width), ch = static_cast<uint32_t>(height);
        while (cw > 1 || ch > 1)
        {
            uint32_t nw = 0, nh = 0;
            std::vector<uint8_t> lvl = halveRGBA8(prev.data(), cw, ch, nw, nh);
            rgbaLevels.insert(rgbaLevels.end(), lvl.begin(), lvl.end());
            prev = std::move(lvl); cw = nw; ch = nh; ++count;
        }

        levels = std::move(rgbaLevels);
        if (targetFormat != 0)
        {
            std::vector<uint8_t> enc;
            if (encodeChains(levels.data(), 1, count, enc)) { levels = std::move(enc); format = targetFormat; }
        }
    }

    HAsset::Writer w;
    for (const auto& c : r.chunks())
    {
        if (c.id == HAsset::CHUNK_TXMI)
        {
            std::vector<uint8_t> b;
            HAsset::appendTextureHeader(b, width, height, channels);
            HAsset::Writer::appendPOD(b, count);
            HAsset::Writer::appendPOD(b, format);
            HAsset::Writer::appendPOD(b, static_cast<uint8_t>(srgb ? 1 : 0)); // as imported
            if (layers > 1) HAsset::Writer::appendPOD(b, layers);            // arrays only, like saveAsset
            w.addChunk(HAsset::CHUNK_TXMI, b.data(), b.size());
        }
        else if (c.id == HAsset::CHUNK_PIXL)
            w.addChunk(HAsset::CHUNK_PIXL, levels.data(), levels.size());
        else if (c.id != HAsset::CHUNK_TXSM) // re-baked below
            w.addChunk(c.id, c.data.data(), c.data.size());
    }
    if (!sliceMeans.empty())
    {
        std::vector<uint8_t> b; HAsset::Writer::appendVec(b, sliceMeans);
        w.addChunk(HAsset::CHUNK_TXSM, b.data(), b.size());
    }
    return w.toBytes(r.assetType());
}

std::vector<uint8_t> Hpak::cookTextureBlob(const std::vector<uint8_t>& blob, uint8_t format,
                                                 uint8_t quality)
{
    HAsset::Reader r;
    if (!r.openData(blob) || static_cast<HE::AssetType>(r.assetType()) != HE::AssetType::Texture) return blob;
    std::vector<uint8_t> cooked = cookTexture(r, format, quality, /*cookArrays=*/true);
    return cooked.empty() ? blob : cooked;
}

// Pack-time asset cook: transform an already-ref-rewritten .hasset blob into a
// runtime-optimal form. Today: static meshes are pre-interleaved into the exact
// 8-float (pos3+norm3+uv2) GPU layout both backends build at runtime, with a
// baked AABB (CHUNK_MVBO replacing VERT/NORM/TEXC; INDX kept); RGBA8 textures get
// their full mip chain baked into PIXL. Unknown/uncookable assets pass through
// unchanged. Must be lossless w.r.t. what the runtime uploads.
static std::vector<uint8_t> cookForPack(const std::vector<uint8_t>& blob, uint8_t textureCompression,
                                        uint8_t textureQuality, bool cookTextureArrays)
{
    HAsset::Reader r;
    if (!r.openData(blob)) return blob;
    const HE::AssetType type = static_cast<HE::AssetType>(r.assetType());
    if (type == HE::AssetType::Texture)
    {
        std::vector<uint8_t> cooked = cookTexture(r, textureCompression, textureQuality, cookTextureArrays);
        return cooked.empty() ? blob : cooked;
    }
    if (type != HE::AssetType::StaticMesh) return blob;

    // Pull the SoA geometry out of the raw chunks.
    const HAsset::Reader::Chunk* vc = nullptr;
    const HAsset::Reader::Chunk* nc = nullptr;
    const HAsset::Reader::Chunk* tc = nullptr;
    for (const auto& c : r.chunks())
    {
        if      (c.id == HAsset::CHUNK_VERT) vc = &c;
        else if (c.id == HAsset::CHUNK_NORM) nc = &c;
        else if (c.id == HAsset::CHUNK_TEXC) tc = &c;
    }
    if (!vc) return blob; // nothing to cook (already cooked, or empty)

    std::vector<float> positions, normals, uvs;
    { size_t o = 0; HAsset::Reader::readVec(vc->data, o, positions); }
    if (nc) { size_t o = 0; HAsset::Reader::readVec(nc->data, o, normals); }
    if (tc) { size_t o = 0; HAsset::Reader::readVec(tc->data, o, uvs); }
    if (positions.empty() || positions.size() % 3 != 0) return blob;

    const uint32_t vertexCount = static_cast<uint32_t>(positions.size() / 3);

    // Interleave + AABB — byte-identical to the backends' upload loops
    // (OpenGLRenderer.cpp / MetalRenderer.mm), so the cooked buffer uploads 1:1.
    std::vector<float> interleaved;
    interleaved.reserve(static_cast<size_t>(vertexCount) * 8);
    float mn[3] = {  1e30f,  1e30f,  1e30f };
    float mx[3] = { -1e30f, -1e30f, -1e30f };
    for (uint32_t v = 0; v < vertexCount; ++v)
    {
        const float px = positions[v*3+0], py = positions[v*3+1], pz = positions[v*3+2];
        interleaved.push_back(px); interleaved.push_back(py); interleaved.push_back(pz);
        mn[0] = std::min(mn[0], px); mn[1] = std::min(mn[1], py); mn[2] = std::min(mn[2], pz);
        mx[0] = std::max(mx[0], px); mx[1] = std::max(mx[1], py); mx[2] = std::max(mx[2], pz);
        if (static_cast<size_t>(v)*3 + 2 < normals.size())
            { interleaved.push_back(normals[v*3+0]); interleaved.push_back(normals[v*3+1]); interleaved.push_back(normals[v*3+2]); }
        else
            { interleaved.push_back(0.0f); interleaved.push_back(0.0f); interleaved.push_back(0.0f); }
        if (static_cast<size_t>(v)*2 + 1 < uvs.size())
            { interleaved.push_back(uvs[v*2+0]); interleaved.push_back(uvs[v*2+1]); }
        else
            { interleaved.push_back(0.0f); interleaved.push_back(0.0f); }
    }

    // Rewrite: keep everything except the SoA geometry; emit MVBO instead.
    HAsset::Writer w;
    for (const auto& c : r.chunks())
    {
        if (c.id == HAsset::CHUNK_VERT || c.id == HAsset::CHUNK_NORM || c.id == HAsset::CHUNK_TEXC)
            continue; // replaced by MVBO
        w.addChunk(c.id, c.data.data(), c.data.size());
    }
    std::vector<uint8_t> mvbo;
    HAsset::Writer::appendPOD(mvbo, vertexCount);
    for (int i = 0; i < 3; ++i) HAsset::Writer::appendPOD(mvbo, mn[i]);
    for (int i = 0; i < 3; ++i) HAsset::Writer::appendPOD(mvbo, mx[i]);
    HAsset::Writer::appendVec(mvbo, interleaved);
    w.addChunk(HAsset::CHUNK_MVBO, mvbo.data(), mvbo.size());
    return w.toBytes(r.assetType());
}

// Glob matcher for PackSettings::excludePatterns: `*` matches any sequence
// (including '/'), `?` matches exactly one character. Iterative backtracking
// (classic wildcard match) — no regex, no recursion.
bool Hpak::globMatch(const std::string& pattern, const std::string& path)
{
    size_t p = 0, s = 0, starP = std::string::npos, starS = 0;
    while (s < path.size())
    {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == path[s]))
        {
            ++p; ++s;
        }
        else if (p < pattern.size() && pattern[p] == '*')
        {
            starP = p++;   // remember the star; try matching zero chars first
            starS = s;
        }
        else if (starP != std::string::npos)
        {
            p = starP + 1; // backtrack: let the star swallow one more char
            s = ++starS;
        }
        else return false;
    }
    while (p < pattern.size() && pattern[p] == '*') ++p; // trailing stars match empty
    return p == pattern.size();
}

int HpakWriter::addDirectory(const std::filesystem::path& rootDir,
                              const Hpak::PackSettings& settings,
                              const AddProgressFn& progress,
                              const Hpak::IncrementalCache* cache)
{
    return addDirectories({ SourceRoot{ rootDir, {} } }, settings, progress, cache);
}

int HpakWriter::addDirectories(const std::vector<SourceRoot>& roots,
                               const Hpak::PackSettings& settings,
                               const AddProgressFn& progress,
                               const Hpak::IncrementalCache* cache)
{
    std::error_code ec;

    // Pass 1: read every .hasset, extract (UUID, embedded path), and build a
    // path→UUID map. Each asset's own META (path,uuid) pair IS the manifest — no
    // separate manifest file is needed to resolve intra-asset path references.
    struct Pending { std::vector<uint8_t> bytes; HE::UUID id; std::string relPath; std::string metaPath; };
    std::vector<Pending> pending;
    std::unordered_map<std::string, HE::UUID> pathToUuid;
    // One UUID = one pak entry. Roots are scanned in order, so the first claim
    // wins: a project-local override under Content/Engine/… (same UUID as the
    // engine default it shadows) keeps the shared default out of the archive,
    // instead of writing two TOC entries the reader would pick between blindly.
    std::unordered_set<HE::UUID> claimed;
    // Who claimed each UUID (addressed path), to tell an override (same path in a
    // later root, dropped quietly) from a collision (different path, warned).
    std::unordered_map<HE::UUID, std::string> claimedBy;
    // Every addressed path some root has, claimed or not: a fallbackOnly root
    // may only fill the gaps, exactly like the resolver's last tier.
    std::unordered_set<std::string> addressed;
    m_packedPaths.clear();
    m_packedTypes.clear();
    m_warnings.clear();
    m_unreachableScenes.clear();
    m_unreferencedCount = 0;
    m_unreferencedBytes = 0;
    auto warn = [&](std::string msg)
    {
        if (settings.onWarning) settings.onWarning(msg);
        m_warnings.push_back(std::move(msg));
    };
    auto uuidText = [](const HE::UUID& id)
    {
        return std::to_string(id.hi) + ":" + std::to_string(id.lo);
    };
    for (const SourceRoot& root : roots)
    {
        if (root.dir.empty()) continue;
        // Manual iteration with increment(ec): the range-for's operator++ THROWS on
        // unreadable subdirectories (this runs on the editor's export worker thread,
        // where an escaped exception is std::terminate). skip_permission_denied
        // covers the common case; increment(ec) the rest. A root that cannot be
        // opened at all leaves ec set — cleared below, so the NEXT root still runs.
        std::filesystem::recursive_directory_iterator it(
            root.dir, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::recursive_directory_iterator end;
        while (!ec && it != end)
        {
            const auto& p = *it;
            const bool regular = p.is_regular_file(ec);
            if (ec) { ec.clear(); it.increment(ec); continue; }
            if (!regular || p.path().extension() != ".hasset") { it.increment(ec); continue; }

            // Exclude filter: match against the ADDRESSED path (prefix + root-relative,
            // forward slashes — e.g. "Debug/Test.hasset", "Engine/Meshes/Cube.hasset"),
            // the shape shown in the editor. lexically_relative is pure string math: no
            // symlink resolution (which would match against the TARGET path) and no
            // filesystem access.
            std::string rel = p.path().lexically_relative(root.dir).generic_string();
            if (rel.empty()) rel = p.path().filename().generic_string();
            rel = root.pathPrefix + rel;
            bool excluded = false;
            for (const auto& pat : settings.excludePatterns)
                if (!pat.empty() && Hpak::globMatch(pat, rel)) { excluded = true; break; }
            if (excluded) { it.increment(ec); continue; }
            // A lower tier never replaces what an earlier root serves at this path.
            if (!addressed.insert(rel).second && root.fallbackOnly) { it.increment(ec); continue; }

            do {
                std::ifstream f(p.path(), std::ios::binary);
                if (!f) break;
                std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                            std::istreambuf_iterator<char>());

                HE::UUID id; std::string path; uint16_t type = 0;
                if (!metaFromHasset(bytes, id, path, type) || id == HE::UUID{}) break;
                if (!claimed.insert(id).second)  // already packed from an earlier root
                {
                    // Same addressed path = an override shadowing its default (the
                    // point of the root order). A different path is two assets that
                    // share a UUID, and this one silently goes missing in the game.
                    const std::string& owner = claimedBy[id];
                    if (owner != rel)
                        warn(rel + ": UUID " + uuidText(id) + " is already taken by " + owner
                             + " - not packed, references to it resolve to nothing");
                    break;
                }
                claimedBy[id] = rel;
                // Runtime UUID→type index. Recorded AFTER the claim check so it
                // describes the entry that actually ships, and keyed by UUID, so
                // the two path spellings below collapse into one type entry.
                m_packedTypes[id] = type;
                // The addressed path always resolves; the asset's own META path only
                // when it agrees with this root's namespace. Engine defaults are
                // generated with a bare META path relative to their own folder
                // ("Cube.hasset"), which would otherwise hijack references meant for
                // a project asset of the same name.
                const bool metaInNamespace =
                    !path.empty() && path.rfind(root.pathPrefix, 0) == 0;
                pathToUuid[rel] = id;
                if (metaInNamespace) pathToUuid[path] = id;
                // Runtime path→UUID index: key by the content-relative path (what the
                // editor + HorizonCode store and hand to loadAsset), and also by the
                // asset's embedded META path when it differs, so either form resolves
                // a mounted-pak asset that wasn't reached via the scene's UUID closure.
                m_packedPaths[rel] = id;
                if (metaInNamespace && path != rel) m_packedPaths[path] = id;
                std::vector<std::pair<HE::UUID, std::vector<uint8_t>>> levels;
                if (static_cast<HE::AssetType>(type) == HE::AssetType::StaticMesh)
                    splitMeshLods(bytes, levels);
                for (size_t n = 0; n < levels.size(); ++n)
                {
                    auto& [levelId, levelBytes] = levels[n];
                    if (!claimed.insert(levelId).second)
                    {
                        warn(rel + ": level " + std::to_string(n + 1) + " has UUID " + uuidText(levelId)
                             + ", which another asset already has - not packed");
                        continue;
                    }
                    const std::string levelRel = rel + "#LOD" + std::to_string(n + 1);
                    claimedBy[levelId] = levelRel;
                    m_packedTypes[levelId] = static_cast<uint16_t>(HE::AssetType::StaticMesh);
                    pending.push_back({std::move(levelBytes), levelId, levelRel, std::string{}});
                }
                pending.push_back({std::move(bytes), id, std::move(rel), std::move(path)});
            } while (false);
            it.increment(ec);
        }
        ec.clear();
    }

    // Pass 1b: leave out what the game does not reach (Hpak/ReachFilter.h). Every blob is
    // in `pending` and every path is in pathToUuid by now, so this is the one place the whole
    // reference graph is visible. Scenes the game may load are nodes of the same graph.
    // A lambda because the texture bake (Pass 1c) rewrites assets and the filter has to run
    // again over the result: the textures a merged mesh no longer names must stay out.
    // `first` = also settle the scenes; `announce` = print the "Not packed" notice.
    const auto applyReach = [&](bool first, bool announce)
    {
        std::vector<HE::reach::Node> nodes;
        nodes.reserve(pending.size() + settings.reachScenes.size());
        for (const Pending& pe : pending)
        {
            HE::reach::Node n;
            n.id = pe.id; n.path = pe.relPath;
            if (pe.metaPath != pe.relPath) n.metaPath = pe.metaPath;
            const auto ty = m_packedTypes.find(pe.id);
            n.type = ty != m_packedTypes.end() ? ty->second : uint16_t(0);
            n.data = pe.bytes.data(); n.size = pe.bytes.size();
            nodes.push_back(std::move(n));
        }
        for (const Hpak::PackSettings::ReachScene& sc : settings.reachScenes)
        {
            HE::reach::Node n;
            n.path = sc.path;
            if (sc.path.rfind("Content/", 0) == 0) n.metaPath = sc.path.substr(8);
            n.data = sc.bytes.data(); n.size = sc.bytes.size();
            nodes.push_back(std::move(n));
        }
        HE::reach::Roots roots = HE::reach::engineImplicitRoots();
        roots.globs = settings.alwaysIncludePatterns;
        for (const auto& b : settings.referenceRoots) roots.blobs.emplace_back(b.data(), b.size());
        const HE::reach::Result res = HE::reach::computeReachable(nodes, roots);

        struct Dropped { std::string path; size_t bytes; };
        std::vector<Dropped> dropped;
        const size_t nAssets = pending.size();
        std::vector<Pending> kept;
        kept.reserve(pending.size());
        for (size_t i = 0; i < pending.size(); ++i)
        {
            if (res.reachable[i]) { kept.push_back(std::move(pending[i])); continue; }
            const Pending& pe = pending[i];
            dropped.push_back({ pe.relPath, pe.bytes.size() });
            m_unreferencedBytes += pe.bytes.size();
            ++m_unreferencedCount;
            // Out of every index the pak derives from this scan. A kept asset that still
            // names it (a spelling the scan missed) now bakes to a null UUID WITH the "in no
            // packed root" warning below, instead of a UUID the pak does not hold.
            m_packedTypes.erase(pe.id);
            for (auto it = m_packedPaths.begin(); it != m_packedPaths.end();)
                it = (it->second == pe.id) ? m_packedPaths.erase(it) : std::next(it);
            for (auto it = pathToUuid.begin(); it != pathToUuid.end();)
                it = (it->second == pe.id) ? pathToUuid.erase(it) : std::next(it);
        }
        pending = std::move(kept);
        if (first)
            for (size_t i = 0; i < settings.reachScenes.size(); ++i)
                if (!res.reachable[nAssets + i])
                    m_unreachableScenes.push_back(settings.reachScenes[i].path);

        if (announce && settings.onNotice)
        {
            std::sort(dropped.begin(), dropped.end(),
                      [](const Dropped& a, const Dropped& b) { return a.bytes > b.bytes; });
            std::string msg = "Not packed, nothing the game reaches names them: "
                            + std::to_string(m_unreferencedCount) + " asset(s), "
                            + std::to_string(m_unreferencedBytes / 1024) + " KB";
            if (!dropped.empty()) msg += "; largest:";
            for (size_t i = 0; i < dropped.size() && i < 5; ++i)
                msg += " " + dropped[i].path + " (" + std::to_string(dropped[i].bytes / 1024) + " KB)";
            if (!m_unreachableScenes.empty())
                msg += "; " + std::to_string(m_unreachableScenes.size()) + " scene(s) nothing loads";
            settings.onNotice(msg);
        }
    };
    // The bake needs the reach filter's verdict first (only reachable meshes are worth it), so
    // the notice waits for the second run when a bake is going to happen.
    const bool bakeMeshes = settings.bakeMeshTextures && settings.onlyReferenced;
    if (settings.onlyReferenced) applyReach(/*first=*/true, /*announce=*/!bakeMeshes);

    // Pass 1c: bake textures onto meshes (Hpak/MeshBakePass.h). Rewrites the meshes it can,
    // adds the derived material and atlases, then filters again.
    if (bakeMeshes)
    {
        std::vector<HE::MeshBake::PassEntry> entries;
        entries.reserve(pending.size());
        for (const Pending& pe : pending)
        {
            HE::MeshBake::PassEntry e;
            e.id = pe.id; e.relPath = pe.relPath;
            if (pe.metaPath != pe.relPath) e.metaPath = pe.metaPath;
            const auto ty = m_packedTypes.find(pe.id);
            e.type = ty != m_packedTypes.end() ? ty->second : uint16_t(0);
            e.bytes = &pe.bytes;
            entries.push_back(std::move(e));
        }
        HE::MeshBake::PassOptions po;
        po.maxAtlas = settings.bakeMaxAtlas;
        po.skipMeshes = settings.bakeSkipMeshes;
        HE::MeshBake::PassResult baked = HE::MeshBake::runPass(entries, po);
        entries.clear();
        for (HE::MeshBake::ReplacedMesh& rm : baked.replaced)
            for (Pending& pe : pending)
                if (pe.id == rm.id) { pe.bytes = std::move(rm.bytes); break; }
        for (HE::MeshBake::NewAsset& na : baked.added)
        {
            Pending pe;
            pe.id = na.id; pe.relPath = na.relPath; pe.metaPath = na.relPath;
            pe.bytes = std::move(na.bytes);
            pathToUuid[na.relPath] = na.id;
            m_packedPaths[na.relPath] = na.id;
            m_packedTypes[na.id] = na.type;
            pending.push_back(std::move(pe));
        }
        if (settings.onNotice)
            for (const std::string& line : baked.notices)
                settings.onNotice("Mesh bake - " + line);
        applyReach(/*first=*/false, /*announce=*/true);
    }

    // Pass 2: rewrite path refs to baked UUIDs (dropping the path strings), then pack.
    // This is the expensive pass (rewrite, cook, compression, encryption) → progress
    // reports here. Two reuse levels (see Hpak::IncrementalCache):
    //   1. an asset whose SOURCE bytes and recorded dependencies are unchanged skips the
    //      whole pipeline — its stored entry is carried over from the previous archive;
    //   2. otherwise the pipeline runs, and an output that hashes the same as last time
    //      still saves the compression + encryption. That hash is of the REWRITTEN blob
    //      (not the source file): a rename/delete of a *referenced* asset changes the
    //      rewrite result without touching this file, and must invalidate the entry.
    int count = 0;
    m_reused = 0;
    m_srcHashes.clear();
    m_entryInfos.clear();
    const int  total         = static_cast<int>(pending.size());
    const bool wantEncrypted = settings.encrypt && Hpak::cryptoAvailable();
    // Source blobs by addressed AND embedded META path (`pending` is stable
    // from here on) — the material approx re-fold resolves instance parents
    // through this, using the same keying rules as pathToUuid above.
    std::unordered_map<std::string, const std::vector<uint8_t>*> blobByPath;
    blobByPath.reserve(pending.size() * 2);
    for (const auto& pe : pending)
    {
        blobByPath.emplace(pe.relPath, &pe.bytes);
        if (!pe.metaPath.empty()) blobByPath.emplace(pe.metaPath, &pe.bytes);
    }

    // Level-1 validity: does everything the last pipeline run looked at still read the
    // same? A reference that resolves to a different UUID (or to none) bakes different
    // bytes into THIS asset, and a changed parent material changes an instance's folded
    // approximation — neither touches this asset's own file.
    std::unordered_map<std::string, uint64_t> parentHashMemo;
    auto parentHash = [&](const std::string& path) -> uint64_t
    {
        const auto memo = parentHashMemo.find(path);
        if (memo != parentHashMemo.end()) return memo->second;
        const auto it = blobByPath.find(path);
        const uint64_t h = (it != blobByPath.end() && it->second)
            ? Hpak::hash64(it->second->data(), it->second->size()) : 0ull;
        parentHashMemo.emplace(path, h);
        return h;
    };
    // A path ref that resolved to no packed asset bakes a null UUID: the game
    // then draws the renderers' fallback (white texture, default cube) with not a
    // line in its log. Say it here, where the author can still act on it.
    auto warnUnresolved = [&](const std::string& relPath, const Hpak::PackDeps& d)
    {
        for (const auto& [path, uuid] : d.refs)
            if (uuid == HE::UUID{})
                warn(relPath + ": reference to " + path
                     + " is in no packed root - baked as a null UUID");
    };
    auto depsHold = [&](const Hpak::PackDeps& d) -> bool
    {
        for (const auto& [path, uuid] : d.refs)
        {
            const auto it = pathToUuid.find(path);
            const HE::UUID now = it != pathToUuid.end() ? it->second : HE::UUID{};
            if (!(now == uuid)) return false;
        }
        for (const auto& [path, h] : d.parents)
            if (parentHash(path) != h) return false;
        return true;
    };

    // ── Cook pass: every asset through the pipeline, one line each, BEFORE anything is stored ──
    // What the pipeline makes of an asset (references rewritten, textures and static meshes converted,
    // import source stripped) is held until the pack pass below compresses and stores it, so the
    // build window can show "cook" and "pack" as the two steps they are. The source bytes were already
    // in memory (`pending`); they are released as soon as this pass is over.
    struct Cooked
    {
        std::vector<uint8_t>             blob;
        size_t                           blobSize = 0;
        Hpak::CachedEntry                info;          // srcHash, inHash, deps
        bool                             carried = false; // level 1: the previous archive's entry is taken as it is
        HpakReader::StoredEntry          carriedEntry;
        std::vector<std::pair<HE::UUID, std::vector<uint8_t>>> clusterPages;   // its DAG's page entries (splitClusterChunk)
    };
    std::vector<Cooked> cooked(pending.size());
    const auto kb = [](size_t n) { return std::to_string((n + 1023) / 1024) + " KB"; };
    // A caller that does not ask for the phase change (hpak_packer, tests) sees one progress run, as ever:
    // the pack pass's. Only a caller with onPhase gets a run per pass.
    const bool cookProgress = progress && settings.onPhase;
    for (size_t i = 0; i < pending.size(); ++i)
    {
        Pending& pe = pending[i];
        Cooked&  ck = cooked[i];
        if (cookProgress) progress(count, total, pe.relPath);
        addDerivedClusters(pe.bytes, pe.relPath, settings);
        const uint64_t inHash = Hpak::hash64(pe.bytes.data(), pe.bytes.size());
        // shortcut: a mesh with a cluster DAG is always packed afresh (its page entries are not carried with it); carry
        // them by the head's page table if incremental packs of such meshes get slow.
        // HE_PACK_CLUSTER_WHOLE=1 keeps a DAG whole in its mesh entry: the A/B control of a paged pack.
        static const bool keepWhole = std::getenv("HE_PACK_CLUSTER_WHOLE") != nullptr;
        const bool paged = !keepWhole && hasClusterChunk(pe.bytes);

        // ── Level 1: nothing changed since the last pack → skip the pipeline ─────
        if (cache && cache->previousPak && !paged)
        {
            const auto cit = cache->entries.find(pe.id);
            if (cit != cache->entries.end() && cit->second.inHash != 0
                && cit->second.inHash == inHash && depsHold(cit->second.deps))
            {
                HpakReader::StoredEntry se;
                // Same guards as level 2 below, minus the size check (the cooked blob
                // is not rebuilt here): readStoredEntry verifies the content hash, the
                // manifest is only loaded for exactly this archive (tocHash), and a
                // dict-compressed entry can never be carried verbatim.
                if (cache->previousPak->readStoredEntry(pe.id, se)
                    && ((se.flags & Hpak::kFlagEncrypted) != 0) == wantEncrypted
                    && (se.flags & Hpak::kFlagUsesDict) == 0)
                {
                    ck.carried      = true;
                    ck.carriedEntry = std::move(se);
                    ck.info         = cit->second;
                    warnUnresolved(pe.relPath, cit->second.deps);
                    ++count;
                    if (settings.onCook) settings.onCook("cached  " + pe.relPath);
                    continue;
                }
            }
        }

        // ── The pipeline, recording what it looked at ───────────────────────────
        Hpak::PackDeps deps;
        std::vector<uint8_t> rvtRebaked;
        const std::vector<uint8_t>& packSrc = rebakeRvtMaterial(pe.bytes, rvtRebaked) ? rvtRebaked : pe.bytes;
        std::vector<uint8_t> blob = rewriteRefsForPack(packSrc, pathToUuid, settings, &blobByPath, &deps);
        if (settings.cook) blob = cookForPack(blob, settings.textureCompression, settings.textureQuality,
                                                 settings.cookTextureArrays);
        // After every rewrite above (each of which copies META through verbatim)
        // and BEFORE the hash below: the incremental cache keys on these bytes, so
        // stripping later would leave entries packed by an older build matching
        // their old hash and carrying the author's paths into the new archive.
        stripImportSourceForPack(blob);
        if (paged) splitClusterChunk(blob, ck.clusterPages);
        // Hash the final (cooked) blob: incremental reuse keys on exactly the
        // bytes that get stored, so a cook change re-packs the entry.
        const uint64_t srcHash = Hpak::hash64(blob.data(), blob.size());

        // One row per path: the same material is often referenced several times.
        std::sort(deps.refs.begin(), deps.refs.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        deps.refs.erase(std::unique(deps.refs.begin(), deps.refs.end(),
                        [](const auto& a, const auto& b) { return a.first == b.first; }),
                        deps.refs.end());
        std::sort(deps.parents.begin(), deps.parents.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        deps.parents.erase(std::unique(deps.parents.begin(), deps.parents.end(),
                           [](const auto& a, const auto& b) { return a.first == b.first; }),
                           deps.parents.end());
        warnUnresolved(pe.relPath, deps);
        if (settings.onCook)
        {
            // Only what changed is "cooked": a blob that comes out as it went in (a text asset
            // with no references to rewrite, say) is reported as it is.
            const bool changed = blob.size() != pe.bytes.size() || blob != pe.bytes;
            settings.onCook(changed
                ? "cooked  " + pe.relPath + "  " + kb(pe.bytes.size()) + " -> " + kb(blob.size())
                : "unchanged  " + pe.relPath + "  " + kb(blob.size()));
        }
        ck.blobSize = blob.size();
        ck.blob     = std::move(blob);
        ck.info     = Hpak::CachedEntry{ srcHash, inHash, std::move(deps) };
        ++count;
    }
    if (cookProgress) progress(count, total, {});
    // The source bytes are no longer needed (blobByPath is not read below).
    for (Pending& pe : pending) std::vector<uint8_t>().swap(pe.bytes);

    // ── Pack pass: compress, encrypt and store, in the order of `pending` ──────
    if (settings.onPhase) settings.onPhase("pack");
    count = 0;
    for (size_t i = 0; i < pending.size(); ++i)
    {
        Pending& pe = pending[i];
        Cooked&  ck = cooked[i];
        if (progress) progress(count, total, pe.relPath);

        if (ck.carried)
        {
            addPackedEntry(pe.id, ck.carriedEntry);
            ++m_reused;
            m_srcHashes.emplace_back(pe.id, ck.info.srcHash);
            m_entryInfos.emplace_back(pe.id, std::move(ck.info));
            ++count;
            if (settings.onAsset) settings.onAsset(pe.relPath, true);
            continue;
        }

        m_srcHashes.emplace_back(pe.id, ck.info.srcHash);
        const uint64_t srcHash = ck.info.srcHash;
        m_entryInfos.emplace_back(pe.id, std::move(ck.info));

        // ── Level 2: the output is what the previous archive already holds ──────
        bool reused = false;
        if (cache && cache->previousPak && ck.clusterPages.empty())
        {
            auto it = cache->srcHashes.find(pe.id);
            if (it != cache->srcHashes.end() && it->second == srcHash)
            {
                HpakReader::StoredEntry se;
                // readStoredEntry verifies the content hash, so a corrupt old
                // entry falls through to a fresh pack. The flag/size sanity
                // checks guard against a cache paired with the wrong archive.
                // Dict-compressed entries can never be carried verbatim: this
                // writer emits no shared dictionary, so the entry would be
                // undecodable in the new archive.
                if (cache->previousPak->readStoredEntry(pe.id, se)
                    && ((se.flags & Hpak::kFlagEncrypted) != 0) == wantEncrypted
                    && (se.flags & Hpak::kFlagUsesDict) == 0
                    && se.origSize == static_cast<uint32_t>(ck.blobSize))
                {
                    addPackedEntry(pe.id, se);
                    reused = true;
                    ++m_reused;
                }
            }
        }
        if (!reused) addEntry(pe.id, ck.blob, settings);
        std::vector<uint8_t>().swap(ck.blob);   // stored (or reused): the cooked bytes can go
        for (auto& [pageId, bytes] : ck.clusterPages) addEntry(pageId, bytes, settings);
        ck.clusterPages.clear();
        ++count;
        if (settings.onAsset) settings.onAsset(pe.relPath, reused);
    }
    if (progress) progress(count, total, {});
    return count;
}

bool HpakWriter::write(const std::string& outputPath) const
{
    std::ofstream f(outputPath, std::ios::binary | std::ios::trunc);
    if (!f) return false;

    // TOC is written ASCENDING by UUID so the reader can binary-search. Sort an
    // index rather than the entries themselves (keeps addEntry order stable).
    std::vector<size_t> order(m_entries.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const auto& ua = m_entries[a].uuid;
        const auto& ub = m_entries[b].uuid;
        return ua.hi != ub.hi ? ua.hi < ub.hi : ua.lo < ub.lo;
    });

    const uint64_t dataStart =
        sizeof(Hpak::FileHeader) +
        static_cast<uint64_t>(m_entries.size()) * sizeof(Hpak::EntryDesc);
    // (dictOffset/dictSize stay 0 in Phase A — no shared dictionary yet.)

    // Build the TOC in memory first so we can hash it before writing.
    std::vector<uint8_t> toc(m_entries.size() * sizeof(Hpak::EntryDesc));
    uint64_t offset       = dataStart;
    uint32_t archiveFlags = Hpak::kArchiveSortedTOC;
    // Where each OWNING entry's bytes start; an alias row points at its owner's range, which
    // may sort after the alias, so the offsets are laid out before any row is built.
    std::vector<uint64_t> dataAt(m_entries.size(), 0);
    for (size_t k = 0; k < order.size(); ++k)
    {
        const auto& e = m_entries[order[k]];
        if (e.aliasOf >= 0) continue;
        dataAt[order[k]] = offset;
        offset += e.data.size();
    }
    for (size_t k = 0; k < order.size(); ++k)
    {
        const auto& e     = m_entries[order[k]];
        const size_t own  = e.aliasOf >= 0 ? static_cast<size_t>(e.aliasOf) : order[k];
        const auto& bytes = m_entries[own].data;
        Hpak::EntryDesc desc{};
        desc.uuidHi      = e.uuid.hi;
        desc.uuidLo      = e.uuid.lo;
        desc.dataOffset  = dataAt[own];
        desc.origSize    = e.origSize;
        desc.dataSize    = static_cast<uint32_t>(bytes.size());
        desc.contentHash = e.contentHash;
        std::memcpy(desc.nonce, e.nonce, sizeof(desc.nonce));
        desc.codec       = e.codec;
        desc.entryFlags  = e.flags;
        std::memcpy(toc.data() + k * sizeof(Hpak::EntryDesc), &desc, sizeof(desc));
        if (e.flags & Hpak::kFlagEncrypted) archiveFlags |= Hpak::kArchiveEncrypted;
    }

    // Header
    Hpak::FileHeader hdr{};
    std::memcpy(hdr.magic, Hpak::k_magic, 4);
    hdr.version       = Hpak::k_version;
    hdr.entryCount    = static_cast<uint32_t>(m_entries.size());
    hdr.flags         = archiveFlags;
    hdr.buildId       = 0;
    hdr.baseArchiveId = 0;
    hdr.tocHash       = Hpak::hash64(toc.data(), toc.size());
    hdr.dictOffset    = 0;
    hdr.dictSize      = 0;
    f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));

    // TOC
    if (!toc.empty())
        f.write(reinterpret_cast<const char*>(toc.data()),
                static_cast<std::streamsize>(toc.size()));

    // Data blocks — same (sorted) order as the TOC offsets (an alias has no bytes of its own)
    for (size_t k = 0; k < order.size(); ++k)
    {
        const auto& e = m_entries[order[k]];
        if (e.aliasOf < 0 && !e.data.empty())
            f.write(reinterpret_cast<const char*>(e.data.data()),
                    static_cast<std::streamsize>(e.data.size()));
    }

    // Close explicitly: the final buffered tail is flushed here, and a
    // disk-full at that point must fail the write, not ship a truncated pak.
    f.close();
    return !f.fail();
}
