# Widget-System vollwertig (Thema 342): Bestandsaufnahme Controls und Themes

Stand: `release/0.8.0` @ 95719458f, Zweig `claude/widget-system-vollwertig`. Schritte 1 und 2 des Themas.
Nur gelesen (grep + gezielte Ausschnitte), nichts gebaut, kein Code geändert.

## 1. Controls (Schritt 1)

`UIWidgetType` (`src/HE_Core/include/UIWidget/UIElement.h:45`) hat 25 Typen, jeder eine Klasse in
`UIElements.h`, alle in `uiWidgetTypeRegistry()` (`UIElement.cpp:121`) und der Namenstabelle (`UIElement.cpp:144`,
On-Disk-Format, nur anhängen):

| Gruppe | Typen |
|---|---|
| Anzeige | Panel, Image, Text (mit Rich-Text), ProgressBar (mit `indeterminate`) |
| Eingabe | Button, CheckBox (auch als Switch), RadioButton, Slider, TextInput (`password`, `multiline`, Zahlenfeld über `steppers`/`step`/`min`/`max`), ComboBox, DatePicker, ColorPicker |
| Layout | VerticalBox, HorizontalBox, WrapBox, Grid, ScrollBox, Spacer, Splitter, TabBox, Accordion |
| Daten | ListView (Zeilenvorlage, Spalten), TreeView |
| Komposition | WidgetRef, NamedSlot |

Basis-Eigenschaften jedes Elements enthalten bereits Tooltip, Corner Radius, Cursor, Font (`UIElement.h:194`).

**Der Plan des Themas ist hier überholt.** Slider (`UIElements.h:416`), ProgressBar (`:451`) und ComboBox (`:792`)
existieren mit Render, Interaktion und Serialisierung, und die Designer-Palette bietet sie an
(`UIEditorPanel.cpp:7261` Gruppen, `:7271` Schleife über die Registry). Die Schritte 6 bis 10 sind damit im Kern
erledigt, bevor sie begonnen wurden.

Was tatsächlich fehlt (gegen das, was UMG/Qt/Web ab Werk haben):

1. **Slider**: nur `value/min/max` + drei Farben. Kein `step` (Rasten), keine vertikale Ausrichtung.
2. **Separator/Divider**: kein Typ; heute ein Panel mit 1 px Höhe.
3. **Kontextmenü / Popup-Menü** als Element: `AppMenu.h` ist die Menüleiste der App, kein platzierbares Element.
4. Nicht geprüft, ob vorhanden: Toast/Benachrichtigung, Range-Slider (zwei Griffe), Bild-Karussell.

Punkt 1 ist klein und passt in Schritt 6/7. Ob 2 und 3 gewollt sind, ist eine Entscheidung des Owners
(siehe Handoff), nicht dieses Schritts.

## 2. Material pro Element (Vorgriff auf Schritte 11 bis 13)

Auch das gibt es zum Teil: `UIElement::material` ist gemeinsamer Speicher in der Basis (`UIElement.h:684`),
wird lossless geschrieben/gelesen (`UIWidgetTree.cpp:2276`, `:2428`), ist eine Basis-Property
(`UIElement.cpp:1058`) und wird zur Laufzeit aufgelöst (`WidgetManager.cpp:295`). Der Designer zeigt den
Drop-Slot samt UI-Domain-Warnung (`UIEditorPanel.cpp:2726`).

Angeboten wird der Slot aber nur, wo `hasMaterialSlot()` true ist: **Panel, Image, Button**
(`UIElements.h:25`, `:81`, `:327`). Schritt 11 bis 13 schrumpft also auf: `hasMaterialSlot()` für weitere Typen
öffnen und je Typ entscheiden, welches Quad das Material bekommt (Slider: Track oder Fill? ProgressBar: Fill).
Serialisierung und Designer-Slot brauchen keinen neuen Code.

## 3. Themes (Schritt 2)

Kern: `UITheme.h` / `UITheme.cpp` (Daten, JSON, CSS), Anwendung in `UIWidgetTree.cpp:1506-1660`
(`uiThemeStylesFor`, `uiThemeValueFor`, `uiApplyTheme`).

| Ort | Stelle | Was |
|---|---|---|
| Element | `UIElement.h:562` `themeRoles`, `:638` `themeStyle`, `themeTag` | pro Element gespeicherte Bindung an Rolle/Stil; `UIWidgetTree.cpp:2499`, `:2641` lesen sie |
| Laufzeit | `WidgetManager.h:103-121`, `:1369` | `m_theme = uiDefaultTheme()` **immer gesetzt**, auch im Spiel |
| Laufzeit | `WidgetManager.cpp:586-602` | Widget-Asset nennt eigenes Theme (`tree.themeAsset`) |
| Laufzeit | `WidgetManager.cpp:729-760`, `:904` | setTheme / Preference / Systemmodus, Anwenden auf gepfropfte Elemente |
| Spiel | `GameApplication.cpp:944-962`, `:2849` | Projekt-Theme + `themeMode` aus der Config, System hell/dunkel |
| Config | `ProjectConfig.cpp:10,38,93,164` (v4-Tail), `ProjectExporter.cpp:1285`, `ProjectManager.cpp:2306,2436` | `theme` / `themeMode` in `.heproj` und Export |
| Script | `ScriptApi.cpp:390,410`, `EngineApi.cpp:1867,8314` (`UI.Theme.set`), `Engine/UI/Theme.h`, `Engine/UI.cpp:344` | Laufzeit-API |
| Content | `Enums.h:154,229` `AssetType::Theme`, `Assets.h:590`, `ContentManager.cpp:564,2511,3112,3291`, `ReachFilter.cpp:358` | Asset-Typ, Laden, Export-Erreichbarkeit |
| Editor | `ThemeAssetPanel.*`, `EditorUI.cpp:1066`, `EditorApplication.cpp:2414` (`applyProjectTheme`), `:14853` | Panel, Projekt-Theme im Editor |
| Editor | `ContentBrowserPanel.cpp:2667,2769,2947`, `:3954` (App-Menü), **`:4087`** (Spiel-Menü, „Theme" unter Data) | Erzeugen, Filter, Icon |
| Editor | `UIEditorPanel.cpp:2208` (Theme-Slot des Widgets), `:1293-1357` (Rollen-Menü je Property), `:4044`, `:4809`, `:7052` | Designer |
| Editor | `HcEditorUtil.cpp:2022`, `EditorHelp.cpp:10530`, `TutorialPanel.cpp:173`, `AssetStubWriter.cpp:79,154` | HC-Parameter, Hilfe, Tutorial, Stub |
| Tools | `src/HE_Tools/src/WidgetGen/main.cpp` | Generator schreibt Theme-Rollen |

Projekttyp: `ProjectData::appProject` (`.heproj` `"appProject"`, `ProjectManager.cpp:2131,2310`), zur Laufzeit
`ProjectConfig::appMode` (`ProjectConfig.h:51`). Es gibt **keinen** gemeinsamen Helper; vier Stellen fragen
`ctx.projectManager->currentProject().appProject` direkt ab (`UIEditorPanel.cpp:4996`, `:7411`,
`ContentBrowserPanel.cpp:3947`, `ProjectSettingsPanel.cpp:721`).

**Falle für Schritt 5:** Spiele-Widgets laufen heute durch `uiApplyTheme` mit dem eingebauten Default-Theme.
Elemente, deren Farben an Rollen gebunden sind (`themeRoles`), bekämen ohne Theme ihre Literalwerte und sähen
anders aus. „Themes nur für Apps" darf deshalb nur das **Wählen/Wechseln** abschalten, nicht das Anwenden des
Default-Themes, und `themeRoles`/`themeStyle`/`themeAsset` müssen weiter gelesen und geschrieben werden.

## Handoff

**Stand:** Schritte 1 und 2 fertig, reine Doku (dieses File). Worktree `F:\hw342`, kein Build-Tree angelegt.

**Verifiziert (grep/gelesen, Zeilen oben):** die 25 Typen und ihre Registry; Slider/ProgressBar/ComboBox
existieren samt Palette; `material` in Basis, Serialisierung, Designer-Slot; `hasMaterialSlot()` nur bei
Panel/Image/Button; alle Theme-Stellen der Tabelle; die vier direkten `appProject`-Abfragen.

**Nicht verifiziert:** nichts gebaut, kein Test gelaufen. Ob der Renderpfad ein Material auf einem
Nicht-Panel-Quad korrekt zeichnet (nur der Bind in `WidgetManager.cpp:295` gelesen). Wo im Editor das
Projekt-Theme gewählt wird (in `ProjectSettingsPanel.cpp` kein Treffer, vermutlich `ThemeAssetPanel`).
Wie viele bestehende Spiele-Widgets tatsächlich `themeRoles` tragen.

**Entschieden (Owner, 4.12.2026, Hive-Post 3122, ersetzt 3121):** der Plan hat jetzt 25 Schritte, Schwerpunkt
Materials. 5 Themes Laufzeit; 6 bis 8 Material für weitere Typen; 9 UI-Material kennt den Elementzustand;
10 Material-Vorlagen; 11 bis 13 Zustands-Effekte ohne Material (Hover-Effekte im Designer, Shader wird bei
Bedarf automatisch als UI-Material erzeugt); 14 bis 20 Slider-Raster/vertikal, radialer Fortschritt, Separator,
Kontextmenü, UI-Sounds, Eingabe-Symbol, Safe Area; 21 Bindung ohne Graph; 22 Fokus-Hilfe; 23 Welt-Widgets
(projiziert, ohne Tiefentest); 24 Spiel-Bausteine; 25 Abschluss. Dateien und Abnahme je Schritt stehen im Hive.
Für die Effekte gefunden: nur Button hat `hoveredColor`/`pressedColor` (`UIElements.h:319`).
**Korrektur:** der Zustands-Eingang für UI-Materialien existiert. Node „Element State"
(`MaterialGraph.h:142`, 0..1-Blend), gestempelt in `UIWidgetTree.cpp:3411-3427` auf jedes Quad, das das
Material trägt, auch im CPU-Pfad (`MatCpuEval.h:34`). Dazu Element Size/UV, Rounded Rect SDF, Border Distance,
Backdrop (Unschärfe), `UIElement::transition` (`UIElement.h:451`) und `st.hoverAmount()/pressAmount()`.
Schritt 9 ist deshalb übersprungen, Schritt 11 braucht nur noch die Effektliste.

**Nachtrag Schritte 3+4 (gleicher Tag):** `projectSupportsThemes()` in `ProjectManager.h` (nach `ProjectData`)
und `Hpak/ProjectConfig.h` (nach `ProjectConfig`). In Spiele-Projekten nicht mehr angeboten: „Theme" im
Neu-Menü (`ContentBrowserPanel.cpp`, Data-Untermenü), Theme-Sektion der Designer-Details und Theme-Knopf der
Designer-Leiste (`UIEditorPanel.cpp`, Zustands-Vorschau daneben bleibt). Verifiziert: Release-Build
`F:\hw342b` (HorizonEditor, he_tests), `he_tests` 6875/6875 grün (21 übersprungen), Help-Audit 1347/1347.
Nicht verifiziert: kein Blick in den laufenden Editor, kein neuer Test für die Sichtbarkeit (Schritt 14 macht
Screenshots). Bewusst offen gelassen: bestehende Theme-Assets bleiben in Spielen sichtbar und im Theme-Panel
öffnbar, das Rollen-Menü je Property (`UIEditorPanel.cpp:1293`) bleibt, MCP `asset.create type=Theme` bleibt.

**Nachtrag Schritte 5 bis 8 (gleicher Tag, Zweig @ 9cf498174):** Schritt 5: `WidgetManager::setThemeSwitching()`
(`WidgetManager.h`), gesetzt in `GameApplication.cpp` (nach `m_appMode`) und `ThemeAssetPanel::applyProjectTheme`;
`ScriptApi::setTheme/setThemeMode` kehren in Spielen mit Warnung zurück; „Use for this Project"/„Starts in" nur
in Apps. Von mir entschieden, kippbar: gespeichertes Projekt-Theme und Hell/Dunkel des Desktops wirken in
Spielen weiter. Schritte 6 bis 8: `hasMaterialSlot()` bei ProgressBar, Slider, CheckBox (`UIElements.h`), `mat`
an Füllung bzw. Feld (`UIElement.cpp`, render der drei Typen); der Designer-Slot kommt von selbst. Verifiziert:
`he_tests` 6877/6877, Help-Audit 1347/1347, neue Tests in `test_ui_theme.cpp` und `test_ui_widgets.cpp` (Ende).
Nicht verifiziert: kein Pixelbild mit echtem Material, kein Blick in den laufenden Editor. Grenze: die
Material-UV spannt über das Füll-Quad, ein Verlauf staucht sich mit dem Füllstand.

**Nachtrag Schritt 10 (eadd510e8):** vier fertige UI-Materialien `Engine/Materials/UI_{Sheen,Pulse,Glow,Dissolve}`.
Graph-Bauer in `MaterialGraph/UIEffectMaterials.h/.cpp` (HE_Core), `mat_gen` schreibt sie nach seinen vier
Materialien (UUID `{0x604+i, 1}`), die `.hasset` sind eingecheckt. Der Designer-Slot zeigt sie ohne Code
(`assetFiles` läuft auch über den Engine-Root, Filter `isUiDomainMaterial`). Verifiziert: `he_tests` 6881/6881;
neu: CPU-Auswertung je Vorlage (`test_mat_cpu_eval.cpp`), Cross-Compile Metal/GLSL410/HLSL/SPIR-V und
Tripwire „Datei == Bauer" (`test_material_graph.cpp`); `mat_gen` zweimal gelaufen, bytegleich. Nicht verifiziert:
kein Bild auf echter GPU, nicht im Editor ausgewählt, kein Export mit einer Vorlage, Tripwire ohne
Negativkontrolle. Die bestehende Bibliothek `Engine/MaterialFunctions` (Sheen, Pulse, State Tint, Focus Ring …)
sind Bausteine für eigene Graphen; die Vorlagen rufen sie bewusst nicht auf (flach, ohne ContentManager).
Nebenbefund, nicht angefasst: `mat_gen` erzeugt `Water.hasset` anders als eingecheckt (die drei anderen gleich).

**Nachtrag Schritt 11:** Zustands-Effekte ohne Material. `UIElement::stateEffects[4]` (Hovered, Pressed,
Focused, Disabled; `UIStateEffect` = Tint rgba mit a als Stärke, Scale, Offset) in `UIElement.h` neben
`transition`. Angewandt in `uiEmitElement` auf die fertigen Quads (Tint nur eigene Quads ohne Schatten;
Scale/Offset um die Rect-Mitte, alle Längen des Quads mit). Kinder erben über `UIElementRenderState::inherited`,
das `WidgetManager::extract` aus der Elternkette faltet (`uiStateEffectXform`). Zwölf Basis-Properties
(„Hovered Scale/Tint/Offset" …), JSON `stateEffects.{hovered,…}` nur wenn gesetzt, `WidgetProperty` um zwölf
Einträge verlängert. Vom Owner entschieden (04.12.): ein Hover-/Pressed-Effekt macht ein Element NICHT von
selbst interaktiv; dafür gibt es den Schalter „Takes Pointer" (`UIElement::takesPointer`, Standard aus,
`isInteractive`). Blendzeit ist die bestehende `transition`, auch für Focused und Disabled: der Tick merkt sich,
was er zuletzt sah (`Instance::blendFocusElem`, `blendDisabled`), ein `blends`-Eintrag lebt nur auf dem Weg,
damit ein dauerhaft fokussiertes oder deaktiviertes Element die App nicht wach hält.
Grenzen: Hit-Test, Fokusring und Clip bleiben am Ruhe-Rect; der Designer-Canvas (`UIEditorPanel.cpp:4445`)
füllt `inherited` nicht, die Zustandsvorschau zeigt also nur den eigenen Effekt, Kinder bleiben stehen
(Schritt 13). Nicht verifiziert: kein Bild im Editor oder Spiel, nur Quad-Werte im Test.

**Nachtrag Schritt 12:** Shader-Effekte mit automatisch erzeugtem Material. `UIStateEffect` hat zusätzlich
`glow` (rgba, a = Stärke), `sheen`, `desaturate`; Properties „<Zustand> Glow/Sheen/Desaturate" nur bei Typen
mit Material-Slot (`BaseOffer::MaterialSlot`). `buildUIStateEffectMaterial(fx)` und
`uiStateEffectMaterialPath(fx)` in `MaterialGraph/UIEffectMaterials.*`: ein flacher Graph, Treiber
`ElementState`, alle Werte als Konstanten. `WidgetManager::resolveElementAssets` registriert ihn bei leerem
Material-Slot unter `mem://ui-state-fx/<Werte>` (`registerMaterial` + `regenerateMaterialFromGraph`), gleiche
Werte teilen ein Material, ein eigenes Material gewinnt. Der an die Shader gestempelte Zustand
(`uiState`) nimmt jetzt dieselben vier Blendwerte wie die Quad-Effekte (Focus/Disabled blenden, Disabled über
die Elternkette). Grenzen: ein Shader je Wertekombination (Werte animieren = neuer Shader je Wert, deshalb
nicht tun); Glow-Breite 12 px und Sheen-Tempo fest; Änderung zur Laufzeit wirkt über die Script-Pfade
(`uiPropChangesAssets`), nicht über `WidgetManager::setElementProp` (das löst auch „Material" nicht neu auf).
Nicht verifiziert: kein Bild auf GPU oder im Editor, kein Export; geprüft sind CPU-Auswertung,
Cross-Compile und die Registrierung.

**Nachtrag Mac (05.12., Worktree `.claude/worktrees/widget-342`, Release-Build `out/build/release`):**
erster Lauf der Schritte 5 bis 12 auf Metal, OpenGL und dem Software-Renderer. Zeuge:
`python3 scripts/he_shot.py out.png UITEST=effects RHI=Metal|OpenGL|Software TOD=0.5 COVERAGE=0 CLOUDMODE=0`,
Negativkontrolle `UITEST=effects-off` (Block in `EditorApplication.cpp`, `HE_DUMP_UITEST=effects`: 13 Kacheln,
Material auf ProgressBar/Slider/CheckBox, die vier Vorlagen, Hover per Zeiger, drei Disabled-Effekte, rundes
Panel mit Rand, Bild mit Textur). Bild: ![Metal, oben an, unten aus](widget-system-342-bilder/metal-effects-an-aus.jpg)
Drei Funde, alle behoben:
1. **Schritt 12 ersetzte die Fläche.** Das erzeugte Material lag AUF dem Flächen-Quad, die Material-Pipeline
   kennt aber weder Rand noch Verlauf, Innenschatten, Textur, Rundung oder Alpha: ein rundes Panel mit Rand
   wurde mit einem Hover-Glow eckig und randlos (alle drei Backends,
   ![vorher](widget-system-342-bilder/vorher-kachel11-erzeugtes-material.jpg)). Jetzt: das erzeugte Material
   ist NUR das Licht (Translucent, Alpha = Stärke × eigene Kontur × Vertex-Alpha), `uiEmitElement` hängt dafür
   ein eigenes Quad ÜBER die Quads des Elements (`UIWidgetTree.cpp`, `fxOverlay`: Material-UUID ohne Pfad am
   Element). Desaturate rechnet auf den Quad-Farben neben dem Tint (Füllung, Rand, Verlauf, Text), braucht
   keinen Shader, ist deshalb auf JEDEM Typ angeboten und kein Teil des Material-Schlüssels mehr.
   Von mir entschieden, kippbar: eine TEXTUR bleibt bei Desaturate farbig (steht in der Hilfe); ein Rand liegt
   unter einem Glow voller Stärke.
2. **Die vier Vorlagen waren compilerabhängig.** `b.op(T::Add, b.k(1), b.k(2))` legt die Nodes in der
   Reihenfolge an, in der der Compiler Argumente auswertet (MSVC rechts zuerst, clang links zuerst); der Test
   „Datei == Bauer" war auf dem Mac rot. `canonical()` in `UIEffectMaterials.cpp` nummeriert jeden Graphen vom
   Output aus neu, die vier `.hasset` sind mit `mat_gen` neu erzeugt (zweimal, bytegleich). Auf Windows
   gegenprüfen: `ctest -R test_material_graph` muss dort ohne neues `mat_gen` grün sein.
3. `test_editor_help` verlangt für einen neuen Hilfe-Scope eine Zeile in `kAreas` (`EditorHelp.cpp`).

**Nachtrag Schritt 13:** Abschnitt „Effects" in den Designer-Details (`UIEditorPanel.cpp`, vor „Interaction"):
Zustand wählen (schaltet die Zustands-Vorschau der Leiste mit), „Add Effect" (Tint, Scale, Offset, Desaturate,
bei Typen mit Material-Slot Glow und Sheen), je Effekt eine Zeile mit „Remove", dazu Transition und Takes
Pointer; Hinweis, wenn ein eigenes Material Glow/Sheen ersetzt. `emitTreeQuads` faltet die Elternkette in
`inherited`, Kinder gehen in der Vorschau mit. Kein Software-Hinweis: der Software-Renderer zeichnet die
Effekte (Bild oben, dritter Lauf). Verifiziert: Test „a hovered parent's state effect moves its children"
(`test_widget_designer_ui.cpp`, Bild angesehen), Help-Audit 1357/1357, `ctest` Release.
Nicht verifiziert: D3D11/D3D12/Vulkan (Windows), kein Export, kein Klick durch „Add Effect" im Test (nur
gezeichnet). Grenze: der Auswahlrahmen bleibt am Ruhe-Rect.

**Nachtrag Schritt 14:** `UISlider` hat „Step" (Raster ab Min, 0 = keins) und „Vertical" (unten → oben).
`UISlider::snapped()` (`UIElements.h`) ist die eine Stelle fürs Raster: Ziehen (`WidgetManager.cpp`,
Slider-Drag) und Tasten (`navigate`) gehen beide hindurch; teilt Step die Spanne nicht, endet das Raster am
letzten Wert unter Max. Vertikal nimmt Hoch/Runter, Links/Rechts wandern weiter. JSON nur wenn gesetzt.
Designer-Zeilen kommen aus der Property-Tabelle. Verifiziert: Test „Slider: a Step snaps drag and keys…"
(`test_ui_widgets.cpp`), `ctest` Release, Help-Audit. Nicht verifiziert: kein Bild des vertikalen Sliders
auf einer GPU (dieselben drei Quads wie waagerecht, nur andere Rechtecke). `setProp("Value")` aus Script
rastet nicht ein (nur Eingabe tut es).

**Nachtrag Schritt 15:** `UIProgressBar` hat „Radial" und „Start Angle" (Grad, 0 = oben, im Uhrzeigersinn).
Nicht über gedrehte Segment-Quads (durchscheinende Füllfarbe würde an Überlappungen doppelt blenden), sondern
EIN Füll-Quad über das ganze Rechteck mit einem erzeugten Material (`buildUIRadialFillMaterial`,
`mem://ui-radial-fill`, `UIEffectMaterials.cpp`): zwei Halbebenen durch die Mitte, auf den Umriss des Balkens
geschnitten (voll gerundet = Kreis, eckig = Cooldown über einem Icon). Menge, Startwinkel und Alpha reisen in
`uiState` (x, y, z) des Füll-Quads: kein neues Quad-Feld, kein Backend-Shader angefasst, ein Shader für alle
Balken und Werte. Enden im Erzeuger (`UIProgressBar::render`): 0 = kein Füll-Quad, 1 = schlichtes Quad.
Indeterminate + Radial = ein umlaufendes Viertel. Das Material des Elements gilt für die radiale Füllung nicht.
Dabei gefunden: ein UI-Material bekommt von der Quad-Farbe nur rgb, NIE die Alpha. Darum setzt
`uiEmitElement` die End-Alpha des Füll-Quads in `uiState.z`, und das Zustands-Licht aus Schritt 12 wird jetzt
mit der Deckkraft des Elements skaliert (vorher leuchtete ein ausgeblendetes Element voll weiter).
„Start Angle" ist als `WidgetProperty::StartAngle` in der Script-API (angehängt), also auch animierbar.

![Radial an (oben) und aus (unten), Metal](widget-system-342-bilder/metal-radial-an-aus.jpg)

Verifiziert: CPU-Test der Maske bei 0.25/0.5/0.75 + Startwinkel + Alpha (`test_mat_cpu_eval.cpp`), Erzeuger-Test
(`test_ui_widgets.cpp`, „ProgressBar: a radial fill…"), Kacheln 13-15 im Blatt `HE_DUMP_UITEST=effects` auf
Metal, OpenGL, Software (Differenz ≤ 1/255), `ctest` 419/419, Help-Audit 1357/1357.
Nicht verifiziert: D3D11/D3D12/Vulkan (dort zeigt das Blatt auch, ob Element UV oben-unten gleich liegt: die
70%-Kachel muss rechts beginnen und UNTEN herum laufen); umlaufendes Viertel (Indeterminate) nur gerechnet,
kein Bild. Kein Ring (Loch in der Mitte), nicht verlangt.

**Nachtrag Schritt 16:** Neuer Typ `Separator` (ans Ende von `UIWidgetType`, Registry, Namenstabelle;
`UISeparator` in `UIElements.h` vor Spacer). Linie durch die MITTE des Rechtecks, „Thickness" dick, „Color",
„Vertical"; das Rechteck um die Linie ist ihr Abstand. Vertical zu setzen dreht das Rechteck mit (sizeX/sizeY
getauscht, `uiprop::custom`). In Layout-Boxen füllt er die Querachse ohne Zutun (Slot-Ausrichtung ist ab Werk
Fill). Palette: Gruppe Layout, eigenes Icon; Help „UI Palette/Separator", „UI Widget/Thickness";
`WidgetProperty::Thickness` angehängt. Verifiziert: Test „Separator: a line through the middle…"
(`test_ui_widgets.cpp`, Spalte + Zeile + Datei-Rundreise), Help-Audit 1357/1357, `ctest` bis auf
`test_collab_controller` (einmal rot im Parallellauf, allein grün: Netz-Timing, nicht berührt).
Nicht verifiziert: kein Bild (ein einfarbiges Quad), kein Klick in der Palette. Kein Theme-Stil für Separator.

**Nachtrag Schritt 17:** Neuer Typ `ContextMenu` (angehängt). `UIContextMenu` leitet von `UIComboBox` ab
(dafür ist `UIComboBox` nicht mehr `final`, `optionHeight()` virtuell): es IST die offene Liste ohne Kasten,
und der ganze Dropdown-Code des `WidgetManager` (Karte, Zeilen, Hervorhebung, Pfeiltasten, Enter, Escape,
Klick daneben) bedient beide unverändert über `dynamic_cast<UIComboBox*>`. Eigene Stellen: `comboListRect`
(Anker am Zeiger, an den Canvas-Rand zurückgeklappt), `pickDropdownOption` (Combo: nur bei Änderung, Menü:
jedes Mal, hält keine Auswahl), `openContextMenuAt` / `openContextMenu(widget, name)`, und im Zeiger-Pfad das
Öffnen beim LOSLASSEN der rechten Taste über dem Elternelement oder allem darin (beim Drücken geöffnet würde
dieselbe Taste es beim Loslassen wieder schließen). Properties: Options, Row Height, FontSize, drei Farben,
„Open On Right Click". Breite der Karte = Breite des Elements. Script/HorizonCode: `UI.Widget.openMenu`
(„Open Menu", alle Schichten + Node-Doku). Designer: Griff mit Aufschrift auf dem Canvas, Palette „Input", Icon.
Von mir entschieden, umkehrbar: das Event ist das vorhandene `OnSelectionChanged` (Index), kein neues
`OnSelect` (ein neuer Event-Name müsste durch Runtime, Lua und Python); kein Oberflächen-Stil am Menü.
Verifiziert: Test „ContextMenu: a right-click on its parent…" (öffnen, wählen, zweimal dieselbe Wahl, daneben
klicken, Rand-Klappen, Pfeile + Enter, per Name öffnen, Schalter aus), `ctest` 419/419, Audit 1357/1357.
Nicht verifiziert: kein Bild der offenen Karte (derselbe Zeichen-Code wie die ComboBox-Liste), kein Lauf
über Lua/Python, kein Untermenü, keine Trennzeilen oder deaktivierte Einträge (nicht verlangt).

**Nachtrag Schritt 18:** `UIElement::hoverSound / clickSound / focusSound` (Audio-Asset-Pfade, Basis-Properties
„Hover Sound" / „Click Sound" / „Focus Sound", angeboten nur bei `interactive()` über `BaseOffer::Interactive`;
JSON nur wenn gesetzt). Der `WidgetManager` kennt kein Audio (HE_Core unter HE_Scene), also eine Senke:
`setSoundSink(std::function<void(const std::string&)>)`, gefeuert aus `playElementSound` beim Hover-Eintritt,
am Anfang von `activateElement` und an den drei Fokus-Stellen; leere Pfade und deaktivierte Elemente schweigen.
Verdrahtet in `GameApplication.cpp` und `EditorApplication.cpp` (Asset laden, `m_audioEngine.play`). Designer:
drei Asset-Slots vor „Tooltip". Verifiziert: Test „UI sounds: hover, click and focus each hand their asset to
the sink, a disabled element none", die zwei festgenagelten Basis-Property-Tests (81 Zeilen; ein Panel bietet
die Sound-Zeilen nicht an), `ctest`, Audit 1357/1357. Nicht verifiziert: nichts wurde gehört (kein Lauf mit
Ton), keine eigene Lautstärke/Bus pro UI-Sound (spielt wie jeder 2D-Sound der Engine).

**Nachtrag Schritt 19:** Neuer Typ `InputGlyph` (angehängt): eine Tastenkappe (Farbe, Text Color, FontSize,
AutoSize, Font-Slot) mit dem Namen der Bindung der „Input Action" (Asset-Pfad, Stamm = Aktionsname). Der
`WidgetManager` fragt in `tick` jede Glyphe über `setInputGlyphSource` und schreibt die Antwort ins transiente
`shown`; die Kappe misst sich daran (ein Buchstabe = Quadrat, „Left Shoulder" = breiter). Ohne Quelle oder bei
leerer Antwort steht der Aktionsname da (Designer, Editor ohne Play). Quelle in beiden Apps:
`PlayerHost::glyphName(action, player=0)` = ERSTE Bindung auf dem zuletzt angefassten Gerät, sonst die des
anderen. Das Gerät merkt sich `PlayerHost::tick` je Spieler (`LocalPlayer::lastDevice`) vor dem
Rebind-Schweigen: etwas Gehaltenes entscheidet (Taste, Maustaste, Pad-Knopf, Stick über 0,5), nie Mausbewegung
oder ein ruhender Stick; beides zugleich lässt es stehen. Verifiziert: Tests „InputGlyph: the keycap carries…"
und „PlayerHost: glyphName follows the device in hand…", `ctest` 419/419, Audit 1357/1357. Von mir entschieden,
umkehrbar: nur Spieler 1; Text statt Symbolbild (die Engine hat keine Tasten-/Pad-Grafiken; ein Bild je
Bindung wäre ein Atlas plus Namenstabelle); keine Script-Zeile für `glyphName`.

Die Kappe ist auf Metal gesehen (Kachel 16 des Blatts `HE_DUMP_UITEST=effects`, neben der Checkbox, zeigt „Jump").

**Nachtrag Schritt 20:** Neuer Typ `SafeArea` (angehängt, Container, zeichnet nichts, startet über das
Elternrechteck gestreckt). `uiElementRect` beschneidet sein Rechteck auf Canvas minus Rand; der Rand je Kante
ist das Größere aus Geräte-Inset (`UIWidgetCanvas::safeLeft/Top/Right/Bottom`, Canvas-Einheiten) und der
Property „Overscan" (Prozent des Canvas je Seite, 0–15, für Fernseher, die kein System meldet). Die Insets
setzt `WidgetManager::setSafeInsets(l,t,r,b)` in Viewport-Pixeln; beide `resolveCanvas` rechnen sie um. Das
Spiel füttert sie pro Frame aus `SDL_GetWindowSafeArea` des Hauptfensters (`GameApplication.cpp` nach
`setDisplayScale`). Designer: grüner Rahmen „Safe Area", Palette „Layout", Icon; Overscan wirkt dort ohne Gerät.
Verifiziert: Test „SafeArea: its children stay out of…" (ohne Rand = Elternrechteck, Overscan allein, Inset
gegen Overscan je Kante, JSON nur wenn gesetzt), Container-Liste nachgezogen, Audit 1357/1357. Nicht
verifiziert: kein Lauf auf einem Bildschirm mit Kerbe (dieser Mac meldet im Fenster keine); der Editor-Play-
Viewport bekommt keine Insets (ein ImGui-Bereich hat keine Kerbe); Nebenfenster nutzen die des Hauptfensters.
Von mir entschieden, umkehrbar: kein Schalter je Kante.

**Nachtrag Schritt 21:** `UIElement::varBindings` (Property → Variablenname, drittes Geschwister von
`themeRoles`/`textKeys`; JSON `varBindings` nur wenn gesetzt). Am Ende von `WidgetManager::tick` (nach den
Tick-Skripten, also im selben Frame sichtbar) schreibt der Manager für jedes gebundene Element
`rt().getVariable(scriptId, name)` in die Property; Elemente eines eingebetteten Widgets lesen die Variablen
IHRES Graphen (innerster Embed). Umrechnung in `uiPropFromScriptValue` (`WidgetManager.h` unten): Zahl↔Zahl,
Bool→Bool, Vec2→Vec2, Color/Vec4→Color, Zahl/Bool/String→String (Int ohne Nachkommastellen, sonst `%.6g`).
Designer: Abschnitt „Bindings" am Element (Liste, Remove, „Add Binding" → Property → passende Variablen des
Graphen oder „New Parameter", das einen `UIWidgetParam` mit dem Property-Namen anlegt; vorhandene Parameter des
Elements werden angezeigt). Verifiziert: Test „Variable bindings: a bound property follows…", `ctest` 419/419,
Audit 1359/1359. Nicht verifiziert: der Abschnitt wurde nicht am Bildschirm gesehen (Schritt 25); kein Lauf
mit kompiliertem Graph (`getVariable` ist der gemeinsame Weg beider Backends). Bekannte Grenze, im Code als
`shortcut:` vermerkt: eine Bindung an eine umbenannte Variable zeigt 0. Von mir entschieden, umkehrbar: nur
eine Richtung (Variable → Property), keine Formatvorlage („Score: {0}"), keine Asset-Properties und Listen.

Nachgezogen nach Review: Bindungen rufen nach dem Schreiben `afterScriptWrite` (wie ein Set-Property-Knoten),
der Designer markiert eine Bindung an eine nicht mehr vorhandene Variable als „(missing)", und der
Safe-Area-Test prüft die Pixel→Canvas-Umrechnung bei skaliertem Canvas (800×400 auf 400×200).

**Nachtrag Schritt 22:** Die Richtungswahl ist jetzt `HE::uiNavTarget(tree, canvas, from, dir, focusable)`
(`UIWidgetTree.cpp`, vor `uiResolveCanvas`); `WidgetManager::navigate` ruft sie mit
`isFocusable && onKeyboardRoute`, der Designer mit der Antwort des Elements selbst. Neu:
`UIWidgetTree::startFocus` (Element-Id, JSON nur wenn gesetzt). `showWidget` fokussiert es, wenn im Widget
nichts fokussiert ist, das Widget die Eingabe hat (`takesInput`, also nicht hinter einem offenen Dialog) und
das Element fokussierbar ist; `navigate` landet ohne Fokus zuerst dort. Designer: Werkzeugleiste „Focus"
(`st.showFocusPaths`, Hilfe `ui.focus-paths`) zeichnet je fokussierbarem Element einen Punkt, je Richtung einen
Pfeil zum Ziel und einen Ring „Start"; Häkchen „Start Focus" im Abschnitt Interaction (eins je Widget).
Verifiziert: Test „Start Focus: shown with it focused; uiNavTarget is the walk the arrows take" (L-Anordnung,
JSON, zeigen, erneut zeigen, erster Pfeil, hinter einem Modal), `ctest` 419/419, Audit 1360/1360. Nicht
verifiziert: die Pfeile wurden nicht am Bildschirm gesehen (Schritt 25). Grenze: der Designer kennt keine
laufenden Graphen, ein nur durch einen Event-Knoten klickbares Element fehlt im Bild; eingebettete Widgets
bringen ihren eigenen Start-Fokus nicht mit.

**Nachtrag Schritt 23:** Welt-Widgets. `WorldWidgetComponent` (`widgetAsset` als Pfad, `offset`, `maxDistance`,
`visible`; Schlüssel `worldwidget`) hängt ein Widget-Asset an eine Entity. Entschieden (Hive-Entscheidung):
AUF das Bild projiziert, nicht im Raum gezeichnet. Also gleiche Größe in jeder Entfernung, keine Verdeckung
durch Geometrie; `UIRenderMode::WorldSpace` bleibt unbenutzt. Aufbau:
- Platzierung an einer Stelle: `UIWidgetTree::placed/placeX/placeY` (Laufzeit, nicht in der Datei) →
  `uiResolveCanvas` liefert einen Canvas in Autorengröße, 1 Einheit = 1 geräteunabhängiges Pixel, mit
  `UIWidgetCanvas::originX/Y`; `canvasRectOf` (`UIWidgetTree.cpp`) ist das Rechteck der Wurzel. Unterkante Mitte
  steht auf dem Punkt. `WidgetManager::setWorldPlacement / worldPlacedWidgets`.
- `HE::syncWorldWidgets` (`WorldWidgetSystem.cpp`, vor `widgets().tick` in Spiel und Editor) legt Instanzen an
  und räumt sie ab; `HE::placeWorldWidgets` läuft in `RenderExtractor::extractUI` (Hauptfenster) mit der Kamera
  des Frames: zeigen/verstecken nur bei Wechsel des Urteils (hinter der Kamera, `maxDistance`, `visible`,
  Entity aus), Z unter allen Bildschirm-Widgets, fern unter nah. Nicht auf der Tastatur-/Gamepad-Route.
- Skript: `UI.Widget.ofEntity` („World Widget Of"). Inspector: Abschnitt „World Widget", Add Component → Gameplay.
- Nebenbei behoben: `UIWidgetTree::operator=` kopierte `startFocus` nicht (Schritt 22).

Verifiziert: Test „World widgets: the plate stands on its entity's point and goes with it" (33 Prüfungen),
`ctest` komplett, Audit 1363/1363, Metal-Bild `docs/images/widget-342-world-widgets-metal.png`
(`he_shot.py … UITEST=world PITCH=0`: zwei Würfel, Schild mittig auf der Oberkante, nahes über fernem).
Nicht verifiziert: Lauf im Spiel bzw. in Play (der Zeuge läuft im Editor ohne Play), GL, D3D/Vulkan
(Windows). Gepacktes Spiel nicht eigens exportiert: der Verweis ist ein `.hasset`-Pfad in der Szene, die Form,
die `test_reach_filter.cpp` („every spelling of a reference is found", „loads by path from the pak") abdeckt;
eine UUID hätte `pathForId` gebraucht, das im Pak nichts kennt, deshalb der Pfad. Grenzen: ein Dropdown/Kontextmenü in einem Schild wird noch gegen einen Canvas am
Ursprung geklemmt (`shortcut:` bei `setWorldPlacement`); der Software-Renderer extrahiert keine Kamera, dort
steht ein Schild falsch (Apps haben keine Welt).

**Nachtrag Schritt 24:** Sechs Spiel-Bausteine im Generator (`src/HE_Tools/src/WidgetGen/main.cpp`, Abschnitt
„Game building blocks", hinten an `entries` angehängt, die 14 alten Dateien byte-gleich): `HealthBar`
(ProgressBar + optionale Zahl, taugt als Welt-Widget), `DialogueBox` (Speaker, Text, Continue-Hinweis mit
`InputGlyph`; sendet „Advanced"), `PauseMenu` (sendet „Resumed" + versteckt sich, „SettingsRequested",
„QuitRequested"), `SettingsPage` (Regler `MasterVolume`/`MusicVolume`, Schalter `Fullscreen`/`VSync`,
Auswahl `Quality`; sendet „Applied", „Closed" + versteckt sich), `InventorySlot`, `InventoryGrid` (20
WidgetRefs „Slot 1" … „Slot 20"). Entschieden: Farben sind Theme-Rollen wie im Rest der Bibliothek (die
Tests „colours belong to the theme" und „Contrast" lassen keine Ausnahme zu; nur Abdunklung und Fokus-Tönung
sind fest), Logik sendet nur Ereignisse. Ein Spiel folgt damit dem Hell/Dunkel des Desktops, außer das Projekt
setzt `themeMode` (`GameApplication.cpp:955` gilt auch für Spiele). Pause-Menü und Settings haben Start-Fokus,
Fokus-Effekt und SafeArea. Zeugen-Hooks `HE_DUMP_UITEST=blocks|pause|settings` (`EditorApplication.cpp`).
Verifiziert: `test_ui_widgets` komplett (Zahl 14 → 20, Rollen, Kontrast hell + dunkel, Parameter schreiben),
`ctest` 419/419 (ein Lauf davor 418: `test_collab_controller` wackelt, ohne Bezug zu Widgets), Audit,
Metal-Bilder `docs/images/widget-342-{game-blocks,pause-menu,settings-page}-metal.png` (dunkel) und
`…-settings-page-light-metal.png` (`he_shot.py … UITEST=settings UITHEME=Light`). Nicht verifiziert:
Klick/Pad-Durchlauf im Spiel, GL, D3D/Vulkan.
Nachgezogen (Palette): Die sechs Dateien liegen in `EngineContent/Widgets/Game/`; der Ordner ist das Merkmal,
an dem die Palette sie erkennt (`UIEditorPanel.cpp`, `isGameBlock`): Spiel-Projekte sehen die Liste „Game
Blocks", App-Projekte wie bisher „Components" ohne sie. Vorher bot die Palette Engine-Komponenten nur in
App-Projekten an, die Bausteine wären in einem Spiel also gar nicht erschienen. Die vier Bibliotheks-Tests
laufen dafür rekursiv. Der Deploy kopiert EngineContent nur, wenn der Editor neu linkt.

**Nachtrag Schritt 25 (Mac-Anteil, Schritt bleibt offen):** Designer-Bild mit dem echten `PauseMenu`-Baustein,
Palette mit „Game Blocks", Focus-Ansicht (Pfeile, „Start"-Ring) und offenem Abschnitt Bindings:
`docs/images/widget-342-designer-pause-focus-bindings.png`, erzeugt vom Test „ui shot: widget designer — the
Pause Menu block, Focus view and Bindings" (`tests/test_widget_designer_ui.cpp`, Ende; prüft, dass die
Focus-Ansicht das Bild ändert und das Dokument nicht schmutzig macht). Dafür der Test-Hook
`UIEditorPanel::setFocusPaths` (Geschwister von `setPreviewState`). Ergebnis des Themas auf Metal/macOS:
Schritte 1 bis 24 erledigt (Schritt 9 übersprungen, weil schon vorhanden); Bildnachweise in `docs/images/widget-342-*`
und `docs/widget-system-342-bilder/`. Was auf dem Mac nicht nachweisbar ist: D3D11/D3D12/Vulkan-Bilder
(Windows-Gerät), Ton der UI-Sounds, SafeArea auf einem Gerät mit Notch, Welt-Widgets und Bausteine in einem
laufenden bzw. gepackten Spiel.

**Nächste Schritte:**
1. Schritt 25 abschließen: D3D11/D3D12/Vulkan-Bilder derselben Zeugen auf Windows
   (`he_shot.py … UITEST=world|blocks|pause|settings RHI=<backend>`), dann `hive_step_done(2030)`.
2. Ein Play-Durchlauf im Spiel: Pause-Menü modal mit Pad, Welt-Widget über einer Entity.
