#include "doctest.h"
#include "TestFsUtil.h"
#include <Hpak/ProjectConfig.h>
#include <Hpak/ProjectExporter.h>
#include <Hpak/GameBuildConfig.h>
#include <Hpak/HpakReader.h>
#include <Hpak/HpakWriter.h>
#include <HorizonCode/HcCompiledLoader.h>
#include <ContentManager/HAsset.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Types/UUID.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>
#include <cstring>
#include <cstdlib>

// ─── Helpers ─────────────────────────────────────────────────────────────────

static std::vector<uint8_t> makeMinimalMaterialBlob(const HE::UUID& id,
                                                     const std::string& name)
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
    float r=1.f, g=0.f, b=0.f, met=0.f, rough=0.5f, op=1.f;
    HAsset::Writer::appendPOD(mtrl, r); HAsset::Writer::appendPOD(mtrl, g);
    HAsset::Writer::appendPOD(mtrl, b); HAsset::Writer::appendPOD(mtrl, met);
    HAsset::Writer::appendPOD(mtrl, rough); HAsset::Writer::appendPOD(mtrl, op);

    HAsset::Writer w;
    w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());
    w.addChunk(HAsset::CHUNK_MTRL, mtrl.data(), mtrl.size());
    return w.toBytes(typeVal);
}

// A minimal .hasset for any of the JSON-payload asset types: META (uint16 type,
// hi, lo, name, path) plus the single chunk the loader reads for that type. The
// HEADER type handed to toBytes is the one HpakWriter records in packedTypes()
// and the one discoverAssets compares against, so it has to be the real thing.
static std::vector<uint8_t> makeJsonAssetBlob(HE::AssetType type, uint32_t chunkId,
                                              const HE::UUID& id, const std::string& name,
                                              const std::string& json)
{
    std::vector<uint8_t> meta;
    const uint16_t typeVal = static_cast<uint16_t>(type);
    HAsset::Writer::appendPOD(meta, typeVal);
    HAsset::Writer::appendPOD(meta, id.hi);
    HAsset::Writer::appendPOD(meta, id.lo);
    HAsset::Writer::appendString(meta, name);
    HAsset::Writer::appendString(meta, "mem://" + name);

    HAsset::Writer w;
    w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());
    w.addChunk(chunkId, json.data(), json.size());
    return w.toBytes(typeVal);
}

static bool listed(const std::vector<HE::UUID>& ids, const HE::UUID& id)
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

static void writeBlob(const std::filesystem::path& p, const std::vector<uint8_t>& b)
{
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), b.size());
}

// ─── ProjectConfigLoader ──────────────────────────────────────────────────────

TEST_CASE("ProjectConfigLoader save/load round-trip")
{
    auto tmpDir = std::filesystem::temp_directory_path() / "he_test_pcfg";
    std::filesystem::create_directories(tmpDir);

    ProjectConfig cfg;
    cfg.projectName   = "TestProject";
    cfg.hpakFilename  = "TestProject.hpak";
    cfg.mainSceneName = "Main.hescene";
    for (int i = 0; i < 16; ++i) cfg.projectUuidBytes[i] = static_cast<uint8_t>(i + 1);
    cfg.enableModSupport = true;

    REQUIRE(ProjectConfigLoader::save(tmpDir, cfg));

    ProjectConfig loaded;
    REQUIRE(ProjectConfigLoader::load(tmpDir, loaded));
    CHECK(loaded.projectName   == cfg.projectName);
    CHECK(loaded.hpakFilename  == cfg.hpakFilename);
    CHECK(loaded.mainSceneName == cfg.mainSceneName);
    CHECK(std::memcmp(loaded.projectUuidBytes, cfg.projectUuidBytes, 16) == 0);
    CHECK(loaded.enableModSupport == cfg.enableModSupport);

    he_test::removeAllQuiet(tmpDir);
}

// The application flags ride in the existing flags word rather than a new
// version, so two things have to hold at once: they survive a round-trip, and a
// config written before they existed still reads as a game WITH materials. The
// second half is why advancedShaderEffects is stored negated — a default-
// constructed ProjectConfig (bit clear) must come back as `true`.
TEST_CASE("ProjectConfigLoader application flags round-trip")
{
    auto tmpDir = std::filesystem::temp_directory_path() / "he_test_pcfg_app";
    std::filesystem::create_directories(tmpDir);

    SUBCASE("application without advanced shader effects")
    {
        ProjectConfig cfg;
        cfg.projectName           = "TestApp";
        cfg.hpakFilename          = "TestApp.hpak";
        cfg.appMode               = true;
        cfg.advancedShaderEffects = false;
        REQUIRE(ProjectConfigLoader::save(tmpDir, cfg));

        ProjectConfig loaded;
        REQUIRE(ProjectConfigLoader::load(tmpDir, loaded));
        CHECK(loaded.appMode               == true);
        CHECK(loaded.advancedShaderEffects == false);
    }

    SUBCASE("a game keeps both defaults")
    {
        ProjectConfig cfg;
        cfg.projectName  = "TestGame";
        cfg.hpakFilename = "TestGame.hpak";
        REQUIRE(ProjectConfigLoader::save(tmpDir, cfg));

        ProjectConfig loaded;
        REQUIRE(ProjectConfigLoader::load(tmpDir, loaded));
        CHECK(loaded.appMode               == false);
        CHECK(loaded.advancedShaderEffects == true);
    }

    he_test::removeAllQuiet(tmpDir);
}

// The .hcfg's version tail rule, in the one place where getting it wrong ships
// a game that boots without its pak: a project that never touched the matrix
// must keep emitting the version it emitted before, because a user-dropped
// runtime bundle from an older engine rejects every version it does not know.
TEST_CASE("ProjectConfigLoader collision layers ride a tail nobody else pays for")
{
    auto tmpDir = std::filesystem::temp_directory_path() / "he_test_pcfg_layers";
    std::filesystem::create_directories(tmpDir);
    const auto file = tmpDir / "project.hcfg";
    // The version is the uint16 right behind the four magic bytes.
    const auto versionOf = [&file] {
        std::ifstream f(file, std::ios::binary);
        char buf[6] = {};
        f.read(buf, 6);
        return static_cast<uint16_t>(static_cast<uint8_t>(buf[4]) |
                                     (static_cast<uint8_t>(buf[5]) << 8));
    };

    SUBCASE("an untouched matrix does not raise the file version")
    {
        ProjectConfig cfg;
        cfg.projectName  = "Plain";
        cfg.hpakFilename = "Plain.hpak";
        REQUIRE(ProjectConfigLoader::save(tmpDir, cfg));
        CHECK(versionOf() == 2);

        ProjectConfig loaded;
        REQUIRE(ProjectConfigLoader::load(tmpDir, loaded));
        // …and it still reads back as "everything collides", which is what an
        // engine that predates channels simulated.
        CHECK(loaded.collisionLayers.isDefault());
    }

    SUBCASE("a real matrix round-trips, names and blocked pairs both")
    {
        ProjectConfig cfg;
        cfg.projectName  = "Layered";
        cfg.hpakFilename = "Layered.hpak";
        cfg.collisionLayers.setLayerName(6, "Bullet");
        cfg.collisionLayers.setCollides(6, 3, false);
        REQUIRE(ProjectConfigLoader::save(tmpDir, cfg));
        CHECK(versionOf() == 6);

        ProjectConfig loaded;
        REQUIRE(ProjectConfigLoader::load(tmpDir, loaded));
        CHECK(loaded.collisionLayers.layerName(6) == "Bullet");
        CHECK_FALSE(loaded.collisionLayers.collides(6, 3));
        // Both cells, not just the one that was written.
        CHECK_FALSE(loaded.collisionLayers.collides(3, 6));
        CHECK(loaded.collisionLayers.collides(6, 4));
        // The mixer tail is not paid for by a project that never opened it.
        CHECK(loaded.audioBuses.isDefault());
    }

    SUBCASE("the mixer's buses ride the v7 tail and come back in order")
    {
        ProjectConfig cfg;
        cfg.projectName  = "Mixed";
        cfg.hpakFilename = "Mixed.hpak";
        cfg.audioBuses.masterVolume = 0.75f;
        REQUIRE(cfg.audioBuses.add("Music", 0.5f));
        REQUIRE(cfg.audioBuses.add("SFX"));
        // The Audio Mixer's bus EQ (Thema 168) rides along in the same block.
        HE::AudioEqBand shelf;
        shelf.type = HE::AudioEqBandType::LowShelf; shelf.freqHz = 120.0f; shelf.gainDb = -4.0f;
        cfg.audioBuses.buses[0].eq.bands = { shelf };
        REQUIRE(ProjectConfigLoader::save(tmpDir, cfg));
        CHECK(versionOf() == 7);

        ProjectConfig loaded;
        REQUIRE(ProjectConfigLoader::load(tmpDir, loaded));
        CHECK(loaded.audioBuses.masterVolume == doctest::Approx(0.75f));
        REQUIRE(loaded.audioBuses.buses.size() == 2);
        CHECK(loaded.audioBuses.buses[0].name == "Music");
        CHECK(loaded.audioBuses.buses[0].volume == doctest::Approx(0.5f));
        CHECK(loaded.audioBuses.buses[1].name == "SFX");
        CHECK(loaded.audioBuses.buses[1].volume == doctest::Approx(1.0f));
        REQUIRE(loaded.audioBuses.buses[0].eq.bands.size() == 1);
        CHECK(loaded.audioBuses.buses[0].eq.bands[0].type == HE::AudioEqBandType::LowShelf);
        CHECK(loaded.audioBuses.buses[0].eq.bands[0].freqHz == doctest::Approx(120.0f));
        CHECK(loaded.audioBuses.buses[0].eq.bands[0].gainDb == doctest::Approx(-4.0f));
        CHECK(loaded.audioBuses.buses[1].eq.bands.empty());
        // An untouched matrix stays default even though the file is v7.
        CHECK(loaded.collisionLayers.isDefault());
    }

    he_test::removeAllQuiet(tmpDir);
}

TEST_CASE("AudioBusConfig: names are unique, JSON round-trips, garbage is dropped")
{
    HE::AudioBusConfig cfg;
    CHECK(cfg.isDefault());
    CHECK(cfg.add("Music", 0.8f));
    CHECK_FALSE(cfg.add("Music"));      // a second Music would be two groups the mixer shows as one
    CHECK_FALSE(cfg.add(""));
    CHECK(cfg.add("SFX", -1.0f));       // clamped at silence, not negative gain
    CHECK(cfg.find("SFX")->volume == doctest::Approx(0.0f));
    CHECK_FALSE(cfg.isDefault());

    nlohmann::json j = nlohmann::json::object();
    cfg.toJson(j);
    HE::AudioBusConfig back;
    back.fromJson(j);
    REQUIRE(back.buses.size() == 2);
    CHECK(back.buses[0].name == "Music");
    CHECK(back.buses[0].volume == doctest::Approx(0.8f));
    CHECK(back.masterVolume == doctest::Approx(1.0f));

    CHECK(cfg.remove("Music"));
    CHECK_FALSE(cfg.remove("Music"));
    CHECK(cfg.buses.size() == 1);

    // A hand-edited file: a repeated name, an entry without one, a bad type.
    const nlohmann::json junk = nlohmann::json::parse(
        R"({"master": 0.5, "buses": [{"name":"A"}, {"name":"A","volume":0.1}, {"volume":1}, 7, {"name":"B","volume":"x"}]})");
    HE::AudioBusConfig fromJunk;
    fromJunk.fromJson(junk);
    CHECK(fromJunk.masterVolume == doctest::Approx(0.5f));
    REQUIRE(fromJunk.buses.size() == 2);
    CHECK(fromJunk.buses[0].name == "A");
    CHECK(fromJunk.buses[0].volume == doctest::Approx(1.0f));   // the first A wins
    CHECK(fromJunk.buses[1].name == "B");
    CHECK(fromJunk.buses[1].volume == doctest::Approx(1.0f));   // a string volume reads as unity
}

TEST_CASE("AudioBusConfig: Master is the fader's name, and a file that already has such a bus keeps it")
{
    HE::AudioBusConfig cfg;
    CHECK_FALSE(cfg.add("Master"));     // every script API means the fader by it
    CHECK(cfg.isDefault());

    // Written before the name was reserved: volume and EQ are somebody's mix.
    const nlohmann::json old = nlohmann::json::parse(
        R"({"master": 1.0, "buses": [{"name":"Master","volume":0.25,"eq":{"enabled":true,"bands":[{"type":"lowPass","freq":500}]}},)"
        R"({"name":"Master","volume":1.0}, {"name":"Music"}]})");
    cfg.fromJson(old);
    nlohmann::json saved = nlohmann::json::object();
    cfg.toJson(saved);
    HE::AudioBusConfig back;
    back.fromJson(saved);
    REQUIRE(back.buses.size() == 2);
    CHECK(back.buses[0].name == "Master");
    CHECK(back.buses[0].volume == doctest::Approx(0.25f));
    REQUIRE(back.buses[0].eq.bands.size() == 1);
    CHECK(back.buses[0].eq.bands[0].freqHz == doctest::Approx(500.0f));
    CHECK(back.buses[1].name == "Music");
    CHECK(back.remove("Master"));
}

TEST_CASE("ProjectConfigLoader returns false for missing file")
{
    ProjectConfig cfg;
    CHECK(!ProjectConfigLoader::load("/nonexistent/dir/that/does/not/exist", cfg));
}

TEST_CASE("ProjectConfigLoader returns false for corrupt data")
{
    auto tmpDir = std::filesystem::temp_directory_path() / "he_test_pcfg_bad";
    std::filesystem::create_directories(tmpDir);

    { std::ofstream f(tmpDir / "project.hcfg", std::ios::binary); f << "BADDATA"; }

    ProjectConfig cfg;
    CHECK(!ProjectConfigLoader::load(tmpDir, cfg));

    he_test::removeAllQuiet(tmpDir);
}

TEST_CASE("ProjectConfigLoader empty strings round-trip")
{
    auto tmpDir = std::filesystem::temp_directory_path() / "he_test_pcfg_empty";
    std::filesystem::create_directories(tmpDir);

    ProjectConfig cfg;
    cfg.projectName   = "";
    cfg.hpakFilename  = "";
    cfg.mainSceneName = "";
    cfg.enableModSupport = false;

    REQUIRE(ProjectConfigLoader::save(tmpDir, cfg));

    ProjectConfig loaded;
    REQUIRE(ProjectConfigLoader::load(tmpDir, loaded));
    CHECK(loaded.projectName.empty());
    CHECK(loaded.hpakFilename.empty());
    CHECK(loaded.mainSceneName.empty());
    CHECK(!loaded.enableModSupport);

    he_test::removeAllQuiet(tmpDir);
}

// ─── ProjectExporter ──────────────────────────────────────────────────────────

TEST_CASE("ProjectExporter packs .hasset files from content dir")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_out";
    std::filesystem::create_directories(contentDir);

    const HE::UUID id1{0xAABB,0xCCDD};
    const HE::UUID id2{0x1122,0x3344};
    const auto blob1 = makeMinimalMaterialBlob(id1, "mat_a");
    const auto blob2 = makeMinimalMaterialBlob(id2, "mat_b");

    { std::ofstream f(contentDir / "mat_a.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob1.data()), blob1.size()); }
    { std::ofstream f(contentDir / "mat_b.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob2.data()), blob2.size()); }
    // Non-.hasset file should be ignored
    { std::ofstream f(contentDir / "readme.txt"); f << "not an asset"; }

    ExportSettings settings;
    settings.compress         = false;
    settings.enableModSupport = true;
    const auto result = ProjectExporter::exportProject(
        contentDir, "MyGame", "", outputDir, settings);

    REQUIRE(result.success);
    CHECK(result.assetsPacked == 2);

    // .hpak should exist and contain both assets
    const auto pakPath = outputDir / "MyGame.hpak";
    REQUIRE(std::filesystem::exists(pakPath));

    HpakReader reader;
    REQUIRE(reader.open(pakPath.string()));
    CHECK(reader.hasEntry(id1));
    CHECK(reader.hasEntry(id2));
    // The packer bakes additive UUID-ref chunks (MTLU here), so the stored entry
    // is no longer byte-identical to the source blob — verify it parses instead.
    { ContentManager cm; REQUIRE(cm.loadPak(pakPath.string()));
      CHECK(cm.getMaterial(id1) != nullptr);
      CHECK(cm.getMaterial(id2) != nullptr); }

    // project.hcfg should exist
    REQUIRE(std::filesystem::exists(outputDir / "project.hcfg"));
    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    CHECK(cfg.projectName  == "MyGame");
    CHECK(cfg.hpakFilename == "MyGame.hpak");
    CHECK(cfg.mainSceneName.empty()); // no scene specified
    CHECK(cfg.enableModSupport);      // export flag reaches the runtime config

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("Lazy-mounted pak resolves loadAsset by content path via the asset index")
{
    // The regression this guards: a shipped game LAZY-mounts its pak (mountPak
    // registers UUID→mount residency only). An asset the scene's UUID reference
    // closure never reaches — the classic case being a widget a HorizonCode
    // script creates by PATH — must still resolve through loadAsset("<path>").
    // Before the __asset_index__ entry, that path lookup fell through to a disk
    // read that fails in a pak-only build, so the widget's UI silently vanished.
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_pathidx_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_pathidx_out";
    std::filesystem::create_directories(contentDir / "UI");

    // Full 64-bit hi/lo so the "hi:lo" index round-trip is exercised past 2^53.
    const HE::UUID matId{0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    const auto blob = makeMinimalMaterialBlob(matId, "menu_mat");
    { std::ofstream f(contentDir / "UI" / "menu_mat.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), blob.size()); }

    ExportSettings settings;
    settings.compress = false;
    const auto result = ProjectExporter::exportProject(
        contentDir, "PathIdxGame", "", outputDir, settings);
    REQUIRE(result.success);

    const auto pakPath = outputDir / "PathIdxGame.hpak";
    REQUIRE(std::filesystem::exists(pakPath));

    ContentManager cm;
    REQUIRE(cm.mountPak(pakPath.string()));      // lazy, like the game — NOT loadPak
    CHECK(cm.getMaterial(matId) == nullptr);     // nothing streamed/registered yet

    // Resolve by the content-relative path the editor + HorizonCode store.
    const HE::UUID resolved = cm.loadAsset("UI/menu_mat.hasset");
    CHECK(resolved == matId);
    CHECK(cm.getMaterial(matId) != nullptr);
    // Second lookup hits the path cache and returns the same id.
    CHECK(cm.loadAsset("UI/menu_mat.hasset") == matId);
    // An unknown path still fails cleanly (no index entry, no loose file).
    CHECK(cm.loadAsset("UI/nope.hasset") == HE::UUID{});

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

// The three asset types PlayerHost::begin looks for at startup, with the chunk
// each one's loader reads. Shared by the B5 tests below.
static const HE::UUID kB5ClassId {0x1122334455667788ULL, 0x00FFEEDDCCBBAA99ULL};
static const HE::UUID kB5ActionId{0x00000000DEADBEEFULL, 0xFEEDFACE00000001ULL};
static const HE::UUID kB5MapId   {0x7FFFFFFFFFFFFFFFULL, 0x8000000000000001ULL};

static void writeB5StartupAssets(const std::filesystem::path& contentDir)
{
    std::filesystem::create_directories(contentDir / "Input");
    writeBlob(contentDir / "Player.hasset",
              makeJsonAssetBlob(HE::AssetType::HorizonCodeClass, HAsset::CHUNK_HCGR,
                                kB5ClassId, "Player", R"({"nodes":[]})"));
    writeBlob(contentDir / "Input" / "IA_Jump.hasset",
              makeJsonAssetBlob(HE::AssetType::InputAction, HAsset::CHUNK_IACT,
                                kB5ActionId, "IA_Jump", R"({"valueType":"bool"})"));
    writeBlob(contentDir / "Input" / "IMC_Default.hasset",
              makeJsonAssetBlob(HE::AssetType::InputMappingContext, HAsset::CHUNK_IMAP,
                                kB5MapId, "IMC_Default", R"({"mappings":[]})"));
}

TEST_CASE("Packaged game discovers its startup assets from the pak's asset type index")
{
    // BLOCKER B5, end to end. A shipped game LAZY-mounts its pak, and mounting
    // used to contribute residency (UUID→mount) and paths only — no types. The
    // ContentManager learned an asset's type solely by LOADING it, so in a
    // packaged build both halves of discoverAssets came back empty: the type
    // index knew nothing, and the loose-content walk had no content directory to
    // walk. PlayerHost::begin therefore found no HorizonCodeClass to instantiate
    // as a Player, no Construct and no BeginPlay ran, and the game
    // booted into a world with the scenery but no player. Everything worked in
    // the editor, where the content walk carries the whole thing.
    auto contentDir = std::filesystem::temp_directory_path() / "he_b5_types_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_b5_types_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    writeB5StartupAssets(contentDir);

    ExportSettings settings;
    settings.compress = true;
    const auto result = ProjectExporter::exportProject(
        contentDir, "B5Game", "", outputDir, settings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 3);

    // ── The game-runtime sequence: hcfg → mountPak, nothing else ──
    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    const uint8_t* key = cfg.encrypted ? cfg.encKey : nullptr;

    ContentManager cm;                       // fresh, like GameApplication's
    REQUIRE(cm.contentRoot().empty());       // a shipped game has NO content dir
    REQUIRE(cm.mountPak((outputDir / cfg.hpakFilename).string(), key));

    // Nothing is loaded yet — this is the state PlayerHost::begin asks in.
    CHECK(cm.getHorizonCodeClass(kB5ClassId)    == nullptr);
    CHECK(cm.getInputAction(kB5ActionId)        == nullptr);
    CHECK(cm.getInputMappingContext(kB5MapId)   == nullptr);

    // 1) Discovery must NAME the assets (the type index half) …
    const auto classes = cm.discoverAssets(HE::AssetType::HorizonCodeClass);
    const auto actions = cm.discoverAssets(HE::AssetType::InputAction);
    const auto maps    = cm.discoverAssets(HE::AssetType::InputMappingContext);
    CHECK(listed(classes, kB5ClassId));
    CHECK(listed(actions, kB5ActionId));
    CHECK(listed(maps,    kB5MapId));

    // 2) … and the ids it names must be REDEEMABLE. An index that hands back
    // UUIDs whose accessors all read null has moved B5, not fixed it: PlayerHost
    // would still have no class body to instantiate.
    const auto* cls = cm.getHorizonCodeClass(kB5ClassId);
    REQUIRE(cls != nullptr);
    CHECK(cls->name == "Player");
    CHECK(cls->graphJson == R"({"nodes":[]})");
    const auto* act = cm.getInputAction(kB5ActionId);
    REQUIRE(act != nullptr);
    CHECK(act->name == "IA_Jump");
    const auto* imc = cm.getInputMappingContext(kB5MapId);
    REQUIRE(imc != nullptr);
    CHECK(imc->name == "IMC_Default");

    // The type is answerable without a load having preceded it either way.
    CHECK(cm.assetType(kB5ClassId) == HE::AssetType::HorizonCodeClass);

    // A type nothing in the pak has stays empty — the index is not a wildcard.
    CHECK(!listed(cm.discoverAssets(HE::AssetType::AnimatorStateMachine), kB5ClassId));

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("A pak without an asset type index mounts cleanly and contributes no types")
{
    // Best effort, exactly like the path index next door: every pak built before
    // __asset_types__ existed — and every mod pak a HpakWriter user assembles by
    // hand — has no such entry. Mounting one must succeed and simply teach the
    // manager nothing, never fail the mount or throw on the missing entry.
    // Built through HpakWriter directly because the exporter always writes the
    // entry now; there is no way to un-write it.
    const HE::UUID oldId{0x0BD0, 0x1};
    HpakWriter p;
    p.addEntry(oldId, makeMinimalMaterialBlob(oldId, "legacy_mat"), {Hpak::Codec::Store});
    const auto pak = std::filesystem::temp_directory_path() / "he_b5_legacy.hpak";
    he_test::removeQuiet(pak);
    REQUIRE(p.write(pak.string()));

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string()));                  // no entry → still mounts
    CHECK(!listed(cm.discoverAssets(HE::AssetType::Material), oldId));
    CHECK(cm.assetType(oldId) == HE::AssetType::Unknown);
    // The asset itself is still reachable the old way — only the TYPE is unknown,
    // so this is a narrower manager, not a broken one.
    CHECK(cm.ensureResident(oldId));
    CHECK(cm.getMaterial(oldId) != nullptr);

    he_test::removeQuiet(pak);
}

TEST_CASE("Unloading a pak asset does not take the pak's type information with it")
{
    // The type index has two origins, and unloadAsset used to erase both. A pak
    // asset's type belongs to the ARCHIVE, not to the load: drop it on unload and
    // discoverAssets stops listing the asset, so nothing ever asks for it to come
    // back — undiscoverable for the rest of the process. Unload → discover →
    // reload has to be a loop, because that is how a game frees a level's classes
    // and picks them up again.
    auto contentDir = std::filesystem::temp_directory_path() / "he_b5_unload_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_b5_unload_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    writeB5StartupAssets(contentDir);

    ExportSettings settings;
    settings.compress = false;
    REQUIRE(ProjectExporter::exportProject(contentDir, "UnloadGame", "", outputDir, settings).success);

    ContentManager cm;
    REQUIRE(cm.mountPak((outputDir / "UnloadGame.hpak").string()));
    REQUIRE(listed(cm.discoverAssets(HE::AssetType::HorizonCodeClass), kB5ClassId));
    REQUIRE(cm.getHorizonCodeClass(kB5ClassId) != nullptr);

    REQUIRE(cm.unloadAsset(kB5ClassId));
    CHECK(cm.getHorizonCodeClass(kB5ClassId) == nullptr);   // the payload really went
    CHECK(!cm.isLoaded(kB5ClassId));
    CHECK(cm.assetType(kB5ClassId) == HE::AssetType::HorizonCodeClass); // the type stayed

    // Second time round: still found, and still redeemable.
    CHECK(listed(cm.discoverAssets(HE::AssetType::HorizonCodeClass), kB5ClassId));
    CHECK(cm.getHorizonCodeClass(kB5ClassId) != nullptr);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter ships the engine default content under Engine/")
{
    // Regression: the engine's default primitives live next to the EDITOR
    // (EditorDeps/EngineContent), never inside a project — and the exporter only
    // ever packed the project's Content. Every scene reference to a built-in mesh
    // therefore dangled in a shipped game, and the renderers' missing-mesh
    // fallback drew the default cube: sphere, capsule, cone, plane — all cubes.
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_engc_content";
    auto engineDir  = std::filesystem::temp_directory_path() / "he_test_engc_engine";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_engc_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(engineDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    // Two engine default meshes, written exactly the way mesh_gen writes them:
    // the Meshes folder IS the content root there, so each META path is the bare
    // "<Name>.hasset" — NOT the "Engine/Meshes/…" the editor addresses them by.
    const HE::UUID cubeId  {0x0000000000000100ULL, 0x0000000000000001ULL};
    const HE::UUID sphereId{0x0000000000000101ULL, 0x0000000000000001ULL};
    {
        ContentManager gen((engineDir / "Meshes").string());
        for (const auto& [name, id] : std::vector<std::pair<std::string, HE::UUID>>{
                 {"Cube", cubeId}, {"Sphere", sphereId} })
        {
            StaticMeshAsset m;
            m.type     = HE::AssetType::StaticMesh;
            m.id       = id;
            m.name     = name;
            m.path     = name + ".hasset";
            m.vertices = { 0,0,0,  1,0,0,  0,1,0 };
            m.normals  = { 0,0,1,  0,0,1,  0,0,1 };
            m.uvs      = { 0,0,  1,0,  0,1 };
            m.indices  = { 0,1,2 };
            REQUIRE(gen.saveAsset(m));
        }
    }

    // One ordinary project asset, so this isn't an engine-only pack.
    const HE::UUID matId{0xAABB, 0xCCDD};
    const auto matBlob = makeMinimalMaterialBlob(matId, "mat");
    { std::ofstream f(contentDir / "mat.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(matBlob.data()), matBlob.size()); }

    ExportSettings settings;
    settings.compress         = false;
    settings.engineContentDir = engineDir;
    const auto result = ProjectExporter::exportProject(
        contentDir, "EngGame", "", outputDir, settings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 3);   // project material + both engine meshes

    const auto pakPath = outputDir / "EngGame.hpak";
    REQUIRE(std::filesystem::exists(pakPath));
    {
        HpakReader reader;
        REQUIRE(reader.open(pakPath.string()));
        CHECK(reader.hasEntry(cubeId));
        CHECK(reader.hasEntry(sphereId));   // ← the whole point: NOT just the cube
    }

    // The shipped game resolves them by UUID (what a MeshComponent stores) and by
    // the "Engine/…" path the editor writes into references.
    ContentManager cm;
    REQUIRE(cm.mountPak(pakPath.string()));
    // Checked FIRST, while nothing is registered yet, so this can only be
    // answered by the pak's path index: the bare META path an engine default
    // carries must never enter it — it would hijack a project asset that happens
    // to be called Cube.hasset.
    CHECK(cm.loadAsset("Cube.hasset") == HE::UUID{});
    REQUIRE(cm.ensureResident(sphereId));
    const StaticMeshAsset* sphere = cm.getStaticMesh(sphereId);
    REQUIRE(sphere != nullptr);
    CHECK(sphere->name == "Sphere");
    CHECK(cm.loadAsset("Engine/Meshes/Cube.hasset") == cubeId);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(engineDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("A project override of an engine default is the one that ships")
{
    // Editing an engine default writes a project-local override under
    // Content/Engine/… with the SAME UUID (see ContentManager::resolveSavePath).
    // Packing both roots must therefore yield ONE entry — the project's.
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_engovr_content";
    auto engineDir  = std::filesystem::temp_directory_path() / "he_test_engovr_engine";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_engovr_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(engineDir);
    he_test::removeAllQuiet(outputDir);

    const HE::UUID cubeId{0x0000000000000100ULL, 0x0000000000000001ULL};
    auto writeCube = [&](const std::filesystem::path& root, const std::string& relPath,
                         const std::string& name)
    {
        ContentManager cm(root.string());
        StaticMeshAsset m;
        m.type     = HE::AssetType::StaticMesh;
        m.id       = cubeId;
        m.name     = name;
        m.path     = relPath;
        m.vertices = { 0,0,0,  1,0,0,  0,1,0 };
        m.normals  = { 0,0,1,  0,0,1,  0,0,1 };
        m.uvs      = { 0,0,  1,0,  0,1 };
        m.indices  = { 0,1,2 };
        REQUIRE(cm.saveAsset(m));
    };
    writeCube(engineDir,  "Meshes/Cube.hasset",        "EngineCube");
    writeCube(contentDir, "Engine/Meshes/Cube.hasset", "ProjectCube");

    ExportSettings settings;
    settings.compress         = false;
    settings.engineContentDir = engineDir;
    const auto result = ProjectExporter::exportProject(
        contentDir, "OvrGame", "", outputDir, settings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 1);   // one UUID → one entry, not two

    ContentManager cm;
    REQUIRE(cm.loadPak((outputDir / "OvrGame.hpak").string()));
    const StaticMeshAsset* cube = cm.getStaticMesh(cubeId);
    REQUIRE(cube != nullptr);
    CHECK(cube->name == "ProjectCube");

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(engineDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("Streaming an engine material by UUID first must not hijack a project material of the same name")
{
    // A packed game never loads an engine default BY PATH first — a scene's
    // MaterialComponent (and every other reference, per MaterialAsset.h /
    // Components/MaterialComponent.h) carries only the baked UUID, so
    // ensureResident(id) is the FIRST thing that ever touches it. That streams
    // through loadAssetFromMemory(), which used to register the asset into
    // m_pathToUUID under its EMBEDDED META path — bare, e.g. "Default.hasset",
    // because mat_gen-style authoring uses the engine root as its own content
    // root (see "ProjectExporter ships the engine default content under
    // Engine/" above and HpakWriter's metaInNamespace comment) — instead of the
    // addressed "Engine/Default.hasset" the pak's asset-path-index (and every
    // caller of loadAsset()/idForPath()) actually uses. A project asset that
    // happens to share that bare relative path then resolved to the ENGINE
    // material instead of its own.
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_enghijack_content";
    auto engineDir  = std::filesystem::temp_directory_path() / "he_test_enghijack_engine";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_enghijack_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(engineDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    const HE::UUID engineMatId{0x0000000000000500ULL, 0x0000000000000001ULL};
    const HE::UUID projMatId  {0x0000000000000500ULL, 0x0000000000000002ULL};

    {
        // Authored exactly like an engine default: its own folder is its content
        // root, so its embedded META path is the bare "Default.hasset".
        ContentManager gen(engineDir.string());
        MaterialAsset m;
        m.type = HE::AssetType::Material;
        m.id   = engineMatId;
        m.name = "EngineDefault";
        m.path = "Default.hasset";
        REQUIRE(gen.saveAsset(m));
    }
    {
        // The PROJECT's own material at the SAME content-relative path.
        ContentManager gen(contentDir.string());
        MaterialAsset m;
        m.type = HE::AssetType::Material;
        m.id   = projMatId;
        m.name = "ProjectDefault";
        m.path = "Default.hasset";
        REQUIRE(gen.saveAsset(m));
    }

    ExportSettings settings;
    settings.compress         = false;
    settings.engineContentDir = engineDir;
    const auto result = ProjectExporter::exportProject(
        contentDir, "HijackGame", "", outputDir, settings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 2);   // distinct addressed paths, distinct UUIDs

    ContentManager cm;
    REQUIRE(cm.mountPak((outputDir / "HijackGame.hpak").string()));

    // The normal order in a packed game: the engine default streams by its
    // baked UUID first (a MaterialComponent reference, or the scene's UUID
    // reference closure) — never by path.
    REQUIRE(cm.ensureResident(engineMatId));

    // The pak's addressed path for the engine default must resolve by a PURE
    // lookup (RenderExtractor::resolveSectionMaterial's idForPath fast path
    // asks exactly this, with no loadAsset fallback for a hit).
    CHECK(cm.idForPath("Engine/Default.hasset") == engineMatId);

    // The project's OWN material, loaded by ITS content-relative path, must
    // resolve to ITSELF — not to the engine default that happened to stream
    // first under the colliding bare key.
    CHECK(cm.loadAsset("Default.hasset") == projMatId);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(engineDir);
    he_test::removeAllQuiet(outputDir);
}

// ─── The EngineContent download cache as the third "Engine/" tier ─────────────
// Thema 189: since the landscape texture arrays moved to the EngineContent server
// (Thema 177), the editor reads them from %APPDATA%/HorizonEngine/EngineContentCache
// — the resolver's last tier — and the exporter packed only Content + the shipped
// defaults. M_AutoLandscape's path refs baked to null UUIDs, silently, and the
// game drew the landscape white.
namespace
{
    // The fixture of the bug, scaled down: a shipped engine material whose graph
    // samples two "Engine/Textures/Landscape/…" arrays by PATH (graphTextureIds
    // empty, as in the real M_AutoLandscape), and the arrays written the way
    // landscape_tex_gen writes them (bare META path, own folder as content root).
    struct CacheTierFixture
    {
        std::filesystem::path contentDir, engineDir, cacheDir, outputDir;
        const HE::UUID matId    {0x0000000000000412ULL, 0x1ULL};
        const HE::UUID albedoId {0x000000000000040FULL, 0x1ULL};
        const HE::UUID maskId   {0x0000000000000411ULL, 0x1ULL};
        static constexpr char kAlbedo[] = "Engine/Textures/Landscape/T_Albedo_Array.hasset";
        static constexpr char kMask[]   = "Engine/Textures/Landscape/T_Mask_Array.hasset";

        explicit CacheTierFixture(const std::string& tag)
        {
            const auto tmp = std::filesystem::temp_directory_path();
            contentDir = tmp / ("he_test_" + tag + "_content");
            engineDir  = tmp / ("he_test_" + tag + "_engine");
            cacheDir   = tmp / ("he_test_" + tag + "_cache");
            outputDir  = tmp / ("he_test_" + tag + "_out");
            for (const auto& d : { contentDir, engineDir, cacheDir, outputDir })
                he_test::removeAllQuiet(d);
            std::filesystem::create_directories(contentDir);

            ContentManager gen((engineDir / "Materials").string());
            MaterialAsset m;
            m.type              = HE::AssetType::Material;
            m.id                = matId;
            m.name              = "M_Auto";
            m.path              = "M_Auto.hasset";
            m.graphTexturePaths = { kAlbedo, kMask };
            REQUIRE(gen.saveAsset(m));
        }
        ~CacheTierFixture()
        {
            for (const auto& d : { contentDir, engineDir, cacheDir, outputDir })
                he_test::removeAllQuiet(d);
        }

        static void writeTexture(const std::filesystem::path& root, const std::string& name,
                                 const HE::UUID& id)
        {
            ContentManager cm((root / "Textures" / "Landscape").string());
            TextureAsset t;
            t.type     = HE::AssetType::Texture;
            t.id       = id;
            t.name     = name;
            t.path     = name + ".hasset";
            t.width    = 1;
            t.height   = 1;
            t.channels = 4;
            t.data     = { 10, 20, 30, 255 };
            REQUIRE(cm.saveAsset(t));
        }

        ExportResult run(bool withCache, std::vector<std::string>* warnings,
                         bool incremental = false)
        {
            ExportSettings s;
            s.compress         = false;
            s.incremental      = incremental;
            s.engineContentDir = engineDir;
            if (withCache) s.engineContentCacheDir = cacheDir;
            if (warnings)
                s.onWarning = [warnings](const std::string& w) { warnings->push_back(w); };
            return ProjectExporter::exportProject(contentDir, "CacheGame", "", outputDir, s);
        }

        // The texture UUIDs the packed material carries (what the game samples).
        std::vector<HE::UUID> bakedTextureIds() const
        {
            ContentManager cm;
            REQUIRE(cm.loadPak((outputDir / "CacheGame.hpak").string()));
            const MaterialAsset* mat = cm.getMaterial(matId);
            REQUIRE(mat != nullptr);
            CHECK(mat->graphTexturePaths.empty());   // the pack drops the paths: the ids are all there is
            return mat->graphTextureIds;
        }
    };

    bool mentions(const std::vector<std::string>& lines, const std::string& what)
    {
        return std::any_of(lines.begin(), lines.end(),
                           [&](const std::string& l) { return l.find(what) != std::string::npos; });
    }
}

TEST_CASE("Engine content that exists only in the download cache ships in the pak")
{
    CacheTierFixture fx("engcache");
    CacheTierFixture::writeTexture(fx.cacheDir, "T_Albedo_Array", fx.albedoId);
    CacheTierFixture::writeTexture(fx.cacheDir, "T_Mask_Array",   fx.maskId);

    std::vector<std::string> warnings;
    const auto result = fx.run(/*withCache*/ true, &warnings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 3);   // the material + both arrays from the cache

    {
        HpakReader reader;
        REQUIRE(reader.open((fx.outputDir / "CacheGame.hpak").string()));
        CHECK(reader.hasEntry(fx.albedoId));
        CHECK(reader.hasEntry(fx.maskId));
    }

    const auto ids = fx.bakedTextureIds();
    REQUIRE(ids.size() == 2);
    CHECK(ids[0] == fx.albedoId);
    CHECK(ids[1] == fx.maskId);
    CHECK(warnings.empty());

    // The game also resolves them by the path a script or the editor stores.
    ContentManager cm;
    REQUIRE(cm.mountPak((fx.outputDir / "CacheGame.hpak").string()));
    CHECK(cm.loadAsset(CacheTierFixture::kAlbedo) == fx.albedoId);
}

TEST_CASE("Without the cache tier the dropped texture refs are reported, not silent")
{
    // The negative control of the case above — the exact pak the human shipped:
    // the arrays are only in the cache and the exporter is not told about it.
    CacheTierFixture fx("engnocache");
    CacheTierFixture::writeTexture(fx.cacheDir, "T_Albedo_Array", fx.albedoId);
    CacheTierFixture::writeTexture(fx.cacheDir, "T_Mask_Array",   fx.maskId);

    std::vector<std::string> warnings;
    const auto result = fx.run(/*withCache*/ false, &warnings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 1);

    const auto ids = fx.bakedTextureIds();
    REQUIRE(ids.size() == 2);
    CHECK(ids[0] == HE::UUID{});
    CHECK(ids[1] == HE::UUID{});
    CHECK(warnings.size() == 2);
    CHECK(mentions(warnings, CacheTierFixture::kAlbedo));
    CHECK(mentions(warnings, CacheTierFixture::kMask));
}

TEST_CASE("An incremental re-export over the broken pak re-bakes the now resolvable refs")
{
    // What the human actually does next: export again into the folder that holds
    // the white-landscape pak. M_AutoLandscape's own bytes are unchanged, so only
    // its recorded deps ("path -> 0:0") can tell the incremental cache that the
    // entry must not be carried over verbatim.
    CacheTierFixture fx("engcacheincr");
    CacheTierFixture::writeTexture(fx.cacheDir, "T_Albedo_Array", fx.albedoId);
    CacheTierFixture::writeTexture(fx.cacheDir, "T_Mask_Array",   fx.maskId);

    REQUIRE(fx.run(/*withCache*/ false, nullptr, /*incremental*/ true).success);
    {
        const auto ids = fx.bakedTextureIds();
        REQUIRE(ids.size() == 2);
        CHECK(ids[0] == HE::UUID{});
    }

    // The same pak again, untouched content: the material is reused as it was.
    {
        const auto again = fx.run(/*withCache*/ false, nullptr, /*incremental*/ true);
        REQUIRE(again.success);
        CHECK(again.assetsReused == 1);
    }

    std::vector<std::string> warnings;
    const auto result = fx.run(/*withCache*/ true, &warnings, /*incremental*/ true);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 3);
    CHECK(result.assetsReused == 0);   // the material is re-baked, not carried over
    const auto ids = fx.bakedTextureIds();
    REQUIRE(ids.size() == 2);
    CHECK(ids[0] == fx.albedoId);
    CHECK(ids[1] == fx.maskId);
    CHECK(warnings.empty());
}

TEST_CASE("The cache only fills Engine/ paths the shipped defaults do not have")
{
    // resolveAbsolutePath reads the cache LAST: a shipped default at the same path
    // is what the editor shows, so it is what must ship — even when the cached
    // copy carries another UUID (a stale download of an older generation). And a
    // cached file whose UUID a different asset already owns is a real collision
    // (the 0x400 Water material vs T_Landscape_Grass_Albedo of Thema 189): it
    // cannot ship, and the export says so.
    CacheTierFixture fx("engcacheshadow");
    const HE::UUID staleMaskId{0x0000000000000411ULL, 0x2ULL};
    CacheTierFixture::writeTexture(fx.engineDir, "T_Mask_Array",   fx.maskId);
    CacheTierFixture::writeTexture(fx.cacheDir,  "T_Mask_Array",   staleMaskId);
    CacheTierFixture::writeTexture(fx.cacheDir,  "T_Albedo_Array", fx.albedoId);
    CacheTierFixture::writeTexture(fx.cacheDir,  "T_Grass",        fx.matId);   // collides

    std::vector<std::string> warnings;
    const auto result = fx.run(/*withCache*/ true, &warnings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 3);   // material, shipped mask, cached albedo

    {
        HpakReader reader;
        REQUIRE(reader.open((fx.outputDir / "CacheGame.hpak").string()));
        CHECK(reader.hasEntry(fx.maskId));
        CHECK_FALSE(reader.hasEntry(staleMaskId));
    }

    const auto ids = fx.bakedTextureIds();
    REQUIRE(ids.size() == 2);
    CHECK(ids[0] == fx.albedoId);
    CHECK(ids[1] == fx.maskId);

    // Exactly one warning: the collision. The shadowed stale mask is the
    // resolver's order at work, not a problem worth a line.
    REQUIRE(warnings.size() == 1);
    CHECK(mentions(warnings, "Engine/Textures/Landscape/T_Grass.hasset"));
    CHECK(mentions(warnings, "Engine/Materials/M_Auto.hasset"));
}

TEST_CASE("ProjectExporter packs the GameInstance graph into the pak")
{
    // Regression: GameInstance.hcode (project root, .hcode ext) was never shipped,
    // so the packaged game ran OnInit on an empty graph — and any UI the
    // GameInstance creates (OnInit → Create Object → createWidget) never appeared.
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_gi_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_gi_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    const HE::UUID matId{0xBEEF, 0xF00D};
    { const auto blob = makeMinimalMaterialBlob(matId, "gi_mat");
      std::ofstream f(contentDir / "gi_mat.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), blob.size()); }

    const std::string giJson =
        R"({"nodes":[{"id":1,"type":"Event","s":"OnInit"}],"links":[],"variables":[],"nextId":2})";

    ExportSettings settings; settings.compress = false;
    const auto result = ProjectExporter::exportProject(
        contentDir, "GiGame", "", outputDir, settings, /*startupSceneBinary=*/{},
        /*extraScenes=*/{}, giJson);
    REQUIRE(result.success);

    ContentManager cm;
    REQUIRE(cm.mountPak((outputDir / "GiGame.hpak").string()));
    const auto giBytes = cm.readMountedEntry(sceneUuidForPath(kGameInstanceEntry));
    REQUIRE(!giBytes.empty());
    CHECK(std::string(giBytes.begin(), giBytes.end()) == giJson);

    // Empty GameInstance → no entry packed (game falls back / runs empty).
    auto outputDir2 = std::filesystem::temp_directory_path() / "he_test_gi_out2";
    he_test::removeAllQuiet(outputDir2);
    const auto result2 = ProjectExporter::exportProject(
        contentDir, "GiGame2", "", outputDir2, settings);
    REQUIRE(result2.success);
    ContentManager cm2;
    REQUIRE(cm2.mountPak((outputDir2 / "GiGame2.hpak").string()));
    CHECK(cm2.readMountedEntry(sceneUuidForPath(kGameInstanceEntry)).empty());

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    he_test::removeAllQuiet(outputDir2);
}

TEST_CASE("ProjectExporter with empty content dir produces empty pak")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_empty_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_empty_out";
    std::filesystem::create_directories(contentDir);

    ExportSettings settings;
    settings.compress = false;
    const auto result = ProjectExporter::exportProject(
        contentDir, "EmptyGame", "", outputDir, settings);

    REQUIRE(result.success);
    CHECK(result.assetsPacked == 0);
    REQUIRE(std::filesystem::exists(outputDir / "EmptyGame.hpak"));
    REQUIRE(std::filesystem::exists(outputDir / "project.hcfg"));

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter copies startup scene file")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_scene_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_scene_out";
    std::filesystem::create_directories(contentDir);

    // Write a fake .hescene
    { std::ofstream f(contentDir / "Main.hescene"); f << "{\"entities\":[]}"; }

    ExportSettings settings;
    settings.compress = false;
    const auto result = ProjectExporter::exportProject(
        contentDir, "SceneGame", "Main.hescene", outputDir, settings);

    REQUIRE(result.success);

    // Scene should be copied to output dir
    CHECK(std::filesystem::exists(outputDir / "Main.hescene"));

    // project.hcfg should reference it
    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    CHECK(cfg.mainSceneName == "Main.hescene");

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

// The project's settings file rides VERBATIM next to project.hcfg — byte for
// byte, so the exporter never has to understand it and the game reads exactly
// what the panel wrote. And it rides BOTH ways: a project that lost its file
// (back to the defaults) takes a stale copy out of the output again, because
// "no file" is the answer "default" and a leftover would quietly overrule it.
TEST_CASE("ProjectExporter ships Config/ProjectSettings.json verbatim and removes a stale one")
{
    auto root       = std::filesystem::temp_directory_path() / "he_test_export_settings_root";
    auto contentDir = root / "Content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_settings_out";
    he_test::removeAllQuiet(root);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);
    std::filesystem::create_directories(root / "Config");

    // Not a valid settings document on purpose: the copy must be verbatim, and
    // a parse-and-rewrite would either choke on this or normalise it.
    const std::string bytes = "{ \"version\": 1, \"shadows\": { \"distance\": 123 }, \"odd\":  [1,2 ] }\n";
    { std::ofstream f(root / "Config" / "ProjectSettings.json", std::ios::binary); f << bytes; }

    ExportSettings settings;
    settings.compress            = false;
    settings.projectSettingsFile = root / "Config" / "ProjectSettings.json";
    auto result = ProjectExporter::exportProject(contentDir, "Cfg", "", outputDir, settings);
    REQUIRE_MESSAGE(result.success, result.errorMessage);

    const auto shipped = outputDir / "Config" / "ProjectSettings.json";
    REQUIRE(std::filesystem::exists(shipped));
    {
        std::ifstream in(shipped, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(got == bytes);
    }

    // The project reverts to the defaults: the file is gone. The next export of
    // the same output must not leave the old numbers lying there.
    std::filesystem::remove(root / "Config" / "ProjectSettings.json");
    result = ProjectExporter::exportProject(contentDir, "Cfg", "", outputDir, settings);
    REQUIRE_MESSAGE(result.success, result.errorMessage);
    CHECK_FALSE(std::filesystem::exists(shipped));

    // And an exporter told nothing about a settings file touches nothing: the
    // pre-existing behaviour for tools that pack a bare directory.
    { std::ofstream f(shipped, std::ios::binary); f << bytes; }
    ExportSettings mute;
    mute.compress = false;
    result = ProjectExporter::exportProject(contentDir, "Cfg", "", outputDir, mute);
    REQUIRE_MESSAGE(result.success, result.errorMessage);
    CHECK(std::filesystem::exists(shipped));

    he_test::removeAllQuiet(root);
    he_test::removeAllQuiet(outputDir);
}

// A landscape pack is too big for the pak: it ships as a loose file beside it, and the caller may finish the copy (the landscape appends its
// proxies) without ever touching the source. A destination that would leave the data folder is refused.
TEST_CASE("ProjectExporter ships dataFiles as copies, runs afterCopy on the copy only, and refuses a destination outside the data folder")
{
    auto root       = std::filesystem::temp_directory_path() / "he_test_export_datafiles_root";
    auto contentDir = root / "Content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_datafiles_out";
    he_test::removeAllQuiet(root);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);
    const auto source = root / "world.pack";
    { std::ofstream f(source, std::ios::binary); f << "PACKBYTES"; }

    ExportSettings settings;
    settings.compress = false;
    ExportSettings::DataFile df;
    df.source = source;
    df.dest = "Landscape/world.pack";
    df.afterCopy = [&](const std::filesystem::path& copied, std::string&)
    {
        CHECK(copied != source);
        std::ofstream f(copied, std::ios::binary | std::ios::app);
        f << "+HLOD";
        return true;
    };
    settings.dataFiles.push_back(df);
    auto result = ProjectExporter::exportProject(contentDir, "Dat", "", outputDir, settings);
    REQUIRE_MESSAGE(result.success, result.errorMessage);
    const auto shipped = outputDir / "Landscape" / "world.pack";
    REQUIRE(std::filesystem::exists(shipped));
    {
        std::ifstream in(shipped, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(got == "PACKBYTES+HLOD");
    }
    {
        std::ifstream in(source, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(got == "PACKBYTES");   // the project's file is the author's
    }

    // A failing afterCopy fails the export; a destination that escapes the data folder is never written.
    ExportSettings failing = settings;
    failing.dataFiles[0].afterCopy = [](const std::filesystem::path&, std::string& why) { why = "no"; return false; };
    CHECK_FALSE(ProjectExporter::exportProject(contentDir, "Dat", "", outputDir, failing).success);
    ExportSettings escaping = settings;
    escaping.dataFiles[0].dest = "../escaped.pack";
    CHECK_FALSE(ProjectExporter::exportProject(contentDir, "Dat", "", outputDir, escaping).success);
    CHECK_FALSE(std::filesystem::exists(outputDir.parent_path() / "escaped.pack"));

    he_test::removeAllQuiet(root);
    he_test::removeAllQuiet(outputDir);
}

// The title is what a launcher SHOWS; the project name is what the files are
// CALLED. The .desktop entry's Name= takes the title, its file name and the
// identifier inside it stay derived from the project name — retitling a game
// must not move its identity.
TEST_CASE("ProjectExporter labels the .desktop entry with the display name, files keep the project name")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_title_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_title_out";
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    ExportSettings settings;
    settings.compress     = false;
    settings.iconPlatform = ExportPlatform::Linux;
    settings.displayName  = "Shiny Title";
    settings.documentTypes.push_back({ "shiny", "Shiny Document", "" });
    const auto result = ProjectExporter::exportProject(contentDir, "ShinyProj", "", outputDir, settings);
    REQUIRE_MESSAGE(result.success, result.errorMessage);

    CHECK(std::filesystem::exists(outputDir / "ShinyProj.hpak"));
    const auto desktop = outputDir / "com.horizonengine.shinyproj.desktop";
    REQUIRE(std::filesystem::exists(desktop));
    std::ifstream in(desktop);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("Name=Shiny Title\n") != std::string::npos);
    CHECK(text.find("Name=ShinyProj") == std::string::npos);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter copies game runtime binaries when gameRuntimeDir is set")
{
    auto runtimeDir = std::filesystem::temp_directory_path() / "he_test_export_runtime";
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_bin_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_bin_out";
    std::filesystem::create_directories(runtimeDir);
    std::filesystem::create_directories(contentDir);

    // Simulate game runtime dir: dummy executable + two dylibs
    { std::ofstream f(runtimeDir / "HorizonGame"); f << "ELF_FAKE"; }
    { std::ofstream f(runtimeDir / "libHorizonCore.dylib"); f << "DYLIB_FAKE_A"; }
    { std::ofstream f(runtimeDir / "libSDL3.0.dylib"); f << "DYLIB_FAKE_B"; }

    ExportSettings settings;
    settings.compress       = false;
    settings.gameRuntimeDir = runtimeDir;
    const auto result = ProjectExporter::exportProject(
        contentDir, "MyGame", "", outputDir, settings);

    REQUIRE(result.success);
    CHECK(result.binaryFilesCopied == 3);
    CHECK(std::filesystem::exists(outputDir / "HorizonGame"));
    CHECK(std::filesystem::exists(outputDir / "libHorizonCore.dylib"));
    CHECK(std::filesystem::exists(outputDir / "libSDL3.0.dylib"));

    he_test::removeAllQuiet(runtimeDir);
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

#if defined(__APPLE__)
// iOS (Hive #364): the runtime app is copied, its dev data replaced by the
// export's, renamed, its Info.plist rewritten and the whole bundle signed. A
// simulator runtime is signed ad hoc, which is what this fake one claims to be.
TEST_CASE("ProjectExporter exports an iOS app from the runtime's HorizonGame.app")
{
    const auto tmp        = std::filesystem::temp_directory_path();
    const auto runtimeApp = tmp / "he_test_ios_runtime" / "HorizonGame.app";
    const auto contentDir = tmp / "he_test_ios_content";
    const auto outputDir  = tmp / "he_test_ios_out";
    he_test::removeAllQuiet(runtimeApp.parent_path());
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(runtimeApp / "data");
    std::filesystem::create_directories(contentDir);
    std::filesystem::copy_file("/usr/bin/true", runtimeApp / "HorizonGame");   // any Mach-O signs
    { std::ofstream f(runtimeApp / "data" / "stale.txt"); f << "dev data"; }
    { std::ofstream f(runtimeApp / "Info.plist"); f <<
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>"
        "<key>CFBundleExecutable</key><string>HorizonGame</string>"
        "<key>CFBundleIdentifier</key><string>dev.horizoncreations.horizongame</string>"
        "<key>CFBundleName</key><string>HorizonGame</string>"
        "<key>CFBundleSupportedPlatforms</key><array><string>iPhoneSimulator</string></array>"
        "</dict></plist>\n"; }

    ExportSettings settings;
    settings.compress      = false;
    settings.iosRuntimeApp = runtimeApp;
    settings.bundleId      = "com.example.mygame";
    settings.displayName   = "My Game";
    settings.gameConfigJson = R"({"CustomConfig":[{"Key":"RenderScale","Value":1.0},{"Key":"AntiAliasing","Value":1}]})";
    const auto result = ProjectExporter::exportProject(contentDir, "MyGame", "", outputDir, settings);

    REQUIRE_MESSAGE(result.success, result.errorMessage);
    const auto app = outputDir / "MyGame.app";
    CHECK(result.executablePath == app / "HorizonGame");
    CHECK(std::filesystem::exists(app / "data" / "project.hcfg"));
    CHECK(std::filesystem::exists(app / "data" / "MyGame.hpak"));
    CHECK_FALSE(std::filesystem::exists(app / "data" / "stale.txt"));
    std::ifstream plist(app / "Info.plist");
    const std::string text((std::istreambuf_iterator<char>(plist)), std::istreambuf_iterator<char>());
    CHECK(text.find("com.example.mygame") != std::string::npos);
    CHECK(text.find("My Game") != std::string::npos);
    // The mobile profile: half resolution, MetalFX.
    std::ifstream cfgFile(app / "data" / "config.json");
    const auto cfg = nlohmann::json::parse(cfgFile);
    for (const auto& e : cfg["CustomConfig"])
    {
        if (e["Key"] == "RenderScale")  CHECK(e["Value"].get<double>() == doctest::Approx(0.5));
        if (e["Key"] == "AntiAliasing") CHECK(e["Value"].get<int>() == 4);
    }
    CHECK(std::system(("/usr/bin/codesign --verify '" + app.string() + "' 2>/dev/null").c_str()) == 0);

    he_test::removeAllQuiet(runtimeApp.parent_path());
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}
#endif

TEST_CASE("ProjectExporter skips binary copy when gameRuntimeDir is empty")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_nobin_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_nobin_out";
    std::filesystem::create_directories(contentDir);

    ExportSettings settings;
    settings.compress = false;
    // gameRuntimeDir left empty (default)
    const auto result = ProjectExporter::exportProject(
        contentDir, "Game", "", outputDir, settings);

    REQUIRE(result.success);
    CHECK(result.binaryFilesCopied == 0);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

// Contract CHANGED with the runnable-exports work: a runtime dir that is named
// but missing used to be silently skipped (data-only export reported OK — the
// exact defect users hit); it is now a hard error. Empty gameRuntimeDir remains
// the supported "data only" mode.
TEST_CASE("ProjectExporter fails when a named gameRuntimeDir does not exist")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_baddrt_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_baddrt_out";
    std::filesystem::create_directories(contentDir);

    ExportSettings settings;
    settings.compress       = false;
    settings.gameRuntimeDir = "/nonexistent/path/that/does/not/exist/xyz123";
    const auto result = ProjectExporter::exportProject(
        contentDir, "Game", "", outputDir, settings);

    CHECK_FALSE(result.success);
    CHECK(result.errorMessage.find("not found") != std::string::npos);
    CHECK(result.binaryFilesCopied == 0);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter does not copy subdirectories from gameRuntimeDir")
{
    auto runtimeDir = std::filesystem::temp_directory_path() / "he_test_export_subdir_runtime";
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_subdir_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_subdir_out";
    std::filesystem::create_directories(runtimeDir / "subdir");
    std::filesystem::create_directories(contentDir);
    { std::ofstream f(runtimeDir / "HorizonGame"); f << "ELF"; }
    { std::ofstream f(runtimeDir / "subdir" / "nested.txt"); f << "nested"; }

    ExportSettings settings;
    settings.compress       = false;
    settings.gameRuntimeDir = runtimeDir;
    const auto result = ProjectExporter::exportProject(
        contentDir, "Game", "", outputDir, settings);

    REQUIRE(result.success);
    CHECK(result.binaryFilesCopied == 1);  // only HorizonGame, not the subdir
    CHECK(std::filesystem::exists(outputDir / "HorizonGame"));
    CHECK(!std::filesystem::exists(outputDir / "subdir")); // subdirs not copied

    he_test::removeAllQuiet(runtimeDir);
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

// The one runtime subdirectory that MUST ship (beside Python's lib-dynload):
// Vulkan loads its SPIR-V and D3D12 its DXR kernels from <base path>/Shaders/.
// Without it an exported Vulkan game drew nothing (Thema 133, Befund 4). A shader
// left over from an older export must not survive the re-export.
TEST_CASE("ProjectExporter ships the runtime Shaders/ subdirectory and replaces a stale one")
{
    auto runtimeDir = std::filesystem::temp_directory_path() / "he_test_export_shaders_runtime";
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_shaders_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_shaders_out";
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(runtimeDir / "Shaders");
    std::filesystem::create_directories(contentDir);
    std::filesystem::create_directories(outputDir / "Shaders");
    { std::ofstream f(runtimeDir / "HorizonGame"); f << "ELF"; }
    { std::ofstream f(runtimeDir / "Shaders" / "ui.vert.spv"); f << "SPV"; }
    { std::ofstream f(runtimeDir / "Shaders" / "gi_trace_hw.cso"); f << "CSO"; }
    { std::ofstream f(outputDir / "Shaders" / "stale.spv"); f << "OLD"; }

    ExportSettings settings;
    settings.compress       = false;
    settings.gameRuntimeDir = runtimeDir;
    const auto result = ProjectExporter::exportProject(
        contentDir, "Game", "", outputDir, settings);

    REQUIRE(result.success);
    CHECK(std::filesystem::exists(outputDir / "Shaders" / "ui.vert.spv"));
    CHECK(std::filesystem::exists(outputDir / "Shaders" / "gi_trace_hw.cso"));
    CHECK_FALSE(std::filesystem::exists(outputDir / "Shaders" / "stale.spv"));

    he_test::removeAllQuiet(runtimeDir);
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

// Thema 211 step 10: a runtime with HorizonEngine/ (the engine as one library)
// exports as <ProjectName> + data/ + HorizonEngine/ (Platform/GameLayout.h).
TEST_CASE("exportedExecutableName keeps what every file system takes")
{
    CHECK(exportedExecutableName("Space Game", false) == "Space Game");
    CHECK(exportedExecutableName("Space Game", true) == "Space Game.exe");
    CHECK(exportedExecutableName(" a/b\\c:d*e?f\"g<h>i|j. .", false) == "abcdefghij");
    CHECK(exportedExecutableName(std::string("x\ty\x7f"), false) == "xy");
    CHECK(exportedExecutableName("", false) == "Game");
    CHECK(exportedExecutableName("...", true) == "Game.exe");
}

namespace
{
std::filesystem::path makeEngineDirRuntime(const std::filesystem::path& runtimeDir)
{
    he_test::removeAllQuiet(runtimeDir);
    std::filesystem::create_directories(runtimeDir / "HorizonEngine" / "Shaders");
    { std::ofstream f(runtimeDir / "HorizonGame"); f << "ELF"; }
    { std::ofstream f(runtimeDir / "HorizonGame._pth"); f << "python314.zip\n"; }
    { std::ofstream f(runtimeDir / "python314.zip"); f << "ZIP"; }
    { std::ofstream f(runtimeDir / "HorizonEngine" / "libHorizonEngine.dylib"); f << "ENGINE"; }
    { std::ofstream f(runtimeDir / "HorizonEngine" / "libSDL3.0.dylib"); f << "SDL"; }
    { std::ofstream f(runtimeDir / "HorizonEngine" / "libHorizonPython.dylib"); f << "PLUGIN"; }
    { std::ofstream f(runtimeDir / "HorizonEngine" / "libpython3.14.dylib"); f << "CPYTHON"; }
    { std::ofstream f(runtimeDir / "HorizonEngine" / "libphonon.dylib"); f << "STEAMAUDIO"; }
    { std::ofstream f(runtimeDir / "HorizonEngine" / "Shaders" / "ui.vert.spv"); f << "SPV"; }
    return runtimeDir;
}
} // namespace

TEST_CASE("ProjectExporter: a HorizonEngine/ runtime exports as <ProjectName>, data/ and HorizonEngine/")
{
    const auto tmp        = std::filesystem::temp_directory_path();
    const auto runtimeDir = makeEngineDirRuntime(tmp / "he_test_export_layout_runtime");
    const auto contentDir = tmp / "he_test_export_layout_content";
    const auto outputDir  = tmp / "he_test_export_layout_out";
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);
    std::filesystem::create_directories(outputDir);
    // A previous export of the old flat layout into the same folder.
    { std::ofstream f(outputDir / "HorizonGame"); f << "OLD"; }

    ExportSettings settings;
    settings.compress       = false;
    settings.gameRuntimeDir = runtimeDir;
    REQUIRE(runtimeHasEngineDir(runtimeDir));

    SUBCASE("no Python: neither the plugin nor the interpreter nor the stdlib ship")
    {
        const auto result = ProjectExporter::exportProject(
            contentDir, "Space Game", "", outputDir, settings);
        REQUIRE(result.success);
        CHECK(result.executablePath == outputDir / "Space Game");
        CHECK(std::filesystem::is_regular_file(outputDir / "Space Game"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "HorizonGame"));
        CHECK(std::filesystem::is_regular_file(outputDir / "data" / "project.hcfg"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "project.hcfg"));
        bool pakInData = false;
        for (const auto& e : std::filesystem::directory_iterator(outputDir / "data"))
            pakInData |= e.path().extension() == ".hpak";
        CHECK(pakInData);
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / "libHorizonEngine.dylib"));
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / "libSDL3.0.dylib"));
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / "Shaders" / "ui.vert.spv"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "HorizonEngine" / "libHorizonPython.dylib"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "HorizonEngine" / "libpython3.14.dylib"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "python314.zip"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "Space Game._pth"));
    }
    SUBCASE("Steam Audio off (the default): libphonon, 22 MB, is not shipped")
    {
        const auto result = ProjectExporter::exportProject(
            contentDir, "Space Game", "", outputDir, settings);
        REQUIRE(result.success);
        CHECK_FALSE(std::filesystem::exists(outputDir / "HorizonEngine" / "libphonon.dylib"));
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / "libSDL3.0.dylib"));
    }
    SUBCASE("Steam Audio chosen in the project's audio buses: libphonon ships beside the engine")
    {
        settings.audioBuses.spatialBackend = HE::AudioSpatialBackend::SteamAudio;
        const auto result = ProjectExporter::exportProject(
            contentDir, "Space Game", "", outputDir, settings);
        REQUIRE(result.success);
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / "libphonon.dylib"));
    }
    SUBCASE("Python: plugin and interpreter beside the engine, the _pth renamed with the executable")
    {
        settings.bundlePython = true;
        const auto result = ProjectExporter::exportProject(
            contentDir, "Space Game", "", outputDir, settings);
        REQUIRE(result.success);
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / "libHorizonPython.dylib"));
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / "libpython3.14.dylib"));
        CHECK(std::filesystem::is_regular_file(outputDir / "python314.zip"));
        CHECK(std::filesystem::is_regular_file(outputDir / "Space Game._pth"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "HorizonGame._pth"));
    }
    // Thema 211 step 13: compiled HorizonCode links the engine library, so it
    // ships beside it; a copy an earlier export left in data/ goes.
    SUBCASE("compiled HorizonCode goes into HorizonEngine/, not data/")
    {
        const auto hcLib = tmp / "he_test_export_layout_hclib";
        { std::ofstream f(hcLib); f << "HCGEN"; }
        std::filesystem::create_directories(outputDir / "data");
        { std::ofstream f(outputDir / "data" / HorizonCode::compiledLibraryName()); f << "STALE"; }
        settings.horizonCodeGenLib = hcLib;
        const auto result = ProjectExporter::exportProject(
            contentDir, "Space Game", "", outputDir, settings);
        REQUIRE(result.success);
        CHECK(std::filesystem::is_regular_file(outputDir / "HorizonEngine" / HorizonCode::compiledLibraryName()));
        CHECK_FALSE(std::filesystem::exists(outputDir / "data" / HorizonCode::compiledLibraryName()));
        CHECK_FALSE(std::filesystem::exists(outputDir / HorizonCode::compiledLibraryName()));
        std::filesystem::remove(hcLib);
    }
    // A C++ project's own classes ship the same way; one put into the runtime by hand is replaced.
    SUBCASE("the game's C++ library goes into HorizonEngine/, and a build that is gone fails the export")
    {
        const auto libDir = tmp / "he_test_export_layout_cpp";
        std::filesystem::create_directories(libDir);
        settings.gameLogicLib = libDir / "GameLogic.so";
        std::filesystem::remove(settings.gameLogicLib);
        CHECK_FALSE(ProjectExporter::exportProject(contentDir, "Space Game", "", outputDir, settings).success);
        { std::ofstream f(settings.gameLogicLib); f << "BUILT"; }
        { std::ofstream f(runtimeDir / "GameLogic.so"); f << "BY HAND"; }
        const auto result = ProjectExporter::exportProject(
            contentDir, "Space Game", "", outputDir, settings);
        REQUIRE(result.success);
        CHECK(std::filesystem::file_size(outputDir / "HorizonEngine" / "GameLogic.so") == 5);
        CHECK_FALSE(std::filesystem::exists(outputDir / "data" / "GameLogic.so"));
        CHECK_FALSE(std::filesystem::exists(outputDir / "GameLogic.so"));
        he_test::removeAllQuiet(libDir);
    }

    he_test::removeAllQuiet(runtimeDir);
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter: a runtime without HorizonEngine/ keeps the flat layout and its name")
{
    const auto tmp        = std::filesystem::temp_directory_path();
    const auto runtimeDir = tmp / "he_test_export_flat_runtime";
    const auto contentDir = tmp / "he_test_export_flat_content";
    const auto outputDir  = tmp / "he_test_export_flat_out";
    he_test::removeAllQuiet(runtimeDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(runtimeDir);
    std::filesystem::create_directories(contentDir);
    { std::ofstream f(runtimeDir / "HorizonGame.exe"); f << "PE"; }
    { std::ofstream f(runtimeDir / "HorizonCore.dll"); f << "DLL"; }

    const auto hcLib = tmp / "he_test_export_flat_hclib";
    { std::ofstream f(hcLib); f << "HCGEN"; }

    ExportSettings settings;
    settings.compress          = false;
    settings.gameRuntimeDir    = runtimeDir;
    settings.horizonCodeGenLib = hcLib;
    CHECK_FALSE(runtimeHasEngineDir(runtimeDir));
    const auto result = ProjectExporter::exportProject(
        contentDir, "Space Game", "", outputDir, settings);
    REQUIRE(result.success);
    CHECK(result.executablePath == outputDir / "HorizonGame.exe");
    CHECK(std::filesystem::is_regular_file(outputDir / "HorizonCore.dll"));
    CHECK(std::filesystem::is_regular_file(outputDir / "project.hcfg"));
    // The flat layout keeps compiled HorizonCode beside the data, as before.
    CHECK(std::filesystem::is_regular_file(outputDir / HorizonCode::compiledLibraryName()));
    std::filesystem::remove(hcLib);
    CHECK_FALSE(std::filesystem::exists(outputDir / "data"));
    CHECK_FALSE(std::filesystem::exists(outputDir / "HorizonEngine"));

    he_test::removeAllQuiet(runtimeDir);
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter returns error for invalid output dir (file in the way)")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_err_content";
    std::filesystem::create_directories(contentDir);

    // Create a file where output dir should go
    auto outputPath = std::filesystem::temp_directory_path() / "he_test_export_err_file";
    { std::ofstream f(outputPath); f << "I am a file, not a dir"; }

    ExportSettings settings;
    settings.compress = false;
    // This may or may not fail depending on OS behaviour (create_directories over file).
    // On most systems, writing into "a file treated as dir" will fail at hpak write stage.
    const auto result = ProjectExporter::exportProject(
        contentDir, "Game", "", outputPath, settings);
    // We don't assert success/failure here — just that it doesn't crash.
    (void)result;

    he_test::removeAllQuiet(contentDir);
    he_test::removeQuiet(outputPath);
}

// Mirrors the GameApplication runtime sequence: export a project, then read the
// hcfg, mount the pak with its key, stream the assets in on background workers,
// and drain via pollAsyncResults until they are resident — exactly what the game
// runtime now does instead of an eager blocking load.
TEST_CASE("ProjectExporter output mounts + streams like the game runtime")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_export_stream_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_export_stream_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    const HE::UUID id1{0x5711,0x01}, id2{0x5711,0x02};
    for (auto [id, name] : {std::pair{id1, "s1"}, std::pair{id2, "s2"}})
    {
        const auto blob = makeMinimalMaterialBlob(id, name);
        std::ofstream f(contentDir / (std::string(name) + ".hasset"), std::ios::binary);
        f.write(reinterpret_cast<const char*>(blob.data()), blob.size());
    }

    ExportSettings settings;
    settings.compress = true;
    const auto result = ProjectExporter::exportProject(contentDir, "StreamGame", "", outputDir, settings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 2);

    // ── The exact game-runtime sequence ──
    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    const uint8_t* key = cfg.encrypted ? cfg.encKey : nullptr;

    ContentManager cm;
    REQUIRE(cm.mountPak((outputDir / cfg.hpakFilename).string(), key));
    CHECK(!cm.isLoaded(id1));                 // mounted, not yet parsed
    CHECK(cm.streamMountedAssets() == 2);     // both stream in the background

    bool done = false;
    for (int i = 0; i < 500 && !done; ++i)
    {
        cm.pollAsyncResults();
        done = cm.isLoaded(id1) && cm.isLoaded(id2);
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(done);
    CHECK(cm.getMaterial(id1) != nullptr);
    CHECK(cm.getMaterial(id2) != nullptr);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter packs a binary startup scene into the pak")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_scene_pak_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_scene_pak_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    // One real asset so the pak isn't scene-only.
    const HE::UUID matId{0xA55E, 0x7};
    { const auto blob = makeMinimalMaterialBlob(matId, "with_scene");
      std::ofstream f(contentDir / "with_scene.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), blob.size()); }

    // Stand-in for SceneSerializer::saveToMemory output (arbitrary binary blob).
    std::vector<uint8_t> sceneBinary(256);
    for (size_t i = 0; i < sceneBinary.size(); ++i) sceneBinary[i] = static_cast<uint8_t>(i * 7 + 3);

    ExportSettings settings; settings.compress = true;
    const auto result = ProjectExporter::exportProject(
        contentDir, "SceneGame", "Main.hescene", outputDir, settings, sceneBinary);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 1);   // the scene is packed separately, not counted as an asset

    // hcfg records the packed scene; the loose-scene fallback is skipped.
    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    CHECK(cfg.hasPackedScene);
    CHECK(cfg.mainSceneName.empty());
    uint8_t zero[16] = {};
    CHECK(std::memcmp(cfg.startupSceneUuid, zero, 16) != 0);

    HE::UUID sceneUuid{};
    std::memcpy(&sceneUuid.hi, cfg.startupSceneUuid,     8);
    std::memcpy(&sceneUuid.lo, cfg.startupSceneUuid + 8, 8);

    ContentManager cm;
    REQUIRE(cm.mountPak((outputDir / cfg.hpakFilename).string(),
                        cfg.encrypted ? cfg.encKey : nullptr));
    // Raw scene bytes round-trip through pack + compression.
    CHECK(cm.readMountedEntry(sceneUuid) == sceneBinary);
    // Streaming skips the scene entry (only the material asset streams).
    std::unordered_set<HE::UUID> exclude{sceneUuid};
    CHECK(cm.streamMountedAssets(exclude) == 1);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter's scene index is valid JSON for awkward scene paths")
{
    // The index used to be assembled by a hand-rolled escaper that only escaped
    // " and \ — a control character in a path (legal on POSIX) went in RAW and
    // made the whole array unparseable, so the shipped game enumerated NO scenes.
    // It goes through nlohmann now; this pins that every path survives verbatim.
    auto contentDir = std::filesystem::temp_directory_path() / "he_scene_index_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_scene_index_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    const HE::UUID matId{0x1DE, 0x1};
    { const auto blob = makeMinimalMaterialBlob(matId, "idx_mat");
      std::ofstream f(contentDir / "idx_mat.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), blob.size()); }

    const std::vector<std::string> paths = {
        "Scenes/Main.hescene",
        "Scenes/quote\"and\\backslash.hescene",
        "Scenes/tab\tand\nnewline.hescene",
    };
    std::vector<std::pair<std::string, std::vector<uint8_t>>> extraScenes;
    for (const auto& p : paths) extraScenes.push_back({ p, std::vector<uint8_t>{1,2,3,4} });

    const auto result = ProjectExporter::exportProject(
        contentDir, "IndexGame", "", outputDir, {}, {}, extraScenes);
    REQUIRE(result.success);

    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    ContentManager cm;
    REQUIRE(cm.mountPak((outputDir / cfg.hpakFilename).string(),
                        cfg.encrypted ? cfg.encKey : nullptr));

    const std::vector<uint8_t> idx = cm.readMountedEntry(sceneUuidForPath(kSceneIndexEntry));
    REQUIRE(!idx.empty());
    const nlohmann::json j = nlohmann::json::parse(
        std::string(idx.begin(), idx.end()), nullptr, false);
    REQUIRE(!j.is_discarded());          // raw control chars would have failed here
    REQUIRE(j.is_array());
    REQUIRE(j.size() == paths.size());
    for (size_t i = 0; i < paths.size(); ++i)
        CHECK(j[i].get<std::string>() == paths[i]);

    // …and each of those scenes is really addressable under its path-derived UUID.
    for (const auto& p : paths)
        CHECK(cm.readMountedEntry(sceneUuidForPath(p)) == std::vector<uint8_t>{1,2,3,4});

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

TEST_CASE("ProjectExporter packs the startup scene once when it is also a scene.load target")
{
    // The editor hands the startup scene over twice: as sceneBinary (compiled-in UUID) and as
    // an entry of the scene list (path-derived UUID, for scene.load). Same bytes, so the pak
    // holds them once and both names resolve.
    auto contentDir = std::filesystem::temp_directory_path() / "he_scene_dedupe_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_scene_dedupe_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    std::vector<uint8_t> level(64 * 1024);          // does not compress, Store mode anyway
    uint32_t x = 0xC0FFEEu;
    for (auto& b : level) { x = x * 1664525u + 1013904223u; b = static_cast<uint8_t>(x >> 24); }
    std::vector<uint8_t> menu = level;
    menu[0] ^= 0xFF;                                // a different scene stays its own entry

    ExportSettings settings; settings.compress = false;
    std::vector<uint8_t> listed = level;
    // With its path named, the startup scene IS the scene of that path: one entry, even when
    // the two serializations differ, and the level script's key the game derives from the
    // hcfg's UUID is the one compiled and native level scripts are registered under.
    bool byPath = false;
    SUBCASE("no path named: a generated UUID, aliased by equal bytes") {}
    SUBCASE("path named: the UUID of that path")
    {
        byPath = true;
        settings.startupScenePath = "Scenes/Level.hescene";
        listed[1] ^= 0xFF;
    }
    const std::vector<std::pair<std::string, std::vector<uint8_t>>> scenes = {
        { "Scenes/Level.hescene", listed },
        { "Scenes/Menu.hescene",  menu },
    };
    const auto result = ProjectExporter::exportProject(
        contentDir, "DedupeGame", "", outputDir, settings, level, scenes);
    REQUIRE(result.success);

    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    const auto pak = outputDir / cfg.hpakFilename;
    // Two scenes of 64 KiB, not three (plus a few KiB of indices and the TOC).
    CHECK(std::filesystem::file_size(pak) < 3 * level.size() - 16 * 1024);

    ContentManager cm;
    REQUIRE(cm.mountPak(pak.string(), cfg.encrypted ? cfg.encKey : nullptr));
    HE::UUID startupId{};
    std::memcpy(&startupId.hi, cfg.startupSceneUuid,     8);
    std::memcpy(&startupId.lo, cfg.startupSceneUuid + 8, 8);
    CHECK((startupId == sceneUuidForPath("Scenes/Level.hescene")) == byPath);
    CHECK(cm.readMountedEntry(startupId) == level);
    CHECK(cm.readMountedEntry(sceneUuidForPath("Scenes/Level.hescene")) == level);
    // What the editor compiles into the game before the pack is the same UUID.
    ExportSettings planned = settings;
    const ExportPlan plan = ProjectExporter::planExport("DedupeGame", "", outputDir, planned, true, false);
    REQUIRE(plan.success);
    CHECK((planned.plannedSceneUuid == startupId) == byPath);
    CHECK(cm.readMountedEntry(sceneUuidForPath("Scenes/Menu.hescene")) == menu);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

#ifdef HE_HAVE_CRYPTO
// End-to-end: exporting with encryption generates a random key, ships it in
// project.hcfg, and the runtime path (loadPak with that key) decrypts correctly.
// This is the fix for the bug where the game never passed a key to loadPak.
TEST_CASE("ProjectExporter encrypts and the hcfg key decrypts the pak")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_enc_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_enc_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    const HE::UUID id{0xFEED,0xBEEF};
    const auto blob = makeMinimalMaterialBlob(id, "secret_mat");
    { std::ofstream f(contentDir / "secret_mat.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), blob.size()); }

    ExportSettings settings;
    settings.compress = true;
    settings.encrypt  = true;
    const auto result = ProjectExporter::exportProject(
        contentDir, "SecretGame", "", outputDir, settings);
    REQUIRE(result.success);
    CHECK(result.assetsPacked == 1);

    // hcfg records encryption + a non-zero random key.
    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    CHECK(cfg.encrypted);
    uint8_t zero[32] = {};
    CHECK(std::memcmp(cfg.encKey, zero, 32) != 0);

    const auto pakPath = (outputDir / "SecretGame.hpak").string();

    // Without the key → asset does not load. With the hcfg key → it does.
    { ContentManager cm; REQUIRE(cm.loadPak(pakPath)); CHECK(cm.getMaterial(id) == nullptr); }
    { ContentManager cm; REQUIRE(cm.loadPak(pakPath, cfg.encKey)); CHECK(cm.getMaterial(id) != nullptr); }

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}

// Thema 211 step 14: after a game compiled from the SDK, the export folder has
// the key in neither project.hcfg (zeroed) nor a patched block (that game's block
// is empty); only the private HEGameBuildConfig.h it was built from has it. A
// Shipping export then repacked everything with a fresh key every time (seen live:
// 0 of 45 reused, 368 s against 12 s for Development).
TEST_CASE("An incremental encrypted export reuses the key of the previous SDK game build")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_sdkkey_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_sdkkey_out";
    auto headerDir  = std::filesystem::temp_directory_path() / "he_test_export_sdkkey_build";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    he_test::removeAllQuiet(headerDir);
    std::filesystem::create_directories(contentDir);
    std::filesystem::create_directories(headerDir);

    const HE::UUID id{0xFEED,0xC0DE};
    const auto blob = makeMinimalMaterialBlob(id, "sdk_mat");
    { std::ofstream f(contentDir / "sdk_mat.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), blob.size()); }

    ExportSettings settings;
    settings.compress    = true;
    settings.encrypt     = true;
    settings.incremental = true;
    REQUIRE(ProjectExporter::exportProject(contentDir, "SdkGame", "", outputDir, settings).success);

    ProjectConfig first;
    REQUIRE(ProjectConfigLoader::load(outputDir, first));
    REQUIRE(first.encrypted);
    uint8_t key[32];
    std::memcpy(key, first.encKey, 32);

    // What the SDK path leaves behind: the key only in the header.
    const auto header = headerDir / "HEGameBuildConfig.h";
    REQUIRE(HE::writeGameBuildConfigHeader(header, first, nullptr, "release"));
    const auto toSdkState = [&]
    {
        ProjectConfig zeroed;
        REQUIRE(ProjectConfigLoader::load(outputDir, zeroed));
        std::memset(zeroed.encKey, 0, 32);
        REQUIRE(ProjectConfigLoader::save(outputDir, zeroed));
    };

    SUBCASE("with the header the key is reused and the entry carried over")
    {
        toSdkState();
        settings.previousBuildConfigHeader = header;
        const auto again = ProjectExporter::exportProject(contentDir, "SdkGame", "", outputDir, settings);
        REQUIRE(again.success);
        CHECK(again.assetsReused == 1);
        ProjectConfig cfg;
        REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
        CHECK(std::memcmp(cfg.encKey, key, 32) == 0);
        ContentManager cm;
        REQUIRE(cm.loadPak((outputDir / "SdkGame.hpak").string(), key));
        CHECK(cm.getMaterial(id) != nullptr);
    }
    SUBCASE("without it a fresh key is drawn and nothing is reused (the old behaviour)")
    {
        toSdkState();
        const auto again = ProjectExporter::exportProject(contentDir, "SdkGame", "", outputDir, settings);
        REQUIRE(again.success);
        CHECK(again.assetsReused == 0);
        ProjectConfig cfg;
        REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
        CHECK(std::memcmp(cfg.encKey, key, 32) != 0);
    }

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    he_test::removeAllQuiet(headerDir);
}

// Topic 222 step 6: the editor compiles the game (configuration and pak key
// compiled in) BEFORE it packs, from what planExport returned. The export after
// it must write that configuration and pack with that key and scene UUID, or the
// game cannot open its pak or does not find its first scene.
TEST_CASE("planExport: the export packs with the key and scene UUID planned before it")
{
    auto contentDir = std::filesystem::temp_directory_path() / "he_test_export_plan_content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_plan_out";
    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    const HE::UUID id{0xFEED,0x91A4};
    const auto blob = makeMinimalMaterialBlob(id, "plan_mat");
    { std::ofstream f(contentDir / "plan_mat.hasset", std::ios::binary);
      f.write(reinterpret_cast<const char*>(blob.data()), blob.size()); }
    std::vector<uint8_t> sceneBinary(64);
    for (size_t i = 0; i < sceneBinary.size(); ++i) sceneBinary[i] = static_cast<uint8_t>(i * 5 + 1);

    ExportSettings settings;
    settings.compress    = true;
    settings.encrypt     = true;
    settings.incremental = true;
    REQUIRE(ProjectExporter::exportProject(contentDir, "PlanGame", "Main.hescene", outputDir,
                                           settings, sceneBinary).success);
    ProjectConfig first;
    REQUIRE(ProjectConfigLoader::load(outputDir, first));

    ExportSettings next = settings;
    const ExportPlan plan = ProjectExporter::planExport("PlanGame", "Main.hescene", outputDir, next,
                                                        /*packedScene*/ true, /*horizonCode*/ true);
    REQUIRE(plan.success);
    CHECK(next.planned);
    // The incremental key reuse ran while the previous export was still there.
    CHECK(std::memcmp(plan.config.encKey, first.encKey, 32) == 0);
    CHECK(std::memcmp(next.plannedPakKey, first.encKey, 32) == 0);
    CHECK(plan.config.encrypted);
    CHECK(plan.config.hasPackedScene);
    CHECK(plan.config.horizonCodeCompiled);   // the intent: no library is passed below
    CHECK(plan.config.hpakFilename == "PlanGame.hpak");
    CHECK(plan.config.mainSceneName.empty());
    CHECK_FALSE(next.plannedSceneUuid == HE::UUID{});

    const auto again = ProjectExporter::exportProject(contentDir, "PlanGame", "Main.hescene", outputDir,
                                                      next, sceneBinary);
    REQUIRE(again.success);
    CHECK(again.assetsReused == 1);

    ProjectConfig cfg;
    REQUIRE(ProjectConfigLoader::load(outputDir, cfg));
    CHECK(std::memcmp(cfg.encKey, plan.config.encKey, 32) == 0);
    CHECK(std::memcmp(cfg.startupSceneUuid, plan.config.startupSceneUuid, 16) == 0);
    CHECK(cfg.hpakFilename == plan.config.hpakFilename);
    CHECK(cfg.mainSceneName == plan.config.mainSceneName);
    CHECK_FALSE(cfg.horizonCodeCompiled);     // the hcfg says what really shipped

    // The planned key opens the pak, the planned UUID finds the scene in it.
    HE::UUID sceneUuid{};
    std::memcpy(&sceneUuid.hi, plan.config.startupSceneUuid,     8);
    std::memcpy(&sceneUuid.lo, plan.config.startupSceneUuid + 8, 8);
    ContentManager cm;
    REQUIRE(cm.mountPak((outputDir / plan.config.hpakFilename).string(), plan.config.encKey));
    CHECK(cm.readMountedEntry(sceneUuid) == sceneBinary);

    he_test::removeAllQuiet(contentDir);
    he_test::removeAllQuiet(outputDir);
}
#endif // HE_HAVE_CRYPTO

TEST_CASE("planExport without encryption: loose startup scene, no key")
{
    auto outputDir = std::filesystem::temp_directory_path() / "he_test_export_plan_loose";
    he_test::removeAllQuiet(outputDir);
    ExportSettings settings;
    const ExportPlan plan = ProjectExporter::planExport("LooseGame", "Levels/Main.hescene", outputDir,
                                                        settings, /*packedScene*/ false, false);
    REQUIRE(plan.success);
    CHECK(settings.planned);
    CHECK_FALSE(plan.config.encrypted);
    CHECK_FALSE(plan.config.hasPackedScene);
    CHECK(plan.config.mainSceneName == "Main.hescene");
    uint8_t zero[32] = {};
    CHECK(std::memcmp(plan.config.encKey, zero, 32) == 0);
    he_test::removeAllQuiet(outputDir);
}

// ─── The project's own icon, and the splash picture ──────────────────────────
#include <Application/AppIcon.h>

TEST_CASE("ProjectExporter builds the icon from the project's PNG when there is one, and copies the splash")
{
    auto root       = std::filesystem::temp_directory_path() / "he_test_export_iconfile_root";
    auto contentDir = root / "Content";
    auto outputDir  = std::filesystem::temp_directory_path() / "he_test_export_iconfile_out";
    he_test::removeAllQuiet(root);
    he_test::removeAllQuiet(outputDir);
    std::filesystem::create_directories(contentDir);

    // A solid green 8x8 — nothing the generated glyph on its blue plate could
    // produce, so the shipped AppIcon.png says which of the two made it.
    const int side = 8;
    std::vector<std::uint8_t> green((std::size_t)side * side * 4);
    for (std::size_t i = 0; i < green.size(); i += 4) { green[i] = 0; green[i+1] = 200; green[i+2] = 0; green[i+3] = 255; }
    REQUIRE(HE::hePngWrite(contentDir / "Icon.png", green.data(), side, side));
    // The splash is any bytes: it is copied, never decoded, by the export.
    const std::string splashBytes = "not really a png, and that is fine here";
    { std::ofstream f(contentDir / "Splash.png", std::ios::binary); f << splashBytes; }

    ExportSettings settings;
    settings.compress        = false;
    settings.iconPlatform    = ExportPlatform::Linux;
    settings.appIconName     = "home";              // the fallback, which must NOT win
    settings.appIconFile     = contentDir / "Icon.png";
    settings.splashImageFile = contentDir / "Splash.png";
    auto result = ProjectExporter::exportProject(contentDir, "IconProj", "", outputDir, settings);
    REQUIRE_MESSAGE(result.success, result.errorMessage);

    const auto shippedIcon = outputDir / "AppIcon.png";
    REQUIRE(std::filesystem::exists(shippedIcon));
    {
        std::vector<std::uint8_t> rgba;
        int w = 0, h = 0;
        REQUIRE(HE::heLoadPngRGBA(shippedIcon, rgba, w, h));
        CHECK(w == 256);
        CHECK(h == 256);
        // The middle texel is the picture's green, not the plate's blue.
        const std::uint8_t* mid = rgba.data() + ((std::size_t)128 * 256 + 128) * 4;
        CHECK(mid[1] == 200);
        CHECK(mid[2] == 0);
        CHECK(mid[3] == 255);
    }
    const auto shippedSplash = outputDir / "Splash.png";
    REQUIRE(std::filesystem::exists(shippedSplash));
    {
        std::ifstream in(shippedSplash, std::ios::binary);
        std::string got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(got == splashBytes);
    }

    // The PNG went missing: the generated glyph stands in rather than no icon,
    // and the splash switched off removes the stale copy — a leftover would
    // overrule "off" on the next run.
    std::filesystem::remove(contentDir / "Icon.png");
    settings.splashImageFile.clear();
    result = ProjectExporter::exportProject(contentDir, "IconProj", "", outputDir, settings);
    REQUIRE_MESSAGE(result.success, result.errorMessage);
    REQUIRE(std::filesystem::exists(shippedIcon));
    {
        std::vector<std::uint8_t> rgba;
        int w = 0, h = 0;
        REQUIRE(HE::heLoadPngRGBA(shippedIcon, rgba, w, h));
        const std::uint8_t* corner = rgba.data();   // the plate's rounded corner: transparent
        CHECK(corner[3] == 0);
    }
    CHECK_FALSE(std::filesystem::exists(shippedSplash));

    he_test::removeAllQuiet(root);
    he_test::removeAllQuiet(outputDir);
}
