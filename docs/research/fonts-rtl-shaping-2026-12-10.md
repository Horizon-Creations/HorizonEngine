# Schriften für alle Sprachen: Shaping, Bidi/RTL, Zeilenumbruch — Entscheidungsvorlage

Hive-Thema **#369** (Release 1.0.0, Lokalisierungsplan `ki-lokalisierung-1.0`). Stand 2026-12-10,
gelesen auf `release/0.9.0` @ 6b994cbe. Nur Recherche, kein Produktivcode.
Markierung: **[gesichert]** = Quelle oder Code gelesen, **[unsicher]** = Schätzung / nicht selbst gemessen.

## 1. Empfehlung in einem Satz

**HarfBuzz (MIT) für Shaping + SheenBidi (Apache-2.0) für Bidi + libunibreak (zlib) für den
Zeilenumbruch, Glyphen weiter mit dem vorhandenen stb_truetype rastern** — alles per
`FetchContent`, hinter einer CMake-Option `HE_ENABLE_TEXT_SHAPING` (Standard ON), ohne FreeType,
ohne ICU. Ohne die Option bleibt der heutige Codepoint-Pfad unverändert.

Begründung: einzige Kombination, die (a) Industriestandard beim Shaping ist, (b) nur permissive
Lizenzen hat (Konsolen/iOS/statisch gelinkt problemlos), (c) reines C/C++ ohne Systemabhängigkeit
ist und damit auf allen 5 Backends, Web (Emscripten) und Mobile gleich läuft, (d) klein bleibt.

## 2. Ist-Zustand im Code [gesichert]

- `src/HE_Core/include/Renderer/UIFont.h` / `src/HE_Core/src/Renderer/UIFont.cpp` (1326 Z.):
  `BakedUIFont` = **ein vorab gebackener R8-Atlas** pro Font+Größe (stb_truetype `stbtt_PackFontRanges*`,
  UIFont.cpp:113-199), Glyphen nach **Codepoint**-Bereichen (`UIGlyphRange`), Basis Latin/Latin-1/
  Latin-Ext-A, optional Griechisch/Kyrillisch (`UIFontScripts`, Preferences ▸ Project ▸ Fonts,
  `ProjectSettingsPanel.cpp:508-572`). Atlas wächst beim Bake, wird danach **nie mehr geändert**
  (Backends laden jede Atlas-Key-Textur einmal hoch, z. B. `VulkanRenderer::uiFontAtlasSet` ~Z. 21636).
- Layout: `emitUITextGlyphs` (UIFont.cpp:1219) läuft UTF-8 → Codepoint → `font.glyph(cp)` →
  `xadvance` aufaddieren. **Kein Kerning, keine Ligaturen, keine Glyph-IDs, links→rechts fest.**
  Breite (`lineWidth`, Z. 480), Umbruch (`layoutUITextLines`, `uiTextWrapRanges`: gierig an Leerzeichen),
  Rich-Text (`uiEmitRichText`, Z. 1008), Eingabefeld-Caret (Byte-Offsets, `UIElements.h:174`) hängen
  alle an derselben „1 Codepoint = 1 Glyph“-Annahme.
- Weitere Direktnutzer von `glyph()`: `SplashScreen.cpp:250/266`, `AssetThumbnailCache.cpp:313`
  (Editor), Software-Backend `SoftwareRaster.cpp`. Mip-Kette `uiFontMips` gemeinsam für alle Backends.
- Editor-UI (ImGui) ist **nicht** betroffen: ImGui kann kein Shaping/RTL; #369 betrifft das
  Spiel-UI (UIWidget, `UITextComponent`). Editor-Lokalisierung wäre ein eigenes Thema.
- IME: `SDL_EVENT_TEXT_EDITING` / `SDL_SetTextInputArea` gibt es bereits (`GameApplication.cpp:2598, 3065`).

Konsequenz: Shaping ist kein Zusatzmodul, sondern ändert den Schlüssel des Glyph-Caches
(**Font + Glyph-ID** statt Codepoint) und die Layout-Schleife. Das ist der eigentliche Aufwand,
nicht die Bibliotheken.

## 3. Optionen

### Shaping
| Option | Lizenz | Bewertung |
|---|---|---|
| **HarfBuzz** 15.x | MIT („Old MIT“) | Standard (Chrome, Android, Godot, Unity TMP-Ersatz, SDL_ttf 3). Braucht **kein** FreeType: eigene OT-Font-Funktionen, Glyph-IDs gehen direkt an `stbtt_MakeGlyphBitmap`. Amalgam-Build `src/harfbuzz.cc` (eine Datei) und CMake vorhanden. **Gewählt.** |
| kb_text_shape.h | zlib | Ein Header, Shaping + Bidi + Segmentierung (inkl. Zeilenumbruch) in einem. Sehr attraktiv für „einfachster Weg“, aber jung, ohne Releases, kleine Nutzerbasis → **Risiko**. Als Plan B notiert. |
| Plattform (CoreText/DirectWrite) | System | Nicht portabel (Linux/Web fehlen), unterschiedliche Ergebnisse je Plattform. Verworfen. |

### Bidi (UAX #9)
| Option | Lizenz | Bewertung |
|---|---|---|
| **SheenBidi** 3.x | Apache-2.0 | Klein, keine Abhängigkeiten, C, CMake/Meson + Unity-Build; Paragraph/Line/Run-API, Spiegelzeichen, Script-Runs (UAX #24) gleich mit. **Gewählt.** Apache-2.0 verlangt NOTICE/Lizenztext in der Distribution. |
| FriBidi | LGPL-2.1+ | Technisch gut, aber LGPL: statisch gelinkt nur mit Relink-Möglichkeit → für iOS/Konsolen/Spiele-Exporte unpraktisch. Verworfen. |
| ICU (ubidi) | Unicode/ICU (permissiv) | Korrekt und vollständig, aber groß (Daten ~30 MB voll, gefiltert mehrere MB) und schwer zu bauen. Nur falls später auch Kollation/Formatierung aus ICU kommen soll. |

### Zeilenumbruch (UAX #14)
| Option | Lizenz | Bewertung |
|---|---|---|
| **libunibreak** 6.x | zlib | UAX #14 + UAX #29 (Wort/Graphem), klein, C. CJK korrekt. **Thai/Lao/Khmer/Burmesisch (Klasse SA) brauchen ein Wörterbuch, das libunibreak nicht hat.** **Gewählt** mit Thai-Lücke (siehe Risiken). |
| ICU BreakIterator | permissiv | Einzige verbreitete Lösung mit Thai-Wörterbuch; Größe wie oben. |
| kb_text_shape | zlib | Hat Zeilen-Segmentierung; Thai-Wörterbuch nicht belegt [unsicher]. |

### Rasterung
stb_truetype bleibt (schon im Repo, `src/HE_Core/vendor/stb_truetype.h`); kann Glyphen per Index
rastern und OpenType/CFF (Noto CJK ist CFF, als TTC: Subfont-Index wählen). FreeType nur, falls
Qualität bei kleinen Größen (Hinting) später nicht reicht. **CFF-Darstellung von Noto CJK mit stb
vor Start einmal prüfen [unsicher].**

## 4. Größe und Plattformen

- HarfBuzz: alte Messung 2019 ~480-710 KB (gezippt 127-214 KB); `HB_LEAN`/`HB_MINI`/`HB_TINY`,
  `-Os` und LTO sparen je ≥20 %. Erwartung **0,5-1 MB** im Binary [unsicher, beim ersten Build messen].
- SheenBidi + libunibreak: zusammen **< 200 KB** erwartet [unsicher].
- **Die Schriften sind der eigentliche Brocken:** eine Noto-CJK-Sprache ~15-20 MB als OTF [unsicher];
  deshalb Fallback-Fonts nur für gewählte Sprachen ins .hpak (Thema #373 Packaging) und optional Subsetting.
- Plattformen: alle drei sind reines C/C++ ohne GPU- oder OS-Bezug → identisch auf Metal, GL, Vulkan,
  D3D11, D3D12 und Software-Raster; Emscripten (#358) und iOS/Android (#364) unproblematisch.
  Backend-Arbeit entsteht nur durch den **dynamischen Atlas** (Teil-Upload), nicht durch Shaping.

## 5. Kleinster Start (Schritt 1, ~4-6 AT)

„Glyph-Cache nach Glyph-ID“: neuer dynamischer Atlas (Seiten à 1024², Shelf-Packer, Schlüssel
Font+Glyph-ID+Größe), Glyphen per `stbtt_MakeGlyphBitmap` bei Bedarf, Dirty-Seite wird pro Frame
neu hochgeladen (erst ganz, Teil-Upload als Optimierung). Layout zunächst weiter Codepoint→Glyph-ID
über `stbtt_FindGlyphIndex`. Ergebnis: **Chinesisch/Japanisch rendert**, und HarfBuzz kann danach
ohne zweiten Umbau einsteigen. Der alte gebackene Atlas bleibt für Splash/Thumbnails/Editor.

## 6. Aufwand (Arbeitstage, ein erfahrener Entwickler) [unsicher, Schätzung]

| # | Schritt (Hive-Steps) | AT |
|---|---|---|
| 1 | Dynamischer Glyph-Cache nach Glyph-ID, Upload in 5 Backends + Software | 4-6 |
| 2 | Fallback-Kette pro Sprache + Projekteinstellungen (alte Skript-Bits lesbar) | 2-3 |
| 3 | HarfBuzz + SheenBidi: Runs (Bidi → Script → Font), Shaping, visuelle Reihenfolge, gespiegelte Ausrichtung, Rich-Text-Runs | 5-7 |
| 3b | Eingabefelder RTL/Bidi: Caret-Bewegung, Selektion, Treffer-Test in gemischtem Text | 3-5 |
| 4 | libunibreak-Umbruch (CJK, Satzzeichen), Prüf-Szene, Abnahme auf allen Backends | 3-4 |
| | **Summe** | **17-25** |

## 7. Risiken

1. **Eingabefelder mit gemischtem LTR/RTL** sind der teuerste und fehleranfälligste Teil (Caret ist heute
   ein Byte-Offset auf einer LTR-Linie). Vorschlag: für 1.0 nur logische Caret-Bewegung, visuelle später.
2. **Thai/Lao/Khmer-Umbruch** ohne Wörterbuch: libunibreak bricht nur an Leerzeichen/ZWSP. Entweder
   für 1.0 akzeptieren (Übersetzer setzen ZWSP) oder ICU-Wörterbuch nachziehen (+mehrere MB).
3. Alle Direktnutzer von `BakedUIFont::glyph()` und `lineWidth` müssen auf den neuen Pfad (Breite,
   Umbruch, Rich-Text, Caret dürfen nicht auseinanderlaufen) — Pixel-Tests (`test_*_ui.cpp`) als Netz.
4. Dynamischer Atlas: Eviction/Seitenwechsel mitten im Frame, Mip-Kette (`uiFontMips`) muss pro Seite
   neu gebaut werden; Software-Raster muss dieselben Seiten lesen.
5. stb_truetype bei CFF/CJK in kleinen Größen ohne Hinting evtl. unscharf → FreeType als Fallback-Option.
6. Apache-2.0 (SheenBidi) und Unicode-Datenlizenz: Lizenztexte in Export/About aufnehmen.

## 8. Quellen

- HarfBuzz Konfiguration/Größe: https://github.com/harfbuzz/harfbuzz/blob/main/CONFIG.md
- HarfBuzz Build (Amalgam, optionale Abhängigkeiten): https://github.com/harfbuzz/harfbuzz/blob/main/BUILD.md
- HarfBuzz Größenmessung 2019: https://github.com/harfbuzz/harfbuzz/issues/1633
- HarfBuzz Version (15.2.0, 19.11.2026 laut Wikipedia [unsicher]): https://en.wikipedia.org/wiki/HarfBuzz
- SheenBidi: https://github.com/Tehreer/SheenBidi
- libunibreak (zlib, UAX #14/#29, LB28a/Brahmi offen): https://github.com/adah1972/libunibreak
- FriBidi Lizenz/statisch: https://lists.freedesktop.org/archives/fribidi/2007-January/000476.html
- ICU Datengröße: https://unicode-org.github.io/icu/userguide/icu_data/buildtool , https://bugzilla.mozilla.org/show_bug.cgi?id=1612578
- kb_text_shape (zlib): https://github.com/JimmyLefevre/kb
- SDL_ttf 3 (FreeType + HarfBuzz, zlib): https://github.com/libsdl-org/SDL_ttf

## Handoff

- **Topic / step:** #369, Recherche (vor Step 1 von 4)
- **Branch / commit:** release/0.9.0 (nur dieses Dokument)
- **Done:** Bibliotheksauswahl, Ist-Analyse des Text-Pfads, Aufwand, Risiken.
- **Verified:** Code gelesen (Stellen oben mit Zeilen); Lizenzen aus Projektseiten/Paketmetadaten.
- **Not verified:** Binärgrößen (nichts gebaut), stb_truetype mit Noto CJK (CFF/TTC), Thai-Fähigkeit von kb_text_shape.
- **Decisions suggested, not taken:** HarfBuzz+SheenBidi+libunibreak; kein FreeType/ICU; Thai-Wörterbuch nach 1.0; Caret in RTL nur logisch für 1.0.
- **Traps:** UIFont.cpp hat mehrere parallele Breitenberechnungen (`lineWidth`, `advanceFrom`, Wrap, Rich-Text) — alle gleichzeitig umstellen.
- **Next steps:** 1. Noto Sans CJK + Noto Naskh Arabic mit stb_truetype testweise rastern. 2. Step 1 (Glyph-Cache nach Glyph-ID) in `UIFont.cpp`, Atlas-Upload je Backend über den bestehenden Atlas-Key. 3. HarfBuzz/SheenBidi per FetchContent hinter `HE_ENABLE_TEXT_SHAPING`.
