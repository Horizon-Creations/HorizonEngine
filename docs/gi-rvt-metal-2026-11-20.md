# GI-Reflexionen: Himmels-Bake einmal je Frame, Landschaftsfarbe aus der RVT (Metal, 2026-11-20)

Referenz für den Windows-Nachzug (D3D11, D3D12, Vulkan). Bilder in `docs/gi-rvt-metal-2026-11-20/`
(Metal); Windows-Bilder der Schritte 2-3 in `docs/gi-rvt-windows-2026-11-30/`.

## 1. Himmels-Cubemap der Reflexionen (Commit 16335996d)

**Befund (Catania, M5, 3200 x 1800, Detailmodus, GI-Reflexionen an, 2 Bounces):** Die Reflexions-Himmels-Cubemap
(`EncodeSkyReflCube`, voller Himmels-Shader mit Wolken) kostete ~9,5 von 11-12,6 ms GPU. Die Traces selbst:
0,24 ms (Szene) + 0,75 ms (Wasser). Sie wurde in **jedem** `EncodeGIReflections` gebacken, im Deferred-Frame mit
Wasser also zweimal, je 2 Flächen 512². Darum änderten Qualitätsstufe und Bounces die Kosten kaum.
Messung: `HE_GIREFL_SKY=0` (Bake aus) -> GPU 3,4 ms.

**Änderung:** höchstens einmal je Frame (`m_skyReflThisFrame`, im Frame-Start zurückgesetzt), eine Fläche 256²
je Frame (ganze Cube alle 6 Frames). `kSkyReflCubeSize` = 256, `kSkyReflFacesPerFrame` = 1 in Metal **und** OpenGL.

| Variante (Metal) | GPU ms | Reflections ms |
|---|---|---|
| vorher (2x je Frame, 512², 2 Flächen) | 11,0-12,6 | 5,1 + 5,4 Wasser |
| 1x, 512², 2 Flächen | 8,50 | 5,35 |
| 1x, 512², 1 Fläche | 6,33 | 2,66 |
| 1x, 256², 2 Flächen | 5,84 | 2,58 |
| **1x, 256², 1 Fläche (übernommen)** | **4,5-5,2** | **1,4** |

Bild: `1-skycube-vorher.png` / `2-skycube-nachher.png` (Spiegel-Zeuge, praktisch gleich).
Der Detailmodus trennt jetzt `GBuffer`, `Reflections`, `SSRComposite`, `WaterRefl` (vorher alles unter "SSAO").

## 2. Landschaftsfarbe im GI-Treffer aus der RVT

**Befund:** Ein GI-Reflexionsstrahl, der die Landschaft trifft, kennt nur Mittelfarben je Schicht (Auto: Gras, Erde,
Fels, Schnee nach Neigung/Höhe; gemalt: Layer-Mittel nach Gewichtung). Keine Textur, daher "flach / ohne Farbe"
im Spiegel, auf **allen** Backends. Ohne residentes Albedo-Array fällt es auf Weiß zurück.

**Änderung (Metal, HW- und SW-Kern):** Wird die Landschaft gerade aus der RVT gezeichnet (`m_rvtSwaps`), liest der
Treffer die Seiten: `giRvtAlbedo` (Seitenmathe aus `RvtLookup.h`, Mip aus dem Footprint
`(|Pw-cam| + dist) * 1.155 / texH + dist * rough²` (GGX-Alpha; ein Spiegel weitet nichts), Tabelle fällt selbst auf gröbere Seiten zurück, Bit 23 = kalter
ASTC-Pool). Daten: `GiLandscape::terrainEntity` (Extraktor), `GILandGpu::rvtA/rvtB` = `RvtVolumeA/B` des Consumers
(aus `graphParamNames`/`shaderParamData`), Bindung: Tabellen Textur 13..16, heißer Pool 17, kalter Pool 18.
Kein Treffer in der Volume oder keine Seite -> die alten Mittelfarben.

**Nachweis:** Zeuge `HE_DUMP_RVTDRIVER_MIRRORSHOT=<prefix>` (mit `HE_DUMP_AUTOLANDMIRROR=1 HE_DUMP_GIREFL=1`, RVT an):
`<prefix>.own.bmp` (Tausch pausiert = Mittelfarben) gegen `<prefix>.rvt.bmp` (Seiten). `5-gi-rvt-nachweis-magenta.png`:
mit `giRvtAlbedo` fest auf Magenta sind alle Bodentreffer in beiden Spiegeln und den Pfützen magenta (Pfad greift).
`3-gi-mittelfarben.png` / `4-gi-rvt-seiten.png`: in dieser kleinen, gleichmäßigen 128-m-Zeugenszene bei flachem Licht fast
gleich (Spiegel-Boden RGB 34,7/31,1/22,9 gegen 35,3/31,4/23,0); der Unterschied zeigt sich an strukturierter Landschaft.
Kosten in Catania: GPU 4,49 ms, Reflections 1,42 ms (wie ohne).

**Nachtrag "immer noch eine Farbe" (gleicher Tag):** Drei Ursachen, alle gefunden.
1. Mip-Wahl: der Footprint weitete mit `dist * rough * 0.5` (Spiegel 0,05: 0,5 m je Pixel bei 20 m). Jetzt GGX-Alpha
   `dist * rough²` (09d0baf2c).
2. Reflexionsqualität 1 (Medium) tract in halber Auflösung + Blur: halbiert das Detail (Maß unten 0,076 -> 0,150 bei Qualität 2).
3. Hauptursache: die Seiten selbst. Der Ring schrumpfte mit dem Texel, die Rückmeldung war unbegrenzt, und der alte Zeuge
   renderte vor der Aufnahme keine Frames (keine Rückmeldung): in jeder Entfernung kam ~4-6 cm an, egal welcher Texel.
   Jetzt: Abstandsbänder der Rückmeldung aus der Pixelgröße (`nativeNearRadius() * 2^m`, Stufe 0 bei 1,6 cm bis ~15 m),
   Texel bis 1,6 cm, Seitentabelle seitenweise gepflegt (`RvtManager::refreshSubtree`, Test gegen `resolve()`), Schlüssel-
   breite (11 Bit) und 2048-Seiten-Deckel in `attach()`, Hash-Slot mit Frame-Phase gesalzen. Zeuge rendert 120 Frames aus
   der Spiegel-Kamera vor der Aufnahme.

Maß: mittlere Helligkeitsdifferenz benachbarter Pixel (Detail), Zeuge Qualität 2, nach den Fixes:

| | Boden direkt | Spiegel |
|---|---|---|
| eigenes Material (Spiegel: Mittelfarben) | 0,711 | 0,013 |
| RVT 25 cm | 0,093 | 0,181 |
| RVT 6,3 cm | 0,312 | 0,294 |
| RVT 1,6 cm | **0,781** | 0,294 |

Bilder `6-rvt-1.6cm.png`, `7-rvt-6.3cm.png`, `8-rvt-25cm.png`, `9-eigenes-material.png`. Catania-Kopie bei 1,6 cm (11 Mips,
Stufe 0 bis 14 m): Treiber p50 0,16-0,19 ms CPU; beim schnellen Flug (`HE_PERF_CAM_FLY=0.15`) einzelne Frames bis 48 ms
durch das Malen (bis 45 ms für 8 Seiten in einem Frame), nicht durch die Tabelle. "Pages per frame" senken glättet das;
ein Zeitbudget für das Malen fehlt noch.

**Nachtrag "die richtige RVT-Stufe im Spiegel" (nach dem Merge in RVT 2.0):** Footprint jetzt
`(|Pw-cam| + dist) * rvt.x * giRvtStretch(rd, hitN) + dist * rough²`. `rvt.x` = Radiant je **Bildschirm**pixel aus der
echten Projektion (nicht mehr 60° fest und nicht die Trace-Größe: Qualität 0/1 lasen 1-2 Stufen zu grob), `giRvtStretch` =
die Streckung im Welt-XZ wie die größte Ableitung des Rasterisierers (1/cos des Einfalls, mal XZ-Anteil der Streckrichtung,
Klippe von oben streckt nach oben). Treffer melden ihre Wunschseite in die Rückmeldung (`buffer(7)`, jede 16. Spur, gleiche
Hash-Formel wie RvtLookup.h). Zeugen-Schalter: `HE_GI_RVT_MAP=1` (Spiegel zeigen die Stufenfarben unbeleuchtet in der
normalen Ansicht; die Virtual-Texture-Ansicht zeichnet unbeleuchtet, dort zeigt ein Spiegel nur seine Grundfarbe),
`HE_GI_RVT_FEEDBACK=0` (A/B). Ergebnis: HW- und SW-Kernel, Qualität 0/1/2 wählen dieselben Stufen, gleich dem Boden in
direkter Sicht beim gleichen Weg. Spiegel-Detailmaß fällt 0,27 -> 0,11: vorher bis ~3 Stufen feiner als der Boden selbst
(Streifung/Flimmern), jetzt wie der Rasterisierer. Rückmeldung aus Treffern: im Zeugen (128 m und 1024 m) keine
Stand-in-Streifen mit und ohne, die Spiegel lesen dort grobe Stufen, die der Kameraring schon hält.

## 3. Windows-Nachzug (D3D11/D3D12/Vulkan, NN-WS03, 2026-11-30)

Vier Schritte, je ein eigenes Doc (`docs/gi-rvt-windows-baseline-2026-11-30.md`,
`-skybake-2026-11-30.md`, `-rvtalbedo-2026-11-30.md`, `-d3d11-2026-11-30.md` — Details,
Kommandos und volle Handoffs dort).

**Schritt 1 (Baseline, kein Code):** keine Catania-/Spiegel-Szene auf NN-WS03 — Ersatz
`Downloads/Test` + `docs/perf-audit/scenes/landscape.hescene` (fast leer, GPU-Frame
0,7-1,2 ms; absolute ms nicht mit Catania vergleichbar). D3D12 bäckt die Cube **innerhalb**
des `GIRefl`-Scopes (kein eigener Pass), Vulkan hat einen eigenen `SkyRefl`-Pass. Beide aus
dem Code UND aus dem rohen `frames[i].gpu`-Dump bestätigt: Bake läuft genau **einmal** je
Frame, kein Wasser-Doppeltrace (anders als Metal — D3D12/Vulkan führen Wasser schon als
Transparenz durch denselben einen GI-Prepass+Trace).

**Schritt 2 (Sky-Bake 256²/1 Fläche):** `k_skyReflSize`/`kSkyReflCubeSize` 512→256,
`*FacesPerFrame` 2→1 (D3D12Renderer.cpp:9469-9470, VulkanRenderer.h:1331,1346). Kein
Frame-Start-Reset-Flag (Metals `m_skyReflThisFrame`) — die Prämisse dafür (zweiter
Wasser-Trace) existiert hier nicht, erneut per Dump-Zählung bestätigt.

| Backend | Pass | vorher (512²/2) | nachher (256²/1) |
|---|---|---|---|
| D3D12 | GIRefl (Bake+Trace) | 0,620 / 0,608 ms | 0,360 / 0,359 ms |
| D3D12 | GPU-Frame | 1,117 / 1,104 ms | 0,852 / 0,856 ms |
| Vulkan | SkyRefl (reine Bake) | 0,354 / 0,352 ms | 0,078 / 0,076 ms |
| Vulkan | GPU-Frame | 1,034 / 1,016 ms | 0,745 / 0,805 ms |

Vulkans reine Bake-Kosten fallen um 78 %, GPU-Frame auf beiden Backends um 23-24 %.
Spiegel-Zeuge (Himmel+Wolken, `HE_DUMP_AUTOLANDMIRROR`-Panel) vorher/nachher: max.
Pixeldifferenz 4/765 (D3D12) bzw. 6/765 (Vulkan) über 2880 Pixel — Rauschniveau, derselbe
Himmel. **Keine Bilder verfügbar:** Schritt 2 behauptete, `before/afterclouds-{D3D12,Vulkan}.png`
seien ans Thema angehängt (auch in `docs/gi-rvt-windows-skybake-2026-11-30.md:60`), das ist
falsch — weder im Hive-Dateianhang des Themas (geprüft per `hive_read_topic`/`hive_file`)
noch irgendwo im Worktree oder dessen Scratch-Verzeichnissen liegt ein solches Bildpaar.
Reproduzieren hieße Schritt 2 wiederholen (Konstanten zurücksetzen, neu bauen, Zeuge
aufnehmen, zurücksetzen, neu bauen) — außerhalb des Umfangs dieses Paket-Schritts. Beleg
bleibt die Pixeldifferenz-Tabelle oben.

**Schritt 3 (RVT-Landschaftsfarbe, D3D12+Vulkan):** `giRvtAlbedo`/`giRvtStretch` aus der
aktuellen Metal-Quelle (nicht aus dem älteren Schritt-Text) nach `kGiReflCSHLSL`
(`HlslSources.h`, geteilt mit D3D11 und generiert als `gi_refl_hw.hlsl`) und
`gi_refl.comp`/`gi_refl_hw.comp` (Vulkan) portiert. `GILandGpu`/`GiLand` 192→224 Byte
(`rvtA`, `rvtB`). Neuer Helper `matFindRvtVolumeParams` (`RvtSplit.h`) löst den
RVT-Konsumenten auf (Metals Inline-Lambda bleibt auf macOS bestehen, nicht hier angefasst).
Mip-Footprint `(|Pw-cam|+dist) * uRays.w * giRvtStretch(rd, hitN) + dist * rough²` — dieselbe
Formel wie Metals aktueller Stand (§2 „Nachtrag", nicht die erste Fassung).

Dabei gefunden und behoben: `giLands.GetDimensions()` auf einer ROOT-gebundenen D3D12-
StructuredBuffer ist undefiniert und verwarf jeden Treffer auf Landschaftsindex ≥1 still
(betraf auch die bestehende Auto-/gemalte Farbe im Spiegel, nicht nur RVT) — Fix: Prüfung auf
`li < 4` (Aufbauinvariante). Vulkans SSBO-`.length()` trägt die echte Bindungsgröße und war
nicht betroffen.

Spiegel-Zeuge (`HE_DUMP_RVTDRIVER_MIRRORSHOT`, AUTOLAND/RVTDRIVER-Szene, beide Backends):
Magenta-Nachweis auf D3D12 (vier Debug-Farben je Zweig, fand den Bug oben), danach die
echte Fassung — `.own.bmp` flache Mittelfarbe, `.rvt.bmp` sichtbares Seiten-Rauschen, auf
D3D12 UND Vulkan. Bilder (`docs/gi-rvt-windows-2026-11-30/`):
`5-gi-rvt-nachweis-magenta-d3d12.png` (Tausch an, Magenta-Debug-Fassung) /
`5b-gi-rvt-nachweis-magenta-d3d12-own.png` (Tausch pausiert, Rot-Debug-Fassung, Kontrast);
`6-own-vs-rvt-d3d12-{rvt,own}.png`, `7-own-vs-rvt-vulkan-{rvt,own}.png` (echte Fassung ohne
Debug-Farben, je Backend Tausch an gegen pausiert). GIRefl-p50 auf dem
Nicht-RVT-Pfad unverändert (0,358-0,364 ms D3D12, 0,186-0,192 ms Vulkan, Rauschniveau
≤0,005 ms) — der frühe `return false` bei `rvtB.w < 0.5` kostet nichts Messbares. Der
echte Seiten-Lese-Pfad selbst wurde NICHT isoliert gemessen (keine Szene, in der ein echter
Reflexionstreffer über die Haupt-Editor-Kamera läuft, statt der fest verdrahteten
Spiegel-Kamera) — begründet vertretbar, weil er genau einen `SampleLevel` durch
`Load`+`SampleLevel` ersetzt, keine neue Schleife (wie Metals eigener Befund oben: "wie
ohne"). Nicht portiert: RVT-Feedback, `HE_GI_RVT_MAP` (Schritt verlangt nur den Lesepfad).

**Schritt 4 (D3D11):** `Capabilities::supportsGIReflections` ist auf D3D11 fest `false`
(Thema 191, unabhängiger +22-ms-Regress) — jeder Aufrufer von `SetGIReflectionSettings` im
Repo ist darauf gegatet oder erreicht D3D11 nie (`EngineCheck.cpp`s zwei scheinbar
ungegateten Stellen geprüft: eine ist umschlossen, die andere läuft fest auf OpenGL). Der
GI-Reflexionskernel läuft auf D3D11 also nie — kein Spiegel-Zeuge möglich, kein Code
geändert. Trotzdem geprüft: der gemeinsame `kGiReflCSHLSL`-Text (von D3D11 UND D3D12
compiliert) compiliert nach Schritt 3 weiterhin fehlerfrei unter `cs_5_0`/FXC (zwei
vorbestehende X3556-Warnungen, unabhängig vom RVT-Code). `GILandGpu` auf D3D11 bereits auf
224 Byte synchronisiert (`static_assert`).

## 4. Drift-Wächter (Schritt 5)

`tests/test_culling.cpp` hat zwei Wächter für diese Arbeit: der ältere (Zeile ~4886, Metal/GL,
unverändert) und der in Schritt 3 neu angelegte für D3D12/Vulkan/D3D11 (Test-Case
„GI reflections: D3D12/Vulkan read a landscape's RVT pages too"). Dieser Schritt erweitert
ihn um den eigentlichen Aufruf (nicht nur die Funktionssignatur): `if (giRvtAlbedo(...))
albedo = rvtAlbedo;` wird in allen vier Kernel-Kopien gezählt (`HlslSources.h`'s
`kGiReflCSHLSL`, `gi_refl_hw.hlsl`, `gi_refl.comp`, `gi_refl_hw.comp`) — fehlt der Aufruf in
einer Kopie (z. B. weil eine künftige Änderung nur die Definition, nicht die Aufrufstelle
mitzieht), schlägt der Test fehl. `he_tests` (Release, NN-WS03) mit diesem Filter: siehe
Handoff „Verified".

## Handoff

- **Topic / step:** Thema 357 „GI-Reflexionen auf Windows nachziehen" — Schritt 5 von 5
  (Drift-Wächter erweitert, dieser Doc-Abschnitt). Schritte 1-4 siehe die vier
  `docs/gi-rvt-windows-*-2026-11-30.md`-Dateien (Details, Kommandos, volle Handoffs dort).
- **Branch / commit:** `claude/gi-rvt-windows` (dieser Commit, auf dem Stand nach
  391c65ff7).
- **Done:** `tests/test_culling.cpp`s D3D12/Vulkan-RVT-Drift-Wächter um die Aufrufstelle in
  allen vier Kernel-Kopien erweitert (§4); §3 oben fasst Messungen und Bilder aller vier
  Windows-Schritte zusammen, mit Verweis auf die vollen Einzel-Docs.
- **Files touched:** `tests/test_culling.cpp` (Drift-Wächter erweitert), dieser Doc.
- **Verified:** `he_tests --source-file='*test_culling.cpp,*test_gi_*.cpp,*test_rvt_*.cpp'`
  auf NN-WS03 (Release) — grün nach der Erweiterung (Zahlen siehe `hive_finish`-Ergebnis).
  Alle Mess- und Bildbelege der Schritte 1-4 waren bereits je Schritt verifiziert (siehe die
  vier Einzel-Docs); hier nicht erneut nachgemessen, nur zusammengefasst.
- **Not verified:** OpenGL (macOS-GL hat keine GI, nur Konstanten geändert — unverändert
  seit dem Metal-Doc oben); D3D11s echter Seiten-Lese-Pfad (Feature abgeschaltet, Thema
  191); der echte RVT-Seiten-Lese-Pfad isoliert von GPU-Kosten auf D3D12/Vulkan (Schritt 3,
  „Not verified" dort — keine Szene mit echtem Reflexionstreffer über die Haupt-Kamera).
- **Traps:** siehe die vier Einzel-Docs (`GetDimensions()` auf einer root-gebundenen
  D3D12-StructuredBuffer, `gi_refl_hw.hlsl` ist generiert/nie von Hand editieren,
  `HE_DUMP_PATH`/`HE_DUMP_QUIT` fehlen leicht im Zeugen-Kommando, ein nackter `*rvt*`/`*GI*`
  -Testfilter trifft in diesem Worktree-Pfad jeden Test).
- **Next steps:** keine für dieses Thema offen (Welle 2 fertig). Für ein künftiges Thema:
  D3D11-Perf-Fix in `updateGiAccel` (Thema 191) würde Schritt 3's bereits fertigen
  D3D11-Shader-Text nutzbar machen; Metals eigenes `BuildGILandscapeTable`-Inline-Lambda auf
  `matFindRvtVolumeParams` umstellen (von einer Mac-fähigen Biene).
