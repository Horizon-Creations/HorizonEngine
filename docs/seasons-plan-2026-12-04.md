# Jahreszeiten: Plan (Thema 330, Schritt 1)

Stand `release/0.8.0` @ 95719458f, 4.12.2026. Nur Doku, kein Code geändert.
Grundlage: Hive-Posts 2065 (Kontext) und 2068 (Entscheidungen des Menschen, 29.10.), dazu eine
neue Sichtung des Codes, weil seit dem Anlegen des Themas die Kachel-Welt mit RVT (Thema 355)
dazugekommen ist. Fundstellen stammen aus dieser Sichtung (gelesen, nichts gebaut oder gerendert).

## 1. Was gilt (Entscheidungen des Menschen, nicht neu aufrollen)

| # | Entscheidung |
|---|---|
| E1 | `Season` ist EIN kontinuierlicher, zyklischer Float: 0 Frühling, 1 Sommer, 2 Herbst, 3 Winter, 4 = 0. Nachkommastellen blenden zwischen den Nachbarn. Der Wert ist die Schnittstelle (Script, HorizonCode, Lua, Python); `setSeason(value, fadeSeconds)` ist ein optionaler Helfer. Keine feste Automatik. |
| E2 | Himmel: je Jahreszeit ein editierbarer Eintrag in der Sky-Komponente (Sonnenhöhe, Tageslänge, Licht-, Himmels-/Nebelfarbe, Wolken-Default), zyklisch interpoliert. Sommer = heutiges Bild, Szene ohne Jahreszeit-Daten = Sommer. |
| E3 | Schnee bleibt Sache des Wetters (`MF_WeatherSnow`, prozeduraler Schnee). Keine Kopplung Jahreszeit -> Snow Cover. |
| E4 | Landscape: je Layer und Gruppe eine Textur je Jahreszeit; fehlt eine, gilt Sommer. Mountains Sommer bleibt die bestehende Textur. Sand und Schnee sind prozedural und haben keine Jahreszeit. |
| E5 | Alles als flache, wiederverwendbare Material-Funktion (`MF_Season`), Builder als einzige Quelle. |
| E6 | Release 0.8.0: Basisumschaltung reicht, saubere Überblendung in jedem Randfall ist ausdrücklich kein Ziel (`.hive/plan.json`, non_goals). |

## 2. Was die Sichtung geändert hat

| Befund | Fundstelle | Folge für den Plan |
|---|---|---|
| Es gibt keine `SkyComponent`; die „Sky-Komponente“ ist `EnvironmentComponent` auf der Sky-Entity | `Components/EnvironmentComponent.h:14` | Season und Tabelle leben dort |
| Skalare Sky-Felder kommen aus einer X-Liste: eine Zeile gibt Serialisierung, Script get/set, Anzeigenamen, Roundtrip-Tests | `Engine/World/EnvironmentFields.h:12-86` | `season` kostet eine Zeile; kein handgeschriebener API-Code |
| Sonnenbahn ist im Renderer fest: `sun = normalize(cos a, sin a, 0.45)`, Tag = halber Zyklus | `RenderExtractor.cpp:2598-2606` | Sonnenhöhe/Tageslänge brauchen zwei neue Werte bis in `setDayNight` (~16 Aufrufstellen in den Backends) |
| Kein Eingang für Himmels- oder Nebelfarbe; Atmosphäre ist physikalisch, analytischer Nebel = `skyColor()` | `SkyShaderSource.h:2545-2620`, `:486` | Ein neuer Tint-Uniform am Ende von `skyColor()` färbt Himmel und Nebel zugleich (3 Sync-Stellen + Metal-Spiegel) |
| „Day Length“ heißt schon `cycleSeconds` (Echtsekunden je Tag) | `EditorHelp.cpp:1309` | Die Jahreszeit-Spalte heißt „Daylight“ |
| Wetter besitzt `cloudCoverage`/Nebel über `last*`-Wächter | `WeatherSystem.cpp:169-187` | Jahreszeit nie in die Komponente schreiben, nur auf die gepushte Kopie anwenden |
| `heLight.weather2.y/z/w` sind frei; gefüllt wird an EINER Stelle für alle Backends, HLSL/MSL entstehen aus dem GLSL | `LightPacking.cpp:84-91`, `MaterialShaderLibrary.cpp:292` | Shader-Transport ist ein Einzeiler, keine Arbeit je Backend |
| Alle vier Graph-Texturplätze sind belegt (3 Arrays + Trail-Clipmap); ein fünfter liest stumm `heTex0` | `AutoLandscapeMaterial.cpp:245-247, 318`, `MaterialGraph.cpp:1047` | Jahreszeiten gehen in zusätzliche Slices, nicht in neue Texturen |
| Slice-Wahl: `V = textureSize.z / Groups`, Slice = Block * V + Variante; das Mix-Material nutzt das schon mit 16 Blöcken | `MaterialGraph.cpp:1148-1151, 1418-1428` | Jahreszeit-Blöcke brauchen keinen neuen Codegen |
| Die Array-Lesungen liegen VOR dem RVT-Write: was dort steht, wird in die Pages gebacken und nie neu gemalt | `AutoLandscapeMaterial.cpp:396`, `RvtSplit.h:105-106` | Ein Jahreszeitwechsel muss Pages ungültig machen (neu, gab es im Thema nicht) |
| Vier Stellen frieren das Bild beim Backen ein: RVT-Basis, HLOD-Chunks, Fernbild (Slice-Mittelfarben im Pack), GI-Slice-Mittel | `RvtBaseBake.h:45`, `LandscapeHlodBaker.cpp:216`, `LandscapeFarBake.h:15-24`, `GiAutoLandscape.cpp:74-99` | Eigener Teilschritt, sonst ist der Winter in der Ferne grün |
| Id `0x41F` ist vergeben (Trail-Textur), drei Kommentare nennen sie „frei“ | `TrailClipmap.h:40` | `MF_Season` bekommt `0x499` |
| Kein Nicht-Landscape-Material ruft heute eine Wetter-/Schnee-Funktion auf | `MatGen/main.cpp` (kein Treffer) | Schritt 6 ist echter Erstnutzer; Namen mit Thema 363 abstimmen |

## 3. Design

### (a) Season-Wert

* Feld `float season = 1.0f` in `EnvironmentComponent`, eine Zeile in `EnvironmentFields.h`.
  Fehlender Schlüssel lädt den Default, also Sommer. Beim Setzen auf `[0,4)` gefaltet (negative
  Werte und Werte über 4 sind erlaubt und laufen im Kreis).
* Fade: zwei Laufzeitfelder (`seasonTarget`, `seasonFadeLeft`, nicht serialisiert wie `flash`),
  getickt neben `WeatherSystem::update` in `SceneSystems.cpp:141` (läuft im Editor und im Spiel).
  Der Fade nimmt den kurzen Weg um den Kreis. Handgeschriebene API-Zeile nach dem Muster
  `World.Water.disturb` (`EngineApi.cpp:7401`).
* Aufnahmen: `HE_DUMP_SEASON` im Dump-Block (`EditorApplication.cpp:~5894-5960`).

### (b) Sky-Tabelle

`SeasonSky seasonSky[4]` in `EnvironmentComponent`, als handgeschriebenes JSON-Unterobjekt wie der
Wetter-Block (`SceneSerializer.cpp:735-760`); die X-Liste kann nur Skalare und vec3.

| Spalte | Bedeutung | Sommer (neutral) | Vorschlag Frühling / Herbst / Winter |
|---|---|---|---|
| Sun Height | Neigung der Bahn; intern der heutige z-Anteil (0.45), im Inspector als Grad | 0.45 (65,8°) | 52° / 48° / 32° |
| Daylight | Anteil des Tages mit Sonne | 0.5 | 0.5 / 0.45 / 0.36 |
| Light Color | Faktor auf `sunColor` | 1,1,1 | leicht kühl / warm / kühl-blass |
| Sky Tint | Faktor am Ende von `skyColor()`, wirkt auch auf den Nebel | 1,1,1 | neutral / warm / blaugrau |
| Cloud Offset | Aufschlag auf `cloudCoverage` | 0 | +0.05 / +0.1 / +0.2 |

* **Sommer ist per Konstruktion die Identität** (Faktor 1, Aufschlag 0, die heutigen Konstanten
  0.45 und 0.5 unverändert gespeichert). So ist „Sommer = heutiges Bild“ bitgleich und hängt nicht
  an einer Grad-Umrechnung. Folge: Farben und Wolken sind relativ zu den Sky-Werten der Szene.
* Anwendung an einer Stelle: in `makeEnvironmentSettings` auf die zurückgegebene Kopie
  (`EnvironmentPush.cpp:8-63`); das deckt Editor, Spiel und Previews. Die Komponente bleibt
  unberührt, das Wetter merkt nichts.
* Tageslänge: `timeOfDay` wird so verzerrt, dass 0.5 Mittag und 0/1 Mitternacht bleiben und
  Aufgang/Untergang bei `0.5 ∓ d/2` liegen; bei `d == 0.5` ist die Verzerrung exakt aus.
  Die Texte „0.25 = Sonnenaufgang“ gelten dann nur noch im Sommer (`HcNodeDocs.cpp:2608`,
  `EditorHelp.cpp:1302` anpassen).
* Grenze: Der Himmel wird unter ~15° Sonnenhöhe zur Dämmerung (`SkyShaderSource.h:2632`).
  Sun Height im Inspector auf mindestens 20° klemmen, sonst ist der Wintermittag ein Abend.
* `HorizonWorld::syncEnvironmentLights` (`HorizonWorld.cpp:268`) spiegelt heute die unveränderte
  `sunColor` auf die Lichter und muss die Jahreszeit-Farbe bekommen.
* Inspector: Tabelle unter dem Environment-Header (`InspectorPanel.cpp:1282`), ein Hilfe-Eintrag
  je Spalte (`"Environment/Sun Height"` ...), dazu der Season-Regler.

### (c) Transport zum Shader

* `heLight.weather2.y = season` in `FillMaterialWeather`; neuer Knoten `MatNodeType::Season`
  (gibt den Rohwert aus), emittiert einmal als GLSL wie der Weather-Knoten (`MaterialGraph.cpp:1263`).
* `MF_Season` (`Engine/MaterialFunctions/Season/MF_Season.hasset`, Id `0x499`), flach, alle Eingänge
  mit Default. Ausgänge: `Season A`, `Season B` (0..3), `Blend`, dazu für Materialien ohne
  Jahreszeit-Texturen `Season Tint` (Farbe) und `Leaf Density` (0..1, im Winter kahl). Die beiden
  letzten Namen sind die, die Thema 363 Schritt 7 als Parameter anlegt.
* Eintragen: `weatherFunctionLoader()` (`WeatherMaterialFunctions.cpp:86`), `matfn_gen`
  (`MatFnGen/main.cpp:556`), `landscape_tex_gen` (`main.cpp:1032`), `knownOccupant`
  (`test_engine_materials.cpp:382`).

### (d) Array-Layout und RVT

* **Dünn besetzte Jahreszeit-Blöcke.** Ein Block = eine Rolle in einer Jahreszeit (V Slices).
  Die vier Sommer-Blöcke bleiben vorn, dahinter nur die Blöcke, für die es eine Textur gibt. Die
  Gruppentabelle (`AutoLandscapeMaterial.h:146`) bekommt je Rolle vier Blocknummern (ohne eigene
  Textur = Sommer-Block); der Builder setzt `Groups` = Blockzahl und wählt Block A/B über `MF_Season`.
* Speicher bei 2048², V = 3, BC7 (5,3 MB je Slice und Map, drei Maps):

| Gruppe | Blöcke heute -> neu | Slices | VRAM |
|---|---|---|---|
| Forest (Forest Floor x3) | 4 -> 7 | 13 -> 22 | 207 -> 350 MB |
| Grassland (Meadow x3) | 4 -> 7 | 13 -> 22 | 207 -> 350 MB |
| Mountains (Grass, Dirt, Rock x3) | 4 -> 13 | 13 -> 40 | 207 -> 636 MB |
| Desert | 4 | 13 | unverändert |
| Voll besetzt (verworfen) | 16 | 49 | 780 MB je Gruppe |

* **RVT:** Die Jahreszeit-Mischung steht vor dem Write (sonst kostet sie jeden Frame Texturlesungen
  und RVT wäre umsonst). Der auf 1/16 gerundete Season-Wert geht in `tileGroundKey`
  (`RvtLandscapeTiles.cpp:21-35`); eine Änderung malt alle Pages neu, über das vorhandene
  Mal-Budget. Ein harter Wechsel ist ein Neu-Malen, ein Fade höchstens 16 je Jahreszeit.
  `RvtSplit` darf den Season-Knoten nicht als „eingefroren“ warnen.
* **Gebackenes:** RVT-Basis ist über den Page-Hash geschlüsselt und fällt außerhalb der gebackenen
  Jahreszeit von selbst aufs Malen zurück. Fernbild und GI lesen Slice-Mittelfarben und brauchen die
  Mittel der Jahreszeit-Blöcke plus dieselbe A/B-Wahl. HLOD-Chunks: erst prüfen, ob der Bäcker nach
  Thema 355 Schritt 11 noch lebt.

## 4. Schritte (so im Hive eingetragen, Schritt-Ids 1992-1999)

| # | Schritt | Dateien | Fertig, wenn | Kann starten |
|---|---|---|---|---|
| 2 | Season-Wert, Sky-Tabelle als Daten, API, Fade, Inspector, `HE_DUMP_SEASON` | `EnvironmentFields.h`, `EnvironmentComponent.h`, `SceneSerializer.cpp`, `SceneSystems.cpp`, `EngineApi.cpp`, `InspectorPanel.cpp`, `EditorHelp.cpp` | alte Szene lädt mit season 1 und neutraler Tabelle; Roundtrip-Test; Script setzt/liest; Fade Winter -> Frühling läuft vorwärts; Help-Audit grün | sofort |
| 3 | `weather2.y`, Season-Knoten, `MF_Season` | `LightPacking.cpp`, `MaterialGraph.*`, neu `SeasonMaterialFunctions.*`, Gen-Tools | Codegen-Tests GLSL/HLSL/MSL, Builder-Parität, Zyklus-Randfälle (3.5, -0.5, 4.2), ein Handgraph ruft die Funktion | nach 2 |
| 4 | Himmel: Sonnenbahn, Daylight, Sky Tint, Cloud Offset, Lichter | `EnvironmentPush.cpp`, `EnvironmentSettings.h`, `RenderExtractor.*`, `SkyShaderSource.h`, `MetalRenderer.mm`, Backends (`setDayNight`) | Sommer bitgleich zu vorher auf D3D11/D3D12/Vulkan/GL (NN-WS03), vier Jahreszeit-Bilder, Pass-p50 unverändert; Metal als offener Mac-Schritt | nach 2, parallel zu 3 |
| 5 | Pack und Builder: Jahreszeit-Blöcke, `<Rolle>_<Jahreszeit>_<Map>.png` | `LandscapeTexGen/main.cpp`, `AutoLandscapeMaterial.*` | Sommer-Graph ohne Jahreszeit-Texturen bytegleich; Parität; Platzhalter-Arrays rendern | nach 3 UND nach Thema 355 Schritt 11 im Release-Branch |
| 6 | RVT-Schlüssel, Fernbild, GI-Mittel | `RvtLandscapeTiles.cpp`, `RvtSplit.*`, `LandscapeFarBake.*`, `GiAutoLandscape.cpp` | Wechsel Sommer -> Winter malt nah und fern neu, kein grüner Horizont; Mal-Zeit gemessen | nach 5 |
| 7 | Echte Texturen packen und hochladen | EngineContent | vier Gruppen, vier Jahreszeiten im Bild | nach 5, braucht den Menschen |
| 8 | Laub/Gras nutzt `MF_Season` + Schnee-Funktion | `MatGen/main.cpp`, Handbuch | ein Nicht-Landscape-Material reagiert ohne eigenen Shadercode | nach 3; mit Thema 363 abstimmen |
| 9 | Abnahme, Handoff | | he_tests grün, fünf Backends, CI | zuletzt |

Schritte 2, 3 und 4 fassen keine Landscape-Datei an und laufen neben Thema 355. Schritt 5 teilt
`AutoLandscapeMaterial.cpp` mit 355 und 329 und wartet; das Hive startet je Thema nur einen Schritt
zur Zeit und in dieser Reihenfolge, Schritt 5 also nicht losschicken, bevor 355 Schritt 11 gemergt ist.

## 5. Offene Punkte für den Menschen

1. **Farben und Wolken relativ zum Sommer** (Faktor/Aufschlag statt absoluter Werte je Eintrag)?
   Empfohlen, weil nur so der Sommer garantiert bitgleich bleibt.
2. **Mountains kostet 636 MB statt 207 MB.** Annehmen, oder Jahreszeit-Blöcke von Grass/Dirt nur
   mit einer Variante packen (braucht eine Variantenzahl je Block im Codegen)?
3. **Alte Arrays mit neuem Material** sehen falsch aus (V wird aus der Tiefe geteilt). Empfohlen:
   Arrays mit Jahreszeiten bekommen neue Dateinamen und Ids (ab `0x4CC`), die alten bleiben liegen.
4. **Mountains Rock:** die Auswahl im Auftrag vom 2.11. nennt für Mountains nur Grass/Dirt; Post 2068
   sagt, Rock habe ebenfalls vier Jahreszeiten. Liegt die Rock-Auswahl vor?

## Schritt 1 (Design), Übergabe vom 4.12.

- **Topic / step:** Thema 330 (Jahreszeiten), Schritt 1 von 9 (Design)
- **Branch / commit:** release/0.8.0 @ d30cfcce2
- **Done:** Design steht: Season-Wert, Sky-Tabelle, Shader-Transport, Array-Layout, RVT-Anschluss, neue Schrittfolge.
- **Files touched:** nur `docs/seasons-plan-2026-12-04.md`
- **Verified:** Fundstellen in Abschnitt 2 durch Lesen des Codes (zwei Sichtungen, 4.12.). Hive-Posts 2065/2068 und die sieben Schritte im Volltext gelesen.
- **Not verified:** nichts gebaut, nichts gerendert. Speicherzahlen sind aus `docs/landscape-slope-variants-2026-11-03.md` gerechnet, nicht gemessen. Ob `0x499` wirklich frei ist, hat kein Test bestätigt. Fernbild/GI: nur die Bake-Seite gelesen, nicht wie die Mittelfarben zur Laufzeit gemischt werden. Thema-329-Worktree (Path-Layer) nicht gelesen.
- **Decisions taken:** Season auf der Sky-Entity über die X-Liste; Tabelle wird nur auf die gepushte Kopie angewandt; Transport in `weather2.y`; dünn besetzte Blöcke statt 4x Arrays; Jahreszeit vor dem RVT-Write mit gerundetem Wert im Kachel-Schlüssel.
- **Decisions suggested, not taken:** die vier Punkte in Abschnitt 5; `merge_into` des Themas zeigt noch auf den 329-Branch, gemeint ist `release/0.8.0`.
- **Pending:** Schritte 2, 3, 4, dann 5-7 nach Thema 355 Schritt 11, dann 8 und 9.
- **Traps:** `makeEnvironmentSettings` verändert sein Argument (rückt `timeOfDay` vor), Jahreszeit also auf die Rückgabe. Ein fünfter Graph-Texturplatz schlägt nicht fehl, er liest `heTex0`. `test_scene_serializer.cpp:1334` nagelt die Schlüssel auf der Platte fest. Die Kommentare zu `0x41F` „frei“ sind falsch.
- **Next steps:** 1. Topic-Branch von `release/0.8.0`. 2. `season` in `EnvironmentFields.h:13ff` eintragen, Test „alte Szene = Sommer“. 3. `SeasonSky`-Tabelle mit JSON-Unterobjekt. 4. Fade neben `SceneSystems.cpp:141`, API-Zeile nach `World.Water.disturb`. 5. Inspector + Hilfe, `python3 scripts/editor_help_audit.py --check`.

## Schritt 2 (Season-Wert und Sky-Tabelle), Übergabe vom 4.12.

- **Topic / step:** Thema 330 (Jahreszeiten), Schritt 2 von 9 (Season-Wert und Sky-Tabelle als Daten)
- **Branch / commit:** `claude/jahreszeiten-330`, Worktree `F:\hw330`, Build-Baum `F:\hw330b` (Release, eigener Deploy-Ordner); Commit und Push siehe `git log`
- **Done:** Die Sky-Entity hat einen Season-Wert (0 Frühling .. 3 Winter, zyklisch) und eine Tabelle mit vier Jahreszeit-Himmeln. Beides wird gespeichert, ist per Script les- und setzbar, lässt sich über Zeit überblenden und steht im Inspector. **Die Tabelle wirkt noch nicht aufs Bild** (Schritt 4), Materialien lesen den Wert noch nicht (Schritt 3).
- **Files touched:**
  - `src/HE_Scene/include/HorizonScene/Components/EnvironmentComponent.h` — `SeasonSky`, `wrapSeason`, `defaultSeasonSky`, Grenzen `kSeason*`, Felder am Ende der Komponente
  - `src/HE_Scene/include/Engine/World/EnvironmentFields.h:15` — die Zeile `season` (Serialisierung, `World.Environment.season/setSeason`, Anzeigename)
  - `src/HE_Scene/src/EnvironmentPush.cpp` — `HE::seasonSkyAt`, `HE::fadeSeason`, `HE::tickSeason`
  - `src/HE_Scene/src/SceneSerializer.cpp` — Schlüssel `seasonSky` (Feld von vier Objekten), Falten und Klemmen beim Laden
  - `src/HE_Scene/src/SceneSystems.cpp` — Tick direkt nach dem Wetter
  - `src/HE_Scene/src/EngineApi.cpp`, `Engine/World.cpp`, `Engine/World/Environment.h` — `World.Environment.fadeSeason(season, seconds)`
  - `src/HE_Editor/InspectorPanel.cpp` (Abschnitt „Seasons“), `EditorHelp.cpp` (sechs Einträge), `HcNodeDocs.cpp`, `EditorApplication.cpp` (`HE_DUMP_SEASON`)
- **Verified:** `he_tests` komplett, Release, NN-WS03: 6878 Fälle bestanden, 0 fehlgeschlagen, 21 übersprungen (Scratch-APPDATA, frische DLLs neben der exe). Neu: drei Fälle „Seasons: ...“ in `tests/test_scene_serializer.cpp` (Roundtrip JSON und binär, alte Szene ohne die Schlüssel = Sommer und Sommer = Identität, kaputte Tabelle, Kreis-Randfälle -0.5 / 4.2 / NaN, Fade 3.5 -> 0.5 vorwärts und 0.5 -> 3.5 rückwärts, Setzen beendet den Fade), API in `tests/test_engine_api.cpp`, Inspector-Bild in `tests/test_inspector_ui.cpp` (Abschnitt aufgeklappt angesehen, Werte bleiben beim Zeichnen bitgleich). `python scripts/editor_help_audit.py --check`: 1353/1353.
- **Not verified:** Der Editor wurde nicht gestartet (kein Lauf mit `HE_DUMP_SEASON`, kein Klick im echten Fenster). Lua und Python nicht eigens aufgerufen (beide iterieren die Registry; der Registry-Aufruf selbst ist getestet). Debug-Build und andere Plattformen nicht gebaut, CI nicht gelaufen. Die generierte API-Referenz (`scripts/script_api_docs/registry.json`, Website, `EditorDeps/Docs/he-docs.json`) ist nicht neu erzeugt; kein Test verlangt es.
- **Decisions taken:** Die Felder stehen am Ende der Komponente (keine verschobene Aggregat-Reihenfolge). Sun Height wird als Neigung gespeichert und nur im Inspector in Grad gezeigt, ein unberührter Eintrag behält so seine exakte Zahl. Der Setter faltet nicht selbst; das macht der Tick im nächsten Frame und der Lader. Ein von außen gesetzter Wert beendet einen laufenden Fade (Muster der `last*`-Wächter des Wetters). Fade-Felder sind Laufzeit und werden nicht gespeichert. Grenzen: Neigung 0.05..2.75 (87..20 Grad), Daylight 0.15..0.85. `fadeSeason` liegt in `World.Environment`, damit die Tests der Sky-Zeilen es mit abdecken.
- **Decisions suggested, not taken:** die vier Punkte in Abschnitt 5; die Vorschlagswerte für Frühling, Herbst und Winter (`defaultSeasonSky`) sind geschätzt und erst in Schritt 4 im Bild zu beurteilen.
- **Pending:** Schritte 3 und 4, dann 5-7 nach Thema 355 Schritt 11, dann 8 und 9.
- **Traps:** Neben `F:\hw330b\tests\he_tests.exe` liegen nach einem Build ältere `HorizonCore.dll` / `HorizonScene.dll`; vor einem Testlauf die aus `src\HE_Core` und `src\HE_Scene` kopieren, NICHT die aus `src\HE_Tools` (die sind noch älter). `trackEdit()` im Inspector gehört nach JEDES Control, nicht nur bei Änderung. `tests/test_engine_api.cpp` zählt die Zeilen von `World.Environment.` fest, `tests/test_hc_node_docs.cpp` verlangt für jede dieser Zeilen einen Text, der mit „Sets“/„Reads“ beginnt und bei Settern die Weather-Komponente nennt. `fillEveryEnvironmentField` schreibt 1.375 in `season`; ein Float-Feld, das weiter hinten in der Liste steht, bekäme einen Wert über 4.
- **Next steps:** 1. Schritt 3: `weather2.y = env.season` in `FillMaterialWeather` (`src/HE_Rendering/src/LightPacking.cpp:84`), dafür `season` in `EnvironmentSettings` und in `makeEnvironmentSettings` durchreichen. 2. `MatNodeType::Season` nach dem Muster des Weather-Knotens (`MaterialGraph.cpp:1263`). 3. `SeasonMaterialFunctions.h/.cpp` mit `buildSeasonFunction`, Id `0x499` nach Prüfung. 4. Schritt 4 nutzt `HE::seasonSkyAt(env, env.season)` in `makeEnvironmentSettings` auf der Rückgabe.

## Schritt 3 (Season im Shader, MF_Season), Übergabe vom 4.12.

- **Topic / step:** Thema 330 (Jahreszeiten), Schritt 3 von 9 (Season-Wert im Shader, Knoten `Season`, Funktion `MF_Season`)
- **Branch / commit:** `claude/jahreszeiten-330`, Worktree `F:\hw330`, Build-Baum `F:\hw330b`; Commit und Push siehe `git log`
- **Done:** Jedes Graph-Material kann die Jahreszeit lesen: über den neuen Knoten `Season` oder über die fertige Funktion `MF_Season` (Tönung, Laubdichte, Gewichte je Jahreszeit). Noch ruft kein ausgeliefertes Material sie auf, das Bild ändert sich also nicht.
- **Files touched:**
  - `src/HE_Core/include/Renderer/EnvironmentSettings.h:109` — `season` (Vorgabe 1 = Sommer); `src/HE_Scene/src/EnvironmentPush.cpp:49` reicht `wrapSeason(env.season)` durch
  - `src/HE_Rendering/src/LightPacking.cpp:84` — `FillMaterialWeather` schreibt `weather2[1] = season + 1` (0 = nicht gefüllt = Sommer); Kommentar in `material/MaterialShaderLibrary.cpp:292`
  - `src/HE_Core/include/MaterialGraph/MaterialGraph.h:87`, `src/MaterialGraph/MaterialGraph.cpp` (Tabelle ~161, `branchPure` ~753, Codegen ~1275) — `MatNodeType::Season`, acht Float-Pins: Season, A, B, Blend, Spring, Summer, Autumn, Winter
  - `src/HE_Core/include/MaterialGraph/SeasonMaterialFunctions.h`, `src/MaterialGraph/SeasonMaterialFunctions.cpp` (neu) — `buildSeasonFunction`, `kSeasonFunctionPath`, `kSeasonFunctionId` = `0x499`
  - `src/HE_Core/src/MaterialGraph/WeatherMaterialFunctions.cpp` — `weatherFunctionLoader()` kennt den Pfad; `src/HE_Tools/src/MatFnGen/main.cpp` schreibt das Asset
  - `EditorDeps/EngineContent/MaterialFunctions/Season/MF_Season.hasset` (neu, von `matfn_gen`)
  - `src/HE_Editor/McpToolsMaterial.cpp:665` — MCP-Name `Season`
- **Verified:** `he_tests` komplett, Release, NN-WS03: 6881 Fälle bestanden, 0 fehlgeschlagen, 21 übersprungen; danach der nachgetragene Fall `FillMaterialWeather` mit den Season-Fällen einzeln grün. Darin für den Knoten und für einen handgebauten Graphen, der `MF_Season` aufruft: HLSL und SPIR-V, FXC-Kompilat wie D3D11/D3D12, MSL-Cross-Compile, GL-4.30-Link. Ausgeliefertes Asset = Builder, Id-Eindeutigkeit, `0x499` frei. `matfn_gen` schreibt alle anderen Funktionen byte-gleich. Hilfe-Audit grün.
- **Not verified:** Kein Bild: kein Material nutzt die Funktion, der Editor wurde nicht gestartet. Die Formeln des Knotens (Faltung, Gewichte, B nach Winter = Frühling) sind nur als Shader-Text geprüft und kompiliert, nicht ausgewertet. Metal nur cross-kompiliert, nicht auf einem Mac. `HorizonEditor` und `landscape_tex_gen` nicht neu gebaut (die Editor-Quelle steckt in `he_tests`). CI steht aus.
- **Decisions taken:** Eigener Knoten statt sechstem Weather-Pin (Schritt 6 muss Jahreszeit und Wetter im RVT trennen). Gewichte als vier Float-Pins statt Vec4. Tönungsfarben stehen fest in der Funktion, weil ein Funktionseingang nur eine Zahl als Vorgabe kennt; eigene Farben mischt ein Material über die vier Gewichte. Eingänge: `Tint Strength` (1), `Winter Leaves` (0). Sommer = weiß und Dichte 1.
- **Decisions suggested, not taken:** die drei Tönungsfarben (Frühling, Herbst, Winter) sind geschätzt; `Leaf Density` fällt nur im Winter, nicht schon im Herbst.
- **Pending:** Schritt 4 (Himmel), dann 5-7 nach Thema 355 Schritt 11, dann 8 und 9.
- **Traps:** `isFrozenInput` in `RvtSplit.cpp:217` kennt `Season` noch nicht: der Knoten gilt dort als backbar, was für Schritt 6 gewollt ist, aber erst mit dem Season-Schlüssel in `tileGroundKey` stimmt. `registerWeatherFunctions` in `LandscapeTexGen/main.cpp:1032` kennt `MF_Season` noch nicht; nachtragen, sobald der Landscape-Graph sie aufruft. `Fn::e()` setzt Knoten ohne eigene Spalte in Spalte 1, deshalb ist die Funktion im expliziten Stil gebaut.
- **Next steps:** 1. Schritt 4: `HE::seasonSkyAt(env, env.season)` in `makeEnvironmentSettings` auf die Rückgabe anwenden (Lichtfarbe, Wolken). 2. Sonnenbogen `RenderExtractor.cpp:2598` von der festen 0.45 auf `sunTilt` und `daylight` umstellen. 3. `skyTint` als Uniform am Ende von `skyColor()` in `kSkyFS`, Metal-Spiegel nachziehen. 4. Bilder je Jahreszeit mit `HE_DUMP_SEASON`.

## Schritt 4 (Himmel), Übergabe vom 4.12.

- **Topic / step:** Thema 330 (Jahreszeiten), Schritt 4 von 9 (Himmel: Sonnenbahn, Daylight, Lichtfarbe, Sky Tint, Cloud Offset)
- **Branch / commit:** `claude/jahreszeiten-330`, Worktree `F:\hw330`, Build-Baum `F:\hw330b`; Commit und Push siehe `git log`
- **Done:** Die Sky-Tabelle aus Schritt 2 wirkt jetzt aufs Bild. Im Winter steht die Sonne tiefer und kürzer am Himmel, das Licht ist kühler, der Himmel leicht getönt, es gibt mehr Wolken. Sommer ist das Bild von vorher, Pixel für Pixel.
- **Files touched:**
  - `src/HE_Core/include/Renderer/EnvironmentSettings.h:112` — `sunTilt`, `seasonLight`, `skyTint`
  - `src/HE_Scene/src/EnvironmentPush.cpp:66` — Tabelle auf die Rückgabe von `makeEnvironmentSettings`; `HE::seasonDayTime` (Uhr der Sonne je Daylight)
  - `src/HE_Rendering/include/HorizonRendering/RenderExtractor.h:337` — Überladung `setDayNight(const EnvironmentSettings&)`; `RenderExtractor.cpp:2594` Farbton fürs Geometrie-Licht, `:2609` Bahn mit `m_sunTilt`, beide im `FrameKey`
  - alle elf Szenen-Aufrufe in den fünf Backends rufen die Überladung (`m_extractor.setDayNight(env)`), Previews die alte Form
  - `src/HE_Rendering/include/HorizonRendering/SkyShaderSource.h` — Uniform `uSeasonTint` (Tönung minus eins), Faktor an `skyColor()` in `main`, `#define` im Vulkan/D3D-Prelude; `SkyFrameParams.cpp:72` füllt `shape.yzw`; GL lädt es in `OpenGLRenderer.cpp:13123`; Metal-Spiegel `MetalRenderer.mm:6603`
  - `src/HE_Editor/EditorHelp.cpp:1303`, `HcNodeDocs.cpp:2614` — „0.25 = Sonnenaufgang“ gilt nur im Sommer
  - `tests/test_scene_serializer.cpp` (neuer Fall „Seasons: the table acts ...“), `tests/test_culling.cpp:4006` (Quelltext-Pin auf die neue Aufrufform)
- **Verified:** NN-WS03, RTX 4070, Release, versteckte Fenster. Sommer alt gegen neu (alter Stand = Commit `0bb03e1be`, im selben Baum gebaut): 0 abweichende Pixel auf D3D12, D3D11, Vulkan und OpenGL, mit Wolken (0.3) und ohne. Vier Jahreszeiten je Backend aufgenommen und angesehen (`F:\hw330b\shots\seasons_sheet.png`, Mittag, Boden mit Würfeln): Schatten werden zum Winter länger, Boden kühler, mehr Wolken. D3D12, D3D11 und Vulkan liefern dieselben Mittelwerte. `he_tests` komplett: 6883 Fälle bestanden, 0 fehlgeschlagen, 21 übersprungen (darin der Himmel-Shader für GL, SPIR-V und HLSL). Hilfe-Audit grün.
- **Not verified:** Metal (elf Zeilen und eine Shader-Zeile ungebaut, CI baut sie). Pass-Zeiten nicht gemessen (eine Multiplikation im Himmel-Shader, sonst nur andere Zahlen). Dämmerung, Nacht und Mond je Jahreszeit nicht angesehen, nur Mittag. Tag-Nacht-Zyklus aus: nur der Farbton wirkt, nicht aufgenommen. Das ausgelieferte Spiel nicht gestartet (gleicher Weg `makeEnvironmentSettings`).
- **Decisions taken:** Sky Tint wirkt nur im Himmel-Pass auf die Atmosphäre (und über sie auf die Wolken), nicht in `skyColor()` selbst. Lichtfarbe: `sunColor` wird vormultipliziert (Himmel, Wolken, Helligkeit), der Extractor gibt dem Geometrie-Licht zusätzlich den reinen Farbton, weil er `sunColor` sonst auf Helligkeit reduziert. Daylight verbiegt `timeOfDay` nur auf der Kopie für den Renderer; die Sterne drehen damit im Winter ungleichmäßig. `syncEnvironmentLights` bleibt unberührt (es schreibt in die gespeicherte Komponente).
- **Decisions suggested, not taken:** Tönung in `skyColor()` ziehen (fünf Ports und jeder Shader, der sie aufruft), falls Nebel und Ambient am Horizont sichtbar vom getönten Himmel abweichen; im Testbild war keine Kante zu sehen.
- **Pending:** 5-7 nach Thema 355 Schritt 11 und den Antworten zu Abschnitt 5, dann 8 und 9.
- **Traps:** OpenGL zeigt außerhalb des Sommers einen dunkleren Boden als D3D/Vulkan. Das ist der GL-eigene Wolkenschatten bei tieferer Sonne, kein Jahreszeit-Fehler: Sommer bei `HE_DUMP_TOD=0.42` zeigt dasselbe, ohne Wolken verschwindet es. Ein Testlauf, während im selben Worktree `git stash` aktiv ist, schlägt in den Quelltext-Pins fehl (`test_culling.cpp`). `HE_DUMP_SEASON` wirkt nur mit `HE_DUMP_SKYTEST`.
- **Next steps:** 1. CI-Ergebnis (macOS/Metal) ansehen. 2. Besitzer-Antworten zu Abschnitt 5 holen. 3. Schritt 5 erst, wenn Thema 355 Schritt 11 im Release-Branch ist; dann `registerWeatherFunctions` (`LandscapeTexGen/main.cpp:1032`) um `MF_Season` ergänzen. 4. Schritt 8 (Laub/Gras ruft `MF_Season`) ist unabhängig davon und kann vorgezogen werden.

## Handoff

- **Topic / step:** Thema 330 (Jahreszeiten), Schritt 8 von 9 (Wiederverwendung: ein Nicht-Landscape-Material nutzt `MF_Season` und die Schnee-Funktion)
- **Branch / commit:** `claude/jahreszeiten-330`, Worktree `F:\hw330`, Build-Baum `F:\hw330b`; Commit und Push siehe `git log`
- **Done:** Neues Engine-Material `Engine/Materials/SeasonLeaves.hasset` (id `{0x604,1}`). Es färbt Laub nach Jahreszeit, lässt es zum Winter ausfallen und nimmt Schnee an, nur über zwei Function Calls (`MF_Season`, `MF_WeatherSnow`). Kein eigener Season- oder Weather-Node, kein eigener Shadercode.
- **Files touched:**
  - `src/HE_Tools/src/MatGen/main.cpp:1475` — `seasonLeavesMaterial()`, `:1532` Parameterliste, `:1824` Eintrag (Index 4); die Prüfung und Pass 2 lösen Engine-Funktionen jetzt auf (`weatherFunctionLoader()`, `:1879` `setEngineContentRoot`)
  - `EditorDeps/EngineContent/Materials/SeasonLeaves.hasset` — neu, vom Tool geschrieben
  - `tests/test_engine_materials.cpp:471` — Fall „Engine season leaves: ...“
  - `src/HE_Editor/EditorApplication.cpp:5943` — `HE_DUMP_SNOWCOVER` für Aufnahmen
- **Verified:** NN-WS03, RTX 4070, Release, versteckte Fenster. Material auf der Testkugel (`HE_DUMP_MATTESTASSET`), D3D12, angesehen (`F:\hw330b\shots\leaves_sheet.png`): Frühling frisches Grün, Sommer genau `LeafColor`, Herbst gelblich, Season 2.6 Löcher im Laub, Winter kahl, Sommer mit `HE_DUMP_SNOWCOVER=1` weiße Kappe oben. Season 2.6 auf D3D11 (Differenz 0.0 zu D3D12) und Vulkan (0.16) gleich. `he_tests` komplett: 6884 bestanden, 0 fehlgeschlagen, 21 übersprungen. Hilfe-Audit grün. CI von Schritt 4: macOS (Metal) und beide Linux-Jobs grün.
- **Not verified:** Metal und das ausgelieferte Spiel mit diesem Material. Kein echtes Laub-Mesh, nur die Testkugel. Der `he_tests`-Lauf enthält die `HE_DUMP_SNOWCOVER`-Zeile nicht (nur der Editor wurde danach neu gebaut, die Zeile wirkt allein im Dump-Modus). Ein Handbuch-Eintrag fehlt: es gibt keine Handbuchseite, die die Wetter-Funktionen aufführt.
- **Decisions taken:** Beispiel ist ein eigenes Engine-Material statt eines Umbaus von Foliage/Gras, damit Thema 363 frei bleibt. Laubfall über Masked + `Leaf Density`, Muster aus Sinus (Engine-Materialien sind texturfrei). Schnee-Slope aus der Welt-Normalen (1 − Y).
- **Decisions suggested, not taken:** Foliage- und Gras-Material von Thema 363 (Schritte 6/7) an dieselbe Verdrahtung hängen.
- **Pending:** 5-7 nach Thema 355 Schritt 11 und den Antworten zu Abschnitt 5, dann 9 (Abnahme).
- **Traps:** `mat_gen` unter Windows schreibt `Water.hasset` anders als eingecheckt (gleiche Größe, andere Bytes; Ursache nicht untersucht, bestand schon vorher): nach dem Lauf `git checkout -- EditorDeps/EngineContent/Materials/Water.hasset`. `matfn_gen` muss vor `mat_gen` laufen, sonst „missing function“. Winter mit `WinterLeaves` 0 macht das Mesh ganz unsichtbar. Der Herbstton auf Grün wirkt oliv, nicht orange (Tint multipliziert). OpenGL zeigt die Kugel dunkler (bekannter GL-Licht-Unterschied), die Löcher sitzen gleich.
- **Next steps:** 1. CI dieses Commits ansehen. 2. Thema 363 auf `seasonLeavesMaterial()` als Vorlage hinweisen. 3. Besitzer-Antworten zu Abschnitt 5, dann Schritte 5-7. 4. Schritt 9.
