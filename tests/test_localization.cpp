// The game's texts in more than one language (HE::loc, docs/localization-2026-12-25.md): the table
// and its .csv, which language runs, patterns with numbers and plurals, "loc:" texts on the screen, the
// player's choice in the settings, the asset on its way from the file to the game.
#include "doctest.h"
#include "TestFsUtil.h"
#include <Localization/Localization.h>
#include <ContentManager/ContentManager.h>
#include <Hpak/ReachFilter.h>
#include <Hpak/HpakWriter.h>
#include <Hpak/ProjectExporter.h>
#include <nlohmann/json.hpp>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/HorizonScene.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/UISystem.h>
#include <Renderer/UIFont.h>
#include <UIWidget/UIElements.h>
#include "StringTableImporter.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace loc = HE::loc;
namespace settings = HE::impl::settings;
using HorizonCode::Value;

namespace {

const char* const kCsv =
    "key,de,en,comment\n"
    "menu.start,Spiel starten,Start Game,the first row\n"
    "menu.quit,\"Beenden, bitte\",\"Quit, please\",\n"
    "cores,\"{n, plural, one {# Kern} other {# Kerne}}\",\"{n, plural, one {# core} other {# cores}}\",\n"
    "hit,{name} trifft,{name} hits,\n"
    "only.german,Nur hier,,\n";

// The tables and the settings are the process's: every case starts and ends without any.
struct Clean
{
    Clean()  { wipe(); }
    ~Clean() { wipe(); }
    static void wipe() { settings::uninstall(); settings::resetToDefaults(); loc::setTables({}); loc::chooseLanguage({}); }
};

void use(const std::string& csv, const std::string& language)
{
    std::string error;
    const auto t = loc::tableFromCsv(csv, &error);
    REQUIRE_MESSAGE(t.has_value(), error);
    loc::setTables({ *t });
    loc::chooseLanguage({ language });
}

std::vector<Value> call(const char* id, const std::vector<Value>& args = {})
{
    const HE::impl::ApiFn* fn = HE::impl::find(id);
    REQUIRE_MESSAGE(fn != nullptr, std::string(id));
    HE::impl::Ctx ctx;
    return fn->invoke(ctx, args);
}

Value strings(const std::vector<std::string>& in)
{
    Value v; v.isArray = true;
    for (const std::string& s : in) v.items.push_back(Value::ofString(s));
    return v;
}

} // namespace

TEST_CASE("Localization: a .csv becomes a table, and the table survives its asset payload")
{
    std::string error;
    const auto t = loc::tableFromCsv(kCsv, &error);
    REQUIRE_MESSAGE(t.has_value(), error);
    CHECK(t->languages == std::vector<std::string>{ "de", "en" });   // "comment" is for the translator
    REQUIRE(t->rows.size() == 5);
    CHECK(t->rows[1].second[1] == "Quit, please");

    const auto back = loc::tableFromJson(loc::tableToJson(*t));
    REQUIRE(back.has_value());
    CHECK(back->languages == t->languages);
    CHECK(back->rows == t->rows);
}

TEST_CASE("Localization: the ways spreadsheets write a .csv")
{
    // German Excel: BOM, semicolons, CRLF; a quote inside a cell, a line break inside one, \n written out.
    const auto t = loc::tableFromCsv("\xEF\xBB\xBFKey;DE;pt_br\r\na;\"Er sagt \"\"ja\"\"\";x\r\n;;only a comment line\r\nb;\"zwei\nZeilen\";c\\nd\r\n");
    REQUIRE(t.has_value());
    CHECK(t->languages == std::vector<std::string>{ "de", "pt-BR" });
    REQUIRE(t->rows.size() == 2);
    CHECK(t->rows[0].second[0] == "Er sagt \"ja\"");
    CHECK(t->rows[1].second[0] == "zwei\nZeilen");
    CHECK(t->rows[1].second[1] == "c\nd");
    // A short row has no text in the columns it lacks; tabs separate too.
    const auto tab = loc::tableFromCsv("key\tde\ten\nx\tJa, gern\n");
    REQUIRE(tab.has_value());
    CHECK(tab->rows[0].second[0] == "Ja, gern");
    CHECK(tab->rows[0].second[1] == "");

    std::string why;
    CHECK_FALSE(loc::tableFromCsv("level,score\n1,2\n", &why).has_value());
    CHECK(why.find("key") != std::string::npos);
    CHECK_FALSE(loc::tableFromCsv("key,comment\na,b\n", &why).has_value());
    CHECK_FALSE(loc::tableFromCsv("key,de\na,1\na,2\n", &why).has_value());
    CHECK(why.find("\"a\"") != std::string::npos);
    CHECK_FALSE(loc::tableFromCsv("key,de,DE\na,1,2\n", &why).has_value());
    CHECK_FALSE(loc::tableFromCsv("key,de\na,\"open\n", &why).has_value());
    CHECK_FALSE(loc::tableFromCsv("", &why).has_value());
}

TEST_CASE("Localization: which language runs")
{
    Clean clean;
    const std::vector<std::string> have{ "de", "en", "pt-BR", "zh-Hans" };
    CHECK(loc::bestMatch("de-AT", have) == "de");
    CHECK(loc::bestMatch("EN_us", have) == "en");
    CHECK(loc::bestMatch("pt-PT", have) == "pt-BR");
    CHECK(loc::bestMatch("zh-Hant", have) == "");   // the other script is not readable
    CHECK(loc::bestMatch("fr", have) == "");
    CHECK(loc::bestMatch("", have) == "");

    CHECK(loc::language() == "");
    CHECK(loc::text("menu.start") == "menu.start");   // no table at all
    use(kCsv, "en-GB");
    CHECK(loc::language() == "en");
    CHECK(loc::text("menu.start") == "Start Game");
    const std::uint32_t before = loc::revision();
    loc::chooseLanguage({ "fr", "de" });               // the first one there is
    CHECK(loc::language() == "de");
    CHECK(loc::revision() != before);
    loc::chooseLanguage({ "fr" });
    CHECK(loc::language() == "de");                    // none: the source language, the first column

    loc::chooseLanguage({ "en" });
    CHECK(loc::text("only.german") == "Nur hier");     // not translated yet: readable, not empty
    CHECK(loc::text("no.such.key") == "no.such.key");
    CHECK(loc::hasKey("hit"));
    CHECK_FALSE(loc::hasKey("no.such.key"));
    CHECK(loc::nativeName("de") == "Deutsch");
    CHECK(loc::nativeName("pt-PT") == "Português (PT)");
    CHECK(loc::nativeName("tlh") == "tlh");
}

TEST_CASE("Localization: a dialect takes from its base, and a later table wins")
{
    Clean clean;
    const auto a = loc::tableFromCsv("key,en,de,de-AT\ntomato,tomato,Tomate,Paradeiser\nbread,bread,Brot,\n");
    const auto b = loc::tableFromCsv("key,de\nbread,Semmel\n");
    REQUIRE((a && b));
    loc::setTables({ *a });
    loc::chooseLanguage({ "de-AT" });
    CHECK(loc::text("tomato") == "Paradeiser");
    CHECK(loc::text("bread") == "Brot");
    loc::setTables({ *a, *b });                        // the choice outlives new tables
    CHECK(loc::language() == "de-AT");
    CHECK(loc::text("bread") == "Semmel");
}

TEST_CASE("Localization: patterns")
{
    const auto f = [](const char* p, const loc::Args& a, const char* l = "en") { return loc::format(p, a, l); };
    CHECK(f("{name} hits", { { "name", "Anna" } }) == "Anna hits");
    CHECK(f("{name} hits", {}) == "{name} hits");      // what is missing can be seen
    CHECK(f("{n, plural, one {# core} other {# cores}}", { { "n", "1" } }) == "1 core");
    CHECK(f("{n, plural, one {# core} other {# cores}}", { { "n", "1200" } }) == "1,200 cores");
    CHECK(f("{n, plural, =0 {none} one {one} other {#}}", { { "n", "0" } }) == "none");
    CHECK(f("{n, plural, one {a {name}} other {{name}s, #}}", { { "n", "3" }, { "name", "crow" } }) == "crows, 3");
    CHECK(f("{who, select, anna {her} other {their}} suit", { { "who", "anna" } }) == "her suit");
    CHECK(f("{who, select, anna {her} other {their}} suit", { { "who", "Bo" } }) == "their suit");
    CHECK(f("{x, number}", { { "x", "1234.5" } }, "de") == "1.234,5");
    CHECK(f("{x, number, integer}", { { "x", "1234.5" } }, "en") == "1,234");   // to even, as printf rounds
    CHECK(f("{x, number, .00}", { { "x", "2.5" } }, "de") == "2,50");
    CHECK(f("don't '{name}' it''s", { { "name", "x" } }) == "don't {name} it's");
    // An argument is a text, not a pattern: a player called "{n}" stays that.
    CHECK(f("{name}", { { "name", "{n}" }, { "n", "7" } }) == "{n}");
    // Broken: as written, never half a text.
    CHECK(f("{n, plural, one {# core}", { { "n", "1" } }) == "{n, plural, one {# core}");
    CHECK(f("{n, date}", { { "n", "1" } }) == "{n, date}");
    CHECK(f("{", {}) == "{");
    CHECK(f("{n, plural, one {x}}", { { "n", "5" } }) == "{n, plural, one {x}}");   // no "other"
}

TEST_CASE("Localization: plural categories of the languages (CLDR)")
{
    struct Row { const char* language; const char* number; const char* category; };
    const Row rows[] = {
        { "en", "1", "one" }, { "en", "1.0", "other" }, { "en", "0", "other" }, { "en", "-1", "one" }, { "de", "2", "other" },
        { "fr", "0", "one" }, { "fr", "1.5", "one" }, { "fr", "2", "other" }, { "pt-BR", "0", "one" }, { "pt-PT", "0", "other" },
        { "es", "1", "one" }, { "ja", "1", "other" }, { "zh-Hans", "1", "other" }, { "tr", "1", "one" },
        { "pl", "1", "one" }, { "pl", "2", "few" }, { "pl", "5", "many" }, { "pl", "12", "many" }, { "pl", "22", "few" }, { "pl", "21", "many" }, { "pl", "1.5", "other" },
        { "ru", "1", "one" }, { "ru", "21", "one" }, { "ru", "11", "many" }, { "ru", "3", "few" }, { "ru", "13", "many" }, { "ru", "1.5", "other" },
        { "cs", "1", "one" }, { "cs", "3", "few" }, { "cs", "5", "other" }, { "cs", "1.5", "many" },
        { "ro", "1", "one" }, { "ro", "0", "few" }, { "ro", "19", "few" }, { "ro", "20", "other" }, { "ro", "101", "few" },
        { "hr", "21", "one" }, { "hr", "11", "other" }, { "hr", "2", "few" }, { "hr", "1.2", "few" },
        { "sl", "101", "one" }, { "sl", "2", "two" }, { "sl", "3", "few" }, { "sl", "5", "other" },
        { "lt", "1", "one" }, { "lt", "2", "few" }, { "lt", "11", "other" }, { "lt", "1.5", "many" },
        { "lv", "0", "zero" }, { "lv", "1", "one" }, { "lv", "11", "zero" }, { "lv", "2", "other" },
        { "ar", "0", "zero" }, { "ar", "2", "two" }, { "ar", "5", "few" }, { "ar", "11", "many" }, { "ar", "100", "other" },
        { "he", "1", "one" }, { "he", "2", "two" }, { "he", "3", "other" }, { "da", "1.5", "one" }, { "is", "21", "one" },
        { "en", "Anna", "other" }, { "en", "", "other" } };
    for (const Row& r : rows)
        CHECK_MESSAGE(std::string(loc::pluralCategory(r.number, r.language)) == r.category, (std::string(r.language) + " " + r.number));
}

TEST_CASE("Localization: numbers")
{
    CHECK(loc::number(1234567.891, 2, "en") == "1,234,567.89");
    CHECK(loc::number(1234567.891, 2, "de") == "1.234.567,89");
    CHECK(loc::number(1234.5, -1, "fr") == "1\xC2\xA0" "234,5");
    CHECK(loc::number(1234, 0, "es") == "1234");       // Spanish groups from five digits on
    CHECK(loc::number(12345, 0, "es") == "12.345");
    CHECK(loc::number(1234, 0, "de-CH") == "1\xE2\x80\x99" "234");
    CHECK(loc::number(-0.001, 2, "en") == "0.00");
    CHECK(loc::number(-5, -1, "en") == "-5");
    CHECK(loc::number(0.1, -1, "de") == "0,1");
    CHECK(loc::number(999, 0, "en") == "999");
}

TEST_CASE("Localization: a live text follows the language wherever it is shown")
{
    Clean clean;
    use(kCsv, "de");
    const std::string shown = loc::live("cores", { { "n", "3" } });
    std::string scratch;
    CHECK(loc::resolve(shown, scratch) == "3 Kerne");
    loc::chooseLanguage({ "en" });
    CHECK(loc::resolve(shown, scratch) == "3 cores");
    CHECK(loc::resolve("loc:menu.start", scratch) == "Start Game");
    const std::string plain = "Start Game";
    CHECK(&loc::resolve(plain, scratch) == &plain);     // nothing is copied for a text that is none
    CHECK(loc::resolve(loc::live("hit", { { "name", "a=b|c" } }), scratch) == "a=b|c hits");

    // Measured and drawn as the text it stands for, not as "loc:...".
    const HE::UITextLayout opts;
    const auto width = [&](const std::string& s) { return HE::measureUIText(s, 20.0f, 0.0f, opts).x; };
    CHECK(width("loc:menu.start") == doctest::Approx(width("Start Game")));
    std::vector<UIRenderObject> a, b;
    HE::emitUITextGlyphs("loc:menu.start", { 0, 0 }, { 400, 40 }, 20.0f, glm::vec4(1), 0, false, a);
    HE::emitUITextGlyphs("Start Game", { 0, 0 }, { 400, 40 }, 20.0f, glm::vec4(1), 0, false, b);
    CHECK(a.size() == b.size());
    REQUIRE(!a.empty());

    // A widget's text that sizes itself measures again after the change, markup included.
    for (const bool rich : { false, true })
    {
        HE::UIText t;
        t.text = "loc:menu.start"; t.autoSize = true; t.richText = rich;
        loc::chooseLanguage({ "en" });
        t.applyAutoSize(0.0f, 1.0f);
        const float english = t.sizeX;
        loc::chooseLanguage({ "de" });
        t.applyAutoSize(0.0f, 1.0f);
        CHECK(t.sizeX > english);
    }
}

TEST_CASE("Localization: a HUD text wraps and shrinks to its element")
{
    HorizonWorld world;
    auto& reg = world.registry();
    const auto canvas = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(canvas);
    const auto e = world.createEntity("text");
    UIElementComponent el; el.position = { 0, 0 }; el.size = { 200, 30 };
    reg.emplace<UIElementComponent>(e, el);
    auto& txt = reg.emplace<UITextComponent>(e);
    txt.text = "A sentence that is far too long for its little box"; txt.fontSize = 24.0f;

    struct Box { float left = 1e9f, right = -1e9f, top = 1e9f, bottom = -1e9f; };
    const auto drawn = [&]
    {
        std::vector<UIRenderObject> out;
        UISystem::extract(world, 1920.0f, 1080.0f, out);
        Box b;
        for (const auto& o : out)
            if (o.type == 2)
            {
                b.left = std::min(b.left, o.position.x); b.right = std::max(b.right, o.position.x + o.size.x);
                b.top = std::min(b.top, o.position.y); b.bottom = std::max(b.bottom, o.position.y + o.size.y);
            }
        return b;
    };
    const Box plain = drawn();
    REQUIRE(plain.right > plain.left);
    txt.wrap = true;
    const Box wrapped = drawn();
    CHECK(wrapped.right - wrapped.left < plain.right - plain.left);
    CHECK(wrapped.bottom - wrapped.top > 1.5f * (plain.bottom - plain.top));
    txt.shrinkToFit = true;
    const Box both = drawn();
    CHECK(both.bottom - both.top < wrapped.bottom - wrapped.top);
    txt.wrap = false; txt.text = "A sentence, a little too long";
    txt.shrinkToFit = false; const Box over = drawn();
    txt.shrinkToFit = true;  const Box fits = drawn();
    CHECK(fits.right - fits.left < over.right - over.left);
    // Never below half the size, and a text that fits stays as it is.
    txt.text = std::string(400, 'x');
    txt.shrinkToFit = false; const float full = drawn().right - drawn().left;
    txt.shrinkToFit = true;  CHECK(drawn().right - drawn().left == doctest::Approx(full * 0.5f).epsilon(0.03));
    txt.text = "Hi"; const float hi = drawn().right; txt.shrinkToFit = false; CHECK(drawn().right == doctest::Approx(hi));

    // Both are written only when set, and come back.
    txt.wrap = txt.shrinkToFit = true;
    std::vector<uint8_t> bytes;
    REQUIRE(SceneSerializer().saveToMemory(world, bytes));
    HorizonWorld again;
    REQUIRE(SceneSerializer().loadFromMemory(again, bytes));
    bool found = false;
    for (auto [id, t] : again.registry().view<UITextComponent>().each()) { found = true; CHECK(t.wrap); CHECK(t.shrinkToFit); }
    CHECK(found);
}

TEST_CASE("Localization: the player's language is chosen, saved and forgotten with the settings")
{
    Clean clean;
    use(kCsv, "de");
    settings::Host host; host.language = "de";
    settings::install(host);
    CHECK(loc::language() == "de");                    // the project's
    CHECK(call("Localization.setLanguage", { Value::ofString("en-US") })[0].b);
    CHECK(call("Localization.language")[0].s == "en");
    CHECK_FALSE(call("Localization.setLanguage", { Value::ofString("fr") })[0].b);
    CHECK(loc::language() == "en");

    settings::Values back;
    REQUIRE(settings::fromJson(settings::toJson(settings::values()), back));
    CHECK(back.language.value_or("") == "en");
    settings::set({});                                  // as after a reset
    CHECK(loc::language() == "de");
    settings::set(back);                                // as after loading the save
    CHECK(loc::language() == "en");
    CHECK(settings::fromJson(R"({"language":7})", back));
    CHECK_FALSE(back.language.has_value());
    CHECK(call("Localization.setLanguage", { Value::ofString("") })[0].b);   // back to not chosen
    CHECK(loc::language() == "de");
    CHECK_FALSE(settings::values().language.has_value());
}

TEST_CASE("Localization: the script functions")
{
    Clean clean;
    use(kCsv, "en");
    CHECK(call("Localization.text", { Value::ofString("cores"), strings({ "n=1" }) })[0].s == "1 core");
    CHECK(call("Localization.text", { Value::ofString("menu.quit") })[0].s == "Quit, please");
    std::string scratch;
    CHECK(loc::resolve(call("Localization.live", { Value::ofString("hit"), strings({ "name=Anna" }) })[0].s, scratch) == "Anna hits");
    const auto languages = call("Localization.languages");
    REQUIRE(languages[0].items.size() == 2);
    CHECK(languages[0].items[1].s == "en");
    CHECK(call("Localization.nativeName", { Value::ofString("en") })[0].s == "English");
    CHECK(call("Localization.hasKey", { Value::ofString("hit") })[0].b);
    CHECK(call("Localization.formatNumber", { Value::ofDouble(1234.5), Value::ofInt(1) })[0].s == "1,234.5");
    for (const Value& v : call("Localization.systemLanguages")[0].items) CHECK_FALSE(v.s.empty());
}

TEST_CASE("Localization: from the .csv to the running game")
{
    Clean clean;
    const auto dir = std::filesystem::temp_directory_path() / "he_test_localization";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir / "Content");
    { std::ofstream(dir / "Texts.csv", std::ios::binary) << kCsv; std::ofstream(dir / "Levels.csv", std::ios::binary) << "level,score\n1,2\n"; }
    CHECK(StringTableImporter::isStringTable(dir / "Texts.csv"));
    CHECK_FALSE(StringTableImporter::isStringTable(dir / "Levels.csv"));   // asset_compiler walks past it
    CHECK(StringTableImporter::import(dir / "Levels.csv", dir / "Content") == nullptr);
    REQUIRE(StringTableImporter::import(dir / "Texts.csv", dir / "Content") != nullptr);

    ContentManager cm((dir / "Content").string());
    CHECK(loc::refreshFromContent(cm) == 1);           // found by type: nothing references it
    loc::chooseLanguage({ "en" });
    CHECK(loc::text("menu.start") == "Start Game");

    // And the pack ships it for the same reason.
    const auto types = HE::reach::engineImplicitRoots().types;
    CHECK(std::find(types.begin(), types.end(), static_cast<uint16_t>(HE::AssetType::StringTable)) != types.end());
    he_test::removeAllQuiet(dir);
}

TEST_CASE("Localization: an asset's name can say which language it is for")
{
    CHECK(HE::loc::languageOfName("Content/Fonts/Noto.ja.hasset") == "ja");
    CHECK(HE::loc::languageOfName("Logo.pt-BR") == "pt-BR");
    CHECK(HE::loc::languageOfName("Content/v1.de/Logo.hasset").empty());
    CHECK(HE::loc::languageOfName("Rock.big.hasset").empty());
    CHECK(HE::loc::languageOfName("Rock.hasset").empty());
}

TEST_CASE("Localization: a picture made for a language takes the place of the one a scene names")
{
    Clean clean;
    const auto dir = std::filesystem::temp_directory_path() / "he_test_localized_assets";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    HE::UUID logo, german, brazilian, other;
    {
        ContentManager cm(dir.string());
        auto save = [&](const char* path, HE::UUID& id) {
            TextureAsset t; t.type = HE::AssetType::Texture; t.name = path; t.path = path;
            t.width = 1; t.height = 1; t.channels = 4; t.data = std::vector<uint8_t>(4, 0x55);
            REQUIRE(cm.saveAsset(t)); id = t.id;
        };
        save("Logo.hasset", logo); save("Logo.de.hasset", german); save("Logo.pt-BR.hasset", brazilian); save("Other.hasset", other);
    }
    loc::setTables({ loc::Table{ { "en", "de", "pt" }, { { "k", { "Yes", "Ja", "Sim" } } } } });
    auto check = [&](ContentManager& cm)
    {
        loc::chooseLanguage({ "de" });
        CHECK(cm.localized(logo) == german);
        CHECK(cm.getTexture(german) != nullptr);          // loaded, so what asks can draw it
        CHECK(cm.localized(other) == other);
        CHECK(cm.localized(german) == german);
        loc::chooseLanguage({ "pt" });
        CHECK(cm.localized(logo) == brazilian);           // the best there is
        loc::chooseLanguage({ "en" });
        CHECK(cm.localized(logo) == logo);
    };
    ContentManager loose(dir.string());
    loose.scanContentDirectory();
    check(loose);

    // The export takes the variants along with what a scene names, and a font made for a language always.
    using HE::reach::Node;
    std::vector<Node> nodes(5);
    nodes[0].path = "Logo.hasset"; nodes[1].path = "Logo.de.hasset"; nodes[2].path = "Other.de.hasset"; nodes[3].path = "Noto.ja.hasset"; nodes[4].path = "Noto.hasset";
    nodes[3].type = nodes[4].type = static_cast<uint16_t>(HE::AssetType::Font);
    HE::reach::Roots roots;
    roots.paths = { "Logo.hasset" };
    CHECK(HE::reach::computeReachable(nodes, roots).reachable == std::vector<uint8_t>{ 1, 1, 0, 1, 0 });

    HpakWriter writer;
    Hpak::PackSettings settings;
    settings.codec = Hpak::Codec::Store;
    writer.addDirectory(dir, settings);
    nlohmann::json index = nlohmann::json::object();      // what an export writes beside them (addAssetPathIndex)
    for (const auto& [path, id] : writer.packedPaths()) index[path] = std::to_string(id.hi) + ":" + std::to_string(id.lo);
    const std::string text = index.dump();
    writer.addEntry(sceneUuidForPath(kAssetPathIndexEntry), std::vector<uint8_t>(text.begin(), text.end()), settings);
    const auto pak = dir / "game.hpak";
    REQUIRE(writer.write(pak.string()));
    ContentManager packed("");
    REQUIRE(packed.mountPak(pak.string()));
    check(packed);
    he_test::removeAllQuiet(dir);
}

TEST_CASE("Localization: a table goes back into its .csv without losing what is not a text")
{
    const std::string csv = "\xEF\xBB\xBFkey;de;Comment;en\r\n;;Menu;\r\nstart;Los;\"a button; short\";Go\r\nend;Ende;;\"The \"\"End\"\"\"\r\nold;Alt;;Old\r\n";
    auto t = loc::tableFromCsv(csv);
    REQUIRE(t);
    CHECK(loc::tableToCsv(*t, csv) == csv);               // nothing changed: not a byte

    t->rows[0].second[1] = "Start; now\nplease";
    t->rows.erase(t->rows.begin() + 2);
    t->languages.push_back("fr");
    for (auto& r : t->rows) r.second.push_back("");
    t->rows.push_back({ "new", { "Neu", "New", "Nouveau" } });
    const std::string out = loc::tableToCsv(*t, csv);
    CHECK(out == "\xEF\xBB\xBFkey;de;Comment;en;fr\r\n;;Menu;;\r\nstart;Los;\"a button; short\";\"Start; now\\nplease\";\r\n"
                 "end;Ende;;\"The \"\"End\"\"\";\r\nnew;Neu;;New;Nouveau\r\n");
    const auto back = loc::tableFromCsv(out);
    REQUIRE(back);
    CHECK(back->rows == t->rows);
    CHECK(back->languages == t->languages);

    const auto fresh = loc::tableFromCsv(loc::tableToCsv(*t));
    REQUIRE(fresh);
    CHECK(fresh->rows == t->rows);
}

TEST_CASE("Localization: two people's changes to one table both stay")
{
    const loc::Table base{ { "de", "en" }, { { "a", { "A", "a" } }, { "b", { "B", "b" } }, { "c", { "C", "c" } } } };
    loc::Table mine = base, theirs = base;
    mine.rows[0].second[1] = "mine";
    mine.rows.erase(mine.rows.begin() + 1);
    mine.rows.push_back({ "m", { "M", "" } });
    theirs.rows[0].second = { "theirs", "theirs" };
    theirs.languages.push_back("fr");
    for (auto& r : theirs.rows) r.second.push_back("f");
    theirs.rows.push_back({ "t", { "T", "t", "f" } });
    const loc::Table out = loc::mergeTables(base, mine, theirs);
    CHECK(out.languages == std::vector<std::string>{ "de", "en", "fr" });
    REQUIRE(out.rows.size() == 4);
    CHECK(out.rows[0] == std::pair<std::string, std::vector<std::string>>{ "a", { "theirs", "mine", "f" } });
    CHECK(out.rows[1].first == "c");
    CHECK(out.rows[2].first == "t");
    CHECK(out.rows[3] == std::pair<std::string, std::vector<std::string>>{ "m", { "M", "", "" } });
}
