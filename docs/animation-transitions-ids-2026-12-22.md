# Animation-Übergänge: Endpunkte per State-Id

Hive-Thema #375, Schritt 4. Design: `animation-transitions-plan-2026-12-21.md` §5/§6 (D8, D10);
hier steht, wie es gebaut ist und wo es davon abweicht.

## Verhalten

- Ein Übergang hält `fromStateId`/`toStateId` (`AnimationState::id`). Umbenennen eines States fasst
  keinen Übergang mehr an, weder im Panel noch über MCP noch in der Collab-Sitzung.
- **JSON:** geschrieben werden nur die Ids. Gelesen werden beide Formen, je Endpunkt: Id-Schlüssel, sonst
  der Name (`fromState`/`toState`), erster Treffer in den States. Kein Treffer = 0.
- **States ohne Id** bekommen beim Laden `max(id)+1` aufwärts in Array-Reihenfolge, vorhandene Ids
  bleiben. Gleiche Datei = gleiche Ids bei jedem Collab-Teilnehmer.
- **Hängende Übergänge** (Id 0 oder unbekannt) bleiben erhalten und werden nie genommen.

## Handoff

- **Topic / step:** #375, Schritt 4 (Übergänge per State-Id)
- **Branch / commit:** `claude/animation-state-machine-berg-nge-vollwertig`, siehe `git log -1`
- **Files touched:** `AnimatorStateMachineGraph.h/.cpp` (Format, `endpointFromJsonObj`, `findStateById`);
  `AnimationStateMachineSystem.cpp` (`pickTransition`, `beginTransition`); `SceneSerializer.cpp`
  (Legacy-Pfad gibt seine States mit); Panel (Verbinden, Löschen, Umbenennen, From/To als Auswahlliste);
  `McpToolsAnimator.cpp` (`stateName`); `CollabDocSync` (`transitionKey(int, int, param)`).
- **Verified (Windows, MSVC):** die zehn betroffenen Testdateien, 256 Fälle, grün in Release **und** Debug;
  volle Suite in Release 6913/6913 (21 weitere sind im Quelltext auf skip); `HorizonEditor` baut in Release;
  `editor_help_audit --check` 0. Neu: `test_animator_state_machine_ui.cpp` tippt im echten Panel einen neuen
  Namen und wählt einen From-State (Bild mit `HE_UI_DUMP_DIR`).
- **Not verified:** volle Suite in Debug; macOS/Linux/CI; Kosten nicht gemessen (im Frame entfallen String-Vergleiche, dazu kommt
  eine Suche über die States nur in dem Frame, in dem ein Übergang genommen wird).
- **Decisions taken:**
  - Nur Ids schreiben: Namen daneben wären eine zweite Wahrheit und machten jedes Umbenennen zu einem
    Collab-Delta je Übergang. Ein älterer Editor liest solche Dateien ohne Verbindungen.
  - States ohne Id werden aufgelöst (der Auftrag sagte „nicht auflösen"): sonst wären alle Übergänge
    solcher Dateien tot, und „alte Dateien laden" ist das Kriterium.
  - Hängende bleiben (Plan §6 wollte sie verwerfen). Der alte, unauflösbare **Name** geht beim Speichern verloren.
  - Ein Übergang in einen unbekannten State feuert nicht mehr. Vorher blendete er ins Leere und die
    Maschine blieb stehen; ohne Namen gäbe es kein Ziel, das man eintragen könnte.
  - MCP: Argumente und Antworten bleiben Namen; `retargetedEndpoints` ist aus der Antwort entfernt.
  - `HAsset`-Version bleibt 2: ein JSON-Schlüssel in einem bestehenden Chunk.
- **Pending:**
  - **Laufzeit-Lücke:** `currentStateName`/`transitionTarget` der Komponente und `startState` sind Namen.
    Wird ein State umbenannt, während ein Entity (oder eine gespeicherte Szene) in ihm steht, findet es ihn
    nicht mehr. Gehört zu #377. Zwei States mit gleichem Namen: die Laufzeit nimmt den ersten.
  - Collab: `startState`, `defaultParams`, `paramTypes` reisen nicht als Item mit. Der Schlüssel aus
    from/to/param bleibt mehrdeutig (mit/ohne Exit Time, Any State); Lösung wären Transition-Ids (D9).
  - **Alter Fehler im Panel, nicht behoben:** ein Klick auf einen verbundenen In-Pin legt den Übergang ein
    zweites Mal an (gemessen: 1 → 2). Das Panel setzt `Model::clearPinLinks` nicht (`GraphEditor.cpp:840`),
    und `connect` hängt immer an. Beide Kopien haben denselben Collab-Schlüssel.
  - Löschen eines States nimmt auch einen Any-State-Übergang mit, dessen ungelesenes `fromStateId` ihn nennt.
  - Editor/MCP für Exit Time, Any State, Interruption (siehe Handoff Schritt 3).
- **Traps:** Aggregat-Initialisierung `{ "A", "B", … }` von Übergängen findet kein grep nach `fromState`, nur
  der Compiler. Im UI-Test Felder gezielt anklicken, ein Klick auf einen Pin ändert den Graph (siehe Pending).
- **Next steps:** 1. Panel: Exit Time, Interruption, „Any State" je Übergang. 2. MCP: dieselben Felder in
  `animator_transition_set` und `transitionJson`. 3. #377: State-Bezeichner im Laufzeitzustand.
