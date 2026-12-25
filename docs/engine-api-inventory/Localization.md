# Localization

The module `Engine::Localization` (Hive topic 368, release 0.9.0): the game's texts by key, in the language the player
reads. C++ is `Engine::Localization::fn`, header `<Engine/Localization/Localization.h>`; Lua and Python say
`Engine.Localization.fn`. All of it is new; how it works is in `docs/localization-2026-12-25.md`.

An argument is a text `"name=value"` and fills `{name}`. C++, Lua, Python and HorizonCode all pass a list of them.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| (new) | | Engine::Localization::language | language() -> string | Get Language | add | The player's choice, else the project's default language (Preferences ▸ Project ▸ General), else the system's, else the first column. "" without tables. |
| (new) | | Engine::Localization::setLanguage | setLanguage(language: string) -> bool | Set Language | add | At once; best match ("de" for "de-AT"); "" = not chosen. `Settings::save` stores it with the other player settings. |
| (new) | | Engine::Localization::languages | languages() -> string[] | Get Languages | add | In the order of the columns. |
| (new) | | Engine::Localization::systemLanguages | systemLanguages() -> string[] | Get System Languages | add | Best first (SDL_GetPreferredLocales). |
| (new) | | Engine::Localization::nativeName | nativeName(language: string) -> string | Get Language Name | add | "Deutsch" for "de". |
| (new) | | Engine::Localization::hasKey | hasKey(key: string) -> bool | Has Text Key | add | |
| (new) | | Engine::Localization::text | text(key: string, args: string[] = {}) -> string | Get Localized Text | add | The text as it is now. An unknown key comes back as it is. |
| (new) | | Engine::Localization::live | live(key: string, args: string[] = {}) -> string | Make Live Text | add | "loc:key" with its arguments, for everything that shows a text; it follows a change of language by itself. |
| (new) | | Engine::Localization::formatNumber | formatNumber(value: double, decimals: int = -1) -> string | Format Number (Localized) | add | The language's separators; below 0 decimals as many as it has, up to six. |

**Event:** `OnLanguageChanged(language: string)`: in HorizonCode an event of the Game Instance (every other graph hears it
through Bind Event), `onLanguageChanged(self, language)` in every Lua and Python script, `Object::onLanguageChanged` on a native
Game Instance. Told once per change, in the next frame.
