#pragma once
// Engine::Localization (Localization.md): the game's texts in the language the
// player reads. They live in string tables (an imported .csv: a "key" column, then
// one column per language); the game asks for keys.
//
// An argument is written "name=value" and fills {name} in the text; numbers and
// plurals follow the language: "{n, plural, one {# core} other {# cores}}".
#include <Engine/EngineTypes.h>
#include <string>
#include <vector>

namespace Engine::Localization {

// The language in force ("de", "pt-BR"): the player's choice, else the project's
// "DefaultLanguage", else what the system prefers, else the first one of the
// tables. "" in a project without string tables.
std::string language();
// Switches at once: every "loc:" text on the screen changes with it. The best
// match counts ("de" for "de-AT"); "" goes back to not chosen. False when no table
// has it. Settings::save() makes it stay.
bool setLanguage(const std::string& language);
// What the tables carry, in the order of their columns.
std::vector<std::string> languages();
// What the operating system prefers, best first; empty when it does not say.
std::vector<std::string> systemLanguages();
// What a language calls itself, for the menu: "Deutsch" for "de".
std::string nativeName(const std::string& language);

bool hasKey(const std::string& key);
// The text now. One the player keeps looking at takes live() instead.
std::string text(const std::string& key, const std::vector<std::string>& args = {});
// For everything that shows a text (Hud::setText, a widget's text, a tooltip):
// "loc:key" with its arguments, read anew in whatever language runs. A text typed
// in the editor can be "loc:key" as well.
std::string live(const std::string& key, const std::vector<std::string>& args = {});
// A number with the language's separators: 1.234,5 in German. Fewer than 0
// decimals: as many as it has, up to six.
std::string formatNumber(double value, int decimals = -1);

} // namespace Engine::Localization
