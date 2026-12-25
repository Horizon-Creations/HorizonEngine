# Localization: string tables, the player's language, texts that follow it

Hive topic 368, release 0.9.0. The need came from the game Sturmwerft, which translated itself in Lua because the
engine had nothing (`ENGINE_LUECKEN.md` there).

## For the release notes

**Games can speak more than one language.** Write your texts into a table, a key per row and a language per column, in
any spreadsheet, and import the `.csv`. Put `loc:menu.start` where a text goes, in a HUD text, a widget or a tooltip, and
the game shows it in the player's language. Switching is one node or one line, takes effect at once, and is saved with
the player's other settings. A new player gets the language of their system. Plurals and numbers follow the language
("1 core", "2 cores"; 1,234.5 and 1.234,5), and HUD texts can wrap or shrink when a translation is longer.

**Every script, and the pictures and voices to go with it.** Chinese, Japanese, Korean, Thai, Russian, Greek, Arabic and Hebrew
are drawn as soon as a text uses them: from your own fonts if you import some, from the player's system otherwise. Arabic letters
join, Hebrew and Arabic run from right to left, also in fields a player types into. Name a picture or a sound `Logo.de` beside
`Logo` and German players get theirs. Tables are edited in a tab of the editor, which marks what is not translated yet and shows
your scenes in any language. The project settings hold the default language, and a script or the Game Instance hears when a
player changes it.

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

* **Current language and changes:** `Engine.Localization.language()` answers "de". When it changes, the Game Instance's
  `OnLanguageChanged` event fires in HorizonCode (other graphs hear it with Bind Event) and `onLanguageChanged(self, language)`
  runs in every Lua and Python script; a native Game Instance overrides the function of that name. Once per change, next frame.
* **Default language:** Preferences, Project, General. "The player's system language" is the default. `DefaultLanguage` in one
  build's `config.json` still wins over it.
* **Fonts:** a character the text's font lacks comes from the rest of that font's file, then from a font of the project whose
  name ends in a language (`Noto.ja.ttf`, `Noto.ar.ttf`: the running language's first), then from the system. Such fonts are
  always packed. Import one for every such language the game ships in: system fonts differ, and the web has none.
* **Pictures and sounds:** `Logo.de.png` beside `Logo.png`, `Intro.pt-BR.wav` beside `Intro.wav`. Scenes and scripts name only the
  first one. Works for UI pictures (HUD and widgets), sounds a script, a widget or a scene plays, and a sequence's sound tracks.
  The export takes the variants along with the one that is named.
* **Table editor:** double-click a String Table. Saving writes the asset and the `.csv` it was imported from; notes, order and
  separators stay, and what somebody else changed in the file since stays too. *Preview* shows the open scene in a language.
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
* The editor outside Play shows the source language, or the one chosen under *Preview* in a table's tab.
* **Characters on demand** (`uiGlyphFor` in `UIFont.cpp`): an atlas is never changed, because every backend uploads each key once.
  What it lacks is baked into another one with its own key; a quad already carries its key. All characters of the running
  language's texts go into one atlas (a menu stays one texture), anything else comes with its block of 256.
* **Scripts** (`UITextShaping.cpp`): Arabic through the presentation forms, the Unicode bidirectional algorithm without explicit
  embeddings, breaks between Chinese and Japanese characters. One function measures and draws; Latin takes the old path and
  keeps every pixel. `uiCaretX`/`uiByteAtX` place carets in lines with two directions.
* **Variants** (`ContentManager::localized`): resolved where a picture is extracted and where a sound starts, to the variant's own
  id, so nothing cached under an id ever changes. `ReachFilter` keeps a variant with its base.
* **The event** is polled once per frame (`GameInstanceHost::pollLanguage`), so it does not fire inside `setLanguage`.

## Handoff

- **Topic / step:** 368 steps 1 to 4; parts of 369 (glyphs on demand, fallback fonts, right to left, breaks), 372 (table tab,
  preview language) and 373 (textures and sounds per language)
- **Branch / commit:** `claude/localization`
- **Done:** see "For the release notes".
- **Files:** `HE_Core/{include,src}/Localization/`, `Renderer/UIFont.*`, `Renderer/UITextShaping.*`, `UIElement.cpp` (caches, carets),
  `ContentManager.cpp` (`localized`), `ReachFilter.cpp`, `StringTableImporter.*`, `StringTablePanel.*`, `PlayerSettings.cpp`,
  `GameInstanceHost.*`, `PlatformEvents.h`, `ProjectSettings.*` (`game.defaultLanguage`), `ProjectSettingsPanel.cpp`,
  `Engine/Localization.*`, `EngineApi.cpp`; Vulkan and D3D12 hold 256 font atlases. Tests: `test_localization`,
  `test_text_shaping`, `test_string_table_ui`, and cases in the tests of the events, the settings and the hosts.
- **Verified:** Windows, RTX 4070. The whole suite, 433 of 433, the SDK example among them; `editor_help_audit.py --check`. Pictures
  looked at: seven scripts drawn plain and as rich text (`test_text_shaping` with `HE_UI_DUMP_DIR`), the table tab. An exported game on
  Vulkan, D3D12, D3D11 and OpenGL, the same picture on all four: Chinese as the project's default from the Game Instance's OnInit on,
  then Japanese, Arabic and German while it ran (wrapped texts, plurals, a picture and a sound per language, the event in the Game
  Instance's graph and in Lua, once per change). The first switch to a language with new characters took about 0.1 s
- **Not verified:** macOS and Linux builds, Metal with more than one font atlas in a text (nothing in it changed);
  the paths of the system fonts there; CFF fonts such as Noto CJK's `.otf`; the generated page of the scripting reference
  (`registry.json` is up to date, `gen_reference.py` was not run).
- **Decisions taken:** the marker `loc:` inside the text instead of a second field. Arguments as `"name=value"`. An argument is
  inserted as it is; only `{n, number}` and `#` format it. A language in an asset's NAME instead of a list in the settings: it works
  for fonts, pictures and sounds alike and needs no page. Own code instead of HarfBuzz and SheenBidi (paper of 2026-12-10): no new
  dependency, and Arabic, Persian, Urdu and Hebrew are covered. Alignment *Left* means the right edge for a text that reads from
  right to left, except in fields.
- **Pending (369, 372, 373, release 1.0.0):** OpenType shaping (Hindi and its relatives, exact places of Arabic marks), Thai breaks
  by dictionary, arrow keys by picture in right-to-left fields; gathering texts, pseudo-localization, PO and XLIFF; textures
  inside materials, dates and currencies, subtitles, choosing languages for an export.
- **Traps:** on Windows the DLLs beside `he_tests.exe` stay old when only `EngineApi.cpp` changes: copy them before testing. A text
  field a player types into resolves `loc:` too. The table tab uses ImGui's own text, which joins no Arabic letters: judge Arabic
  in the viewport. In the editor's Play the Game Instance's OnInit runs before the player's settings are read (not so in the game), so the event follows at once.
- **Next steps:** 1. topic 372: gathering texts. 2. topic 369: HarfBuzz behind `uiShapeText`.
