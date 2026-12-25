# Localization: string tables, the player's language, texts that follow it

Hive topic 368, release 0.9.0. The need came from the game Sturmwerft, which translated itself in Lua because the
engine had nothing (`ENGINE_LUECKEN.md` there).

## For the release notes

**Games can speak more than one language.** Write your texts into a table, a key per row and a language per column, in
any spreadsheet, and import the `.csv`. Put `loc:menu.start` where a text goes, in a HUD text, a widget or a tooltip, and
the game shows it in the player's language. Switching is one node or one line, takes effect at once, and is saved with
the player's other settings. A new player gets the language of their system. Plurals and numbers follow the language
("1 core", "2 cores"; 1,234.5 and 1.234,5), and HUD texts can wrap or shrink when a translation is longer.

## How to use it

`Texts.csv`, imported by drag and drop, by the Import dialog or by `asset_compiler`:

```
key,en,de,comment
menu.start,Start Game,Spiel starten,main menu
cores.left,"{n, plural, one {# core left} other {# cores left}}","{n, plural, one {Noch # Kern} other {Noch # Kerne}}",
killed.by,Shot down by {name},Abgeschossen von {name},
```

* The first column is `key`. Columns called `comment`, `note` or `context` are for the translator. Comma, semicolon or
  tab, with or without BOM, so what Excel writes in any country works. `\n` in a cell is a line break.
* The first language is the source language: its text stands in where a translation is missing.
* A project may have several tables; all of them count, nothing has to reference one. The pack ships them all.
* A text typed in the editor: `loc:menu.start`. From a script, with arguments:

```lua
hud:setText(Engine.Localization.live("cores.left", { "n=" .. n }))   -- follows the language by itself
local s = Engine.Localization.text("killed.by", { "name=" .. name })  -- the text as it is now
for _, l in ipairs(Engine.Localization.languages()) do addRow(Engine.Localization.nativeName(l), l) end
Engine.Localization.setLanguage("de"); Engine.Settings.save()
```

* `DefaultLanguage` in the game's `config.json` fixes the language of a player who never chose; without it the system decides.
* UI Text has two new switches: *Wrap* (lines at the element's width) and *Shrink To Fit* (smaller, down to half the size).

## How it works

* `HE_Core/Localization` (`HE::loc`): tables, choice of the language, patterns, plural rules, separators. No ICU: the rules
  of about 40 languages are a page of code taken from CLDR 46 (decision in topic 373). Patterns are a part of ICU
  MessageFormat (`{x}`, `number`, `plural`, `select`, `#`, `''`), which translation tools know. A broken one is shown as written.
* `loc:` texts are resolved at three places in `UIFont.cpp` (`measureUIText`, `emitUITextGlyphs`, `uiParseRichText`), through
  which every shown text of the HUD and the widgets goes. So no component, element or file format has a new field for it.
  What caches a layout compares `HE::loc::revision()` (`UIText`).
* `AssetType::StringTable`, chunk `LOCT` (JSON). `refreshFromContent` finds the tables by type: game start, project open, Play.
* The language is a player setting (`PlayerSettings.cpp`, `language`), so it is saved, loaded and reset with the rest.
* The editor outside Play shows the source language.

## Handoff

- **Topic / step:** 368, steps 1 to 4
- **Branch / commit:** `claude/localization`
- **Done:** see "For the release notes".
- **Files touched:** `HE_Core/{include,src}/Localization/`, `UIFont.cpp`, `UIElement.cpp` (caches), `StringTableImporter.*`,
  `ImporterCommon.cpp` and `AssetCompiler/main.cpp` (`.csv`), `PlayerSettings.cpp`, `UISystem.cpp` (`fittingSize`),
  `Engine/Localization.*`, `EngineApi.cpp` (rows), `HcNodeDocs.cpp`, `InspectorPanel.cpp`, `tests/test_localization.cpp`.
- **Verified:** Windows, RTX 4070. `test_localization` (12 cases); the whole suite, 430 of 430, and `sdk_example_project`;
  `editor_help_audit.py --check`. A game exported with this engine, a table with German and English, Vulkan: German on a German
  Windows, switched to English while it ran (HUD texts, plural, separators, a wrapped and shrunk text, all looked at in pictures),
  English again after a restart
- **Not verified:** macOS and Linux builds, the other render backends (nothing in them changed); the generated page
  of the scripting reference (`registry.json` is up to date, dumped on Windows; `gen_reference.py` was not run).
- **Decisions taken:** the marker `loc:` inside the text instead of a second field: it works everywhere a text is shown,
  and old scenes and widgets stay as they are. Arguments as `"name=value"`: one form that all four script languages can pass.
  An argument is inserted as it is; only `{n, number}` and `#` format it, so an id or a year is never given separators.
- **Decisions suggested, not taken:** a *Default Language* field in the project settings instead of the config key.
- **Pending (topics 369, 372, 373, release 1.0.0):** fonts for Chinese, Japanese, Korean, Arabic, Hebrew; a table editor, gathering
  of texts, pseudo-localization, PO and XLIFF; assets per language, dates and currencies.
- **Traps:** on Windows the DLLs beside `he_tests.exe` stay old when only `EngineApi.cpp` changes: copy them before testing. A text field a player types into resolves `loc:` too; it only shows when somebody types an existing key.
  There is no event when the language changes: what a script builds from `text()` it has to build again, `live()` does not.
- **Next steps:** 1. topic 372 (editor workflow) on top of `HE::loc::Table`.
