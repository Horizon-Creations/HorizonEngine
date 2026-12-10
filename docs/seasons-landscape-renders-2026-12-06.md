# Seasons on the landscape: renders and cost (Thema 330, step 5), 6.12.2026

Bilder in `docs/img-seasons-landscape/`. Mac (M5), Metal, Release, `HE_DUMP_AUTOLAND=1` mit
`HE_DUMP_AUTOLANDGROUP`, `HE_DUMP_SEASON`, Kamera `CAMX=-62 CAMY=316 PITCH=-20 YAW=90`, `TOD=0.55`, Forward,
`HE_SKY_TIME=30`, Wolken aus, `HE_RVT=1`. „RVT-Seiten“ = zusätzlich `HE_RVT_NATIVE_NEAR=0`: die 128-m-Witness liegt
sonst ganz im nativen Nahbereich (Radius 156 m) und liest keine Seite. Private `HOME` und `HE_CONFIG_DIR`, damit
Cook-Cache und Config von Connor unberührt bleiben (am Ende geprüft: nichts unter `~/Library/Application Support/
HorizonEngine` neuer als der Start). Arrays und Materialien lagen nur im Deploy-Ordner des Worktrees
(`out/deploy/Editor/EngineContent`, der gewinnt vor dem EngineContentCache).

Stand: Runde 2, Build von `claude/project-thread-nec2fg` @ c6a5d941 (Fix b17fb525: eine Lesung je Rolle, Jahreszeit
nach Welt-Rauschen in ~9-m-Flecken; RVT-Seiten-Views mit seasons). Grassland-Bilder der Jahreszeiten sind noch aus
Runde 1 (Überblend-Material), nur `grassland-control-summer-old-material.jpg` ist neu.

## Was gepackt wurde

`landscape_tex_gen --pack-seasons` aus den RGBA8-Arrays im Cache plus `season_sets.py stage` (26/26 Sets):
Forest und Grassland 7 Blöcke x 3 Varianten + WetGround = 22 Slices (vorher 13), 469 MB je Map;
Mountains 12 Blöcke = 37 Slices, 2,3 GB für die drei Maps. Keine Zeile „repeats summer“ im Pack-Log.
Material `--material --seasons` nach dem Fix: 595 Knoten (Forest/Grassland), 793 (Mountains); vorher 639 / 945.

## Ergebnis Bild (Mittelwert |Δ| je Kanal, 0..255)

| Prüfung | Ergebnis |
|---|---|
| Season 1 neu gegen altes Sommer-Material mit alten Arrays, nativ | bitgleich: Forest, Grassland, Mountains |
| dasselbe über RVT-Seiten | bitgleich: Forest, Mountains |
| Season 0 gegen 3, nativ / Seiten | Forest 31.7 / 31.9, Mountains 32.2 / 29.5 |
| Seiten gegen nativ, Season 0 / 2.5 / 3 | Forest 8.6 / 9.1 / 9.0, Mountains 6.5 / 6.3 / 5.7 |
| zum Vergleich: altes Material, Seiten gegen nativ | Forest 8.4, Mountains 4.4 (Seiten sind weicher) |
| Übergang Forest 2.0 → 2.25 → 2.5 → 2.75 → 3.0 | je Schritt 4.7–5.9 |

**RVT-Seiten stimmen jetzt**: kein Schachbrett, die Seiten zeigen dieselbe Jahreszeit und dieselben Flecken wie
nativ, der Abstand zu nativ ist so groß wie beim alten Material (Auflösung der Seiten). Der Übergang wechselt Fleck
für Fleck (`*-sheet-fade.jpg`): bei 2.25 ist ein Viertel der Fläche Winter, bei 2.75 drei Viertel.

## Was noch auffällt (Texturwahl, kein Code)

1. Mountains Frühling: Fels (mossy_rock/lichen_rock) rotbraun wie der Forest-Fels statt des hellen Sommer-Sandsteins;
   Frühlingsgras sehr flach grün.
2. Grassland Winter (Runde 1): der Erdfleck wird rosa-rötlich (raked_dirt).
3. Forest Frühling: Waldboden blass beige-grün, kaum Struktur.
4. Mountains Winter-Fels bleibt wie geplant Sommer; Gras und Erde wechseln.
5. Die Fleckengrenzen im Übergang sind weich, aber deutlich sichtbar (gewollt: kein Überblenden zweier Fotos).

## Kosten (Forest, `HE_DUMP_GPUTIME=300`, 1280x720, ganzer Frame in ms, Median der Mediane aus 3 Läufen)

| | nativ | RVT-Seiten |
|---|---|---|
| altes Sommer-Material, alte Arrays, Season 1 | 21.87 | 6.09 |
| Jahreszeit-Material, Season 1 | 22.82 (+0.95, +4 %) | 6.18 (+0.09) |
| Jahreszeit-Material, Season 2.5 | 22.81 (+0.94, +4 %) | 6.20 (+0.11) |

Runde 1 (Überblendung, zwei Lesungen im Übergang): 25.0 / 26.6 ms nativ. Der Fix holt das fast ganz zurück; der
Übergang kostet nichts mehr extra. Nicht gemessen: das Neumalen der Seiten, wenn die Jahreszeit um 1/16 weiterläuft.

## Runde 3 (sparsam), 7.12.2026

Build von `claude/project-thread-nec2fg` @ 41af891f: nur Grassland/Meadow und Mountains/Grass haben eigene
Jahreszeit-Texturen (je 3 Blöcke), Fels bleibt Sommer, Erde wird getönt, Wald-Herbstlaub ist ein Overlay aus einer
vorhandenen Slice. Bilder mit Präfix `r3-`, sonst gleiche Aufnahme wie oben. Übergang jetzt Sommer → Herbst (1.0..2.0).

**Mountains-Quelle geändert:** Connors laufender Editor hat am 7.12. um 13:19 den EngineContentCache neu
abgeglichen. Die Mountains-Arrays mit 13 Slices (V = 3), die Runde 1 und 2 nutzten, sind dort weg. Laut Manifest
liegen auf dem Server die 5-Slice-Arrays (V = 1, 111 848 275 Bytes). Als Sommer-Quelle diente eine Kopie gleicher
Größe aus dem Worktree `claude-auto-landscape-material-texturen-` (`EditorDeps/EngineContent/Textures/Landscape`).
Mountains-Zahlen dieser Runde sind deshalb V = 1.

### Größen je Map (RGBA8-Master; GPU-Cook auf Metal = ASTC 4x4, BC7 wird auf dem Mac nicht erzeugt)

| Gruppe | Sommer | Runde 2 (14 Blöcke) | Runde 3 (6 Blöcke) |
|---|---|---|---|
| Forest | 13 Slices, 290.8 MB / ASTC 69 MB | 22 Slices, 492.1 MB / 117 MB | keine Jahreszeit-Slices: 290.8 MB / 69 MB |
| Grassland | 13, 290.8 MB / 69 MB | 22, 492.1 MB / 117 MB | 22, 492.1 MB / 117 MB (unverändert) |
| Mountains | 5 (V=1), 111.8 MB / 27 MB | 37 (V=3), ~776 MB | 8 (V=1), 179.0 MB / 43 MB; mit V=3 wären es 22 Slices = 492.1 MB |

Für alle drei Maps zusammen: Forest 1476 → 872 MB, Mountains bei V=3 ~2330 → 1476 MB, Grassland gleich.

### Bild

| Prüfung | Ergebnis (Mittel |Δ| 0..255) |
|---|---|
| Sommer neu gegen alt, Grassland / Mountains | bitgleich |
| Sommer neu gegen alt, Forest nativ / Seiten | 0.12 / 0.10, max 46: rund 2700 Pixel in Flecken auf dem Waldboden (`r3-forest-summer-diff-vs-old.jpg`), das Laub-Overlay ist im Sommer nicht ganz aus |
| Fels | im Bild unverändert; Rampenband je Kanal auf Helligkeit normiert gegen Sommer: Forest 0.04 / 0.05 / 0.10, Grassland 0.01 / 0.02 / 0.04, Mountains 0.02 / 0.02 / 0.05 (Frühling / Herbst / Winter), der Rest ist Licht und Himmel der Jahreszeit |
| Forest Herbst gegen Sommer, Boden | 23.8; Übergang 1.25 / 1.5 / 1.75 / 2.0: 8.1 / 15.6 / 20.1 / 23.8 |
| Forest Herbst Seiten gegen nativ | 9.2 (altes Material 8.4), Seiten stimmen |

Auffällig:
1. **Forest-Herbstlaub** ist kein Fleckenmuster: im Herbst liegt die gelbe Gras-/Laub-Slice fast über dem ganzen
   Waldboden, die Erdflächen verschwinden. Es liest sich als trockenes Gras, kaum als Laub.
2. **Grassland-Winter** ist jetzt großflächig rostrot (dry_decay_leaves auf der ganzen Wiese), stärker als vorher.
3. Mountains-Frühlingsgras weiter sehr flach hellgrün; Herbst und Winter (beige) gut.
4. Grassland-Frühling: Wiese blass gelbgrün, einzelne kräftig grüne Flecken.

### Kosten (`HE_DUMP_GPUTIME=300`, 1280x720, ganzer Frame, Median aus 3 Läufen, ms)

| | Forest nativ | Forest Seiten | Mountains nativ | Mountains Seiten |
|---|---|---|---|---|
| altes Sommer-Material | 6.35 | 5.92 | 6.49 | 5.41 |
| Jahreszeit-Material, Season 1 | 7.00 | 4.98 | 6.56 | 4.53 |
| Jahreszeit-Material, Season 2 | 7.32 | 5.96 | 6.27 | 4.99 |

Die absoluten Zahlen sind nicht mit Runde 2 vergleichbar: auch das alte Material fiel von 21.9 auf 6.35 ms. Der Mac
lief am Netzteil, ohne Stromsparmodus, und parallel lief Connors Editor. Die Läufe über Seiten streuen um ±1 ms, ein
Unterschied ist dort nicht zu sehen. Nativ kostet Forest +0.65 ms (Sommer) bzw. +0.97 ms (Herbst); Mountains bleibt
gleich.

## Runde 4, 7.12.2026

Build von `claude/project-thread-nec2fg` @ b7262d93: Laub-Overlay im Sommer aus, im Herbst nur in Flecken (etwa halbe
Fläche); Grassland/Meadow Winter v1 = `withered_grass`. Grassland neu gestaged und mit `--pack-seasons` gepackt, alle
drei `--seasons`-Materialien neu geschrieben, Mountains wie Runde 3 (V = 1). Bilder mit Präfix `r4-`.

### Welche Slice liest das Waldlaub?

Rolle Roots (1), Variante v3 (Index 2) = Albedo-Slice 5 des Forest-Arrays. Herausgeschnitten:
`r4-forest-leaf-slice.jpg`, neben der Quelle: `r4-forest-leaf-slice-vs-forest_leaves_02.jpg`. **Die Slice ist
`forest_leaves_02`** (Moos mit verstreutem Laub und Zweigen), also die richtige. Dass es im Bild wie trockenes Gras
aussieht, liegt an Tönung, Kachelgröße und Abstand der Witness (128 m), nicht an einer falschen Slice.

### Bild (Mittel |Δ| 0..255)

| Prüfung | Ergebnis |
|---|---|
| Forest Sommer neu gegen altes Material, nativ | max 1/255 auf 2 Pixeln, sonst bitgleich (Runde 3: max 46 auf ~2700 Pixeln) |
| dasselbe über RVT-Seiten | bitgleich (max 0) |
| Grassland Sommer neu gegen alt | bitgleich |
| Forest Übergang gegen Sommer, Boden: 1.25 / 1.5 / 1.75 / 2.0 | 5.83 / 12.20 / 18.45 / 23.47; Winter 49.80 |
| Forest Herbst Seiten gegen nativ | 9.03 (altes Material 8.4), Seiten stimmen |
| Forest Herbst Runde 4 gegen Runde 3, Boden | 2.53 |
| Grassland Winter Runde 4 gegen Runde 3, Boden | 36.80 (`withered_grass` statt Rost) |

Angesehen (`r4-*-sheet-*.jpg`):
1. Forest Herbst: das Laub kommt jetzt fleckweise (`r4-forest-sheet-fade.jpg`: bei 1.5 einzelne Inseln auf der Erde).
   Bei 2.0 deckt es in dieser Ansicht aber deutlich mehr als die Hälfte der Erdflächen, die Erde bleibt nur in
   Löchern sichtbar. Farbe weiter gelb wie trockenes Gras.
2. Grassland Winter: kein Rost mehr, die Wiese ist blass grau-beige (verdorrtes Gras), der Erdfleck braun.
3. Grassland Herbst gelb-orange, Frühling blass gelbgrün mit grünen Flecken (wie Runde 3).

### Kosten (Forest nativ, `HE_DUMP_GPUTIME=300`, 1280x720, ganzer Frame, Median aus 3 Läufen, ms)

| altes Sommer-Material | Jahreszeit-Material, Season 1 | Season 2 |
|---|---|---|
| 20.07 | 22.16 (+2.09, +10 %) | 22.15 (+2.08) |

Der Mac lag wieder im ~20-ms-Bereich wie Runde 2 (Runde 3: ~6 ms); Connors Editor lief parallel. Herbst kostet
nichts gegenüber Sommer; der Aufschlag des Jahreszeit-Materials ist größer als in Runde 2 (+0.95) und 3 (+0.65).

## Runde 5, 9.12.2026

Build von `claude/project-thread-nec2fg` @ b40e0650 (Auswahl nach Fotos echter Wiesen und Almen, `season_sets.py`).
9 Sets geladen, `stage` 90 Dateien, Grassland (22 Slices) und Mountains (8 Slices, V = 1, Sommerquelle wie Runde 3/4)
mit `--pack-seasons` gepackt, alle drei `--material --seasons` neu, nur im Deploy des Worktrees. `--match-variants 0.85`
wurde wie zuvor mitgegeben, `packSeasons` liest es aber nicht (wirkt nur in `--pack-group`). Bilder mit Präfix `r5-`,
gleiche Aufnahme wie oben; `r5-vergleich-r4.jpg`: oben Runde 4 (Grassland) bzw. Runde 3 (Mountains), unten Runde 5.

| Prüfung (Mittel \|Δ\| 0..255, Boden = untere 320 Zeilen) | Ergebnis |
|---|---|
| Sommer neu gegen altes Material, Grassland / Mountains | bitgleich (max 0) |
| Sommer Runde 5 gegen Runde 4 (Grassland) / Runde 3 (Mountains), auch das alte Material | bitgleich (max 0) |
| Grassland Frühling / Herbst / Winter gegen Runde 4 | 4.58 / 19.74 / 0.00 |
| Mountains Frühling / Herbst / Winter gegen Runde 3 | 26.29 / 56.83 / 0.00 |

Im Bild:
1. **Grassland Frühling** ändert sich kaum (4.6): weiter blass gelbgrün mit kräftig grünen Flecken am Rand. Die neuen
   Sets (Halme durch Altgras) kommen auf 128 m Abstand nicht durch.
2. **Grassland Herbst** ist jetzt khaki-beige statt satt gelb-orange, nah am Sommer; nur an den Rändern ocker.
   Liest sich als trockene Wiese, aber der Unterschied zum Sommer ist klein.
3. **Mountains Frühling** satter, dunkleres Grün statt Hellgrün (Grass002), leicht blaustichig in den Schatten.
4. **Mountains Herbst** dunkel oliv bis ocker-braun statt hellem Beige; deutlich herbstlich, eher dunkel.
5. **Winter** unverändert (bitgleich): Grassland-Winter stand schon so im Plan; bei Mountains wirkt der neue
   `winter_leaves` als v3 nicht, weil die Mountains-Arrays nur eine Variante haben (V = 1).

## Runde 6 (Fernbild), 9.12.2026

Build von `claude/project-thread-nec2fg` @ 271c550e (#242 drin, Fernbild immer im Sommer gebacken, Far-Early-out färbt
den Boden live nach `weather2.z`), Metal, Forward, RVT an. Testwelt: Catania-`StartupScene.before-tiles` durch
`make_world.py … 40000` (far_testworld), beim Öffnen umgewandelt (79 × 79 Kacheln, 2.4 s), Mountains-Season-Material
aus Runde 5 neu geschrieben, Arrays aus Runde 5. Fernbild per `HE_LANDSCAPE_FAR_BAKE_NOW=1`: 100 Regionen in 125 s. Bilder
über `he_flythrough.py` (der Dump-Pfad lädt kein Fernbild), Jahreszeit in der Szene, Tag-Nacht aus, TOD 0.55, je Lauf
frische Config, privates HOME. „oben“ = (38000, 3000, 38000) → (12000, 0, 16000), „auge“ = (20000, 70, 38000) →
(25000, 100, 0). Jeder Lauf hat das Fernbild geladen, Kachelzahl je Ansicht gleich (386 / 567), Bild 0 = Bild 1.

**Gefunden und behoben** (`r6-far-*-ohne-fix.jpg` = vorher): mit RVT blieb das Fernbild in jeder Jahreszeit Sommer, harte
Treppen-Naht an der Atlas-Kante. Der Extraktor rechnete den Faktor richtig (Winter ×2.65 / 2.48 / 3.97), aber der Shader,
der mit RVT den Boden zeichnet, liest nur die Seiten und hat weder Rock Slope/Blend noch den Season-Knoten; der
Umfärbe-Code wurde dort nicht eingesetzt (ohne RVT ging es: Winter-Δ 13.4). Jetzt: Fels-Regel über `weather2.w`
(`PackLandscapeRockRule`, vom Extraktor aus `GiLandscape::autoSlope`), Einsatz für jedes Auto-Landscape-Material (die mit
Wetter-Schnee), ob es greift entscheidet `weather2.z`. Zweiter Fund: der eingebackene Höhenschnee wurde mitgefärbt (im
Frühling cyan, im Herbst beige); er ist die Snow Color des Materials und bleibt jetzt, wo das Fernbild ihr nahe ist.

| Fernbereich, Mittel \|Δ\| Fernbild gegen volles Material (0..255) | Frühling | Sommer | Herbst | Winter |
|---|---|---|---|---|
| oben, ohne Fix | 36.7 | 1.8 | 51.1 | 61.9 |
| oben, mit Fix | 17.3 | 1.8 | 3.6 | 3.3 |
| auge, ohne Fix | 19.2 | 9.0 | 28.3 | 20.1 |
| auge, mit Fix | 10.2 | 4.1 | 7.0 | 9.1 |
| zum Vergleich: Jahreszeit gegen Sommer, volles Material (oben) | 37.0 | 0 | 53.7 | 58.1 |

Fernbereich = Pixel unter dem Horizont, wo Fernbild an/aus in irgendeiner Jahreszeit > 2 abweicht (oben 515 154 px, auge
39 788 px); der Nahbereich bleibt bei 0.00–0.05. Sommer: Kontrolle mit dem alten (Nicht-Jahreszeit-)Material und demselben
`.far` bitgleich (max 0, beide Ansichten). Gegen den Build vor dem Fix: oben max 2 auf 1 118 px, auge max 8 auf 642 px;
zwei Läufe desselben Builds vor dem Fix wichen auf der Augenhöhe schon um 24 392 px ab (Fern-Streaming), das ist Rauschen.

Im Bild (`r6-far-oben.jpg`, `r6-far-auge.jpg`, Spalten Fernbild | volles Material | \|Δ\| ×8):
1. Herbst und Winter passen: keine sichtbare Naht mehr, Rest nur an den Schnee-Rändern.
2. **Frühling** bleibt sichtbar daneben (17.3, vor allem Blau −31). Hier ist das volle Material die Seite, die abweicht:
   sein Frühlingsgras wird mit der Entfernung blaugrün (Augenhöhe, Zeilenmittel von nah nach Horizont: Blau 65 → 148),
   das Sommergras bleibt über dieselben Zeilen bei (169, 152, 100). Die Mips des Frühlings-Slices (4) sind farbstabil
   ((56, 75, 35) auf Mip 0 bis (57, 76, 36) auf Mip 11), das Fernbild folgt dem Slice-Mittel. Die Blauverschiebung kommt
   also aus dem Material-/RVT-Pfad im Frühling, nicht aus dem Fernbild; Ursache offen.
3. Gemalte Schichten (das Erd-F) werden nicht umgefärbt (nur der Auto-Anteil): im Frühling/Herbst steht das F in
   Sommerfarbe im Fernbild, im vollen Material nicht.

GPU-Zeit (`he_perf_capture.py --no-counters`, Ansicht „oben“ als Editor-Kamera, Metal, 2840 × 1528, VSync aus, 2400
Bilder Aufwärmen, 600 gemessen, Fernbild in jedem Lauf geladen, abwechselnd): Sommer p50 10.97 / 10.82 / 10.80 ms,
Winter 10.97 / 10.90 / 10.95 ms, Mittel 10.86 gegen 10.94 ms (+0.08 ms, 0.7 %, im Bereich der Streuung von Lauf zu
Lauf). Winter ändert zusätzlich Sonne, Himmel und Wolken; die Umfärbung selbst ist darin nicht messbar.

Ohne RVT nach dem Fix (Winter, oben): Fernbild an gegen aus 9.9 (vor dem Fix 13.4), Höhenschnee weiß.

## Runde 7 (Frühling blaugrün), 9.12.2026

Offen-Punkt 2 aus Runde 6: das Frühlingsgras des vollen Materials wurde mit der Entfernung blaugrün (Augenhöhe, Zeilenmittel
nah → Horizont: Blau 65 → 148), Sommer nicht. **Ursache: Rauheit, nicht Farbe.** Die Mask-Slices der Runde-5-Arrays
(Mask G = Rauheit) liegen bei 0.94 für Sommergras, aber bei **0.36** für das Frühlingsgras (ambientCG `Grass002`, die
Rauheitskarte ist so dunkel). Unter flachem Blickwinkel spiegelt so ein Boden den blauen Himmel, je weiter weg, desto
mehr; das Fernbild (Albedo-Mittel) hat keinen Glanz, daher die 17.3. Die Sommer-Arrays waren mit `--min-roughness 0.75`
gepackt (`landscape-reflective-displacement-2026-11-04.md`), `--pack-seasons` in Runde 5 ohne. Grassland hat dasselbe in
den Varianten: Meadow Spring v2 0.36, v3 0.46, Winter v2 0.52, v3 0.59.

**Fix:** `landscape_tex_gen --pack-seasons` setzt den Boden 0.75 jetzt selbst, wenn `--min-roughness` fehlt
(`src/HE_Tools/src/LandscapeTexGen/main.cpp`). Mountains und Grassland damit neu gepackt (ohne Flag; Mountains
byte-gleich zu einem Lauf mit `--min-roughness 0.75`), Materialien unverändert, Testwelt und `.far` wie Runde 6.
Frühlingsgras-Slice danach G 191 (0.75).

| Fernbereich, Mittel \|Δ\| Fernbild gegen volles Material | Frühling | Sommer | Herbst | Winter |
|---|---|---|---|---|
| oben, Runde 6 | 17.3 | 1.8 | 3.6 | 3.3 |
| oben, Runde 7 | 4.4 | 1.8 | 3.7 | 3.4 |
| auge, Runde 6 | 10.2 | 4.1 | 7.0 | 9.1 |
| auge, Runde 7 | 7.1 | 4.1 | 6.9 | 9.1 |

Frühlingsgras Augenhöhe nah → Horizont jetzt (82, 118, 56) → (84, 124, 79), Blau 56 → 79 statt 65 → 148. Volles
Material gegen Runde 6: Sommer und Herbst bitgleich (0 px), Winter 3 / 3 217 px bis 9 Stufen (Streaming-Rauschen der
Augenhöhe, Winter-Gras liegt mit 0.81 über dem Boden), Frühling ändert sich überall (max 64 / 82). Sommer-Kontrolle mit
dem ausgelieferten Material bitgleich (max 0). Bögen: `r7-far-oben.jpg`, `r7-far-auge.jpg`.

GPU-Zeit (wie Runde 6, Frühling, oben, abwechselnd, Fernbild in jedem Lauf geladen): Runde-5-Arrays p50 16.17 / 16.03 /
16.21 ms, neu 16.21 / 16.00 / 15.90 ms, Mittel 16.14 gegen 16.04 ms. Kein Unterschied (nur Texturinhalt geändert).

## Handoff

- **Topic / step:** Thema 330, Schritt 5, Bilder und Messung, Runde 4 (b7262d93)
- **Branch:** Worktree `../he-seasons`, Build `build-rel`, `claude/project-thread-97vhb3` = nec2fg @ b7262d93 + Doku
- **Done:** Grassland neu gepackt, drei Materialien neu, Forest + Grassland je 4 Jahreszeiten, Forest Sommer → Herbst,
  Forest Herbst über Seiten, Laub-Slice geprüft, Forest-Kosten nativ
- **Verified:** Sommer-Bitvergleiche (PIL), Slice 5 = `forest_leaves_02` (aus dem Array geschnitten), Bilder
  angesehen, Logs ohne Fehler, kein he-seasons-Editor läuft mehr
- **Not verified:** andere Backends, Mountains (unverändert seit Runde 3), Kosten über Seiten, Neumal-Kosten beim
  Jahreszeitwechsel; nichts hochgeladen
- **Next steps:** 1. Herbst-Laubanteil kleiner (bei 2.0 sieht es nach > 50 % aus) oder eigene Laub-Tönung, damit es
  nicht als Gras liest. 2. Warum +2.1 ms statt +0.65..0.95 ms: Shader-Kosten der Fleckenmaske prüfen (Profil).
  3. Mountains-Quelle (V=1 Server vs. V=3 lokal) mit Connor klären.
- **Runde 5 (9.12., b40e0650):** Grassland + Mountains neu gepackt und gerendert, Sommer bitgleich (Abschnitt oben).
  Offen: Grassland-Frühling/-Herbst setzen sich kaum vom Sommer ab; Mountains-Winter-v3 wirkt erst mit V = 3.
  Gerendert mit privatem HOME und `HE_CONFIG_DIR` je Lauf (Env-Kopf oben); nichts hochgeladen.
- **Runde 6 (9.12., 271c550e + Fix):** Fernbild-Umfärbung mit RVT repariert (`MaterialShaderLibrary.cpp` Far-Early-out,
  `LightPacking` `PackLandscapeRockRule`, `RenderExtractor.cpp` Fels-Regel), `test_material_graph` 124/124. Verifiziert
  Metal mit und ohne RVT, GPU-Zeit S1/S3; nicht: Vulkan/D3D (nur SPIR-V-Compile im Test), he_tests komplett; der Test
  läuft ohne RVT, der RVT-Bodenshader selbst ist nicht darin. Offen: Frühlingsgras im vollen Material wird in der
  Ferne blaugrün (Ursache), gemalte Schichten folgen der Jahreszeit im Fernbild nicht. Falle: jeder Build kopiert
  `EditorDeps/EngineContent` in den Deploy und überschreibt das Jahreszeit-Material (danach wieder hineinkopieren).
- **Runde 7 (9.12., f2e1d636 + Fix):** Frühling-Blaugrün = Rauheit 0.36 im Season-Pack; `--pack-seasons` floort jetzt
  auf 0.75 (`LandscapeTexGen/main.cpp`). Frühling 17.3 → 4.4 (oben). Verifiziert Metal mit RVT, GPU-Zeit; neu gepackte
  Arrays liegen nur im Scratch/Deploy des Worktrees, nichts hochgeladen. Zum Ausliefern: Arrays mit dem neuen Werkzeug
  packen (Forest wurde nicht neu gepackt; seine Runde-4-Arrays haben dasselbe Problem, wenn eine Season-Karte < 0.75 ist).
