# MCP: `widget_screenshot` — ein Widget so sehen, wie Play es zeichnet (2026-12-07)

Anlass: ein Folien-Widget (`UI/Slide.hasset`) sah in Play kaputt aus — Pivot 0,5/0,5
statt 0/0, Skalierung „Stretch“ auf einem breiten Fenster, „← →“ nicht in der
Latin-1-Standardschrift. Über MCP war nichts davon sichtbar: `scene_screenshot`
zeichnet keine UI, `widget_tree` meldete keinen Pivot.

## Das Werkzeug

`widget_screenshot` (lesend, `mutates=false`), registriert in
`EditorApplication::setupMcpTools` über `registerWidgetScreenshotTool`
(`src/HE_Editor/McpToolsScreenshot.cpp`, Hooks `McpWidgetShotHooks` in `McpToolHooks.h`).

| Argument | Bedeutung |
|---|---|
| `path` | content-relativer Pfad des Widgets (Pflicht) |
| `width`, `height` | Viewport in Pixeln, 16..4096, ≤ 3840×2160; Standard: die Canvas-Größe des Widgets |
| `texts` | `{ "Elementname": "Text" }`; jedes Element dieses Namens mit `Text`-Eigenschaft; unbekannter Name → `not_found` mit der Liste |
| `background` | `'#rrggbb'`, `'#rrggbbaa'`, `[r,g,b(,a)]`, `'transparent'`, `'scene'`; Standard `#0c0c0e` |
| `output`, `name` | wie `scene_screenshot` (`inline` ≤ 2,5 MiB PNG, sonst `file`; `batch` trägt keine Bilder) |

Antwort: `width/height`, `canvas` (`authored`, `scaleMode`, `scale` [sx, sy], `units`),
`quads`, `renderer` (wer gezeichnet hat: Backend-Name oder `Software`), `backend`,
`texts` (Treffer je Name), `sandboxRefused` (Engine-Aufrufe, die die Sandbox abgelehnt hat),
`pngBytes`, bei `file` `path`.

**Wie das Bild entsteht.** Genau wie der „Try“-Modus des Designers (`refreshTryRun`):
ein Wegwerf-`WidgetManager` auf einer `HorizonCode::Runtime` mit den Design-Time-Services
(`HE::impl::designTimeCallApi`: keine Welt, keine Dateien, kein Netz), `createWidget`
(PreConstruct + Construct), `showWidget`, Text-Overrides per `setElementProp`, dann
`WidgetManager::extract(w, h)` — die Quads des Spiels. Theme, Theme-Modus, Textkatalog und
Sprache kommen aus dem Widget-Manager der Editor-Welt. Gezeichnet wird von
`IRenderer::RenderUIImage` (neu): Metal fährt `EncodeUIPass` (derselbe UI-Pass wie Frame und
Designer, inkl. Backdrop-Schnitt) in eigene Ziele und liest zurück; Software rastert auf der CPU.
OpenGL (`RenderUIPass` in ein eigenes FBO), Vulkan (`runUIPass` mit `m_uiViewportRP` in ein eigenes
RGBA8-Bild, ein Submit mit Warten), D3D11 (`renderUIPass` in ein eigenes Ziel, Staging-Readback)
und D3D12 lesen ebenfalls zurück (Nachtrag unten); nur wenn ein Backend `false` liefert, kommt das
Bild des Software-Rasterizers.

**Nur lesend.** Das Asset wird gelesen, wie der ContentManager es hält (die letzte committete
Designer-Änderung eingeschlossen, die auch Play laden würde). Overrides landen nur in der
Wegwerf-Instanz. Eigene Element-Materialien laufen unter `<pfad>@mcp-screenshot` und werden
vor der Rückkehr freigegeben. Während Play-in-Editor wird nicht abgelehnt: der Manager und der
Render-Pass sind eigene, die Play-Welt wird nicht berührt (live nicht ausprobiert, siehe unten).

**Transparent** ist gerades Alpha: der UI-Pass blendet „over“, über (0,0,0,0) kommt die Farbe
premultipliziert zurück und wird zurückgeteilt. **`scene`**: das Standbild aus
`RenderSceneImage` mit der Viewport-Kamera wird in das Ziel geladen, der UI-Pass zeichnet darüber.

## Daneben (getrennte Commits)

* `widget_tree`: jedes Element meldet `pivot`; mit `width`/`height` zusätzlich `rect` [x,y,w,h]
  in Pixeln (`uiElementRect` × Canvas-Skala) und `viewport.scale/units`; `canvas.scaleModeName`.
* `widget_set_properties` nimmt `Pivot` [x, y] (eigenes Feld, keine Zeile der Property-Tabelle;
  bewusst nicht in `UIElement::allProperties` aufgenommen, das hätte Details-Panel und HorizonCode
  geändert).
* `widget_set_canvas`: `width`, `height`, `scaleMode` (Name, tolerant gegen Leerzeichen/Groß-
  schreibung, oder 0..5).

## Handoff

**Erledigt**
- `IRenderer::RenderUIImage` (`IRenderer.h`), Metal (`MetalRenderer.mm`, nach `RenderUIPreview`),
  Software (`SoftwareRenderer.cpp`, nach `RasterizeUI`).
- `chooseOutput`/`deliverPng` aus `scene_screenshot` herausgezogen, von beiden Tools benutzt.
- Tests: `tests/test_mcp_tools_screenshot.cpp` (Abschnitt „widget_screenshot“),
  `tests/test_mcp_tools_widget.cpp` (Abschnitt „Pivot, the canvas …“).

**Verifiziert**
- `he_tests --source-file=*test_mcp_tools_screenshot.cpp,*test_mcp_tools_widget.cpp`: 59/59
  (darin die neuen Fälle: Stretch vs. Match Height bei 1672×724, Pivot 0/0 vs. 0,5/0,5,
  Standardgröße = Canvas, Text-Override nur in der Instanz und Datei byte-gleich, Hintergründe
  inkl. gerades Alpha, Ablehnungen).
- Release-Build `HorizonEditor` (macOS, Metal) grün; live gegen diesen Build mit privatem HOME
  und privater Kopie von `~/HorizonEngineProjects/Präsi` (Treiber nach dem Muster von
  `scripts/he_mcp_multiclient.py`): `tools/list` enthält das Tool; `UI/Slide.hasset` bei
  1920×1080, 1672×724, transparent und vor der Szene (1280×720) kommt als echtes Metal-Bild
  (`renderer: "Metal"`, 78 Quads, 0,05–0,14 s), inline als Bildblock nach dem Textblock.
  Das Bild zeigt Schrift, Theme, Corner Radius, Schatten wie der Designer; bei 1672×724 sitzt
  die oben-links verankerte Hinweisleiste der Folie sichtbar außermittig (Match Height macht den
  Canvas 2494 Einheiten breit) — genau die Art Befund, für die das Tool da ist.
- Live mit `texts: {"Hint": "← →  Folie wechseln", "Title": "Überschrift"}`: beide Overrides
  kommen an (Ü gezeichnet), die Pfeile fehlen im Bild — die Standardschrift hat sie nicht. Ein
  fehlendes Glyph meldet das Tool nicht im JSON, es ist nur im Bild zu sehen.

**Nicht verifiziert**
- Ein Aufruf während Play-in-Editor (es gibt keinen MCP-Weg, Play zu starten; der Code fasst die
  Play-Welt nicht an).
- Pixelvergleich gegen ein Play-Frame (nur angesehen, nicht gegen das Spielbild gediffed).
- Backdrop-Materialien; ein Widget mit Logik (die Folie hat keine), also auch `sandboxRefused`.
- Der deployte Editor (`out/deploy/Editor`) ist der alte Build und kennt das Tool erst nach
  einem neuen Deploy.

**Grenzen**
- Kein Display-Scale-Argument: `ConstantPixel` rechnet mit Skala 1 (ein Retina-Fenster in Play
  hätte 2). Safe-Area-Insets 0.
- Zeitpunkt t = 0: kein Tick, also keine laufenden Animationen/Clips, kein Hover/Fokus außer
  Start-Fokus.
- Backdrop-Materialien zeichnen auf Vulkan im Screenshot schlicht (ihr Schnappschuss gehört dem
  Viewport, nicht dem eigenen Ziel).

**Nächste Schritte**
1. Optional `displayScale`-Argument für `ConstantPixel`/Retina.

## Nachtrag: Claims — welches Asset ein MCP-Client gerade bearbeitet

Anlass: MCP-Änderungen waren im Editor unsichtbar (ohne offenen Tab gingen sie still auf die
Platte), und in einer Collab-Sitzung hielt ein MCP-Client keinen Lock auf das, was er schrieb.

**Was passiert.** Jeder Schreibzugriff, der durch das gemeinsame Schreib-Gate der Asset-Familien
läuft (`refuseAssetWrite`: widget, material, input, type, particle, animator, clip, sequence),
nimmt dem aufrufenden Client einen **Claim** auf das Asset (`McpAssetClaims.h`, Hook
`setAssetClaimGate` in `McpToolCommon.h`, Tools in `McpToolsClaim.cpp`):

- Der Tab des Assets öffnet sich **im Hintergrund** (`EditorTabs::openInBackground`, die Auswahl
  des Menschen bleibt) — nur für Typen, die einen Editor-Tab haben
  (`ContentBrowserPanel::hasEditorTab`, dieselbe Liste wie der Doppelklick).
- Im Tab-Balken steht der Tab **abgesetzt rechts** (`ImGuiTabItemFlags_Trailing`), in eigener
  Farbe, mit „[Claude]“ hinter dem Namen und einem Tooltip mit der Client-Nummer.
- Ein **anderer MCP-Client** wird mit `claimed_by_other` abgelehnt.
- In einer **Collab-Sitzung** hält der Claim den Asset-Lock (Lock-Sweep in `EditorApplication`,
  wie `m_collabUntabbedEdits`), auch wenn der Tab nie dirty wird — die meisten Familien schreiben
  direkt auf die Platte (das geht über `setOnAssetSaved` → `publishAsset` an die Peers).
  Die Tools der Peers bekommen `locked_by_other`.

**`asset_finish(path, save=true, close=true)`**: speichert einen dirty Tab (`EditorUI::saveAsset`;
schlägt das fehl, bleibt der Claim), gibt Claim und Collab-Lock frei und schließt den Tab, wenn der
Claim ihn geöffnet hat, er sauber ist und nicht vorne liegt. Ein Tab, den der Mensch schon offen
hatte, bleibt offen. `widget_save` bleibt, wie es war.

**Client weg**: seine Claims fallen ohne Speichern; ein sauberer, vom Claim geöffneter Tab
geht zu, ein dirty bleibt offen.

**HorizonCode-Klassen** (`hc_*`, eigenes Gate, Schlüssel = content-relativer Pfad): eine Klasse,
die der Klassen-Editor noch nicht hält, wird beim ersten Zugriff IN den Editor geladen
(`HorizonCodeClassPanel::ensureLoaded`, unter der Schreibweise, die ihr Tab bekommt — eine
Kopie, kein zweiter Stand), ein Schreibzugriff claimt sie (`claimAsset`) wie oben. Vorher musste
der Mensch den Tab erst öffnen. Level Script und Game Instance werden nicht geclaimt (keine
Content-Assets).

**Nicht abgedeckt** (eigene Gates): `asset_create/move/delete`, `prefab_*`, `scene_*`. Ein Client bekommt den Lock
einen Roundtrip nach dem ersten Schreiben (die bestehende optimistische Asset-Politik).

Schließt der Mensch den markierten Tab, öffnet der nächste Schreibzugriff desselben Clients ihn
wieder (find-or-push bei jedem Schreiben).

**Verifiziert**
- he_tests (Claim, `claimed_by_other`, Wiederöffnen, `asset_finish` inkl. fehlgeschlagenem Save
  und fremdem Tab, Client-gone); volle Suite grün.
- Live, ein Editor, zwei MCP-Clients: B bekommt `claimed_by_other`, nach `asset_finish` von A
  (`closed: true`) schreibt B; nachdem B getrennt hat, schreibt A wieder.
- Live, zwei Editoren in einer Sitzung (Host + Joiner, `HE_MCP_COLLAB_CONTROL=1`), beide
  Richtungen: `widget_set_canvas` (Tab nie dirty) → der andere Editor bekommt
  `locked_by_other`, sieht den neuen Canvas-Wert (die Plattenschreibung geht über
  `publishAsset` an die Peers), und darf nach `asset_finish` schreiben.
- Live, HC-Klasse ohne offenen Tab: `hc_get` lädt sie, `hc_add_node` von A claimt, B bekommt
  `claimed_by_other`, `asset_finish` speichert (`saved: true`) und schließt den Tab.

**Nicht verifiziert**: die Tab-Markierung als Bild — der Hidden-Modus hat keinen Dump der
ImGui-Oberfläche (`HE_DUMP_LIVE` zeigt nur den Viewport).

## Nachtrag: `widget_save` während Play-in-Editor

`widget_save` schreibt einen offenen Tab auch während Play, wie der Save-Button und Strg+S des
Designers (beide ohne Play-Sperre). Die Bearbeitungs-Tools bleiben in Play gesperrt. Live in Play
nicht ausprobiert (kein MCP-Weg, Play zu starten).

## Nachtrag: `RenderUIImage` auf allen GPU-Backends

- **OpenGL**: eigenes FBO je Aufruf, `RenderUIPass` auf geliehener Liste, `glReadPixels`, Zeilen
  gespiegelt (GL ist bottom-up; der Hintergrund geht gespiegelt hinein). Der UI-Pass blendet Alpha
  jetzt „over“ (`glBlendFuncSeparate(..., ONE, ONE_MINUS_SRC_ALPHA)` statt a·a) — Farbe unverändert,
  aber ein transparentes Ziel trägt die richtige Deckung.
- **Vulkan**: eigenes RGBA8-Bild + Framebuffer auf `m_uiViewportRP`, Clear bzw. Hintergrund per
  Kopie, `runUIPass` ohne Restart-Framebuffer, Kopie in einen Host-Puffer, `vkQueueWaitIdle` davor
  und danach. Blend war schon „over“.
- **D3D11**: eigenes RGBA8-Ziel, `renderUIPass`, Staging-Map; Szene-Pipeline danach wieder gebunden
  wie `RenderWorldPreview`. Blend war schon „over“.
- **D3D12**: siehe Commit.

**Verifiziert** (macOS, Release-Editor, `HE_DUMP_RHI`): Metal, OpenGL und Vulkan liefern dasselbe
Bild von `UI/Slide.hasset` bei 960×540, deckend und transparent (gegen Metal: OpenGL 0,00 %,
Vulkan 0,12 % der Pixel > 16 Stufen, Kantenglättung); `renderer` meldet jeweils das eigene Backend.
**Nicht verifiziert**: D3D11 und D3D12 — auf diesem Mac nicht baubar, erst die Windows-CI kompiliert
sie; live nie gelaufen.
