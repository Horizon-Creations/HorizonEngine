# Jahreszeiten (Thema 330), Schritt 10: Windows-Hardware, 10.12.2026

NN-WS03 (RTX 4070), Release-Build (MSVC) von `claude/seasons-330-finish` @ 6f8b8c4af. Inhaltlich gleich `release/0.8.0` nach PR #258
(Unterschied zu `origin/release/0.8.0` @ 50472957d: nur `scripts/package_macos.sh`). Build `F:\hw330f`, eigener Deploy `F:\hw330f\deploy\Editor`,
Zeugen headless (`HE_HIDDEN_WINDOW=1`), alle vier Backends auf der RTX (D3D11, D3D12, Vulkan, OpenGL). Vorgeschichte:
`seasons-finish-2026-12-10.md` (Metal), `seasons-landscape-renders-2026-12-06.md`. Skripte: `scripts/seasons-windows-repro/`.

## Ergebnis

| Kriterium | Ergebnis |
|---|---|
| Sommer alt gegen neu, 4 Backends x Mountains / Grassland / Forest (24 Paare, dazu Neu gegen Neu als Rauschboden) | **0 abweichende Pixel in allen 24 Vergleichen** (ganzes Bild, 1280x720, AUTOLAND mit Path und Kieseln), auch Forest (Metal: 1 px um 1 Stufe) |
| Shader-Fehler im Log | keiner: 0 Fehler in allen 36 + 68 + 32 Lauf-Logs der Zeugen (Dump und Flug) |
| Vier Jahreszeiten sehen auf jedem Backend wie Metal aus | ja, Bilder unten; Boden gegen Vulkan (nativ, Mittel \|Δ\| 0..255, Wolken aus): D3D11 / D3D12 0.05-0.08, OpenGL 0.09-0.26 (über RVT-Seiten D3D11 0.14-0.16, D3D12 0.06-0.07, OpenGL 0.08-0.09) |
| RVT-Seiten, Wechsel zur Laufzeit | 17 Seiten auf allen vier; Sommer → Winter mitten im Lauf (`HE_DUMP_SEASONTO=3`) = Lauf, der im Winter startet: **max 0** auf allen vier |
| Kachel-Welt mit RVT, Fernbild, vier Jahreszeiten | läuft auf allen vier, Boden und Fernbild folgen der Jahreszeit (Bilder); **offen:** Fern/Voll-Abweichung größer als auf Metal, siehe unten |

## Wie verglichen wurde

* **Arrays:** Der Dump-Pfad überspringt die SFTP-Probe, es lädt also nichts nach (`Cannot load asset ... T_Landscape_Albedo_Array`, der Boden
  bleibt weiß). `scripts/seasons-windows-repro/fetch.py` holt die neun Arrays (Mountains, Grassland, Forest; 3.2 GB, ~13 MB/s mit Prefetch,
  ohne Prefetch 1 MB/s) vom EngineContent-Server in `deploy\Editor\EngineContent\Textures\Landscape`; Größen gleich den Server-Größen.
  Mountains / Grassland haben 22 Slices (7 Blöcke x 3 + WetGround), Forest 13 (Forest hat keine Season-Blöcke, ein Block je Rolle).
* **Alt:** `deploy\EditorOld` = Kopie des Deploys mit den Materialien von `0c8bb77bf^` (`M_AutoLandscape{,_Forest,_Grassland}`) und Arrays im
  alten Layout (4 x V + 1 = 13 Slices). Die Server-Arrays von früher gibt es nicht mehr (gleiche Namen und Ids überschrieben); `derive_old.py` schneidet
  sie aus den neuen (vier Sommerblöcke + WetGround, die Sommer-Slices sind unverändert). Belegt, dass der alte Lauf wirklich alt war: Vulkan-Log
  „Compressing ... (277 MB RGBA8)“ gegen „(469 MB RGBA8)“ im neuen.
* **Zeuge:** `HE_DUMP_AUTOLAND=1` + `HE_DUMP_AUTOLANDPAINT=1` (Path und Wasser-Kiesel), `HE_DUMP_SEASON`, `HE_DUMP_SEASONTO`, Kamera
  `CAMX=-20 CAMY=315 PITCH=-20 YAW=-90` (Sommer-Paar) bzw. `CAMX=-62 CAMY=316 PITCH=-20 YAW=90`, `TOD=0.55`, `HE_SKY_TIME=30`, Forward,
  90 Bilder. Vier Backends x 3 Gruppen x {neu, alt, neu 2}.
* Wolken: `HE_DUMP_COVERAGE=0` schaltet sie in anderen Jahreszeiten **nicht** aus, denn jede Jahreszeit addiert ihren `cloudOffset`
  (`SeasonSky`). Ohne `HE_DUMP_CLOUDMODE=0` ist ein Winterbild von Lauf zu Lauf verschieden (Vulkan, zwei Läufe: 555 625 px, max 54; D3D12 727 943 px)
  und der Dunstband-Vergleich der Backends sinnlos. Alle Jahreszeiten-Zahlen oben sind mit `HE_DUMP_CLOUDMODE=0`.

## Bilder (`docs/img-seasons-windows/`)

Pro Backend und Gruppe ein Blatt Frühling / Sommer / Herbst / Winter (`<backend>-<gruppe>-seasons.jpg`), Mountains zusätzlich über RVT-Seiten
(`HE_RVT=1`, `HE_RVT_NATIVE_NEAR=0`: `<backend>-mountains-seasons-rvt-pages.jpg`; Seiten gegen nativ Winter Mittel \|Δ\| 7.26 auf allen vier,
Metal Runde 5: 5.7) und die Kachel-Welt aus der Höhe und Augenhöhe (`tile-<backend>-oben|auge-seasons.jpg`). Mountains: Frühling sattes
Grün, Sommer Ocker, Herbst Braun, Winter beige mit dunklem Gras; Grassland Frühling Gelbgrün mit grünen Flecken, Herbst dunkel olivbraun,
Winter dunkel; Forest Boden getönt, Laub im Herbst. Gleiche Muster wie die Metal-Blätter der Runden 5 und 7.

## Kachel-Welt, Fernbild (Flug mit `he_flythrough.py`)

Welt: Kopie des 40-km-Projekts aus Thema 355 (`F:\hw355w\proj40-vk`, 386 Kacheln, `.far` vom 4.12.). **Falle:** dessen Terrain ist an das **Mix**-Material
(`0x4A4`) gebunden, das keine Jahreszeiten kennt; der Boden blieb in jeder Jahreszeit gleich. `set_season.py` schreibt die Jahreszeit in den Sky der
Szenen-Kopie und bindet das Terrain an das Mountains-Material (`0x412`). Ansichten wie Metal Runde 6: „oben“ (38000, 3000, 38000) → (12000, 0, 16000),
„auge“ (20000, 70, 38000) → (25000, 100, 0), Forward, RVT an, Fernbild geladen (Log „the tile world's far image“), 0 Fehler in allen 32 Läufen.

| Boden unter dem Horizont, mittlere Abweichung Vulkan gegen … (0..255) | D3D11 | D3D12 | OpenGL |
|---|---|---|---|
| oben, 4 Jahreszeiten | 0.75-1.33 | 0.59-1.28 | 2.8-5.2 |
| auge, 4 Jahreszeiten | 0.25-0.33 | 0.06-0.12 | 8.0-41.2 |

OpenGL weicht ab, weil sein Boden **Wolkenschatten** bekommt, die die anderen Backends in dieser Szene nicht zeigen (`cloudShadows: true`, Wolken
laufen in Echtzeit): mit Wolkenschatten aus ist OpenGL gegen Vulkan auf „auge“ Winter bei 0.46 (vorher 41.2). Mit der Jahreszeit hat das nichts zu tun.

Fernbild an gegen aus (Definition der Metal-Runde 6: Pixel unter dem Horizont, wo es in irgendeiner Jahreszeit > 2 abweicht), „oben“:

| | Frühling | Sommer | Herbst | Winter |
|---|---|---|---|---|
| D3D11 / D3D12 / Vulkan / OpenGL | 13.8 / 13.7 / 13.6 / 13.8 | 2.4 / 2.3 / 2.3 / 2.3 | 10.7 / 10.6 / 10.5 / 10.7 | 6.2 / 6.2 / 6.0 / 6.0 |
| Metal Runde 7 | 4.4 | 1.8 | 3.7 | 3.4 |

Die vier Backends stimmen untereinander auf 0.3 überein (gleicher Shader-Text für GL / D3D / Vulkan), aber Frühling und Herbst liegen weit über Metal;
im Bild: Boden im Fernbild dunkler als im vollen Material, mit Treppen-Naht an der Atlas-Kante (`tile-*-oben-seasons.jpg`, Frühling / Herbst).
Neu gebacken (`HE_LANDSCAPE_FAR_BAKE_NOW=1`, 100 Regionen in 100 s auf Vulkan) rendert D3D11 „oben“ **bitgleich** zum Lauf mit dem alten `.far`
(alle vier Jahreszeiten, max 0): am `.far` liegt es nicht. Ursache nicht untersucht (andere Welt als bei Metal, Auto-Anteil gegen gemalte
Schichten dieser Welt nicht getrennt).

## Nicht geprüft

* Fernbild-Zahlen „auge“ (fast alles unter der Schwelle: 0 / 287 Pixel, nur D3D11/D3D12 Winter 2.6); Vulkan/OpenGL „auge“ und D3D12 „auge“ Winter mit
  dem neu gebackenen `.far` nicht wiederholt (die Läufe mit dem neuen `.far` dauerten 2-4 min statt 45 s, abgebrochen; „oben“ aller vier ist neu gemessen).
* Pass-Zeiten der Jahreszeiten auf Windows (nicht gemessen), D3D11 Debug-Layer (gibt es dort nicht), Path im Fernbild (bleibt gebacken, außerhalb des Schritts).
* Geschmack (Geschmacksrunde 8 nur auf Connors Wort); Desert hat keine Jahreszeiten.
* Die Kachel-Welt hat nur Mountains (Terrain-Gruppe 0), Grassland / Forest auf Kacheln nicht geflogen.
* Wald-Szene mit echtem Laub-Mesh nicht angesehen.

## Handoff

- **Topic / step:** Thema 330, Schritt 10 (Windows-Hardware)
- **Branch / commit:** `claude/seasons-330-finish`; nur Doku, Bilder und Skripte (`docs/seasons-windows-2026-12-10.md`, `docs/img-seasons-windows/`, `scripts/seasons-windows-repro/`), kein Engine-Code
- **Done:** Sommer alt gegen neu 0 px auf D3D11/D3D12/Vulkan/GL für Mountains, Grassland, Forest; vier Jahreszeiten (nativ, RVT-Seiten, Kachel-Welt mit Fernbild)
  auf allen vier; Live-Wechsel bitgleich; keine Shader-Fehler
- **Verified:** Pixelvergleiche oben (PIL / numpy, `cmp.py`, `xb.py`, `far.py`), Bilder angesehen (Vulkan, D3D12, OpenGL, D3D11 Blätter), Logs ohne `[ERROR]`
- **Not verified:** siehe „Nicht geprüft“; Fern/Voll-Abweichung über Metal (offen, siehe oben)
- **Decisions taken:** alte Arrays aus den neuen abgeleitet (Server hat sie nicht mehr); Wolken mit `HE_DUMP_CLOUDMODE=0` aus; Terrain der Testwelt auf Mountains gebunden;
  Zeugen-Skripte unter `scripts/seasons-windows-repro/` abgelegt
- **Traps:**
  - Dump-Modus lädt keine Arrays nach (SFTP-Probe nur ohne `HE_DUMP_PATH`): vorher von Hand holen (`fetch.py`)
  - `HE_DUMP_COVERAGE=0` genügt in Jahreszeiten ≠ Sommer nicht (Wolken-Offset), Winter ist sonst nicht wiederholbar
  - Das 355-Projekt ist an das Mix-Material gebunden: Boden folgt der Jahreszeit nicht, bis das Terrain auf Mountains gebunden ist
  - OpenGL zeichnet Wolkenschatten auf den Boden, D3D/Vulkan in dieser Szene nicht (Szene `cloudShadows: true`)
  - `he_flythrough.py` mit `--editor <Build>`; PowerShell reicht kein `py - <<'E'` weiter (Parserfehler), Python-Dateien benutzen
- **Next steps:** 1. Ursache der Fern/Voll-Abweichung (Frühling 13.7, Herbst 10.6 gegen Metal 4.4 / 3.7) auf einer Welt, die auch auf Metal läuft, klären
  (gleiche Welt auf beiden Maschinen). 2. Wolkenschatten D3D/Vulkan gegen GL: gewollt oder fehlend? 3. Geschmacksrunde 8 nur auf Connors Wort.
