#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>
#include <cstdint>
// Roboto Condensed Bold — the same smooth TTF the editor UI uses, so live
// widgets render like the designer preview (was the blocky ProggyClean bitmap).
#include <Roboto_ttf.h>
// …and the same family's Regular, so a project can have ordinary body text and
// `<b>` can mean something. Shipped as the variable file; stb_truetype reads its
// default master, which is Regular (SIL OFL 1.1, EditorDeps/Fonts/).
#include <RobotoRegular_ttf.h>
// …and the icon face: 2234 pictures in the Private Use Area, addressed by name.
// The names live beside the outlines because a TTF knows that E88A has a shape,
// never that the shape is called "home" (Apache 2.0, EditorDeps/Fonts/).
#include <MaterialIcons_ttf.h>
#include <MaterialIcons_names.h>

#include <Renderer/UIFont.h>
#include <Renderer/UITextShaping.h>
#include <Diagnostics/Log.h>
#include <Localization/Localization.h>
#include <algorithm>
#include <string>      // std::stof — the markup's size value
#include <mutex>
#include <atomic>
#include <unordered_map>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>

namespace HE {

// ── UTF-8 ────────────────────────────────────────────────────────────────────
namespace
{
    // A continuation byte is 10xxxxxx: never a character boundary.
    bool isUtf8Cont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }
}

std::size_t uiUtf8Prev(const std::string& s, std::size_t i)
{
    if (i == 0) return 0;
    if (i > s.size()) i = s.size();
    --i;
    while (i > 0 && isUtf8Cont(s[i])) --i;
    return i;
}

std::size_t uiUtf8Next(const std::string& s, std::size_t i)
{
    if (i >= s.size()) return s.size();
    ++i;
    while (i < s.size() && isUtf8Cont(s[i])) ++i;
    return i;
}

std::size_t uiUtf8Clamp(const std::string& s, std::size_t i)
{
    if (i >= s.size()) return s.size();
    while (i > 0 && isUtf8Cont(s[i])) --i;
    return i;
}

std::uint32_t uiUtf8Decode(const std::string& s, std::size_t& i)
{
    if (i >= s.size()) { i = s.size(); return 0; }
    const unsigned char b0 = static_cast<unsigned char>(s[i]);
    // How many bytes the lead byte PROMISES, and the bits it contributes.
    int extra = 0;
    std::uint32_t cp = 0;
    if      (b0 < 0x80) { ++i; return b0; }
    else if ((b0 & 0xE0) == 0xC0) { extra = 1; cp = b0 & 0x1Fu; }
    else if ((b0 & 0xF0) == 0xE0) { extra = 2; cp = b0 & 0x0Fu; }
    else if ((b0 & 0xF8) == 0xF0) { extra = 3; cp = b0 & 0x07u; }
    else { ++i; return b0; } // a continuation byte or 0xFE/0xFF standing alone
    // A promise the string does not keep is not a character: hand back the lead
    // byte and move one, so a truncated sequence costs one glyph and not the
    // rest of the line.
    for (int k = 1; k <= extra; ++k)
    {
        if (i + k >= s.size() || !isUtf8Cont(s[i + k])) { ++i; return b0; }
        cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
    }
    i += extra + 1;
    return cp;
}

namespace
{
    // One block of codepoints to bake.
    struct CpRange { std::uint32_t first, count; };

    // Icons are baked once at this size and scaled to whatever a label asks for.
    // 40 px is what puts all of them into a 2048² atlas with stb's shelf packer
    // (48 does not), and an icon in a user interface is drawn at 16 to 32, so it
    // is a downscale rather than a blur.
    constexpr float kIconBakePx = 40.0f;

    // The base set plus whatever `scripts` asks for, ascending. The base is the
    // promise every project gets without deciding anything: Latin as it is
    // actually written, including the punctuation a text field produces on its
    // own (U+2022 is the password dot).
    std::vector<CpRange> rangesFor(std::uint32_t scripts)
    {
        std::vector<CpRange> r;
        r.push_back({ 0x0020, 0x5F });                       // ASCII 0x20..0x7E
        r.push_back({ 0x00A0, 0x60 });                       // Latin-1 Supplement
        r.push_back({ 0x0100, 0x80 });                       // Latin Extended-A
        if (scripts & UIFontScriptGreek)    r.push_back({ 0x0370, 0x90 });
        if (scripts & UIFontScriptCyrillic) r.push_back({ 0x0400, 0x100 });
        r.push_back({ 0x2010, 0x18 });                       // dashes, quotes, bullet, ellipsis
        r.push_back({ 0x20AC, 0x01 });                       // €
        return r;
    }

    // One packing attempt at the atlas size `f` currently carries. Leaves f.pixels
    // /glyphs/ranges filled on success and undefined (about to be retried or
    // replaced) on failure.
    //
    // Gather/pack/render by hand rather than stbtt_PackFontRanges, for one
    // reason: with skip_missing on, that function reports failure for every
    // codepoint the FONT does not have. "Roboto has no Cyrillic" would then read
    // exactly like "the atlas is too small", the growth below would double the
    // atlas three times over nothing and still end in the fallback. Here the
    // rectangles answer the only question that matters — did everything the font
    // does have find a place.
    bool packOnce(const unsigned char* ttf, BakedUIFont& f, const std::vector<CpRange>& rs)
    {
        stbtt_fontinfo info;
        if (!stbtt_InitFont(&info, ttf, stbtt_GetFontOffsetForIndex(ttf, 0))) return false;

        f.pixels.assign(static_cast<size_t>(f.atlasW) * f.atlasH, 0);
        f.glyphs.clear();
        f.ranges.clear();

        std::vector<stbtt_pack_range> pr(rs.size());
        std::vector<std::vector<stbtt_packedchar>> chars(rs.size());
        std::size_t total = 0;
        for (size_t i = 0; i < rs.size(); ++i)
        {
            chars[i].assign(rs[i].count, stbtt_packedchar{});
            pr[i] = stbtt_pack_range{};
            // POSITIVE size, which is stbtt_ScaleForPixelHeight — the same scale
            // stbtt_BakeFontBitmap used before this. STBTT_POINT_SIZE would ask
            // for ScaleForMappingEmToPixels instead and move every glyph in every
            // label that already exists.
            pr[i].font_size                        = f.bakePx;
            pr[i].first_unicode_codepoint_in_range = static_cast<int>(rs[i].first);
            pr[i].num_chars                        = static_cast<int>(rs[i].count);
            pr[i].chardata_for_range               = chars[i].data();
            total += rs[i].count;
        }

        stbtt_pack_context spc;
        if (!stbtt_PackBegin(&spc, f.pixels.data(), f.atlasW, f.atlasH, 0, 1, nullptr))
            return false;
        // A codepoint the font does not have stays zeroed rather than becoming the
        // font's box glyph: BakedUIFont::glyph reads that as "not carried", and a
        // gap is honest where a box would claim the character was drawn.
        stbtt_PackSetSkipMissingCodepoints(&spc, 1);

        std::vector<stbrp_rect> rects(total);
        const int n = stbtt_PackFontRangesGatherRects(&spc, &info, pr.data(),
                                                      static_cast<int>(pr.size()), rects.data());
        stbtt_PackFontRangesPackRects(&spc, rects.data(), n);
        bool fits = true;
        for (int i = 0; i < n; ++i)
            if (rects[i].w > 0 && rects[i].h > 0 && !rects[i].was_packed) { fits = false; break; }
        if (fits)
            stbtt_PackFontRangesRenderIntoRects(&spc, &info, pr.data(),
                                                static_cast<int>(pr.size()), rects.data());
        stbtt_PackEnd(&spc);
        if (!fits) return false;

        for (size_t i = 0; i < rs.size(); ++i)
        {
            f.ranges.push_back({ rs[i].first, rs[i].count,
                                 static_cast<std::uint32_t>(f.glyphs.size()) });
            for (const stbtt_packedchar& pc : chars[i])
                f.glyphs.push_back({ (float)pc.x0, (float)pc.y0, (float)pc.x1, (float)pc.y1,
                                     pc.xoff, pc.yoff, pc.xadvance });
        }
        return true;
    }

    // Pack `want` at the size `f` asks for, doubling the atlas rather than losing
    // a range: Latin alone fits 1024², Cyrillic on top of it might not, and an
    // atlas one size too small would drop exactly the characters somebody asked
    // for. Fills pixels + glyphs + ranges + ascent; leaves `ok` to the caller,
    // which is the one that knows what to do with a failure.
    bool bakeRanges(const unsigned char* ttf, BakedUIFont& f, const std::vector<CpRange>& want)
    {
        bool ok = false;
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            if (packOnce(ttf, f, want)) { ok = true; break; }
            if (f.atlasW >= 4096 && f.atlasH >= 4096) break;
            f.atlasW = std::min(4096, f.atlasW * 2);
            f.atlasH = std::min(4096, f.atlasH * 2);
        }
        stbtt_fontinfo info;
        if (stbtt_InitFont(&info, ttf, stbtt_GetFontOffsetForIndex(ttf, 0)))
        {
            int ascent = 0, descent = 0, lineGap = 0;
            stbtt_GetFontVMetrics(&info, &ascent, &descent, &lineGap);
            f.ascent = ascent * stbtt_ScaleForPixelHeight(&info, f.bakePx);
        }
        return ok;
    }

    // Bake `ttf` into `f` (using f.atlasW/atlasH/bakePx as the REQUEST) as a TEXT
    // face: the base set plus whatever scripts were asked for.
    void bakeInto(const unsigned char* ttf, BakedUIFont& f, std::uint32_t scripts)
    {
        f.scripts = scripts;
        const int reqW = f.atlasW, reqH = f.atlasH;
        f.ok = bakeRanges(ttf, f, rangesFor(scripts));
        if (!f.ok)
        {
            // Nothing fits, so fall back to ASCII at the size that was asked for.
            // A missing script is a gap in a sentence; a failed bake is an
            // application with no text at all, and that is the worse of the two.
            f.atlasW  = reqW;
            f.atlasH  = reqH;
            f.scripts = 0;
            f.ok      = packOnce(ttf, f, { { 0x0020, 0x5F } });
        }
    }

    // ── Font files ───────────────────────────────────────────────────────────
    // Every TTF text is drawn from, kept: a character its atlas does not carry is
    // baked from it later (uiGlyphFor). BakedUIFont::source is the place here + 1.
    struct FontSource
    {
        std::uint64_t             id = 0;
        std::vector<std::uint8_t> file;           // empty for the engine's own, which are in the binary
        const std::uint8_t*       data = nullptr;
        stbtt_fontinfo            info{};
        float                     em = 1.0f;      // the em square, in units of the font's pixel height
    };
    std::recursive_mutex                     g_fontMutex;   // sources, the atlas cache, the memo below
    std::vector<std::unique_ptr<FontSource>> g_sources;

    constexpr std::uint64_t kBoldSource = 0x8B01D0FACEull, kRegularSource = 0x4E60FACEull;   // the engine's own faces

    // 0 when the file is no font. `file` empty: `data` outlives the process.
    std::uint32_t addSource(std::uint64_t id, const std::uint8_t* data, std::vector<std::uint8_t> file = {})
    {
        std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
        for (std::size_t i = 0; i < g_sources.size(); ++i)
            if (g_sources[i]->id == id) return static_cast<std::uint32_t>(i + 1);
        auto s = std::make_unique<FontSource>();
        s->id   = id;
        s->file = std::move(file);
        s->data = s->file.empty() ? data : s->file.data();
        if (!s->data || !stbtt_InitFont(&s->info, s->data, stbtt_GetFontOffsetForIndex(s->data, 0))) return 0;
        const float px = stbtt_ScaleForPixelHeight(&s->info, 1.0f), em = stbtt_ScaleForMappingEmToPixels(&s->info, 1.0f);
        if (em > 0.0f) s->em = px / em;
        g_sources.push_back(std::move(s));
        return static_cast<std::uint32_t>(g_sources.size());
    }

    std::uint32_t g_scripts = 0;
    bool          g_sharedBaked = false;
    bool          g_weightBold  = true;   // what the engine has always drawn
}

bool uiSetFontWeightBold(bool bold)
{
    if (g_sharedBaked) return bold == g_weightBold;
    g_weightBold = bold;
    return true;
}

bool uiFontWeightBold() { return g_weightBold; }

bool uiSetFontScripts(std::uint32_t scripts)
{
    if (g_sharedBaked) return scripts == g_scripts;
    g_scripts = scripts;
    return true;
}

std::uint32_t uiFontScripts() { return g_scripts; }

namespace
{
    BakedUIFont& sharedSlot()
    {
        static BakedUIFont s_font;
        return s_font;
    }
    std::mutex       g_sharedMutex;
    std::atomic<bool> g_sharedReady{ false };
}

const BakedUIFont& sharedUIFont()
{
    // Double-checked rather than a function static: uiResetSharedFontForTests
    // has to be able to make the next call bake again.
    if (!g_sharedReady.load(std::memory_order_acquire))
    {
        std::lock_guard<std::mutex> lock(g_sharedMutex);
        if (!g_sharedReady.load(std::memory_order_relaxed))
        {
            BakedUIFont f; // atlasW/atlasH/bakePx default to the shared-atlas constants
            bakeInto(g_weightBold ? Roboto_data : RobotoRegular_data, f, g_scripts);
            f.source = g_weightBold ? addSource(kBoldSource, Roboto_data) : addSource(kRegularSource, RobotoRegular_data);
            sharedSlot() = std::move(f);
            g_sharedBaked = true;
            g_sharedReady.store(true, std::memory_order_release);
        }
    }
    return sharedSlot();
}

void uiResetSharedFontForTests()
{
    std::lock_guard<std::mutex> lock(g_sharedMutex);
    g_weightBold  = true;
    g_scripts     = 0;
    g_sharedBaked = false;
    g_sharedReady.store(false, std::memory_order_release);
}

BakedUIFont bakeDefaultUIFont(float bakePx, int atlasW, int atlasH)
{
    // Deliberately the BOLD face whatever the project asked for: the one caller
    // is the editor's own splash screen, and editor chrome does not change its
    // look because a project it is about to open prefers Regular body text.
    BakedUIFont f;
    f.bakePx = std::clamp(bakePx, 6.0f, 256.0f);
    f.atlasW = std::clamp(atlasW, 64, 4096);
    f.atlasH = std::clamp(atlasH, 64, 4096);
    bakeInto(Roboto_data, f, g_scripts);
    return f;
}

namespace
{
    // The icon font's table directory, parsed once. Cheap next to a bake: this
    // answers "does that outline exist" without touching the atlas, which is what
    // lets a NAME be checked while parsing markup rather than while drawing it.
    const stbtt_fontinfo* iconFontInfo()
    {
        static stbtt_fontinfo s_info;
        static const bool s_ok = stbtt_InitFont(&s_info, MaterialIcons_data, 0) != 0;
        return s_ok ? &s_info : nullptr;
    }
}

std::uint32_t uiIconCodepoint(const std::string& name)
{
    // Binary search over the generated table: sorted at generation time, so the
    // lookup a rich label does per icon per frame is a handful of comparisons.
    std::size_t lo = 0, hi = MaterialIcons_name_count;
    while (lo < hi)
    {
        const std::size_t mid = (lo + hi) / 2;
        const int c = name.compare(MaterialIcons_names[mid].name);
        if (c < 0) { hi = mid; continue; }
        if (c > 0) { lo = mid + 1; continue; }
        // Asked of the FONT, not just of the list: the two are separate files and
        // a name whose outline is not in this cut has to behave like a typo — the
        // tag stays as the text somebody typed — instead of inserting a character
        // nobody can see. (Today all 2234 resolve; 46 of them are aliases, which
        // is why there are fewer outlines than names.)
        const std::uint32_t cp = MaterialIcons_names[mid].cp;
        const stbtt_fontinfo* info = iconFontInfo();
        return (info && stbtt_FindGlyphIndex(info, (int)cp)) ? cp : 0;
    }
    return 0;
}

const char* uiIconNameAt(std::size_t i)
{
    return i < MaterialIcons_name_count ? MaterialIcons_names[i].name : "";
}

bool uiRasterizeIcon(const std::string& name, int px, std::vector<std::uint8_t>& out)
{
    const std::uint32_t cp = uiIconCodepoint(name);
    const stbtt_fontinfo* info = iconFontInfo();
    if (cp == 0 || !info || px <= 0) return false;

    // 0.62 of the box: Material icons are drawn to fill their em, and an icon
    // that touched the edges of an app icon would look like a mistake. The tight
    // box is then CENTRED, so icons of different shapes sit alike rather than
    // each on its own baseline.
    const float scale = stbtt_ScaleForPixelHeight(info, px * 0.62f);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetCodepointBitmapBox(info, (int)cp, scale, scale, &x0, &y0, &x1, &y1);
    const int gw = x1 - x0, gh = y1 - y0;
    if (gw <= 0 || gh <= 0) return false;

    std::vector<std::uint8_t> glyph((std::size_t)gw * gh, 0);
    stbtt_MakeCodepointBitmap(info, glyph.data(), gw, gh, gw, scale, scale, (int)cp);

    out.assign((std::size_t)px * px, 0);
    const int ox = (px - gw) / 2, oy = (px - gh) / 2;
    for (int y = 0; y < gh; ++y)
        for (int x = 0; x < gw; ++x)
        {
            const int dx = ox + x, dy = oy + y;
            if (dx < 0 || dx >= px || dy < 0 || dy >= px) continue;
            out[(std::size_t)dy * px + dx] = glyph[(std::size_t)y * gw + x];
        }
    return true;
}

std::size_t uiIconCount()
{
    static const std::size_t s_count = []
    {
        const stbtt_fontinfo* info = iconFontInfo();
        if (!info) return std::size_t{ 0 };
        std::size_t n = 0;
        for (unsigned i = 0; i < MaterialIcons_name_count; ++i)
            if (stbtt_FindGlyphIndex(info, (int)MaterialIcons_names[i].cp)) ++n;
        return n;
    }();
    return s_count;
}

namespace UIFontCache
{
    namespace
    {
        std::unordered_map<std::uint32_t, BakedUIFont>& cache()
        {
            static std::unordered_map<std::uint32_t, BakedUIFont> c;
            return c;
        }
    }

    std::uint32_t keyFor(std::uint64_t stableId, const std::vector<uint8_t>& ttf, float bakePx)
    {
        if (ttf.empty()) return 0;
        const int px = std::clamp((int)(bakePx + 0.5f), 8, 120);
        // Fold the font id + bake size + the scripts into a non-zero 32-bit key:
        // an imported font baked for Latin and one baked for Cyrillic are two
        // atlases, and the renderer uploads them under two keys.
        std::uint64_t h = stableId * 1099511628211ull ^ (std::uint64_t)px;
        h ^= (std::uint64_t)uiFontScripts() * 0x9E3779B97F4A7C15ull;
        std::uint32_t key = (std::uint32_t)(h ^ (h >> 32));
        if (key == 0) key = 1;
        std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
        auto& c = cache();
        if (c.find(key) == c.end())
        {
            BakedUIFont f;
            f.atlasW = 1024; f.atlasH = 1024; f.bakePx = (float)px;
            bakeInto(ttf.data(), f, uiFontScripts());
            if (!f.ok) return 0; // baking failed → caller uses the shared font
            f.source = addSource(stableId, nullptr, ttf);
            c.emplace(key, std::move(f));
        }
        return key;
    }

    const BakedUIFont* find(std::uint32_t key)
    {
        if (key == 0) return &sharedUIFont();
        std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
        auto& c = cache();
        auto it = c.find(key);
        return it != c.end() ? &it->second : nullptr;
    }
}

// Down here rather than beside sharedUIFont(): the icon face is put into the
// cache directly, and the cache is defined just above.
std::uint32_t uiEngineFaceKey(UIFontFace face)
{
    switch (face)
    {
    case UIFontFace::Bold:
    {
        // Nothing is bolder than bold. Answering 0 here is what makes `<b>` a
        // visible no-op in a project whose base weight IS bold, instead of a
        // second atlas that draws the same glyphs.
        if (g_weightBold) return 0;
        // Asked for on every call, not remembered: keyFor folds the scripts in,
        // and they may still change until the shared font bakes. A key kept from
        // the first `<b>` would leave bold on the old scripts while the base
        // face moved to the new ones. Past the first call it is a hash and a find.
        static const std::vector<uint8_t> s_ttf(Roboto_data, Roboto_data + Roboto_size);
        return UIFontCache::keyFor(kBoldSource, s_ttf, BakedUIFont::kBakePx);
    }
    case UIFontFace::Icon:
    {
        // Baked on the FIRST icon anybody draws, never before: an application
        // without icons pays neither the four megabytes nor the bake. And baked
        // WHOLE, so the atlas never grows afterwards — six backends upload it
        // once, and a texture whose glyphs moved under them is the one failure
        // this file is arranged to avoid.
        static const std::uint32_t s_key = []() -> std::uint32_t
        {
            constexpr std::uint32_t kKey = 0x1C0F0117u;
            BakedUIFont f;
            f.atlasW = 2048;
            f.atlasH = 2048;
            f.bakePx = kIconBakePx;
            // The whole Private Use Area: the codepoints the font does not use
            // cost one empty rectangle each and nothing in the atlas, and asking
            // for the range is simpler than asking for a list of 2234.
            if (!bakeRanges(MaterialIcons_data, f, { { 0xE000, 0x1900 } })) return 0;
            f.ok = true;
            std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
            UIFontCache::cache().emplace(kKey, std::move(f));
            return kKey;
        }();
        return s_key;
    }
    default:
        return 0;
    }
}

// ── Characters an atlas does not carry ───────────────────────────────────────
namespace
{
    std::vector<UIFallbackFont> g_projectFonts;
    std::unordered_map<std::uint64_t, std::uint32_t> g_projectSources;   // the ones already read; 0 = no font
    bool                       g_systemFonts = true;
    std::unordered_map<std::uint64_t, UIGlyphRef> g_found;   // (source of the asking font, character) → where it is
    std::uint32_t              g_foundFor = 0;            // the loc::revision() g_found and g_textChars belong to
    std::vector<std::uint32_t> g_textChars;               // what the running language's texts are written with, sorted
    std::uint64_t              g_textHash = 0;

    std::uint64_t mix(std::uint64_t h, std::uint64_t v) { return (h ^ v) * 1099511628211ull; }

    // The fonts a system comes with, best first for this character in this language. Chinese and Japanese share
    // their characters and draw them differently, so the language decides which font answers.
    std::vector<std::string> systemFontsFor(std::uint32_t cp, const std::string& language, bool bold)
    {
        const std::string l = language.substr(0, language.find('-'));
        const bool traditional = language.find("Hant") != std::string::npos || language.find("-TW") != std::string::npos ||
                                 language.find("-HK") != std::string::npos;
        const bool han    = (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
                            (cp >= 0xFF00 && cp <= 0xFFEF) || (cp >= 0x20000 && cp <= 0x3FFFF);
        const bool hangul = (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x3130 && cp <= 0x318F) || (cp >= 0xAC00 && cp <= 0xD7AF);
        const bool thai   = (cp >= 0x0E00 && cp <= 0x0EFF) || (cp >= 0x1780 && cp <= 0x17FF);
        const bool indic  = cp >= 0x0900 && cp <= 0x0DFF;
        std::vector<std::string> f;
#if defined(_WIN32)
        const char* root = std::getenv("WINDIR");
        const std::string d = std::string(root ? root : "C:/Windows") + "/Fonts/";
        auto add = [&](const char* boldFile, const char* file) { if (bold && *boldFile) f.push_back(d + boldFile); f.push_back(d + file); };
        if (hangul || (han && l == "ko")) add("malgunbd.ttf", "malgun.ttf");
        if (han && l == "ja")             { add("YuGothB.ttc", "YuGothM.ttc"); add("meiryob.ttc", "meiryo.ttc"); add("", "msgothic.ttc"); }
        if (han && traditional)           add("msjhbd.ttc", "msjh.ttc");
        if (han)                          { add("msyhbd.ttc", "msyh.ttc"); add("msjhbd.ttc", "msjh.ttc"); add("", "simsun.ttc"); add("YuGothB.ttc", "YuGothM.ttc"); }
        if (thai)                         { add("LeelaUIb.ttf", "LeelawUI.ttf"); add("tahomabd.ttf", "tahoma.ttf"); }
        if (indic)                        { add("", "Nirmala.ttc"); add("NirmalaB.ttf", "Nirmala.ttf"); }
        add("segoeuib.ttf", "segoeui.ttf"); add("tahomabd.ttf", "tahoma.ttf"); add("arialbd.ttf", "arial.ttf"); add("", "seguisym.ttf");
#elif defined(__APPLE__)
        const std::string d = "/System/Library/Fonts/";
        if (hangul || (han && l == "ko")) f.push_back(d + "AppleSDGothicNeo.ttc");
        if (han && l == "ja")             f.push_back(d + "\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAE\xE3\x83\x8E\xE8\xA7\x92\xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF W3.ttc");
        if (han && traditional)           f.push_back(d + "STHeiti Medium.ttc");
        if (han)                          { f.push_back(d + "Hiragino Sans GB.ttc"); f.push_back(d + "STHeiti Medium.ttc"); f.push_back(d + "PingFang.ttc"); }
        for (const char* n : { "Supplemental/Arial.ttf", "Supplemental/Tahoma.ttf", "Supplemental/Arial Unicode.ttf", "Apple Symbols.ttf" }) f.push_back(d + n);
#elif defined(__ANDROID__)
        const std::string d = "/system/fonts/";
        if (han || hangul) { f.push_back(d + "NotoSansCJK-Regular.ttc"); f.push_back(d + "DroidSansFallback.ttf"); }
        if (thai)  f.push_back(d + "NotoSansThai-Regular.ttf");
        if (indic) f.push_back(d + "NotoSansDevanagari-Regular.otf");
        for (const char* n : { "Roboto-Regular.ttf", "NotoNaskhArabic-Regular.ttf", "NotoSansHebrew-Regular.ttf", "NotoSansSymbols-Regular-Subsetted.ttf" }) f.push_back(d + n);
#elif defined(__linux__)
        const std::string d = "/usr/share/fonts/";
        if (han || hangul) for (const char* n : { "opentype/noto/NotoSansCJK-Regular.ttc", "noto-cjk/NotoSansCJK-Regular.ttc",
                                                  "google-noto-cjk/NotoSansCJK-Regular.ttc", "truetype/droid/DroidSansFallbackFull.ttf", "truetype/wqy/wqy-microhei.ttc" }) f.push_back(d + n);
        if (thai)  for (const char* n : { "truetype/noto/NotoSansThai-Regular.ttf", "noto/NotoSansThai-Regular.ttf" }) f.push_back(d + n);
        if (indic) for (const char* n : { "truetype/noto/NotoSansDevanagari-Regular.ttf", "noto/NotoSansDevanagari-Regular.ttf" }) f.push_back(d + n);
        for (const char* n : { "truetype/dejavu/DejaVuSans.ttf", "TTF/DejaVuSans.ttf", "dejavu-sans-fonts/DejaVuSans.ttf", "truetype/noto/NotoSansArabic-Regular.ttf",
                               "noto/NotoSansArabic-Regular.ttf", "truetype/noto/NotoSansHebrew-Regular.ttf", "noto/NotoSansHebrew-Regular.ttf" }) f.push_back(d + n);
#endif
        (void)bold; (void)l; (void)han; (void)hangul; (void)thai; (void)indic; (void)traditional;   // no system fonts here (web)
        return f;
    }

    // The source of a font file of the system, read when it is first asked for; 0 when it is not there.
    std::uint32_t systemSource(const std::string& path)
    {
        static std::unordered_map<std::string, std::uint32_t> s_known;
        const auto it = s_known.find(path);
        if (it != s_known.end()) return it->second;
        std::uint32_t source = 0;
        std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
        if (in)
        {
            std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (file.size() > 1024) source = addSource(std::hash<std::string>{}(path), nullptr, std::move(file));
        }
        if (source) HE_LOG_DEBUG(Core, "UIFont: characters the game's fonts lack come from %s", path.c_str());
        return s_known[path] = source;
    }

    bool hasGlyph(std::uint32_t source, std::uint32_t cp)
    { return source && stbtt_FindGlyphIndex(&g_sources[source - 1]->info, static_cast<int>(cp)) != 0; }

    // An atlas of its own for `chars` (sorted), under a key of its own. Baked once and never changed, like every
    // atlas: the backends upload each key once. `own`: the asking font's further characters, else another font's.
    UIGlyphRef fromPage(std::uint32_t source, bool own, std::uint32_t cp, std::uint64_t which, const std::vector<std::uint32_t>& chars)
    {
        const FontSource& s = *g_sources[source - 1];
        const std::uint64_t h = mix(mix(mix(14695981039346656037ull, s.id), own ? 1 : 2), which);
        std::uint32_t key = static_cast<std::uint32_t>(h ^ (h >> 32));
        if (key == 0) key = 1;
        auto& cache = UIFontCache::cache();
        auto it = cache.find(key);
        if (it == cache.end())
        {
            std::vector<CpRange> ranges;
            std::size_t count = 0;
            for (const std::uint32_t c : chars)
            {
                if (!hasGlyph(source, c)) continue;
                ++count;
                if (!ranges.empty() && ranges.back().first + ranges.back().count == c) ++ranges.back().count;
                else ranges.push_back({ c, 1 });
            }
            BakedUIFont f;
            // Smaller where there are thousands of them: two thousand at 40 px fill 2048 x 2048.
            f.bakePx = count <= 1100 ? 56.0f : count <= 2000 ? 40.0f : 32.0f;
            const float need = static_cast<float>(count) * (f.bakePx + 2.0f) * (f.bakePx + 2.0f);
            for (f.atlasW = 128; static_cast<float>(f.atlasW) * f.atlasW < need && f.atlasW < 4096; ) f.atlasW *= 2;
            f.atlasH = f.atlasW;
            f.ok = bakeRanges(s.data, f, ranges);
            // Another font's letters take the size of the text they stand in: the same em square, whatever that
            // font calls its height. 0.853 is Roboto's em in units of its height, as FontSource::em is.
            if (!own) f.bakePx *= s.em / 0.853f;
            it = cache.emplace(key, std::move(f)).first;
        }
        const BakedGlyph* g = it->second.ok ? it->second.glyph(cp) : nullptr;
        return g ? UIGlyphRef{ g, &it->second, key } : UIGlyphRef{};
    }

    UIGlyphRef findElsewhere(std::uint32_t own, std::uint32_t cp)
    {
        std::vector<std::uint32_t> block(256);
        for (std::uint32_t i = 0; i < 256; ++i) block[i] = (cp & ~0xFFu) + i;
        const bool ofTheTexts = std::binary_search(g_textChars.begin(), g_textChars.end(), cp);
        auto from = [&](std::uint32_t source) -> UIGlyphRef
        {
            if (!hasGlyph(source, cp)) return {};
            // The texts of the running language share one atlas, so a menu is one texture; what comes in later
            // (a player's name, chat) is baked with its neighbours.
            if (ofTheTexts)
                if (const UIGlyphRef r = fromPage(source, source == own, cp, g_textHash, g_textChars); r.glyph) return r;
            return fromPage(source, source == own, cp, cp >> 8, block);
        };
        if (const UIGlyphRef r = from(own); r.glyph) return r;
        if (cp >= 0xE000 && cp <= 0xF8FF) return {};       // private use: only the font it belongs to knows it
        const std::string language = loc::language();
        // The project's: the ones for this language ("Noto.ja"), the ones for every language, the others.
        for (const int turn : { 0, 1, 2 })
            for (const UIFallbackFont& p : g_projectFonts)
            {
                if ((p.language.empty() ? 1 : !language.empty() && loc::bestMatch(language, { p.language }) == p.language ? 0 : 2) != turn) continue;
                auto it = g_projectSources.find(p.id);
                if (it == g_projectSources.end()) it = g_projectSources.emplace(p.id, addSource(p.id, nullptr, p.load())).first;
                if (const UIGlyphRef r = from(it->second); r.glyph) return r;
            }
        if (g_systemFonts)
            for (const std::string& path : systemFontsFor(cp, language, g_sources[own - 1]->id == kBoldSource))
                if (const UIGlyphRef r = from(systemSource(path)); r.glyph) return r;
        return {};
    }

    void rememberTexts()
    {
        g_found.clear();
        g_foundFor = loc::revision();
        g_textChars.clear();
        for (const std::string& t : loc::shownTexts())
            for (const UIShapedChar& c : uiShapeText(t)) if (c.cp >= 0xA0) g_textChars.push_back(c.cp);
        std::sort(g_textChars.begin(), g_textChars.end());
        g_textChars.erase(std::unique(g_textChars.begin(), g_textChars.end()), g_textChars.end());
        g_textHash = 14695981039346656037ull;
        for (const std::uint32_t c : g_textChars) g_textHash = mix(g_textHash, c);
    }
}

UIGlyphRef uiGlyphFor(const BakedUIFont& font, std::uint32_t key, std::uint32_t cp)
{
    if (const BakedGlyph* g = font.glyph(cp)) return { g, &font, key };
    // Nothing to draw in a control character, a joiner, a direction mark or a variation selector.
    if (font.source == 0 || cp < 0xA0 || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202E) ||
        (cp >= 0x2060 && cp <= 0x206F) || (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF) return {};
    std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
    if (g_foundFor != loc::revision()) rememberTexts();
    const std::uint64_t k = (static_cast<std::uint64_t>(font.source) << 32) | cp;
    if (const auto it = g_found.find(k); it != g_found.end()) return it->second;
    return g_found[k] = findElsewhere(font.source, cp);
}

void uiSetFallbackFonts(std::vector<UIFallbackFont> fonts)
{
    std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
    g_projectFonts = std::move(fonts);
    g_projectSources.clear();   // one that could not be read may be there now
    g_found.clear();
}

std::string uiSystemFontFile(std::uint32_t cp, const std::string& language)
{
    std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
    for (const std::string& path : systemFontsFor(cp, language, false)) if (hasGlyph(systemSource(path), cp)) return path;
    return {};
}

void uiUseSystemFonts(bool on)
{
    std::lock_guard<std::recursive_mutex> lock(g_fontMutex);
    g_systemFonts = on;
    g_found.clear();
}

namespace
{
    // One character's advance at `scale` (pixels per texel of `font`'s own atlas). A
    // character nobody carries has no metrics and contributes nothing, exactly as the
    // emit loop draws nothing for it — the two have to agree or the caret lands beside
    // the glyph.
    float advanceOf(const BakedUIFont& font, std::uint32_t cp, float scale)
    {
        if (const BakedGlyph* g = font.glyph(cp)) return g->xadvance * scale;
        const UIGlyphRef r = uiGlyphFor(font, 0, cp);
        return r.glyph ? r.glyph->xadvance * (scale * font.bakePx / r.font->bakePx) : 0.0f;
    }

    // `each(cp, isSpace)` for every character that takes room, Arabic in its joined forms.
    template <class F> void eachAdvance(const BakedUIFont& font, const std::string& s, float scale, F&& each)
    {
        if (uiHasRtl(s))
        {
            for (const UIShapedChar& c : uiShapeText(s)) each(c.cp && !c.mark ? advanceOf(font, c.cp, scale) : 0.0f, c.cp == ' ');
            return;
        }
        for (std::size_t i = 0; i < s.size(); )
        {
            const std::uint32_t cp = uiUtf8Decode(s, i);
            each(advanceOf(font, cp, scale), cp == ' ');
        }
    }

    // Advance width of one line at `sizePx`.
    float lineWidth(const BakedUIFont& font, const std::string& s, float scale)
    {
        float w = 0.0f;
        eachAdvance(font, s, scale, [&](float a, bool) { w += a; });
        return w;
    }

    // lineWidth, continued: adds the advances of `s` to a running sum `w`, one
    // character after the other, so the result is the very float lineWidth gives
    // for the text before `s` followed by `s`. `ink` is that sum as of the last
    // character that is not a space — the width of the text with its trailing
    // spaces cut off — and stays as it was when `s` has none.
    float advanceFrom(const BakedUIFont& font, const std::string& s, float scale,
                      float w, float& ink)
    {
        eachAdvance(font, s, scale, [&](float a, bool space) { w += a; if (!space) ink = w; });
        return w;
    }

    // One past the last byte of what must stay on one line from `i` on: a word, or a
    // single Chinese or Japanese character.
    std::size_t unitEnd(const std::string& s, std::size_t i, std::size_t end)
    {
        while (i < end && s[i] != ' ')
        {
            const std::size_t next = uiUtf8Next(s, i);
            if (uiMayBreakAfter(s, i)) return next;
            i = next;
        }
        return i;
    }
} // namespace

std::vector<std::string> layoutUITextLines(const BakedUIFont& font, const std::string& text,
                                           float sizePx, float wrapWidth, bool wrap)
{
    std::vector<std::string> lines;
    if (!font.ok || sizePx <= 0.0f) { lines.push_back(text); return lines; }
    const float scale = sizePx / font.bakePx;

    // Hard breaks first — '\r' is swallowed so CRLF text doesn't render a box.
    std::string cur;
    for (char c : text)
    {
        if (c == '\n') { lines.push_back(cur); cur.clear(); }
        else if (c != '\r') cur.push_back(c);
    }
    lines.push_back(cur);
    // ── A trailing break does not start a line ───────────────────────────────
    // "Option 2\n" is one line, not one line and an empty one. It matters far
    // more than it looks: an empty last line is half the block's height, so a
    // vertically centred label with a stray newline is drawn hard against the
    // top of its rect — which is exactly what an author gets by pressing Enter
    // in the Text box to mean "done". ImGui's own CalcTextSizeA drops it too,
    // which is why the designer showed such a label correctly while the engine
    // did not, and a designer that disagrees with the engine is worse than
    // either being wrong.
    //
    // Exactly ONE is dropped, so a deliberate blank line ("a\n\n") still leaves
    // one, and an empty string is still one (empty) line rather than none.
    if (lines.size() > 1 && lines.back().empty()) lines.pop_back();

    if (!wrap || wrapWidth <= 0.0f) return lines;

    // Greedy word wrap on each hard line. A single word wider than the line is
    // hard-broken so it can never overflow the rect.
    // Trailing spaces would offset a centred line and inflate the fit test.
    auto trimmed = [](std::string s) {
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    };
    std::vector<std::string> wrapped;
    for (const std::string& line : lines)
    {
        if (lineWidth(font, line, scale) <= wrapWidth) { wrapped.push_back(line); continue; }
        std::string acc;
        // What `acc` measures, kept as it grows instead of measured again per word:
        // its whole width, and its width without trailing spaces. Both are 0 while
        // `acc` is empty.
        float accW = 0.0f, accInk = 0.0f;
        size_t i = 0;
        while (i < line.size())
        {
            // Next word plus the run of spaces that follows it.
            size_t e = unitEnd(line, i, line.size());
            while (e < line.size() && line[e] == ' ') ++e;
            std::string word = line.substr(i, e - i);
            i = e;

            // `acc + word` as `acc` is now, and its width without trailing spaces.
            float nextInk = accInk;
            float nextW   = advanceFrom(font, word, scale, accW, nextInk);

            // Doesn't fit after what's already on this line → flush the line.
            if (!acc.empty() && nextInk > wrapWidth)
            {
                wrapped.push_back(trimmed(acc));
                acc.clear();
                accW = accInk = nextInk = 0.0f;
                nextW = advanceFrom(font, word, scale, 0.0f, nextInk);
            }
            // Even alone the word overflows → hard-break it, longest prefix first.
            // The prefix always takes at least one character, so this terminates.
            while (acc.empty() && word.size() > 1 && nextInk > wrapWidth)
            {
                // Character by character, not byte by byte: a break inside a
                // two-byte umlaut would leave half a character on each line, and
                // neither half is anything.
                std::size_t headEnd = 0;
                float headW = 0.0f;
                while (headEnd < word.size())
                {
                    const std::size_t next = uiNextCluster(word, headEnd);
                    float withCh = headW;
                    for (std::size_t n = headEnd; n < next; )
                        withCh += advanceOf(font, uiUtf8Decode(word, n), scale);
                    if (headEnd > 0 && withCh > wrapWidth) break;
                    headW   = withCh;
                    headEnd = next;
                }
                wrapped.push_back(word.substr(0, headEnd));
                word.erase(0, headEnd);
                nextInk = 0.0f;
                nextW   = advanceFrom(font, word, scale, 0.0f, nextInk);
            }
            acc += word;
            accW   = nextW;
            accInk = nextInk;
        }
        wrapped.push_back(trimmed(acc));
    }
    return wrapped;
}

// ── Rich text markup ─────────────────────────────────────────────────────────

bool uiParseRichColor(const std::string& s, glm::vec4& out)
{
    if (s.size() != 7 && s.size() != 9) return false;
    if (s[0] != '#') return false;
    auto hex = [](char c, int& v) {
        if (c >= '0' && c <= '9') { v = c - '0';      return true; }
        if (c >= 'a' && c <= 'f') { v = c - 'a' + 10; return true; }
        if (c >= 'A' && c <= 'F') { v = c - 'A' + 10; return true; }
        return false;
    };
    float ch[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    const int count = s.size() == 7 ? 3 : 4;
    for (int i = 0; i < count; ++i)
    {
        int hi = 0, lo = 0;
        if (!hex(s[1 + i * 2], hi) || !hex(s[2 + i * 2], lo)) return false;
        ch[i] = static_cast<float>(hi * 16 + lo) / 255.0f;
    }
    out = glm::vec4(ch[0], ch[1], ch[2], ch[3]);
    return true;
}

namespace
{
    // A run of attributes while the parser is inside a tag. The stack IS the
    // nesting: `<link=x><color=#f00>a</>b</>` gives "a" both and "b" only the
    // link, which is what anyone who has written markup expects.
    struct RichScope
    {
        std::string color; float sizeScale = 1.0f; std::string link;
        UIFontFace  face = UIFontFace::Base;
    };

    // Does `s` at `i` start a tag this parser understands, and where does it end?
    // Returns false for everything else — the one rule the whole format rests on:
    // a tag that is not fully understood is TEXT. No special case per mistake,
    // nothing silently swallowed, and a stray '<' in a sentence stays a '<'.
    bool readTag(const std::string& s, std::size_t i, std::size_t& outEnd,
                 std::string& outName, std::string& outValue)
    {
        if (i >= s.size() || s[i] != '<') return false;
        const std::size_t close = s.find('>', i + 1);
        if (close == std::string::npos) return false;
        const std::string body = s.substr(i + 1, close - i - 1);
        outEnd = close + 1;
        if (body == "/") { outName = "/"; outValue.clear(); return true; }
        // The one tag with no value: `<b>` … `</>`. Closed the same way as every
        // other scope, so there is one closing form to remember and not two.
        if (body == "b") { outName = "b"; outValue.clear(); return true; }
        const std::size_t eq = body.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= body.size()) return false;
        outName  = body.substr(0, eq);
        outValue = body.substr(eq + 1);
        if (outName == "color")
        { glm::vec4 ignored{}; return uiParseRichColor(outValue, ignored); }
        if (outName == "size")
        {
            try { const float v = std::stof(outValue); return v > 0.0f && v < 100.0f; }
            catch (...) { return false; }
        }
        if (outName == "link") return true;   // any id will do; it is the graph's word
        // An icon name is checked HERE, against the face's own list, so a
        // misspelled one falls under the same rule as everything else and shows
        // up as the text somebody typed instead of as an invisible nothing.
        if (outName == "icon") return uiIconCodepoint(outValue) != 0;
        return false;                          // unknown name: text, like everything else
    }

    // Append `cp` to `s` as UTF-8. Icons live above 0xE000, so this is the
    // three-byte case; the rest is here so the function is not a lie.
    void appendUtf8(std::string& s, std::uint32_t cp)
    {
        if (cp < 0x80) { s.push_back((char)cp); return; }
        if (cp < 0x800)
        {
            s.push_back((char)(0xC0 | (cp >> 6)));
            s.push_back((char)(0x80 | (cp & 0x3F)));
            return;
        }
        if (cp < 0x10000)
        {
            s.push_back((char)(0xE0 | (cp >> 12)));
            s.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            s.push_back((char)(0x80 | (cp & 0x3F)));
            return;
        }
        s.push_back((char)(0xF0 | (cp >> 18)));
        s.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back((char)(0x80 | (cp & 0x3F)));
    }
} // namespace

UIRichText uiParseRichText(const std::string& written)
{
    std::string scratch;
    const std::string& markup = loc::resolve(written, scratch);   // "loc:key", in the language that runs
    UIRichText out;
    std::vector<RichScope> stack;
    // The run being built. Flushed whenever the attributes change, so the run
    // list covers the plain text exactly once with no empty runs in it.
    UITextRun cur;
    const RichScope noScope;
    auto attrs = [&]() -> const RichScope& { return stack.empty() ? noScope : stack.back(); };
    // A fresh run at the end of the text so far, carrying the scope's attributes.
    auto startRun = [&](const RichScope& a) {
        cur = UITextRun{};
        cur.begin = out.text.size();
        cur.color = a.color; cur.sizeScale = a.sizeScale; cur.link = a.link;
        cur.face  = a.face;
    };
    auto flush = [&]() {
        cur.end = out.text.size();
        if (cur.end > cur.begin) out.runs.push_back(cur);
        startRun(attrs());
    };

    for (std::size_t i = 0; i < markup.size(); )
    {
        // The escape, before anything else looks at a '<'.
        if (markup[i] == '<' && i + 1 < markup.size() && markup[i + 1] == '<')
        { out.text.push_back('<'); i += 2; continue; }

        std::size_t end = 0;
        std::string name, value;
        if (markup[i] == '<' && readTag(markup, i, end, name, value))
        {
            if (name == "/")
            {
                // Nothing open: a `</>` that closes nothing is text, by the one
                // rule. It is also the only way to write one literally.
                if (stack.empty()) { out.text += "</>"; i = end; continue; }
                flush();
                stack.pop_back();
                startRun(attrs());
            }
            else if (name == "icon")
            {
                // The one tag that does not open a scope: it INSERTS a character
                // and is done. It inherits colour, size and link from where it
                // stands — an icon inside a link is part of the link, and an
                // icon in a coloured run is that colour — because the alternative
                // is explaining which attributes reach it and which do not.
                flush();
                const RichScope& a = attrs();
                UITextRun ic;
                ic.begin = out.text.size();
                appendUtf8(out.text, uiIconCodepoint(value));
                ic.end       = out.text.size();
                ic.color     = a.color;
                ic.sizeScale = a.sizeScale;
                ic.link      = a.link;
                ic.face      = UIFontFace::Icon;
                out.runs.push_back(ic);
                startRun(a);
                i = end;
                continue;
            }
            else
            {
                flush();
                RichScope a = attrs();
                if (name == "color") a.color = value;
                else if (name == "size") a.sizeScale = std::stof(value);
                else if (name == "link") { a.link = value; out.hasLinks = true; }
                else if (name == "b") a.face = UIFontFace::Bold;
                stack.push_back(a);
                startRun(a);
            }
            i = end;
            continue;
        }
        out.text.push_back(markup[i]);
        ++i;
    }
    // An unclosed tag simply runs to the end — the alternative is dropping text
    // somebody wrote because they forgot four characters.
    cur.end = out.text.size();
    if (cur.end > cur.begin) out.runs.push_back(cur);
    // A label with no markup at all is ONE run over the whole string, which is
    // what makes every consumer able to treat plain and rich text alike.
    if (out.runs.empty() && !out.text.empty())
        out.runs.push_back({ 0, out.text.size(), {}, 1.0f, {} });
    return out;
}

namespace
{
    // Which baked atlas a run's glyphs come from, and under which key the
    // renderer knows it. One function, used by the measure AND the draw, for the
    // same reason the layout itself is one function.
    struct ResolvedFace { const BakedUIFont* font; std::uint32_t key; };

    ResolvedFace resolveFace(const BakedUIFont& base, std::uint32_t baseKey, UIFontFace face)
    {
        if (face == UIFontFace::Base) return { &base, baseKey };
        // An element drawing in an imported Font asset has no engine bold of ITS
        // family, so `<b>` there stays in the family it is in — a Roboto bold
        // word inside somebody's serif label is worse than an unbolded one. An
        // icon is not a weight of anything, so it is not subject to that.
        if (face == UIFontFace::Bold && baseKey != 0) return { &base, baseKey };
        const std::uint32_t k = uiEngineFaceKey(face);
        if (k == 0) return { &base, baseKey };
        const BakedUIFont* f = UIFontCache::find(k);
        return (f && f->ok) ? ResolvedFace{ f, k } : ResolvedFace{ &base, baseKey };
    }

    // One glyph's quad, for the plain and the rich emit alike. `penX` is the pen
    // position INCLUDING the line's left edge: the plain path hands in `x + penX`,
    // so the sum is formed before the glyph's offset is added, as it always was.
    void pushGlyphQuad(std::vector<UIRenderObject>& out, const BakedGlyph& g,
                       float penX, float baseline, float scale, float invW, float invH,
                       const glm::vec4& color, int layer, std::uint32_t atlasKey)
    {
        UIRenderObject ro;
        ro.position = { penX + g.xoff * scale, baseline + g.yoff * scale };
        ro.size     = { (g.x1 - g.x0) * scale, (g.y1 - g.y0) * scale };
        ro.uvMin    = { g.x0 * invW, g.y0 * invH };
        ro.uvMax    = { g.x1 * invW, g.y1 * invH };
        ro.color    = color;
        ro.type     = 2;
        ro.layer    = layer;
        ro.fontAtlasKey = atlasKey;
        out.push_back(std::move(ro));
    }

    // One character at `left + penX`, from whichever atlas has it, and the pen moved on.
    void emitGlyph(std::vector<UIRenderObject>& out, const BakedUIFont& font, std::uint32_t atlasKey,
                   std::uint32_t cp, float left, float& penX, float baseline, float scale,
                   const glm::vec4& color, int layer)
    {
        const UIGlyphRef r = uiGlyphFor(font, atlasKey, cp);
        if (!r.glyph) return;
        const float s = r.font == &font ? scale : scale * font.bakePx / r.font->bakePx;
        pushGlyphQuad(out, *r.glyph, left + penX, baseline, s, 1.0f / (float)r.font->atlasW, 1.0f / (float)r.font->atlasH,
                      color, layer, r.key);
        penX += r.glyph->xadvance * s;
    }

    // Characters in drawing order (uiVisualOrder). A mark is centred on the letter before it: where exactly it
    // belongs only the font's positioning table knows, which nobody reads here.
    void emitShaped(std::vector<UIRenderObject>& out, const BakedUIFont& font, std::uint32_t atlasKey,
                    const std::vector<UIShapedChar>& chars, float left, float baseline, float scale,
                    const glm::vec4& color, int layer)
    {
        float penX = 0.0f, letter = 0.0f;   // `letter`: where the last one started
        for (const UIShapedChar& c : chars)
        {
            if (c.cp == 0) continue;
            if (!c.mark) { letter = penX; emitGlyph(out, font, atlasKey, c.cp, left, penX, baseline, scale, color, layer); continue; }
            const UIGlyphRef r = uiGlyphFor(font, atlasKey, c.cp);
            if (!r.glyph) continue;
            const float s = scale * font.bakePx / r.font->bakePx;
            float at = (letter + penX) * 0.5f - (r.glyph->xoff + (r.glyph->x1 - r.glyph->x0) * 0.5f) * s;
            emitGlyph(out, font, atlasKey, c.cp, left, at, baseline, scale, color, layer);
        }
    }
} // namespace

UIRichLayout uiLayoutRichText(const BakedUIFont& font, const UIRichText& rt,
                              const glm::vec2& rectPos, const glm::vec2& rectSize,
                              float sizePx, const UITextLayout& opts,
                              std::uint32_t baseKey)
{
    UIRichLayout out;
    if (!font.ok || sizePx <= 0.0f || rt.text.empty()) return out;

    // Which run a byte belongs to. The runs cover the text exactly once and in
    // order, so this walks forward with the scan rather than searching.
    std::size_t runCursor = 0;
    auto runAt = [&](std::size_t b) {
        while (runCursor + 1 < rt.runs.size() && b >= rt.runs[runCursor].end) ++runCursor;
        while (runCursor > 0 && b < rt.runs[runCursor].begin) --runCursor;
        return runCursor;
    };
    auto sizeAt = [&](std::size_t b) {
        if (rt.runs.empty()) return sizePx;
        return sizePx * rt.runs[runAt(b)].sizeScale;
    };
    auto faceAt = [&](std::size_t b) {
        return resolveFace(font, baseKey,
                           rt.runs.empty() ? UIFontFace::Base : rt.runs[runAt(b)].face);
    };
    // Advance of the CHARACTER at `b` — the byte walks below all step with
    // uiUtf8Next, so `b` is always a character boundary and a two-byte umlaut is
    // measured once, not twice. Scaled by ITS OWN face's bake size: the icon face
    // is baked smaller than the text one, and dividing by the wrong one would
    // make every icon the wrong size in a way that only shows up next to text.
    auto advanceAt = [&](std::size_t b, std::uint32_t cp) {
        const ResolvedFace rf = faceAt(b);
        return advanceOf(*rf.font, cp, sizeAt(b) / rf.font->bakePx);
    };
    // Measured once per character, up front: the line scan, each line's width and
    // the pieces all walk the same characters, and every advanceAt is a face
    // lookup and a glyph lookup. Indexed by the byte a character starts at.
    std::vector<float> advance(rt.text.size(), 0.0f);
    // Text with Hebrew or Arabic in it is shaped as a whole (a run's edge does not
    // part two letters) and drawn in another order than it is written; `shaped` stays
    // empty for everything else.
    const bool rtlText = uiHasRtl(rt.text) && uiReadsRtl(rt.text);
    std::vector<UIShapedChar> shaped;
    if (uiHasRtl(rt.text)) shaped = uiShapeText(rt.text);
    for (const UIShapedChar& c : shaped) advance[c.byte] = c.cp && !c.mark ? advanceAt(c.byte, c.cp) : 0.0f;
    if (shaped.empty())
        for (std::size_t b = 0; b < rt.text.size(); )
        {
            const std::size_t at = b;
            const std::uint32_t cp = uiUtf8Decode(rt.text, b);
            advance[at] = advanceAt(at, cp);
        }

    // ── Lines ────────────────────────────────────────────────────────────────
    // Byte ranges, because a piece has to name bytes to know its run. Hard breaks
    // always; greedy word wrap on top when asked, measured with each character's
    // OWN size — a wrap that measured everything at the element's size would put
    // a large word past the edge.
    struct Line { std::size_t begin = 0, end = 0; };
    std::vector<Line> lines;
    {
        Line cur{ 0, 0 };
        std::size_t i = 0;
        float width = 0.0f;          // of what is on the line, trailing spaces included
        float sinceBreak = 0.0f;     // width of the word being built
        std::size_t lastBreak = std::string::npos;   // byte after the last space run
        auto push = [&](std::size_t end) {
            cur.end = end;
            lines.push_back(cur);
            cur = Line{ end, end };
            width = sinceBreak = 0.0f;
            lastBreak = std::string::npos;
        };
        while (i < rt.text.size())
        {
            const char c = rt.text[i];
            if (c == '\r') { ++i; continue; }
            if (c == '\n') { push(i); cur.begin = i + 1; ++i; continue; }
            const float adv = advance[i];
            const bool wrapHere = opts.wrap && rectSize.x > 0.0f &&
                                  width + adv > rectSize.x && i > cur.begin;
            if (wrapHere)
            {
                // Break at the last space if the line has one, otherwise inside
                // the word — a single word wider than the line must never
                // overflow the rect, the same rule the plain path follows.
                if (lastBreak != std::string::npos && lastBreak > cur.begin)
                {
                    const std::size_t at = lastBreak;
                    push(at);
                    cur.begin = at;
                    i = at;
                    // Re-measure the word that moved down with us.
                    continue;
                }
                push(i);
                cur.begin = i;
                continue;
            }
            if (c == ' ') { lastBreak = i + 1; sinceBreak = 0.0f; }
            else if (opts.wrap && uiMayBreakAfter(rt.text, i)) { lastBreak = uiUtf8Next(rt.text, i); sinceBreak = 0.0f; }
            else sinceBreak += adv;
            width += adv;
            i = uiUtf8Next(rt.text, i);
        }
        cur.end = rt.text.size();
        lines.push_back(cur);
        // A trailing break does not start a line — the same rule (and the same
        // reason) as layoutUITextLines: an empty last line is half a line of
        // height, and a centred label with a stray newline sits too high.
        if (lines.size() > 1 && lines.back().begin >= lines.back().end) lines.pop_back();
    }

    // ── Where each line sits ─────────────────────────────────────────────────
    // A line is as tall as its TALLEST run, and every piece on it shares one
    // baseline. With one size throughout, all of this collapses to the plain
    // path's formula, which is what keeps existing labels exactly where they are.
    std::vector<float> lineSize(lines.size(), sizePx), lineWidthPx(lines.size(), 0.0f);
    for (std::size_t li = 0; li < lines.size(); ++li)
    {
        float mx = 0.0f;
        std::size_t lastInk = lines[li].begin;
        for (std::size_t b = lines[li].begin; b < lines[li].end; )
        {
            const std::size_t next = uiUtf8Next(rt.text, b);
            mx = std::max(mx, sizeAt(b));
            if (rt.text[b] != ' ') lastInk = next;
            b = next;
        }
        // Trailing spaces neither widen the line nor shift a centred one.
        float trimmed = 0.0f;
        for (std::size_t b = lines[li].begin; b < lastInk; b = uiUtf8Next(rt.text, b))
            trimmed += advance[b];
        lineSize[li]    = mx > 0.0f ? mx : sizePx;
        lineWidthPx[li] = lines[li].end > lines[li].begin ? trimmed : 0.0f;
    }
    float blockHeight = lineSize.empty() ? 0.0f : lineSize.back();
    for (std::size_t li = 0; li + 1 < lines.size(); ++li)
        blockHeight += lineSize[li] * opts.lineSpacing;

    float blockTop = rectPos.y + (rectSize.y - blockHeight) * 0.5f;      // 1 = middle
    if (opts.alignV == 0)      blockTop = rectPos.y;
    else if (opts.alignV == 2) blockTop = rectPos.y + rectSize.y - blockHeight;

    // ── Pieces ───────────────────────────────────────────────────────────────
    float centre = blockTop + (lines.empty() ? 0.0f : lineSize[0] * 0.5f);
    for (std::size_t li = 0; li < lines.size(); ++li)
    {
        const float ls = lineSize[li];
        const float slack = std::max(0.0f, rectSize.x - lineWidthPx[li]);
        float x = rectPos.x + (opts.alignH == 1 ? slack * 0.5f
                             : opts.alignH == 2 || rtlText ? slack : 0.0f);
        // The BASE font's ascent, deliberately, even where a piece is in another
        // face: one line has one baseline. Taking each run's own ascent would put
        // a bold word a pixel off its neighbours, which reads as a wobble rather
        // than as emphasis.
        const float baseline = centre + (font.ascent * (ls / font.bakePx)) * 0.5f - ls * 0.08f;
        std::size_t b = lines[li].begin;
        if (!shaped.empty())
        {
            // In drawing order: a piece is what stands side by side and belongs to one run.
            std::vector<UIShapedChar> line;
            for (const UIShapedChar& c : shaped) if (c.byte >= b && c.byte < lines[li].end && c.cp != '\r') line.push_back(c);
            while (!line.empty() && line.back().cp == ' ') line.pop_back();   // they widened no line, so they push none aside
            line = uiVisualOrder(std::move(line), rtlText);
            for (std::size_t k = 0; k < line.size(); )
            {
                const std::size_t r = runAt(line[k].byte);
                UIRichPiece pc;
                pc.run = r; pc.begin = pc.end = line[k].byte;
                pc.line = static_cast<int>(li);
                pc.x = x;
                for (; k < line.size() && runAt(line[k].byte) == r; ++k)
                {
                    pc.begin = std::min(pc.begin, line[k].byte);
                    pc.end   = std::max(pc.end, uiUtf8Next(rt.text, line[k].byte));
                    pc.width += advance[line[k].byte];
                    pc.drawn.push_back(line[k]);
                }
                pc.sizePx = rt.runs.empty() ? sizePx : sizePx * rt.runs[r].sizeScale;
                pc.face   = rt.runs.empty() ? UIFontFace::Base : rt.runs[r].face;
                pc.baseline = baseline;
                pc.top = centre - ls * 0.5f; pc.height = ls;
                x += pc.width;
                out.pieces.push_back(std::move(pc));
            }
            b = lines[li].end;
        }
        while (b < lines[li].end)
        {
            const std::size_t r = runAt(b);
            std::size_t e = b;
            float w = 0.0f;
            while (e < lines[li].end && runAt(e) == r)
            { w += advance[e]; e = uiUtf8Next(rt.text, e); }
            UIRichPiece pc;
            pc.run = r; pc.begin = b; pc.end = e;
            pc.line = static_cast<int>(li);
            pc.x = x; pc.width = w;
            pc.sizePx = rt.runs.empty() ? sizePx : sizePx * rt.runs[r].sizeScale;
            pc.face   = rt.runs.empty() ? UIFontFace::Base : rt.runs[r].face;
            pc.baseline = baseline;
            pc.top = centre - ls * 0.5f; pc.height = ls;
            out.pieces.push_back(pc);
            x += w;
            b = e;
        }
        out.size.x = std::max(out.size.x, lineWidthPx[li]);
        if (li + 1 < lines.size()) centre += ls * opts.lineSpacing;
    }
    out.size.y = blockHeight;
    return out;
}

void uiEmitRichText(const BakedUIFont& font, std::uint32_t atlasKey,
                    const UIRichText& rt, const UIRichLayout& layout,
                    const glm::vec4& defaultColor, int layer,
                    std::vector<UIRenderObject>& out)
{
    if (!font.ok) return;
    for (const UIRichPiece& pc : layout.pieces)
    {
        // Per piece, because a piece is exactly the stretch that shares one face:
        // its atlas, its bake size and the key the renderer samples all come from
        // the same answer the layout already measured with.
        const ResolvedFace rf = resolveFace(font, atlasKey, pc.face);
        glm::vec4 colour = defaultColor;
        if (pc.run < rt.runs.size() && !rt.runs[pc.run].color.empty())
        {
            glm::vec4 c{};
            // Alpha travels with the element's own: a run says which colour, the
            // element says how visible it is (inherited opacity is applied to
            // every quad afterwards anyway, so this only keeps a run from being
            // MORE opaque than the label it sits in).
            if (uiParseRichColor(rt.runs[pc.run].color, c))
                colour = glm::vec4(glm::vec3(c), c.a * defaultColor.a);
        }
        const float scale = pc.sizePx / rf.font->bakePx;
        if (!pc.drawn.empty())
        {
            emitShaped(out, *rf.font, rf.key, pc.drawn, pc.x, pc.baseline, scale, colour, layer);
            continue;
        }
        float penX = pc.x;
        std::size_t b = pc.begin;
        while (b < pc.end && b < rt.text.size())
            emitGlyph(out, *rf.font, rf.key, uiUtf8Decode(rt.text, b), 0.0f, penX, pc.baseline, scale, colour, layer);
    }
}

std::string uiRichLinkAt(const UIRichText& rt, const UIRichLayout& layout,
                         float x, float y)
{
    for (const UIRichPiece& pc : layout.pieces)
    {
        if (pc.run >= rt.runs.size() || rt.runs[pc.run].link.empty()) continue;
        if (x < pc.x || x > pc.x + pc.width) continue;
        if (y < pc.top || y > pc.top + pc.height) continue;
        return rt.runs[pc.run].link;
    }
    return {};
}

std::vector<UITextLineRange> uiTextLineRanges(const std::string& text)
{
    std::vector<UITextLineRange> lines;
    std::size_t begin = 0;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != '\n') continue;
        std::size_t end = i;
        // A CRLF's '\r' is not part of the line's text, but it IS part of its
        // bytes — so it is left OUT of the range's end and the next line starts
        // after the '\n' regardless. That keeps the ranges a partition of the
        // string even for text pasted from a Windows editor.
        if (end > begin && text[end - 1] == '\r') --end;
        lines.push_back({ begin, end });
        begin = i + 1;
    }
    // The tail, always — this is the trailing empty line the label splitter
    // drops on purpose and an editor must keep (see the header).
    lines.push_back({ begin, text.size() });
    return lines;
}

std::vector<UITextVisualLine> uiTextVisualLines(const std::string& text)
{
    const std::vector<UITextLineRange> hard = uiTextLineRanges(text);
    std::vector<UITextVisualLine> out;
    out.reserve(hard.size());
    for (std::size_t i = 0; i < hard.size(); ++i)
        // The row below starts where the next authored line does; the last one
        // has nothing after it, so `next` is its own end. That is what makes
        // `byte < next` a usable question at every row including the last.
        out.push_back({ hard[i].begin, hard[i].end,
                        i + 1 < hard.size() ? hard[i + 1].begin : hard[i].end, true });
    return out;
}

std::vector<UITextVisualLine> uiTextWrapRanges(const BakedUIFont& font, const std::string& text,
                                               float sizePx, float wrapWidth)
{
    if (!font.ok || sizePx <= 0.0f || wrapWidth <= 0.0f) return uiTextVisualLines(text);
    const float scale = sizePx / font.bakePx;
    auto isBlank = [](char c) { return c == ' ' || c == '\t'; };
    const bool rtl = uiHasRtl(text);
    // `w` plus the advances of the bytes [from, to), one character after the
    // other, which is how lineWidth sums them. Both ends sit on character
    // boundaries, so decoding in place reads what decoding a copy would.
    auto extendWidth = [&](float w, std::size_t from, std::size_t to)
    {
        if (rtl) return w + lineWidth(font, text.substr(from, to - from), scale);
        while (from < to) w += advanceOf(font, uiUtf8Decode(text, from), scale);
        return w;
    };
    // Width of a byte run, measured exactly the way the glyphs are emitted.
    auto widthOf = [&](std::size_t from, std::size_t to) { return extendWidth(0.0f, from, to); };

    const std::vector<UITextLineRange> hard = uiTextLineRanges(text);
    std::vector<UITextVisualLine> out;
    for (std::size_t li = 0; li < hard.size(); ++li)
    {
        const UITextLineRange& ln = hard[li];
        const std::size_t e = ln.end;
        std::size_t segStart = ln.begin;   // where this row starts
        std::size_t visEnd   = ln.begin;   // …and how far its text reaches so far
        std::size_t cur      = ln.begin;   // the scan
        while (cur < e)
        {
            // One word, then the run of blanks behind it. A row that begins on
            // blanks takes one of them as its "word" so the scan cannot stall.
            std::size_t wEnd = cur;
            while (wEnd < e && !isBlank(text[wEnd]))
            {
                const std::size_t at = wEnd;
                wEnd = uiUtf8Next(text, wEnd);
                if (uiMayBreakAfter(text, at)) break;
            }
            if (wEnd == cur) ++wEnd;
            std::size_t sEnd = wEnd;
            while (sEnd < e && isBlank(text[sEnd])) ++sEnd;

            // Measured to the end of the WORD, never past it: the blanks behind
            // it are what the break eats, and counting them would wrap a line
            // that fits.
            const float w = widthOf(segStart, wEnd);
            if (w > wrapWidth && visEnd > segStart)
            {
                // Something is on the row already — send the word down and
                // measure it again there, alone.
                out.push_back({ segStart, visEnd, cur, false });
                segStart = visEnd = cur;
                continue;
            }
            if (w > wrapWidth && uiUtf8Next(text, segStart) < wEnd)
            {
                // Alone and still too wide. Break inside it, at the longest
                // prefix that fits and never at less than one CHARACTER — a
                // break by bytes would leave half an umlaut on each row, and
                // neither half is anything.
                std::size_t k = uiNextCluster(text, segStart), fit = k;
                float prefixW = widthOf(segStart, k);   // the row so far, up to k
                while (k < wEnd)
                {
                    if (prefixW > wrapWidth) break;
                    fit = k;
                    const std::size_t next = uiNextCluster(text, k);
                    prefixW = extendWidth(prefixW, k, next);
                    k = next;
                }
                out.push_back({ segStart, fit, fit, false });
                segStart = visEnd = cur = fit;
                continue;
            }
            visEnd = wEnd;
            cur    = sEnd;
        }
        // The row the authored line ends on reaches that line's end, trailing
        // blanks and all: the caret has to be able to sit behind what somebody
        // typed, even when it is a space. Where the row below begins is the
        // NEXT authored line's own answer rather than "one past the '\n'" —
        // a CRLF has two bytes there, and this way nobody has to remember it.
        out.push_back({ segStart, e,
                        li + 1 < hard.size() ? hard[li + 1].begin : e, true });
    }
    return out;
}

std::size_t uiVisualLineOfOffset(const std::vector<UITextVisualLine>& lines, std::size_t byte)
{
    if (lines.empty()) return 0;
    for (std::size_t i = 0; i + 1 < lines.size(); ++i)
        if (byte < lines[i].next) return i;
    return lines.size() - 1;
}

std::size_t uiLineOfOffset(const std::vector<UITextLineRange>& lines, std::size_t byte)
{
    if (lines.empty()) return 0;
    for (std::size_t i = 0; i < lines.size(); ++i)
        // `<= end` and not `< end`: the caret sits at the END of a line as often
        // as inside it, and that position belongs to THIS line rather than to
        // the start of the next one.
        if (byte <= lines[i].end) return i;
    return lines.size() - 1;
}

glm::vec2 measureUIText(const BakedUIFont& font, const std::string& written, float sizePx,
                        float wrapWidth, const UITextLayout& opts)
{
    std::string scratch;
    const std::string& text = loc::resolve(written, scratch);
    if (!font.ok || sizePx <= 0.0f) return { 0.0f, 0.0f };
    const float scale = sizePx / font.bakePx;
    const std::vector<std::string> lines =
        layoutUITextLines(font, text, sizePx, wrapWidth, opts.wrap);
    float w = 0.0f;
    for (const std::string& l : lines) w = std::max(w, lineWidth(font, l, scale));
    const float step = sizePx * opts.lineSpacing;
    const float h    = static_cast<float>(lines.size() - 1) * step + sizePx;
    return { w, h };
}

glm::vec2 measureUIText(const std::string& text, float sizePx,
                        float wrapWidth, const UITextLayout& opts)
{
    return measureUIText(sharedUIFont(), text, sizePx, wrapWidth, opts);
}

float uiCaretX(const BakedUIFont& font, const std::string& line, std::size_t byte, float sizePx)
{
    byte = std::min(byte, line.size());
    if (!font.ok || sizePx <= 0.0f) return 0.0f;
    const float scale = sizePx / font.bakePx;
    if (!uiHasRtl(line)) return lineWidth(font, line.substr(0, byte), scale);
    // The gap before a character is its left edge, its right one where the text runs to the left. At the end it
    // is the far edge of the last character.
    const bool atEnd = byte >= line.size();
    const std::size_t of = atEnd ? uiUtf8Prev(line, line.size()) : byte;
    float x = 0.0f;
    for (const UIShapedChar& c : uiVisualOrder(uiShapeText(line), uiReadsRtl(line)))
    {
        const float a = c.cp && !c.mark ? advanceOf(font, c.cp, scale) : 0.0f;
        if (c.byte == of) return ((c.level & 1) != 0) != atEnd ? x + a : x;
        x += a;
    }
    return x;
}

std::size_t uiByteAtX(const BakedUIFont& font, const std::string& line, float x, float sizePx)
{
    if (!font.ok || sizePx <= 0.0f) return 0;
    std::size_t best = 0;
    float nearest = -1.0f;
    // Every gap there is, from the line's own geometry; the first of two equally near wins.
    for (std::size_t i = 0; ; i = uiUtf8Next(line, i))
    {
        const float d = std::abs(uiCaretX(font, line, i, sizePx) - x);
        if (nearest < 0.0f || d < nearest) { nearest = d; best = i; }
        if (i >= line.size()) return best;
    }
}

void emitUITextGlyphs(const BakedUIFont& font, std::uint32_t atlasKey,
                      const std::string& written, const glm::vec2& rectPos,
                      const glm::vec2& rectSize, float sizePx,
                      const glm::vec4& color, int layer, const UITextLayout& opts,
                      std::vector<UIRenderObject>& out)
{
    std::string scratch;
    const std::string& text = loc::resolve(written, scratch);
    if (!font.ok || text.empty() || sizePx <= 0.0f) return;

    const std::size_t first = out.size();
    const float scale = sizePx / font.bakePx;
    const std::vector<std::string> lines =
        layoutUITextLines(font, text, sizePx, rectSize.x, opts.wrap);

    // Where the whole block of lines sits vertically. Middle is the historic
    // behaviour and the default; Top and Bottom put the block's own height
    // against the matching edge. Line i sits `step` below i-1 either way.
    const float step        = sizePx * opts.lineSpacing;
    const float blockHeight = static_cast<float>(lines.size() - 1) * step + sizePx;
    float blockCentre = rectPos.y + rectSize.y * 0.5f;              // 1 = middle
    if (opts.alignV == 0) blockCentre = rectPos.y + blockHeight * 0.5f;
    else if (opts.alignV == 2)
        blockCentre = rectPos.y + rectSize.y - blockHeight * 0.5f;
    const float firstCentre = blockCentre - static_cast<float>(lines.size() - 1) * step * 0.5f;

    const bool rtl = uiHasRtl(text), rtlText = rtl && opts.followDirection && uiReadsRtl(text);

    for (size_t li = 0; li < lines.size(); ++li)
    {
        const std::string& line = lines[li];
        if (line.empty()) continue;                    // blank line still advances

        const float runW = lineWidth(font, line, scale);
        // Per LINE, not per block: centring a paragraph centres each of its
        // lines, which is what centring text means.
        const float slack = std::max(0.0f, rectSize.x - runW);
        const float x = rectPos.x + (opts.alignH == 1 ? slack * 0.5f
                                   : opts.alignH == 2 || rtlText ? slack
                                                      : 0.0f);
        // Baseline: line centre shifted down by half the ascent (as before).
        const float baseline = firstCentre + static_cast<float>(li) * step
                             + (font.ascent * scale) * 0.5f - sizePx * 0.08f;

        if (rtl)
        {
            emitShaped(out, font, atlasKey, uiVisualOrder(uiShapeText(line), uiReadsRtl(text)), x, baseline, scale, color, layer);
            continue;
        }
        float penX = 0.0f;
        for (std::size_t b = 0; b < line.size(); )
            emitGlyph(out, font, atlasKey, uiUtf8Decode(line, b), x, penX, baseline, scale, color, layer);
    }
    uiAddTextEffects(out, first, opts);
}

void uiAddTextEffects(std::vector<UIRenderObject>& out, std::size_t first, const UITextLayout& opts)
{
    const bool outline = opts.outlineWidth > 0.0f;
    if ((!opts.shadow && !outline) || first >= out.size()) return;

    const std::vector<UIRenderObject> run(out.begin() + static_cast<std::ptrdiff_t>(first), out.end());
    out.resize(first);
    auto again = [&](const glm::vec2& by, const glm::vec4& color)
    {
        for (UIRenderObject q : run)
        {
            q.position += by;
            q.color = glm::vec4(glm::vec3(color), color.a * q.color.a);
            out.push_back(q);
        }
    };
    if (opts.shadow) again(opts.shadowOffset, opts.shadowColor);
    if (outline)
    {
        // shortcut: eight copies. A see-through outline is denser where they overlap
        // and one wider than the strokes shows gaps; a distance-field atlas fixes both.
        const float w = opts.outlineWidth, d = w * 0.70710678f;
        const glm::vec2 ring[8] = { { -w, 0.0f }, { w, 0.0f }, { 0.0f, -w }, { 0.0f, w },
                                    { -d, -d }, { d, -d }, { -d, d }, { d, d } };
        for (const glm::vec2& by : ring) again(by, opts.outlineColor);
    }
    out.insert(out.end(), run.begin(), run.end());
}

void emitUITextGlyphs(const BakedUIFont& font, std::uint32_t atlasKey,
                      const std::string& text, const glm::vec2& rectPos,
                      const glm::vec2& rectSize, float sizePx,
                      const glm::vec4& color, int layer, bool centerH,
                      std::vector<UIRenderObject>& out)
{
    UITextLayout opts; opts.alignH = centerH ? 1 : 0;   // no wrapping unless asked for
    emitUITextGlyphs(font, atlasKey, text, rectPos, rectSize, sizePx, color, layer, opts, out);
}

void emitUITextGlyphs(const std::string& text, const glm::vec2& rectPos,
                      const glm::vec2& rectSize, float sizePx,
                      const glm::vec4& color, int layer, bool centerH,
                      std::vector<UIRenderObject>& out)
{
    emitUITextGlyphs(sharedUIFont(), 0, text, rectPos, rectSize, sizePx, color, layer, centerH, out);
}

const std::vector<UIFontMipLevel>& uiFontMips(const BakedUIFont& f)
{
    struct Entry { const void* src = nullptr; int w = 0, h = 0; std::vector<UIFontMipLevel> levels; };
    static std::mutex m;
    static std::unordered_map<const BakedUIFont*, Entry> cache;
    std::lock_guard<std::mutex> lock(m);
    Entry& e = cache[&f];
    if (e.src == f.pixels.data() && e.w == f.atlasW && e.h == f.atlasH) return e.levels;
    e.src = f.pixels.data(); e.w = f.atlasW; e.h = f.atlasH;
    e.levels.clear();
    if (!f.ok || f.pixels.empty()) return e.levels;
    const std::uint8_t* src = f.pixels.data();
    int w = f.atlasW, h = f.atlasH;
    while (w > 1 || h > 1)
    {
        UIFontMipLevel l;
        l.w = std::max(1, w / 2); l.h = std::max(1, h / 2);
        l.px.resize(static_cast<std::size_t>(l.w) * l.h);
        for (int y = 0; y < l.h; ++y)
            for (int x = 0; x < l.w; ++x)
            {
                // 2x2 box; an odd edge repeats its last texel.
                const int x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
                const int y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
                auto at = [&](int xi, int yi) { return static_cast<int>(src[static_cast<std::size_t>(yi) * w + xi]); };
                l.px[static_cast<std::size_t>(y) * l.w + x] =
                    static_cast<std::uint8_t>((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
            }
        e.levels.push_back(std::move(l));
        src = e.levels.back().px.data();
        w = e.levels.back().w; h = e.levels.back().h;
    }
    return e.levels;
}

} // namespace HE
