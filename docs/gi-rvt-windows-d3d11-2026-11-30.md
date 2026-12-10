# GI-Reflexionen: Landschaftsfarbe im Treffer aus der RVT auf D3D11 (NN-WS03, 2026-11-30)

Schritt 4 von Thema "GI-Reflexionen auf Windows nachziehen" (Metal-Referenz:
`docs/gi-rvt-metal-2026-11-20.md`; D3D12/Vulkan-Schritt: `docs/gi-rvt-windows-rvtalbedo-2026-11-30.md`).

## 1. Befund: D3D11 führt den GI-Reflexionskernel nicht aus

`Capabilities::supportsGIReflections` ist für D3D11 fest `false`
(`D3D11Renderer.cpp:10096`), aus einem unabhängigen, schon dokumentierten Grund (Thema 191
Schritt 4, auf der RTX 4070 gemessen): das Einschalten kostet pauschal +~22 ms/Frame bei
JEDER Qualitätsstufe und mit/ohne Blur — die Tier-Leiter (Strahlen/Auflösung) mindert hier
nichts, anders als auf D3D12/Vulkan. Verdacht laut Kommentar: `updateGiAccel`s
Instanzpuffer legt auf D3D11 jeden Frame einen neuen `D3D11_USAGE_IMMUTABLE`-Buffer+SRV an,
ohne Frame-in-Flight-Indizierung — ein CPU/GPU-Sync-Stall, kein GI-spezifischer Render-Kostenpunkt.
Das zu beheben wäre ein eigener D3D11-Port-Schritt, nicht dieser.

Jeder Aufrufer von `SetGIReflectionSettings` im Repo wurde geprüft (`grep -rn
"SetGIReflectionSettings\(" src/`, alle Treffer):

- Editor: `EditorApplication.cpp:3917` und `:9643` — `gr.enabled = gr.enabled &&
  renderer()->GetCapabilities().supportsGIReflections;` — gegatet.
- Exportiertes Spiel: `GameApplication.cpp:3689-3691` — dieselbe Prüfung, aus
  `config.json`s `GIReflectionsEnabled` — gegatet.
- `HE_Tools/LandscapeGpuCheck/EngineCheck.cpp:817` (`refl.enabled = true`) steht innerhalb
  von `if (renderer->GetCapabilities().supportsGIReflections)` (Zeile 810) — gegatet.
- `EngineCheck.cpp:1683` (`refl.enabled = true`, ungegatet) gehört zu `runReflectionCheck`
  (Zeile 1601), das den Renderer fest auf `wp.api = HE::RendererBackend::OpenGL` setzt
  (Zeile 1632) — erreicht D3D11 nie, unabhängig vom Capability-Flag.
- Kein Treffer in `EngineApi.cpp`, der MCP-Bridge, Python-Scripting oder einem
  `HE_DUMP_GIREFL*`-Pfad — es gibt keinen weiteren Aufrufer.

Damit ist `p.giReflEnabled` auf D3D11 auf JEDEM Weg, der im Repo existiert (Editor-UI,
exportiertes Spiel, `landscape_gpu_check`), immer `false`, `giReflWanted`
(`D3D11Renderer.cpp:8451`) damit auch, und `runGiReflections`/`createGiReflPipelines`
(der eigentliche GI-Reflexionskernel, `GiReflCS`) läuft nie. Kein Code-Pfad, kein Zeuge,
keine Messung ist dafür möglich — es gibt nichts zu zeigen, weil die Funktion
abgeschaltet ist, nicht weil sie fehlt.

## 2. Trotzdem geprüft: der gemeinsame Shader-Text ist bereits portiert und compiliert

`kGiReflCSHLSL` (`src/HE_Rendering/src/Backends/D3D_Shared/HlslSources.h:1501`) ist die
Quelle, die D3D11 UND D3D12 für `GiReflCS` compilieren (D3D11:
`D3D11Renderer.cpp:4395`, `compile(std::string(kGiTraversalHLSL) + kGiReflCSHLSL, "GiReflCS",
"cs_5_0", ...)`). Schritt 3 hat diese gemeinsame Datei bereits um `giRvtAlbedo`,
`giRvtStretch`, `GiLand.rvtA/rvtB` und die Tabellen/Pool-Texturen (t14-19) erweitert — der
Autor hat dabei schon auf D3D11s Compiler Rücksicht genommen (Kommentar
`HlslSources.h:1587`: "`li` ... fxc does not take resource objects through a
ternary/local").

Weil D3D11 den Kernel selbst nie aufruft, bleibt die einzige verbleibende Frage: compiliert
der GEMEINSAME Text noch unter D3D11s Profil (`cs_5_0`, FXC)? Verifiziert auf zwei Wegen:

**Beweiskräftig ist nur Weg 2.** `kGiTraversalHLSL` + `kGiReflCSHLSL` aus `HlslSources.h`
extrahiert und mit demselben Profil wie D3D11 compiliert: `fxc.exe /T cs_5_0 /E GiReflCS
scratch.hlsl` → **compiliert fehlerfrei** (zwei vorbestehende Performance-Warnungen X3556,
unabhängig vom RVT-Code, nicht neu — siehe Zeilen 356/357 der extrahierten Datei, vor jeder
RVT-Zeile). Damit ist ausgeschlossen, dass Schritt 3 den von D3D11 mitcompilierten Text
kaputt gemacht hat.

Zusätzlich, aber NICHT als Beweis: der deployte `HorizonEditor.exe` headless mit
`HE_DUMP_RHI=D3D11 HE_DUMP_PATH=... HE_DUMP_QUIT=1` (eigenes, scratch `APPDATA`) gestartet —
Log zeigt `[startup] D3D11 shader prefetch: submitted=44 joined=40 cached=40 workerMs=80.6
unused=4 gi/GiShadowCS gi_refl/GiReflCS gi_refl/main gi_refl/main`, danach `Session summary:
... 0 warning(s), 0 error(s), 0 critical`. Das sagt NICHTS über Compile-Erfolg aus (siehe
Traps unten) — `finishStartup` (`D3DShaderPrefetch.h:204`) loggt nur, welche Slots niemand
per `take()` abgeholt hat, nie deren `hr`/`errors`; ein stiller FXC-Fehler im
Hintergrund-Job wäre hier unsichtbar geblieben. Nur bestätigt: der Prozess ist nicht
abgestürzt und hat sauber beendet.

`GILandGpu` ist auf D3D11 bereits auf 224 Byte synchronisiert (Schritt 3,
`D3D11Renderer.cpp:3373`, `static_assert`) — kein Struct-Drift.

## 3. Entscheidung

Nichts erzwungen: `supportsGIReflections` bleibt `false`. Das Aktivieren wäre eine
Kapazitäts-/Performance-Entscheidung außerhalb dieses Schritts (Thema 191) und würde den
dort dokumentierten +22-ms-Regress zurückbringen, ohne dass dieser Schritt etwas daran
ändert. Kein Code geändert.

## Handoff

- **Topic / step:** Thema 353 "GI-Reflexionen auf Windows nachziehen", Schritt 4 von 5 laut
  Queen-Plan (1 Baseline, 2 Sky-Bake, 3 RVT D3D12/Vulkan, **4 RVT D3D11 — dieser Schritt**,
  5 Drift-Wächter/Handoff). Schritt 5 ist NICHT Teil dieser Arbeit.
- **Branch / commit:** `claude/gi-rvt-windows`.
- **Done:** Geprüft und dokumentiert, warum D3D11 keine GI-Reflexion zeigt
  (`supportsGIReflections=false`, Thema 191 Schritt 4, unabhängiger Perf-Grund), und dass
  JEDER Aufrufer von `SetGIReflectionSettings` im Repo darauf gegatet ist oder D3D11 gar
  nicht erreichen kann (§1). Verifiziert, dass Schritt 3s gemeinsamer Shader-Text
  (`kGiReflCSHLSL`, auch von D3D11 mitcompiliert) unter D3D11s Profil (`cs_5_0`) weiterhin
  fehlerfrei compiliert.
- **Files touched:** keine Quelldatei — nur dieser Doc. (Geprüft, nicht verändert:
  `D3D11Renderer.cpp:10096`, `:4395`, `:8451`, `:3373`; `EditorApplication.cpp:3917,9643`;
  `GameApplication.cpp:3689-3691`; `EngineCheck.cpp:810-817,1601-1683`;
  `HlslSources.h:1501-1620`.)
- **Verified:** `fxc /T cs_5_0 /E GiReflCS` auf dem extrahierten `kGiTraversalHLSL +
  kGiReflCSHLSL` — fehlerfrei (2 vorbestehende X3556-Warnungen, siehe §2). Jeder Aufrufer von
  `SetGIReflectionSettings` im Repo gegrept und einzeln geprüft (§1) — keiner erreicht D3D11
  mit `enabled=true`. `he_tests -sf='*test_culling*,*test_gi_*,*test_rvt_*,*test_landscape_gi*'`
  (korrekt auf Dateinamen verankert, siehe `hive_lesson` #665 — ein nackter `*rvt*`/`*GI*`
  trifft in diesem Worktree-Pfad `...claude-gi-rvt-windows` jeden Test und filtert gar
  nichts): **184/184 grün**, 0 fehlgeschlagen. Kein Code geändert, also kein neuer
  Drift-Wächter nötig. Ein ungefilterter Volllauf (6627 Tests) zeigte 1 Fehlschlag außerhalb
  dieses Filters — nicht identifiziert (weder GI/RVT/Culling noch von diesem Schritt
  berührt; passt zu den vorbestehenden Flakes aus der "Pre-existing Vulkan/D3D/ctest noise"-
  Erinnerung), hier nicht weiter verfolgt, da kein Code dieses Schritts das verursacht haben
  kann.
- **Not verified:** kein Spiegel-Zeuge möglich (Feature ist abgeschaltet, kein Bild zu
  zeigen). Die tatsächliche Laufzeit-Kosten/Korrektheit von `giRvtAlbedo` auf D3D11, falls es
  je aktiviert wird — das wäre erst nach einem eigenen D3D11-Perf-Fix (Thema 191) prüfbar.
- **Decisions taken:** `supportsGIReflections` nicht angehoben, kein Workaround für den
  Thema-191-Regress gebaut — außerhalb des Schritts (Regel 2, keine ungebetene Erweiterung).
- **Decisions suggested, not taken:** Falls ein künftiger Schritt den Thema-191-Perf-Regress
  behebt (per-Frame-Immutable-Buffer in `updateGiAccel` durch einen frame-indizierten Puffer
  ersetzen), lohnt sich dieser Schritt erneut — der Shader-Text ist schon fertig, nur die
  Kapazität müsste dann angehoben und ein echter Spiegel-Zeuge aufgenommen werden.
- **Pending:** für dieses Thema nur noch Schritt 5 (Drift-Wächter auf alle Kopien ausweiten,
  finaler Handoff) — nicht Teil dieses Schritts, siehe Queen-Plan oben.
- **Traps:** die Prefetch-"unused"-Zeile (`D3DShaderPrefetch.h:223`) sagt NICHTS über
  Compile-Erfolg aus, nur dass niemand `take()` aufgerufen hat — ein stiller Compile-Fehler
  im Hintergrund-Job würde dort nicht auftauchen; nur ein direkter FXC-Lauf oder ein echtes
  Enable mit `timedD3DCompile`s Fehlerpfad zeigt das. `EngineCheck.cpp` hat ZWEI
  `SetGIReflectionSettings(enabled=true)`-Stellen, die auf den ersten Blick ungegatet
  aussehen (eine ist in Wirklichkeit von einem `if (supportsGIReflections)` umschlossen, die
  andere läuft nur mit `wp.api = OpenGL` fest verdrahtet) — beim nächsten Grep nicht an der
  Fundstelle selbst aufhören, den umschließenden Block/die Funktion lesen.
- **Next steps:** keine für diesen Schritt. Für Schritt 5: Drift-Wächter-Ausweitung prüfen
  (für D3D11 nicht nötig, da der Pfad nie läuft); für einen künftigen D3D11-Perf-Schritt:
  siehe "Decisions suggested, not taken".
