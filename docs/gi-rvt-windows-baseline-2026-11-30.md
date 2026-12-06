# GI-Reflexionen: Baseline D3D12/Vulkan (NN-WS03, vor dem Windows-Nachzug, 2026-11-30)

Schritt 1 von Thema "GI-Reflexionen auf Windows nachziehen" (Metal-Referenz: `docs/gi-rvt-metal-2026-11-20.md`).
Reiner Mess-Schritt, keine Code-Änderung.

## 1. Szene: kein Catania, keine Spiegel-Szene auf NN-WS03

Weder ein HorizonEngine-Projekt namens "Catania" noch eine Auto-Landscape-Spiegel-Szene existiert auf diesem
Rechner (`$HE_PERF_PROJECTS` leer, `~/HorizonEngineProjects` fehlt; `.heproj`-Suche findet nur `Downloads/Test`,
`Downloads/HEProject`, `Downloads/Blub` und ein `iCloudDrive`-Tutorial-Projekt — "Catania" in den Perf-Audit-Docs
ist immer ein Laufzeit-Klon davon, kein mitgeliefertes Asset). Ersatz für diese Messung: `Downloads/Test`
(das generische Testprojekt aus Jahren von `docs/perf-audit/*.md`) nach einem Scratch-Verzeichnis kopiert, mit
`--scene docs/perf-audit/scenes/landscape.hescene` (die Variante MIT Wolken, nicht `landscape_noclouds` —
`hive_capture.py`s Default-Template — weil die Bake-Kosten gerade der volle Wolken-Himmel-Shader sind).

**Das deckt die Wasser-Frage nicht per Pixel:** `landscape.hescene` hat kein `WaterField` (grep auf "Water"
im JSON: keine Treffer). Die "zweiter Trace durchs Wasser"-Frage unten ist darum aus dem Code beantwortet,
nicht aus dem Bild — siehe §3. Die absoluten ms unten sind nicht mit Metals Catania-Zahlen (11-12,6 ms GPU)
vergleichbar: diese Szene ist fast leer (Landschaft, kein Rest), GPU-Frame liegt bei 0,7-1,2 ms. Was zählt, ist
das Verhältnis Bake-Kosten/Pass und dass die Cube nur einmal je Frame läuft (beides unten gemessen).

Editor: Release-Build dieses Branches (`f0a38067`), deployed in diesem Worktree (`-DDEPLOY_DIR=<worktree>/out/deploy`,
nicht die geteilte `HorizonEngineBuild`). Lauf headless (`HE_HIDDEN_WINDOW=1 HE_BACKGROUND_FPS=0`), GI-Reflexionen
per CustomConfig erzwungen (`--set GIReflectionsEnabled=true --set GIReflBounces=2`), je 2 Läufe A/B/A/B pro Backend:

```
python scripts/he_perf_capture.py --project <scratch>/proj/Test/Test.heproj \
    --scene docs/perf-audit/scenes/landscape.hescene --rhi D3D12|Vulkan --detailed \
    --set GIReflectionsEnabled=true --set GIReflBounces=2 \
    --env HE_GIREFL_SKY=1|0 --env HE_HIDDEN_WINDOW=1 --env HE_BACKGROUND_FPS=0 \
    --label <rhi>-sky<0|1>-r<1|2> --out <scratch>/raw-gi-rvt-windows
```

## 2. Tabelle (p50 aus 600 Frames, vsync aus, Detailmodus)

| Backend | HE_GIREFL_SKY | Lauf | GPU-Frame p50 ms | Pass mit der Bake, p50 ms |
|---|---|---|---|---|
| D3D12 | 1 (an) | r1 | 1.117 | GIRefl 0.620 |
| D3D12 | 1 (an) | r2 | 1.104 | GIRefl 0.608 |
| D3D12 | 0 (aus) | r1 | 0.810 | GIRefl 0.300 |
| D3D12 | 0 (aus) | r2 | 0.795 | GIRefl 0.298 |
| Vulkan | 1 (an) | r1 | 1.034 | SkyRefl 0.354, GIRefl 0.207 |
| Vulkan | 1 (an) | r2 | 1.016 | SkyRefl 0.352, GIRefl 0.204 |
| Vulkan | 0 (aus) | r1 | 0.675 | SkyRefl – (Pass fehlt), GIRefl 0.205 |
| Vulkan | 0 (aus) | r2 | 0.677 | SkyRefl – (Pass fehlt), GIRefl 0.208 |

Lauf-zu-Lauf-Streuung (gleicher Schalter, r1 vs r2): D3D12 ≤ 0,015 ms, Vulkan ≤ 0,018 ms — klein gegen den
Bake-Unterschied unten, der Unterschied ist real.

**Wichtig — die beiden Backends stecken die Bake-Kosten in verschiedene Detail-Buckets:**
- **D3D12** hat keinen eigenen Pass für die Cube; `renderSkyReflCube` läuft innerhalb des `GIRefl`-GPU-Timer-Scopes
  (`runGiReflections`, D3D12Renderer.cpp:9604/13222). Bake-Anteil am `GIRefl`-Pass: **(0,614−0,299)/0,614 ≈ 51 %**
  (Mittel aus r1/r2). Anteil am GPU-Frame: (1,111−0,802)/1,111 ≈ **28 %**.
- **Vulkan** hat einen eigenen `SkyRefl`-Pass (`drawSkyFrom(..., "SkyRefl")`, VulkanRenderer.cpp:12546); `GIRefl`
  selbst ändert sich mit dem Schalter NICHT (0,207 vs. 0,205 — Rauschen). Bake-Kosten = der `SkyRefl`-Pass direkt:
  **0,353 ms** (Mittel), das deckt sich mit dem Frame-Delta (1,025−0,676 = 0,349 ms). Anteil am GPU-Frame: **≈ 34 %**.

Beide Zahlen sind auf dieser Szene disproportional hoch, weil sonst kaum etwas im Bild ist (vgl. §1) — der
ABSOLUTE ms-Wert der Bake (≈0,3-0,35 ms für 2 Flächen à 512² auf der RTX 4070) ist die auf Catania übertragbare
Zahl, nicht der Prozentsatz.

## 3. Wie oft je Frame wird die Cubemap gebacken, und bäckt das Wasser ein zweites Mal?

**Konstanten (nicht aus dem Briefing übernommen — das war mit 128²/2 Flächen bereits veraltet):**
- D3D12: `k_skyReflSize = 512`, `k_skyReflFacesPerFrame = 2` (D3D12Renderer.cpp:9467-9468)
- Vulkan: `kSkyReflCubeSize = 512`, `kSkyReflFacesPerFrame = 2` (VulkanRenderer.h:1330,1343)

Beide bauen die volle Cube in **3 Frames** (6 Flächen / 2 je Frame), genau wie Metal vor dessen Fix (dort war es
512²/2 Flächen, zweimal je Frame durch den Wasser-Doppel-Trace — siehe unten, das Doppel passiert hier nicht).

**Je Frame genau einmal, aus dem Code:**
- D3D12: `runGiReflections` hat genau EINEN Aufrufer (`DrawScene`, D3D12Renderer.cpp:13222), in einem von drei sich
  gegenseitig ausschließenden Zweigen von `Render()`/`DrawViewportFrame()` (useHDR an/aus, Viewport an/aus) — pro
  gerendertem Frame läuft genau einer davon.
- Vulkan: `runGiReflections` hat genau EINEN Aufrufer (`runGi`, VulkanRenderer.cpp:15038), `runGi` selbst genau
  einen Aufrufer (Zeile 910, im `useHDR`-Zweig).
- `skyReflBaked`/`m_skyReflBaked` sind beide reine Member-Variablen, die nach dem ersten echten Bake für immer
  `true` bleiben (nirgends pro Frame zurückgesetzt) — das rotierende 2-von-6-Flächen-Schema läuft also
  kontinuierlich über die Framefolge, nicht neu bei jedem Aufruf.

**Messung bestätigt das:** im rohen Profil-Dump (`frames[i].gpu`) kommt der Eintrag `"GIRefl"` genau **einmal**
pro Frame vor (D3D12 und Vulkan, geprüft an einem Frame aus der Mitte jedes Laufs), ebenso `"SkyRefl"` bei
Vulkan — kein zweiter Eintrag, kein zweiter Trace.

**Wasser-Doppel-Trace (Metals Ursache für die 2x-je-Frame-Bake) passiert hier nicht, weil die Architektur
anders ist:** D3D12/Vulkan bauen schon heute NUR EINEN GI-Prepass+Trace pro Frame, in den Wasser als
transparente Geometrie bereits eingeht (`giPrepassDCs` = `opaqueDCs` + `transparentDCs`, D3D12Renderer.cpp:
13193-13200, mit Kommentar: ein See oder eine Glasscheibe "IS the surface the player sees", sonst reißt der
Spiegel). Es gibt keinen zweiten, separaten Wasser-Trace-Aufruf von `runGiReflections`/`EncodeGIReflections` wie
auf Metal — die Frage aus dem Briefing ("löst der Wasser-Pre-Pass einen zweiten Trace samt zweitem Sky-Bake
aus?") ist mit **Nein** beantwortet, aus dem Code (Grep: genau ein Call-Site je Backend) **und** aus der obigen
Zählung im rohen Dump. Nicht per Pixel auf einer echten Wasserfläche verifiziert (§1) — falls eine Spiegel-Szene
für Schritt 2+ gebaut wird, lohnt ein zweiter Blick, ob ein `GIRefl`-Eintrag auftaucht, der *mehr* als einmal je
Frame zählt, sobald echtes Wasser im Bild ist.

## Handoff

- **Topic / step:** GI-Reflexionen auf Windows nachziehen, Schritt 1 von N (Baseline D3D12/Vulkan, vorher).
- **Branch / commit:** `claude/gi-rvt-windows` @ f0a38067 (kein Code geändert, nur dieser Doc-Commit).
- **Done:** Baseline-Tabelle §2, "wie oft je Frame" + Wasser-Frage §3 beantwortet.
- **Files touched:** nur dieser Doc (kein Quellcode).
- **Verified:** 8 `he_perf_capture.py --detailed`-Läufe (D3D12/Vulkan × sky 1/0 × 2 Wiederholungen), Rohdumps +
  Summaries in `<scratch>/raw-gi-rvt-windows/` (nicht ins Repo kopiert — Scratch-Pfad, siehe Pending). Konstanten
  `k_skyReflSize`/`kSkyReflCubeSize` und `*FacesPerFrame` direkt im Code gelesen (nicht aus dem Briefing
  übernommen, das war veraltet). Call-Site-Zählung von `runGiReflections`/`renderSkyReflCube` per Grep.
- **Not verified:** Keine echte Spiegel-/Wasser-Szene zur Hand — die Wasser-Doppel-Trace-Frage ist aus dem Code
  beantwortet (ein Call-Site je Backend), nicht aus einem Bild mit Wasser drin (siehe §1, §3). `GIReflBounces=2`
  wurde gesetzt, aber `EditorConfig.h:268` kommentiert "1-4 mirror bounces (Metal only — the GL kernel traces one
  segment)" — ob D3D12/Vulkan Bounces > 1 überhaupt umsetzen, wurde hier nicht geprüft (für die Bake-Messung
  irrelevant, da der Sky-Bake unabhängig von der Bounce-Zahl einmal je Frame läuft).
- **Decisions taken:** Ersatz-Szene `Downloads/Test` + `landscape.hescene` statt Catania/Spiegel-Szene (§1,
  schwächerer Check als im Schritt verlangt — explizit genannt, nicht verschwiegen). `--set GIReflBounces=2`
  trotz der offenen Bounces-Frage gesetzt (entspricht dem Schritt-Wortlaut "2 Bounces").
  Release-Build mit `-DDEPLOY_DIR=<worktree>/out/deploy` statt der geteilten `HorizonEngineBuild` (Worktree-Regel).
- **Pending:** Rohdaten liegen nur im Scratch-Verzeichnis dieser Session, nicht im Repo — bei Bedarf erneut
  erzeugbar mit dem Kommando in §1 (selbst nicht reproduzierbar ohne genau dieses `Test`-Projekt). Eine echte
  Catania- oder Spiegel-Szene auf NN-WS03 fehlt weiterhin — falls ein späterer Schritt sie braucht, muss sie neu
  gebaut werden (keine vorhandene Quelle gefunden).
- **Next steps:** 1. Sky-Bake auf D3D12/Vulkan auf Metals Schema heben (256², 1 Fläche/Frame statt 512²/2) —
  D3D12Renderer.cpp:9467-9468, VulkanRenderer.h:1330,1343. 2. `giRvtAlbedo`/RVT-Landschaftsfarbe im GI-Treffer
  nachziehen (`gi_refl.comp`, `gi_refl_hw.comp`, `kGiReflCSHLSL`), `GILandGpu` um `rvtA`/`rvtB` erweitern. 3. Für
  den Vergleich NACH der Änderung: Vulkans `SkyRefl`-Pass und D3D12s `GIRefl`-Pass sind die richtigen
  Vorher/Nachher-Werte (nicht den D3D12-Frame-Anteil mit dem Vulkan-Pass-Anteil verwechseln — verschiedene Buckets,
  siehe §2).
