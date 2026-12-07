# Jahreszeiten: Texturen für Frühling, Herbst, Winter (Thema 330, Schritt 7, Teil „Auswahl“)

Stand `release/0.8.0` @ 35a0ae51, 6.12.2026. Connor hat die Auswahl abgegeben („such selbst passende Texturen
von Poly Haven oder vergleichbaren Quellen“). Hier steht, was ausgewählt ist, woher es kommt und wie es in die
Arrays kommt. Gepackt und hochgeladen ist noch nichts: das braucht Schritt 5 (Jahreszeit-Blöcke im Pack/Builder).

## 1. Was gebraucht wird (aus `docs/seasons-plan-2026-12-04.md` und `LandscapeTexGen/main.cpp`)

* Je Gruppe und gelesener Rolle eine Textur je Jahreszeit; Sommer = die heutigen Arrays (E4). Sand und Schnee
  sind prozedural und haben keine Jahreszeit; Schnee kommt vom Wetter, nicht von der Jahreszeit (E3).
* Rollen mit Jahreszeit: Forest `ForestFloor`, Grassland `Meadow`, Mountains `Grass`, `Dirt`, `Rock` (Plan 3d).
* Format wie bei den Sommer-Varianten: 2048², nahtlos, CC0, je Set Albedo, Normal (OpenGL, Grün = +Y),
  Roughness, AO, Height; drei Varianten (V = 3), Rock nach Hangneigung (v1 mittel, v2 große Flächen, v3 kleine Steine).
* Dateinamen für den Packer: `<Rolle>_<Jahreszeit>_<Map>[_v2|_v3].<jpg|png>` je Gruppe (Plan, Schritt 5).

## 2. Auswahl

**Stand 7.12.2026 (Connor: „Stein ändert sich nicht, Erde färben, Laub statt eigener Texturen“):** nur noch die
Gras-Rollen bekommen eigene Jahreszeit-Texturen (Grassland `Meadow`, Mountains `Grass`, je Frühling/Herbst/Winter).
Fels bleibt Sommer. Erde (Mountains/Grassland `Dirt`/`Bare Soil`, Forest `ForestFloor`/`Roots`) wird im Material per
Jahreszeit-Tönung gefärbt (`kAutoLandscapeSeasonTint`). Das Herbstlaub im Wald ist ein Overlay im Material aus der
schon vorhandenen Slice forest_leaves_02 (Roots v3), nach Welt-Rauschen fleckig verteilt; Decals sind dafür
ungeeignet (nur Deferred/Metal/D3D, nicht in den RVT-Seiten, ein Projektor je Entity). Zusatzblöcke 14 → 6:
BC7 etwa 672 → 288 MB, RGBA8-Master etwa 2,8 → 1,2 GB. Die Tabelle unten ist die alte, volle Auswahl; gültig
ist `PLAN` im Skript (Meadow-Winter jetzt withered_grass statt raked_dirt; dry_decay_leaves färbte die Wiese rostrot, Mountains-Grass-Winter brown_mud_03).


| Gruppe / Rolle | Frühling (v1, v2, v3) | Herbst | Winter |
|---|---|---|---|
| Forest / ForestFloor | forrest_ground_01, forest_leaves_02, Ground037* | forest_leaves_04, leaves_forest_ground, forest_floor | winter_leaves, dry_decay_leaves, forest_ground_06 |
| Grassland / Meadow | leafy_grass, Grass004*, Ground037* | forest_leaves_02, withered_grass, forest_floor | raked_dirt, brown_mud_03, winter_leaves |
| Mountains / Grass | Grass004*, leafy_grass, Grass003* | forest_floor, forest_leaves_02, leaves_forest_ground | withered_grass, raked_dirt, dry_decay_leaves |
| Mountains / Dirt | brown_mud_02, brown_mud_03, forest_ground_05 | forest_leaves_04, park_dirt, leaves_forest_ground | brown_mud, rocks_ground_08, forest_ground_06 |
| Mountains / Rock | mossy_rock, lichen_rock, rock_3 | rock_04, rock_face_04, leaf_scattered_gravel | – (= Sommer) |

`*` = ambientCG, sonst Poly Haven. Die Liste lebt in `scripts/landscape-textures/season_sets.py` (`PLAN`).

* **Rock im Winter fehlt absichtlich**: Fels ändert sich im Winter kaum, der Schnee darauf ist Sache des Wetters.
  Fehlt eine Jahreszeit, gilt Sommer (E4). Spart 3 Slices je Map.
* Varianten innerhalb einer Rolle sind nach ähnlicher mittlerer Helligkeit gewählt (Albedo-Luma, gemessen), wie bei
  den Sommer-Varianten; zwei erste Entwürfe mit Ausreißern (mud_forest Luma 39, rocks_ground_02 mit großem hellen
  Stein, Ground020 blaugrau) sind ersetzt.
* **Stil, offen gesagt:** Poly Haven hat kein frisches grünes Gras. Frühlingsgras kommt von ambientCG (Grass003/004)
  und ist gleichmäßiger, satter Rasen; neben dem eher trockenen Sommerbild wirkt es kräftig. Herbst-Meadow mit
  forest_leaves_02 zeigt beim 2×2-Kacheln ein sichtbares Band. Mountains Grass im Herbst ist Laub statt gelbem Gras
  (kein passendes CC0-Set gefunden). `--match-variants` beim Packen gleicht die Farben der Varianten an.
* Alle 26 Sets haben alle fünf Maps (`stage` legt 210 Dateien an). Ground003 (ambientCG) war Kandidat, hat aber
  keine AO-Karte und ist nicht gewählt.

## 3. Quellen und Lizenzen (alle CC0: polyhaven.com/license, ambientcg.com/license)

| Set | Quelle | Link | Autor | Lizenz |
|---|---|---|---|---|
| `Grass003` | ambientCG | [ambientcg.com/a/Grass003](https://ambientcg.com/a/Grass003) | – | CC0 |
| `Grass004` | ambientCG | [ambientcg.com/a/Grass004](https://ambientcg.com/a/Grass004) | – | CC0 |
| `Ground037` | ambientCG | [ambientcg.com/a/Ground037](https://ambientcg.com/a/Ground037) | – | CC0 |
| `brown_mud` | Poly Haven | [polyhaven.com/a/brown_mud](https://polyhaven.com/a/brown_mud) | Rob Tuytel | CC0 |
| `brown_mud_02` | Poly Haven | [polyhaven.com/a/brown_mud_02](https://polyhaven.com/a/brown_mud_02) | Rob Tuytel | CC0 |
| `brown_mud_03` | Poly Haven | [polyhaven.com/a/brown_mud_03](https://polyhaven.com/a/brown_mud_03) | Rob Tuytel | CC0 |
| `dry_decay_leaves` | Poly Haven | [polyhaven.com/a/dry_decay_leaves](https://polyhaven.com/a/dry_decay_leaves) | Amal Kumar | CC0 |
| `forest_floor` | Poly Haven | [polyhaven.com/a/forest_floor](https://polyhaven.com/a/forest_floor) | eye-candy.xyz | CC0 |
| `forest_ground_05` | Poly Haven | [polyhaven.com/a/forest_ground_05](https://polyhaven.com/a/forest_ground_05) | Charlotte Baglioni | CC0 |
| `forest_ground_06` | Poly Haven | [polyhaven.com/a/forest_ground_06](https://polyhaven.com/a/forest_ground_06) | Charlotte Baglioni | CC0 |
| `forest_leaves_02` | Poly Haven | [polyhaven.com/a/forest_leaves_02](https://polyhaven.com/a/forest_leaves_02) | Rob Tuytel | CC0 |
| `forest_leaves_04` | Poly Haven | [polyhaven.com/a/forest_leaves_04](https://polyhaven.com/a/forest_leaves_04) | Rob Tuytel | CC0 |
| `forrest_ground_01` | Poly Haven | [polyhaven.com/a/forrest_ground_01](https://polyhaven.com/a/forrest_ground_01) | Rob Tuytel | CC0 |
| `leaf_scattered_gravel` | Poly Haven | [polyhaven.com/a/leaf_scattered_gravel](https://polyhaven.com/a/leaf_scattered_gravel) | Dimitrios Savva | CC0 |
| `leafy_grass` | Poly Haven | [polyhaven.com/a/leafy_grass](https://polyhaven.com/a/leafy_grass) | Charlotte Baglioni | CC0 |
| `leaves_forest_ground` | Poly Haven | [polyhaven.com/a/leaves_forest_ground](https://polyhaven.com/a/leaves_forest_ground) | Dario Barresi, Dimitrios Savva | CC0 |
| `lichen_rock` | Poly Haven | [polyhaven.com/a/lichen_rock](https://polyhaven.com/a/lichen_rock) | Rico Cilliers | CC0 |
| `mossy_rock` | Poly Haven | [polyhaven.com/a/mossy_rock](https://polyhaven.com/a/mossy_rock) | Rob Tuytel | CC0 |
| `park_dirt` | Poly Haven | [polyhaven.com/a/park_dirt](https://polyhaven.com/a/park_dirt) | Christopher Melani | CC0 |
| `raked_dirt` | Poly Haven | [polyhaven.com/a/raked_dirt](https://polyhaven.com/a/raked_dirt) | Dario Barresi, Dimitrios Savva | CC0 |
| `rock_04` | Poly Haven | [polyhaven.com/a/rock_04](https://polyhaven.com/a/rock_04) | Rob Tuytel | CC0 |
| `rock_3` | Poly Haven | [polyhaven.com/a/rock_3](https://polyhaven.com/a/rock_3) | Rob Tuytel | CC0 |
| `rock_face_04` | Poly Haven | [polyhaven.com/a/rock_face_04](https://polyhaven.com/a/rock_face_04) | Dimitrios Savva | CC0 |
| `rocks_ground_08` | Poly Haven | [polyhaven.com/a/rocks_ground_08](https://polyhaven.com/a/rocks_ground_08) | Rob Tuytel | CC0 |
| `winter_leaves` | Poly Haven | [polyhaven.com/a/winter_leaves](https://polyhaven.com/a/winter_leaves) | Dimitrios Savva | CC0 |
| `withered_grass` | Poly Haven | [polyhaven.com/a/withered_grass](https://polyhaven.com/a/withered_grass) | Charlotte Baglioni | CC0 |

## 4. Ablauf

```
python3 -I scripts/landscape-textures/season_sets.py download <root>            # 26 Sets, 2k, ~1 GB
python3 -I scripts/landscape-textures/season_sets.py stage <root> <staging>      # 210 Dateien, je Gruppe ein Ordner
python3 -I scripts/landscape-textures/season_sets.py preview <staging> <out.jpg> # Kontaktbogen aller Varianten
```

Danach (wenn Schritt 5 steht) `landscape_tex_gen <out> --pack-group <staging>/<Gruppe> --group <Gruppe> --size 2048`.
Die Dateien liegen nicht in git (wie die Sommer-Quellen); das Skript ist die Quelle.

## 5. Prüfung

* **Packer liest alles:** `landscape_tex_gen` (Release, Linux-Container) mit jeder Gruppe × Jahreszeit, die
  Jahreszeit-Dateien als Sommer-Namen verlinkt (`ForestFloor_Autumn_Albedo.jpg` → `ForestFloor_Albedo.jpg`),
  `--pack-group --size 2048`: 9 von 9 Läufen rc 0, jede Map 2048×2048 erkannt, nur die erwarteten Rollen ohne
  Datei (andere Rollen, Snow, Rock-Winter). 9–14 s je Lauf, 290,8 MB je RGBA8-Array (13 Slices), wie die heutigen.
* **Bilder:** `img-seasons-textures/season-strips.jpg` (je Rolle Sommer | Frühling | Herbst | Winter, v1, 2×2 gekachelt,
  mit der Normal-Map beleuchtet), `season-variants.jpg` (alle drei Varianten), `packed-arrays.jpg` (Slices aus den
  gepackten Arrays gelesen: Orientierung und Reihenfolge stimmen, Platzhalter nur bei Rollen ohne Jahreszeit).
* **Speicher mit dieser Auswahl** (BC7, 5,3 MB je Slice und Map, Rechnung wie Plan 3d): Forest und Grassland
  4 → 7 Blöcke, 22 Slices, je ~350 MB; Mountains 4 → 12 Blöcke (Rock ohne Winter), 37 Slices, ~588 MB statt 636 MB.
  Nicht gemessen, weil Schritt 5 fehlt.

## Handoff

- **Topic / step:** Thema 330 (Jahreszeiten), Schritt 7, Teil Auswahl/Beschaffung. Packen und Hochladen offen.
- **Branch:** `claude/project-thread-nec2fg` von `release/0.8.0` @ 35a0ae51; Schritte 2–4 und 8 liegen auf `claude/jahreszeiten-330`, Schritt 5 und 6 fehlen.
- **Done:** 26 CC0-Sets für 14 Rolle/Jahreszeit-Paare, Skript `scripts/landscape-textures/season_sets.py` (download, stage, preview), diese Doku mit Quellen.
- **Files touched:** `scripts/landscape-textures/season_sets.py` (neu), `docs/seasons-textures-2026-12-06.md`, `docs/img-seasons-textures/*.jpg`.
- **Verified:** Download aller 26 Sets (Poly Haven-Größen gegen die API geprüft); `landscape_tex_gen --pack-group` mit jedem Satz (Abschnitt 5); Bilder angesehen.
- **Not verified:** Bild in der Engine (keine Jahreszeit-Blöcke ohne Schritt 5); kein Backend gerendert; Speicher nicht gemessen; nichts hochgeladen.
- **Decisions taken:** Rock ohne Winter; Frühlingsgras von ambientCG; Dateinamen `<Rolle>_<Jahreszeit>_<Map>[_vN]` wie im Plan.
- **Decisions suggested, not taken:** Plan Abschnitt 5, Punkte 2 und 3 (Mountains-Speicher, neue Array-Ids) bleiben bei Connor.
- **Traps:** ambientCG liefert nur ZIPs (2K-PNG, ~70 MB je Set); Normal heißt dort `NormalGL`, `stage` benennt um. Poly Haven will einen User-Agent.
- **Update 7.12.:** nur Meadow + Mountains Grass mit eigenen Texturen; Fels fix, Erde getönt, Wald-Laub als Material-Overlay (Abschnitt 2).
- **Next steps:** 1. Schritt 5 (Pack/Builder mit Jahreszeit-Blöcken), liest `<staging>/<Gruppe>` aus `stage`. 2. Schritt 6. 3. Packen mit `--compress`, Upload über `content_sync_put` (Connor gibt frei). 4. Vier Jahreszeiten im Bild auf allen Backends.
