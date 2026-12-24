#include "doctest.h"
#include "TestFsUtil.h"
#include "fixtures/hpak_v2_sample.h"
#include <Hpak/HpakWriter.h>
#include <Hpak/HpakReader.h>
#include <Hpak/HpakFormat.h>
#include <Hpak/KeyDerivation.h>
#include <ContentManager/HAsset.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/RvtSplit.h>
#include <ContentManager/TextureBlockDecode.h>
#include <Backends/Software/SoftwareRenderer.h>
#ifdef HE_HAVE_ASTCENC
#  include <astcenc.h>
#endif
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/EntityHost.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/ScriptComponent.h>
#include <HorizonScene/Components/SkeletalMeshComponent.h>
#include <HorizonScene/Components/AnimatorStateMachineComponent.h>
#include <HorizonScene/Components/AnimationLayerComponent.h>
#include <AnimatorStateMachine/AnimatorStateMachineGraph.h>
#include <BlendSpace/BlendSpace.h>
#include <BoneMask/BoneMask.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/SceneSystems.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/AudioSourceComponent.h>
#include <JobSystem/JobSystem.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <thread>
#include <cstring>

// Best-effort cleanup — see TestFsUtil.h (Windows can't delete open files).
static void removeQuiet(const std::filesystem::path& p) { he_test::removeQuiet(p); }


// ─── Helpers ─────────────────────────────────────────────────────────────────

static std::vector<uint8_t> makeMaterialBlob(const HE::UUID& id,
                                              const std::string& name = "test_mat",
                                              float r = 1.f, float g = 0.f, float b = 0.f)
{
    std::vector<uint8_t> meta;
    const uint16_t typeVal = static_cast<uint16_t>(HE::AssetType::Material);
    HAsset::Writer::appendPOD(meta, typeVal);
    HAsset::Writer::appendPOD(meta, id.hi);
    HAsset::Writer::appendPOD(meta, id.lo);
    HAsset::Writer::appendString(meta, name);
    HAsset::Writer::appendString(meta, "mem://" + name);

    std::vector<uint8_t> mtrl;
    HAsset::Writer::appendString(mtrl, "");
    const uint64_t texCount = 0;
    HAsset::Writer::appendPOD(mtrl, texCount);
    HAsset::Writer::appendPOD(mtrl, r);
    HAsset::Writer::appendPOD(mtrl, g);
    HAsset::Writer::appendPOD(mtrl, b);
    float metallic = 0.f, roughness = 0.5f, opacity = 1.f;
    HAsset::Writer::appendPOD(mtrl, metallic);
    HAsset::Writer::appendPOD(mtrl, roughness);
    HAsset::Writer::appendPOD(mtrl, opacity);

    HAsset::Writer w;
    w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());
    w.addChunk(HAsset::CHUNK_MTRL, mtrl.data(), mtrl.size());
    return w.toBytes(static_cast<uint16_t>(HE::AssetType::Material));
}

// Flip one byte at `offset` in a file (corruption injection).
static void flipByteAt(const std::filesystem::path& p, std::streamoff offset)
{
    std::fstream f(p, std::ios::binary | std::ios::in | std::ios::out);
    f.seekg(offset); char c; f.read(&c, 1);
    c = static_cast<char>(c ^ 0xFF);
    f.seekp(offset); f.write(&c, 1);
}

// OR extra entryFlags onto every TOC entry of a written pak and repair the TOC
// hash so open() still accepts it. HpakWriter never emits the reserved flags, so
// forging the TOC is the only way to exercise the reader's rejection path.
static bool orEntryFlagsInPak(const std::filesystem::path& p, uint8_t extraFlags)
{
    std::vector<uint8_t> bytes;
    {
        std::ifstream in(p, std::ios::binary);
        if (!in) return false;
        bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (bytes.size() < sizeof(Hpak::FileHeader)) return false;
    Hpak::FileHeader hdr{};
    std::memcpy(&hdr, bytes.data(), sizeof(hdr));
    const size_t tocOff   = sizeof(Hpak::FileHeader);
    const size_t tocBytes = static_cast<size_t>(hdr.entryCount) * sizeof(Hpak::EntryDesc);
    if (bytes.size() < tocOff + tocBytes) return false;
    for (uint32_t i = 0; i < hdr.entryCount; ++i)
    {
        const size_t at = tocOff + static_cast<size_t>(i) * sizeof(Hpak::EntryDesc);
        Hpak::EntryDesc d{};
        std::memcpy(&d, bytes.data() + at, sizeof(d));
        d.entryFlags |= extraFlags;
        std::memcpy(bytes.data() + at, &d, sizeof(d));
    }
    hdr.tocHash = Hpak::hash64(bytes.data() + tocOff, tocBytes);
    std::memcpy(bytes.data(), &hdr, sizeof(hdr));
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return out.good();
}

// ─── Format layout ─────────────────────────────────────────────────────────────

TEST_CASE("hpak struct sizes are fixed (v3 kept the v2 layout)")
{
    CHECK(sizeof(Hpak::FileHeader) == 64);
    CHECK(sizeof(Hpak::EntryDesc)  == 56);
    CHECK(Hpak::k_version == 3);
    CHECK(Hpak::k_oldestVersion == 2);
}

// ─── Round-trip basics ─────────────────────────────────────────────────────────

TEST_CASE("HpakWriter/HpakReader round-trip single entry")
{
    const HE::UUID id{0xDEADBEEF12345678ULL, 0x0102030405060708ULL};
    auto blob = makeMaterialBlob(id, "mat_single");

    HpakWriter packer;
    packer.addEntry(id, blob);
    CHECK(packer.entryCount() == 1);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_single.hpak";
    REQUIRE(packer.write(tmp.string()));

    HpakReader reader;
    REQUIRE(reader.open(tmp.string()));
    REQUIRE(reader.hasEntry(id));

    const auto out = reader.readEntry(id);
    CHECK(out == blob);

    removeQuiet(tmp);
}

TEST_CASE("HpakWriter/HpakReader multiple entries, sorted TOC + binary search")
{
    // Insert deliberately out of UUID order to exercise the sort + binary search.
    const HE::UUID id1{3,3}, id2{1,1}, id3{2,2}, id4{1,5};
    const auto b1 = makeMaterialBlob(id1, "mat1", 1.f,0.f,0.f);
    const auto b2 = makeMaterialBlob(id2, "mat2", 0.f,1.f,0.f);
    const auto b3 = makeMaterialBlob(id3, "mat3", 0.f,0.f,1.f);
    const auto b4 = makeMaterialBlob(id4, "mat4", 0.2f,0.3f,0.4f);

    HpakWriter packer;
    packer.addEntry(id1, b1);
    packer.addEntry(id2, b2);
    packer.addEntry(id3, b3);
    packer.addEntry(id4, b4);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_multi.hpak";
    REQUIRE(packer.write(tmp.string()));

    HpakReader reader;
    REQUIRE(reader.open(tmp.string()));

    const auto ids = reader.enumerate();
    REQUIRE(ids.size() == 4);
    // enumerate() returns stored order → must be ascending by (hi,lo)
    for (size_t i = 1; i < ids.size(); ++i)
    {
        const bool ordered = (ids[i-1].hi < ids[i].hi) ||
                             (ids[i-1].hi == ids[i].hi && ids[i-1].lo <= ids[i].lo);
        CHECK(ordered);
    }

    CHECK(reader.readEntry(id1) == b1);
    CHECK(reader.readEntry(id2) == b2);
    CHECK(reader.readEntry(id3) == b3);
    CHECK(reader.readEntry(id4) == b4);

    removeQuiet(tmp);
}

TEST_CASE("HpakReader returns empty for missing entry")
{
    const HE::UUID id{42,42};
    const auto blob = makeMaterialBlob(id, "present");

    HpakWriter packer;
    packer.addEntry(id, blob);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_missing.hpak";
    REQUIRE(packer.write(tmp.string()));

    HpakReader reader;
    REQUIRE(reader.open(tmp.string()));

    const HE::UUID missing{99,99};
    CHECK(!reader.hasEntry(missing));
    CHECK(reader.readEntry(missing).empty());

    removeQuiet(tmp);
}

TEST_CASE("Empty HpakWriter writes and reads back correctly")
{
    HpakWriter packer;
    auto tmp = std::filesystem::temp_directory_path() / "he_test_empty.hpak";
    REQUIRE(packer.write(tmp.string()));

    HpakReader reader;
    REQUIRE(reader.open(tmp.string()));
    CHECK(reader.enumerate().empty());

    removeQuiet(tmp);
}

// ─── Codec matrix ────────────────────────────────────────────────────────────

TEST_CASE("Codec round-trip: store / lz4 / zstd all reproduce the input")
{
    const HE::UUID id{0xC0DEC0DEC0DEC0DEULL, 0x1111222233334444ULL};
    // Highly compressible + structured payload so compression is exercised.
    std::vector<uint8_t> data(8192);
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = static_cast<uint8_t>((i / 64) & 0xFF);

    const Hpak::Codec codecs[] = { Hpak::Codec::Store, Hpak::Codec::LZ4, Hpak::Codec::Zstd };
    for (Hpak::Codec codec : codecs)
    {
        Hpak::PackSettings s; s.codec = codec;
        HpakWriter packer;
        packer.addEntry(id, data, s);

        auto tmp = std::filesystem::temp_directory_path() / "he_test_codec.hpak";
        REQUIRE(packer.write(tmp.string()));

        HpakReader reader;
        REQUIRE(reader.open(tmp.string()));
        const auto out = reader.readEntry(id);
        CHECK(out == data);   // round-trips regardless of codec availability
        removeQuiet(tmp);
    }
}

#ifdef HE_HAVE_LZ4
TEST_CASE("LZ4 codec actually shrinks compressible data")
{
    const HE::UUID id{0xAAAA,0xBBBB};
    std::vector<uint8_t> data(16384, 0x42);
    Hpak::PackSettings s; s.codec = Hpak::Codec::LZ4;
    HpakWriter packer; packer.addEntry(id, data, s);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_lz4.hpak";
    REQUIRE(packer.write(tmp.string()));
    const auto fileSize = std::filesystem::file_size(tmp);
    CHECK(fileSize < sizeof(Hpak::FileHeader) + sizeof(Hpak::EntryDesc) + data.size());

    HpakReader reader; REQUIRE(reader.open(tmp.string()));
    CHECK(reader.readEntry(id) == data);
    removeQuiet(tmp);
}
#endif

#ifdef HE_HAVE_ZSTD
TEST_CASE("zstd codec actually shrinks compressible data")
{
    const HE::UUID id{0xCCCC,0xDDDD};
    std::vector<uint8_t> data(16384, 0x37);
    Hpak::PackSettings s; s.codec = Hpak::Codec::Zstd;
    HpakWriter packer; packer.addEntry(id, data, s);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_zstd.hpak";
    REQUIRE(packer.write(tmp.string()));
    const auto fileSize = std::filesystem::file_size(tmp);
    CHECK(fileSize < sizeof(Hpak::FileHeader) + sizeof(Hpak::EntryDesc) + data.size());

    HpakReader reader; REQUIRE(reader.open(tmp.string()));
    CHECK(reader.readEntry(id) == data);
    removeQuiet(tmp);
}
#endif

// ─── Encryption (AES-256-GCM, Phase B) ─────────────────────────────────────────

TEST_CASE("addAlias: a second TOC row on the same bytes, written once")
{
    // Bytes that do not compress, so the file size says whether they were stored twice.
    std::vector<uint8_t> data(4096);
    uint32_t x = 0x1234567u;
    for (auto& b : data) { x = x * 1664525u + 1013904223u; b = static_cast<uint8_t>(x >> 24); }
    const std::vector<uint8_t> other = {9, 8, 7};

    // The alias sorts BEFORE and AFTER its owner in the two runs: the writer lays every
    // owner's bytes out first, so either order must resolve.
    for (const HE::UUID aliasId : { HE::UUID{1, 1}, HE::UUID{9, 9} })
    {
        const HE::UUID ownerId{5, 5}, otherId{3, 3};
        HpakWriter packer;
        packer.addEntry(ownerId, data);
        packer.addEntry(otherId, other);
        REQUIRE(packer.addAlias(aliasId, ownerId));
        CHECK_FALSE(packer.addAlias(HE::UUID{7, 7}, HE::UUID{0xDEAD, 0xBEEF}));   // unknown target adds nothing
        CHECK(packer.entryCount() == 3);

        const auto tmp = std::filesystem::temp_directory_path() / "he_test_alias.hpak";
        REQUIRE(packer.write(tmp.string()));
        CHECK(std::filesystem::file_size(tmp) ==
              sizeof(Hpak::FileHeader) + 3 * sizeof(Hpak::EntryDesc) + data.size() + other.size());

        HpakReader reader; REQUIRE(reader.open(tmp.string()));
        CHECK(reader.readEntry(ownerId) == data);
        CHECK(reader.readEntry(aliasId) == data);    // contentHash is verified on the way
        CHECK(reader.readEntry(otherId) == other);
        removeQuiet(tmp);
    }
}

TEST_CASE("addAlias: an alias of an alias, a compressed owner")
{
    std::vector<uint8_t> data(8192, 0x42);
    Hpak::PackSettings s;
    s.codec = Hpak::Codec::Zstd;
    HpakWriter packer;
    packer.addEntry(HE::UUID{2, 2}, data, s);
    REQUIRE(packer.addAlias(HE::UUID{3, 3}, HE::UUID{2, 2}));
    REQUIRE(packer.addAlias(HE::UUID{4, 4}, HE::UUID{3, 3}));

    const auto tmp = std::filesystem::temp_directory_path() / "he_test_alias2.hpak";
    REQUIRE(packer.write(tmp.string()));
    HpakReader reader; REQUIRE(reader.open(tmp.string()));
    for (uint64_t i = 2; i <= 4; ++i)
        CHECK(reader.readEntry(HE::UUID{i, i}) == data);
    removeQuiet(tmp);
}

#ifdef HE_HAVE_CRYPTO
TEST_CASE("addAlias: an encrypted owner decrypts through the alias")
{
    const std::vector<uint8_t> data(256, 0x5A);
    Hpak::PackSettings s; s.encrypt = true;
    for (int i = 0; i < 32; ++i) s.key[i] = static_cast<uint8_t>(i + 3);
    HpakWriter packer;
    packer.addEntry(HE::UUID{1, 2}, data, s);
    REQUIRE(packer.addAlias(HE::UUID{1, 3}, HE::UUID{1, 2}));

    const auto tmp = std::filesystem::temp_directory_path() / "he_test_alias_enc.hpak";
    REQUIRE(packer.write(tmp.string()));
    HpakReader reader; REQUIRE(reader.open(tmp.string()));
    CHECK(reader.readEntry(HE::UUID{1, 3}, s.key) == data);
    CHECK(reader.readEntry(HE::UUID{1, 3}).empty());   // still needs the key
    removeQuiet(tmp);
}
#endif

#ifdef HE_HAVE_CRYPTO
TEST_CASE("AES-256-GCM round-trip (store + encrypt)")
{
    const HE::UUID id{0xABCD,0xEF01};
    const std::vector<uint8_t> data = {10,20,30,40,50,60,70,80};

    Hpak::PackSettings s;
    s.encrypt = true;
    for (int i = 0; i < 32; ++i) s.key[i] = static_cast<uint8_t>(i + 1);

    HpakWriter packer; packer.addEntry(id, data, s);
    auto tmp = std::filesystem::temp_directory_path() / "he_test_enc.hpak";
    REQUIRE(packer.write(tmp.string()));

    HpakReader reader; REQUIRE(reader.open(tmp.string()));
    CHECK(reader.readEntry(id).empty());                 // no key → cannot decrypt

    uint8_t wrong[32]; for (int i=0;i<32;++i) wrong[i] = static_cast<uint8_t>(i + 2);
    CHECK(reader.readEntry(id, wrong).empty());          // wrong key → GCM tag mismatch

    const auto decrypted = reader.readEntry(id, s.key);  // correct key
    CHECK(decrypted == data);

    removeQuiet(tmp);
}

TEST_CASE("AES-256-GCM uses a unique nonce per entry")
{
    // Two entries with identical plaintext + key must produce different stored
    // bytes (fresh random nonce each) — the property XOR lacked.
    const HE::UUID id1{1,1}, id2{2,2};
    const std::vector<uint8_t> data(64, 0x5A);
    Hpak::PackSettings s; s.encrypt = true;
    for (int i = 0; i < 32; ++i) s.key[i] = static_cast<uint8_t>(i + 5);

    HpakWriter packer; packer.addEntry(id1, data, s); packer.addEntry(id2, data, s);
    auto tmp = std::filesystem::temp_directory_path() / "he_test_nonce.hpak";
    REQUIRE(packer.write(tmp.string()));

    // Read the two data blocks straight off disk and confirm they differ.
    std::ifstream f(tmp, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const size_t dataStart = sizeof(Hpak::FileHeader) + 2 * sizeof(Hpak::EntryDesc);
    const size_t blockLen  = data.size() + 16; // ciphertext + tag
    REQUIRE(bytes.size() >= dataStart + 2 * blockLen);
    const std::vector<uint8_t> b1(bytes.begin()+dataStart, bytes.begin()+dataStart+blockLen);
    const std::vector<uint8_t> b2(bytes.begin()+dataStart+blockLen, bytes.begin()+dataStart+2*blockLen);
    CHECK(b1 != b2);

    HpakReader reader; REQUIRE(reader.open(tmp.string()));
    CHECK(reader.readEntry(id1, s.key) == data);
    CHECK(reader.readEntry(id2, s.key) == data);
    removeQuiet(tmp);
}

TEST_CASE("Compression + encryption round-trip")
{
    const HE::UUID id{0xE0E0,0xF0F0};
    std::vector<uint8_t> data(2048);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i & 0xFF);

    Hpak::PackSettings s;
    s.codec   = Hpak::Codec::Zstd;
    s.encrypt = true;
    for (int i = 0; i < 32; ++i) s.key[i] = static_cast<uint8_t>(i + 7);

    HpakWriter packer; packer.addEntry(id, data, s);
    auto tmp = std::filesystem::temp_directory_path() / "he_test_encomp.hpak";
    REQUIRE(packer.write(tmp.string()));

    HpakReader reader; REQUIRE(reader.open(tmp.string()));
    CHECK(reader.readEntry(id).empty());                 // no key → cannot decode
    const auto out = reader.readEntry(id, s.key);        // key → decrypt then decompress
    REQUIRE(out.size() == data.size());
    CHECK(out == data);

    removeQuiet(tmp);
}
#endif // HE_HAVE_CRYPTO

// ─── Integrity ──────────────────────────────────────────────────────────────

TEST_CASE("Corrupt TOC byte → open() fails (tocHash mismatch)")
{
    const HE::UUID id{7,7};
    const auto blob = makeMaterialBlob(id, "toc_guard");
    HpakWriter packer; packer.addEntry(id, blob);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_toc_corrupt.hpak";
    REQUIRE(packer.write(tmp.string()));

    // Flip a byte inside the first EntryDesc (TOC region starts right after the 64B header)
    flipByteAt(tmp, static_cast<std::streamoff>(sizeof(Hpak::FileHeader)));

    HpakReader reader;
    CHECK(!reader.open(tmp.string()));  // TOC hash no longer matches

    removeQuiet(tmp);
}

TEST_CASE("Corrupt data byte → readEntry() returns empty (contentHash mismatch)")
{
    const HE::UUID id{8,8};
    const auto blob = makeMaterialBlob(id, "data_guard");
    HpakWriter packer; packer.addEntry(id, blob);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_data_corrupt.hpak";
    REQUIRE(packer.write(tmp.string()));

    // Flip a byte in the data region (immediately after header + 1 EntryDesc)
    const auto dataStart = static_cast<std::streamoff>(sizeof(Hpak::FileHeader) + sizeof(Hpak::EntryDesc));
    flipByteAt(tmp, dataStart);

    HpakReader reader;
    REQUIRE(reader.open(tmp.string()));      // TOC still valid
    CHECK(reader.readEntry(id).empty());     // stored bytes fail their content hash

    removeQuiet(tmp);
}

TEST_CASE("Reserved entry flags → readEntry() refuses instead of mis-decoding")
{
    // kFlagUsesDict says "this payload was compressed against a shared zstd
    // dictionary". The reader has no dictionary, so decoding it anyway produces
    // garbage (or a wrong-but-plausible asset) rather than an error — it must be
    // rejected outright. Same for kFlagBlockFramed. The stored bytes here are
    // perfectly valid, so ONLY the flag can make the read fail.
    const HE::UUID id{0xD1, 0xC7};
    const auto blob = makeMaterialBlob(id, "dict_guard");

    for (const uint8_t flag : { Hpak::kFlagUsesDict, Hpak::kFlagBlockFramed })
    {
        HpakWriter packer; packer.addEntry(id, blob, {Hpak::Codec::Zstd});
        auto tmp = std::filesystem::temp_directory_path() / "he_test_reserved_flag.hpak";
        REQUIRE(packer.write(tmp.string()));

        // Sanity: without the flag the very same archive decodes fine.
        { HpakReader ok; REQUIRE(ok.open(tmp.string())); CHECK(ok.readEntry(id) == blob); }

        REQUIRE(orEntryFlagsInPak(tmp, flag));

        HpakReader reader;
        REQUIRE(reader.open(tmp.string()));   // TOC hash repaired → archive still opens
        CHECK(reader.hasEntry(id));           // entry is still there…
        CHECK(reader.readEntry(id).empty());  // …but must NOT decode

        // readStoredEntry stays permissive: it is the verbatim re-pack path, and
        // HpakWriter is what refuses to carry such an entry over.
        HpakReader::StoredEntry se;
        CHECK(reader.readStoredEntry(id, se));
        CHECK((se.flags & flag) != 0);

        removeQuiet(tmp);
    }
}

TEST_CASE("A failed read does not poison subsequent reads on the same reader")
{
    // Regression: the reader holds one persistent file handle. A failed read
    // leaves a sticky failbit; if the entry guard is checked before clear(), one
    // truncated/corrupt entry disables every later read on that reader instance.
    const HE::UUID lo{1,1}, hi{2,2};              // hi sorts last → highest offset
    const auto bLo = makeMaterialBlob(lo, "lo");
    const auto bHi = makeMaterialBlob(hi, "hi");
    HpakWriter packer; packer.addEntry(lo, bLo); packer.addEntry(hi, bHi);

    auto tmp = std::filesystem::temp_directory_path() / "he_test_poison.hpak";
    REQUIRE(packer.write(tmp.string()));

    // Cut the tail so the last (higher-UUID) entry is short; the lower one stays whole.
    const auto full = std::filesystem::file_size(tmp);
    std::filesystem::resize_file(tmp, full - 16);

    HpakReader reader;
    REQUIRE(reader.open(tmp.string()));      // header + TOC intact
    CHECK(reader.readEntry(hi).empty());     // truncated entry → short read fails
    CHECK(reader.readEntry(lo) == bLo);      // MUST still succeed (no failbit poisoning)

    removeQuiet(tmp);
}

// ─── KeyDerivation (unchanged in Phase A) ──────────────────────────────────────

TEST_CASE("KeyDerivation is deterministic")
{
    const uint8_t salt[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    uint8_t key1[32] = {}, key2[32] = {};
    KeyDerivation::derive("my_secret_passphrase", salt, key1);
    KeyDerivation::derive("my_secret_passphrase", salt, key2);
    CHECK(std::memcmp(key1, key2, 32) == 0);
}

TEST_CASE("KeyDerivation different secrets yield different keys")
{
    const uint8_t salt[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    uint8_t key1[32] = {}, key2[32] = {};
    KeyDerivation::derive("secret_alpha", salt, key1);
    KeyDerivation::derive("secret_beta",  salt, key2);
    CHECK(std::memcmp(key1, key2, 32) != 0);
}

TEST_CASE("HpakWriter::addDirectory skips non-.hasset files")
{
    auto tmpDir = std::filesystem::temp_directory_path() / "he_test_hpak_dir";
    he_test::removeAllQuiet(tmpDir);
    std::filesystem::create_directories(tmpDir);
    { std::ofstream f(tmpDir / "notes.txt"); f << "not an asset"; }
    { std::ofstream f(tmpDir / "dummy.hasset", std::ios::binary); f << "FAKE"; }

    HpakWriter packer;
    const int added = packer.addDirectory(tmpDir);
    CHECK(added == 0);
    he_test::removeAllQuiet(tmpDir);
}

// ─── All asset types round-trip through ContentManager × codec ─────────────────
//
// The core guarantee the user asked for: every pak-serializable asset type is
// encoded into a .hpak and decoded back correctly, under each codec.

namespace {

struct TypeIds {
    HE::UUID mesh, skel, tex, mat, scene, script, shader, audio, font, anim;
};

// Author one asset of every serializable type into `dir` via ContentManager,
// returning their (minted) UUIDs. Values are distinctive so we can verify them.
static TypeIds authorAllTypes(const std::filesystem::path& dir)
{
    ContentManager cm(dir.string());
    TypeIds ids;

    StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "mesh"; mesh.path = "mesh.hasset";
    mesh.vertices = {0.f,0.f,0.f, 1.f,0.f,0.f, 0.f,1.f,0.f};
    mesh.indices  = {0,1,2};
    mesh.normals  = {0.f,0.f,1.f, 0.f,0.f,1.f, 0.f,0.f,1.f};
    mesh.uvs      = {0.f,0.f, 1.f,0.f, 0.f,1.f};
    REQUIRE(cm.saveAsset(mesh)); ids.mesh = mesh.id;

    SkeletalMeshAsset skel; skel.type = HE::AssetType::SkeletalMesh; skel.name = "skel"; skel.path = "skel.hasset";
    skel.vertices = {0.f,0.f,0.f, 1.f,0.f,0.f};
    skel.indices  = {0,1};
    skel.normals  = {0.f,1.f,0.f, 0.f,1.f,0.f};
    skel.uvs      = {0.f,0.f, 1.f,1.f};
    skel.boneIDs  = {0,0,0,0, 1,0,0,0};
    skel.boneWeights = {1.f,0.f,0.f,0.f, 1.f,0.f,0.f,0.f};
    { SkeletonJoint j; j.name = "root"; j.parent = -1; skel.skeleton.push_back(j); }
    REQUIRE(cm.saveAsset(skel)); ids.skel = skel.id;

    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "tex"; tex.path = "tex.hasset";
    tex.width = 2; tex.height = 2; tex.channels = 4;
    tex.data = {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,0,255};
    REQUIRE(cm.saveAsset(tex)); ids.tex = tex.id;

    MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "mat"; mat.path = "mat.hasset";
    mat.shaderPath = "shaders/pbr"; mat.texturePaths = {"a.png","b.png"};
    mat.baseColor[0]=0.1f; mat.baseColor[1]=0.2f; mat.baseColor[2]=0.3f;
    mat.metallic=0.4f; mat.roughness=0.6f; mat.opacity=0.8f;
    REQUIRE(cm.saveAsset(mat)); ids.mat = mat.id;

    SceneAsset scene; scene.type = HE::AssetType::Scene; scene.name = "scene"; scene.path = "scene.hasset";
    scene.objectPaths = {"obj/a","obj/b","obj/c"};
    REQUIRE(cm.saveAsset(scene)); ids.scene = scene.id;

    ScriptAsset script; script.type = HE::AssetType::Script; script.name = "script"; script.path = "script.hasset";
    script.sourceCode = "function on_update(dt) end";
    script.language   = HE::ScriptLanguage::Python; // exercise CHUNK_SLNG through pack/mount
    REQUIRE(cm.saveAsset(script)); ids.script = script.id;

    ShaderAsset shader; shader.type = HE::AssetType::Shader; shader.name = "shader"; shader.path = "shader.hasset";
    shader.sourceCode = "#version 410\nvoid main(){}";
    REQUIRE(cm.saveAsset(shader)); ids.shader = shader.id;

    AudioAsset audio; audio.type = HE::AssetType::Audio; audio.name = "audio"; audio.path = "audio.hasset";
    audio.sampleRate = 44100; audio.channels = 2;
    audio.audioData = {1,2,3,4,5,6,7,8};
    audio.encoding  = AudioEncoding::Vorbis; // exercise the OGGD chunk + encoding through pack/mount
    REQUIRE(cm.saveAsset(audio)); ids.audio = audio.id;

    FontAsset font; font.type = HE::AssetType::Font; font.name = "font"; font.path = "font.hasset";
    font.size = 24; font.fontData = {0xAA,0xBB,0xCC,0xDD};
    REQUIRE(cm.saveAsset(font)); ids.font = font.id;

    AnimationClipAsset anim; anim.type = HE::AssetType::AnimationClip; anim.name = "anim"; anim.path = "anim.hasset";
    anim.duration = 2.5f;
    { AnimationChannel ch; ch.jointIndex = 0; ch.path = AnimPathType::Translation;
      ch.times = {0.f,1.f,2.5f}; ch.values = {0,0,0, 1,0,0, 2,0,0}; anim.channels.push_back(ch); }
    REQUIRE(cm.saveAsset(anim)); ids.anim = anim.id;

    return ids;
}

static void verifyAllTypes(Hpak::Codec codec)
{
    auto dir = std::filesystem::temp_directory_path() /
               ("he_types_" + std::to_string(static_cast<int>(codec)));
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    const TypeIds ids = authorAllTypes(dir);

    Hpak::PackSettings s; s.codec = codec;
    HpakWriter packer;
    const int added = packer.addDirectory(dir, s);
    CHECK(added == 10);

    auto pak = std::filesystem::temp_directory_path() /
               ("he_types_" + std::to_string(static_cast<int>(codec)) + ".hpak");
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;                       // fresh manager (only default assets)
    REQUIRE(cm.loadPak(pak.string()));

    // Types with typed getters → verify identity + a representative field.
    const StaticMeshAsset* m = cm.getStaticMesh(ids.mesh);
    REQUIRE(m != nullptr);
    CHECK(m->indices == std::vector<uint32_t>{0,1,2});
    CHECK(m->vertices.size() == 9);

    const SkeletalMeshAsset* sk = cm.getSkeletalMesh(ids.skel);
    REQUIRE(sk != nullptr);
    CHECK(sk->boneIDs.size() == 8);
    REQUIRE(sk->skeleton.size() == 1);
    CHECK(sk->skeleton[0].name == "root");

    const TextureAsset* t = cm.getTexture(ids.tex);
    REQUIRE(t != nullptr);
    CHECK(t->width == 2); CHECK(t->height == 2); CHECK(t->channels == 4);
    CHECK(t->data.size() == 16);

    const MaterialAsset* mt = cm.getMaterial(ids.mat);
    REQUIRE(mt != nullptr);
    CHECK(mt->baseColor[0] == doctest::Approx(0.1f));
    CHECK(mt->baseColor[2] == doctest::Approx(0.3f));
    // Packed builds drop the path strings; the baked UUID list stays
    // index-parallel (nulls here — "a.png"/"b.png" are not in the pack).
    CHECK(mt->texturePaths.empty());
    CHECK(mt->textureIds.size() == 2);

    const ScriptAsset* scr = cm.getScript(ids.script);
    REQUIRE(scr != nullptr);
    CHECK(scr->sourceCode == "function on_update(dt) end");
    CHECK(scr->language == HE::ScriptLanguage::Python); // CHUNK_SLNG survived pack + mount

    const ShaderAsset* sh = cm.getShader(ids.shader);
    REQUIRE(sh != nullptr);
    CHECK(sh->sourceCode.rfind("#version 410", 0) == 0);

    const AudioAsset* au = cm.getAudio(ids.audio);
    REQUIRE(au != nullptr);
    CHECK(au->sampleRate == 44100); CHECK(au->channels == 2);
    CHECK(au->audioData.size() == 8);
    CHECK(au->encoding == AudioEncoding::Vorbis);

    const AnimationClipAsset* an = cm.getAnimationClip(ids.anim);
    REQUIRE(an != nullptr);
    CHECK(an->duration == doctest::Approx(2.5f));
    REQUIRE(an->channels.size() == 1);
    CHECK(an->channels[0].times.size() == 3);

    // Types without a typed getter (Scene, Font) → verify presence + type.
    CHECK(cm.isLoaded(ids.scene));
    CHECK(cm.assetType(ids.scene) == HE::AssetType::Scene);
    CHECK(cm.isLoaded(ids.font));
    CHECK(cm.assetType(ids.font)  == HE::AssetType::Font);

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

} // namespace

#ifdef HE_HAVE_ASTCENC
static std::vector<uint8_t> decodeAstc4x4(const uint8_t* blocks, size_t len, uint32_t w, uint32_t h)
{
    astcenc_config cfg{};
    astcenc_config_init(ASTCENC_PRF_LDR, 4, 4, 1, ASTCENC_PRE_FAST,
                        ASTCENC_FLG_DECOMPRESS_ONLY, &cfg);
    astcenc_context* ctx = nullptr;
    astcenc_context_alloc(&cfg, 1, &ctx);
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    astcenc_image img{}; img.dim_x = w; img.dim_y = h; img.dim_z = 1; img.data_type = ASTCENC_TYPE_U8;
    void* slice = out.data(); void* slices[1] = { slice }; img.data = slices;
    const astcenc_swizzle swz{ ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A };
    astcenc_decompress_image(ctx, blocks, len, &img, &swz, 0);
    astcenc_context_free(ctx);
    return out;
}

TEST_CASE("Cook: ASTC texture round-trips and decodes close to the original")
{
    auto dir = std::filesystem::temp_directory_path() / "he_astc_src";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cmw(dir.string());
    // 8x8 RGBA8, solid colour → ASTC encodes constant blocks near-losslessly.
    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "t"; tex.path = "t.hasset";
    tex.width = 8; tex.height = 8; tex.channels = 4;
    tex.data.assign(8 * 8 * 4, 0);
    for (size_t p = 0; p < 8 * 8; ++p) { tex.data[p*4+0] = 200; tex.data[p*4+1] = 100; tex.data[p*4+2] = 50; tex.data[p*4+3] = 255; }
    REQUIRE(cmw.saveAsset(tex));
    const HE::UUID texId = tex.id;

    Hpak::PackSettings s; s.codec = Hpak::Codec::Store; s.cook = true;
    s.textureCompression = static_cast<uint8_t>(TextureFormat::ASTC_4x4);
    HpakWriter packer; packer.addDirectory(dir, s);
    auto pak = std::filesystem::temp_directory_path() / "he_astc.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.loadPak(pak.string()));
    const TextureAsset* t = cm.getTexture(texId);
    REQUIRE(t != nullptr);
    CHECK(t->format == TextureFormat::ASTC_4x4);
    CHECK(t->mipLevels == 4);                     // 8,4,2,1
    // ASTC 4x4 block sizes: 8x8=4 blocks, others=1 block, ×16 bytes.
    CHECK(t->data.size() == (4 + 1 + 1 + 1) * 16);

    // Decode level 0 and confirm it's close to the original solid colour.
    auto decoded = decodeAstc4x4(t->data.data(), 4 * 16, 8, 8);
    REQUIRE(decoded.size() == 8 * 8 * 4);
    CHECK(std::abs(int(decoded[0]) - 200) <= 6);
    CHECK(std::abs(int(decoded[1]) - 100) <= 6);
    CHECK(std::abs(int(decoded[2]) -  50) <= 6);
    // The software renderer's path (HE::decodeBaseLevelToRGBA8) lands on the same texels.
    std::vector<uint8_t> base;
    REQUIRE(HE::decodeBaseLevelToRGBA8(*t, base));
    CHECK(base == decoded);
    // …and an image quad on the software renderer shows those texels, not a white block.
    SoftwareRenderer sw;
    sw.SetContentManager(&cm);
    UIRenderObject q; q.position = { 0.0f, 0.0f }; q.size = { 8.0f, 8.0f }; q.type = 0;
    q.textureAssetId = texId;
    std::vector<uint8_t> px;
    REQUIRE(sw.RenderWidgetThumbnail({ q }, 8, px));
    const size_t mid = (4 * 8 + 4) * 4;
    CHECK(std::abs(int(px[mid + 0]) - 200) <= 6);
    CHECK(std::abs(int(px[mid + 1]) - 100) <= 6);
    CHECK(std::abs(int(px[mid + 2]) -  50) <= 6);
    he_test::removeAllQuiet(dir);
}
#endif

// BC7 / BC3 share the same block layout as ASTC 4x4 (16 B per 4x4 block), so the
// cooked mip chain has an identical byte size — these verify the format flag, the
// baked mip count, and that exact size for the two desktop block formats. (No decode
// check: unlike astcenc no decoder is vendored, but the encoders are upstream-tested
// and the structural math is what the cook + runtime block-size code depends on.)
static void verifyBlockCook(uint8_t compression, TextureFormat expect, uint8_t quality = 0)
{
    auto dir = std::filesystem::temp_directory_path() / "he_bcn_src";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cmw(dir.string());
    // 8x8 RGBA8 with a varying alpha ramp so BC3's alpha block is exercised too.
    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "t"; tex.path = "t.hasset";
    tex.width = 8; tex.height = 8; tex.channels = 4;
    tex.data.assign(8 * 8 * 4, 0);
    for (size_t p = 0; p < 8 * 8; ++p)
    {
        tex.data[p*4+0] = static_cast<uint8_t>(200 - (p & 31));
        tex.data[p*4+1] = 100;
        tex.data[p*4+2] = 50;
        tex.data[p*4+3] = static_cast<uint8_t>(p * 4);
    }
    REQUIRE(cmw.saveAsset(tex));
    const HE::UUID texId = tex.id;

    Hpak::PackSettings s; s.codec = Hpak::Codec::Store; s.cook = true;
    s.textureCompression = compression;
    s.textureQuality     = quality;
    HpakWriter packer; packer.addDirectory(dir, s);
    auto pak = std::filesystem::temp_directory_path() / "he_bcn.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.loadPak(pak.string()));
    const TextureAsset* t = cm.getTexture(texId);
    REQUIRE(t != nullptr);
    CHECK(t->format == expect);
    CHECK(t->mipLevels == 4);                        // 8,4,2,1
    // 16 B/4x4 block: 8x8=4 blocks, 4x4/2x2/1x1=1 block each, ×16 bytes.
    CHECK(t->data.size() == (4 + 1 + 1 + 1) * 16);
    CHECK(t->width == 8);
    CHECK(t->height == 8);
    he_test::removeAllQuiet(dir);
}

#ifdef HE_HAVE_BC7ENC
TEST_CASE("Cook: BC7 texture round-trips with the baked mip chain")
{
    verifyBlockCook(static_cast<uint8_t>(TextureFormat::BC7), TextureFormat::BC7);
}
// The quality knob changes the encoder's parameters, not the format or the
// block layout: every level has to produce the same structure. (Whether it
// produces a BETTER picture is the upstream encoders' promise; what is pinned
// here is that asking for it does not break the cook.)
TEST_CASE("Cook: every texture quality level produces the same BC7 layout")
{
    for (uint8_t q = 0; q <= 2; ++q)
        verifyBlockCook(static_cast<uint8_t>(TextureFormat::BC7), TextureFormat::BC7, q);
}
#endif
#ifdef HE_HAVE_STB_DXT
TEST_CASE("Cook: BC3 texture round-trips with the baked mip chain")
{
    verifyBlockCook(static_cast<uint8_t>(TextureFormat::BC3), TextureFormat::BC3);
    verifyBlockCook(static_cast<uint8_t>(TextureFormat::BC3), TextureFormat::BC3, 2);
}

// Decode texel (0,0) of one BC3/DXT5 block (16 B): color from the DXT1 sub-block,
// alpha from the interpolated alpha sub-block. Enough to confirm the cook wrote
// valid blocks in the right RGBA channel order (the main risk in our encoder glue —
// gatherRGBA8Block is shared with BC7, so this transitively covers that path).
static void decodeDxt5Texel0(const uint8_t* blk, uint8_t out[4])
{
    // Alpha: a0,a1 endpoints; texel 0 uses the low 3 bits of the 48-bit index field.
    const int a0 = blk[0], a1 = blk[1];
    const int aIdx = blk[2] & 0x7;
    int alpha;
    if (a0 > a1)
        alpha = aIdx == 0 ? a0 : aIdx == 1 ? a1 : ((8 - aIdx) * a0 + (aIdx - 1) * a1) / 7;
    else
        alpha = aIdx == 0 ? a0 : aIdx == 1 ? a1 : aIdx == 6 ? 0 : aIdx == 7 ? 255
                                                              : ((6 - aIdx) * a0 + (aIdx - 1) * a1) / 5;
    // Color: two RGB565 endpoints at bytes 8..11; texel 0 uses low 2 bits at byte 12.
    auto rgb565 = [](uint16_t c, uint8_t rgb[3]) {
        rgb[0] = static_cast<uint8_t>(((c >> 11) & 0x1F) * 255 / 31);
        rgb[1] = static_cast<uint8_t>(((c >> 5)  & 0x3F) * 255 / 63);
        rgb[2] = static_cast<uint8_t>(( c        & 0x1F) * 255 / 31);
    };
    const uint16_t c0 = static_cast<uint16_t>(blk[8]  | (blk[9]  << 8));
    const uint16_t c1 = static_cast<uint16_t>(blk[10] | (blk[11] << 8));
    uint8_t e0[3], e1[3]; rgb565(c0, e0); rgb565(c1, e1);
    const int cIdx = blk[12] & 0x3;
    for (int i = 0; i < 3; ++i)
    {
        int v;
        switch (cIdx)
        {
        case 0:  v = e0[i]; break;
        case 1:  v = e1[i]; break;
        case 2:  v = (2 * e0[i] + e1[i]) / 3; break;
        default: v = (e0[i] + 2 * e1[i]) / 3; break;
        }
        out[i] = static_cast<uint8_t>(v);
    }
    out[3] = static_cast<uint8_t>(alpha);
}

TEST_CASE("Cook: BC3 block decodes close to the original (RGBA channel order)")
{
    auto dir = std::filesystem::temp_directory_path() / "he_bc3_dec";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cmw(dir.string());
    // 8x8 solid colour (distinct R/G/B + non-255 alpha) → DXT5 encodes near-losslessly,
    // and a wrong channel order would show up immediately in the decode.
    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "t"; tex.path = "t.hasset";
    tex.width = 8; tex.height = 8; tex.channels = 4;
    tex.data.assign(8 * 8 * 4, 0);
    for (size_t p = 0; p < 8 * 8; ++p)
    { tex.data[p*4+0] = 200; tex.data[p*4+1] = 100; tex.data[p*4+2] = 40; tex.data[p*4+3] = 160; }
    REQUIRE(cmw.saveAsset(tex));
    const HE::UUID texId = tex.id;

    Hpak::PackSettings s; s.codec = Hpak::Codec::Store; s.cook = true;
    s.textureCompression = static_cast<uint8_t>(TextureFormat::BC3);
    HpakWriter packer; packer.addDirectory(dir, s);
    auto pak = std::filesystem::temp_directory_path() / "he_bc3_dec.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.loadPak(pak.string()));
    const TextureAsset* t = cm.getTexture(texId);
    REQUIRE(t != nullptr);
    REQUIRE(t->format == TextureFormat::BC3);
    REQUIRE(t->data.size() >= 16);

    uint8_t px[4]; decodeDxt5Texel0(t->data.data(), px); // level 0, block 0, texel (0,0)
    CHECK(std::abs(int(px[0]) - 200) <= 8);
    CHECK(std::abs(int(px[1]) - 100) <= 8);
    CHECK(std::abs(int(px[2]) -  40) <= 8);
    CHECK(std::abs(int(px[3]) - 160) <= 8);
    he_test::removeAllQuiet(dir);
}
#endif

TEST_CASE("Cook: a legacy (size_t) TXMI texture still cooks and mounts")
{
    // The packer's cookTexture is the SECOND reader of the TXMI header, so it has
    // to accept the pre-uint32 layout too — otherwise packing a project authored
    // by an older 64-bit build reads garbage dimensions (and silently skips the
    // cook, or worse, cooks against the wrong size).
    auto dir = std::filesystem::temp_directory_path() / "he_txmi_legacy";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    const HE::UUID texId{0x7E, 0x13};
    std::vector<uint8_t> meta;
    HAsset::Writer::appendPOD(meta, static_cast<uint16_t>(HE::AssetType::Texture));
    HAsset::Writer::appendPOD(meta, texId.hi);
    HAsset::Writer::appendPOD(meta, texId.lo);
    HAsset::Writer::appendString(meta, "legacy");
    HAsset::Writer::appendString(meta, "legacy.hasset");

    std::vector<uint8_t> txmi;                                    // 8x8 RGBA8, no cook tail
    HAsset::Writer::appendPOD(txmi, static_cast<uint64_t>(8));    // width  as size_t
    HAsset::Writer::appendPOD(txmi, static_cast<uint64_t>(8));    // height as size_t
    HAsset::Writer::appendPOD(txmi, static_cast<uint64_t>(4));    // channels as size_t
    const std::vector<uint8_t> pixels(8 * 8 * 4, 0x40);

    HAsset::Writer w;
    w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());
    w.addChunk(HAsset::CHUNK_TXMI, txmi.data(), txmi.size());
    w.addChunk(HAsset::CHUNK_PIXL, pixels.data(), pixels.size());
    REQUIRE(w.write((dir / "legacy.hasset").string(),
                    static_cast<uint16_t>(HE::AssetType::Texture)));

    Hpak::PackSettings s; s.codec = Hpak::Codec::Store; s.cook = true; // RGBA8 + baked mips
    HpakWriter packer;
    CHECK(packer.addDirectory(dir, s) == 1);
    auto pak = std::filesystem::temp_directory_path() / "he_txmi_legacy.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.loadPak(pak.string()));
    const TextureAsset* t = cm.getTexture(texId);
    REQUIRE(t != nullptr);
    CHECK(t->width  == 8);          // legacy dimensions read correctly…
    CHECK(t->height == 8);
    CHECK(t->channels == 4);
    CHECK(t->mipLevels == 4);       // …so the cook could build 8,4,2,1
    CHECK(t->data.size() == (64 + 16 + 4 + 1) * 4);

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

TEST_CASE("Cook: the importer's sRGB flag survives the texture cook")
{
    // The cook rewrites the whole TXMI chunk (mip count + format land in its
    // tail). It used to write srgb=0 unconditionally, so a packed game sampled
    // every base-colour texture linear no matter what the glTF importer decided.
    // One colour (sRGB) and one data (linear) texture through the same pack: the
    // flag must come out exactly as it went in, on the cooked (mipped) asset.
    auto dir = std::filesystem::temp_directory_path() / "he_cook_srgb";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cmw(dir.string());
    auto makeTex = [&](const char* name, bool srgb) {
        TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = name;
        tex.path = std::string(name) + ".hasset";
        tex.width = 8; tex.height = 8; tex.channels = 4; tex.srgb = srgb;
        tex.data.assign(8 * 8 * 4, 0x80);
        REQUIRE(cmw.saveAsset(tex));
        return tex.id;
    };
    const HE::UUID colourId = makeTex("albedo", true);
    const HE::UUID dataId   = makeTex("normal", false);

    Hpak::PackSettings s; s.codec = Hpak::Codec::Store; s.cook = true;
    HpakWriter packer;
    CHECK(packer.addDirectory(dir, s) == 2);
    auto pak = std::filesystem::temp_directory_path() / "he_cook_srgb.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.loadPak(pak.string()));
    const TextureAsset* colour = cm.getTexture(colourId);
    REQUIRE(colour != nullptr);
    CHECK(colour->mipLevels == 4);   // proves the cook actually ran (8,4,2,1)…
    CHECK(colour->srgb);             // …and kept the flag
    const TextureAsset* data = cm.getTexture(dataId);
    REQUIRE(data != nullptr);
    CHECK(data->mipLevels == 4);
    CHECK_FALSE(data->srgb);         // and did not invent one for data textures

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

TEST_CASE("All asset types round-trip through a Store pak")  { verifyAllTypes(Hpak::Codec::Store); }
TEST_CASE("All asset types round-trip through an LZ4 pak")   { verifyAllTypes(Hpak::Codec::LZ4);   }
TEST_CASE("All asset types round-trip through a zstd pak")   { verifyAllTypes(Hpak::Codec::Zstd);  }

TEST_CASE("Cook: static mesh ships pre-interleaved + baked AABB; uncooked stays SoA")
{
    auto dir = std::filesystem::temp_directory_path() / "he_cook_src";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    const TypeIds ids = authorAllTypes(dir);  // mesh: 3 verts, normals + uvs, indices {0,1,2}

    // Cooked pack.
    {
        Hpak::PackSettings s; s.codec = Hpak::Codec::Store; s.cook = true;
        HpakWriter packer; packer.addDirectory(dir, s);
        auto pak = std::filesystem::temp_directory_path() / "he_cook.hpak";
        REQUIRE(packer.write(pak.string()));

        ContentManager cm;
        REQUIRE(cm.loadPak(pak.string()));
        const StaticMeshAsset* m = cm.getStaticMesh(ids.mesh);
        REQUIRE(m != nullptr);
        CHECK(m->cooked);
        CHECK(m->vertices.empty());               // SoA dropped in the cooked form
        CHECK(m->vertexCount == 3);
        CHECK(m->indices == std::vector<uint32_t>{0,1,2}); // INDX kept as-is
        // The interleaved 8-float/vertex layout the backends upload verbatim.
        const std::vector<float> expected = {
            0,0,0, 0,0,1, 0,0,   // v0 pos,norm,uv
            1,0,0, 0,0,1, 1,0,   // v1
            0,1,0, 0,0,1, 0,1 }; // v2
        REQUIRE(m->interleaved.size() == expected.size());
        for (size_t i = 0; i < expected.size(); ++i)
            CHECK(m->interleaved[i] == doctest::Approx(expected[i]));
        // Baked AABB matches the positions.
        CHECK(m->boundsMin[0] == doctest::Approx(0.f)); CHECK(m->boundsMin[1] == doctest::Approx(0.f));
        CHECK(m->boundsMax[0] == doctest::Approx(1.f)); CHECK(m->boundsMax[1] == doctest::Approx(1.f));

        // Texture: the 2x2 RGBA8 gets its full mip chain baked (2x2, 1x1).
        const TextureAsset* t = cm.getTexture(ids.tex);
        REQUIRE(t != nullptr);
        CHECK(t->mipLevels == 2);
        CHECK(t->data.size() == 2*2*4 + 1*1*4);   // level0 + level1 concatenated
        // Level 0 is unchanged (the leading bytes every backend reads).
        const std::vector<uint8_t> level0 = {255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,0,255};
        REQUIRE(t->data.size() >= level0.size());
        for (size_t i = 0; i < level0.size(); ++i) CHECK(t->data[i] == level0[i]);
    }

    // Uncooked pack of the same source keeps the raw SoA path (editor/loose).
    {
        Hpak::PackSettings s; s.codec = Hpak::Codec::Store; s.cook = false;
        HpakWriter packer; packer.addDirectory(dir, s);
        auto pak = std::filesystem::temp_directory_path() / "he_uncook.hpak";
        REQUIRE(packer.write(pak.string()));

        ContentManager cm;
        REQUIRE(cm.loadPak(pak.string()));
        const StaticMeshAsset* m = cm.getStaticMesh(ids.mesh);
        REQUIRE(m != nullptr);
        CHECK_FALSE(m->cooked);
        CHECK(m->vertices.size() == 9);           // raw SoA present
        CHECK(m->interleaved.empty());
        const TextureAsset* t = cm.getTexture(ids.tex);
        REQUIRE(t != nullptr);
        CHECK(t->mipLevels == 1);                 // no baked mips
        CHECK(t->data.size() == 2*2*4);
    }
    he_test::removeAllQuiet(dir);
}

// Builds a Script .hasset blob in memory; omit the language to test back-compat.
static std::vector<uint8_t> makeScriptBlob(HE::UUID id, const char* src,
                                           bool withLang, HE::ScriptLanguage lang)
{
    std::vector<uint8_t> meta;
    HAsset::Writer::appendPOD(meta, static_cast<uint16_t>(HE::AssetType::Script));
    HAsset::Writer::appendPOD(meta, id.hi);
    HAsset::Writer::appendPOD(meta, id.lo);
    HAsset::Writer::appendString(meta, "s");
    HAsset::Writer::appendString(meta, "s.hasset");

    HAsset::Writer w;
    w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());
    w.addChunk(HAsset::CHUNK_SRC, src, std::char_traits<char>::length(src));
    if (withLang) { const uint8_t b = static_cast<uint8_t>(lang); w.addChunk(HAsset::CHUNK_SLNG, &b, 1); }
    return w.toBytes(static_cast<uint16_t>(HE::AssetType::Script));
}

TEST_CASE("Script language: CHUNK_SLNG round-trips, absent chunk defaults to Lua")
{
    ContentManager cm;

    SUBCASE("explicit Python survives load")
    {
        const HE::UUID id{0x11, 0x22};
        auto uuid = cm.loadAssetFromMemory(makeScriptBlob(id, "x", true, HE::ScriptLanguage::Python));
        const ScriptAsset* s = cm.getScript(uuid);
        REQUIRE(s != nullptr);
        CHECK(s->language == HE::ScriptLanguage::Python);
    }
    SUBCASE("missing SLNG chunk loads as Lua (back-compat with old .hasset files)")
    {
        const HE::UUID id{0x33, 0x44};
        auto uuid = cm.loadAssetFromMemory(makeScriptBlob(id, "y", false, HE::ScriptLanguage::Lua));
        const ScriptAsset* s = cm.getScript(uuid);
        REQUIRE(s != nullptr);
        CHECK(s->language == HE::ScriptLanguage::Lua);
    }
}

#ifdef HE_HAVE_CRYPTO
TEST_CASE("All asset types round-trip through an encrypted zstd pak")
{
    auto dir = std::filesystem::temp_directory_path() / "he_types_enc";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    const TypeIds ids = authorAllTypes(dir);

    Hpak::PackSettings s; s.codec = Hpak::Codec::Zstd; s.encrypt = true;
    for (int i = 0; i < 32; ++i) s.key[i] = static_cast<uint8_t>(i * 3 + 1);

    HpakWriter packer;
    CHECK(packer.addDirectory(dir, s) == 10);
    auto pak = std::filesystem::temp_directory_path() / "he_types_enc.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.loadPak(pak.string(), s.key));   // pass the key
    CHECK(cm.getStaticMesh(ids.mesh) != nullptr);
    CHECK(cm.getMaterial(ids.mat)    != nullptr);
    CHECK(cm.getAudio(ids.audio)     != nullptr);
    CHECK(cm.isLoaded(ids.font));

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}
#endif // HE_HAVE_CRYPTO

// ─── On-demand mounting + overlay ──────────────────────────────────────────────

TEST_CASE("mountPak loads assets on demand, not eagerly")
{
    const HE::UUID id{0x0D,0x0E};
    const auto blob = makeMaterialBlob(id, "ondemand", 0.3f, 0.6f, 0.9f);
    HpakWriter packer; packer.addEntry(id, blob, {Hpak::Codec::Zstd});
    auto pak = std::filesystem::temp_directory_path() / "he_mount.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    CHECK(cm.mountedPakCount() == 1);

    // Mounted but NOT parsed yet.
    CHECK(!cm.isLoaded(id));
    CHECK(cm.getMaterial(id) == nullptr);

    // acquire triggers the on-demand load; afterwards it is resident.
    {
        auto ref = cm.acquireMaterial(id);
        REQUIRE(ref);
        CHECK(ref->baseColor[1] == doctest::Approx(0.6f));
    }
    CHECK(cm.isLoaded(id));
    CHECK(cm.getMaterial(id) != nullptr);

    // ensureResident is idempotent and returns false for unknown UUIDs.
    CHECK(cm.ensureResident(id));
    CHECK(!cm.ensureResident(HE::UUID{0xDEAD, 0xDEAD}));

    removeQuiet(pak);
}

TEST_CASE("mountPak overlay: later mount shadows earlier by UUID, adds new UUIDs")
{
    const HE::UUID shared{0x100, 0x1};   // present in both paks
    const HE::UUID baseOnly{0x100, 0x2};
    const HE::UUID modOnly{0x100, 0x3};

    // Base pak: shared (red) + baseOnly.
    { HpakWriter p;
      p.addEntry(shared,   makeMaterialBlob(shared,   "base_shared", 1.f, 0.f, 0.f));
      p.addEntry(baseOnly, makeMaterialBlob(baseOnly, "base_only",   0.f, 0.f, 1.f));
      REQUIRE(p.write((std::filesystem::temp_directory_path() / "he_base.hpak").string())); }
    // Mod pak: shared (green, different content) + modOnly.
    { HpakWriter p;
      p.addEntry(shared,  makeMaterialBlob(shared,  "mod_shared", 0.f, 1.f, 0.f));
      p.addEntry(modOnly, makeMaterialBlob(modOnly, "mod_only",   1.f, 1.f, 0.f));
      REQUIRE(p.write((std::filesystem::temp_directory_path() / "he_mod.hpak").string())); }

    ContentManager cm;
    REQUIRE(cm.mountPak((std::filesystem::temp_directory_path() / "he_base.hpak").string()));
    REQUIRE(cm.mountPak((std::filesystem::temp_directory_path() / "he_mod.hpak").string())); // higher priority
    CHECK(cm.mountedPakCount() == 2);

    // shared resolves to the MOD version (green), not the base (red).
    { auto ref = cm.acquireMaterial(shared); REQUIRE(ref);
      CHECK(ref->baseColor[0] == doctest::Approx(0.f));
      CHECK(ref->baseColor[1] == doctest::Approx(1.f)); }
    // base-only still resolves; mod-only is an addition.
    CHECK(cm.ensureResident(baseOnly));
    CHECK(cm.ensureResident(modOnly));
    CHECK(cm.getMaterial(baseOnly) != nullptr);
    CHECK(cm.getMaterial(modOnly)  != nullptr);

    removeQuiet(std::filesystem::temp_directory_path() / "he_base.hpak");
    removeQuiet(std::filesystem::temp_directory_path() / "he_mod.hpak");
}

TEST_CASE("Disk registry: scanContentDirectory resolves UUIDs from loose content")
{
    auto dir = std::filesystem::temp_directory_path() / "he_registry";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir / "sub");

    // Author two assets — one in a subfolder — with a FIRST manager, then resolve
    // them by UUID with a FRESH manager (the editor-restart / scene-reload case).
    HE::UUID matId, meshId;
    {
        ContentManager author(dir.string());
        MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "regmat";
        mat.path = "regmat.hasset"; mat.baseColor[0] = 0.42f;
        REQUIRE(author.saveAsset(mat)); matId = mat.id;
        StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "regmesh";
        mesh.path = "sub/regmesh.hasset";
        mesh.vertices = {0,0,0, 1,0,0, 0,1,0}; mesh.indices = {0,1,2};
        REQUIRE(author.saveAsset(mesh)); meshId = mesh.id;
    }

    ContentManager cm(dir.string());
    // Before the scan, the UUIDs are unresolvable (the documented limitation).
    CHECK(!cm.ensureResident(matId));

    // The scan also reads the per-user EngineContent download cache (a third tier under the
    // user's data folder), so a developer machine that has downloaded engine content counts more
    // than the two assets written here. The baseline is what an EMPTY content root finds on this
    // machine; the two assets are what this root adds on top.
    ContentManager emptyRoot((dir / "none").string());
    const size_t baseline = emptyRoot.scanContentDirectory();
    CHECK(cm.scanContentDirectory() == baseline + 2);

    // Sync resolution (editor preload path).
    REQUIRE(cm.ensureResident(matId));
    const MaterialAsset* m = cm.getMaterial(matId);
    REQUIRE(m != nullptr);
    CHECK(m->baseColor[0] == doctest::Approx(0.42f));

    // Async resolution (game WIP path — UUID overload falls back to disk).
    cm.loadAssetAsync(meshId);
    bool done = false;
    for (int i = 0; i < 500 && !done; ++i)
    {
        cm.pollAsyncResults();
        done = cm.isLoaded(meshId);
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(done);
    CHECK(cm.getStaticMesh(meshId) != nullptr);

    he_test::removeAllQuiet(dir);
}

TEST_CASE("preloadAssetRefs makes scene-referenced loose assets resident")
{
    auto dir = std::filesystem::temp_directory_path() / "he_preload";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    HE::UUID matId;
    {
        ContentManager author(dir.string());
        MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "pmat";
        mat.path = "pmat.hasset";
        REQUIRE(author.saveAsset(mat)); matId = mat.id;
    }

    HorizonWorld world;
    auto e = world.createEntity("obj");
    { MaterialComponent mc; mc.materialAssetId = matId; world.addComponent(e, mc); }

    ContentManager cm(dir.string());
    cm.scanContentDirectory();
    CHECK(SceneSystems::preloadAssetRefs(world, cm) == 1);
    CHECK(cm.getMaterial(matId) != nullptr);

    he_test::removeAllQuiet(dir);
}

// An exported game asks for its scene's assets asynchronously and starts physics, scripts and
// sounds in the same frame. What those need at that moment has to be loaded on the spot: nobody
// tries again, so a script that was still streaming never ran and a mesh collider stayed a box.
TEST_CASE("A mounted pak: mesh colliders, scripts and entity classes start before anything has streamed in")
{
    auto dir = std::filesystem::temp_directory_path() / "he_pak_start";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir / "content");

    HE::UUID meshId, scriptId, classId;
    {
        ContentManager author((dir / "content").string());
        StaticMeshAsset m; m.type = HE::AssetType::StaticMesh; m.name = "Floor"; m.path = "Floor.hasset";
        m.vertices = { -10,0,-10,  10,0,-10,  10,0,10,  -10,0,10 };
        m.normals  = { 0,1,0, 0,1,0, 0,1,0, 0,1,0 };
        m.uvs      = { 0,0, 1,0, 1,1, 0,1 };
        m.indices  = { 0,2,1, 0,3,2 };
        REQUIRE(author.saveAsset(m)); meshId = m.id;
        ScriptAsset s; s.type = HE::AssetType::Script; s.name = "Start"; s.path = "Start.hasset";
        s.sourceCode = "local M = {}\nfunction M.onStart(self) end\nreturn M\n";
        REQUIRE(author.saveAsset(s)); scriptId = s.id;
        HorizonCodeClassAsset c; c.type = HE::AssetType::HorizonCodeClass; c.name = "Door"; c.path = "Door.hasset";
        c.baseClass = "Entity"; c.graphJson = HorizonCode::toJson(HorizonCode::Graph{});
        REQUIRE(author.saveAsset(c)); classId = c.id;
    }
    HpakWriter packer;
    REQUIRE(packer.addDirectory(dir / "content", Hpak::PackSettings{}) == 3);
    const auto pak = dir / "game.hpak";
    REQUIRE(packer.write(pak.string()));

    HorizonWorld world;
    const Entity floor = world.createEntity("Floor");
    world.addComponent(floor, TransformComponent{});
    { MeshComponent c; c.meshAssetId = meshId; world.addComponent(floor, c); }
    { RigidBodyComponent c; c.type = RigidBodyType::Static; world.addComponent(floor, c); }
    { ColliderComponent c; c.shape = ColliderShape::Mesh; world.addComponent(floor, c); }
    const Entity scripted = world.createEntity("Scripted");
    { ScriptComponent c; c.scriptAssetId = scriptId; c.moduleName = "Start"; c.enabled = true; world.addComponent(scripted, c); }

    const Entity door = world.createEntity("Door");
    { ScriptComponent c; c.scriptAssetId = classId; c.enabled = true; world.addComponent(door, c); }

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    REQUIRE_FALSE(cm.isLoaded(meshId));
    REQUIRE_FALSE(cm.isLoaded(scriptId));

    PhysicsWorld phys;
    phys.setContentManager(&cm);
    phys.initialize(world);
    // 7 m out: on the 20 m floor, far off the 1 m box the collider used to fall back to.
    CHECK(phys.raycast({ 7.0f, 10.0f, 7.0f }, { 0.0f, -1.0f, 0.0f }, 50.0f).hit);

    HorizonCode::Runtime runtime;
    EntityHost host;
    host.begin(runtime, world, cm);
    CHECK(host.instanceOf(door) != 0);
    CHECK(host.count() == 1);

    ScriptContext scripts(world);
    ScriptContext::InstanceMap instances;
    CHECK(scripts.startWorldScripts(cm, instances) == 1);

    he_test::removeAllQuiet(dir);
}

namespace {

// A character's animation content: a machine with a clip state and a blend space state, and the
// blend space and mask of a layer. Every clip holds the arm (bone 1) at an x of its own.
struct AnimatedContent
{
    HE::UUID mesh, machine, idle, space, walk, run, layerSpace, wave, mask, orphan;
};

AnimatedContent authorAnimatedContent(const std::filesystem::path& dir)
{
    ContentManager author(dir.string());
    AnimatedContent c;

    SkeletalMeshAsset m; m.type = HE::AssetType::SkeletalMesh; m.name = "Body"; m.path = "Body.hasset";
    m.vertices = { 0,0,0, 1,0,0, 0,1,0 }; m.normals = { 0,0,1, 0,0,1, 0,0,1 }; m.uvs = { 0,0, 1,0, 0,1 };
    m.indices  = { 0,1,2 };
    for (int i = 0; i < 2; ++i)
    {
        SkeletonJoint j; j.name = i ? "Arm" : "Root"; j.parent = i - 1;
        j.inverseBindMatrix = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
        m.skeleton.push_back(j);
    }
    REQUIRE(author.saveAsset(m)); c.mesh = m.id;

    auto clip = [&](const char* name, float x) {
        AnimationClipAsset a; a.type = HE::AssetType::AnimationClip; a.name = name;
        a.path = std::string(name) + ".hasset"; a.duration = 1.0f;
        AnimationChannel ch; ch.jointIndex = 1; ch.path = AnimPathType::Translation;
        ch.times = { 0.0f }; ch.values = { x, 0.0f, 0.0f };
        a.channels.push_back(ch);
        REQUIRE(author.saveAsset(a)); return a.id;
    };
    c.idle = clip("Idle", 1.0f); c.walk = clip("Walk", 2.0f); c.run = clip("Run", 4.0f);
    c.wave = clip("Wave", 7.0f); c.orphan = clip("Orphan", 9.0f);

    auto space = [&](const char* name, std::vector<HE::UUID> clips) {
        HE::BlendSpace s; s.paramX = "speed";
        for (size_t i = 0; i < clips.size(); ++i) { HE::BlendSpaceSample p; p.clipId = clips[i]; p.x = float(i); s.samples.push_back(p); }
        BlendSpaceAsset a; a.type = HE::AssetType::BlendSpace; a.name = name;
        a.path = std::string(name) + ".hasset"; a.json = HE::blendSpaceToJson(s);
        REQUIRE(author.saveAsset(a)); return a.id;
    };
    c.space = space("Locomotion", { c.walk, c.run });
    c.layerSpace = space("Gestures", { c.wave });

    HE::BoneMask mask; mask.entries.push_back({ "Arm", 1.0f });
    BoneMaskAsset ma; ma.type = HE::AssetType::BoneMask; ma.name = "Upper"; ma.path = "Upper.hasset";
    ma.json = HE::boneMaskToJson(mask);
    REQUIRE(author.saveAsset(ma)); c.mask = ma.id;

    HE::AnimatorStateMachineGraph g;
    g.states.push_back({ 1, "Idle", c.idle, HE::UUID{}, true, 0.0f, 0.0f });
    g.states.push_back({ 2, "Move", HE::UUID{}, c.space, true, 0.0f, 0.0f });
    g.defaultParams["speed"] = 0.5f;
    AnimatorStateMachineAsset sm; sm.type = HE::AssetType::AnimatorStateMachine; sm.name = "Machine";
    sm.path = "Machine.hasset"; sm.graphJson = HE::animatorStateMachineToJson(g);
    REQUIRE(author.saveAsset(sm)); c.machine = sm.id;
    return c;
}

Entity addCharacter(HorizonWorld& world, const AnimatedContent& c, const char* state)
{
    const Entity e = world.createEntity(state);
    world.addComponent(e, TransformComponent{});
    { SkeletalMeshComponent s; s.meshAssetId = c.mesh; world.addComponent(e, s); }
    { AnimatorStateMachineComponent s; s.stateMachineAssetId = c.machine; s.currentStateName = state; world.addComponent(e, s); }
    return e;
}

void addLayer(HorizonWorld& world, Entity e, const AnimatedContent& c)
{
    AnimationLayerComponent::Layer l;
    l.source = AnimationLayerComponent::Layer::Source::BlendSpace;
    l.blendSpaceId = c.layerSpace; l.maskId = c.mask; l.weight = 1.0f;
    AnimationLayerComponent lc; lc.layers.push_back(l);
    world.addComponent(e, lc);
}

} // namespace

// A scene names only the state machine. What its states play has to follow it, and the systems that
// looked while it was still streaming have to look again: before, the figure kept its bind pose.
TEST_CASE("A mounted pak: a state machine, its blend space and a layer animate once they have streamed in")
{
    auto dir = std::filesystem::temp_directory_path() / "he_pak_anim";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir / "content");
    const AnimatedContent c = authorAnimatedContent(dir / "content");
    HpakWriter packer;
    REQUIRE(packer.addDirectory(dir / "content", Hpak::PackSettings{}) == 10);
    const auto pak = dir / "game.hpak";
    REQUIRE(packer.write(pak.string()));

    HorizonWorld world;
    const Entity idle  = addCharacter(world, c, "Idle");
    const Entity move  = addCharacter(world, c, "Move");
    const Entity layer = addCharacter(world, c, "Idle");
    addLayer(world, layer, c);

    // The export's reach filter ships the same set, starting at the scene alone.
    {
        Hpak::PackSettings reached; reached.onlyReferenced = true;
        SceneSerializer ser;
        REQUIRE(ser.saveToMemory(world, reached.referenceRoots.emplace_back()));
        HpakWriter w;
        CHECK(w.addDirectory(dir / "content", reached) == 9);   // all but the orphan
    }

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    // The mesh first: with nothing to pose, the systems would not look for the rest yet.
    REQUIRE(cm.ensureResident(c.mesh));
    for (HE::UUID r : SceneSystems::collectAssetRefs(world)) cm.loadAssetAsync(r);   // GameApplication::streamSceneAssets
    REQUIRE_FALSE(cm.isLoaded(c.machine));
    SceneSystems::tickAnimation(world, cm, 0.1f);

    auto armX = [&](Entity e) {
        const auto& bones = world.registry().get<SkeletalMeshComponent>(e).boneMatrices;
        return bones.size() == 2 ? bones[1][3][0] : -1.0f;
    };
    auto same = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    for (int i = 0; i < 500 && !(same(armX(idle), 1.0f) && same(armX(move), 3.0f) && same(armX(layer), 7.0f)); ++i)
    {
        cm.pollAsyncResults();
        SceneSystems::tickAnimation(world, cm, 0.1f);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(armX(idle)  == doctest::Approx(1.0f));
    CHECK(armX(move)  == doctest::Approx(3.0f));   // halfway between Walk (2) and Run (4)
    CHECK(armX(layer) == doctest::Approx(7.0f));
    CHECK_FALSE(cm.isLoaded(c.orphan));

    he_test::removeAllQuiet(dir);
}

// Resident already, but loaded without what it plays: nothing streams in behind it then, so the
// machine has to ask for its clips itself (a zone left before they came, then entered again).
TEST_CASE("A mounted pak: a state machine that is resident without its clips asks for them")
{
    auto dir = std::filesystem::temp_directory_path() / "he_pak_anim_sync";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir / "content");
    const AnimatedContent c = authorAnimatedContent(dir / "content");
    HpakWriter packer;
    REQUIRE(packer.addDirectory(dir / "content", Hpak::PackSettings{}) == 10);
    const auto pak = dir / "game.hpak";
    REQUIRE(packer.write(pak.string()));

    HorizonWorld world;
    addCharacter(world, c, "Move");
    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    REQUIRE(cm.ensureResident(c.mesh));
    REQUIRE(cm.ensureResident(c.machine));
    REQUIRE(cm.ensureResident(c.space));
    for (int i = 0; i < 500 && !(cm.isLoaded(c.idle) && cm.isLoaded(c.walk) && cm.isLoaded(c.run)); ++i)
    {
        SceneSystems::tickAnimation(world, cm, 0.1f);
        cm.pollAsyncResults();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(cm.isLoaded(c.idle));
    CHECK(cm.isLoaded(c.walk));
    CHECK(cm.isLoaded(c.run));

    he_test::removeAllQuiet(dir);
}

TEST_CASE("preloadAssetRefs follows a state machine and a layer down to the clips of their blend spaces")
{
    auto dir = std::filesystem::temp_directory_path() / "he_preload_anim";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    const AnimatedContent c = authorAnimatedContent(dir);

    HorizonWorld world;
    addLayer(world, addCharacter(world, c, "Move"), c);

    ContentManager cm(dir.string());
    cm.scanContentDirectory();
    CHECK(SceneSystems::preloadAssetRefs(world, cm) == 9);
    for (HE::UUID id : { c.mesh, c.machine, c.idle, c.space, c.walk, c.run, c.layerSpace, c.wave, c.mask })
        CHECK(cm.isLoaded(id));
    CHECK_FALSE(cm.isLoaded(c.orphan));

    he_test::removeAllQuiet(dir);
}

TEST_CASE("mountPakOverlays: Mods folder mounts alphabetically over the base pak")
{
    const HE::UUID shared{0x300, 0x1};   // in base + both mods
    const HE::UUID addedByA{0x300, 0x2}; // only in a_mod
    auto tmp  = std::filesystem::temp_directory_path();
    auto mods = tmp / "he_mods_dir";
    he_test::removeAllQuiet(mods);
    std::filesystem::create_directories(mods);

    { HpakWriter p; p.addEntry(shared, makeMaterialBlob(shared, "base", 1.f,0.f,0.f));
      REQUIRE(p.write((tmp / "he_modbase.hpak").string())); }
    { HpakWriter p;
      p.addEntry(shared,   makeMaterialBlob(shared,   "a_mod", 0.f,1.f,0.f));
      p.addEntry(addedByA, makeMaterialBlob(addedByA, "a_add", 0.f,0.f,1.f));
      REQUIRE(p.write((mods / "a_mod.hpak").string())); }
    { HpakWriter p; p.addEntry(shared, makeMaterialBlob(shared, "b_mod", 1.f,1.f,0.f));
      REQUIRE(p.write((mods / "b_mod.hpak").string())); }
    // Non-pak files in Mods/ are ignored.
    { std::ofstream f(mods / "readme.txt"); f << "not a pak"; }

    ContentManager cm;
    REQUIRE(cm.mountPak((tmp / "he_modbase.hpak").string()));
    CHECK(cm.mountPakOverlays(mods) == 2);
    CHECK(cm.mountedPakCount() == 3);

    // b_mod.hpak sorts after a_mod.hpak → mounted last → wins for `shared`.
    { auto ref = cm.acquireMaterial(shared); REQUIRE(ref);
      CHECK(ref->baseColor[0] == doctest::Approx(1.f));   // yellow (b_mod)
      CHECK(ref->baseColor[1] == doctest::Approx(1.f)); }
    // a_mod's addition is available.
    CHECK(cm.ensureResident(addedByA));

    // Missing directory → 0, no error.
    CHECK(cm.mountPakOverlays(tmp / "he_no_such_dir") == 0);

    removeQuiet(tmp / "he_modbase.hpak");
    he_test::removeAllQuiet(mods);
}

TEST_CASE("SceneSystems::collectAssetRefs gathers component asset UUIDs (the stream seed)")
{
    HorizonWorld world;
    const HE::UUID meshId{0x11,1}, matId{0x22,2}, audioId{0x33,3};

    auto e1 = world.createEntity("meshed");
    { MeshComponent mc; mc.meshAssetId = meshId; world.addComponent(e1, mc); }
    { MaterialComponent mc; mc.materialAssetId = matId; world.addComponent(e1, mc); }
    auto e2 = world.createEntity("sound");
    { AudioSourceComponent ac; ac.assetId = audioId; world.addComponent(e2, ac); }
    // An entity whose mesh ref is null must contribute nothing.
    auto e3 = world.createEntity("empty");
    { MeshComponent mc; world.addComponent(e3, mc); }

    const auto refs = SceneSystems::collectAssetRefs(world);
    auto has = [&](HE::UUID id){ return std::find(refs.begin(), refs.end(), id) != refs.end(); };
    CHECK(has(meshId));
    CHECK(has(matId));
    CHECK(has(audioId));
    CHECK(std::count(refs.begin(), refs.end(), HE::UUID{}) == 0);  // no null seeds
}

TEST_CASE("Pack-time UUID-ref baking: mesh->material and material->texture")
{
    auto dir = std::filesystem::temp_directory_path() / "he_refbake";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    // Author a texture, a material referencing it by path, and a mesh referencing
    // the material by path — all as loose .hasset files.
    ContentManager cmSrc(dir.string());
    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "tex"; tex.path = "tex.hasset";
    tex.width = 2; tex.height = 2; tex.channels = 4; tex.data = std::vector<uint8_t>(16, 0x77);
    REQUIRE(cmSrc.saveAsset(tex));
    MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "mat"; mat.path = "mat.hasset";
    mat.texturePaths = {"tex.hasset"};
    mat.baseColor[0] = 0.25f; mat.baseColor[1] = 0.5f; mat.baseColor[2] = 0.75f;
    mat.metallic = 0.6f; mat.roughness = 0.35f; mat.opacity = 0.9f;
    REQUIRE(cmSrc.saveAsset(mat));
    // A second material, bound only through the mesh's section table.
    MaterialAsset mat2; mat2.type = HE::AssetType::Material; mat2.name = "mat2"; mat2.path = "mat2.hasset";
    REQUIRE(cmSrc.saveAsset(mat2));
    StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "mesh"; mesh.path = "mesh.hasset";
    mesh.materialPath = "mat.hasset"; mesh.vertices = {0,0,0, 1,0,0, 0,1,0, 1,1,0}; mesh.indices = {0,1,2, 2,3,0};
    mesh.sections = { { 0, 3, "mat.hasset", {} }, { 3, 3, "mat2.hasset", {} } };
    REQUIRE(cmSrc.saveAsset(mesh));
    // …and a mesh from before sections existed: MREF only, no table.
    StaticMeshAsset old; old.type = HE::AssetType::StaticMesh; old.name = "old"; old.path = "old.hasset";
    old.materialPath = "mat.hasset"; old.vertices = {0,0,0, 1,0,0, 0,1,0}; old.indices = {0,1,2};
    REQUIRE(cmSrc.saveAsset(old));

    // Loose parse (no pack) → UUID-ref fields stay empty, paths intact (editor mode).
    {
        std::ifstream f(dir / "mesh.hasset", std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        ContentManager loose;
        REQUIRE(loose.loadAssetFromMemory(bytes) == mesh.id);
        const StaticMeshAsset* lm = loose.getStaticMesh(mesh.id);
        REQUIRE(lm != nullptr);
        CHECK(lm->materialId == HE::UUID{});      // no baking on loose assets
        CHECK(lm->materialPath == "mat.hasset");  // paths kept for debugging
        REQUIRE(lm->sections.size() == 2);
        CHECK(lm->sections[1].materialPath == "mat2.hasset");
        CHECK(lm->sections[1].materialId   == HE::UUID{});
    }

    // Pack → paths are DROPPED and replaced by baked UUID refs.
    HpakWriter packer;
    CHECK(packer.addDirectory(dir, {Hpak::Codec::Zstd}) == 5);
    auto pak = std::filesystem::temp_directory_path() / "he_refbake.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.loadPak(pak.string()));
    const StaticMeshAsset* m = cm.getStaticMesh(mesh.id);
    REQUIRE(m != nullptr);
    CHECK(m->materialId == mat.id);            // mesh -> material baked
    CHECK(m->materialPath.empty());            // path dropped in the pack
    // The section table survives the cook (MVBO replaces the SoA streams, INDX
    // and MSEC stay) with every entry baked the same way.
    REQUIRE(m->sections.size() == 2);
    CHECK(m->sections[0].indexOffset == 0);
    CHECK(m->sections[0].indexCount  == 3);
    CHECK(m->sections[0].materialId  == mat.id);
    CHECK(m->sections[0].materialPath.empty());
    CHECK(m->sections[1].indexOffset == 3);
    CHECK(m->sections[1].indexCount  == 3);
    CHECK(m->sections[1].materialId  == mat2.id);
    CHECK(m->sections[1].materialPath.empty());
    CHECK(cm.resolveMaterialRef(m->sections[1].materialId, m->sections[1].materialPath) == cm.getMaterial(mat2.id));
    // The table-less mesh comes out of the pack as one section carrying the
    // baked MRFU material — identical to what it always drew as.
    const StaticMeshAsset* om = cm.getStaticMesh(old.id);
    REQUIRE(om != nullptr);
    REQUIRE(om->sections.size() == 1);
    CHECK(om->sections[0].indexCount == 3);
    CHECK(om->sections[0].materialId == mat.id);
    const MaterialAsset* mt = cm.getMaterial(mat.id);
    REQUIRE(mt != nullptr);
    REQUIRE(mt->textureIds.size() == 1);
    CHECK(mt->textureIds[0] == tex.id);        // material -> texture baked
    CHECK(mt->texturePaths.empty());           // path dropped in the pack
    // The MTRL scalar tail must survive the rewrite byte-exactly.
    CHECK(mt->baseColor[0] == doctest::Approx(0.25f));
    CHECK(mt->baseColor[1] == doctest::Approx(0.5f));
    CHECK(mt->baseColor[2] == doctest::Approx(0.75f));
    CHECK(mt->metallic  == doctest::Approx(0.6f));
    CHECK(mt->roughness == doctest::Approx(0.35f));
    CHECK(mt->opacity   == doctest::Approx(0.9f));

    // Dual-mode resolvers (what the renderer backends call): baked UUID wins,
    // and the texture chain resolves without any path.
    CHECK(cm.resolveMaterialRef(m->materialId, m->materialPath) == mt);
    CHECK(cm.resolveTextureRef(mt->textureIds[0], "") != nullptr);
    CHECK(cm.resolveMaterialRef(HE::UUID{}, "") == nullptr);
    // Editor/loose fallback: no baked UUID, resolve via path from the content root.
    { const MaterialAsset* viaPath = cmSrc.resolveMaterialRef(HE::UUID{}, "mat.hasset");
      REQUIRE(viaPath != nullptr);
      CHECK(viaPath->id == mat.id); }

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

TEST_CASE("Reference-graph streaming: seeding a mesh streams its closure only")
{
    auto dir = std::filesystem::temp_directory_path() / "he_closure";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    ContentManager cmSrc(dir.string());
    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "tex"; tex.path = "tex.hasset";
    tex.width = 2; tex.height = 2; tex.channels = 4; tex.data = std::vector<uint8_t>(16, 0x33);
    REQUIRE(cmSrc.saveAsset(tex));
    MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "mat"; mat.path = "mat.hasset";
    mat.texturePaths = {"tex.hasset"};
    // What its node graph samples: left out, the first draw read it from the package itself.
    TextureAsset node = tex; node.id = {}; node.name = "node"; node.path = "node.hasset";
    REQUIRE(cmSrc.saveAsset(node));
    mat.graphTexturePaths = {"node.hasset"};
    REQUIRE(cmSrc.saveAsset(mat));
    // A material the mesh reaches ONLY through its second section — the frontier
    // has to walk the section table, not just the MRFU material.
    MaterialAsset sec; sec.type = HE::AssetType::Material; sec.name = "sec"; sec.path = "sec.hasset";
    REQUIRE(cmSrc.saveAsset(sec));
    StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "mesh"; mesh.path = "mesh.hasset";
    mesh.materialPath = "mat.hasset"; mesh.vertices = {0,0,0, 1,0,0, 0,1,0, 1,1,0}; mesh.indices = {0,1,2, 2,3,0};
    mesh.sections = { { 0, 3, "mat.hasset", {} }, { 3, 3, "sec.hasset", {} } };
    REQUIRE(cmSrc.saveAsset(mesh));
    // An unreferenced material — must NOT be pulled by the closure.
    MaterialAsset orphan; orphan.type = HE::AssetType::Material; orphan.name = "orphan"; orphan.path = "orphan.hasset";
    REQUIRE(cmSrc.saveAsset(orphan));

    HpakWriter packer;
    CHECK(packer.addDirectory(dir, {Hpak::Codec::Zstd}) == 6);
    auto pak = std::filesystem::temp_directory_path() / "he_closure.hpak";
    REQUIRE(packer.write(pak.string()));

    for (const HE::UUID already : { HE::UUID{}, mesh.id, mat.id })
    {
    CAPTURE(already.lo);
    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    // Somebody needed the mesh or its material alone (a script by its path, physics the
    // triangles): a request for the mesh afterwards still brings all it is drawn with.
    if (already != HE::UUID{}) { REQUIRE(cm.ensureResident(already)); REQUIRE_FALSE(cm.isLoaded(tex.id)); }
    cm.loadAssetAsync(mesh.id);   // seed ONLY the mesh

    bool done = false;
    for (int i = 0; i < 500 && !done; ++i)
    {
        cm.pollAsyncResults();    // frontier expands as each asset registers
        done = cm.isLoaded(mesh.id) && cm.isLoaded(mat.id) && cm.isLoaded(tex.id)
            && cm.isLoaded(sec.id) && cm.isLoaded(node.id);
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(done);                        // mesh -> materials (both sections) -> texture all streamed in
    // Drain a few more times to be sure nothing else sneaks in.
    for (int i = 0; i < 5; ++i) { cm.pollAsyncResults(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    CHECK(!cm.isLoaded(orphan.id));       // unreferenced asset never loaded
    CHECK(cm.asyncInFlightCount() == 0);
    }

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

TEST_CASE("Async streaming: what somebody loaded himself meanwhile is not replaced when it arrives")
{
    // A game's start: the workers read the level, and a script that cannot wait loads one of
    // its materials and sets it up. The late copy must not undo that.
    auto dir = std::filesystem::temp_directory_path() / "he_overtaken";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cmSrc(dir.string());
    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "tex"; tex.path = "tex.hasset";
    tex.width = 2; tex.height = 2; tex.channels = 4; tex.data = std::vector<uint8_t>(16, 0x33);
    REQUIRE(cmSrc.saveAsset(tex));
    MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "mat"; mat.path = "mat.hasset";
    mat.texturePaths = {"tex.hasset"}; mat.roughness = 0.75f;
    REQUIRE(cmSrc.saveAsset(mat));
    HpakWriter packer;
    REQUIRE(packer.addDirectory(dir, {Hpak::Codec::Zstd}) == 2);
    const auto pak = std::filesystem::temp_directory_path() / "he_overtaken.hpak";
    REQUIRE(packer.write(pak.string()));

    for (const bool fromPak : { true, false })
    {
        CAPTURE(fromPak);
        ContentManager cm(fromPak ? std::string() : dir.string());
        if (fromPak) REQUIRE(cm.mountPak(pak.string()));
        HE::UUID told{};
        const auto callback = [&](HE::UUID id) { told = id; };
        if (fromPak) cm.loadAssetAsync(mat.id, callback); else cm.loadAssetAsync("mat.hasset", callback);
        if (fromPak) REQUIRE(cm.ensureResident(mat.id));  else REQUIRE(cm.loadAsset("mat.hasset") == mat.id);
        cm.getMaterialMutable(mat.id)->roughness = 0.125f;

        std::vector<HE::UUID> arrived;
        for (int i = 0; i < 500 && cm.asyncInFlightCount() > 0; ++i)
        {
            for (const HE::UUID id : cm.pollAsyncResults()) arrived.push_back(id);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        REQUIRE(cm.asyncInFlightCount() == 0);
        CHECK(cm.getMaterial(mat.id)->roughness == doctest::Approx(0.125f));
        CHECK(told == mat.id);                                                        // who asked is told all the same,
        CHECK(std::find(arrived.begin(), arrived.end(), mat.id) != arrived.end());    // the renderer can warm it up,
        if (fromPak) CHECK(cm.isLoaded(tex.id));                                      // and what it is drawn with comes
    }
    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

TEST_CASE("Async streaming from a mounted pak (loadAssetAsync by UUID)")
{
    const HE::UUID a{0xA1,1}, b{0xA2,2}, c{0xA3,3};
    HpakWriter p;
    p.addEntry(a, makeMaterialBlob(a, "stream_a", 1.f,0.f,0.f), {Hpak::Codec::Zstd});
    p.addEntry(b, makeMaterialBlob(b, "stream_b", 0.f,1.f,0.f), {Hpak::Codec::LZ4});
    p.addEntry(c, makeMaterialBlob(c, "stream_c", 0.f,0.f,1.f));
    auto pak = std::filesystem::temp_directory_path() / "he_stream.hpak";
    REQUIRE(p.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    const size_t jobs = cm.streamMountedAssets();
    CHECK(jobs == 3);
    CHECK(!cm.isLoaded(a));   // async → nothing registered until we pump the drain

    bool done = false;
    for (int i = 0; i < 500 && !done; ++i)
    {
        cm.pollAsyncResults();  // main-thread registration point
        done = cm.isLoaded(a) && cm.isLoaded(b) && cm.isLoaded(c);
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(done);
    CHECK(cm.getMaterial(a) != nullptr);
    CHECK(cm.getMaterial(b) != nullptr);
    CHECK(cm.getMaterial(c) != nullptr);
    CHECK(cm.streamMountedAssets() == 0);  // all resident → nothing to submit

    removeQuiet(pak);
}

TEST_CASE("Binary scene round-trips through a mounted pak (readMountedEntry)")
{
    // Build a small world, serialize it to CBOR, pack it as a raw pak entry, then
    // mount + read it back and re-deserialize — the D8 binary-scene-in-pak path.
    HorizonWorld world;
    for (int i = 0; i < 3; ++i)
    {
        auto e = world.createEntity("Obj" + std::to_string(i));
        world.addComponent(e, TransformComponent{});
    }
    SceneSerializer ser;
    std::vector<uint8_t> sceneBytes;
    REQUIRE(ser.saveToMemory(world, sceneBytes));
    REQUIRE(!sceneBytes.empty());

    const HE::UUID sceneUuid{0x5CE, 0x11};
    HpakWriter p;
    p.addEntry(sceneUuid, sceneBytes, {Hpak::Codec::Zstd});
    auto pak = std::filesystem::temp_directory_path() / "he_scene.hpak";
    REQUIRE(p.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));

    // Raw read returns the exact scene bytes (survived compression + the pak).
    const auto got = cm.readMountedEntry(sceneUuid);
    CHECK(got == sceneBytes);

    // And it is NOT registered as an asset (it's scene data, not a .hasset).
    CHECK(!cm.isLoaded(sceneUuid));

    // Re-deserialize into a fresh world; the entities came through.
    HorizonWorld world2;
    REQUIRE(ser.loadFromMemory(world2, got));
    size_t transforms = 0;
    for (auto e : world2.registry().view<TransformComponent>()) { (void)e; ++transforms; }
    CHECK(transforms >= 3);

    removeQuiet(pak);
}

TEST_CASE("pollAsyncResults honors the per-frame registration budget")
{
    HpakWriter p;
    std::vector<HE::UUID> ids;
    for (uint64_t i = 0; i < 6; ++i)
    {
        HE::UUID id{0xB0, i + 1};
        ids.push_back(id);
        p.addEntry(id, makeMaterialBlob(id, "budget" + std::to_string(i)), {Hpak::Codec::Zstd});
    }
    auto pak = std::filesystem::temp_directory_path() / "he_budget.hpak";
    REQUIRE(p.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    CHECK(cm.streamMountedAssets() == 6);

    // Budget 0 → registers nothing, even if results are already waiting.
    CHECK(cm.pollAsyncResults(0).empty());

    // Drain at most 2 per call: every call respects the cap, all load eventually.
    size_t resident = 0;
    for (int i = 0; i < 500 && resident < 6; ++i)
    {
        const auto got = cm.pollAsyncResults(2);
        CHECK(got.size() <= 2);
        resident = 0;
        for (const auto& id : ids) if (cm.isLoaded(id)) ++resident;
        if (resident < 6) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(resident == 6);

    removeQuiet(pak);
}

#ifdef HE_HAVE_CRYPTO
TEST_CASE("mountPak with an encrypted pak loads on demand with the key")
{
    const HE::UUID id{0x0E,0x0C};
    const auto blob = makeMaterialBlob(id, "enc_ondemand", 0.2f, 0.4f, 0.8f);
    Hpak::PackSettings s; s.codec = Hpak::Codec::Zstd; s.encrypt = true;
    for (int i = 0; i < 32; ++i) s.key[i] = static_cast<uint8_t>(i + 11);
    HpakWriter packer; packer.addEntry(id, blob, s);
    auto pak = std::filesystem::temp_directory_path() / "he_mount_enc.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string(), s.key));
    CHECK(!cm.isLoaded(id));
    auto ref = cm.acquireMaterial(id);
    REQUIRE(ref);
    CHECK(ref->baseColor[2] == doctest::Approx(0.8f));

    removeQuiet(pak);
}
#endif // HE_HAVE_CRYPTO

// A node-graph material carries customShaderFragGlsl; packing with a shaderBackends
// bitmask + compileShaderVariants callback must bake a CHUNK_PSHD that the runtime
// decodes back into MaterialAsset::precompiledShaders. Materials WITHOUT a custom
// shader (or packed with shaderBackends == 0) must stay chunk-free.
TEST_CASE("Pack precompiles node-graph material shaders into CHUNK_PSHD")
{
    auto dir = std::filesystem::temp_directory_path() / "he_pshd_pack";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    ContentManager cm(dir.string());

    // Graph material — has a generated fragment shader.
    MaterialAsset graphMat;
    graphMat.type = HE::AssetType::Material; graphMat.name = "graphmat";
    graphMat.path = "graphmat.hasset";
    graphMat.customShaderFragGlsl = "// generated\nvoid main(){ oColor = vec4(1.0); }";
    graphMat.nodeGraphJson        = "{\"nodes\":[]}";
    graphMat.graphParamNames      = { "K", "Tint" }; // must survive packing (runtime setMaterialParam)
    graphMat.shaderParamData      = { 1,0,0,0,  0.5f,0,0,0 };
    REQUIRE(cm.saveAsset(graphMat));
    const HE::UUID graphId = graphMat.id;

    // Plain material — no custom shader, must never get a PSHD chunk.
    MaterialAsset plainMat;
    plainMat.type = HE::AssetType::Material; plainMat.name = "plainmat";
    plainMat.path = "plainmat.hasset";
    plainMat.baseColor[0] = 0.5f;
    REQUIRE(cm.saveAsset(plainMat));
    const HE::UUID plainId = plainMat.id;

    // Stub cross-compiler: records the (glsl, backends) it was handed and returns a
    // deterministic two-variant PSHD blob — no real glslang needed in HE_Core tests.
    std::string   seenGlsl;
    uint32_t      seenBackends = 0;
    auto stub = [&](const std::string& glsl, const std::string& /*vertBody*/,
                    const std::string& /*gbufGlsl*/, uint32_t backends) -> std::vector<uint8_t> {
        seenGlsl = glsl; seenBackends = backends;
        std::vector<MaterialShaderVariant> vs;
        MaterialShaderVariant a; a.backend = static_cast<uint8_t>(HE::RendererBackend::Metal);
        a.vertex = "MV"; a.fragment = "MF"; a.uiVertex = "MUV"; vs.push_back(a);
        MaterialShaderVariant b; b.backend = static_cast<uint8_t>(HE::RendererBackend::OpenGL);
        b.vertex = "GV"; b.fragment = "GF"; b.uiVertex = "GUV"; vs.push_back(b);
        return HE::encodeMaterialShaderVariants(vs);
    };

    Hpak::PackSettings s;
    s.codec                = Hpak::Codec::Store;
    s.shaderBackends       = (1u << static_cast<uint32_t>(HE::RendererBackend::Metal))
                           | (1u << static_cast<uint32_t>(HE::RendererBackend::OpenGL));
    s.compileShaderVariants = stub;

    HpakWriter packer;
    REQUIRE(packer.addDirectory(dir, s) == 2);
    auto pak = std::filesystem::temp_directory_path() / "he_pshd_pack.hpak";
    REQUIRE(packer.write(pak.string()));

    // The callback ran on the graph material with the generated GLSL + our bitmask.
    CHECK(seenGlsl == graphMat.customShaderFragGlsl);
    CHECK(seenBackends == s.shaderBackends);

    ContentManager loaded;
    REQUIRE(loaded.loadPak(pak.string()));

    const MaterialAsset* gm = loaded.getMaterial(graphId);
    REQUIRE(gm != nullptr);
    CHECK(gm->graphParamNames == std::vector<std::string>{ "K", "Tint" }); // kept through packing
    REQUIRE(gm->precompiledShaders.size() == 2);
    CHECK(gm->precompiledShaders[0].backend == static_cast<uint8_t>(HE::RendererBackend::Metal));
    CHECK(gm->precompiledShaders[0].fragment == "MF");
    CHECK(gm->precompiledShaders[1].backend == static_cast<uint8_t>(HE::RendererBackend::OpenGL));
    CHECK(gm->precompiledShaders[1].vertex == "GV");
    // The UI half rides along (A3b): one variant, both draw paths. Without it a
    // packaged app could put this material on a mesh but not on a widget.
    CHECK(gm->precompiledShaders[0].uiVertex == "MUV");
    CHECK(gm->precompiledShaders[1].uiVertex == "GUV");

    const MaterialAsset* pm = loaded.getMaterial(plainId);
    REQUIRE(pm != nullptr);
    CHECK(pm->precompiledShaders.empty());

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

// The deferred twin rides in PSHD: the packer hands the material's G-buffer tail to the
// compile callback, and an instance with switch overrides gets no PSHD at all (the
// runtime regenerates its shader from the parent's graph and drops what it carries).
TEST_CASE("Pack hands the G-buffer tail to the shader callback and skips switch instances")
{
    auto dir = std::filesystem::temp_directory_path() / "he_pshd_gbuf_pack";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cm(dir.string());

    MaterialAsset parent;
    parent.type = HE::AssetType::Material; parent.name = "parent"; parent.path = "parent.hasset";
    parent.customShaderFragGlsl = "// fwd\nvoid main(){ oColor = vec4(1.0); }";
    parent.customShaderGBufGlsl = "// gbuf\nvoid main(){ oGB0 = vec4(1.0); }";
    parent.nodeGraphJson        = "{\"nodes\":[]}";
    REQUIRE(cm.saveAsset(parent));

    MaterialAsset inst;
    inst.type = HE::AssetType::Material; inst.name = "inst"; inst.path = "inst.hasset";
    inst.parentMaterialPath      = "parent.hasset";
    inst.customShaderFragGlsl    = "// permutation\nvoid main(){ oColor = vec4(0.5); }";
    inst.customShaderGBufGlsl    = "// permutation gbuf\nvoid main(){ oGB0 = vec4(0.5); }";
    inst.instanceSwitchNames     = { "UseDetail" };
    inst.instanceSwitchValues    = { 1 };
    REQUIRE(cm.saveAsset(inst));

    std::vector<std::string> seenFrag, seenGBuf;
    Hpak::PackSettings s;
    s.codec          = Hpak::Codec::Store;
    s.shaderBackends = 1u << static_cast<uint32_t>(HE::RendererBackend::Metal);
    s.compileShaderVariants = [&](const std::string& frag, const std::string&,
                                  const std::string& gbuf, uint32_t) {
        seenFrag.push_back(frag); seenGBuf.push_back(gbuf);
        MaterialShaderVariant v; v.backend = static_cast<uint8_t>(HE::RendererBackend::Metal);
        v.vertex = "V"; v.fragment = "F"; v.fragmentGBuffer = "GB";
        v.vertexInstanced = "VI"; v.vertexInstancedClustered = "VIC";
        return HE::encodeMaterialShaderVariants({ v });
    };
    HpakWriter packer;
    REQUIRE(packer.addDirectory(dir, s) >= 2);
    const auto pak = dir / "out.hpak";
    REQUIRE(packer.write(pak.string()));

    REQUIRE(seenFrag.size() == 1);                       // the instance was not offered
    CHECK(seenFrag[0] == parent.customShaderFragGlsl);
    CHECK(seenGBuf[0] == parent.customShaderGBufGlsl);

    ContentManager loaded;
    REQUIRE(loaded.loadPak(pak.string()));
    const MaterialAsset* pm = loaded.getMaterial(parent.id);
    REQUIRE(pm != nullptr);
    REQUIRE(pm->precompiledShaders.size() == 1);
    CHECK(pm->precompiledShaders[0].fragmentGBuffer == "GB");
    CHECK(pm->precompiledShaders[0].vertexInstanced == "VI");
    CHECK(pm->precompiledShaders[0].vertexInstancedClustered == "VIC");
    he_test::removeAllQuiet(dir);
}

TEST_CASE("PSHD v4: the G-buffer and instanced tail round-trips; a v3 blob and a torn tail still decode")
{
    MaterialShaderVariant a, b;
    a.backend = static_cast<uint8_t>(HE::RendererBackend::Metal);
    a.vertex = "MV"; a.fragment = "MF"; a.uiVertex = "MUV";
    a.fragmentClustered = "MFC"; a.vertexClustered = "MVC";
    a.fragmentGBuffer = "MGB"; a.vertexInstanced = "MVI"; a.vertexInstancedClustered = "MVIC";
    b.backend = static_cast<uint8_t>(HE::RendererBackend::OpenGL);
    b.vertex = "GV"; b.fragment = "GF"; b.uiVertex = "GUV";
    b.fragmentClustered = "GFC"; b.vertexClustered = "GVC";
    b.fragmentGBuffer = "GGB"; b.vertexInstanced = "GVI"; b.vertexInstancedClustered = "GVIC";
    const std::vector<uint8_t> blob = HE::encodeMaterialShaderVariants({ a, b });
    auto back = HE::decodeMaterialShaderVariants(blob);
    REQUIRE(back.size() == 2);
    CHECK(back[1].fragmentGBuffer == "GGB");
    CHECK(back[0].vertexInstanced == "MVI");
    CHECK(back[1].vertexInstancedClustered == "GVIC");
    CHECK(back[1].fragmentClustered == "GFC");

    // The same blob cut inside the G-buffer tail: everything before it survives, the new
    // fields stay empty (the renderer then cross-compiles the deferred twin).
    // (The last 16 bytes are the v5 tail: two empty strings per record.)
    std::vector<uint8_t> torn(blob.begin(), blob.end() - 16 - 3);
    back = HE::decodeMaterialShaderVariants(torn);
    REQUIRE(back.size() == 2);
    CHECK(back[1].fragmentClustered == "GFC");
    CHECK(back[1].vertexInstanced.empty());

    // A v3 blob byte for byte (no G-buffer tail at all).
    auto str = [](std::vector<uint8_t>& o, const std::string& t) {
        const uint32_t n = static_cast<uint32_t>(t.size());
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&n);
        o.insert(o.end(), p, p + sizeof(n)); o.insert(o.end(), t.begin(), t.end());
    };
    std::vector<uint8_t> v3 = { 0, 3, 1, static_cast<uint8_t>(HE::RendererBackend::Metal) };
    str(v3, "V"); str(v3, "F"); str(v3, "UV"); str(v3, "FC"); str(v3, "VC");
    back = HE::decodeMaterialShaderVariants(v3);
    REQUIRE(back.size() == 1);
    CHECK(back[0].fragmentClustered == "FC");
    CHECK(back[0].fragmentGBuffer.empty());
    CHECK(back[0].vertexInstanced.empty());
}

TEST_CASE("PSHD v5: the skinned vertex tail round-trips; a v4 blob and a torn tail still decode")
{
    MaterialShaderVariant a, b;
    a.backend = static_cast<uint8_t>(HE::RendererBackend::OpenGL);
    a.vertex = "GV"; a.fragment = "GF"; a.vertexInstanced = "GVI";
    a.vertexSkinned = "GVS"; a.vertexSkinnedClustered = "GVSC";
    b.backend = static_cast<uint8_t>(HE::RendererBackend::Vulkan);
    b.vertex = "VV"; b.fragment = "VF"; b.vertexSkinned = std::string("\x03\x00\x07", 3); // raw SPIR-V bytes
    const std::vector<uint8_t> blob = HE::encodeMaterialShaderVariants({ a, b });
    auto back = HE::decodeMaterialShaderVariants(blob);
    REQUIRE(back.size() == 2);
    CHECK(back[0].vertexSkinned == "GVS");
    CHECK(back[0].vertexSkinnedClustered == "GVSC");
    CHECK(back[1].vertexSkinned == b.vertexSkinned);
    CHECK(back[1].vertexSkinnedClustered.empty());

    // A v4 blob is this one without the tail and with the older version number: everything
    // it holds is read, the skinned fields stay empty.
    const size_t tail = 4 * 4 + 3 + 4 + 3;
    std::vector<uint8_t> v4(blob.begin(), blob.end() - static_cast<std::ptrdiff_t>(tail));
    REQUIRE(v4[1] == 5);
    v4[1] = 4;
    back = HE::decodeMaterialShaderVariants(v4);
    REQUIRE(back.size() == 2);
    CHECK(back[0].vertexInstanced == "GVI");
    CHECK(back[1].fragment == "VF");
    CHECK(back[0].vertexSkinned.empty());

    std::vector<uint8_t> torn(blob.begin(), blob.end() - 5);
    back = HE::decodeMaterialShaderVariants(torn);
    REQUIRE(back.size() == 2);
    CHECK(back[0].vertexSkinned == "GVS");
    CHECK(back[1].vertexSkinned.empty());
}

// ─── PSHD wire format: the record grew a field ───────────────────────────────
// docs/he-apps-plan.md A3b added MaterialShaderVariant::uiVertex. The records
// REPEAT, so a decoder that reads one byte too few does not lose a tail, it
// mis-parses every variant after the first. Hence a version, and hence it hides
// where a v1 blob can never be confused with it: v1 opens with the variant COUNT,
// and an empty list encodes to nothing, so a leading 0 is impossible in v1.
TEST_CASE("PSHD decodes v1 blobs (no uiVertex) and round-trips v2")
{
    // A v1 blob, byte for byte as the pre-A3b encoder wrote it: count, then
    // {backend, string vertex, string fragment} per record. Two records, so a
    // decoder that over-reads the first one corrupts the second — the whole
    // reason this test hand-writes bytes instead of calling the encoder.
    auto appendStr = [](std::vector<uint8_t>& b, const std::string& s) {
        const uint32_t len = static_cast<uint32_t>(s.size());
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&len);
        b.insert(b.end(), p, p + sizeof(len));
        b.insert(b.end(), s.begin(), s.end());
    };
    std::vector<uint8_t> v1;
    v1.push_back(2); // count
    v1.push_back(static_cast<uint8_t>(HE::RendererBackend::Metal));
    appendStr(v1, "MV"); appendStr(v1, "MF");
    v1.push_back(static_cast<uint8_t>(HE::RendererBackend::OpenGL));
    appendStr(v1, "GV"); appendStr(v1, "GF");

    const auto old = HE::decodeMaterialShaderVariants(v1);
    REQUIRE(old.size() == 2);
    CHECK(old[0].backend  == static_cast<uint8_t>(HE::RendererBackend::Metal));
    CHECK(old[0].vertex   == "MV");
    CHECK(old[0].fragment == "MF");
    CHECK(old[0].uiVertex.empty());   // absent, not garbage → renderer cross-compiles it
    CHECK(old[1].backend  == static_cast<uint8_t>(HE::RendererBackend::OpenGL));
    CHECK(old[1].vertex   == "GV");   // the second record survived the first
    CHECK(old[1].fragment == "GF");
    CHECK(old[1].uiVertex.empty());

    // v2 round-trip, including a variant whose UI half failed to bake (empty is a
    // legal answer and must stay distinguishable from "not written").
    std::vector<MaterialShaderVariant> vs;
    MaterialShaderVariant a; a.backend = static_cast<uint8_t>(HE::RendererBackend::Metal);
    a.vertex = "MV"; a.fragment = "MF"; a.uiVertex = "MUV"; vs.push_back(a);
    MaterialShaderVariant b; b.backend = static_cast<uint8_t>(HE::RendererBackend::OpenGL);
    b.vertex = "GV"; b.fragment = "GF"; vs.push_back(b); // no UI half
    const auto blob = HE::encodeMaterialShaderVariants(vs);
    REQUIRE(!blob.empty());
    CHECK(blob[0] == 0); // the version mark — a v1 blob could never start with it

    const auto back = HE::decodeMaterialShaderVariants(blob);
    REQUIRE(back.size() == 2);
    CHECK(back[0].uiVertex == "MUV");
    CHECK(back[1].vertex   == "GV");
    CHECK(back[1].fragment == "GF");
    CHECK(back[1].uiVertex.empty());

    // Particle variants share the codec template but have no UI vertex — their
    // wire shape must NOT have moved (an old runtime still reads those paks).
    std::vector<ParticleShaderVariant> ps;
    ParticleShaderVariant p; p.backend = static_cast<uint8_t>(HE::RendererBackend::OpenGL);
    p.vertex = "PV"; p.fragment = "PF"; ps.push_back(p);
    const auto pblob = HE::encodeParticleShaderVariants(ps);
    REQUIRE(!pblob.empty());
    CHECK(pblob[0] == 1); // still the plain count, no version mark
    const auto pback = HE::decodeParticleShaderVariants(pblob);
    REQUIRE(pback.size() == 1);
    CHECK(pback[0].fragment == "PF");
}

// shaderBackends == 0 (or a null callback) must not bake any PSHD chunk — the
// shipped game then cross-compiles at load, exactly as before this feature.
TEST_CASE("Pack skips PSHD when no backends selected")
{
    auto dir = std::filesystem::temp_directory_path() / "he_pshd_none";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    ContentManager cm(dir.string());
    MaterialAsset mat;
    mat.type = HE::AssetType::Material; mat.name = "m"; mat.path = "m.hasset";
    mat.customShaderFragGlsl = "void main(){ oColor = vec4(0.0); }";
    REQUIRE(cm.saveAsset(mat));
    const HE::UUID id = mat.id;

    bool called = false;
    Hpak::PackSettings s;
    s.codec = Hpak::Codec::Store;
    s.shaderBackends = 0; // ← nothing selected
    s.compileShaderVariants = [&](const std::string&, const std::string&, const std::string&, uint32_t) {
        called = true; return std::vector<uint8_t>{};
    };

    HpakWriter packer;
    REQUIRE(packer.addDirectory(dir, s) == 1);
    auto pak = std::filesystem::temp_directory_path() / "he_pshd_none.hpak";
    REQUIRE(packer.write(pak.string()));

    CHECK_FALSE(called); // guarded by shaderBackends != 0 before the callback

    ContentManager loaded;
    REQUIRE(loaded.loadPak(pak.string()));
    const MaterialAsset* m = loaded.getMaterial(id);
    REQUIRE(m != nullptr);
    CHECK(m->precompiledShaders.empty());

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

// ─── Pak streaming cancellation (Thema 153, Schritt 2) ───────────────────────

namespace {

// Every global-pool worker parked in a Normal task until release(): pak loads
// requested meanwhile stay queued, so "cancelled before start" is deterministic.
struct HeldGlobalPool
{
    std::atomic<bool> go{ false };
    std::atomic<size_t> parked{ 0 };
    std::vector<std::future<void>> blockers;
    HeldGlobalPool()
    {
        ThreadPool& pool = globalPool();
        for (size_t i = 0; i < pool.threadCount(); ++i)
            blockers.push_back(pool.submit([this] {
                parked.fetch_add(1);
                while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }, "TestHeldGlobalPool"));
        while (parked.load() < pool.threadCount()) std::this_thread::yield();
    }
    void release()
    {
        go.store(true);
        for (auto& b : blockers) if (b.valid()) b.get();
    }
    ~HeldGlobalPool() { release(); }
};

HE::AsyncLoadOptions pakWithToken(const HE::CancelToken& t)
{
    HE::AsyncLoadOptions o;
    o.cancel = t;
    return o;
}

void pumpUntil(ContentManager& cm, const std::function<bool()>& done, int rounds = 500)
{
    for (int i = 0; i < rounds && !done(); ++i)
    {
        cm.pollAsyncResults();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

} // namespace

TEST_CASE("Pak streaming: cancelled loads drop, shared or re-requested ones still arrive")
{
    const HE::UUID a{0xCA11, 1}, b{0xCA12, 2}, c{0xCA13, 3};
    HpakWriter p;
    p.addEntry(a, makeMaterialBlob(a, "cancel_a"), {Hpak::Codec::Zstd});
    p.addEntry(b, makeMaterialBlob(b, "cancel_b"), {Hpak::Codec::LZ4});
    p.addEntry(c, makeMaterialBlob(c, "cancel_c"));
    auto pak = std::filesystem::temp_directory_path() / "he_stream_cancel.hpak";
    REQUIRE(p.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));

    int aCalls = 0;
    HE::UUID aGot{ 1, 1 };
    {
        HeldGlobalPool held;
        HE::CancelToken zone  = HE::CancelToken::create();
        HE::CancelToken scene = HE::CancelToken::create();
        HE::CancelToken again = HE::CancelToken::create();
        cm.loadAssetAsync(a, [&](HE::UUID u) { ++aCalls; aGot = u; }, pakWithToken(zone));
        cm.loadAssetAsync(b, {}, pakWithToken(zone));
        cm.loadAssetAsync(b, {}, pakWithToken(scene));   // b is shared with the scene
        cm.loadAssetAsync(c, {}, pakWithToken(zone));
        zone.cancel();                                  // the zone unloads...
        cm.loadAssetAsync(c, {}, pakWithToken(again));  // ...and c is wanted again at once
        CHECK(cm.asyncInFlightCount() == 3);
    }
    pumpUntil(cm, [&] { return cm.asyncInFlightCount() == 0; });
    CHECK(cm.asyncInFlightCount() == 0);
    CHECK_FALSE(cm.isLoaded(a));     // nobody wanted it any more
    CHECK(aCalls == 1);
    CHECK(aGot == HE::UUID{});
    CHECK(cm.isLoaded(b));
    CHECK(cm.isLoaded(c));

    // The pak:// key of the dropped load is free again.
    cm.loadAssetAsync(a);
    pumpUntil(cm, [&] { return cm.isLoaded(a); });
    CHECK(cm.isLoaded(a));

    removeQuiet(pak);
}

// A pak load is two jobs (read, then decode). Asking for it at a higher priority
// while it waits must move both: the read is what is queued, the decode follows it.
TEST_CASE("Pak streaming: a High request promotes a queued Low load past the Low cap")
{
    const HE::UUID a{0xCA21, 1};
    HpakWriter p;
    p.addEntry(a, makeMaterialBlob(a, "promote_a"), {Hpak::Codec::Zstd});
    auto pak = std::filesystem::temp_directory_path() / "he_stream_promote.hpak";
    REQUIRE(p.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));

    ThreadPool& pool = globalPool();
    const size_t lowCap = pool.concurrencyLimit(HE::JobPriority::Low);
    REQUIRE(lowCap < pool.threadCount());

    std::atomic<bool>   go{ false };
    std::atomic<size_t> parked{ 0 };
    std::vector<std::future<void>> blockers;
    for (size_t i = 0; i < lowCap; ++i)
        blockers.push_back(pool.submit([&] {
            parked.fetch_add(1);
            while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }, "TestPakLowHold", HE::JobPriority::Low));
    while (parked.load() < lowCap) std::this_thread::yield();

    bool fired = false;
    cm.loadAssetAsync(a, [&](HE::UUID) { fired = true; });       // Low, over the cap: waits
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    cm.pollAsyncResults();
    CHECK_FALSE(fired);

    HE::AsyncLoadOptions urgent;
    urgent.priority = HE::JobPriority::High;
    cm.loadAssetAsync(a, {}, urgent);                             // coalesced, promoted

    pumpUntil(cm, [&] { return fired; }, 3000);
    const bool arrivedWhileHeld = fired;
    go.store(true);
    for (auto& b : blockers) b.get();

    CHECK(arrivedWhileHeld);
    CHECK(cm.isLoaded(a));
    removeQuiet(pak);
}

// Thema 153, Schritt 5: a started pak load can be dropped too. The reader asks
// its stop condition between 4 MiB read blocks, before each decode step and
// between 4 MiB zstd windows.
TEST_CASE("HpakReader::readEntry with a stop condition: the same bytes, or stopped mid-read and mid-decode")
{
    const HE::UUID z{0x570A, 1}, s{0x570B, 2}, l{0x570C, 3};
    std::vector<uint8_t> big(24u << 20);
    uint32_t x = 0x9E3779B9u;
    for (size_t b = 0; b < big.size(); ++b)
    {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        big[b] = static_cast<uint8_t>((b & 0xF0) | (x & 0x0F));   // half-compressible
    }
    auto pak = std::filesystem::temp_directory_path() / "he_stop_read.hpak";
    {
        HpakWriter p;
        p.addEntry(z, big, {Hpak::Codec::Zstd});
        p.addEntry(s, big, {Hpak::Codec::Store});
        p.addEntry(l, big, {Hpak::Codec::LZ4});
        REQUIRE(p.write(pak.string()));
    }
    {   // the reader closes before the file goes (Windows)
    HpakReader r;
    REQUIRE(r.open(pak.string()));

    for (const HE::UUID& id : { z, s, l })
    {
        CAPTURE(id.hi);
        // Never stopping: byte for byte the plain read. For zstd this is the
        // windowed decode, so it also checks that against ZSTD_decompress.
        int  asks    = 0;
        bool stopped = true;
        CHECK(r.readEntry(id, nullptr, [&] { ++asks; return false; }, &stopped) == big);
        CHECK_FALSE(stopped);
        CHECK(asks >= 2);   // asked during the read, not only once
        // Stopping at the second question: during the read (the stored bytes are
        // over 4 MiB for every codec here).
        int n = 0;
        CHECK(r.readEntry(id, nullptr, [&] { return ++n >= 2; }, &stopped).empty());
        CHECK(stopped);
        // At the last question: for zstd that is in the decode, in its final window.
        n = 0;
        CHECK(r.readEntry(id, nullptr, [&] { return ++n >= asks; }, &stopped).empty());
        CHECK(stopped);
        // The reader is fine afterwards, and a plain read is not "stopped".
        CHECK(r.readEntry(id, nullptr, [] { return false; }, &stopped) == big);
        CHECK_FALSE(stopped);
    }
    // A failure is not a stop.
    bool stopped = true;
    CHECK(r.readEntry(HE::UUID{0xDEAD, 1}, nullptr, [] { return false; }, &stopped).empty());
    CHECK_FALSE(stopped);
    }
    removeQuiet(pak);
}

TEST_CASE("Reference-graph streaming: dependencies are dropped with the asset that pulled them")
{
    // mesh → material → texture. The material and texture are requested by the
    // frontier on the mesh's behalf, so they inherit the mesh's requesters: when
    // the zone that asked for the mesh is gone, the rest of its closure is not
    // loaded for nobody.
    auto dir = std::filesystem::temp_directory_path() / "he_closure_cancel";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    ContentManager cmSrc(dir.string());
    TextureAsset tex; tex.type = HE::AssetType::Texture; tex.name = "tex"; tex.path = "tex.hasset";
    tex.width = 2; tex.height = 2; tex.channels = 4; tex.data = std::vector<uint8_t>(16, 0x44);
    REQUIRE(cmSrc.saveAsset(tex));
    MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "mat"; mat.path = "mat.hasset";
    mat.texturePaths = {"tex.hasset"};
    REQUIRE(cmSrc.saveAsset(mat));
    StaticMeshAsset mesh; mesh.type = HE::AssetType::StaticMesh; mesh.name = "mesh"; mesh.path = "mesh.hasset";
    mesh.materialPath = "mat.hasset"; mesh.vertices = {0,0,0, 1,0,0, 0,1,0}; mesh.indices = {0,1,2};
    REQUIRE(cmSrc.saveAsset(mesh));

    HpakWriter packer;
    CHECK(packer.addDirectory(dir, {Hpak::Codec::Zstd}) == 3);
    auto pak = std::filesystem::temp_directory_path() / "he_closure_cancel.hpak";
    REQUIRE(packer.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    HE::CancelToken zone = HE::CancelToken::create();
    bool meshArrived = false, meshDropped = false;
    cm.loadAssetAsync(mesh.id, [&](HE::UUID u) { (u == mesh.id ? meshArrived : meshDropped) = true; },
                      pakWithToken(zone));
    // Let the mesh read finish (it is not cancellable once started), then drop
    // the zone BEFORE the poll that registers the mesh and expands its frontier.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    zone.cancel();
    pumpUntil(cm, [&] { return (meshArrived || meshDropped) && cm.asyncInFlightCount() == 0; });
    if (meshDropped)
    {
        // A loaded machine did not start the mesh within 200 ms, so the zone's
        // cancel caught the mesh itself. Correct, but nothing left to check here.
        MESSAGE("mesh load was dropped before it started; frontier inheritance not exercised");
    }
    else
    {
        REQUIRE(meshArrived);
        CHECK(cm.isLoaded(mesh.id));
        CHECK_FALSE(cm.isLoaded(mat.id));   // inherited the cancelled zone token
        CHECK_FALSE(cm.isLoaded(tex.id));
    }
    CHECK(cm.asyncInFlightCount() == 0);

    // A plain request afterwards streams the closure as usual: no stale keys.
    cm.loadAssetAsync(mesh.id);
    cm.loadAssetAsync(mat.id);
    pumpUntil(cm, [&] { return cm.isLoaded(mat.id) && cm.isLoaded(tex.id); });
    CHECK(cm.isLoaded(mat.id));
    CHECK(cm.isLoaded(tex.id));

    removeQuiet(pak);
    he_test::removeAllQuiet(dir);
}

// ─── Streaming throughput bench (Thema 153, Schritt 3) ───────────────────────
// Not a correctness test: the game-runtime streaming path (mounted .hpak →
// loadAssetAsync → pollAsyncResults) cannot be driven by he_perf_capture, which
// only launches the editor, so this is the before/after measure for it. Skipped
// by default; run it from a Release build with
//   he_tests --no-skip --test-case='Streaming bench*'
// Two workloads: many tiny assets (per-job overhead: opening the pak, its table
// of contents, the result hand-off) and fewer 1 MiB ones (bytes moved, copies).
// Reports wall time until everything is resident, and the main-thread time
// spent inside pollAsyncResults, which is what a frame pays.
namespace {

struct StreamBenchResult { double wallMs = 0; double mainMs = 0; double worstPollMs = 0; size_t polls = 0; };

StreamBenchResult runStreamBench(const std::filesystem::path& pak, size_t expected,
                                 size_t maxPerPoll)
{
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    StreamBenchResult res;
    size_t registered = 0;
    const Clock::time_point t0 = Clock::now();
    REQUIRE(cm.streamMountedAssets() == expected);
    // Spin, never sleep: in low-power mode a 2 ms sleep takes ~150 ms and would
    // be all this measures.
    while (registered < expected && ms(Clock::now() - t0) < 120000.0)
    {
        const Clock::time_point p0 = Clock::now();
        registered += cm.pollAsyncResults(maxPerPoll).size();
        const double pollMs = ms(Clock::now() - p0);
        res.mainMs += pollMs;
        res.worstPollMs = std::max(res.worstPollMs, pollMs);
        ++res.polls;
        if (registered < expected) std::this_thread::yield();
    }
    res.wallMs = ms(Clock::now() - t0);
    CHECK(registered == expected);
    return res;
}

} // namespace

TEST_CASE("Streaming bench: pak throughput, small and large assets" * doctest::skip())
{
    constexpr size_t kSmall = 4000;
    constexpr size_t kLarge = 128;
    constexpr size_t kLargeBytes = 1u << 20;

    auto smallPak = std::filesystem::temp_directory_path() / "he_bench_small.hpak";
    auto largePak = std::filesystem::temp_directory_path() / "he_bench_large.hpak";
    {
        HpakWriter p;
        for (size_t i = 0; i < kSmall; ++i)
        {
            const HE::UUID id{0xBE7C000000000000ull + i, i + 1};
            p.addEntry(id, makeMaterialBlob(id, "bench_s" + std::to_string(i)), {Hpak::Codec::Zstd});
        }
        REQUIRE(p.write(smallPak.string()));
    }
    {
        HpakWriter p;
        std::vector<uint8_t> pad(kLargeBytes);
        for (size_t i = 0; i < kLarge; ++i)
        {
            const HE::UUID id{0xBE7D000000000000ull + i, i + 1};
            // Half-compressible payload, like vertex data: a ramp with noise.
            uint32_t x = static_cast<uint32_t>(i) * 2654435761u + 1u;
            for (size_t b = 0; b < pad.size(); ++b)
            {
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                pad[b] = static_cast<uint8_t>((b & 0xF0) | (x & 0x0F));
            }
            HAsset::Reader base;
            REQUIRE(base.openData(makeMaterialBlob(id, "bench_l" + std::to_string(i))));
            HAsset::Writer w;
            for (const auto& c : base.chunks()) w.addChunk(c.id, c.data.data(), c.data.size());
            w.addChunk(HAsset::makeChunkId('P','A','D','B'), pad.data(), pad.size());
            p.addEntry(id, w.toBytes(static_cast<uint16_t>(HE::AssetType::Material)),
                       {Hpak::Codec::Zstd});
        }
        REQUIRE(p.write(largePak.string()));
    }

    for (int run = 0; run < 3; ++run)
    {
        const StreamBenchResult s  = runStreamBench(smallPak, kSmall, 16);
        const StreamBenchResult l  = runStreamBench(largePak, kLarge, 16);
        MESSAGE("run " << run
                << " | small x" << kSmall << ": wall " << s.wallMs << " ms, main " << s.mainMs
                << " ms, worst poll " << s.worstPollMs << " ms, polls " << s.polls
                << " | large x" << kLarge << " (1 MiB): wall " << l.wallMs << " ms, main "
                << l.mainMs << " ms, worst poll " << l.worstPollMs << " ms, polls " << l.polls);
    }

    removeQuiet(smallPak);
    removeQuiet(largePak);
}

// ─── Shared TOC, worker-side split, time budget (Thema 153, Schritt 3) ───────

TEST_CASE("HpakReader::openShared reads through the mount's TOC and refuses a replaced package")
{
    const HE::UUID a{0x5A, 1}, b{0x5B, 2};
    auto pak = std::filesystem::temp_directory_path() / "he_shared_toc.hpak";
    {
        HpakWriter p;
        p.addEntry(a, makeMaterialBlob(a, "shared_a"), {Hpak::Codec::Zstd});
        p.addEntry(b, makeMaterialBlob(b, "shared_b"));
        REQUIRE(p.write(pak.string()));
    }
    std::shared_ptr<const HpakReader::Toc> toc;
    {
        HpakReader mount;
        REQUIRE(mount.open(pak.string()));
        toc = mount.sharedToc();
        REQUIRE(toc != nullptr);

        HpakReader job;
        REQUIRE(job.openShared(pak.string(), toc));
        CHECK(job.tocHash() == mount.tocHash());
        CHECK(job.hasEntry(a));
        CHECK(job.hasEntry(b));
        CHECK(job.enumerate() == mount.enumerate());
        CHECK(job.readEntry(a) == makeMaterialBlob(a, "shared_a"));
        CHECK(job.readEntry(b) == makeMaterialBlob(b, "shared_b"));
    }
    HpakReader none;
    CHECK_FALSE(none.openShared(pak.string(), nullptr));

    // Replaced by a different archive (every reader closed first, so Windows
    // lets it be rewritten): refused, not read at the old offsets.
    {
        HpakWriter p;
        p.addEntry(a, makeMaterialBlob(a, "replaced_a"));
        REQUIRE(p.write(pak.string()));
    }
    HpakReader stale;
    CHECK_FALSE(stale.openShared(pak.string(), toc));
    CHECK_FALSE(stale.hasEntry(a));
    CHECK(stale.readEntry(a).empty());
    removeQuiet(pak);
}

#ifndef _WIN32
// Windows cannot rewrite a file the mount still holds open, so the situation
// this guards (a patch written over a mounted package) does not arise there.
TEST_CASE("Pak streaming: a package replaced after the mount streams from the new file")
{
    const HE::UUID a{0x5C, 1};
    auto pak = std::filesystem::temp_directory_path() / "he_shared_toc_replaced.hpak";
    {
        HpakWriter p;
        p.addEntry(a, makeMaterialBlob(a, "before"), {Hpak::Codec::Zstd});
        REQUIRE(p.write(pak.string()));
    }
    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    {
        HpakWriter p;
        p.addEntry(a, makeMaterialBlob(a, "after"), {Hpak::Codec::LZ4});
        p.addEntry(HE::UUID{0x5D, 2}, makeMaterialBlob(HE::UUID{0x5D, 2}, "extra"));
        REQUIRE(p.write(pak.string()));
    }
    bool arrived = false;
    cm.loadAssetAsync(a, [&](HE::UUID u) { arrived = (u == a); });
    pumpUntil(cm, [&] { return arrived || cm.asyncInFlightCount() == 0; });
    REQUIRE(arrived);
    REQUIRE(cm.getMaterial(a) != nullptr);
    CHECK(cm.getMaterial(a)->name == "after");
    CHECK(cm.asyncInFlightCount() == 0);   // the coalesce key was released
    removeQuiet(pak);
}
#endif

TEST_CASE("pollAsyncResults with a time budget handles at least one result, then stops")
{
    constexpr size_t kCount = 10;
    HpakWriter p;
    std::vector<HE::UUID> ids;
    for (size_t i = 0; i < kCount; ++i)
    {
        ids.push_back(HE::UUID{0xB0D6E7, i + 1});
        p.addEntry(ids.back(), makeMaterialBlob(ids.back(), "budget" + std::to_string(i)));
    }
    auto pak = std::filesystem::temp_directory_path() / "he_poll_budget.hpak";
    REQUIRE(p.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));
    REQUIRE(cm.streamMountedAssets() == kCount);
    // A budget no parse can stay under: after the first result it is always
    // spent, so every call registers at most one, and none is ever lost.
    size_t total = 0, most = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (total < kCount && std::chrono::steady_clock::now() < deadline)
    {
        const size_t n = cm.pollAsyncResults(SIZE_MAX, 1e-9).size();
        most = std::max(most, n);
        total += n;
        if (n == 0) std::this_thread::yield();
    }
    CHECK(total == kCount);
    CHECK(most == 1);
    for (const HE::UUID& id : ids) CHECK(cm.isLoaded(id));
    CHECK(cm.asyncInFlightCount() == 0);
    removeQuiet(pak);
}

TEST_CASE("Async loads arrive split into chunks and register like a synchronous load")
{
    // Worker-side split (AsyncResult::asset): the main thread parses chunks it
    // never copied. Same asset either way, from a pak and from loose content.
    const HE::UUID id{0x5917, 1};
    const std::vector<uint8_t> blob = makeMaterialBlob(id, "split_mat", 0.25f, 0.5f, 0.75f);
    HpakWriter p;
    p.addEntry(id, blob, {Hpak::Codec::Zstd});
    auto pak = std::filesystem::temp_directory_path() / "he_split_chunks.hpak";
    REQUIRE(p.write(pak.string()));

    ContentManager streamed;
    REQUIRE(streamed.mountPak(pak.string()));
    bool arrived = false;
    streamed.loadAssetAsync(id, [&](HE::UUID u) { arrived = (u == id); });
    pumpUntil(streamed, [&] { return arrived; });
    REQUIRE(arrived);

    ContentManager direct;
    REQUIRE(direct.loadAssetFromMemory(blob) == id);

    const MaterialAsset* s = streamed.getMaterial(id);
    const MaterialAsset* d = direct.getMaterial(id);
    REQUIRE(s != nullptr);
    REQUIRE(d != nullptr);
    CHECK(s->name == d->name);
    CHECK(s->shaderPath == d->shaderPath);
    CHECK(s->texturePaths == d->texturePaths);
    removeQuiet(pak);
}

TEST_CASE("SceneSystems::collectAssetRefs names each asset once, in first-seen order")
{
    HorizonWorld world;
    const HE::UUID meshId{0x61, 1}, matId{0x62, 2};
    for (int i = 0; i < 3; ++i)
    {
        auto e = world.createEntity("shared" + std::to_string(i));
        { MeshComponent mc; mc.meshAssetId = meshId; world.addComponent(e, mc); }
        { MaterialComponent mc; mc.materialAssetId = matId; world.addComponent(e, mc); }
    }
    const auto refs = SceneSystems::collectAssetRefs(world);
    REQUIRE(refs.size() == 2);
    CHECK(refs[0] == meshId);   // meshes are gathered before materials
    CHECK(refs[1] == matId);
}

// ─── Version-2 packages (byte-wise hash) stay readable (Thema 213, CORE-403) ─

// The four entries of fixtures/hpak_v2_sample.h, one per stored form. Each is a
// material blob with a 3 KiB half-compressible pad, so LZ4/zstd really compress.
static const HE::UUID kV2FixtureIds[4] = {
    {0x0213000000000001ull, 0x11}, {0x0213000000000002ull, 0x22},
    {0x0213000000000003ull, 0x33}, {0x0213000000000004ull, 0x44}};

static std::vector<uint8_t> v2FixtureBlob(int i)
{
    const HE::UUID id = kV2FixtureIds[i];
    HAsset::Reader base;
    base.openData(makeMaterialBlob(id, "v2_fixture_" + std::to_string(i)));
    std::vector<uint8_t> pad(3072);
    uint32_t x = 0x9E3779B9u * static_cast<uint32_t>(i + 1);
    for (size_t b = 0; b < pad.size(); ++b)
    {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        pad[b] = static_cast<uint8_t>((b & 0xF0) | (x & 0x0F));
    }
    HAsset::Writer w;
    for (const auto& c : base.chunks()) w.addChunk(c.id, c.data.data(), c.data.size());
    w.addChunk(HAsset::makeChunkId('P','A','D','B'), pad.data(), pad.size());
    return w.toBytes(static_cast<uint16_t>(HE::AssetType::Material));
}

static Hpak::PackSettings v2FixtureSettings(int i)
{
    Hpak::PackSettings s;
    s.codec = i == 1 ? Hpak::Codec::LZ4 : i == 2 ? Hpak::Codec::Zstd : Hpak::Codec::Store;
    s.encrypt = (i == 3);
    for (int k = 0; k < 32; ++k) s.key[k] = static_cast<uint8_t>(0xA0 + k);
    return s;
}

static std::filesystem::path writeV2Fixture(const char* name)
{
    const auto p = std::filesystem::temp_directory_path() / name;
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(he_test::kHpakV2Sample),
              static_cast<std::streamsize>(he_test::kHpakV2SampleSize));
    return out.good() ? p : std::filesystem::path{};
}

// Offset of entry `i`'s stored bytes, straight from the fixture's TOC.
static uint64_t v2FixtureDataOffset(int i)
{
    Hpak::EntryDesc d{};
    std::memcpy(&d, he_test::kHpakV2Sample + sizeof(Hpak::FileHeader) + i * sizeof(d), sizeof(d));
    return d.dataOffset;
}

TEST_CASE("Version-2 package from the old writer: every entry reads back")
{
    Hpak::FileHeader hdr{};
    std::memcpy(&hdr, he_test::kHpakV2Sample, sizeof(hdr));
    REQUIRE(hdr.version == 2);   // the fixture really is the old format

    const auto pak = writeV2Fixture("he_v2_fixture.hpak");
    REQUIRE(!pak.empty());
    HpakReader r;
    REQUIRE(r.open(pak.string()));
    CHECK(r.enumerate().size() == 4);
    // The old hashes are the byte-wise ones; the current hash would not match.
    CHECK(hdr.tocHash == Hpak::fnv1a64Bytes(he_test::kHpakV2Sample + sizeof(hdr),
                                             4 * sizeof(Hpak::EntryDesc)));
    CHECK(hdr.tocHash != Hpak::hash64(he_test::kHpakV2Sample + sizeof(hdr),
                                      4 * sizeof(Hpak::EntryDesc)));
    for (int i = 0; i < 3; ++i)
        CHECK(r.readEntry(kV2FixtureIds[i]) == v2FixtureBlob(i));
#ifdef HE_HAVE_CRYPTO
    const Hpak::PackSettings enc = v2FixtureSettings(3);
    CHECK(r.readEntry(kV2FixtureIds[3], enc.key) == v2FixtureBlob(3));
#endif

    // A streaming job opens it through the mount's TOC.
    HpakReader job;
    REQUIRE(job.openShared(pak.string(), r.sharedToc()));
    CHECK(job.readEntry(kV2FixtureIds[2]) == v2FixtureBlob(2));

    // And the content system mounts it and loads from it on demand.
    ContentManager cm;
#ifdef HE_HAVE_CRYPTO
    REQUIRE(cm.mountPak(pak.string(), enc.key));
    constexpr int kReadable = 4;
#else
    REQUIRE(cm.mountPak(pak.string()));
    constexpr int kReadable = 3;
#endif
    for (int i = 0; i < kReadable; ++i)
    {
        auto ref = cm.acquireMaterial(kV2FixtureIds[i]);
        REQUIRE(ref);
        CHECK(ref->baseColor[0] == doctest::Approx(1.f));
    }
    removeQuiet(pak);
}

TEST_CASE("Version-2 package: a corrupt byte is still caught by the old hash")
{
    const auto pak = writeV2Fixture("he_v2_corrupt.hpak");
    REQUIRE(!pak.empty());
    flipByteAt(pak, static_cast<std::streamoff>(v2FixtureDataOffset(1) + 100));
    HpakReader r;
    REQUIRE(r.open(pak.string()));
    CHECK(r.readEntry(kV2FixtureIds[1]).empty());
    CHECK(r.readEntry(kV2FixtureIds[0]) == v2FixtureBlob(0));   // the others are fine
    removeQuiet(pak);
}

TEST_CASE("Version-2 entries carried verbatim into a new package get the new hash")
{
    const auto oldPak = writeV2Fixture("he_v2_carry_src.hpak");
    REQUIRE(!oldPak.empty());
    HpakReader prev;
    REQUIRE(prev.open(oldPak.string()));
    HpakWriter w;
    for (int i = 0; i < 4; ++i)
    {
        HpakReader::StoredEntry se;
        REQUIRE(prev.readStoredEntry(kV2FixtureIds[i], se));
        CHECK(se.contentHash == Hpak::hash64(se.data.data(), se.data.size()));
        w.addPackedEntry(kV2FixtureIds[i], se);
    }
    const auto newPak = std::filesystem::temp_directory_path() / "he_v2_carry_dst.hpak";
    REQUIRE(w.write(newPak.string()));

    std::ifstream in(newPak, std::ios::binary);
    Hpak::FileHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    in.close();
    CHECK(hdr.version == Hpak::k_version);

    HpakReader r;
    REQUIRE(r.open(newPak.string()));
    for (int i = 0; i < 3; ++i)
        CHECK(r.readEntry(kV2FixtureIds[i]) == v2FixtureBlob(i));
#ifdef HE_HAVE_CRYPTO
    CHECK(r.readEntry(kV2FixtureIds[3], v2FixtureSettings(3).key) == v2FixtureBlob(3));
#endif
    removeQuiet(oldPak);
    removeQuiet(newPak);
}

TEST_CASE("A current package passed off as version 2 is refused, not read")
{
    // The reader picks the hash by the header's version: the same bytes under
    // the other number fail the TOC check. Guards "accepts any version it knows".
    const HE::UUID id{0x0213, 0x5};
    HpakWriter w;
    w.addEntry(id, makeMaterialBlob(id, "v3_as_v2"));
    const auto pak = std::filesystem::temp_directory_path() / "he_v3_as_v2.hpak";
    REQUIRE(w.write(pak.string()));
    {
        HpakReader ok;
        REQUIRE(ok.open(pak.string()));
    }
    {
        std::fstream f(pak, std::ios::binary | std::ios::in | std::ios::out);
        const uint32_t two = 2;
        f.seekp(offsetof(Hpak::FileHeader, version));
        f.write(reinterpret_cast<const char*>(&two), sizeof(two));
    }
    HpakReader r;
    CHECK_FALSE(r.open(pak.string()));
    {
        std::fstream f(pak, std::ios::binary | std::ios::in | std::ios::out);
        const uint32_t four = Hpak::k_version + 1;
        f.seekp(offsetof(Hpak::FileHeader, version));
        f.write(reinterpret_cast<const char*>(&four), sizeof(four));
    }
    CHECK_FALSE(r.open(pak.string()));   // a newer version than this build reads
    removeQuiet(pak);
}

TEST_CASE("hash64: pinned values, every bit counts, high bits do not cancel")
{
    // Pinned: hash64 IS the on-disk format of v3, a change here breaks every pak.
    std::vector<uint8_t> buf(100);
    for (size_t i = 0; i < buf.size(); ++i) buf[i] = static_cast<uint8_t>(i * 7 + 1);
    CHECK(Hpak::hash64(nullptr, 0) == 0x2908BF77B5BFEE18ULL);
    CHECK(Hpak::hash64(buf.data(), buf.size()) == 0x6E14F40A47B9DD1AULL);
    CHECK(Hpak::fnv1a64Bytes(nullptr, 0) == 1469598103934665603ULL);
    CHECK(Hpak::hash64ForVersion(2, buf.data(), buf.size()) == Hpak::fnv1a64Bytes(buf.data(), buf.size()));
    CHECK(Hpak::hash64ForVersion(3, buf.data(), buf.size()) == Hpak::hash64(buf.data(), buf.size()));

    // Every single-bit flip, in the lanes, the tail words and the tail bytes.
    const uint64_t base = Hpak::hash64(buf.data(), buf.size());
    int unchanged = 0;
    for (size_t bit = 0; bit < buf.size() * 8; ++bit)
    {
        buf[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        unchanged += Hpak::hash64(buf.data(), buf.size()) == base;
        buf[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    }
    CHECK(unchanged == 0);

    // The top bit of two words of the same lane (offsets 7 and 39 are byte 7 of
    // words 0 and 4, both lane 0). Plain word-wise FNV loses both flips.
    buf[7] ^= 0x80; buf[39] ^= 0x80;
    CHECK(Hpak::hash64(buf.data(), buf.size()) != base);
    buf[7] ^= 0x80; buf[39] ^= 0x80;

    // Length counts: a trailing zero byte is not "the same data".
    std::vector<uint8_t> longer = buf; longer.push_back(0);
    CHECK(Hpak::hash64(longer.data(), longer.size()) != base);
    // Unaligned input reads the same as aligned.
    std::vector<uint8_t> shifted(buf.size() + 1);
    std::memcpy(shifted.data() + 1, buf.data(), buf.size());
    CHECK(Hpak::hash64(shifted.data() + 1, buf.size()) == base);
}

TEST_CASE("Hash bench: fnv1a64Bytes vs hash64 over 256 MiB" * doctest::skip())
{
    std::vector<uint8_t> data(256u << 20);
    uint32_t x = 1;
    for (auto& b : data) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; b = static_cast<uint8_t>(x); }
    for (int run = 0; run < 3; ++run)
    {
        auto t0 = std::chrono::steady_clock::now();
        const uint64_t a = Hpak::fnv1a64Bytes(data.data(), data.size());
        auto t1 = std::chrono::steady_clock::now();
        const uint64_t b = Hpak::hash64(data.data(), data.size());
        auto t2 = std::chrono::steady_clock::now();
        const double s1 = std::chrono::duration<double>(t1 - t0).count();
        const double s2 = std::chrono::duration<double>(t2 - t1).count();
        MESSAGE("run " << run << " | fnv1a64Bytes " << (data.size() / s1 / 1e9) << " GB/s"
                << " | hash64 " << (data.size() / s2 / 1e9) << " GB/s"
                << " | (" << (a ^ b) << ")");
    }
}

// ─── RVT 2.0 (Thema 335): the cook follows the RVT switch of the export ─────────────────────────────────────
// A material with an RVT Write / Read node carries the GLSL it was saved with; the cook regenerates it under the switch of the
// export, so a game exported with RVT off ships the inline graph even when the file was saved with RVT on, and the other way round.
TEST_CASE("HpakWriter: an RVT material is cooked under the export's RVT switch, not the one it was saved under")
{
    struct Switch { bool before = HE::matRvtEnabled(); ~Switch() { HE::matSetRvtEnabled(before); } } restore;

    auto dir = std::filesystem::temp_directory_path() / "he_rvt_cook";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);

    HE::MaterialGraph g;
    const int out = g.addNode(HE::MatNodeType::Output);
    const int tint = g.addNode(HE::MatNodeType::ParamColor); g.findNode(tint)->s = "Tint";
    const int wr = g.addNode(HE::MatNodeType::RvtWrite); g.findNode(wr)->s = "Ground";
    const int rd = g.addNode(HE::MatNodeType::RvtRead);  g.findNode(rd)->s = "Ground";
    g.connect(tint, 0, wr, HE::kRvtWriteBaseColorPin);
    g.connect(rd, HE::kRvtReadBaseColorPin, out, HE::kMatOutputBaseColorPin);

    HE::UUID matId;
    {
        HE::matSetRvtEnabled(true);
        ContentManager cm(dir.string());
        MaterialAsset mat; mat.type = HE::AssetType::Material; mat.name = "rvtmat"; mat.path = "rvtmat.hasset";
        mat.nodeGraphJson = HE::materialGraphToJson(g);
        const HE::MatShaderGen gen = HE::generateFragment(g);
        mat.customShaderFragGlsl = gen.glsl;
        mat.customShaderGBufGlsl = gen.glslGBuffer;
        REQUIRE(gen.glsl.find("heRvtSample") != std::string::npos);
        REQUIRE(cm.saveAsset(mat));
        matId = mat.id;
    }

    auto packedHas = [&](bool rvtOn) {
        HE::matSetRvtEnabled(rvtOn);
        Hpak::PackSettings s; s.codec = Hpak::Codec::Store;
        HpakWriter packer;
        REQUIRE(packer.addDirectory(dir, s) == 1);
        const auto pak = dir / (rvtOn ? "on.hpak" : "off.hpak");
        REQUIRE(packer.write(pak.string()));
        HpakReader reader;
        REQUIRE(reader.open(pak.string()));
        const std::vector<uint8_t> bytes = reader.readEntry(matId);
        REQUIRE_FALSE(bytes.empty());
        const char needle[] = "heRvtSample";
        return std::search(bytes.begin(), bytes.end(), needle, needle + sizeof(needle) - 1) != bytes.end();
    };
    CHECK(packedHas(true));        // saved with RVT on, exported with it on: the lookup ships
    CHECK_FALSE(packedHas(false)); // exported with it off: the inline graph ships, whatever the file holds

    // And the other way round: a file saved while the switch was off still ships the RVT shader when the export has it on.
    {
        HE::matSetRvtEnabled(false);
        ContentManager cm(dir.string());
        const HE::MatShaderGen gen = HE::generateFragment(g);
        REQUIRE(gen.glsl.find("heRvt") == std::string::npos);
        MaterialAsset mat; mat.type = HE::AssetType::Material; mat.id = matId; mat.name = "rvtmat"; mat.path = "rvtmat.hasset";
        mat.nodeGraphJson = HE::materialGraphToJson(g);
        mat.customShaderFragGlsl = gen.glsl;
        mat.customShaderGBufGlsl = gen.glslGBuffer;
        REQUIRE(cm.saveAsset(mat));
    }
    CHECK(packedHas(true));
    he_test::removeAllQuiet(dir);
}
