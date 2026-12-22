# Animation-Übergänge im Editor

Hive-Thema #375, Schritt 5. Format und Laufzeit: `animation-transitions-runtime-2026-12-22.md`,
`animation-transitions-ids-2026-12-22.md`. Dieser Schritt ändert nur den Editor.

## Verhalten

- **Bedingungen:** „+ Condition" zeigt eine leere Zeile, die erst gespeichert wird, wenn etwas darin
  steht (eine gespeicherte Bedingung ohne Parameter hielte den Übergang für immer zu). `×` nimmt eine
  Zeile weg. Mit Exit Time und ohne Bedingung erscheint keine leere Zeile, denn es braucht keine.
- **Any State:** Häkchen am Übergang oder Ziehen vom Knoten „Any State" auf der Canvas. „From"
  verschwindet, und `fromStateId` wird 0.
- **Has Exit Time / Exit Time, Interruption** (None, Current, Next) je Übergang.
- **Parameter:** Typ Float/Int/Bool/Trigger. Das Wertfeld passt sich an (Zahl, ganze Zahl, Häkchen), und
  ein Typwechsel bringt den Wert mit. Der Wert bleibt in `defaultParams`.

## Handoff

- **Topic / step:** #375, Schritt 5 (Editor)
- **Branch / commit:** `claude/animation-state-machine-berg-nge-vollwertig`, siehe `git log -1`
- **Files touched:** `AnimatorStateMachineEditorPanel.cpp` (`kAnyStateNode` :77, Canvas :463-515,
  Übergänge :660-777, Parameter :778); `EditorHelp.cpp` (Scopes `State Machine Transitions/`,
  `State Machine Parameters/`); `GuidesCharacter.cpp` (zwei Aussagen, die nicht mehr stimmten);
  `test_animator_state_machine_ui.cpp` (vier neue Fälle).
- **Verified (Windows, MSVC):** volle Suite in Release 6917/6917 (21 weitere sind im Quelltext auf skip); in
  Debug (ImGui-Asserts an) die sieben betroffenen Testdateien, 173 Fälle; `HorizonEditor` baut in Release;
  `editor_help_audit --check` 0 offen. Bild angesehen: `animator_transition_any_exit.bmp`
  (`HE_UI_DUMP_DIR`), am Thema #375 angehängt. Nach der
  letzten Korrektur (getippte Int-Werte runden) liefen nur noch Animator- und Hilfe-Tests, Release und Debug.
- **Not verified:** volle Suite in Debug; der Editor selbst nicht gestartet (nur das Panel im Test); macOS/Linux/CI; Kosten nicht gemessen (nur Editor-UI, kein Laufzeitcode).
- **Decisions taken:**
  - Knoten **und** Häkchen: der Schritt nennt den Knoten, der Auftrag das Häkchen; beide setzen `fromAnyState`.
  - Der Ort des Knotens wird nicht gespeichert (das Format war in diesem Schritt tabu). Er liegt nach jedem
    Laden über den States; ihn zu verschieben macht das Asset nicht „ungespeichert".
  - Any State setzt `fromStateId` auf 0, sonst hätte der Übergang denselben Collab-Schlüssel wie der eigene
    dieses States. Häkchen wieder weg heißt: „From" neu wählen.
  - Löschen eines States lässt Any-State-Übergänge stehen, die ihn nur ungelesen nennen (offen aus Schritt 4).
- **Pending:**
  - Der alte Fehler aus Schritt 4 gilt weiter: Klick auf einen verbundenen In-Pin verdoppelt den Übergang.
  - Reihenfolge der Übergänge (= Priorität) lässt sich im Panel nicht ändern, nur durch Löschen und Neuanlegen.
  - „Op" bietet bei jedem Typ alle Vergleiche an, und nichts warnt vor einem Übergang, der nie feuern kann
    (Plan §3.2/§4.1).
  - Entf auf dem Knoten „Any State" löscht nichts, markiert das Asset aber als ungespeichert.
  - MCP: Exit Time, Any State, Interruption und Typen in `animator_transition_set` / `transitionJson`.
  - Collab: `paramTypes` und `defaultParams` reisen nicht als eigenes Item mit.
- **Traps:**
  - `python3` ist auf NN-WS03 der Store-Platzhalter; `python scripts/editor_help_audit.py --check` geht.
  - Controls im UI-Test über ihre ImGui-Id suchen (`hover`/`press`/`pick` im Test), nicht über Pixel.
  - Die Suite läuft in sechs Prozessen nach Testdateien geteilt in 9 Minuten (Summe 24); jeder
    Prozess braucht ein eigenes `APPDATA` **und** `TEMP`.
- **Next steps:** 1. In-Pin-Fehler: `Model::clearPinLinks` im Panel setzen. 2. MCP-Felder. 3. #377.
