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
   (Fehlten alle drei; seit 05.12.2026 gebaut, siehe Handoff „Nächste Schritte" Punkt 3.)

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

**Nachtrag Schritt 23 (umgebaut am 05.12. auf Wunsch des Owners; die erste Fassung projizierte auf das Bild):**
Welt-Widgets sind Objekte der Szene. `WorldWidgetComponent` (`widgetAsset` als Pfad, `offset`,
`pixelsPerMetre` = 256, `faceCamera` = an, `maxDistance`, `visible`; Schlüssel `worldwidget`) hängt ein
Widget-Asset an eine Entity. Geometrie davor verdeckt das Schild, es wird mit der Entfernung kleiner.
- Instanz: `HE::syncWorldWidgets` (`WorldWidgetSystem.cpp`, vor `widgets().tick` in Spiel und Editor) legt an
  und räumt ab. `WidgetManager::setInWorld(id)` setzt `UIWidgetTree::inWorld` und gibt der Instanz ein eigenes
  Fenster `worldWindowOf(id)` (Bit 31), das es nicht gibt: kein Bildschirm, kein Zeiger, keine Taste, kein Pad.
  `uiResolveCanvas` streckt für `inWorld` den Autoren-Canvas über die angefragte Größe.
- Bild: `HE::updateWorldWidgetPlates(world, cm, renderer)` (`src/HE_Rendering/src/WorldWidgetPlates.cpp`, nach
  dem Tick in `EditorApplication.cpp` und `GameApplication.cpp`) holt die Quads mit
  `extract(worldWindowOf(id), w, h)`, rastert sie mit einem eigenen `SoftwareRenderer` (`RasterizeUI`, löscht
  jetzt mit dem Alpha von `clear`) in eine Textur (2x Canvas, höchstens 1024, Mips, sRGB, gerades Alpha, Zeilen
  von unten) und nur dann neu, wenn sich die Quads ändern oder ein Material die Uhr liest. Je Schild ein Slot
  mit Textur + Material (unbeleuchtet, Translucent, beidseitig, gleicher Shader für alle); ein freier Slot wird
  wiederverwendet (`replaceTexture` + `InvalidateTexture`).
- Szene: `extractWorldWidgets` (`RenderExtractor.cpp`, nach `extractRopes`) legt je Schild ein Quad
  (`kDefaultQuadMeshId`) in `RenderWorld::objects`, Unterkante Mitte auf Position + Offset, zur Kameraebene
  gedreht oder mit der Drehung der Entity. Kein Backend-Code.
- Skript: `UI.Widget.ofEntity` („World Widget Of"). Inspector „World Widget" mit „Pixels Per Metre" und
  „Face Camera" (Hilfe-Einträge in `EditorHelp.cpp`).
- Weg sind: `placed/placeX/placeY`, `UIWidgetCanvas::originX/Y`, `setWorldPlacement`, `placeWorldWidgets`,
  `projectToViewport`.

Verifiziert: Test „World widgets: the plate is a quad in the scene showing the widget, and goes with its
entity" (`tests/test_ui_widgets.cpp`, Ende: nicht auf dem Bildschirm, kein Fokus, Textur 240x60 mit Mips,
kein Neuzeichnen ohne Änderung, Farbwechsel kommt in der Textur an, Quad-Lage, Hide/Show, `maxDistance`,
`visible`, Slot-Wiederverwendung), „World Widget: a scene saved before the plate had a size and a facing still
loads" (`tests/test_scene_serializer.cpp`), `ctest` 419/419, Audit. Metal-Bild
`docs/images/widget-342-world-widgets-metal.png` (`he_shot.py … UITEST=world RHI=Metal PITCH=0 CAMX=0
CAMY=2.6 CAMZ=0 FRAMES=300`): Balken halb hinter einem Würfel, derselbe Balken in doppelter Entfernung halb so
groß, Dialogbox mit der Drehung ihres Würfels.
- Textur am Material per UUID (`mat.graphTextureIds`), nicht per Pfad: nur so lädt ein Backend sie nach
  `InvalidateTexture` neu. Zeuge für das Nachziehen im laufenden Renderer: `HE_DUMP_WORLDLIVE=1` (setzt in der
  Dump-Schleife die Balken auf 25 %); Bild `docs/images/widget-342-world-widgets-metal.png` zeigt diesen Stand
  (`he_shot.py … UITEST=world WORLDLIVE=1 RHI=Metal TOD=0.5 COVERAGE=0 CLOUDMODE=0 FRAMES=120 PITCH=0 CAMX=0
  CAMY=2.6 CAMZ=0`), auf Metal Deferred (Standard) und Forward (`RENDERPATH=0`) geprüft.
- Zeiger (05.12.): `HE::processWorldWidgetPointer` (`WorldWidgetPlates.h`) ersetzt im Spiel
  (`GameApplication.cpp`, nur Hauptfenster) und in der Editor-Vorschau (`EditorApplication.cpp`) den Aufruf
  `processPointer(0, …)`. Es holt die Kamera über `RenderExtractor::extractCameraOnly` und ruft
  `HE::processPointerWithWorldWidgets` (`WorldWidgetSystem.cpp`): Bildschirm-Widget unter der Maus gewinnt
  (`WidgetManager::pointerWouldHit`), sonst das nächste Schild auf dem Mausstrahl, sonst Bildschirm; ein
  gehaltener Druck bleibt, wo er begann (`pointerHeld`, `pointerWindow`). Ein Collider vor dem Schild
  (`PhysicsWorld::sphereCast` mit 1 cm, weil nur der Sweep Trigger überspringt; eigene Entity ausgenommen)
  schirmt es ab. Lage und Sichtbarkeit kommen für Bild und Zeiger aus denselben zwei Funktionen
  (`worldWidgetPlateTransform`, `worldWidgetPlateShown`). Mausrad und Doppelklick der Hosts kommen in
  Bildschirm-Pixeln; liegt der Zeiger auf einem Schild, setzt `WidgetManager::pointerPlace` dafür Schildgröße
  und Schildposition ein (`processWheel`, `activateAtPointer`, `selectWordAtPointer`).

- Beleuchtet (05.12., optional): `WorldWidgetComponent::lit` (Szene-Schlüssel `lit`, Inspector „Lit", Hilfe
  „World Widget/Lit"). An: zweites Material je Schild (`Plate::materialLit`, lit + Masked statt unlit +
  Translucent, dieselbe Textur), also im G-Buffer: Licht und Schatten der Szene wirken, das Schild wirft
  Schatten (`castsShadow = lit`), SSR spiegelt es mit Bild. Raytracing-Spiegelungen und GI kennen je Objekt nur
  EINE Farbe (allgemeine Grenze, `GiInstanceSurface.h`): dafür trägt das Material den Mittelwert des Bilds
  (`approxBaseColor`, `averageColour`), nachgezogen wenn er sich sichtbar ändert. Aus = wie bisher.
  Zeuge `HE_DUMP_WORLDLIT=1`; geprüft auf Metal Deferred und Forward (`FRAMES=240`, vorher fehlt das Schild im
  Dump, weil die Pipeline noch baut), mit Spiegelboden `SSRTEST=1 SSR=1` bzw. `SSR=0 GIREFL=1`, `PITCH=-20`.
  Grenzen: Kanten sind ausgestanzt statt weich; halb durchsichtige Widget-Teile sind da oder nicht; in der
  Raytracing-Spiegelung ist das Schild ein einfarbiges Rechteck (auch durchsichtige Ecken).

Verifiziert zusätzlich: Test „World widgets: the mouse works the widget on a plate, through the camera"
(Klick auf Häkchen, Hover geht beim Verlassen und bei gefangener Maus wieder aus, Klick daneben, Regler über
den Schildrand hinaus gezogen, verschobene Entity, Bildschirm-Widget gewinnt, Wand vor der linken Hälfte,
Trigger davor blockt nicht, derselbe Klick über `processWorldWidgetPointer` mit einer Szenenkamera, `visible`
aus). Nicht im Test: Mausrad/Doppelklick auf einem Schild, Texteingabe auf einem Schild (das IME-Rechteck
`focusedFieldRect` steht dann in Schild- statt Bildschirm-Pixeln).
Nicht verifiziert: Klick in Play und im Spiel von Hand, gepacktes Spiel (ob das zur Laufzeit erzeugte
Graph-Material dort und auf Vulkan/D3D übersetzt wird, ist offen), GL, D3D/Vulkan (Windows).
Grenzen: die Pad-Navigation beginnt nie auf einem Schild; Fokus kommt nur durch ein angeklicktes Textfeld
oder ein Skript dorthin (ein nicht mehr gezeigtes Schild gibt ihn ab); nur Collider verdecken den Zeiger (ein Mesh
ohne Collider verdeckt das Bild, aber nicht den Klick); bei gefangener Maus (Ego-Kamera) gibt es keinen
Zeiger, ein Fadenkreuz-Strahl ist nicht gebaut; im Editor ohne Play gibt es keine Schilder (keine Instanzen);
die Laufzeit `app-advanced` hat keinen Software-Rasterizer und zeichnet keine (Warnung im Log); das Schild ist
unbeleuchtet, Licht und Schatten der Szene wirken nicht darauf.

**Nachtrag Schritt 24 (umgebaut am 05.12.: Spiel-Look statt App-Look, Beispiel Mittelalter):** Sechs
Spiel-Bausteine im Generator (`src/HE_Tools/src/WidgetGen/main.cpp`, Abschnitt „Game building blocks"), Dateien
in `EngineContent/Widgets/Game/`: `HealthBar` (220x26, Bronzerahmen), `DialogueBox` (720x190, Pergament;
sendet „Advanced"), `PauseMenu` (sendet „Resumed" + versteckt sich, „SettingsRequested", „QuitRequested"),
`SettingsPage` (Regler `MasterVolume`/`MusicVolume`, Häkchen `Fullscreen`/`VSync`, Auswahl `Quality`; sendet
„Applied", „Closed"), `InventorySlot`, `InventoryGrid` (20 Slots). Der Look kommt aus Bildern und festen
Farben, nicht aus Theme-Rollen: `src/HE_Tools/src/WidgetGen/GameArt.{h,cpp}` erzeugt prozedural Pergament,
Holzplakette, Bronzerahmen, Slot und Trennlinie (9-Slice über `Image`) nach `EngineContent/UI/Medieval/` und
packt die Schrift IM Fell English (OFL, `EditorDeps/Fonts/`, Lizenz daneben) als FontAsset dazu; UUIDs
`{0x280 + n, 1}`. Der Test „colours belong to the theme" überspringt deshalb `Game/`; `uiCheckContrast` bewertet
Text nicht mehr, der über einem Bild liegt (`onPicture`, eigener Test). Die Palette zeigt den Ordner in
Spiel-Projekten als „Game Blocks" (`UIEditorPanel.cpp`, `isGameBlock`), App-Projekte sehen ihn nicht.
Verifiziert: `test_ui_widgets`, `ctest` 419/419, Audit, Metal-Bilder
`docs/images/widget-342-{game-blocks,pause-menu,settings-page}-metal.png`. Geprüft und kein Fehler: das letzte
„s" in „Settings" wirkt bei 22 px dünn, eine FreeType-Rasterung derselben Schrift sieht gleich aus.
Nicht verifiziert: Klick/Pad-Durchlauf im Spiel, GL, D3D/Vulkan. Der Deploy kopiert EngineContent nur, wenn der
Editor neu linkt.

**Nachtrag Schritt 25 (Mac-Anteil, Schritt bleibt offen):** Designer-Bild mit dem `PauseMenu`-Baustein im
neuen Look, Palette mit „Game Blocks", Focus-Ansicht und offenem Abschnitt Bindings:
`docs/images/widget-342-designer-pause-focus-bindings.png`, erzeugt vom Test „ui shot: widget designer — the
Pause Menu block, Focus view and Bindings" (`tests/test_widget_designer_ui.cpp`, Ende). Test-Hook
`UIEditorPanel::setFocusPaths`. Auf dem Mac nicht nachweisbar: D3D11/D3D12/Vulkan-Bilder, Ton der UI-Sounds,
SafeArea auf einem Gerät mit Notch, Welt-Widgets und Bausteine in einem laufenden bzw. gepackten Spiel.

**Nachtrag 05.12., Font-Regal:** 13 Schriften in `EngineContent/Fonts/` (im Editor `Engine/Fonts/…`): Cinzel,
MedievalSharp, PirataOne (Fantasy); Orbitron, ShareTechMono, Rajdhani (Sci-Fi/HUD); PressStart2P, Bangers,
Creepster, SpecialElite (Pixel, Comic, Horror, Schreibmaschine); Inter, Lora, JetBrainsMono (Lesefonts).
Quellen `EditorDeps/Fonts/<Name>.ttf` aus dem google/fonts-Repository, Lizenztext je Schrift daneben (OFL;
SpecialElite Apache 2.0). Erzeugt von `widget_gen` (`GameArt::write`, Tabelle `kShelf`, UUID-Index ab 16,
nur anhängen). Variable Fonts (Cinzel, Orbitron, Inter, Lora, JetBrainsMono) werden in ihrer Standardstärke
gebacken. Font-Kachel im Content Browser zeigt „abc" statt „Aa" (`AssetThumbnailCache.cpp`, `kVersion` 3, damit
alte Kacheln neu entstehen). Zeuge: `HE_DUMP_THUMB=<dir>` schreibt `fonts.ppm`; Bild
`docs/images/widget-342-font-shelf-tiles.png` (Reihenfolge alphabetisch). Nicht geprüft: Umlaute und
Sonderzeichen je Schrift (PressStart2P, Bangers, Creepster haben nur einen kleinen Zeichensatz), die Kachel im
laufenden Content Browser von Hand. Nebenbei behoben: die Widget-Kachel war leer (auch auf `release/0.8.0`),
weil `makeWidgetThumbnail` das Widget erzeugte, aber nie zeigte; der Zeuge schreibt jetzt `widget.ppm`. Größe: 2,5 MB .ttf plus 2,4 MB .hasset (Inter allein 0,9 MB).

**Nachtrag Schritt 25 (Windows, NN-WS03, RTX 4070):** `HorizonEditor` aus `F:\hw342b`, versteckt, eigenes
`APPDATA` je Lauf. Treiber: `scripts/he_shot.py` (neu `HE_SHOT_EDITOR`; ohne `sips` über Pillow, bei
umgebogenem `APPDATA` braucht Python `PYTHONUSERBASE`), Argumente wie in den Mac-Nachträgen. Designer-Paar:
Scratch-Projekt mit `"appProject"` im `.heproj`, `HE_DUMP_UI`/`_TRIGGER` mit neuem Wort `click`
(`EditorUiShot.cpp`). Rezepte: `scripts/widget-342-witness/`. Bilder `docs/images/widget-342-<Zeuge>-<backend>.png`, alle angesehen.

| Zeuge | D3D11 / D3D12 / Vulkan | OpenGL / Software |
|---|---|---|
| `blocks`, `pause`, `settings` (Spiel-Bausteine) | gesehen, wie Metal | gesehen, wie Metal |
| `world`, `world-live`, `world-lit` | gesehen: Verdeckung, halbe Größe in doppelter Entfernung, Drehung, Balken fällt auf 25 % | OpenGL ebenso; Software leer (keine 3D-Szene) |
| `effects`: Hover Tint/Scale ohne Material, InputGlyph | gesehen | gesehen |
| `effects`: Material auf ProgressBar/Slider/CheckBox, vier Vorlagen, Glow/Sweep, radialer Balken | **FEHLER** | gesehen |
| `materials` | **FEHLER: alle Kacheln weiß** | gesehen |
| `look-neon` | **FEHLER: Knöpfe weiß** | gesehen |
| `designer-game-project` / `-app-project` | gesehen: Spiel ohne Theme-Knopf („Preview" in der Leiste) und Theme-Sektion, App mit beidem | OpenGL ebenso; Software nicht aufgenommen |

**Befund (an die Queen gemeldet; behoben, Punkte 12 und 13 unten, Bilder und die drei FEHLER-Zeilen der Tabelle
sind damit überholt):** UI-Materialien wurden auf D3D11, D3D12 und Vulkan nicht
gezeichnet. Deren UI-Pass liest `UIRenderObject::materialAssetId` nie (Schleifen `D3D11Renderer.cpp:7676`,
`D3D12Renderer.cpp:6912`, `VulkanRenderer.cpp:20920`; nur OpenGL und Metal haben den Pfad). Folge: Material
auf Elementen und Vorlagen unsichtbar, radialer Fortschritt voll, und das erzeugte Effekt-Quad liegt als
**deckende graue/weiße Fläche über dem Element**. Der Hauptblock des Themas geht damit auf drei von fünf
Backends nicht. FRAMES=300 ändert nichts (D3D11 geprüft). Die Lücke ist älter als das Thema: auch auf
`origin/release/0.8.0` liest keine der drei UI-Schleifen `materialAssetId` (im Quelltext geprüft, kein
Alt-Build). Der Themen-Auftrag schließt „neue Backend-Renderpfade" aus und setzt einen Material-Bind im
UI-Pass voraus, den es hier nicht gibt: **Entscheidung des Owners offen**.

Nebenbefund: `restoreOpenTabs` stellt die Tabs her, aber der gespeicherte aktive Tab geht verloren (die
Tab-Leiste wählt „Viewport"), darum der `click`. Nicht gesehen: Metal (kein Windows), Separator außerhalb der
Bausteine, ContextMenu, der „Theme"-Eintrag im Neu-Menü, vertikaler/gerasterter Slider, SafeArea außer dem Designer-Rahmen, Ton, Welt-Widgets
im Schatten dunkler, gepacktes oder laufendes Spiel; die Designer-Leinwand ist im Bild grau (GPU-Textur).

**Nächste Schritte:**
1. Owner hat entschieden (05.12.2026): wird behoben. Erledigt auf Vulkan (Punkt 12) und auf D3D11/D3D12
   (Punkt 13, 06.12.2026), der Backdrop auf D3D mit Schritt 27 (Punkt 17, 08.12.2026).
2. Gepacktes Spiel, erledigt (Metal): `tests/test_app_todo.cpp` „A packed game draws a world widget and its
   mouse reaches it" exportiert ein Spiel mit Erreichbarkeitsfilter und startet es viermal versteckt
   (je 300 Frames). Die Startszene trägt ein Schild mit Checkbox und ein zweites auf einem fallenden
   Körper; die GameInstance öffnet ein Pause-Menü modal (On Init → Create Widget → Show Modal Widget),
   dessen Knopf es über seinen eigenen Graphen schließt. Gezeigt, alle vier Punkte:
   - Pad: D-Pad runter + Süd schließen das modale Menü (Läufe 1 und 2), ohne Pad bleibt es stehen (Lauf 3).
   - Maus: nach dem Schließen hakt der Klick auf das Schild die Checkbox an (Lauf 2), der Klick daneben
     nicht (Lauf 1); bei offenem Menü kommt derselbe Klick nicht durch (Lauf 3).
   - Bewegte Entity: das blaue Schild steht dort, wo sein Körper gelandet ist, nicht wo es gesetzt wurde.
   - Gepackt: alle drei Widgets kommen durch den Erreichbarkeitsfilter in die Pak.
   Bild (oben Lauf 1, 2; unten Lauf 3 und der Fadenkreuz-Lauf): `docs/images/widget-342-packed-game-sign-click.png`. Eingabe ohne Mensch:
   `HE_GAME_POINTER=<fx>,<fy>,<down>,<up>` und `HE_GAME_PAD=<button>,<down>,<up>[:…]` in
   `GameApplication::updateUIInput`. Die Maus ersetzt nur Position und Taste und gibt den Cursor frei; das
   Pad ist ein virtuelles SDL-Gamepad, das Input wie ein echtes öffnet (dazu Hintergrund-Eingabe an, weil
   ein verstecktes Fenster nie den Fokus hat). Eingabemodus, Navigation und Treffertest sind die des Spiels.
   Zwei Dinge, die dabei herauskamen: zwei Assets aus einem wiederverwendeten Asset-Objekt teilen die
   UUID und werden in der Pak ein Eintrag; und ein Spiel startet mit gefangener Maus, da war ein Schild
   nicht klickbar. Das ist behoben (**Fadenkreuz**): bei gefangener Maus ist die Bildmitte der Zeiger und
   gilt nur den Schildern (`worldOnly` in `processPointerWithWorldWidgets`, `WorldWidgetSystem.cpp:78`;
   Aufrufer `GameApplication::updateUIInput` und der Play-Zweig in `EditorApplication.cpp`). Widgets auf
   dem Bildschirm bekommen dabei keinen Zeiger, ein offener Dialog/Menü/Dropdown auf dem BILDSCHIRM hält
   ihn auch von den Schildern fern (`hasLayerIn(0)`; eine Ebene auf dem Schild selbst, etwa sein offenes
   Dropdown, gehört dem Schild). Ein reines Anzeige-Schild (Namensschild, Lebensbalken) im Fadenkreuz
   nimmt dem Spiel die Maustasten NICHT: nur ein Element, das reagiert, zählt
   (`WidgetManager::pointerOnInteractive`). Im Editor-Play kommen die Tasten dabei von SDL direkt, weil
   ImGui die Maus während der Aufnahme nullt (`NoMouse`). Gezeigt: vierter Lauf im Spieltest (`HE_GAME_POINTER=…,1` lässt die Maus gefangen und
   klickt nur; Checkbox in der Bildmitte wird angehakt) und der Fadenkreuz-Abschnitt im Test „World
   widgets: the mouse works the widget on a plate, through the camera". Folge, die man kennen muss: wer
   bei gefangener Maus auf ein bedienbares Element eines Schilds in Reichweite (`maxDistance`) schaut,
   dessen Maustasten gehen an das Schild und nicht ans Spiel (`m_uiWantsPointer`), wie bei einem Cursor
   über einem Menüknopf. Nicht geprüft: Play im Editor von Hand (kommt die Taste bei gefangener Maus bei
   `reportPlayUIPointer` an?), Rad und Doppelklick über das Fadenkreuz (gehen weiter über die echte
   Mausposition), Textfeld auf einem Schild bei gefangener Maus (Tippen gegen WASD).
   Läuft in CI nur auf macOS (Linux-Runner ohne Display und Windows, wo `bootOnce` POSIX-only ist,
   überspringen wie beim Todo-Starttest); GL/D3D/Vulkan sind damit weiter nicht gesehen.
3. Die drei Controls aus Abschnitt 1 Punkt 4, erledigt (05.12.2026, vom Owner gewählt). Bild (Designer):
   `docs/images/widget-342-designer-carousel-toast.png`.
   - **Range-Slider**: Option `Range` am Slider, zweiter Griff `Value Low` (`UISlider::low/moveActive/
     pickHandle` in `UIElements.h`). Die Griffe kreuzen nie; Maus nimmt den näheren, Enter/Süd wechselt
     den Griff für Pfeile/Pad. Ohne `Range` wird nichts Neues gespeichert.
   - **Toast** (`UIToast`, neuer Typ): zeichnet seine Meldungen selbst (Text + zwei Farben, KEINE frei
     gebaute Vorlage). Auslöser `UI.Widget.showToast(widget, toast, text)` (Graph „Show Toast", Lua,
     Python, C++ `Widget::showToast`); `WidgetManager::showToast`. Rect = eine Meldung, weitere stapeln
     (unten, mit `Stack Up` oben), ältere gleiten eine Zeile weiter; `Duration`, `Fade`, `Spacing`,
     `Max Count`. Nimmt keinen Klick, hält eine ereignisgetriebene App nur wach, solange eine Meldung
     steht (`movesWithTime`), altert auch auf verstecktem Widget. Zeilen jenseits der ersten liegen
     außerhalb des Rects: ein clippender Elter schneidet sie ab.
   - **Karussell** (`UICarousel : UITabBox`, neuer Typ): Kinder sind die Seiten. Pfeile links/rechts und
     Punktreihe nehmen ihren Platz von der Seite (`UICarousel::parts`, eine Rechnung für Layout, Bild
     und Treffer). Klick auf Pfeil/Punkt, Wischen (Druck in der Seite, ≥ 15 % Breite bzw. 24 px seitlich
     losgelassen, dann kein Klick) und Links/Rechts auf Tasten/Pad, sobald der Fokus in der Seite nicht
     weiter kann (`WidgetManager::navigate`, `turnCarousel`). `Page`, `Wrap`, `Show Arrows`, `Show Dots`.
     Feuert On Value Changed mit der Seite. Der Wechsel ist sofort, es gleitet NICHTS; kein Auto-Weiter.
   Tests: „Slider: Range has two handles…", „Toast: messages fade in, stack…", „Carousel: its children
   are pages…" (`tests/test_ui_widgets.cpp`), Designer gegen Laufzeit-Quads in „ui shot: widget designer
   — a Carousel shows its arrows and dots…". Nicht geprüft: alle drei im laufenden Editor/Spiel von Hand,
   Wischen mit echtem Touch (nur Maus-Zeiger), Karussell in einer Welt-Plakette, ScrollBox in einer
   Karussell-Seite (Wischen gegen Scrollen). (Behoben in Punkt 8:) die Tab Box meldete in
   `events()` „OnTabChanged", gefeuert wird aber `OnValueChanged` (`WidgetManager.cpp`, Tab-Zweig beim
   Druck); ein Graph-Event-Node „OnTabChanged" käme demnach nie an (aus dem Code gelesen, kein Test).
4. Pivot-Marker im Designer, erledigt: weißer Ring mit Punkt am Pivot des gewählten Elements
   (`UIEditorPanel.cpp`, nach den Griffen gezeichnet, auch für Kinder einer Box). Bild:
   `docs/images/widget-342-designer-pivot.png`. Nur Anzeige; den Pivot mit der Maus zu ziehen ist nicht
   gebaut (vom Owner nicht gewählt).
5. Material-Parameter je Element, erledigt (05.12.2026, Wunsch des Owners): `UIElement::materialParams`
   (Name → 4 Floats), gespeichert als `"materialParams"` nur wenn nicht leer (`UIWidgetTree.cpp`).
   `WidgetManager::resolveElementAssets` legt dafür einmal eine Material-Instanz im Speicher an
   (`mem://ui-material-params/<hash>`, Parent = das Material des Elements, gleicher Shader, gleiche
   Pipeline); gleiche Werte teilen sich eine Instanz, das Material-Asset bleibt unberührt. Im Designer:
   Details → Material → „Parameters (this element)" (`drawMaterialParams` in `UIEditorPanel.cpp`), eine
   Zeile je Graph-Parameter, „Use Material's Value" nimmt die Überschreibung zurück. Bild:
   `docs/images/widget-342-designer-material-params.png`.
   Ein Parameter, den das Element NICHT setzt, bleibt der des Materials, auch zur Laufzeit:
   `WidgetManager::tick` kopiert ihn je Frame vom Material in die Instanz (`followMaterialOfParamInstance`),
   ein `setMaterialParam` auf das Material kommt also weiter an. Ein anderes Material im Designer wählen
   leert die Werte des Elements.
   Geprüft: `test_ui_widgets` (letzter Fall, inkl. Laufzeit-Änderung ohne Sync von Hand), Designer-Shot-Test,
   `ctest -j4` 419/419, Hilfe-Audit 0, Bild auf Metal: `he_shot.py … UITEST=materials RHI=Metal TOD=0.5
   COVERAGE=0 CLOUDMODE=0`, unterste Reihe = Material von Kachel 11 mit rotem und grünem „Tint" am Element
   (`docs/images/widget-342-material-params-metal.png`).
   Nicht geprüft: von Hand im laufenden Editor, gepacktes Spiel, GL/D3D/Vulkan (kein Backend-Code geändert).
   Grenzen: Instanzen werden nie freigegeben (ein Slider-Zug im Designer hinterlässt eine je Schritt, bis
   der Editor schließt; `shortcut:`-Kommentar an der Stelle); ein vom Element gesetzter Parameter lässt
   sich über das Material nicht mehr ändern (gewollt: er ist statisch).
6. Designer-Bedienung, erledigt (05.12.2026, alle sieben auf Wunsch des Owners), alles in
   `UIEditorPanel.cpp`, Hilfetexte in `EditorHelp.cpp`:
   * Pfeiltasten schubsen die Auswahl (1 Einheit, 10 mit Shift; ein Halten = ein Undo), nur wenn die
     Leinwand angeklickt ist (`nudgeSelection`).
   * „Wrap In ▸" und „Change Type ▸" im Element-Menü (`drawElementMenu`); Kern in `UIWidgetTree.cpp`:
     `uiWrapElements` (Wurzeln brauchen denselben Parent), `uiChangeElementType` (übernimmt Eigenschaften
     gleichen Namens und Typs, der Rest fällt weg).
   * Auge und Schloss je Hierarchie-Zeile (`drawHierarchyRowIcons`, Symbole jetzt in `EditorWidgets`).
     Reiner Ansichtszustand: nicht gespeichert, nicht im Undo, nicht die Eigenschaft „Visible".
   * Suchfeld über der Hierarchie (flache Trefferliste), Rechtsklick-Menü auf der Leinwand (Loslassen
     ohne Schwenk; Ziehen schwenkt weiter).
   * „Try" in der Werkzeugleiste: die Leinwand zeigt eine lebende Instanz (`TryRun`: eigener
     `WidgetManager` + HorizonCode-Runtime auf der Design-Zeit-Sandbox, `refreshTryRun`/`driveTryRun`),
     Maus, Tastatur, Text und der Graph laufen, das Dokument bleibt unberührt; abgelehnte Aufrufe (Welt,
     Dateien, Netz) stehen unter der Leinwand. Jede bestätigte Änderung am Dokument baut die Instanz neu.
   Bilder: `docs/images/widget-342-designer-hide-lock.png`, `docs/images/widget-342-designer-try.png`.
   Geprüft: `test_ui_widgets` (Wrap, Change Type), `test_widget_designer_ui` (Schubsen, Auge/Schloss/
   Suche/Menü, Try: Quads ohne Eingabe gleich den Designer-Quads inkl. Drehpunkt und Clip-Rechteck, bei
   Authored size, Vorschau 2560 x 1080 unter Fit Inside und Framebuffer-Skala 2; Klick hakt die Check
   Box der Instanz an, auch bei Skala 2; getippte Zeichen und Backspace landen im Textfeld der Instanz;
   mit gewähltem Element löschen Entf/Pfeil/Strg+Z nichts am Dokument; Dokument-JSON unverändert und
   nicht dirty), `ctest -j4` 419/419 (ein Lauf davor 418: `test_engine_api_direct` einmal rot im
   Parallel-Lauf, allein und im Wiederholungslauf grün, Ursache nicht gesucht), Hilfe-Audit 0.
   Nicht geprüft: von Hand im laufenden Editor; ob SDL in Try wirklich Zeichen liefert (der Code setzt
   `PlatformImeData.WantTextInput` wie `CppClassEditorPanel.cpp:259`, `imgui_impl_sdl3.cpp:231` startet
   darauf die Texteingabe; gelesen, nicht gelaufen); Graph-Lauf in Try nur über die bestehende Sandbox
   abgedeckt, kein eigener Test.
   Grenzen von Try (Stand vor Punkt 8, dort behoben): rechte Taste schwenkt weiter (Kontextmenü-Elemente nicht ausprobierbar), der
   Maus-Cursor der Elemente wird nicht übernommen. Eine Scroll Box mit überlaufendem Inhalt zeigt ihren
   Scrollbalken nur in Try, die Entwurfsansicht zeichnet keinen (im Test gesehen, so gelassen).
   Nachtrag Try: der Zeiger nimmt den Cursor des Elements (`EditorWidgets::mouseCursorForUI`, auch vom
   Play-Viewport benutzt), Palette/Hierarchie/Timeline/Details sind in Try ausgegraut.
7. Nachbesserungen auf Zuruf des Owners (05.12.2026), alles CPU-seitig (Quad-Erzeugung und Editor), kein
   Backend-Code, also nichts je Backend zu portieren:
   * Combo Box: der Text-Einzug folgte dem Radius ohne Obergrenze (`UIComboBox::contentInset`), jetzt
     endet er bei der halben Kastenhöhe, wo auch die Rundung endet (`heRoundedBoxSDF` klemmt dort).
     Neu „Align H"/„Align V" an der Combo Box (JSON `alignH`/`alignV`, nur wenn nicht Standard; alte
     Dateien laden mit links/mittig), im Designer das 3×3-Raster des Text-Elements.
   * Corner Radius in Details (`drawSurfaceStyle`, gilt für jeden Elementtyp, auch je Ecke): Feld endet
     bei der halben kürzeren Seite, Zieh-Geschwindigkeit = Bereich/200. Der Wert wird nur beim Editieren
     gekappt; Graph, Theme und alte Dateien dürfen größere Zahlen halten (der Renderer klemmt).
   * Zahlenfelder in Details: bei Elementen mit Min/Max (Slider, Zahlenfeld) ziehen Value/Value
     Low/Step/Min/Max mit Bereich/200 je Pixel, Value bleibt im Bereich (`propDragSpeed`).
   * Eingebettetes Widget aus der Palette (`addWidgetRefAt`): so groß wie sein Canvas (in den Parent
     eingepasst), statt 200 x 100.
   * Rotation und Render Opacity eines WidgetRef wirken jetzt auch in der Entwurfsansicht auf den
     eingebetteten Inhalt (`emitTreeQuads`, nach der Rekursion); zur Laufzeit taten sie es schon.
   Geprüft: `test_ui_widgets` (Einzug gekappt, Align, JSON alt/neu, Tabelle), Try-Test (gedrehtes,
   halbtransparentes WidgetRef: Entwurfsansicht = Laufzeit-Quads), `ctest -j4` 419/419, Hilfe-Audit 0.
   Nicht geprüft: Radius-Cap, Zieh-Geschwindigkeit und die neue Ref-Größe haben keinen eigenen Test
   und wurden nicht von Hand bedient; GL/Vulkan/D3D nicht gelaufen (kein Backend-Code berührt).
   Aufgefallen (in Punkt 8 behoben): die Entwurfsansicht zeichnete eingebettete Inhalte direkt nach ihrem
   Ref, die Laufzeit nach allem auf der Tiefe des Refs; bei Überlappung kann die Reihenfolge abweichen.
   Text Input, Check Box und Radio Button haben weiter keine Text-Ausrichtung.
8. Offene Punkte aus 6 und 7 geschlossen (05.12.2026), wieder alles CPU-seitig, kein Backend-Code:
   * Zeichenreihenfolge eingebetteter Widgets: `emitTreeQuads` sammelt je Element eine `QuadSpan`
     (`emitTreeSpans`, `UIEditorPanel.cpp`) und sortiert Seite und eingebettete Bäume gemeinsam nach
     `uiSortKey(layer, Tiefe)`, bei Gleichstand Seite vor Einbettung, dann Reihenfolge der Refs: die
     Regel von `WidgetManager::extract` über den gepfropften Baum. Was die Seite in einen NamedSlot
     legt, zählt so tief wie der Slot. `shortcut:` ein Slot in einer Komponente IN der Komponente
     zählt als deren Wurzel. Der Klick im Designer wählt passend dazu: ein WidgetRef zählt beim
     Treffen eine Stufe tiefer (`drawCanvas`, `items`), liegt also über einem später angelegten Nachbarn.
   * „Text Align" (Default/Links/Mitte/Rechts) als Basis-Eigenschaft `UIElement::textAlign` (JSON
     `textAlign`, nur wenn gesetzt) für alle Text zeichnenden Typen ohne eigenes „Align H": Check Box,
     Radio Button, Toast, Input Glyph, Tab Box, Accordion, Date Picker (nur Kopfzeile, die Zellen
     bleiben mittig), Tree View, Context Menu (Zeilen), Text Input (einzeilig: Text, Platzhalter,
     Caret-Treffer über `alignShiftPx`). Mehrzeiliges Text Input bleibt links.
   * Entwurfsansicht ruft `uiUpdateScrollExtents`: der Scrollbalken einer überlaufenden Scroll Box ist
     da wie zur Laufzeit.
   * Tab Box, Splitter und Accordion nannten in `events()` Namen, die niemand feuerte
     („OnTabChanged", „OnSplitChanged", „OnSectionToggled"); jetzt „OnValueChanged", was der Manager
     feuert. Test „every element's events are events the graph knows" hält das für alle Typen.
   * Try: ein Rechtsklick ohne Bewegung geht an das Widget (`driveTryRun`: ein Frame `secondaryDown`
     beim Loslassen), Ziehen schwenkt weiter.
   * Testhaken `UIEditorPanel::addWidgetRef` und `dragSpeedFor`; Ref-Größe und Zieh-Geschwindigkeit
     sind im Try-Test geprüft.
   Geprüft: Try-Test (zwei überlappende Refs + Seiten-Panel darüber, Reihenfolge Quad für Quad gleich
   der Laufzeit; Scrollbalken; Rechtsklick öffnet das Kontextmenü, Bild angesehen), „an embedded
   component draws as the runtime grafts it" (Slot-Inhalt), „Text Align: …", `test_ui_widgets`
   481/481, `ctest -j4` zweimal 419/419, Hilfe-Audit 0. Text Align ist nur an Check Box und Text Input
   getestet; die übrigen Typen laufen durch dieselbe `emitText`, sind aber nicht einzeln angesehen.
   `test_selfupdate_apply` war einmal unter `-j4` rot (Marker-Datei fehlte), allein und im nächsten
   Gesamtlauf grün; nicht von diesem Thema berührt.
   Nicht geprüft: nichts davon im laufenden Editor von Hand bedient.
9. Rest aus Punkt 8 geschlossen (05.12.2026), weiter ohne Backend-Code:
   * Material je Element im Designer: `WidgetManager::resolveElementAssets(content, e, ownKey)` hält
     für ein Element mit `ownKey` (Designer: `<Dokument>#<Id>`, nur die eigenen Elemente der Seite)
     EINE Parameter-Instanz und EIN Zustands-Effekt-Material unter `mem://ui-own/<key>/…` und
     überschreibt sie bei geänderten Werten, statt je Wert eine neue anzulegen;
     `releaseOwnMaterials` entlädt sie, der Designer ruft es beim nächsten gezeichneten Canvas nach
     `forget()` (`g_ownReleases`, `UIEditorPanel.cpp`). Laufende Widgets teilen weiter nach Werten;
     dort gibt es so viele wie die Widgets sagen. Test: 100 Werte = 1 Material, Freigabe, Neuaufbau.
     Auch der Vorschau-Lauf und Try des Designers sind eigene `WidgetManager` und lösten nach Werten
     auf: `WidgetManager::setOwnMaterialKey` (`<Dokument>@run`, `@try`) gibt ihnen dasselbe Verhalten.
     Designer-Test „a material's parameters are rows of the element": 20 gezogene Werte, Zahl der
     Materialien bleibt; Glow-Effekt gezogen, Software-Raster-Bild ändert sich unter derselben Id.
     Metal baut seine Pipeline nach Shader-Hash (`MetalRenderer.mm`, „cached by source hash"), das
     Überschreiben kommt dort also an; von Hand nicht angesehen. Der Pipeline-Cache des Renderers
     wächst beim Ziehen eines Effekts weiter um eine je Wert (wie vorher, nicht Teil dieses Fixes).
   * Text Align im mehrzeiligen Text Input: je Zeile (`UITextInput::alignShiftFor`, in `render` und
     `caretAtPoint`). Test „Text Align: every type that offers it honours it" läuft über alle Typen.
   * Fadenkreuz: `EditorWidgets::setMouseCursorForUI` blendet den Systemzeiger aus
     (`ImGuiMouseCursor_None`) und zeichnet ein Kreuz am Zeiger; Try und Play-Viewport benutzen es.
     Im Testbild gesehen; dass der Systemzeiger wirklich verschwindet, ist headless nicht prüfbar.
   * Radius-Cap: Test „the Corner Radius field ends at half the shorter side" zieht das echte Feld.
   * Die zwei „Flakes" (`test_selfupdate_apply`, `test_engine_api_direct`) waren derselbe Fehler:
     macOS räumt den Temp-Ordner des Tests weg, den CMake nur beim Konfigurieren anlegt.
     `tests/main.cpp` legt `TMPDIR`/`TMP`/`TEMP` jetzt beim Start an; mit gelöschtem Ordner grün.
   Geprüft: `test_ui_widgets` + `test_widget_designer_ui` 507/507, `ctest -j4` 419/419, Audit 0.
   Der Typen-Test zu Text Align überspringt Typen, die ohne Inhalt keinen Text zeichnen.
   Offen: die Bedienung von Hand im laufenden Editor. Schritt 25 (Windows) ist inzwischen gelaufen,
   siehe „Nachtrag Schritt 25 (Windows, NN-WS03)".
10. Designer-Bedienung, zwölf Punkte (05.12.2026). Überholt aus Punkt 9: „Pipeline-Cache wächst
    um eine je Wert" gilt nicht mehr.
    * Glow/Sheen sind Material-PARAMETER (`uiStateEffectMaterialParams`, `UIEffectMaterials.cpp`):
      der Shader-Quelltext hängt nur daran, welche Einstellung an ist. Der Designer schreibt Werte
      per `setMaterialParam` und baut nur neu, wenn eine Einstellung dazukommt
      (`WidgetManager::resolveElementAssets`). Das ändert die generierten Shader auf JEDEM Backend;
      der Cross-Compile-Test (Metal, GL, HLSL, SPIR-V) ist grün, gelaufen ist es nur über Metal-Pfad
      und Software-Raster. Windows: beim nächsten Hardware-Schritt einen Glow ansehen.
    * Alte Ereignisnamen `OnTabChanged`/`OnSplitChanged`/`OnSectionToggled` laden als
      `OnValueChanged` mit Float (`nodeFromJsonObj`, `HorizonCode.cpp`).
    * `UIEditorPanel.cpp`: Pivot-Punkt ziehbar (`dragMode == 4`, Element bleibt stehen, rastet bei
      0/0.5/1, Alt = frei; nicht in Layout-Boxen, Resize-Griff gewinnt); Abstände zum Rahmen
      beim Ziehen (`edgeDistances`); Text Align als eine Rasterzeile (`drawTextAlignRow`, Klick auf
      die aktive Zelle = Default); Zeitleiste ohne Animation eine Zeile; Palette als Liste
      (`PanelSize::paletteList`, Knopf „List"); Try nennt Zeiger-Element und Fokus
      (`WidgetManager::hoveredElement`); Doppelklick auf ein eingebettetes Widget und „Open Widget"
      öffnen es im eigenen Tab (`takeOpenRequest`, abgeholt in `EditorUI.cpp`); mehrere Elemente
      zugleich bearbeiten (Details vergleicht die Properties des Primären vorher/nachher und
      schreibt Geändertes in die übrigen, ein Undo-Schritt); Ansicht je Dokument gemerkt
      (`DocView`, Config-Schlüssel `UIDesignerViews`, 48 Dokumente).
    * Punkt „Zieh-Tempo": Felder ohne Bereich waren nur noch Start Angle und die Slice-Werte.
      Start Angle hat jetzt 0..360 (Slider); Pixelwerte behalten 0.5 je Pixel (Alt = fein).
    Geprüft: neuer Test „pivot drag, open embedded, …" (33 Checks, Bilder angesehen),
    `ctest -j4` 419/419, Hilfe-Audit 0. Nicht geprüft: von Hand im laufenden Editor; dass der Tab
    wirklich aufgeht (nur die Anfrage ist getestet); dass `UIDesignerViews` einen Neustart
    übersteht (nur der Speicher im Prozess ist getestet).
    Nachgebessert: Mehrfach-Bearbeitung überträgt bei Paaren (Position, Size) nur das geänderte
    Feld; ein Klick auf den Pivot-Punkt ohne Ziehen wählt, was dort liegt. Ein Druck genau auf den
    Punkt eines gewählten Elements zieht jetzt den Pivot, nicht das Element.
    Abkürzungen (`shortcut:` im Code): Mehrfach-Bearbeitung nur für Properties (nicht Name, Pivot,
    Anker, Material-Parameter); Pivot-Ziehen rechnet nur die eigene Rotation ein.
11. Beispiel-Looks (05.12.2026): ein Screen (Karte, Titel, zwei Balken, Slider, Checkbox, Textfeld,
    drei Knöpfe) in neun Looks unter `Engine/Widgets/Examples/` (MedievalStone, SciFi, Modern,
    RetroDesktop, Cartoon, Pixel, Horror, Neon, Typewriter). Quelle: Tabelle `kLooks` +
    `exampleScreen()` in `src/HE_Tools/src/WidgetGen/main.cpp`; ein weiterer Look ist eine Zeile.
    Kein Look hat Textur oder Material: nur Schrift vom Regal, Farben, Ecken, Rahmen, Verlauf,
    Schatten, Zustands-Effekte. Die Palette bietet sie nicht an (`UIEditorPanel.cpp`, neben
    `isGameBlock`); sie stehen im Content Browser.
    Geprüft: Test „the example looks are one tree in nine dresses" (gleicher Baum, kein Bild/Material,
    Kontrast, Start-Knopf nimmt den Zeiger), `ctest -j4` 419/419, Hilfe-Audit 0, alle neun auf Metal
    angesehen: `he_shot.py … UITEST=look UILOOK=<Name> RHI=Metal TOD=0.5 COVERAGE=0 CLOUDMODE=0`,
    Blatt `docs/images/widget-342-example-looks-metal.png`.
    Nicht geprüft: Hover/Pressed im Bild (der Dump hat keinen Zeiger; im Designer über Try), andere
    Backends. Über `HE::sw::draw` im Test kamen die Knöpfe weiß und alle Texte in einer Schrift
    heraus (vermutet: Zustands-Effekt ist ein Material, `Engine/`-Schriftpfade lösen dort nicht
    auf; Ursache nicht untersucht), darum schreibt der Test kein Bild.
    Grenze: Slider und CheckBox haben nur Farben, keinen Rahmen/Radius/Schatten.
12. UI-Materialien auf Vulkan (05.12.2026, Mac über MoltenVK). `VulkanRenderer.cpp`:
    * `m_uiMatSetLayout`/`m_uiMatPipelineLayout` (in `createMaterialResources`): das Material-Set, Zeile 8
      als HeUI (Fragment, dynamisch), Zeile 9 als heBackdrop. `GetOrBuildUIMaterialPipeline(id, rp)`:
      gebackenes Paar zuerst, sonst `uiVertex(SpirV)` + `fragment`; Blend wie `createUIPipeline`; Schlüssel
      = Fragment-Hash + Pass. `runUIPass(…, rp, basePipe)` zeichnet Material-Quads über `drawMaterialQuad`.
    * Je Quad zwei Slots des Material-Rings: U + HeParams im ersten, HeUI im zweiten (dynamische Offsets
      1, 3, 8). Alle Szenen-Texturen der Präambel sind die weißen Defaults.
    * Zwei Fallen, beide gesehen: (a) `uiVertex` schreibt GL-Clip-Raum (y nach oben), das Rechteck wird
      darum gespiegelt übergeben (`H - y`, Höhe negativ, Rotation und Pivot mit); D3D hat y nach oben und
      braucht das nicht. (b) `DrawScene` kehrt in einer leeren Szene vor dem Pool-Reset und dem Füllen
      von HeLighting zurück: die UI-Runde hat darum einen eigenen Lighting-Puffer (`m_uiMatLightBuf`, Zeit
      in `sunDir.w`) und setzt den Pool selbst zurück, wenn es in diesem Frame noch niemand tat
      (`m_matResetSerial`). Ohne das stand die Zeit auf 0 (kein Sheen, kein Pulse).
    Geprüft: `effects` bei `HE_SKY_TIME=0.6` neben Metal gleich, `materials` gleich bis auf die
    Backdrop-Kachel, `look` Neon richtig (`docs/images/widget-342-{effects,look-neon}-vulkan-moltenvk.png`);
    mit `HE_GPU_DEBUG=1` und der Khronos-Schicht keine VUID; neuer Fall `ui_material` in
    `scripts/he_vk_imagetests.py` (läuft im lavapipe-Job mit) besteht lokal; `ctest -j4` 419/419.
    Nicht geprüft: lavapipe selbst (erst in CI), gepacktes Spiel mit gebackenem SPIR-V-Paar, Windows-Vulkan.
    Backdrop (nachgezogen): `snapshotBackdrop` in `runUIPass` beendet den UI-Pass, kopiert das
    Viewport-Bild mit Mip-Kette nach `m_uiBackdropImg` (Blit, der Unschärfe-Radius wählt die Stufe) und
    beginnt den Pass neu (`m_uiViewportRP` lädt). Veraltet nach jedem Quad wie in GL. Geprüft: `materials`
    auf Vulkan neben Metal gleich, auch die Glas-Kachel; Khronos-Schicht ohne VUID; `ui_material` und
    `ui_image` bestehen; `ctest -j4` 419/419.
    `ui_material` prüft die Glas-Kachel jetzt mit (Farbprobe `glass`).
    Nicht geprüft: der Aufruf in der Spiel-Kette (`VulkanRenderer.cpp`, zweiter `runUIPass` mit
    `m_uiViewportFB`), kein Bild hat ihn durchlaufen; alle Aufnahmen kamen aus dem Editor-Viewport.
    Offen (`shortcut:` im Code): der Inline-Pass direkt in die Swapchain (ohne Viewport-Bild) löscht beim
    Beginn und lässt sich nicht unterbrechen, dort liest heBackdrop weiß oder den letzten
    Viewport-Schnappschuss. Der DLSS-G-UI-Puffer nimmt den Schnappschuss des Hauptpasses.
    D3D11/D3D12: der Backdrop ist Schritt 27 (Id 2035, Vorbild `snapshotBackdrop`, Commit `6a74fde4a`).
    Für Schritt 26 heißt das: die Glas-Kachel bleibt auf D3D weiß und die Farbprobe `glass` von
    `ui_material` schlägt dort fehl, bis Schritt 27 fertig ist; alle anderen Kacheln müssen stimmen.
13. UI-Materialien auf D3D11 und D3D12 (06.12.2026, NN-WS03, RTX 4070, Schritt 26):
    * Gemeinsam `src/HE_Rendering/src/Backends/D3D_Shared/UIMaterialD3D.h` (`HE::d3dui`): Shader-Paar (gebacken vor
      `uiVertex` + `fragment`), U-Block, HeUI, eigenes HeLighting (Zeit in `sunDir.w`, `HE_SKY_TIME`).
    * D3D11 (`renderUIPass`, `uiMaterialEntry`): Shader nach Fragment-Hash, Texturen/Parameter je Material einmal pro
      Pass, die Material-CBs per DISCARD, neu nur der HeUI-CB (b8). Fehlschlag: das Quad zeichnet seine Farbe.
    * D3D12 (`renderUIPass12`, `addUIMaterialEntry`, `uiMaterialPSO`): eigene Root-Signatur
      `DescribeUIMaterialRootSignature` (Material-Signatur + t9 hinter dem 25er-Block, Tabelle = 2 Ring-Blöcke), HeUI
      über `kRootLightCBVS` (b8), Konstanten aus den Mesh-Material-Ringen (2 Slots je Quad), eigener Licht-CB.
      Der Cursor-Reset steht jetzt am Anfang von `DrawScene`: hinter den Early-Returns lief er in einer leeren Szene
      nie, die UI hätte den Ring nach wenigen Frames voll gehabt.
    * Grenzen: höchstens 512 Material-Quads je Frame auf D3D12 (Ring mit den Mesh-Materialien geteilt, die UI kommt
      zuletzt; mit DLSS-G/XeSS-FG zeichnet die UI zweimal), darüber zeichnet das Quad seine Farbe.
    Geprüft: `ctest -j4` 421/421, Hilfe-Audit 1371/1371; WARP-Fall „D3D12: UI-domain materials build against the UI
    material root signature" (sieben UI-Materialien; die Mesh-Signatur lehnt den Backdrop-Shader ab); Zeugenserie
    D3D11/D3D12/Vulkan, neu in `docs/images/widget-342-{effects,materials,look-neon}-{d3d11,d3d12,vulkan}.png`
    (die übrigen 21 Bilder pixelgleich zu Schritt 25). Mit `HE_SKY_TIME=0.6`: D3D11 = D3D12 bei `materials` und
    `look-neon` pixelgleich; Vulkan weicht bei `materials` nur in der Glas-Kachel ab, bei `look-neon` höchstens um 1;
    bei `effects` Unterschiede nur in den Rauschzellen von `UI_Dissolve` (132 Pixel D3D11/D3D12, 2478 zu Vulkan).
    D3D12 600 Frames = 16 Frames; Debug-Layer und GPU-Validierung ohne Meldung.
    **Nicht erfüllt:** `he_vk_imagetests.py --cases ui_material` auf D3D11 und D3D12: nur die Probe `glass` schlägt
    fehl (255/255/255 statt 163/164/167), die anderen drei bestehen; Vulkan 4/4. Backdrop = Schritt 27 (Frage 196 an
    die Queen, unbeantwortet; Probe nicht geändert).
    Nicht geprüft: D3D11 mit Debug-Layer (kein Schalter), gepacktes Spiel mit gebackenem HLSL-Paar, der Pfad direkt in
    die Swapchain, der UI-Puffer von DLSS-G/XeSS-FG, gedrehte oder geclippte Material-Quads als eigenes Bild.
    Gesehen, nicht geändert: Vulkans `drawMaterialQuad` kopiert `graphTextureIds/Paths` und die Shader-Texte je Quad
    (Allokationen im Frame); das UI-HeLighting auf Vulkan und D3D hat kein Lichtfenster, Wind und Wetter (GL hat sie),
    ein beleuchtetes UI-Material oder ein Wind-/Weather-Knoten liest dort 0; GL ignoriert `HE_SKY_TIME` in der UI.
    Nächster Schritt: Schritt 27 (`heBackdrop` auf D3D: statt Weiß den Schnappschuss in D3D11 t9 bzw. D3D12
    `kUISlotBackdrop` binden), danach läuft `ui_material` auf D3D grün.
14. Gamepad, Stick, mehr Material-Slots (06.12.2026, Mac; Commits `a361de70e`, `edb78a316`, `d49cf1fa5`):
    - Try im Designer liest das Gamepad wie das Spiel (`driveTryRun`, `UIEditorPanel.cpp`): Steuerkreuz ein
      Schritt je Druck, Süd aktiviert, Ost schließt die oberste Ebene. Nur solange die Leinwand die Tastatur
      hat (einmal hineinklicken).
    - Acht Richtungen: `NavDir` hat vier Diagonalen, `uiNavTarget` rechnet die Richtung als Vektor
      (`UIWidgetTree.cpp`); Liste, Baum, Slider, offenes Dropdown nehmen nur die vier geraden.
      `WidgetManager::navigateStick(x, y, …)`: linker Stick, ein Schritt je Auslenkung (ab 0.55, los unter 0.3).
      Spiel und Editor-Play rufen es nur im Eingabemodus `UIOnly` (sonst gehört der Stick der Spielfigur),
      Try immer. Von mir entschieden, kippbar: kein Auto-Repeat beim Halten, wie beim Steuerkreuz.
    - Material-Slot zusätzlich bei TextInput, ComboBox, RadioButton, ListView, TreeView, Accordion, DatePicker,
      ColorPicker, Separator, Toast, InputGlyph (`hasMaterialSlot()` + `mat` am Hintergrund-Quad). ContextMenu
      ausdrücklich nicht. Test „Material slot: every type that offers one…" hält Slot und Zeichnen zusammen.
    Geprüft: `ctest -j4` 419/419, Help-Audit grün. Nicht geprüft: kein echter Controller (Tests speisen
    ImGui-Tasten bzw. Stick-Werte ein), kein Pixelbild der neuen Slots.
    - Mehrere Slots je Element: `UIElement::partMaterials` (Teilname, Pfad, aufgelöste Id) und
      `materialParts()`: Slider „Track", „Handle"; ProgressBar „Track"; CheckBox und RadioButton „Mark".
      JSON `partMaterials: {Teil: Pfad}` nur wenn gesetzt (alte Widgets bleiben bytegleich), aufgelöst in
      `WidgetManager::resolveElementAssets`, Element State wird auch auf Teil-Quads gestempelt
      (`UIWidgetTree.cpp`), Designer: Zeilen „Track/Handle/Mark Material" im Abschnitt Material.
      Test „Material slot: a type's parts take their own material". `ctest -j4` 419/419, Audit grün.
      Nicht geprüft: kein Pixelbild und kein Lauf im Editor mit einem Teil-Material (der Test setzt die Id
      direkt); Referenz-Scan und Export lesen den UIWT-Chunk als ganzes JSON (`AssetRefScan.h`), der neue
      Pfad sollte also mitkommen, ein Test mit einem Teil-Material im gepackten Spiel fehlt.
      Ausgelassen (`shortcut:` in `UIElement.h`): eigene Parameterwerte je Teil; Teil-Slots für TabBox,
      ScrollBox-Leiste, ComboBox-Liste; kein Script-Property für Teil-Materialien.
    - Nachzug: der Stick hält seine Richtung, bis er mehr als 0.7 Sektoren (31.5°) davon abweicht, flattert
      also nicht an einer Sektorgrenze (`navigateStick`, geprüft mit 20°/25°/130° im Navigations-Test).
      Test „Material slot: a part's path reaches its quad in a running widget…" geht den ganzen Weg
      (Pfad im Widget, `resolveElementAssets`, Quad mit Id, State bei disabled). Abschnitt Material im
      Designer steht auch offen, wenn nur ein Teil-Material gesetzt ist. `ctest -j4` 419/419, Audit grün.
      Offen von mir entschieden: Stick nur in `UIOnly`; Standard ist `GameAndUI`, ein Menü, das den Modus
      nie setzt, bekommt also nur das Steuerkreuz. Weg eines echten Pads bis Try nur gelesen, nicht
      gefahren: `Window.cpp:199` startet SDL_INIT_GAMEPAD, das ImGui-SDL3-Backend füllt die Pad-Tasten
      auch ohne NavEnableGamepad (`imgui_impl_sdl3.cpp:891`), ImGui-Nav selbst bleibt aus. Glow/Sheen deckt bei Separator/Toast das ganze Rechteck.
15. Mehr fertige UI-Materialien (06.12.2026, Mac): `UIEffectMaterial` um sieben verlängert (angehängt, Reihenfolge
    ist die UUID): `UI_Glass` (Backdrop, Blur/Tint), `UI_Stripes`, `UI_Scanlines`, `UI_Ripple`, `UI_Spinner`,
    `UI_Wipe` (Amount/Softness), `UI_InnerShadow`. Bauer in `UIEffectMaterials.cpp` (Helfer `pixels`, `triangle`:
    Muster in Pixeln, nicht in UV, damit ein Ring rund bleibt), Dateien in `EditorDeps/EngineContent/Materials`.
    Bewusst nicht: Verlauf, Rahmen, Schlagschatten (sind Element-Eigenschaften).
    - Wurzelfix dabei: ein deckendes Material malte das ganze Quad, ein rundes Element wurde eckig. Alle elf
      gehen jetzt durch `surface()`/`outline()` (Translucent, auf den eigenen Umriss geschnitten); die vier alten
      Dateien sind deshalb neu erzeugt (gleiche UUIDs, gleiche Parameter).
    - `mat_gen` in den Scratchpad, zweimal bytegleich; Water/WaterFoam/WaterSpray/DisplacementDemo gleich wie
      eingecheckt, nur `UI_*` kopiert. Neue UUIDs `{0x608..0x60E, 1}` kommen in EngineContent sonst nicht vor.
    - Geprüft: `ctest -j4` 419/419 (ein Lauf mit rotem `test_collab_controller`, einzeln grün: Netz-Flake),
      je Material eine Verhaltensprüfung in `test_mat_cpu_eval.cpp`, Help-Audit grün. Bild
      `HE_DUMP_UITEST=effects2` (neu, `EditorApplication.cpp`, `effects2-off` = ohne Material) auf Metal und
      Vulkan gleich; altes Blatt `effects` auf Metal vorher/nachher bis auf die Zeit-Kacheln gleich.
    - Das Blatt hat eine dritte Zeile: `UI_Stripes` auf der Füllung einer runden ProgressBar und eines Sliders,
      `UI_Ripple` auf dem Slider-Teil „Handle": der Umriss-Schnitt folgt dem Füll-/Teil-Quad (Form wie ohne Material).
    - Bekannt, nicht neu: das Alpha der Elementfarbe erreicht ein Material nicht (`vColor` ist vec3, Opaque schrieb
      Alpha 1, `MaterialGraph.cpp:3089`); ein halbtransparentes Element mit Material ist deckend, vorher wie jetzt.
    - Nicht geprüft: D3D11/D3D12 (`UI_Glass` ist dort weiß bis Schritt 27), Software-Renderer nur über die
      CPU-Tests, kein Bild; nichts auf den EngineContent-Server veröffentlicht (braucht das Ja des Owners).
16. Schritt 26 abgeschlossen (08.12.2026, NN-WS03, RTX 4070, Stand `2e5b9bd97`), kein Code geändert:
    - Entscheidung der Queen (Antrag 198, ersetzt „Nicht erfüllt" aus Punkt 13): 26 gilt ohne die Probe `glass` als
      erfüllt, `glass` auf D3D11/D3D12 gehört zur Abnahme von Schritt 27 (Id 2035). Der Hive-Check von 26 endet bis
      dahin mit Exit 1.
    - `ui_material` D3D11 und D3D12: `red TR` (234,36,0), `green BL` (16,233,0), `blue check` (25,76,204) bestehen;
      `glass` 255/255/255 statt 163/164/167. Vulkan 4/4.
    - Punkte 14 und 15 erstmals auf D3D gezeichnet (`effects`, `effects2`, `HE_SKY_TIME=0.6`): elf `UI_*` samt
      Umriss-Schnitt, Streifen auf dem Füll-Quad, Ripple auf dem Slider-Teil „Handle". D3D11 = D3D12 pixelgleich
      (`materials`, `look-neon`, `effects2`; `effects` 132 Pixel in `UI_Dissolve`). Gegen Vulkan weicht `effects2`
      nur in der Glas-Kachel ab (60..300 x 80..250). `docs/images/widget-342-effects-{d3d11,d3d12,vulkan,opengl}.png`
      erneuert (alte Vorlagen im Bild), `materials`/`look-neon` unverändert.
    - `ctest -j4` 419/421; `sdk_example_project` (ohne vcvars gestartet, `rc` fehlte) und `test_team_sync` (`waiting`
      0 statt 2, Ursache nicht untersucht) bestehen im Nachlauf. WARP-Fall einzeln: 62 Prüfungen. Hilfe-Audit 1371/1371.
    - Gesehen, nicht geändert: im Neon-Look zeichnet OpenGL die obere Rahmenzeile des Textfelds dünner als
      D3D11/D3D12/Vulkan (Bildzeile 408, kein Material-Quad).
    - Nächster Schritt: Schritt 27, wann entscheidet der Mensch (Welle des Themas noch nicht offen).
17. Backdrop auf D3D11 und D3D12 (08.12.2026, NN-WS03, RTX 4070, Schritt 27):
    - Beide: ein Schnappschuss mit Mip-Kette vor **jedem** Quad, dessen Fragment `heBackdrop` enthält (wie GL, wo
      „veraltet nach jedem Quad" dasselbe ergibt). `HeUI screen.z` stand schon auf 0.
    - D3D11 (`renderUIPass`, `snapshotBackdrop`): `CopySubresourceRegion` + `GenerateMips` aus dem gebundenen Target,
      also auch direkt in die Swapchain.
    - D3D12 (`ensureUIBackdrop`, `snapshotUIBackdrop`): Kopie nach Mip 0, jede Stufe mit dem vorhandenen `aaBlitPSO`
      aus der darüber; die Mip-SRVs liegen hinter den Bildern in `m_uiAtlasHeap`. `renderUIPass12` bekommt jetzt
      Target und RTV; `barrier12` kann eine einzelne Subresource.
    - `shortcut:` im UI-Puffer von DLSS-G/XeSS-FG gibt es keinen Schnappschuss, jedes Milchglas-Quad liest dort den
      letzten des Hauptdurchgangs.
    - Geprüft: `ui_material` D3D11 und D3D12 4/4, `glass` 163/164/167 (Abweichung 0). Blatt `materials` pixelgleich
      auf D3D11, D3D12, Vulkan, OpenGL. `effects2` (mit `UI_Glass`): D3D11 = D3D12, zu Vulkan 7 Pixel um 1; die
      Glas-Kachel weicht von OpenGL in 1 Pixel um 1 ab (der Rest des Blatts bewegt sich, GL ignoriert `HE_SKY_TIME`).
      D3D12 mit Debug-Layer und GPU-Validierung ohne Meldung, auch mit einmalig erzwungenem Neuanlegen der Textur je
      Frame (Größenwechsel-Pfad). `ctest -j4` 421/421 (Quelltext-Wächter in `test_culling.cpp` nachgezogen),
      Hilfe-Audit 1371/1371. `docs/images/widget-342-materials-{d3d11,d3d12}.png` erneuert (nur die Kachel anders).
    - Nicht geprüft: der Pfad direkt in die Swapchain, der DLSS-G/XeSS-FG-Puffer, D3D11 mit Debug-Layer, ein echtes
      Ändern der Viewport-Größe im Editor, gepacktes Spiel. Kosten nicht gemessen (nur Frames mit Milchglas zahlen:
      je Quad eine Kopie in voller Größe plus die Kette).
    - Nächster Schritt: aus Schritt 27 folgt keiner; offen ist nur das eben Ungeprüfte.
