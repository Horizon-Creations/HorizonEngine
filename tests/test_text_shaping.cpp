#include "doctest.h"
#include <Backends/Software/SoftwareRaster.h>
#include <Localization/Localization.h>
#include <Renderer/UIFont.h>
#include <Renderer/UITextShaping.h>
#include <Types/Enums.h>
#include <UIWidget/UIElements.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// Text that is not Latin: characters the atlas lacks, breaks without spaces, letters that join, lines that run
// from right to left (docs/localization-2026-12-25.md).

using namespace HE;

namespace
{
    std::vector<std::uint32_t> drawn(const std::string& s)
    {
        std::vector<std::uint32_t> out;
        for (const UIShapedChar& c : uiVisualOrder(uiShapeText(s), uiReadsRtl(s))) if (c.cp) out.push_back(c.cp);
        return out;
    }
    using Cps = std::vector<std::uint32_t>;

    struct NoSystemFonts { NoSystemFonts() { uiUseSystemFonts(false); } ~NoSystemFonts() { uiUseSystemFonts(true); } };
}

TEST_CASE("Text: a character the atlas lacks comes from the font's own file, in an atlas of its own")
{
    uiResetSharedFontForTests();
    NoSystemFonts off;
    const BakedUIFont& font = sharedUIFont();
    REQUIRE(font.glyph(0x0416) == nullptr);        // Ж: no Cyrillic was asked for
    const UIGlyphRef zhe = uiGlyphFor(font, 0, 0x0416);
    REQUIRE(zhe.glyph != nullptr);
    CHECK(zhe.key != 0);
    CHECK(UIFontCache::find(zhe.key) == zhe.font);  // what a backend uploads under that key
    CHECK(uiGlyphFor(font, 0, 0x0434).key == zhe.key);
    CHECK(uiGlyphFor(font, 0, 'A').key == 0);
    CHECK(uiGlyphFor(font, 0, 0x4E2D).glyph == nullptr);   // nobody here has Chinese
    CHECK(uiGlyphFor(font, 0, 0x200B).glyph == nullptr);

    // Drawn as wide as measured, and as large as the same font baked with Cyrillic from the start.
    const std::string word = "\xD0\x96\xD0\xB4";
    const float w = measureUIText(word, 32.0f, 0.0f, {}).x;
    CHECK(w > 20.0f);
    std::vector<UIRenderObject> out;
    emitUITextGlyphs(word, { 0, 0 }, { 200, 40 }, 32.0f, { 1, 1, 1, 1 }, 0, false, out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].fontAtlasKey == zhe.key);
    uiResetSharedFontForTests();
    REQUIRE(uiSetFontScripts(UIFontScriptCyrillic));
    CHECK(measureUIText(word, 32.0f, 0.0f, {}).x == doctest::Approx(w).epsilon(0.02));
    uiResetSharedFontForTests();
}

TEST_CASE("Text: the running language's texts share one atlas")
{
    uiResetSharedFontForTests();
    NoSystemFonts off;
    loc::setTables({ loc::Table{ { "en", "el" }, { { "a", { "Yes", "\xCE\x9D\xCE\xB1\xCE\xB9" } } } } });   // Ναι
    loc::chooseLanguage({ "el" });
    const BakedUIFont& font = sharedUIFont();
    const UIGlyphRef nu = uiGlyphFor(font, 0, 0x039D);
    REQUIRE(nu.glyph != nullptr);
    CHECK(uiGlyphFor(font, 0, 0x03B1).key == nu.key);
    CHECK(uiGlyphFor(font, 0, 0x03A9).key != nu.key);      // Ω is in no text: its block
    CHECK(nu.font->atlasW <= 512);
    loc::setTables({});
    loc::chooseLanguage({});
}

#if defined(_WIN32)
TEST_CASE("Text: the system's fonts fill in what the game's lack")
{
    uiResetSharedFontForTests();
    const BakedUIFont& font = sharedUIFont();
    for (const std::uint32_t cp : { 0x05D0u, 0xFE8Du, 0x0E01u })   // Hebrew, a joined Arabic form, Thai: fonts every Windows has
    {
        CAPTURE(cp);
        const UIGlyphRef r = uiGlyphFor(font, 0, cp);
        CHECK(r.glyph != nullptr);
        CHECK(r.key != 0);
    }
}

TEST_CASE("Text: a font of the project comes before the system's, the one for the running language first")
{
    uiResetSharedFontForTests();
    int japanese = 0, korean = 0;
    auto file = [](const char* name) {
        std::ifstream in(std::string("C:/Windows/Fonts/") + name, std::ios::binary);
        return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    uiSetFallbackFonts({ { 9001, "ko", [&] { ++korean; return file("malgun.ttf"); } }, { 9002, "ja", [&] { ++japanese; return file("YuGothR.ttc"); } } });
    loc::setTables({ loc::Table{ { "ja", "ko" }, { { "k", { "\xE4\xB8\xAD", "\xE4\xB8\xAD" } } } } });
    loc::chooseLanguage({ "ja" });
    const BakedUIFont& font = sharedUIFont();
    uiGlyphFor(font, 0, 0x0434);
    CHECK(japanese + korean == 0);                  // the text's own font has it, so no file is read
    const UIGlyphRef ja = uiGlyphFor(font, 0, 0x4E2D);
    CHECK(japanese == 1);
    CHECK(korean == 0);
    REQUIRE(ja.glyph != nullptr);
    loc::chooseLanguage({ "ko" });
    const UIGlyphRef ko = uiGlyphFor(font, 0, 0x4E2D);
    CHECK(korean == 1);
    REQUIRE(ko.glyph != nullptr);
    CHECK(ko.key != ja.key);
    loc::chooseLanguage({ "ja" });
    CHECK(uiGlyphFor(font, 0, 0x4E2D).key == ja.key);   // and back to the atlas there already is
    CHECK(japanese == 1);
    uiSetFallbackFonts({});
    loc::setTables({});
    loc::chooseLanguage({});
}
#endif

TEST_CASE("Text: Arabic letters join, Hebrew ones do not, and a mark takes no room")
{
    CHECK_FALSE(uiHasRtl("Gr\xC3\xBC\xC3\x9F" "e \xE2\x80\xA6 \xE4\xB8\xAD"));
    CHECK(uiHasRtl("a \xD7\x90"));
    // بيت: beh initial, yeh medial, teh final; drawn from the right
    CHECK(drawn("\xD8\xA8\xD9\x8A\xD8\xAA") == Cps{ 0xFE96, 0xFEF4, 0xFE91 });
    // دار: dal joins nothing after it, so everything stands alone except nothing
    CHECK(drawn("\xD8\xAF\xD8\xA7\xD8\xB1") == Cps{ 0xFEAD, 0xFE8D, 0xFEA9 });
    // سلام: lam and alef become one
    CHECK(drawn("\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85") == Cps{ 0xFEE1, 0xFEFC, 0xFEB3 });
    // پی, Persian: peh initial, farsi yeh final
    CHECK(drawn("\xD9\xBE\xDB\x8C") == Cps{ 0xFBFD, 0xFB58 });
    // A mark stays behind its letter and does not part two that join: بَت
    CHECK(drawn("\xD8\xA8\xD9\x8E\xD8\xAA") == Cps{ 0xFE96, 0xFE91, 0x064E });
    // A zero-width non-joiner does part them
    CHECK(drawn("\xD8\xA8\xE2\x80\x8C\xD8\xAA") == Cps{ 0xFE95, 0xFE8F });
}

TEST_CASE("Text: a line with two directions is drawn as Unicode orders it")
{
    // Hebrew אבג with a number, Latin and brackets around it.
    const std::string abg = "\xD7\x90\xD7\x91\xD7\x92";
    const Cps gba{ 0x05D2, 0x05D1, 0x05D0 };
    CHECK(drawn(abg) == gba);
    CHECK(uiReadsRtl("12 " + abg));
    CHECK_FALSE(uiReadsRtl("a " + abg));
    auto join = [](std::initializer_list<Cps> parts) { Cps all; for (const Cps& p : parts) all.insert(all.end(), p.begin(), p.end()); return all; };
    CHECK(drawn("ab " + abg + " cd") == join({ { 'a', 'b', ' ' }, gba, { ' ', 'c', 'd' } }));
    CHECK(drawn(abg + " 12.5 ab!") == join({ { '!', 'a', 'b', ' ', '1', '2', '.', '5', ' ' }, gba }));
    CHECK(drawn(abg + " (ab)") == join({ { '(', 'a', 'b', ')', ' ' }, gba }));       // the brackets turn with the line
    CHECK(drawn(abg + " 50%") == join({ { '5', '0', '%', ' ' }, gba }));
    CHECK(drawn("ab (" + abg + ")") == join({ { 'a', 'b', ' ', '(' }, gba, { ')' } }));
}

TEST_CASE("Text: a right-to-left text starts at the right, its caret and its links with it")
{
    uiResetSharedFontForTests();
    const std::string abg = "\xD7\x90\xD7\x91\xD7\x92";
    const float w = measureUIText(abg, 20.0f, 0.0f, {}).x;
    if (w <= 0.0f) { MESSAGE("no font with Hebrew on this machine"); return; }
    std::vector<UIRenderObject> out;
    emitUITextGlyphs(sharedUIFont(), 0, abg, { 0, 0 }, { 200, 30 }, 20.0f, { 1, 1, 1, 1 }, 0, UITextLayout{}, out);
    REQUIRE(out.size() == 3);
    CHECK(out[0].position.x > 200.0f - w - 3.0f);

    const BakedUIFont& font = sharedUIFont();
    CHECK(uiCaretX(font, abg, 0, 20.0f) == doctest::Approx(w));
    CHECK(uiCaretX(font, abg, abg.size(), 20.0f) == doctest::Approx(0.0f));
    for (std::size_t b = 0; b <= abg.size(); b += 2) CHECK(uiByteAtX(font, abg, uiCaretX(font, abg, b, 20.0f), 20.0f) == b);
    CHECK(uiCaretX(font, "abc", 1, 20.0f) == doctest::Approx(measureUIText("a", 20.0f, 0.0f, {}).x));

    // Rich text: the first word written is the last one drawn, and the link is where it is drawn.
    const UIRichText rt = uiParseRichText("<link=x>" + abg + "</> ab");
    const UIRichLayout lay = uiLayoutRichText(font, rt, { 0, 0 }, { 200, 30 }, 20.0f, UITextLayout{});
    REQUIRE(lay.pieces.size() == 2);
    CHECK(rt.runs[lay.pieces[1].run].link == "x");
    CHECK(lay.pieces[1].x + lay.pieces[1].width == doctest::Approx(200.0f));
    CHECK(uiRichLinkAt(rt, lay, 195.0f, 15.0f) == "x");
    CHECK(lay.size.x == doctest::Approx(measureUIText(abg + " ab", 20.0f, 0.0f, {}).x));
}

TEST_CASE("Text: Chinese and Japanese break between characters, not before a full stop")
{
    auto may = [](const std::string& s) { return uiMayBreakAfter(s, 0); };
    CHECK(may("\xE4\xB8\xAD\xE6\x96\x87"));          // 中文
    CHECK_FALSE(may("\xE4\xB8\xAD\xE3\x80\x82"));    // 中。
    CHECK_FALSE(may("\xE3\x80\x8C\xE4\xB8\xAD"));    // 「中
    CHECK_FALSE(may("\xE3\x82\xAD\xE3\x83\xA3"));    // キャ
    CHECK(may("a\xE4\xB8\xAD"));
    CHECK_FALSE(may("ab"));
    CHECK_FALSE(may("\xC3\xA4\xE2\x80\x9C"));        // ä“
    CHECK_FALSE(may("\xED\x95\x9C\xEA\xB5\xAD"));    // 한국: Korean breaks at its spaces

    uiResetSharedFontForTests();
    const BakedUIFont& font = sharedUIFont();
    const std::string zh = "\xE4\xB8\xAD\xE6\x96\x87\xE4\xB8\xAD\xE6\x96\x87\xE3\x80\x82";   // 中文中文。
    const float one = measureUIText("\xE4\xB8\xAD", 20.0f, 0.0f, {}).x;
    if (one <= 0.0f) { MESSAGE("no font with Chinese on this machine"); return; }
    const std::vector<std::string> lines = layoutUITextLines(font, zh, 20.0f, one * 4.2f, true);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "\xE4\xB8\xAD\xE6\x96\x87\xE4\xB8\xAD");       // the stop takes its character along
    CHECK(lines[1] == "\xE6\x96\x87\xE3\x80\x82");
    const auto rows = uiTextWrapRanges(font, zh, 20.0f, one * 4.2f);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].end == 9);
    UITextLayout wrap; wrap.wrap = true;
    const UIRichLayout rich = uiLayoutRichText(font, uiParseRichText(zh), { 0, 0 }, { one * 4.2f, 50 }, 20.0f, wrap);
    REQUIRE(rich.pieces.size() == 2);
    CHECK(rich.pieces[0].end == 9);
}

TEST_CASE("Text: the scripts of the world, as a picture (HE_UI_DUMP_DIR)")
{
    const char* dir = std::getenv("HE_UI_DUMP_DIR");
    if (!dir || !*dir) return;
    uiResetSharedFontForTests();
    struct Line { const char* language; const char* text; };
    const Line lines[] = {
        { "en", "Latin 123, then \xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9 and \xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC" },
        { "ja", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\xAE\xE3\x83\x86\xE3\x82\xAD\xE3\x82\xB9\xE3\x83\x88\xE3\x80\x81\xE7\x9B\xB4\xE9\xAA\xA8 (12)" },
        { "zh", "\xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87\xEF\xBC\x8C\xE7\x9B\xB4\xE9\xAA\xA8 (12)" },
        { "ko", "\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4 \xEA\xB2\x8C\xEC\x9E\x84 \xEC\x8B\x9C\xEC\x9E\x91" },
        { "th", "\xE0\xB9\x80\xE0\xB8\xA3\xE0\xB8\xB4\xE0\xB9\x88\xE0\xB8\xA1\xE0\xB9\x80\xE0\xB8\x81\xE0\xB8\xA1 \xE0\xB8\xA0\xE0\xB8\xB2\xE0\xB8\xA9\xE0\xB8\xB2\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2" },
        { "ar", "\xD8\xA7\xD8\xA8\xD8\xAF\xD8\xA3 \xD8\xA7\xD9\x84\xD9\x84\xD8\xB9\xD8\xA8\xD8\xA9 (Level 3): \xD8\xA8\xD9\x8E\xD9\x8A\xD9\x92\xD8\xAA\xD9\x8C 50%" },
        { "he", "\xD7\x94\xD7\xAA\xD7\x97\xD7\x9C \xD7\x9E\xD7\xA9\xD7\x97\xD7\xA7 (Level 3), \xD7\xA9\xD7\x81\xD6\xB8\xD7\x9C\xD7\x95\xD6\xB9\xD7\x9D 12.5" },
    };
    sw::Image img;
    img.resize(900, 420);
    img.clear(20, 24, 30, 255);
    std::vector<UIRenderObject> out;
    float y = 10.0f;
    for (const Line& l : lines)
    {
        loc::setTables({ loc::Table{ { l.language }, { { "k", { l.text } } } } });
        emitUITextGlyphs(l.text, { 20, y }, { 400, 50 }, 30.0f, { 1, 1, 1, 1 }, 0, false, out);
        const UIRichText rt = uiParseRichText("<color=#ff9040>" + std::string(l.text) + "</> <b>ok</>");
        uiEmitRichText(sharedUIFont(), 0, rt, uiLayoutRichText(sharedUIFont(), rt, { 460, y }, { 420, 50 }, 22.0f, UITextLayout{}), { 1, 1, 1, 1 }, 0, out);
        y += 56.0f;
    }
    sw::draw(img, out);
    FILE* f = std::fopen((std::string(dir) + "/text-scripts.ppm").c_str(), "wb");
    REQUIRE(f != nullptr);
    std::fprintf(f, "P6\n900 420\n255\n");
    for (int py = 0; py < 420; ++py)
        for (int px = 0; px < 900; ++px)
        {
            std::uint8_t c[4];
            img.pixel(px, py, c[0], c[1], c[2], c[3]);
            std::fwrite(c, 1, 3, f);
        }
    std::fclose(f);
    loc::setTables({});
}
