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

## Handoff

- **Topic / step:** Thema 330, Schritt 5, Bilder und Messung (Runde 2 nach Fix b17fb525)
- **Branch:** Worktree `../he-seasons`, Build `build-rel`, Basis `claude/project-thread-nec2fg` @ c6a5d941
- **Done:** Pack aller drei Gruppen, Materialien neu, Forest + Mountains nativ und über Seiten, Kosten nativ + Seiten
- **Verified:** Bitvergleiche oben (PIL), Bilder angesehen, Logs ohne Fehler, Witness „shipped asset“ in jedem Lauf
- **Not verified:** andere Backends, Grassland mit dem neuen Material, Seiten auf großem Terrain, Neumal-Kosten beim
  Jahreszeitwechsel; nichts hochgeladen
- **Next steps:** 1. Texturwahl Punkte 1–3 mit Connor. 2. Grassland neu rendern. 3. Neumal-Kosten bei laufender Jahreszeit
  (`World.Environment.fadeSeason`) messen. 4. Andere Backends.
