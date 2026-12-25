#include "Localization/Localization.h"
#include "ContentManager/ContentManager.h"
#include "Diagnostics/Logger.h"
#include "Renderer/UIFont.h"
#include <SDL3/SDL_locale.h>
#include <SDL3/SDL_stdinc.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

namespace HE::loc
{
namespace
{
    constexpr const char* kPrefix = "loc:";
    constexpr char        kUnit   = '\x1f';   // between the arguments of a live text; no text a person types holds one

    char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
    std::string lowered(std::string s) { for (char& c : s) c = lower(c); return s; }

    // "de_AT", "DE-at" → "de-AT"; "zh-hans" → "zh-Hans". The way everybody writes them.
    std::string canonical(const std::string& tag)
    {
        std::string out;
        std::size_t part = 0, from = 0;
        while (from <= tag.size())
        {
            std::size_t to = tag.find_first_of("-_", from);
            if (to == std::string::npos) to = tag.size();
            std::string p = lowered(tag.substr(from, to - from));
            if (part > 0 && p.size() == 2)      for (char& c : p) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
            else if (part > 0 && p.size() == 4 && p[0] >= 'a' && p[0] <= 'z') p[0] = static_cast<char>(p[0] - 32);
            if (part) out += '-';
            out += p;
            ++part; from = to + 1;
        }
        return out;
    }
    std::string baseOf(const std::string& tag) { return tag.substr(0, tag.find('-')); }

    struct State
    {
        std::vector<std::string> languages;
        std::unordered_map<std::string, std::vector<std::string>> rows;   // key → text per language, "" where none
        std::vector<std::string> wanted;
        int current = -1, base = -1;   // columns: the running language, and its base ("de" of "de-AT") when both exist
        std::unordered_set<std::string> missing;   // named in the log once
    };
    std::shared_mutex          g_mutex;
    std::atomic<std::uint32_t> g_revision{ 1 };
    State& state() { static State s; return s; }

    void decide(State& s)   // under the lock
    {
        s.current = s.languages.empty() ? -1 : 0;
        s.base    = -1;
        for (const std::string& w : s.wanted)
        {
            const std::string m = bestMatch(w, s.languages);
            if (m.empty()) continue;
            s.current = static_cast<int>(std::find(s.languages.begin(), s.languages.end(), m) - s.languages.begin());
            break;
        }
        if (s.current >= 0)
            if (const auto it = std::find(s.languages.begin(), s.languages.end(), baseOf(s.languages[s.current]));
                it != s.languages.end() && it - s.languages.begin() != s.current)
                s.base = static_cast<int>(it - s.languages.begin());
        g_revision.fetch_add(1);
    }

    // ── CSV ─────────────────────────────────────────────────────────────────
    std::vector<std::vector<std::string>> csvRows(const std::string& in, char sep, bool& closed)
    {
        std::vector<std::vector<std::string>> rows;
        std::vector<std::string> row;
        std::string cell;
        bool quoted = false, any = false;
        const auto endRow = [&]
        {
            row.push_back(std::move(cell)); cell.clear();
            if (any) rows.push_back(std::move(row));
            row.clear(); any = false;
        };
        for (std::size_t i = 0; i < in.size(); ++i)
        {
            const char c = in[i];
            if (quoted)
            {
                if (c != '"') cell += c;
                else if (i + 1 < in.size() && in[i + 1] == '"') { cell += '"'; ++i; }
                else quoted = false;
            }
            else if (c == '"' && cell.empty()) { quoted = true; any = true; }
            else if (c == sep) { row.push_back(std::move(cell)); cell.clear(); any = true; }
            else if (c == '\n') endRow();
            else if (c != '\r') { cell += c; any = true; }
        }
        closed = !quoted;
        if (any) endRow();
        return rows;
    }
    std::string trimmed(const std::string& s)
    {
        const std::size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }
    // The separator a table's first line uses.
    char separatorOf(const std::string& csv)
    {
        const std::string head = csv.substr(0, csv.find('\n'));
        return head.find('\t') != std::string::npos ? '\t'
             : std::count(head.begin(), head.end(), ';') > std::count(head.begin(), head.end(), ',') ? ';' : ',';
    }
    constexpr const char* kBom = "\xEF\xBB\xBF";
    // What a column of a table is called when it holds no language.
    bool isNoteColumn(const std::string& name) { return name.empty() || name == "comment" || name == "note" || name == "context"; }

    // ── Numbers ─────────────────────────────────────────────────────────────
    struct Separators { const char* decimal; const char* group; int minGrouping; };
    constexpr const char* kNbsp = "\xC2\xA0";
    Separators separatorsOf(const std::string& language)
    {
        const std::string l = canonical(language), b = baseOf(l);
        const auto is = [&](std::initializer_list<const char*> list) { return std::any_of(list.begin(), list.end(), [&](const char* x) { return b == x; }); };
        if (l == "de-CH" || l == "it-CH") return { ".", "\xE2\x80\x99", 1 };
        if (l == "de-AT") return { ",", kNbsp, 1 };
        if (l == "pt-PT") return { ",", kNbsp, 2 };
        if (l == "es-MX" || l == "es-US") return { ".", ",", 1 };
        if (b == "es") return { ",", ".", 2 };
        if (b == "pl") return { ",", kNbsp, 2 };
        if (is({ "de", "nl", "it", "pt", "da", "id", "tr", "hr", "sr", "bs", "sl", "ro", "el", "vi", "is", "ca" })) return { ",", ".", 1 };
        // French groups with a narrow no-break space; the engine's atlas has the wide one.
        if (is({ "fr", "ru", "uk", "be", "cs", "sk", "bg", "hu", "sv", "nb", "nn", "no", "fi", "lt", "lv", "et" })) return { ",", kNbsp, 1 };
        return { ".", ",", 1 };
    }

    // ── Plurals (CLDR 46, cardinal) ─────────────────────────────────────────
    // n: the value; i: its whole part; v: how many decimals are written; f: those decimals; t: without the zeros at the end.
    struct Operands { double n = 0; std::uint64_t i = 0, f = 0, t = 0; int v = 0; bool ok = false; };
    Operands operandsOf(std::string s)
    {
        Operands o;
        if (!s.empty() && (s[0] == '-' || s[0] == '+')) s.erase(0, 1);
        const std::size_t dot = s.find('.');
        const std::string whole = s.substr(0, dot), rest = dot == std::string::npos ? "" : s.substr(dot + 1);
        const auto digits = [](const std::string& d) { return !d.empty() && d.find_first_not_of("0123456789") == std::string::npos; };
        if (!digits(whole) || (dot != std::string::npos && !digits(rest)) || whole.size() > 18 || rest.size() > 9) return o;
        std::from_chars(whole.data(), whole.data() + whole.size(), o.i);
        if (!rest.empty()) std::from_chars(rest.data(), rest.data() + rest.size(), o.f);
        o.v = static_cast<int>(rest.size());
        o.t = o.f;
        while (o.t != 0 && o.t % 10 == 0) o.t /= 10;
        o.n  = static_cast<double>(o.i) + static_cast<double>(o.f) / std::pow(10.0, o.v);
        o.ok = true;
        return o;
    }
    // "-2.50" as a number. By hand: std::from_chars for floats is missing on macOS, strtod asks the process locale.
    bool valueOf(const std::string& s, double& out)
    {
        const Operands o = operandsOf(s);
        out = !s.empty() && s[0] == '-' ? -o.n : o.n;
        return o.ok;
    }
    bool in(std::uint64_t x, std::uint64_t a, std::uint64_t b) { return x >= a && x <= b; }

    // ── Patterns ────────────────────────────────────────────────────────────
    struct Broken {};
    struct Formatter
    {
        const Args&        args;
        const std::string& language;

        const std::string* arg(const std::string& name) const
        {
            for (const auto& [n, v] : args) if (n == name) return &v;
            return nullptr;
        }
        static void skipSpace(const std::string& p, std::size_t& i) { while (i < p.size() && (p[i] == ' ' || p[i] == '\n' || p[i] == '\t')) ++i; }
        static std::string word(const std::string& p, std::size_t& i)
        {
            skipSpace(p, i);
            const std::size_t from = i;
            while (i < p.size() && p[i] != ',' && p[i] != '{' && p[i] != '}' && p[i] != ' ' && p[i] != '\n' && p[i] != '\t') ++i;
            std::string w = p.substr(from, i - from);
            skipSpace(p, i);
            return w;
        }
        std::string written(const std::string& value) const   // what # stands for
        {
            double d = 0;
            if (!valueOf(value, d)) return value;
            const std::size_t dot = value.find('.');
            return number(d, dot == std::string::npos ? 0 : static_cast<int>(value.size() - dot - 1), language);
        }
        // Up to the end, or in a branch up to its closing brace. `out` null: only walk over it.
        void run(const std::string& p, std::size_t& i, bool branch, const std::string* hash, std::string* out) const
        {
            while (i < p.size())
            {
                const char c = p[i];
                if (c == '\'')
                {
                    if (i + 1 < p.size() && p[i + 1] == '\'') { if (out) *out += '\''; i += 2; continue; }
                    if (i + 1 < p.size() && (p[i + 1] == '{' || p[i + 1] == '}' || (hash && p[i + 1] == '#')))
                    {
                        for (++i; i < p.size() && p[i] != '\''; ++i) if (out) *out += p[i];
                        ++i; continue;
                    }
                    if (out) *out += c;   // an apostrophe in the middle of a word needs no care
                    ++i; continue;
                }
                if (c == '}') { if (branch) return; if (out) *out += c; ++i; continue; }
                if (c == '#' && hash) { if (out) *out += *hash; ++i; continue; }
                if (c == '{') { ++i; argument(p, i, out); continue; }
                if (out) *out += c;
                ++i;
            }
            if (branch) throw Broken{};
        }
        void argument(const std::string& p, std::size_t& i, std::string* out) const
        {
            const std::string  name  = word(p, i);
            const std::string* value = arg(name);
            if (name.empty() || i >= p.size()) throw Broken{};
            if (p[i] == '}') { ++i; if (out) *out += value ? *value : "{" + name + "}"; return; }
            if (p[i] != ',') throw Broken{};
            ++i;
            const std::string kind = word(p, i);
            if (kind == "number")
            {
                std::string style;
                if (i < p.size() && p[i] == ',') { ++i; style = word(p, i); }
                if (i >= p.size() || p[i] != '}') throw Broken{};
                ++i;
                if (!out) return;
                double d = 0;
                if (!value || !valueOf(*value, d)) { *out += value ? *value : "{" + name + "}"; return; }
                if (style == "integer")                      *out += number(d, 0, language);
                else if (!style.empty() && style[0] == '.')  *out += number(d, static_cast<int>(std::count(style.begin(), style.end(), '0')), language);
                else                                         *out += number(d, -1, language);
                return;
            }
            const bool plural = kind == "plural";
            if ((!plural && kind != "select") || i >= p.size() || p[i] != ',') throw Broken{};
            ++i;
            const std::string shown  = plural && value ? written(*value) : std::string();
            const std::string wanted = !value ? "other" : plural ? pluralCategory(*value, language) : *value;
            // Two walks: first which branch it is, then that one written out. "=0" beats the category.
            struct Branch { std::string name; std::size_t at; };
            std::vector<Branch> branches;
            for (;;)
            {
                const std::string b = word(p, i);
                if (i < p.size() && p[i] == '}' && b.empty()) { ++i; break; }
                if (b.empty() || i >= p.size() || p[i] != '{') throw Broken{};
                branches.push_back({ b, ++i });
                run(p, i, true, plural ? &shown : nullptr, nullptr);
                ++i;   // its closing brace
            }
            if (!out) return;
            const Branch* pick = nullptr;
            const auto find = [&](const std::string& n) { for (const Branch& b : branches) if (b.name == n) return &b; return static_cast<const Branch*>(nullptr); };
            if (plural && value) pick = find("=" + *value);
            if (!pick) pick = find(wanted);
            if (!pick) pick = find("other");
            if (!pick) throw Broken{};
            std::size_t at = pick->at;
            run(p, at, true, plural ? &shown : nullptr, out);
        }
    };
} // namespace

// ── Tables ──────────────────────────────────────────────────────────────────
std::optional<Table> tableFromCsv(const std::string& csvIn, std::string* error)
{
    const auto fail = [&](std::string why) { if (error) *error = std::move(why); return std::optional<Table>(); };
    const std::string csv = csvIn.rfind(kBom, 0) == 0 ? csvIn.substr(3) : csvIn;
    bool closed = true;
    const auto rows = csvRows(csv, separatorOf(csv), closed);
    if (!closed) return fail("a quoted cell is never closed");
    if (rows.empty() || lowered(trimmed(rows[0][0])) != "key") return fail("the first column has to be called \"key\"");

    Table t;
    std::vector<std::size_t> columns;
    for (std::size_t c = 1; c < rows[0].size(); ++c)
    {
        const std::string name = lowered(trimmed(rows[0][c]));
        if (isNoteColumn(name)) continue;
        const std::string tag = canonical(name);
        if (std::find(t.languages.begin(), t.languages.end(), tag) != t.languages.end()) return fail("the language \"" + tag + "\" has two columns");
        t.languages.push_back(tag);
        columns.push_back(c);
    }
    if (t.languages.empty()) return fail("there is no column with a language (\"en\", \"de\", ...)");
    std::unordered_set<std::string> seen;
    for (std::size_t r = 1; r < rows.size(); ++r)
    {
        const std::string key = trimmed(rows[r][0]);
        if (key.empty()) continue;   // an empty line, or one that only holds a comment
        if (!seen.insert(key).second) return fail("the key \"" + key + "\" is there twice");
        std::vector<std::string> texts;
        for (const std::size_t c : columns) texts.push_back(c < rows[r].size() ? textFromCell(rows[r][c]) : std::string());
        t.rows.emplace_back(key, std::move(texts));
    }
    return t;
}

std::string cellFromText(const std::string& text)
{
    std::string out;
    for (const char c : text) { if (c == '\n') out += "\\n"; else if (c != '\r') out += c; }
    return out;
}

std::string textFromCell(const std::string& cell)
{
    std::string s = cell;
    for (std::size_t at = 0; (at = s.find("\\n", at)) != std::string::npos; ++at) s.replace(at, 2, "\n");
    return s;
}

std::string tableToCsv(const Table& table, const std::string& existingIn)
{
    const bool        bom      = existingIn.empty() || existingIn.rfind(kBom, 0) == 0;   // Excel reads UTF-8 only with one
    const std::string existing = existingIn.rfind(kBom, 0) == 0 ? existingIn.substr(3) : existingIn;
    const char        sep      = separatorOf(existing);
    const char*       end      = existing.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    bool closed = true;
    std::vector<std::vector<std::string>> rows = csvRows(existing, sep, closed);
    if (!closed || rows.empty() || lowered(trimmed(rows[0][0])) != "key") rows = { { "key" } };

    // Which column holds which language; the ones the table lost go, the ones it gained stand behind.
    std::vector<int> languageOf;   // per column: index into table.languages, -1 = keep as it is, -2 = drop
    for (std::size_t c = 0; c < rows[0].size(); ++c)
    {
        const std::string name = lowered(trimmed(rows[0][c]));
        const auto at = std::find(table.languages.begin(), table.languages.end(), canonical(name));
        languageOf.push_back(c == 0 || isNoteColumn(name) ? -1 : at == table.languages.end() ? -2 : static_cast<int>(at - table.languages.begin()));
    }
    for (int l = 0; l < static_cast<int>(table.languages.size()); ++l)
        if (std::find(languageOf.begin(), languageOf.end(), l) == languageOf.end())
        {
            rows[0].resize(languageOf.size());
            rows[0].push_back(table.languages[static_cast<std::size_t>(l)]);
            languageOf.push_back(l);
        }

    std::unordered_map<std::string, std::size_t> rowOf;
    for (std::size_t r = 0; r < table.rows.size(); ++r) rowOf.emplace(table.rows[r].first, r);
    std::unordered_set<std::string> written;
    std::string out = bom ? kBom : "";
    auto line = [&](std::vector<std::string> cells, const std::vector<std::string>* texts)
    {
        cells.resize(languageOf.size());
        bool first = true;
        for (std::size_t c = 0; c < cells.size(); ++c)
        {
            if (languageOf[c] == -2) continue;
            if (texts && languageOf[c] >= 0 && textFromCell(cells[c]) != (*texts)[static_cast<std::size_t>(languageOf[c])])
                cells[c] = cellFromText((*texts)[static_cast<std::size_t>(languageOf[c])]);
            if (!first) out += sep;
            first = false;
            const std::string& s = cells[c];
            if (s.find_first_of("\"\r\n") == std::string::npos && s.find(sep) == std::string::npos) { out += s; continue; }
            out += '"';
            for (const char ch : s) { if (ch == '"') out += '"'; out += ch; }
            out += '"';
        }
        out += end;
    };
    line(rows[0], nullptr);
    for (std::size_t r = 1; r < rows.size(); ++r)
    {
        const std::string key = trimmed(rows[r][0]);
        if (key.empty()) { line(rows[r], nullptr); continue; }
        const auto it = rowOf.find(key);
        if (it != rowOf.end() && written.insert(key).second) line(rows[r], &table.rows[it->second].second);
    }
    for (const auto& [key, texts] : table.rows) if (written.insert(key).second) line({ key }, &texts);
    return out;
}

Table mergeTables(const Table& base, const Table& mine, const Table& theirs)
{
    const auto indexOf = [](const Table& t, const std::string& l) {
        const auto it = std::find(t.languages.begin(), t.languages.end(), l);
        return it == t.languages.end() ? -1 : static_cast<int>(it - t.languages.begin());
    };
    const auto rowsOf = [](const Table& t) {
        std::unordered_map<std::string, const std::vector<std::string>*> m;
        for (const auto& [key, texts] : t.rows) m.emplace(key, &texts);
        return m;
    };
    const auto cell = [](const std::vector<std::string>* row, int l) { return row && l >= 0 ? (*row)[static_cast<std::size_t>(l)] : std::string(); };

    Table out;
    for (const std::string& l : theirs.languages) if (indexOf(mine, l) >= 0 || indexOf(base, l) < 0) out.languages.push_back(l);
    for (const std::string& l : mine.languages)   if (indexOf(out, l) < 0 && indexOf(base, l) < 0) out.languages.push_back(l);
    const auto b = rowsOf(base), m = rowsOf(mine), t = rowsOf(theirs);
    const auto add = [&](const std::string& key)
    {
        const auto bi = b.find(key), mi = m.find(key), ti = t.find(key);
        const std::vector<std::string>* br = bi == b.end() ? nullptr : bi->second;
        const std::vector<std::string>* mr = mi == m.end() ? nullptr : mi->second;
        const std::vector<std::string>* tr = ti == t.end() ? nullptr : ti->second;
        std::vector<std::string> texts;
        for (const std::string& l : out.languages)
        {
            const std::string was = cell(br, indexOf(base, l)), now = cell(mr, indexOf(mine, l));
            texts.push_back(mr && (!tr || now != was) ? now : cell(tr, indexOf(theirs, l)));
        }
        out.rows.emplace_back(key, std::move(texts));
    };
    for (const auto& [key, texts] : theirs.rows) if (m.count(key) || !b.count(key)) add(key);           // unless I took it out
    for (const auto& [key, texts] : mine.rows)   if (!t.count(key) && !b.count(key)) add(key);           // mine alone; theirs took out the rest
    return out;
}

std::string tableToJson(const Table& table)
{
    nlohmann::json j = { { "languages", table.languages }, { "rows", nlohmann::json::array() } };
    for (const auto& [key, texts] : table.rows)
    {
        nlohmann::json row = nlohmann::json::array({ key });
        for (const std::string& s : texts) row.push_back(s);
        j["rows"].push_back(std::move(row));
    }
    // A cell may hold bytes that are no UTF-8 (a file saved in an old code page): replaced, not thrown.
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::optional<Table> tableFromJson(const std::string& json)
{
    const nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    if (!j.is_object() || !j.contains("languages") || !j["languages"].is_array() || !j.contains("rows") || !j["rows"].is_array()) return std::nullopt;
    Table t;
    for (const auto& l : j["languages"]) if (l.is_string()) t.languages.push_back(canonical(l.get<std::string>()));
    for (const auto& r : j["rows"])
    {
        if (!r.is_array() || r.empty() || !r[0].is_string()) continue;
        std::vector<std::string> texts(t.languages.size());
        for (std::size_t i = 0; i < texts.size() && i + 1 < r.size(); ++i) if (r[i + 1].is_string()) texts[i] = r[i + 1].get<std::string>();
        t.rows.emplace_back(r[0].get<std::string>(), std::move(texts));
    }
    return t;
}

void setTables(const std::vector<Table>& tables)
{
    std::unique_lock lock(g_mutex);
    State& s = state();
    s.languages.clear(); s.rows.clear(); s.missing.clear();
    for (const Table& t : tables)
        for (const std::string& l : t.languages)
            if (std::find(s.languages.begin(), s.languages.end(), l) == s.languages.end()) s.languages.push_back(l);
    for (const Table& t : tables)
    {
        std::vector<std::size_t> column;
        for (const std::string& l : t.languages) column.push_back(static_cast<std::size_t>(std::find(s.languages.begin(), s.languages.end(), l) - s.languages.begin()));
        for (const auto& [key, texts] : t.rows)
        {
            auto [it, fresh] = s.rows.try_emplace(key);
            if (!fresh) HE_LOG_WARN(Core, "Localization: the key \"%s\" is in two string tables — the later one counts", key.c_str());
            it->second.assign(s.languages.size(), std::string());
            for (std::size_t i = 0; i < column.size() && i < texts.size(); ++i) it->second[column[i]] = texts[i];
        }
    }
    decide(s);
}

std::size_t refreshFromContent(::ContentManager& content)
{
    std::vector<std::pair<std::string, Table>> found;
    for (const HE::UUID id : content.discoverAssets(HE::AssetType::StringTable))
        if (const StringTableAsset* a = content.getStringTable(id))
        {
            if (auto t = tableFromJson(a->json)) found.emplace_back(a->path, std::move(*t));
            else if (!a->json.empty())   // a table just made in the editor is empty
                HE_LOG_WARN(Core, "Localization: \"%s\" holds no readable string table", a->path.c_str());
        }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });   // the first names the source language
    std::vector<Table> tables;
    for (auto& f : found) tables.push_back(std::move(f.second));
    setTables(tables);

    std::vector<std::pair<std::string, UIFallbackFont>> fonts;
    for (const HE::UUID id : content.discoverAssets(HE::AssetType::Font))
        if (const FontAsset* a = content.getFont(id))
            if (std::string language = languageOfName(a->path); !language.empty())
                fonts.push_back({ a->path, { id.hi ^ id.lo, std::move(language), [&content, id]
                {
                    const FontAsset* f = content.getFont(id);
                    return f ? f->fontData : std::vector<std::uint8_t>{};
                } } });
    std::sort(fonts.begin(), fonts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<UIFallbackFont> fallbacks;
    for (auto& f : fonts) fallbacks.push_back(std::move(f.second));
    uiSetFallbackFonts(std::move(fallbacks));
    return tables.size();
}

// ── Languages ───────────────────────────────────────────────────────────────
std::vector<std::string> languages() { std::shared_lock lock(g_mutex); return state().languages; }

std::string bestMatch(const std::string& wantedIn, const std::vector<std::string>& available)
{
    const std::string wanted = canonical(wantedIn), base = baseOf(wanted);
    if (wanted.empty()) return {};
    for (const std::string& a : available) if (canonical(a) == wanted) return a;
    for (const std::string& a : available) if (canonical(a) == base) return a;
    // Chinese in the other script is not a sibling anybody could read.
    if (base == "zh") return {};
    for (const std::string& a : available) if (baseOf(canonical(a)) == base) return a;
    return {};
}

std::vector<std::string> systemLanguages()
{
    std::vector<std::string> out;
    int n = 0;
    if (SDL_Locale** l = SDL_GetPreferredLocales(&n))
    {
        for (int i = 0; i < n; ++i)
            if (l[i] && l[i]->language) out.push_back(canonical(l[i]->country ? std::string(l[i]->language) + "-" + l[i]->country : l[i]->language));
        SDL_free(l);
    }
    return out;
}

void chooseLanguage(const std::vector<std::string>& wanted)
{
    std::unique_lock lock(g_mutex);
    State& s = state();
    s.wanted = wanted;
    decide(s);
}

std::string language() { std::shared_lock lock(g_mutex); const State& s = state(); return s.current < 0 ? std::string() : s.languages[s.current]; }

std::string nativeName(const std::string& languageIn)
{
    static const std::unordered_map<std::string, const char*> names = {
        { "de", "Deutsch" }, { "en", "English" }, { "fr", "Français" }, { "es", "Español" }, { "it", "Italiano" }, { "pt", "Português" }, { "pt-BR", "Português (Brasil)" },
        { "nl", "Nederlands" }, { "pl", "Polski" }, { "cs", "Čeština" }, { "sk", "Slovenčina" }, { "sl", "Slovenščina" }, { "hr", "Hrvatski" }, { "sr", "Српски" }, { "hu", "Magyar" },
        { "ro", "Română" }, { "bg", "Български" }, { "ru", "Русский" }, { "uk", "Українська" }, { "el", "Ελληνικά" }, { "tr", "Türkçe" }, { "sv", "Svenska" }, { "da", "Dansk" },
        { "nb", "Norsk bokmål" }, { "nn", "Norsk nynorsk" }, { "no", "Norsk" }, { "fi", "Suomi" }, { "et", "Eesti" }, { "lt", "Lietuvių" }, { "lv", "Latviešu" }, { "is", "Íslenska" },
        { "ca", "Català" }, { "vi", "Tiếng Việt" }, { "id", "Bahasa Indonesia" }, { "ja", "日本語" }, { "ko", "한국어" }, { "zh", "中文" }, { "zh-Hans", "简体中文" }, { "zh-Hant", "繁體中文" },
        { "th", "ไทย" }, { "ar", "العربية" }, { "he", "עברית" }, { "hi", "हिन्दी" }, { "fa", "فارسی" }, { "ur", "اردو" } };
    const std::string l = canonical(languageIn);
    if (const auto it = names.find(l); it != names.end()) return it->second;
    if (const auto it = names.find(baseOf(l)); it != names.end()) return std::string(it->second) + " (" + l.substr(baseOf(l).size() + 1) + ")";
    return languageIn;
}

std::string languageOfName(const std::string& path)
{
    std::string stem = path.substr(path.find_last_of("/\\") + 1);
    if (stem.size() > 7 && stem.compare(stem.size() - 7, 7, ".hasset") == 0) stem.resize(stem.size() - 7);
    const std::size_t dot = stem.find_last_of('.');
    if (dot == std::string::npos || dot == 0) return {};
    const std::string tag = stem.substr(dot + 1);
    // "Rock.big" is a name, not a language: it has to be one known here or one the tables carry.
    const std::vector<std::string> ours = languages();
    if (std::find(ours.begin(), ours.end(), tag) != ours.end()) return tag;
    const std::string base = tag.substr(0, tag.find('-'));
    return nativeName(base) != base ? tag : std::string();
}

std::uint32_t revision() { return g_revision.load(); }

// ── Texts ───────────────────────────────────────────────────────────────────
bool hasKey(const std::string& key) { std::shared_lock lock(g_mutex); return state().rows.count(key) != 0; }

std::string text(const std::string& key, const Args& args)
{
    std::string pattern, lang;
    {
        std::shared_lock lock(g_mutex);
        const State& s = state();
        if (const auto it = s.rows.find(key); it != s.rows.end() && s.current >= 0)
        {
            // The language, its base, then the source language: a missing translation shows something readable.
            for (const int c : { s.current, s.base, 0 })
                if (c >= 0 && !it->second[c].empty()) { pattern = it->second[c]; lang = s.languages[c]; break; }
        }
    }
    if (lang.empty())
    {
        std::unique_lock lock(g_mutex);
        if (State& s = state(); !s.rows.empty() && s.missing.size() < 200 && s.missing.insert(key).second)
            HE_LOG_WARN(Core, "Localization: no string table has a text for the key \"%s\"", key.c_str());
        return key;
    }
    return loc::format(pattern, args, lang);   // qualified: std::format would answer too
}

std::vector<std::string> shownTexts()
{
    std::vector<std::string> out;
    for (const std::string& l : languages()) out.push_back(nativeName(l));
    std::shared_lock lock(g_mutex);
    const State& s = state();
    if (s.current < 0) return out;
    for (const auto& [key, texts] : s.rows)
        for (const int c : { s.current, s.base, 0 })
            if (c >= 0 && !texts[c].empty()) { out.push_back(texts[c]); break; }
    return out;
}

std::string live(const std::string& key, const Args& args)
{
    std::string out = kPrefix + key;
    for (const auto& [name, value] : args)
    {
        out += kUnit; out += name; out += '=';
        for (const char c : value) if (c != kUnit) out += c;
    }
    return out;
}

const std::string& resolve(const std::string& shown, std::string& scratch)
{
    if (shown.compare(0, 4, kPrefix) != 0) return shown;
    Args args;
    std::size_t end = shown.find(kUnit);
    const std::string key = shown.substr(4, end == std::string::npos ? std::string::npos : end - 4);
    while (end != std::string::npos)
    {
        const std::size_t from = end + 1;
        end = shown.find(kUnit, from);
        const std::string one = shown.substr(from, end == std::string::npos ? std::string::npos : end - from);
        if (const std::size_t eq = one.find('='); eq != std::string::npos) args.emplace_back(one.substr(0, eq), one.substr(eq + 1));
    }
    scratch = text(key, args);
    return scratch;
}

std::string format(const std::string& pattern, const Args& args, const std::string& language)
{
    if (pattern.find_first_of("{'") == std::string::npos) return pattern;
    try
    {
        std::string out;
        std::size_t i = 0;
        Formatter{ args, language }.run(pattern, i, false, nullptr, &out);
        return out;
    }
    catch (const Broken&) { return pattern; }
}

// ── Numbers and plurals ─────────────────────────────────────────────────────
std::string number(double value, int decimals, const std::string& language)
{
    if (!std::isfinite(value)) return value != value ? "NaN" : value < 0 ? "-∞" : "∞";
    std::array<char, 400> buf;
    std::snprintf(buf.data(), buf.size(), "%.*f", decimals < 0 ? 6 : std::min(decimals, 20), value);
    std::string s(buf.data());
    std::replace(s.begin(), s.end(), ',', '.');   // should something have set a process locale after all
    if (decimals < 0 && s.find('.') != std::string::npos)
    {
        s.erase(s.find_last_not_of('0') + 1);
        if (s.back() == '.') s.pop_back();
    }
    const bool negative = s[0] == '-' && s.find_first_of("123456789") != std::string::npos;   // -0.001 to two places is 0.00
    if (s[0] == '-') s.erase(0, 1);
    const std::size_t dot = s.find('.');
    const std::string whole = s.substr(0, dot);
    const Separators  sep   = separatorsOf(language);
    std::string out = negative ? "-" : "";
    const bool grouped = static_cast<int>(whole.size()) >= 3 + sep.minGrouping;
    for (std::size_t i = 0; i < whole.size(); ++i)
    {
        if (grouped && i != 0 && (whole.size() - i) % 3 == 0) out += sep.group;
        out += whole[i];
    }
    if (dot != std::string::npos) { out += sep.decimal; out += s.substr(dot + 1); }
    return out;
}

const char* pluralCategory(const std::string& writtenNumber, const std::string& languageIn)
{
    const Operands o = operandsOf(writtenNumber);
    if (!o.ok) return "other";
    const std::string l = canonical(languageIn), b = baseOf(l);
    const auto is = [&](std::initializer_list<const char*> list) { return std::any_of(list.begin(), list.end(), [&](const char* x) { return b == x; }); };
    const bool whole = o.v == 0;
    const std::uint64_t i10 = o.i % 10, i100 = o.i % 100, f10 = o.f % 10, f100 = o.f % 100;

    if (is({ "ja", "ko", "zh", "th", "vi", "id", "ms" })) return "other";
    if (is({ "fr", "pt", "hi" }) && l != "pt-PT")
        return (b == "hi" ? o.i == 0 || o.n == 1 : o.i <= 1) ? "one" : "other";
    if (is({ "es", "hu", "tr", "bg", "el", "nb", "nn", "no" })) return o.n == 1 ? "one" : "other";
    if (b == "da") return o.n == 1 || (o.t != 0 && o.i <= 1) ? "one" : "other";
    if (b == "is") return (o.t == 0 && i10 == 1 && i100 != 11) || (o.t % 10 == 1 && o.t % 100 != 11) ? "one" : "other";
    if (b == "pl")
        return o.i == 1 && whole ? "one" : !whole ? "other" : in(i10, 2, 4) && !in(i100, 12, 14) ? "few" : "many";
    if (is({ "ru", "uk", "be" }))
        return !whole ? "other" : i10 == 1 && i100 != 11 ? "one" : in(i10, 2, 4) && !in(i100, 12, 14) ? "few" : "many";
    if (is({ "cs", "sk" })) return !whole ? "many" : o.i == 1 ? "one" : in(o.i, 2, 4) ? "few" : "other";
    if (b == "ro")
        return o.i == 1 && whole ? "one" : !whole || o.i == 0 || in(i100, 1, 19) ? "few" : "other";
    if (is({ "hr", "sr", "bs" }))
        return (whole && i10 == 1 && i100 != 11) || (!whole && f10 == 1 && f100 != 11) ? "one"
             : (whole && in(i10, 2, 4) && !in(i100, 12, 14)) || (!whole && in(f10, 2, 4) && !in(f100, 12, 14)) ? "few" : "other";
    if (b == "sl") return !whole ? "few" : i100 == 1 ? "one" : i100 == 2 ? "two" : in(i100, 3, 4) ? "few" : "other";
    if (b == "lt")
        return o.f != 0 ? "many" : i10 == 1 && !in(i100, 11, 19) ? "one" : in(i10, 2, 9) && !in(i100, 11, 19) ? "few" : "other";
    if (b == "lv")
    {
        if ((o.t == 0 && (i10 == 0 || in(i100, 11, 19))) || (o.v == 2 && in(f100, 11, 19))) return "zero";
        return (o.t == 0 && i10 == 1 && i100 != 11) || (o.v == 2 && f10 == 1 && f100 != 11) || (o.v != 2 && f10 == 1) ? "one" : "other";
    }
    if (b == "ar")
    {
        if (o.t != 0) return "other";
        return o.i == 0 ? "zero" : o.i == 1 ? "one" : o.i == 2 ? "two" : in(i100, 3, 10) ? "few" : in(i100, 11, 99) ? "many" : "other";
    }
    if (b == "he") return (o.i == 1 && whole) || (o.i == 0 && !whole) ? "one" : o.i == 2 && whole ? "two" : "other";
    return o.i == 1 && whole ? "one" : "other";   // en, de, nl, sv, fi, et, it, ca, pt-PT and most others
}

} // namespace HE::loc
