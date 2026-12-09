# GI-Reflexionen: Landschaftsfarbe im Treffer aus der RVT auf D3D12/Vulkan (NN-WS03, 2026-11-30)

Schritt 3 von Thema "GI-Reflexionen auf Windows nachziehen" (Metal-Referenz:
`docs/gi-rvt-metal-2026-11-20.md`; Sky-Bake-Schritt: `docs/gi-rvt-windows-skybake-2026-11-30.md`).

## 1. Änderung

`giRvtAlbedo` (MetalRenderer.mm, HW- und SW-Kern) nach D3D12 (`kGiReflCSHLSL` in
`HlslSources.h`, geteilt mit D3D11 und generiert als `gi_refl_hw.hlsl`) und Vulkan
(`gi_refl.comp`/`gi_refl_hw.comp`) portiert, ohne Feedback (siehe §4) und ohne
`HE_GI_RVT_MAP`: ein Landschaftstreffer, dessen Landschaft gerade aus der RVT gezeichnet
wird (`rvtB.w > 0`), liest die Seiten (hot sRGB, kalt BC7 mit Bit 23) statt der gemittelten
Schicht-/Auto-Farben. `GILandGpu`/`GiLand` von 192 auf 224 Byte erweitert (`rvtA`, `rvtB`).
D3D11s Kopie nur größenmäßig synchronisiert (224 Byte, Nullen) — die gemeinsame HLSL-Zeile
zählt für beide Backends, D3D11 selbst liest die Felder nicht (eigener Schritt).

**Mip-Formel (Abweichung vom Schritt-Text, mit dem Code begründet):** der Schritt nennt
`(|Pw-cam|+dist)*1.155/texH + dist*rough*0.5` — das ist Metals ERSTE, später zweimal
korrigierte Fassung (siehe `docs/gi-rvt-metal-2026-11-20.md` §2 „Nachtrag"). Die aktuelle
Metal-Quelle (gelesen, nicht aus dem Briefing übernommen) nutzt
`(|Pw-cam|+dist) * rvt.x * giRvtStretch(rd, hitN) + dist * rough²`, mit `rvt.x` = Radiant
je Bildschirmpixel aus der echten Projektion/Ausgabehöhe. Das ist die Fassung, die portiert
wurde (`uRays.w` auf D3D12/Vulkan — ein ungenutztes Feld, kein neues Cbuffer-Feld, kein
Verschieben der Licht-Arrays).

**Konsumenten-Volumen:** `matFindRvtVolumeParams` (neu, `RvtSplit.h`, da jetzt von zwei
Backends gebraucht statt nur Metals Inline-Lambda — Regel 1): prüft `RvtVolumeA/B` (eigener
Treiber-Konsument) oder `RVT <name> Volume A/B` (`matRvtVolumeParamName`, RVT-2.0-Read-Node),
gefüllt aus `graphParamNames`/`shaderParamData` des Konsumenten-Materials
(`rvtSwaps[ls.terrainEntity].consumerMat`). Metals eigene Inline-Fassung in
MetalRenderer.mm wurde NICHT angefasst (auf Windows nicht baubar/testbar) — siehe Pending.

## 2. Gefundener Bug (D3D12, blockierte den Nachweis)

`giLands.GetDimensions(nLands, strideLands)` in `kGiReflCSHLSL` — `giLands` ist eine ROOT-
gebundene StructuredBuffer (`SetComputeRootShaderResourceView(7, ...)`), die laut D3D12-Spec
keine Größe trägt; `GetDimensions` darauf ist undefiniert. Mit ≥2 Landschaften im Bild (die
AUTOLAND/RVTDRIVER-Zeugenszene hat zwei) lieferte es einen zu kleinen Wert und verwarf jeden
Treffer auf Landschaftsindex ≥1 still (kein Crash, nur der Flach-Fallback) — betraf also nicht
nur RVT, sondern auch die bestehende Auto-/gemalte Landschaftsfarbe im Spiegel, sobald mehr als
eine Landschaft sichtbar ist. Fix: die Prüfung auf `li < 4` reduziert (`giLandsCpu`/`giLandSB`
werden jedes Frame zusammen neu gebaut, der Index ist durch den Aufbau immer gültig — kein
Ersatz nötig). Vulkans `giLands.length()` auf der SSBO trägt die gebundene Range
(`VkDescriptorBufferInfo.range`) und war nicht betroffen (Spiegel-Zeuge zeigte dort sofort die
Seiten, ohne diesen Fix). `hive_lesson` #664 festgehalten.

## 3. Spiegel-Zeuge (D3D12 und Vulkan)

`HE_HIDDEN_WINDOW=1 HE_RVT=1 HE_RVT_NATIVE_NEAR=0 HE_DUMP_RHI=<D3D12|Vulkan>
HE_DUMP_AUTOLAND=1 HE_DUMP_AUTOLANDMIRROR=1 HE_DUMP_GIREFL=1 HE_DUMP_SSR=0 HE_DUMP_TOD=0.42
HE_DUMP_DAYNIGHT=0 HE_DUMP_HLODBAKE=128 HE_DUMP_RVTDRIVER=1
HE_DUMP_RVTDRIVER_MIRRORSHOT=<prefix> HE_DUMP_PATH=<datei> HE_DUMP_QUIT=1` auf dem
deployten `HorizonEditor.exe` (die beiden letzten fehlten im Schritt-Check-Kommando — ohne
sie läuft `dumpFrameHeadless` nie an, siehe `docs/headless-runs.md` Zeile 30; `HE_DUMP_SSR=0`
dazugenommen, damit Screen-Space-Reflections den Vergleich nicht verdecken).

**Magenta-Nachweis (D3D12):** `giRvtAlbedo`s vier Zweige (nicht aus RVT / UV außerhalb /
Seite fehlt / echter Seiten-Treffer) vorübergehend auf Rot/Grün/Blau/Magenta gesetzt, dazu ein
Cyan-Marker für „Landschaft erkannt, aber Index außerhalb" — genau damit wurde der Bug in §2
gefunden (Cyan erschien, nicht Magenta). Nach dem Fix: `.own.bmp` (Tausch pausiert) zeigt
durchgehend Rot (richtig — die Fallback-Konsumentin hat kein `RVT … Volume A/B`, also kein
RVT), `.rvt.bmp` durchgehend Magenta (richtig — der Treffer liest echte Seiten). Bild
`5-gi-rvt-nachweis-magenta-d3d12.png` (= `real-d3d12` mit der Debug-Fassung, siehe `hive_attach`).
Alle Debug-Farben und das Diagnose-Log danach entfernt (`git diff` enthält keine mehr).

**Vorher/Nachher mit der echten Fassung (beide Backends, nach dem Fix):** `.own.bmp` zeigt im
Spiegel-Boden die FLACHE Mittelfarbe (keine Struktur), `.rvt.bmp` zeigt sichtbares
Textur-Rauschen (die echten Seiten) — der gleiche Unterschied, den der Metal-Nachweis
beschreibt. Bilder `own-vs-rvt-d3d12.png`, `own-vs-rvt-vulkan.png` (siehe `hive_attach`). Kein
Fehler/keine Validation-Warnung in `HorizonEngine.log` auf beiden Backends.

## 4. Nicht übernommen (bewusst, kleinerer Schnitt als Metal)

- **RVT-Feedback** (ein Spiegel-Treffer meldet die gewünschte Seite in die Rückmeldung, damit
  nur-im-Spiegel-sichtbarer Boden auch feine Seiten bekommt): nicht portiert. Der Schritt
  verlangt nur den Lese-Pfad; D3D12/Vulkan hatten noch nie eine Rückmeldung aus der
  Reflexionskernel, und das Anlegen eines neuen Puffers/Bindings dafür wäre eine zusätzliche,
  vom Schritt nicht verlangte Erweiterung (Regel 2). Ohne sie fällt ein Treffer auf eine noch
  nicht gemalte feine Seite auf die nächstgröbere zurück (Tabelle tut das selbst) — keine
  Regression, nur eine nicht gebaute Verfeinerung.
- **`HE_GI_RVT_MAP`** (Seitenfarben-Debug-Ansicht im Spiegel): nicht portiert, selbes Argument.

## 5. Messung

**GIRefl-Kosten, Pfad "nicht aus RVT" (der Zweig, den jeder Nicht-RVT-Spiegel nimmt — frühes
`return false`):** `scripts/he_perf_capture.py`, `Downloads/Test` + `landscape.hescene`
(kein RVT-Konsument dort aktiv — `RvtLandscape: not attached (material not resident)` im Log),
`GIReflectionsEnabled=true GIReflBounces=2`, je 2 Läufe, `HE_RVT=0|1`:

| Backend | HE_RVT | GIRefl p50 (ms), r1 | r2 |
|---|---|---|---|
| D3D12 | 0 | 0.3584 | 0.3635 |
| D3D12 | 1 | 0.3594 | 0.3594 |
| Vulkan | 0 | 0.1864 | 0.1884 |
| Vulkan | 1 | 0.1915 | 0.1864 |

Rauschniveau (≤0.005 ms) — der frühe Ausstieg (`rvtB.w < 0.5`) kostet nichts Messbares, auf
beiden Backends.

**Der echte Seiten-Lese-Pfad selbst (GPU-Kosten) wurde NICHT sauber isoliert** — das ist die
schwächere Stelle dieses Schritts, offen ausgesprochen statt verschwiegen:
- Die einzige Szene, in der ein GI-Reflexionstreffer wirklich Seiten liest (der
  AUTOLAND/RVTDRIVER-Zeuge, §3), nutzt eine fest einprogrammierte Spiegel-Kamera
  (`EditorApplication.cpp:12791-12796`), nicht die Haupt-Editor-Kamera, die
  `HE_DUMP_RVTDRIVER_FRAMES`s GPU-Mittelwert (`r->Render()`) misst.
- Versuch mit `HE_DUMP_RVTDRIVER_FRAMES=200` + `HE_DUMP_RVTDRIVER_DIRECT=1` (direktes
  Material) gegen ohne (Seiten): GPU-Rahmen-Mittel 14.3/13.0 ms (direkt) gegen 11.9/10.1 ms
  (Seiten) — der DIREKTE Pfad ist TEURER, nicht billiger, weil er das ganze
  Auto-Landschafts-Materialgraph fürs direkte Zeichnen des Bodens rastert (Hänge-/Höhenmasken,
  Texturarrays) statt eines einfachen RVT-Texels; das überdeckt jeden Reflexions-Unterschied
  völlig (Gesamt-Rahmen, nicht GIRefl-Pass-isoliert).
- Begründung, warum das vertretbar ist: der neue Pfad ersetzt genau EINEN
  `SampleLevel`-Aufruf (die Gewichtskarte) durch einen `Load` (Tabelle, Punkt) plus einen
  `SampleLevel` (Pool, bilinear) — gleiche Größenordnung, keine neue Schleife, kein
  zusätzlicher Treffer/Strahl. Metals eigene Messung (`docs/gi-rvt-metal-2026-11-20.md`,
  "Kosten in Catania: GPU 4.49 ms, Reflections 1.42 ms (wie ohne)") fand für die
  ÄQUIVALENTE Änderung ebenfalls keinen Unterschied.

## Handoff

- **Topic / step:** GI-Reflexionen auf Windows nachziehen, Schritt 3 von N (Landschaftsfarbe
  aus der RVT im GI-Treffer, D3D12 + Vulkan).
- **Branch / commit:** `claude/gi-rvt-windows` (dieser Commit; gepusht: nein, lokal).
- **Done:** `giRvtAlbedo` auf D3D12 (SW- und DXR-HW-Kern) und Vulkan (SW- und
  Ray-Query-HW-Kern) portiert; `GILandGpu`/`GiLand` um `rvtA`/`rvtB` erweitert;
  `matFindRvtVolumeParams` (neu, `RvtSplit.h`) löst den Konsumenten auf; Tabellen (t14-17 /
  binding 13) und Pool (hot t18/binding 14, kalt t19/binding 15) an beide Reflexionskerne
  gebunden. D3D12-Bug gefunden und behoben (§2): `GetDimensions` auf einer root-gebundenen
  StructuredBuffer verwarf Landschaftsindex ≥1 still — betraf auch die bestehende
  Auto-/gemalte Farbe, nicht nur RVT.
- **Files touched:** `src/HE_Core/include/MaterialGraph/RvtSplit.h` (neu:
  `matFindRvtVolumeParams`), `src/HE_Rendering/src/Backends/D3D_Shared/HlslSources.h`
  (`kGiReflCSHLSL`: `GiLand`+rvtA/rvtB, t14-19, `giRvtStretch`/`giRvtAlbedo`, Aufrufstelle,
  `GetDimensions`-Fix), `src/HE_Rendering/shaders/gi_refl_hw.hlsl` (generiert, NICHT von Hand
  bearbeiten — `py scripts/gen_gi_refl_hw_hlsl.py` nach jeder Änderung an `kGiReflCSHLSL`),
  `src/HE_Rendering/shaders/gi_refl.comp` + `gi_refl_hw.comp` (dieselbe Portierung, Bindings
  13-15), `src/HE_Rendering/src/Backends/D3D12/D3D12Renderer.cpp` (Struct, Heap-Slots 50-55,
  Root-Signatur `landRanges[2]`, `giLandRvt`-Tabelle in `updateGiAccel`, Bindung+Barrieren in
  `runGiReflections`, `outputHeight`-Parameter), `src/HE_Rendering/include/Backends/Vulkan/VulkanRenderer.h`
  + `.cpp` (Struct, `m_rvtLinearSampler`/`m_rvtDummyTable`, DSL-Bindings 13-15 (SW+HW),
  Pool-Größen, `m_giLandRvtTableView`, Deskriptor-Schreiben, `outputHeight`-Parameter),
  `src/HE_Rendering/src/Backends/D3D11/D3D11Renderer.cpp` (nur `GILandGpu`-Größe auf 224
  synchronisiert, keine Funktionsänderung), `tests/test_culling.cpp` (neuer Drift-Wächter).
- **Verified:** `he_tests --source-file='*culling*,*GI*,*RVT*,*rvt*'` 6627/6627 grün (inkl.
  neuem Drift-Wächter). Spiegel-Zeuge auf D3D12 UND Vulkan: Magenta-Nachweis (D3D12, vor dem
  Entfernen der Debug-Farben) und die echte Vorher/Nachher-Textur (beide Backends, §3) — Bilder
  per `hive_attach`. Kein Fehler/keine Validation-Meldung in `HorizonEngine.log`. GIRefl-p50
  auf dem Nicht-RVT-Pfad unverändert (§5, 4 Läufe je Backend).
- **Not verified:** Die GPU-Kosten des ECHTEN Seiten-Lese-Pfads selbst, isoliert vom restlichen
  Rahmen (§5 nennt den Grund und die Begründung, warum das hier vertretbar ist). MetalRenderer.mm
  nicht angefasst (nicht baubar/testbar auf Windows) — `matFindRvtVolumeParams` ist dort noch
  nicht übernommen, Metals Inline-Lambda bleibt bestehen (funktioniert weiter, nur doppelt).
- **Decisions taken:** Mip-Formel aus dem AKTUELLEN Metal-Code portiert, nicht aus dem
  Schritt-Text (§1 — der Text zitierte Metals erste, seither zweimal korrigierte Fassung).
  Kein neues Cbuffer-Feld — `uRays.w`/`uRays.w` (beide Backends hatten dieses Feld frei).
  Kein Feedback, kein `HE_GI_RVT_MAP` (§4). `li < nLands`-Prüfung auf D3D12 entfernt statt
  ersetzt (§2) — die Erfindung einer korrekten Ersatzzählung (neues Cbuffer-Feld) wäre mehr
  Code für denselben Zweck gewesen, den `li < 4` plus der Bauinvariante schon erfüllt.
- **Decisions suggested, not taken:** Metals Inline-Lambda (BuildGILandscapeTable) auf
  `matFindRvtVolumeParams` umstellen — spart die Dopplung, aber nicht hier verifizierbar; für
  die Queen/einen Mac-fähigen Bienen.
- **Pending:** Nichts für diesen Schritt offen (siehe aber "Not verified" und "Decisions
  suggested" oben).
- **Traps:** `HE_DUMP_PATH=<datei> HE_DUMP_QUIT=1` fehlen im Schritt-Check-Kommando — ohne sie
  arm sich `dumpFrameHeadless` nie, der Editor läuft normal weiter (kein Crash, kein Hinweis,
  nur ein für immer laufender Prozess, bis man ihn killt). `giLands.GetDimensions()` auf einer
  root-gebundenen StructuredBuffer ist generell nicht vertrauenswürdig (`hive_lesson` #664) —
  jede ÄHNLICHE root-SRV-StructuredBuffer in diesem Kernel (giInsts, giNodes, giTris) könnte
  densel­ben Fehler haben, falls sie je `.GetDimensions()` aufrufen (aktuell tut keine es).
  `gi_refl_hw.hlsl` ist GENERIERT (`scripts/gen_gi_refl_hw_hlsl.py`) — nie von Hand editieren,
  sonst überschreibt das Skript die Handarbeit beim nächsten Lauf eines anderen Bienen.
- **Next steps:** 1. D3D11: nur der RVT-Treffer (kein Sky-Bake, siehe Thema). 2. Drift-Wächter
  ggf. auf D3D11 ausweiten, sobald D3D11 den Pfad tatsächlich nutzt. 3. Falls eine echte
  Catania-/Wasserfläche für NN-WS03 gebaut wird: die GPU-Kosten des Seiten-Lese-Pfads dort
  isoliert nachmessen (siehe "Not verified").
