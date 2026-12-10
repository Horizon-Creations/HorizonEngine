# UI-Designer: mehr Layout-Kontrolle in Containern, alles in alles, Teilbaum verschieben

Stand 10.12.2026, `release/0.8.0`. Wunsch von Connor: mehr Kontrolle über das Layout in
Containern, jedes Element jedem anderen unterordnen können, ein Shortcut, der einen ganzen
Teilbaum verschiebt.

## Was es vorher schon gab (nicht neu gebaut)

Slot Fill, Slot Align H/V, Slot Padding je Seite (am Kind), Min/Max-Größe, Size To Content,
Grid mit Spuren/Spans, Wrap Box, Anker-Rechteck mit 16 Presets, `moveElement` mit Position
unter Geschwistern, Drei-Zonen-Drag im Hierarchiebaum, Wrap In, Change Type, Mehrfachauswahl.

## Neu

Alle Kürzel des Designers stehen gesammelt in [ui-designer-shortcuts.md](ui-designer-shortcuts.md).

**Container (UIBoxBase, `UIElements.h`):**
- `Justify` (Int, Combo): Start, Center, End, Space Between, Space Around, Space Evenly.
  Vertical/Horizontal/Scroll Box; Wrap Box je Zeile. Wirkt nur, wenn kein Kind Slot Fill hat.
  Rechnung einmal: `uiBoxJustifyOffsets` (`UIElement.cpp`).
- `Reverse Order` (Bool): Vertical/Horizontal/Scroll Box legen die Kinder von hinten an;
  Baum-, Zeichen- und Tab-Reihenfolge bleiben.
- `Padding Left/Top/Right/Bottom`: werden zu `Padding` ADDIERT (alte Assets unverändert);
  Box, Scroll, Wrap, Grid und Size To Content lesen `insetLeft()` usw.
- JSON: `paddingSides` [l,t,r,b], `justify`, `reverse`, nur geschrieben wenn gesetzt.

**Hierarchie:**
- `UIElement::refusesChildren()`: jedes Element darf Kinder haben, nur ListView nicht.
  `acceptsChildren()` bleibt der Designer-Default für Drops/neue Elemente.
  `canMoveElement`, Paste, Change Type und MCP folgen der neuen Regel.
- `uiMoveElementKeepingRect` (`UIWidgetTree.cpp`): Teilbaum umhängen, Anker + Pivot
  bleiben, Position/Größe werden im neuen Parent neu ausgedrückt (oder `landAt`). In eine
  Layout-Box: gestreckte Achse wird feste Größe.
- `uiStepElement` / `uiCanStepElement` (Up, Down, Out, In).

**Designer (`UIEditorPanel.cpp`):**
- Alt+Hoch/Runter: unter Geschwistern; Alt+Links: aus dem Parent (dahinter);
  Alt+Rechts: in das Geschwister darüber. Ctrl+Shift+M: „Move To…“-Popup mit Suche (Enter
  nimmt den ersten Treffer). Alles auch im Kontextmenü „Move“. Ein Undo-Schritt je Aktion.
- Hierarchie-Drag: Blätter haben jetzt eine schmale „hinein“-Zone (35–65 %); jeder Drop
  behält den Platz auf dem Canvas.
- Canvas: Ctrl(Cmd)-Drag hängt in das Element unter dem Zeiger (jeder Typ); ein Kind einer
  Layout-Box lässt sich ohne Taste herausziehen oder in der Box umsortieren (nur Container
  als Ziel). Grüner Rahmen + „Into <Name>“ + Einfügelinie zeigen das Ziel.

**MCP:** `widget_move` hat `keepRect` (Standard true) und `step` (up/down/out/in);
`widget_add`/`widget_move` verweigern nur noch ListView; `widget_types` meldet `takesChildren`.

## Handoff

- **Branch / commit:** release/0.8.0 (direkt, kein PR).
- **Verified:** Linux-Release-Build `he_tests` (ohne Assimp/Shaderc/ASTC/Steam Audio),
  neue Tests `test_ui_layout_hierarchy.cpp`, `widget_move keeps the rect…`
  (`test_mcp_tools_widget.cpp`), UI-Shot `ui shot: widget designer — layout controls and
  moving subtrees` (`test_widget_designer_ui.cpp`, Bilder angesehen), Help-Audit.
- **Verified Windows (NN-WS03, RTX 4070, @82f915d1):** Release he_tests + HorizonEditor,
  volle Suite 6883/6883, Help-Audit 1349/1349, UI-Shots angesehen (pixelgleich zu Linux),
  Editor versteckt auf D3D11 und D3D12 je 300 Frames ohne Fehler; 400-Kinder-Box 5.6 ms/10
  Frames, Thema-213-Bench (1873 Elemente) extract 1.2–1.7 ms ohne Vergleichslauf.
- **Not verified:** Mac/Metal nicht gebaut; Editor nicht interaktiv bedient
  (nur headless UI-Test); Kollaborations-Sync der neuen Moves nicht gesondert geprüft (läuft
  über denselben commitEdit wie jeder Drag).
- **Decisions taken:** Padding je Seite additiv statt Override; Justify ohne Wirkung bei
  Fill-Kindern; Grid ohne Justify (Spuren regeln das); `keepRect` Standard true.
- **Pending / fehlt noch:** Cross-Axis-Default am Container (heute nur Slot Align je Kind);
  Gap-Override je Kind; Reverse für Wrap Box; Mehrfach-Ziel-Vorschau im Canvas zeigt nur
  den Rahmen, keinen Geisterumriss.
- **Traps:** Anker-Preset 5 = Mitte (Index = Zeile*4+Spalte), nicht 4.
- **Next steps:** 1. Auf dem Mac im echten Editor einmal Ctrl-Drag und Ctrl+Shift+M
  durchklicken. 2. Handbuch-Kapitel (anderes Repo) um die Shortcuts ergänzen.

## Nachtrag: UI-Frame-Zeit (1d5b13d5)

* `uiCast<T>` (UIElements.h, Ende) statt `dynamic_cast` in UIWidgetTree.cpp und WidgetManager.cpp;
  neue Unterklasse einer gelisteten Klasse → in `HE_UI_TYPE_TEST` eintragen, der Test
  "uiCast answers what dynamic_cast answers" prüft es.
* `UILayoutScope`: flache `denseIndex`-Tabelle bei dichten IDs, dann keine Hash-Map pro Frame.
* Bench Linux (`-tc="UI layout scope: frame cost*" --no-skip`): extract 1,34 → 0,72 ms,
  processPointer 0,61 → 0,34, autosize+scroll 1,06 → 0,58, layout-questions 0,72 → 0,40.
* Nicht verifiziert: Windows/NN-WS03 und Mac. Nächste Kandidaten laut callgrind:
  solveGrid-Lambda (~4 %), `kids`-Hash-Map im Scope, `thread_local`-Zugriff in activeScope.

## Nachtrag 2: UI-Frame-Zeit Runde 2

* `UILayoutScope`: bei dichten IDs auch die Kind-Tabelle als Array (`denseKids`), keine Hash-Map pro Frame.
* `boxSlotRect` holt den Memo-Scope einmal pro Box (`memoScope`/`memoIn`) statt pro Geschwister.
* `memoizeValues(true)` übernimmt die Werte, die `uiApplyAutoSize` im selben Scope gelöst hat
  (BorrowedMemo behält sie, `kept`); `uiUpdateScrollExtents` verwirft sie, wenn es Offset,
  Extent oder Accordion-Körper ändert. Nur `WidgetManager::extract` nutzt das.
  Test: "values kept from auto-size match the walk" (test_ui_layout_scope.cpp).
* Bench Linux: extract 0,72 → 0,58 ms, processPointer 0,34 → 0,26, autosize+scroll 0,58 → 0,45,
  layout-questions 0,40 → 0,32. Gegenüber vor Runde 1: extract 1,34 → 0,58 (-57 %).
* Bekannt, nicht geändert: erster Frame eines neuen Widgets ist O(n²), weil jede geänderte
  Textgröße in Auto-Size das ganze Memo verwirft (1550 Verwerfungen im Bench, nur beim Laden).

## Nachtrag 3: erster Frame eines neuen Widgets

* Auto-Size verwirft bei einer geänderten Größe nicht mehr das ganze Memo, sondern markiert nur den
  Teilbaum (das Element, oder den Container, wenn er seine Kinder anordnet) mit einem Stempel
  (`dirtyAt`, O(1)). Veraltete Einträge werden lazy über die Elternkette erkannt (`staleSince`,
  `memoAt`, `gridAt`), nur solange `lastDirty != 0`.
* Bench (erster Frame, Auto-Size auf frischer Kopie): 5,05 → 3,6 ms. Rest ist inhärent bei
  sequenzieller Semantik (300 Texte in einer Box: jede Box-Neuberechnung O(n); Grid mit auto-Spalte
  wird pro geändertem Text neu gelöst).
* Linux-Wandzeit: processPointer/Layout-Abfragen im Bench ~10-15 % langsamer gegenüber aa8bd755, obwohl
  callgrind nur +2 % Instruktionen und gleiche Cache-Misses zeigt (Code-Layout?). Auf Windows/Mac prüfen.

## Nachtrag 4: Hit-Test / Abfragen pro Element

* Clip-Rect: `childClipOf` merkt pro Element, worauf es seine Kinder clippt (als Kanten, daher
  reihenfolgeunabhängig und wiederverwendbar); Rotation: `chainRotates` merkt, ob irgendwas in der
  Kette dreht (exakt != 0, damit kleine Winkel nicht wegfallen).
* `t_layoutScopes` mit `tls_model("initial-exec")` (nur Linux/GCC/Clang), `scopedIndexOf` forceinline.
* Bench Linux: processPointer 0,31 → 0,175 ms, layout-questions 0,39 → 0,21, extract 0,60 → 0,47.
