#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <Types/Defines.h>

// The text of a game in more than one language (docs/localization-2026-12-25.md).
//
// A string table (AssetType::StringTable, imported from a .csv) holds every text under a KEY, once per
// language. The game shows keys, never texts, and asks here for the text in the language that runs now.
//
// Two ways to a text:
//   text(key, args)       the finished text, as it is this moment;
//   "loc:key"             written wherever a text is shown (an entity's UI Text, a widget's label, a
//                         tooltip). It is turned into the text where it is measured and drawn, so it
//                         follows a change of language by itself. live() writes one with arguments.
//
// The process locale stays untouched (EngineApi.cpp, toUpperCp says why): plural rules and number
// separators come from tables in Localization.cpp.
class ContentManager;

namespace HE::loc
{

// {name} in a pattern stands for the value of the argument of that name.
using Args = std::vector<std::pair<std::string, std::string>>;

// ── Tables ──────────────────────────────────────────────────────────────────
struct Table
{
    std::vector<std::string> languages;                                   // "de", "en", "pt-BR"
    std::vector<std::pair<std::string, std::vector<std::string>>> rows;   // key, one text per language
};
// First row: "key", then one language per column. Columns called "comment", "note" or "context" are for
// the translator and are left out. Separator , ; or tab, quotes as spreadsheets write them, UTF-8 with
// or without BOM; \n in a cell is a line break. Nothing when the file is not such a table; `error` says why.
HE_API std::optional<Table> tableFromCsv(const std::string& csv, std::string* error = nullptr);
// The other way, for a table edited in the engine. `existing` is the file as it is now: its separator, its line
// ends, its order, every column that is no language and every row that is only a comment stay as they are, and a
// cell that reads the same is not touched. Empty: a new file.
HE_API std::string tableToCsv(const Table& table, const std::string& existing = {});
// `theirs` with everything done to it that turned `base` into `mine`: a file somebody else changed since it was
// read keeps their changes. Where both changed one text, mine wins.
HE_API Table mergeTables(const Table& base, const Table& mine, const Table& theirs);
// "\n" for a line break and back, as a table's cell writes it.
HE_API std::string cellFromText(const std::string& text);
HE_API std::string textFromCell(const std::string& cell);
// The payload of a StringTable asset.
HE_API std::string          tableToJson(const Table& table);
HE_API std::optional<Table> tableFromJson(const std::string& json);

// Every text there is. A key in two tables: the later one wins, and the log names it.
HE_API void setTables(const std::vector<Table>& tables);
// Every StringTable asset of the project, by path. How many there are. Every Font asset made for a language
// (languageOfName) goes to the text along with them, for the characters the other fonts lack.
HE_API std::size_t refreshFromContent(::ContentManager& content);

// ── Languages ───────────────────────────────────────────────────────────────
// What the tables carry, in the order they name them. The first is the SOURCE language: its text is
// shown where a translation is missing.
HE_API std::vector<std::string> languages();
// The one of `available` that serves `wanted` best: the same, else its base ("de" for "de-AT"), else a
// sibling ("pt-BR" for "pt-PT"); "" when none does. "de_AT" and "DE-at" read as "de-AT".
HE_API std::string bestMatch(const std::string& wanted, const std::vector<std::string>& available);
// What the operating system prefers, best first; empty when it does not say.
HE_API std::vector<std::string> systemLanguages();

// Decides the running language: the first of `wanted` a table serves, else the source language.
HE_API void        chooseLanguage(const std::vector<std::string>& wanted);
HE_API std::string language();      // "" without tables
// "Deutsch" for "de": what a language calls itself, for the menu. The code itself for one not known here.
HE_API std::string nativeName(const std::string& language);
// The language an asset's name says it is for: "ja" for "Fonts/Noto.ja.hasset", "" for one that names none.
HE_API std::string languageOfName(const std::string& path);
// Counts up with every change of the tables or the language: what is derived from a text asks it.
HE_API std::uint32_t revision();

// ── Texts ───────────────────────────────────────────────────────────────────
HE_API bool        hasKey(const std::string& key);
// The text for `key` with its arguments filled in. A key no table has comes back as it is.
HE_API std::string text(const std::string& key, const Args& args = {});
// "loc:key", with its arguments packed in: for everything that shows a text.
HE_API std::string live(const std::string& key, const Args& args = {});
// What a shown text reads as: `shown` itself, unless it is a "loc:" one. The result then lives in `scratch`.
HE_API const std::string& resolve(const std::string& shown, std::string& scratch);

// Everything the running language can show: its texts as written, and what each language calls itself. The
// font code bakes the characters they need in one go (uiGlyphFor).
HE_API std::vector<std::string> shownTexts();

// The pattern of a text, a part of ICU MessageFormat, so translation tools know it:
//   {name}                                         the argument as it is
//   {n, number}  {n, number, integer}  {n, number, .00}   with the language's separators
//   {n, plural, =0 {none} one {# core} other {# cores}}    # is the number; the forms are the language's
//   {who, select, anna {her} other {their}}
//   ''  an apostrophe;  '{' and '}'  the braces themselves
// A broken pattern is shown as written.
HE_API std::string format(const std::string& pattern, const Args& args, const std::string& language);

// ── Numbers and plurals ─────────────────────────────────────────────────────
// `decimals` < 0: as many as the number has, up to six.
HE_API std::string number(double value, int decimals, const std::string& language);
// The CLDR category ("zero", "one", "two", "few", "many", "other") of a number as it is written:
// "1" and "1.0" differ in some languages.
HE_API const char* pluralCategory(const std::string& written, const std::string& language);

} // namespace HE::loc
