// The quality enums a graph switches on and a script reads are the public API's
// Engine::Settings::Graphics::QualityLevel / QualitySetting (HE_ENGINE_ENUM, keys
// engine:Settings.Graphics.*). Their numbers are part of a contract with
// HE::QualityLevel / HE::QualitySetting (Project/QualitySettings.h), pinned here.
// The engine's enums (Platform.Hardware.HardwareProperty stands for them) keep the
// rule that a project cannot change them.
#include "doctest.h"

#include <HorizonScene/EngineApi.h>
#include <Project/ProjectSettings.h>
#include <Types/TypeRegistry.h>

#include <string>

using HE::TypeRegistry;

namespace {
// An engine enum, registered when HorizonScene builds its registry (the built-in
// engine:HardwareProperty it replaced is gone, Platform step).
const char* hardwareProperty()
{
    REQUIRE(HE::impl::find("Platform.Hardware.info") != nullptr);
    return "engine:Platform.Hardware.HardwareProperty";
}
} // namespace

TEST_CASE("Quality enums: one pair, the public API's, numbered like HE::QualityLevel")
{
    REQUIRE(HE::impl::find("Settings.Graphics.level") != nullptr);   // HorizonScene registers its enums
    TypeRegistry& reg = TypeRegistry::instance();
    HE::EnumDef level, setting;
    REQUIRE(reg.getEnum("engine:Settings.Graphics.QualityLevel", level));
    REQUIRE(reg.getEnum("engine:Settings.Graphics.QualitySetting", setting));
    // The pre-360 duplicates are gone, not lying beside them unused.
    CHECK_FALSE(reg.hasEnum("engine:QualityLevel"));
    CHECK_FALSE(reg.hasEnum("engine:QualitySetting"));

    REQUIRE(level.entries.size() == static_cast<size_t>(HE::kQualityPresetCount));
    for (int i = 0; i < HE::kQualityPresetCount; ++i)
    {
        INFO("entry ", i);
        CHECK(level.entries[i].value == i);
        CHECK(level.entries[i].name == HE::qualityPresetName(static_cast<HE::QualityPreset>(i)));
    }
    // HE::QualitySetting's areas in order, VFX the last (backlog C).
    REQUIRE(setting.entries.size() == static_cast<size_t>(HE::kQualitySettingCount));
    for (int i = 0; i < HE::kQualitySettingCount; ++i)
    {
        CHECK(setting.entries[i].name == HE::qualitySettingName(static_cast<HE::QualitySetting>(i)));
        CHECK(setting.entries[i].value == i);
    }
    CHECK(setting.entries.back().name == "VFX");
}

TEST_CASE("Built-in enums: a project switch keeps them, and a project cannot change or delete them")
{
    TypeRegistry& reg = TypeRegistry::instance();
    HE::EnumDef original;
    REQUIRE(reg.getEnum(hardwareProperty(), original));

    // A project's own enum, and the engine's, side by side.
    HE::EnumDef mine;
    mine.name = "Mood"; mine.assetPath = "Types/Mood.hasset";
    mine.entries = { { "Calm", 0, {} } };
    reg.registerEnum(mine);
    CHECK(reg.hasEnum("Types/Mood.hasset"));

    reg.clear();   // the project switch
    CHECK_FALSE(reg.hasEnum("Types/Mood.hasset"));
    CHECK(reg.hasEnum(hardwareProperty()));

    // Writing under the engine's key is ignored, not an upsert.
    HE::EnumDef imposter;
    imposter.name = "HardwareProperty"; imposter.assetPath = hardwareProperty();
    imposter.entries = { { "Only", 7, {} } };
    const uint64_t before = reg.generation();
    reg.registerEnum(imposter);
    reg.removeType(hardwareProperty());
    CHECK(reg.generation() == before);   // nothing was written
    HE::EnumDef now;
    REQUIRE(reg.getEnum(hardwareProperty(), now));
    CHECK(now.entries.size() == original.entries.size());

    CHECK(TypeRegistry::isBuiltin(hardwareProperty()));
    CHECK_FALSE(TypeRegistry::isBuiltin("Types/Mood.hasset"));
    CHECK_FALSE(TypeRegistry::isBuiltin(""));
}

TEST_CASE("Built-in enums: a project enum with the same display name is flagged, not merged")
{
    TypeRegistry& reg = TypeRegistry::instance();
    reg.clear();
    HE::EnumDef mine;
    mine.name = "HardwareProperty"; mine.assetPath = "Types/HardwareProperty.hasset";
    mine.entries = { { "Good", 0, {} }, { "Bad", 1, {} } };
    reg.registerEnum(mine);

    // Both exist, under their own keys; the generated symbols would collide, which
    // is exactly what the enum panel's warning is for.
    CHECK(reg.hasEnum("Types/HardwareProperty.hasset"));
    CHECK(reg.hasEnum(hardwareProperty()));
    CHECK(reg.nameCollides("HardwareProperty", "Types/HardwareProperty.hasset"));
    reg.clear();   // leave the process the way the first test found it
}

// ── One level per area ───────────────────────────────────────────────────────
using HE::QualityLevel;
using HE::QualitySetting;
using HorizonCode::Value;

namespace {
constexpr int kLow = 0, kMedium = 1, kHigh = 2, kUltra = 3, kCustom = 4;
int areaIndex(QualitySetting s) { return static_cast<int>(s); }
QualityLevel levelOf(QualitySetting s, const HE::ProjectSettings& p)
{ return HE::qualityLevelOf(s, p.graphics, p.shadows); }

struct Clean
{
    Clean()  { HE::impl::settings::uninstall(); HE::impl::settings::resetToDefaults(); }
    ~Clean() { HE::impl::settings::uninstall(); HE::impl::settings::resetToDefaults(); }
};
struct Recorder
{
    HE::ProjectGraphics graphics; HE::ProjectShadowSettings shadows; int calls = 0;
    HE::impl::settings::Host host()
    {
        HE::impl::settings::Host h;
        h.applyQuality = [this](const HE::ProjectGraphics& g, const HE::ProjectShadowSettings& s)
        { ++calls; graphics = g; shadows = s; };
        return h;
    }
};
} // namespace

TEST_CASE("Quality levels: with a preset applied every area reads as that preset")
{
    for (int p = kLow; p <= kUltra; ++p)
    {
        HE::ProjectSettings s;
        HE::applyQualityPreset(static_cast<HE::QualityPreset>(p), s.graphics, s.shadows);
        INFO("preset ", p);
        CHECK(static_cast<int>(levelOf(QualitySetting::Overall, s)) == p);
        // A tie between rows goes to the row the whole configuration reads as, so a
        // High project shows High everywhere even where Medium has the same value.
        for (int a = 1; a < HE::kQualitySettingCount; ++a)
        {
            INFO("area ", a);
            CHECK(static_cast<int>(levelOf(static_cast<QualitySetting>(a), s)) == p);
        }
    }
}

TEST_CASE("Quality levels: ties between rows, hand-tuned values and the Custom answer")
{
    // The project's own defaults are no preset: Overall reads Custom, and each area
    // reads the LOWEST row it equals. SMAA is Medium's and High's AA, so Medium; the
    // default texture quality 2 is High's and Ultra's, so High.
    HE::ProjectSettings s;
    s.graphics.antiAliasing = 2;
    CHECK(levelOf(QualitySetting::Overall, s) == QualityLevel::Custom);
    CHECK(levelOf(QualitySetting::AntiAliasing, s) == QualityLevel::Medium);
    CHECK(levelOf(QualitySetting::Textures, s) == QualityLevel::High);

    // A value no preset has is Custom, and only for ITS area.
    s.graphics.antiAliasing = 0;      // Off: no row
    s.shadows.resolution = 512;       // no row
    CHECK(levelOf(QualitySetting::AntiAliasing, s) == QualityLevel::Custom);
    CHECK(levelOf(QualitySetting::Shadows, s) == QualityLevel::Custom);
    CHECK(levelOf(QualitySetting::Textures, s) == QualityLevel::High);

    // An area with several fields needs ALL of them: shadows at Medium's resolution
    // and cascades but not its distance is no row.
    HE::ProjectSettings m;
    HE::applyQualityPreset(HE::QualityPreset::Medium, m.graphics, m.shadows);
    CHECK(levelOf(QualitySetting::Shadows, m) == QualityLevel::Medium);
    m.shadows.distance = 321.0f;
    CHECK(levelOf(QualitySetting::Shadows, m) == QualityLevel::Custom);
}

TEST_CASE("Quality levels: setting one area writes only its fields")
{
    HE::ProjectSettings s;
    HE::applyQualityPreset(HE::QualityPreset::Ultra, s.graphics, s.shadows);
    const HE::ProjectGraphics before = s.graphics;

    REQUIRE(HE::setQualityLevelOf(QualitySetting::Textures, QualityLevel::Low, s.graphics, s.shadows));
    CHECK(s.graphics.textureQuality == 0);
    CHECK(s.graphics.antiAliasing == before.antiAliasing);       // the rest is still Ultra's
    CHECK(s.graphics.giEnabled == before.giEnabled);
    CHECK(s.shadows.resolution == 4096);
    CHECK(levelOf(QualitySetting::Textures, s) == QualityLevel::Low);
    CHECK(levelOf(QualitySetting::Overall, s) == QualityLevel::Custom);   // no longer a preset

    REQUIRE(HE::setQualityLevelOf(QualitySetting::Shadows, QualityLevel::Medium, s.graphics, s.shadows));
    CHECK(s.shadows.resolution == 2048);
    CHECK(s.shadows.cascadeCount == 3);
    CHECK(s.shadows.distance == doctest::Approx(200.0f));

    REQUIRE(HE::setQualityLevelOf(QualitySetting::RayTracedReflections, QualityLevel::Low, s.graphics, s.shadows));
    CHECK_FALSE(s.graphics.giReflectionsEnabled);
    CHECK(s.graphics.giReflBounces == 1);

    // Overall is the preset; Custom keeps what is there; nonsense is refused.
    REQUIRE(HE::setQualityLevelOf(QualitySetting::Overall, QualityLevel::Medium, s.graphics, s.shadows));
    CHECK(HE::detectQualityPreset(s.graphics, s.shadows) == HE::QualityPreset::Medium);
    const HE::ProjectGraphics kept = s.graphics;
    CHECK(HE::setQualityLevelOf(QualitySetting::Textures, QualityLevel::Custom, s.graphics, s.shadows));
    CHECK(s.graphics.textureQuality == kept.textureQuality);
    CHECK_FALSE(HE::setQualityLevelOf(QualitySetting::Textures, static_cast<QualityLevel>(9), s.graphics, s.shadows));
    CHECK_FALSE(HE::setQualityLevelOf(static_cast<QualitySetting>(42), QualityLevel::Low, s.graphics, s.shadows));

    // The fields each area is made of exist in the name table, so the player store
    // can keep them one by one.
    for (int a = 1; a < HE::kQualitySettingCount; ++a)
    {
        const auto fields = HE::qualityAreaFields(static_cast<QualitySetting>(a));
        INFO("area ", HE::qualitySettingName(static_cast<QualitySetting>(a)));
        CHECK_FALSE(fields.empty());
        for (const std::string& f : fields)
        {
            float v = 0.0f;
            CHECK_MESSAGE(HE::getQualityField(s.graphics, s.shadows, f, v), f);
        }
    }
    CHECK(HE::qualityAreaFields(QualitySetting::Overall).empty());
}

TEST_CASE("Quality levels: the settings rows work in levels, over the player store")
{
    Clean clean;
    Recorder rec;
    HE::impl::settings::install(rec.host());
    namespace S = HE::impl::settings;

    // The project's own values: textures read High (the lowest row with value 2).
    CHECK(S::qualityLevel(areaIndex(QualitySetting::Textures)) == kHigh);

    CHECK(S::setQualityLevel(areaIndex(QualitySetting::Textures), kLow));
    CHECK(rec.graphics.textureQuality == 0);
    CHECK(S::qualityLevel(areaIndex(QualitySetting::Textures)) == kLow);
    // Shadows are untouched: the project's 2048 / 3 cascades / 250 m is exactly High's row.
    CHECK(S::qualityLevel(areaIndex(QualitySetting::Shadows)) == kHigh);

    // Three texture levels: asking for Ultra stores High's value, so it reads High.
    CHECK(S::setQualityLevel(areaIndex(QualitySetting::Textures), kUltra));
    CHECK(rec.graphics.textureQuality == 2);
    CHECK(S::qualityLevel(areaIndex(QualitySetting::Textures)) == kHigh);

    // Overall is the preset; the answer for Overall is the preset name's level.
    CHECK(S::setQualityLevel(areaIndex(QualitySetting::Overall), kHigh));
    CHECK(S::qualityLevel(areaIndex(QualitySetting::Overall)) == kHigh);
    CHECK(S::qualityPreset() == "High");
    CHECK(S::setQualityLevel(areaIndex(QualitySetting::AntiAliasing), kUltra));
    CHECK(rec.graphics.antiAliasing == 3);
    CHECK(S::qualityLevel(areaIndex(QualitySetting::Overall)) == kCustom);   // one area moved off High

    // Custom keeps; bad input is refused and changes nothing.
    const int calls = rec.calls;
    CHECK(S::setQualityLevel(areaIndex(QualitySetting::Textures), kCustom));
    CHECK_FALSE(S::setQualityLevel(99, kLow));
    CHECK_FALSE(S::setQualityLevel(areaIndex(QualitySetting::Textures), 9));
    CHECK(S::qualityLevel(99) == kCustom);
    CHECK(rec.calls == calls);

    CHECK(S::setQualityLevel(areaIndex(QualitySetting::Reflections), kUltra));
    CHECK(rec.graphics.ssrEnabled);
    CHECK(S::qualityLevel(areaIndex(QualitySetting::Reflections)) == kUltra);

    // And it all goes back to the project's values with the rest of the store.
    S::resetToDefaults();
    CHECK(rec.graphics.textureQuality == 2);
    CHECK_FALSE(rec.graphics.ssrEnabled);
}

TEST_CASE("Quality levels: the registry rows carry the enum types on their pins and run on them")
{
    Clean clean;
    Recorder rec;
    HE::impl::settings::install(rec.host());

    // The public rows (Engine::Settings::Graphics) carry their own enums.
    const HE::impl::ApiFn* get = HE::impl::find("Settings.Graphics.level");
    const HE::impl::ApiFn* set = HE::impl::find("Settings.Graphics.setLevel");
    REQUIRE(get); REQUIRE(set);
    const std::string settingKey = "engine:Settings.Graphics.QualitySetting";
    const std::string levelKey   = "engine:Settings.Graphics.QualityLevel";

    // The pins: Enum, and which enum — the editor draws them in its name and a Switch
    // on Enum connects to them.
    REQUIRE(get->params.size() == 1);
    CHECK(get->params[0].type == HorizonCode::PinType::Enum);
    CHECK(std::string(get->params[0].typeName) == settingKey);
    REQUIRE(get->results.size() == 1);
    CHECK(get->results[0].type == HorizonCode::PinType::Enum);
    CHECK(std::string(get->results[0].typeName) == levelKey);
    REQUIRE(set->params.size() == 2);
    // The node pin built from it keeps the key (toFuncParam is the one place that does).
    const HorizonCode::FuncParam fp = HE::impl::toFuncParam(get->results[0]);
    CHECK(fp.typeName == levelKey);

    HE::impl::Ctx ctx;
    auto asEnum = [](int v, const std::string& tn) { Value e = Value::ofInt(v); e.type = HorizonCode::PinType::Enum; e.typeName = tn; return e; };
    const auto ok = set->invoke(ctx, { asEnum(areaIndex(QualitySetting::Textures), settingKey), asEnum(kLow, levelKey) });
    REQUIRE(ok.size() == 1);
    CHECK(ok[0].b);
    const auto level = get->invoke(ctx, { asEnum(areaIndex(QualitySetting::Textures), settingKey) });
    REQUIRE(level.size() == 1);
    CHECK(level[0].type == HorizonCode::PinType::Enum);
    CHECK(level[0].i == kLow);
    CHECK(level[0].typeName == levelKey);   // the result says which enum it is
}
