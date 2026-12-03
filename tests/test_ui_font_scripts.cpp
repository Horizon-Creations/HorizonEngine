#include "doctest.h"
#include <Renderer/UIFont.h>

// uiSetFontScripts is refused once the shared font is baked, so the case starts
// from an unbaked default font and leaves one behind: the whole suite shares this
// process, and later text tests (test_ui_text_layout_digest) expect the defaults.
namespace
{
    struct DefaultFontAround
    {
        DefaultFontAround()  { HE::uiResetSharedFontForTests(); }
        ~DefaultFontAround() { HE::uiResetSharedFontForTests(); }
    };
}

TEST_CASE("The bold face follows the scripts set after its first lookup")
{
    DefaultFontAround fontState;
    // Regular base, or `<b>` is a no-op and has no key at all.
    REQUIRE(HE::uiSetFontWeightBold(false));
    const std::uint32_t latinOnly = HE::uiEngineFaceKey(HE::UIFontFace::Bold);
    REQUIRE(latinOnly != 0);

    // Still allowed: nothing has baked the shared font yet.
    REQUIRE(HE::uiSetFontScripts(HE::UIFontScriptCyrillic));
    const HE::BakedUIFont& base = HE::sharedUIFont();
    REQUIRE(base.ok);
    CHECK(base.glyph(0x0416) != nullptr);          // Cyrillic 'Ж'

    // The base face has Cyrillic, so the bold one must too, or `<b>Ж</b>` is a
    // gap in an otherwise correct sentence.
    const HE::BakedUIFont* bold =
        HE::UIFontCache::find(HE::uiEngineFaceKey(HE::UIFontFace::Bold));
    REQUIRE(bold != nullptr);
    REQUIRE(bold->ok);
    CHECK(bold->scripts == base.scripts);
    CHECK(bold->glyph(0x0416) != nullptr);
}
