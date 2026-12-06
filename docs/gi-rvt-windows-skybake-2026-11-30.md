# GI-Reflexionen: Sky-Bake 256²/1 Fläche je Frame auf D3D12/Vulkan (NN-WS03, 2026-11-30)

Schritt 2 von Thema "GI-Reflexionen auf Windows nachziehen" (Metal-Referenz:
`docs/gi-rvt-metal-2026-11-20.md`; D3D12/Vulkan-Baseline: `docs/gi-rvt-windows-baseline-2026-11-30.md`).

## 1. Änderung

Wie Metals Fix (Commit 16335996d): `k_skyReflSize`/`kSkyReflCubeSize` 512 → 256,
`k_skyReflFacesPerFrame`/`kSkyReflFacesPerFrame` 2 → 1, je zwei Zeilen in
`D3D12Renderer.cpp` (9469-9470) und `VulkanRenderer.h` (1331, 1346). Jede Verwendung der
Größe (Textur-/Framebuffer-Erzeugung, Viewport, Phasen-Rechnung) leitet sich vom selben
Konstanten-Paar ab, also kein zusätzlicher Code außer den beiden Zahlen plus den
veralteten Kommentaren, die die alten Zahlen zitierten.

**Kein Frame-Start-Reset-Flag** (anders als der Schritt-Wortlaut "wie Metal" nahelegt):
Metals `m_skyReflThisFrame`-Flag verhindert, dass ein zweiter Wasser-Trace die Cube in
einem Frame zweimal bäckt. Diese zweite Spur gibt es auf D3D12/Vulkan nicht — Wasser geht
schon durch den einen GI-Prepass+Trace (Schritt-1-Baseline, hier erneut bestätigt, siehe
§3). Ein Reset-Flag hinzuzufügen wäre eine Prüfung gegen etwas, das schon garantiert ist
(Projektregel 4). Diese Abweichung vom Metal-Vorbild ist bewusst, nicht übersehen.

## 2. Messung (p50 aus 600 Frames, `Downloads/Test` + `docs/perf-audit/scenes/landscape.hescene`,
Detailmodus, `GIReflectionsEnabled=true GIReflBounces=2`, je 2 Läufe)

| Backend | Pass | Schritt 1 (512²/2, vorher) | Schritt 2 (256²/1, nachher) |
|---|---|---|---|
| D3D12 | GIRefl (Bake+Trace) | 0.620 / 0.608 ms | 0.360 / 0.359 ms |
| D3D12 | GPU-Frame | 1.117 / 1.104 ms | 0.852 / 0.856 ms |
| Vulkan | SkyRefl (reine Bake) | 0.354 / 0.352 ms | 0.078 / 0.076 ms |
| Vulkan | GPU-Frame | 1.034 / 1.016 ms | 0.745 / 0.805 ms |

Lauf-zu-Lauf-Streuung bleibt klein (D3D12 GIRefl 0.001 ms, Vulkan SkyRefl 0.002 ms) —
der Rückgang ist real, nicht Rauschen. D3D12s GIRefl-Pass bündelt Bake+Trace (Schritt-1-
Baseline); mit der Trace-Kosten aus Schritt 1 (sky off: 0.299 ms) sinkt der reine
Bake-Anteil von ≈0.315 ms auf ≈0.06 ms. Vulkans SkyRefl ist die reine Bake — 0.353 → 0.077
ms, ein Rückgang um 78 %, GPU-Frame auf beiden Backends um 23-24 % niedriger.

## 3. Höchstens ein Bake je Frame (erneut bestätigt, nach der Änderung)

`frames[i].gpu`-Einträge aus den Schritt-2-Dumps gezählt (max. Einträge je Frame, 600
Frames, beide Backends): `GIRefl` kommt auf D3D12 UND Vulkan höchstens 1× je Frame vor,
`SkyRefl` (Vulkan) ebenso — kein zweiter Bake, kein zweiter Trace, mit den neuen
Konstanten genau wie mit den alten (Schritt 1). Bestätigt die Entscheidung in §1.

## 4. Spiegel-Zeuge (Himmel + Wolken, vorher/nachher)

`HE_DUMP_AUTOLAND=1 HE_DUMP_AUTOLANDMIRROR=1 HE_DUMP_GIREFL=1` (+ `HE_DUMP_SKYTEST=1`,
Kamera `CAMX=-40 CAMY=304 CAMZ=14 PITCH=-4`, 32 Settle-Frames — genug für beide
Bake-Zyklen, 3 bzw. 6 Frames) auf dem deployten `HorizonEditor.exe`, einmal mit den alten
Konstanten (temporär zurückgesetzt, neu gebaut, danach `git checkout --` + neu gebaut),
einmal mit den neuen. Pixelvergleich im linken Spiegel (Roughness 0.05, spiegelt
Himmel+Wolken im oberen Teil): über 2880 abgetastete Pixel

| Backend | max |ΔR+ΔG+ΔB| | mittel |
|---|---|---|
| D3D12 | 4 (von 765 möglich) | 0.028 |
| Vulkan | 6 (von 765 möglich) | 0.051 |

Rauschniveau — der Spiegel zeigt nach der Änderung denselben Himmel mit denselben Wolken
wie vorher (Bilder: `before/afterclouds-{D3D12,Vulkan}.png`, an das Thema angehängt).
Das ist erwartbar: beide Varianten backen die volle Cube binnen der 32 Settle-Frames
komplett (3 bzw. 6 Frames je Zyklus), nur der Weg dorthin ist billiger.

## Handoff

- **Topic / step:** GI-Reflexionen auf Windows nachziehen, Schritt 2 von N (Sky-Bake
  256²/1 Fläche, D3D12+Vulkan).
- **Branch / commit:** `claude/gi-rvt-windows` @ e7d876900 (gepusht: nein, lokal).
- **Done:** D3D12 `k_skyReflSize`/`k_skyReflFacesPerFrame` und Vulkans
  `kSkyReflCubeSize`/`kSkyReflFacesPerFrame` auf 256/1 (D3D12Renderer.cpp:9469-9470,
  VulkanRenderer.h:1331,1346); Reflexionsanteil klar gesunken (§2), Spiegel zeigt
  Himmel+Wolken unverändert (§4). D3D11 unberührt (kein Reflexions-Cube, wie im Schritt
  vorgegeben).
- **Files touched:** `src/HE_Rendering/src/Backends/D3D12/D3D12Renderer.cpp:9463-9470`,
  `src/HE_Rendering/include/Backends/Vulkan/VulkanRenderer.h:1326-1346`,
  `src/HE_Rendering/src/Backends/Vulkan/VulkanRenderer.cpp:12453-12454` (nur der
  veraltete Kommentar-Zahlenwert).
- **Verified:** `he_tests --source-file='*test_culling.cpp,*test_gi_*.cpp'` 112/112 grün;
  breiterer Filter (`*culling*,*GI*,*RVT*,*rvt*`) 816/816 grün. Messung §2 (8 Capture-
  Läufe, `scripts/he_perf_capture.py --detailed`, NN-WS03 RTX 4070). GIRefl/SkyRefl
  ≤1×/Frame erneut gezählt (§3). Spiegel-Zeuge-Pixelvergleich (§4, 4 Capture-Läufe +
  4 Baseline-Läufe mit temporär zurückgesetzten Konstanten).
- **Not verified:** Kein Catania/keine echte Wasserfläche auf NN-WS03 (wie Schritt 1) —
  der Spiegel-Zeuge ist ein `HE_DUMP_AUTOLANDMIRROR`-Metallpanel, kein Gewässer;
  für die reine Sky-Bake-Frage (Himmel+Wolken im Reflex) ausreichend, für die RVT-
  Landschaftsfarbe (nächster Schritt) nicht.
- **Decisions taken:** kein Frame-Start-Reset-Flag (§1) — Prämisse (zweiter Trace)
  existiert auf D3D12/Vulkan nicht, erneut bestätigt in §3; ein Reset-Flag wäre eine
  Prüfung gegen etwas bereits Garantiertes (Projektregel 4). Ersatz-Projekt
  `Downloads/Test` + `landscape.hescene` wie Schritt 1 (kein Catania/Spiegel-Szenenasset
  auf diesem Rechner).
- **Traps:** Plain-Bash-`cmake --build` auf diesem Rechner kompiliert NICHTS (cl.exe
  findet `cstdint` nicht ohne vcvars-Umgebung) und meldet trotzdem Exit 0, wenn die
  Ausgabe durch `| tail` läuft — immer `cmd /c "call vcvars64.bat && cmake --build ..."`
  aus PowerShell, siehe Hive-Lesson #663. `he_tests` linkt `HorizonRendering.dll` NICHT
  (kompiliert nur die *ShaderManager.cpp-Dateien separat) — Edits an
  D3D12Renderer.cpp/VulkanRenderer.h lösen keinen he_tests-Rebuild aus, das ist korrekt
  so, nicht Staleness. Ein per `&` aus PowerShell gestartetes GUI-EXE (HorizonEditor.exe)
  kehrt NICHT blockierend zurück — `Start-Process -Wait` benutzen, sonst laufen zwei
  Capture-Läufe gleichzeitig auf derselben GPU/demselben Log.
- **Pending:** nichts für diesen Schritt offen.
- **Next steps:** 1. RVT-Landschaftsfarbe im GI-Treffer (`giRvtAlbedo`) auf D3D12
  (`kGiReflCSHLSL`), Vulkan (`gi_refl.comp`/`gi_refl_hw.comp`), `GILandGpu` um
  `rvtA`/`rvtB` erweitern (nächster Schritt des Themas). 2. D3D11: nur der RVT-Treffer,
  kein Sky-Bake (hat keinen Reflexions-Cube). 3. Drift-Wächter (`test_culling.cpp`) auf
  die neuen Kopien ausweiten, sobald die RVT-Seite portiert ist.
