#include <Renderer/UITextShaping.h>
#include <Renderer/UIFont.h>   // uiUtf8Decode
#include <algorithm>

namespace HE {
namespace
{
    bool in(std::uint32_t c, std::uint32_t a, std::uint32_t b) { return c >= a && c <= b; }

    // Marks that sit on the letter before them.
    bool isMark(std::uint32_t c)
    {
        return in(c, 0x0300, 0x036F) || in(c, 0x0591, 0x05BD) || c == 0x05BF || c == 0x05C1 || c == 0x05C2 ||
               c == 0x05C4 || c == 0x05C5 || c == 0x05C7 || in(c, 0x0610, 0x061A) || in(c, 0x064B, 0x065F) ||
               c == 0x0670 || in(c, 0x06D6, 0x06DC) || in(c, 0x06DF, 0x06E4) || c == 0x06E7 || c == 0x06E8 ||
               in(c, 0x06EA, 0x06ED) || in(c, 0x08D3, 0x08FF) || c == 0x0E31 || in(c, 0x0E34, 0x0E3A) ||
               in(c, 0x0E47, 0x0E4E) || in(c, 0x20D0, 0x20FF) || c == 0x3099 || c == 0x309A || in(c, 0xFE00, 0xFE0F);
    }
    bool isRtlMark(std::uint32_t c) { return in(c, 0x0590, 0x08FF) && isMark(c); }
    bool isHebrew(std::uint32_t c) { return in(c, 0x0590, 0x05FF) || in(c, 0x07C0, 0x085F) || in(c, 0xFB1D, 0xFB4F) || c == 0x200F; }
    bool isArabic(std::uint32_t c)
    { return in(c, 0x0600, 0x07BF) || in(c, 0x08A0, 0x08FF) || in(c, 0xFB50, 0xFDFF) || in(c, 0xFE70, 0xFEFE) || c == 0x061C; }

    // ── Arabic joining ───────────────────────────────────────────────────────
    // The isolated form of each letter and how many forms follow it: 4 = joins both ways (isolated, final,
    // initial, medial), 2 = joins only the letter before it (isolated, final), 1 = joins nothing.
    struct Letter { std::uint16_t cp, isolated; std::uint8_t forms; };
    constexpr Letter kLetters[] = {
        { 0x0621, 0xFE80, 1 }, { 0x0622, 0xFE81, 2 }, { 0x0623, 0xFE83, 2 }, { 0x0624, 0xFE85, 2 }, { 0x0625, 0xFE87, 2 },
        { 0x0626, 0xFE89, 4 }, { 0x0627, 0xFE8D, 2 }, { 0x0628, 0xFE8F, 4 }, { 0x0629, 0xFE93, 2 }, { 0x062A, 0xFE95, 4 },
        { 0x062B, 0xFE99, 4 }, { 0x062C, 0xFE9D, 4 }, { 0x062D, 0xFEA1, 4 }, { 0x062E, 0xFEA5, 4 }, { 0x062F, 0xFEA9, 2 },
        { 0x0630, 0xFEAB, 2 }, { 0x0631, 0xFEAD, 2 }, { 0x0632, 0xFEAF, 2 }, { 0x0633, 0xFEB1, 4 }, { 0x0634, 0xFEB5, 4 },
        { 0x0635, 0xFEB9, 4 }, { 0x0636, 0xFEBD, 4 }, { 0x0637, 0xFEC1, 4 }, { 0x0638, 0xFEC5, 4 }, { 0x0639, 0xFEC9, 4 },
        { 0x063A, 0xFECD, 4 }, { 0x0641, 0xFED1, 4 }, { 0x0642, 0xFED5, 4 }, { 0x0643, 0xFED9, 4 }, { 0x0644, 0xFEDD, 4 },
        { 0x0645, 0xFEE1, 4 }, { 0x0646, 0xFEE5, 4 }, { 0x0647, 0xFEE9, 4 }, { 0x0648, 0xFEED, 2 }, { 0x0649, 0xFEEF, 2 },
        { 0x064A, 0xFEF1, 4 },
        // Persian and Urdu
        { 0x0679, 0xFB66, 4 }, { 0x067E, 0xFB56, 4 }, { 0x0686, 0xFB7A, 4 }, { 0x0688, 0xFB88, 2 }, { 0x0691, 0xFB8C, 2 },
        { 0x0698, 0xFB8A, 2 }, { 0x06A9, 0xFB8E, 4 }, { 0x06AF, 0xFB92, 4 }, { 0x06BA, 0xFB9E, 2 }, { 0x06BE, 0xFBAA, 4 },
        { 0x06C0, 0xFBA4, 2 }, { 0x06C1, 0xFBA6, 4 }, { 0x06CC, 0xFBFC, 4 }, { 0x06D2, 0xFBAE, 2 }, { 0x06D3, 0xFBB0, 2 },
    };
    const Letter* letterOf(std::uint32_t c)
    {
        for (const Letter& l : kLetters) if (l.cp == c) return &l;
        return nullptr;
    }
    // Tatweel (the stretching stroke) and the zero-width joiner join like a letter and have one form.
    bool joinsNext(std::uint32_t c) { if (c == 0x0640 || c == 0x200D) return true; const Letter* l = letterOf(c); return l && l->forms == 4; }
    bool joinsPrev(std::uint32_t c) { if (c == 0x0640 || c == 0x200D) return true; const Letter* l = letterOf(c); return l && l->forms >= 2; }

    // ── Directions ───────────────────────────────────────────────────────────
    enum class Dir : std::uint8_t { L, R, AL, EN, AN, ES, ET, CS, NSM, WS, ON };

    Dir dirOf(std::uint32_t c)
    {
        if (c < 0x80)
        {
            if (in(c, '0', '9')) return Dir::EN;
            if (c == '+' || c == '-') return Dir::ES;
            if (c == '#' || c == '$' || c == '%') return Dir::ET;
            if (c == ',' || c == '.' || c == '/' || c == ':') return Dir::CS;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') return Dir::WS;
            return (in(c | 0x20, 'a', 'z')) ? Dir::L : Dir::ON;
        }
        if (isMark(c)) return Dir::NSM;
        if (in(c, 0x0660, 0x0669) || c == 0x066B || c == 0x066C) return Dir::AN;
        if (in(c, 0x06F0, 0x06F9)) return Dir::EN;
        if (c == 0x066A || in(c, 0x00A2, 0x00A5) || c == 0x00B0 || c == 0x00B1 || in(c, 0x2030, 0x2034) || in(c, 0x20A0, 0x20CF)) return Dir::ET;
        if (c == 0x060C || c == 0x00A0 || c == 0x202F || c == 0x2044) return Dir::CS;
        if (isHebrew(c)) return Dir::R;
        if (isArabic(c)) return Dir::AL;
        if (in(c, 0x2000, 0x200A) || c == 0x2028 || c == 0x3000) return Dir::WS;
        if (c == 0x200E) return Dir::L;
        if (c == 0x00A1 || c == 0x00A6 || in(c, 0x00A7, 0x00A9) || in(c, 0x00AB, 0x00AF) || c == 0x00B4 || in(c, 0x00B6, 0x00B8) ||
            in(c, 0x00BB, 0x00BF) || c == 0x00D7 || c == 0x00F7 || in(c, 0x200B, 0x205E) || in(c, 0x2190, 0x2BFF) ||
            in(c, 0x3001, 0x3004) || in(c, 0x3008, 0x3020)) return Dir::ON;
        return Dir::L;
    }

    std::uint32_t mirrored(std::uint32_t c)
    {
        switch (c)
        {
        case '(': return ')'; case ')': return '(';
        case '[': return ']'; case ']': return '[';
        case '{': return '}'; case '}': return '{';
        case '<': return '>'; case '>': return '<';
        case 0x00AB: return 0x00BB; case 0x00BB: return 0x00AB;
        case 0x2039: return 0x203A; case 0x203A: return 0x2039;
        case 0x2264: return 0x2265; case 0x2265: return 0x2264;
        default: return c;
        }
    }

    // ── Breaks ───────────────────────────────────────────────────────────────
    bool isCjk(std::uint32_t c)
    { return in(c, 0x2E80, 0x9FFF) || in(c, 0xF900, 0xFAFF) || in(c, 0xFE30, 0xFE4F) || in(c, 0xFF00, 0xFFEF) || in(c, 0x20000, 0x3FFFF); }

    bool mayNotStart(std::uint32_t c)
    {
        if (c < 0x80) return c == ')' || c == ']' || c == '}' || c == ',' || c == '.' || c == '!' || c == '?' || c == ':' || c == ';' || c == '%' || c == ' ';
        static const std::uint32_t k[] = { 0x2019, 0x201D, 0x2026, 0x3001, 0x3002, 0x3005, 0x3009, 0x300B, 0x300D, 0x300F, 0x3011, 0x3015,
            0x3017, 0x301C, 0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085, 0x3087, 0x308E, 0x30A1, 0x30A3, 0x30A5, 0x30A7,
            0x30A9, 0x30C3, 0x30E3, 0x30E5, 0x30E7, 0x30EE, 0x30F5, 0x30F6, 0x30FB, 0x30FC, 0xFF01, 0xFF05, 0xFF09, 0xFF0C, 0xFF0E, 0xFF1A,
            0xFF1B, 0xFF1F, 0xFF3D, 0xFF5D, 0xFF5E, 0xFF61, 0xFF63, 0xFF64 };
        return isMark(c) || std::binary_search(std::begin(k), std::end(k), c);
    }
    bool mayNotEnd(std::uint32_t c)
    {
        return c == '(' || c == '[' || c == '{' || c == 0x2018 || c == 0x201C || c == 0x3008 || c == 0x300A || c == 0x300C || c == 0x300E ||
               c == 0x3010 || c == 0x3014 || c == 0x3016 || c == 0xFF08 || c == 0xFF3B || c == 0xFF5B || c == 0xFF62;
    }
}

bool uiHasRtl(const std::string& s)
{
    for (std::size_t i = 0; i < s.size(); )
    {
        if (static_cast<unsigned char>(s[i]) < 0xD6) { ++i; continue; }   // Latin, Greek, Cyrillic: below U+0590
        const std::uint32_t c = uiUtf8Decode(s, i);
        if (isHebrew(c) || isArabic(c)) return true;
    }
    return false;
}

bool uiReadsRtl(const std::string& s)
{
    for (std::size_t i = 0; i < s.size(); )
    {
        const Dir d = dirOf(uiUtf8Decode(s, i));
        if (d == Dir::L) return false;
        if (d == Dir::R || d == Dir::AL) return true;
    }
    return false;
}

std::vector<UIShapedChar> uiShapeText(const std::string& s)
{
    std::vector<UIShapedChar> out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); )
    {
        UIShapedChar c;
        c.byte = i;
        c.cp   = uiUtf8Decode(s, i);
        c.mark = isRtlMark(c.cp);
        out.push_back(c);
    }
    // The neighbours are the letters as written, so the forms go in only after every one was read.
    std::vector<std::uint32_t> raw(out.size());
    for (std::size_t i = 0; i < out.size(); ++i) raw[i] = out[i].cp;
    auto neighbour = [&](std::size_t i, int step) -> std::size_t {
        for (std::size_t k = i + step; k < raw.size(); k += step) if (!out[k].mark) return k;   // before 0 wraps past the end
        return raw.size();
    };
    for (std::size_t i = 0; i < out.size(); ++i)
    {
        if (raw[i] == 0x200C || raw[i] == 0x200D) { out[i].cp = 0; continue; }
        const Letter* l = letterOf(raw[i]);
        if (!l || out[i].cp == 0) continue;
        const std::size_t p = neighbour(i, -1), n = neighbour(i, 1);
        const bool prev = p < raw.size() && l->forms >= 2 && joinsNext(raw[p]);
        // Lam before an alef is one glyph; the alef's place stays, empty.
        if (raw[i] == 0x0644 && n < raw.size())
        {
            const std::uint32_t lig = raw[n] == 0x0622 ? 0xFEF5u : raw[n] == 0x0623 ? 0xFEF7u : raw[n] == 0x0625 ? 0xFEF9u : raw[n] == 0x0627 ? 0xFEFBu : 0u;
            if (lig) { out[i].cp = lig + (prev ? 1 : 0); out[n].cp = 0; continue; }
        }
        const bool next = n < raw.size() && l->forms == 4 && joinsPrev(raw[n]);
        out[i].cp = l->isolated + (prev && next ? 3u : next ? 2u : prev ? 1u : 0u);
    }
    return out;
}

std::vector<UIShapedChar> uiVisualOrder(std::vector<UIShapedChar> line, bool rtl)
{
    const std::size_t n = line.size();
    const std::uint8_t base = rtl ? 1 : 0;
    const Dir edge = rtl ? Dir::R : Dir::L;
    std::vector<Dir> d(n);
    for (std::size_t i = 0; i < n; ++i)
        d[i] = line[i].cp ? dirOf(line[i].cp) : Dir::NSM;       // an empty place goes with what stands before it
    std::vector<Dir> own = d;

    // Weak types (W1 to W7), in one pass each because every rule reads what the one before it left.
    Dir prev = edge;
    for (Dir& x : d) { if (x == Dir::NSM) x = prev; prev = x; }
    Dir strong = edge;
    for (Dir& x : d)
    {
        if (x == Dir::L || x == Dir::R || x == Dir::AL) strong = x;
        else if (x == Dir::EN && strong == Dir::AL) x = Dir::AN;
    }
    for (Dir& x : d) if (x == Dir::AL) x = Dir::R;
    for (std::size_t i = 1; i + 1 < n; ++i)
        if (d[i - 1] == d[i + 1] && ((d[i] == Dir::ES && d[i - 1] == Dir::EN) ||
                                     (d[i] == Dir::CS && (d[i - 1] == Dir::EN || d[i - 1] == Dir::AN)))) d[i] = d[i - 1];
    for (std::size_t i = 0; i < n; )
    {
        if (d[i] != Dir::ET) { ++i; continue; }
        std::size_t e = i;
        while (e < n && d[e] == Dir::ET) ++e;
        const bool byNumber = (i > 0 && d[i - 1] == Dir::EN) || (e < n && d[e] == Dir::EN);
        for (; i < e; ++i) if (byNumber) d[i] = Dir::EN;
    }
    for (Dir& x : d) if (x == Dir::ES || x == Dir::ET || x == Dir::CS) x = Dir::ON;
    strong = edge;
    for (Dir& x : d)
    {
        if (x == Dir::L || x == Dir::R) strong = x;
        else if (x == Dir::EN && strong == Dir::L) x = Dir::L;
    }
    // Neutrals (N1, N2): between two of a kind they are of that kind (numbers count as R), else the line's.
    auto side = [](Dir x) { return x == Dir::L ? Dir::L : Dir::R; };
    for (std::size_t i = 0; i < n; )
    {
        if (d[i] != Dir::ON && d[i] != Dir::WS) { ++i; continue; }
        std::size_t e = i;
        while (e < n && (d[e] == Dir::ON || d[e] == Dir::WS)) ++e;
        const Dir a = i > 0 ? side(d[i - 1]) : edge, b = e < n ? side(d[e]) : edge;
        for (; i < e; ++i) d[i] = a == b ? a : edge;
    }
    // Levels (I1, I2), and the spaces at the line's end back to the line's own (L1).
    for (std::size_t i = 0; i < n; ++i)
        line[i].level = static_cast<std::uint8_t>(base == 0 ? (d[i] == Dir::L ? 0 : d[i] == Dir::R ? 1 : 2) : (d[i] == Dir::R ? 1 : 2));
    for (std::size_t i = n; i-- > 0 && (own[i] == Dir::WS || own[i] == Dir::NSM); )
    {
        if (own[i] == Dir::NSM && line[i].cp) break;   // a real mark ends the run, it belongs to a letter
        line[i].level = base;
    }

    for (UIShapedChar& c : line) if (c.level & 1) c.cp = mirrored(c.cp);
    for (int level = 2; level >= 1; --level)
        for (std::size_t i = 0; i < n; )
        {
            if (line[i].level < level) { ++i; continue; }
            std::size_t e = i;
            while (e < n && line[e].level >= level) ++e;
            std::reverse(line.begin() + static_cast<std::ptrdiff_t>(i), line.begin() + static_cast<std::ptrdiff_t>(e));
            i = e;
        }
    // Reversed, a mark now stands before its letter: put it behind it again (L3).
    for (std::size_t i = 0; i < n; )
    {
        if (!line[i].mark || !(line[i].level & 1)) { ++i; continue; }
        std::size_t e = i;
        while (e < n && line[e].mark) ++e;
        if (e < n) std::reverse(line.begin() + static_cast<std::ptrdiff_t>(i), line.begin() + static_cast<std::ptrdiff_t>(e) + 1);
        i = e + 1;
    }
    return line;
}

bool uiMayBreakAfter(const std::string& s, std::size_t i)
{
    if (i >= s.size()) return false;
    std::size_t n = i;
    const std::uint32_t a = uiUtf8Decode(s, n);
    if (n >= s.size() || (a < 0x2E80 && static_cast<unsigned char>(s[n]) < 0xE2)) return false;   // Latin beside Latin
    const std::uint32_t b = uiUtf8Decode(s, n);
    return (isCjk(a) || isCjk(b)) && a != ' ' && !mayNotStart(b) && !mayNotEnd(a);
}

std::size_t uiNextCluster(const std::string& s, std::size_t i)
{
    i = uiUtf8Next(s, i);
    while (i < s.size() && static_cast<unsigned char>(s[i]) >= 0xCC)
    {
        std::size_t n = i;
        if (!isMark(uiUtf8Decode(s, n))) break;
        i = n;
    }
    return i;
}

} // namespace HE
