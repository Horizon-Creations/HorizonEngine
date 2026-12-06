# Seasons on the landscape: renders and cost (Thema 330, step 5), 6.12.2026

Bilder in `docs/img-seasons-landscape/`. Mac (M5), Metal, Release, `HE_DUMP_AUTOLAND=1` mit
`HE_DUMP_AUTOLANDGROUP`, `HE_DUMP_SEASON`, Kamera `CAMX=-62 CAMY=316 PITCH=-20 YAW=90`, `TOD=0.55`, Forward,
`HE_SKY_TIME=30`, Wolken aus, `HE_RVT=1` wenn nicht anders genannt. Private `HOME` und `HE_CONFIG_DIR`, damit
Cook-Cache und Config von Connor unberührt bleiben. Arrays und Materialien lagen nur im Deploy-Ordner des Worktrees
(`out/deploy/Editor/EngineContent`, der gewinnt vor dem EngineContentCache).

## Was gepackt wurde

`landscape_tex_gen --pack-seasons` aus den RGBA8-Arrays im Cache plus `season_sets.py stage` (26/26 Sets):
Forest und Grassland 7 Blöcke x 3 Varianten + WetGround = 22 Slices (vorher 13), 469 MB je Map;
Mountains 12 Blöcke = 37 Slices, 2,3 GB für die drei Maps. Keine Zeile „repeats summer“ im Pack-Log.
Material mit `--material --seasons`: 639 (Forest/Grassland) bzw. 945 Knoten (Mountains).

## Ergebnis Bild

| Prüfung | Ergebnis |
|---|---|
| Season 1 mit neuem Material und neuen Arrays gegen altes Sommer-Material mit alten Arrays | bitgleich (Forest, Grassland max 0; Mountains max 1/255) |
| Season 0 gegen 3 (Empfindlichkeit) | Forest mittl. 31.7/255, Mountains 32.2/255 |
| Übergang 2.0 → 2.25 → 2.5 → 2.75 → 3.0 (Forest) | gleichmäßig, je Schritt 4.9–5.1/255 |
| Season 2.5 RVT an gegen RVT aus (Standard-Einstellungen) | bitgleich, Forest und Mountains |

Die letzte Zeile beweist wenig: die Witness-Landschaft (128 m) liegt ganz im nativen Nahbereich (Radius 156 m),
die RVT-Seiten werden im Bild nicht gelesen.

## Was falsch aussieht

1. **RVT-Seiten lesen die Jahreszeit-Arrays falsch** (`HE_RVT_NATIVE_NEAR=0`, `rvt-pages-*.jpg`): Fels auf der Rampe
   wird ein weißgraues Schachbrett, der gelbe Grasfleck wird dunkler Waldboden, auch bei Season 1. Season 0 gegen 3
   unterscheidet sich dort nur um 18.6/255. Das Bild mit Jahreszeit-Material ist **bitgleich** zu dem mit altem
   Sommer-Material auf denselben Jahreszeit-Arrays (`rvt-pages-sheet-oldmat-vs-seasonmat.jpg`): der Seiten-Pfad
   rechnet offenbar weiter mit V = Tiefe / 4 statt Tiefe / Blöcke. Altes Material mit alten Arrays über Seiten ist
   richtig (`rvt-pages-forest-pages-summerold.jpg`). Ursache nicht gesucht.
2. Mountains Frühling: der Fels (mossy_rock/lichen_rock) sieht aus wie der Forest-Fels, rotbraun statt des hellen
   Sommer-Sandsteins; Frühlingsgras sehr flach und gleichmäßig grün.
3. Grassland Winter: der Erdfleck wird rosa-rötlich (raked_dirt).
4. Forest Frühling: der Waldboden ist blass beige-grün, fast ohne Struktur.
5. Mountains Winter-Fels fällt wie geplant auf Sommer zurück; Gras und Erde wechseln.

## Kosten (Forest, `HE_DUMP_GPUTIME=300`, 1280x720, Median von 3 Läufen, ms ganzer Frame)

| | RVT an | RVT aus |
|---|---|---|
| altes Sommer-Material, alte Arrays, Season 1 | 21.9 (ein Ausreißer 41.6) | 21.7 |
| Jahreszeit-Material, Season 1 | 25.0 | 25.0 |
| Jahreszeit-Material, Season 2.5 | 26.6 | 26.8 |

Schon ganz im Sommer kostet das neue Material +3.2 ms (+15 %), im Übergang +4.9 ms (+22 %). Erwartet war bei
ganzer Jahreszeit fast nichts (B wird nicht gelesen). Nicht untersucht, woher.

## Handoff

- **Topic / step:** Thema 330, Schritt 5, Bilder und Messung
- **Branch:** Worktree `../he-seasons`, Build `build-rel`, Basis `claude/project-thread-nec2fg` @ 84aa52ded
- **Done:** Pack aller drei Gruppen, Materialien, 36 Bilder inkl. Kontaktbögen, Kostenmessung
- **Verified:** Bitvergleiche oben (PIL), Bilder angesehen, Logs ohne Fehler, Witness-Zeile „shipped asset“ in jedem Lauf
- **Not verified:** andere Backends, Grassland-Übergang, RVT-Seiten im echten großen Terrain, nichts hochgeladen
- **Next steps:** 1. Seiten-Pfad (RVT-Write) auf den Jahreszeit-Block-Aufbau bringen, Witness `HE_RVT_NATIVE_NEAR=0`.
  2. Die +3 ms bei ganzer Jahreszeit finden (If/Lerp auf B, Season-Funktion je Layer?). 3. Texturwahl Punkte 2–4 mit Connor.
