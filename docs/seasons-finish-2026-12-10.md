# Jahreszeiten (Thema 330): Abschluss, 10.12.2026

Schritte 5, 6, 7 und 9 auf `claude/seasons-330-finish` (von `release/0.8.0`). Vorgeschichte: `seasons-plan-2026-12-04.md`,
`seasons-landscape-renders-2026-12-06.md` (Runden 1-7), `seasons-textures-2026-12-06.md` (Auswahl und Staging).

## Gefunden und behoben

1. **Kiesel im Season-Material** (`AutoLandscapeMaterial.cpp`, `layer`): Der Water-Layer liest WetGround, die letzte Slice des
   Arrays. Mit Season-Blöcken liegt sie bei Block `blocks` (V = depth / blocks). Gelesen wurde aber Rolle 4, das ist ein
   Season-Block (Mountains/Grassland zeigten Frühlingsgras statt Kieseln); bei Forest lag der Index hinter den Rollentabellen.
   Test: Kiesel-Slice je Gruppe (`test_landscape_groups.cpp`, Seasons-Fall).
2. **Material-Instanz auf der Kachel-Landschaft** (`RvtLandscapeTiles.cpp`, `groundGraphSource`): Eine Instanz hat keinen
   eigenen Graph. `tileGroundKey` las sie als „kein Graph“, die RVT blieb untätig, und der Boden zeichnete den kopierten
   RVT-Shader ohne Seiten (flach weiß). Jetzt der Graph des Parents (bis 8 Stufen), Werte und Static Switches der Instanz
   obendrauf. Dasselbe gilt für den Ersatz-Shader des Extraktors, den Season-Schlüssel und die GI-Jahreszeit
   (`RenderExtractor.cpp`, `seasonLayoutOf`). Test „Tile RVT: a material instance …“.
3. **Gemalte Schichten im Fernbild** (`MaterialShaderLibrary.cpp`, Far-Early-out): Bisher wurde nur der Auto-Anteil
   umgefärbt. Jetzt folgt auch gemaltes Grass (Gewichtsseite 0 G, gleiche Rolle, gleicher Faktor) und gemalte Erde
   (B: Dirt ist in jeder Gruppe mit Jahreszeiten getönt; `kAutoLandscapeSeasonTint` nach den MF_Season-Gewichten aus
   `weather2.y`). Rock bleibt. Path (Seite 1, Dirt zum Ton gezogen) bleibt wie gebacken: bewusst so entschieden.

## Ausgeliefert

* `EditorDeps/EngineContent/Materials/M_AutoLandscape{,_Grassland,_Forest}.hasset` = `landscape_tex_gen … --material --seasons
  --group G`. Desert hat keine Jahreszeiten und bleibt bytegleich. Die Tests nageln die Season-Variante fest.
* Server `Textures/Landscape/`: `T_Landscape_{Albedo,Normal,Mask}_Array` (Mountains) und `T_Landscape_Grassland_*`, je 22 Slices
  (7 Blöcke x V 3 + WetGround), RGBA8, 492 MB, gleiche Namen und Ids wie bisher. Arrays und Material gehören zusammen.
* Die Debug-Ansichten des Dump-Zeugen bauen mit Jahreszeiten (sie lesen dieselben Arrays).

## Gemessen (Metal, M5, Release)

| Prüfung | Ergebnis |
|---|---|
| Sommer, Season-Material gegen ausgeliefertes, AUTOLAND mit Path und Kieseln | Mountains 0 px, Grassland 0 px, Forest 1 px um 1 Stufe |
| RVT mit Instanz (`HE_RVT=1`, Mountains, Winter) | aktiv nach 3 Ticks, 17 Seiten |
| Live-Wechsel Sommer → Winter (`HE_DUMP_SEASONTO=3` nach der Hälfte) | Endbild = Lauf, der im Winter startet: max 0 |
| Neu-Malen nach dem Wechsel | 17 Seiten, 1 je Bild (alle ≥ 1 km: `setWidePageMeters(1000)` erlaubt eine weite Seite je Bild; kleinere 8 je Bild), Bild 18 ms, danach ~8 ms |
| Fernbild, gemaltes Grass (das F der Runde-6-Welt), max \|Mittel Fernbild − volles Material\| | Frühling 80.7 → 26.6, Herbst 59.9 → 17.0 (Auto-Boden daneben: 21.6 / 13.8, gleicher Horizont-Abstand) |
| Fernbild, Kanal 2 (Ring am Berg = gemalte Erde) | Frühling 5.9 → 2.3, Herbst 7.0 → 1.9 |

Vergleich „vorher“ = Bilder der Runden 6/7 (`/private/tmp/…/626938719008/scratchpad/flyout-r6final`), gleiche Welt, gleiche
`.far`, gleiche Kamera „oben“.

## Handoff

- **Topic / step:** Thema 330, Schritte 5, 6, 7, 9
- **Branch / commit:** `claude/seasons-330-finish`, PR gegen `release/0.8.0`
- **Done:** Jahreszeiten-Material ist Standard für Mountains, Grassland und Forest; Arrays mit Season-Blöcken auf dem Server;
  Wechsel malt RVT, Fernbild und GI neu; Instanzen auf der Kachel-Landschaft gehen mit RVT.
- **Verified:** he_tests (voller Lauf, siehe PR), Bildvergleiche oben, `content_sync_put verify` nach dem Upload.
- **Not verified:** D3D11/D3D12/Vulkan/GL auf Hardware (kein Windows hier; Shader werden im Test für alle Backends gebacken).
  Geschmack: Grassland Frühling/Herbst liegen nah am Sommer, Mountains Winter v3 (Bilder in den Runden-Docs, Connor entscheidet).
- **Decisions taken:** gleiche Array-Namen und Ids (Arrays und Material gehen zusammen raus); Path im Fernbild bleibt gebacken.
- **Traps:**
  - `HE_RVT=1` auf dem AUTOLAND-Zeugen ohne Instanz-Fix ergab weißen Boden.
  - Ein Rebuild kopiert EditorDeps über die EngineContent des Builds.
  - `he_flythrough.py` nimmt standardmäßig `out/deploy/Editor`; `--editor` auf den Build setzen.
  - `far_testworld.py` malt das F in Kanal 1, das ist für das Auto-Landscape gemaltes Grass, nicht Dirt.
  - Die Mix-Arrays (`--mix --from`) dürfen nicht aus Season-Arrays neu gebaut werden (V wäre falsch).
  - Alte Engine-Builds mit den neuen Arrays lesen falsche Slices (V = 22 / 4).
- **Next steps:** 1. Windows-Schritt auf NN-WS03: Sommer bitgleich und vier Jahreszeiten auf D3D11/D3D12/Vulkan/GL.
  2. Geschmacksrunde 8 nur auf Connors Wort.
