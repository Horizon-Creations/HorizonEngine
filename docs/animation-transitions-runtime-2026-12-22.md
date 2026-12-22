# Animation-Übergänge: Exit Time, Any State, Priorität, Unterbrechung

Hive-Thema #375, Schritt 3. Design: `animation-transitions-plan-2026-12-21.md` §4; hier steht, wie
es gebaut ist (und wo es davon abweicht, siehe „Decisions taken").

## Verhalten

- **Priorität:** erst alle Any-State-Übergänge, dann die des States, je in Array-Reihenfolge. Der
  erste, dessen Exit-Tor offen ist und dessen Bedingungen alle gelten, wird genommen.
- **Exit Time** (`hasExitTime`, `exitTime`): in Runden des Quell-States (`clipLaps + clipTime/period`).
  Unter 1 auf einem Loop: in jeder Runde ab `exitTime` (auch wenn ein Frame das Fenster überspringt).
  Ab 1, oder ohne Loop: ab Erreichen offen. Bedingungen zählen erst ab da. Ohne Bedingungen feuert
  nur ein Übergang mit Exit Time.
- **Any State** (`fromAnyState`, `fromState` wird dann nicht gelesen): zielt nie auf den State, in dem
  die Maschine ist oder zu dem sie gerade blendet.
- **Unterbrechung** (`interruption` am laufenden Übergang): `None` wie bisher; `Current` = Übergänge
  des Quell-States, `Next` = die des Ziels, Any State in beiden Fällen. Es unterbricht nur, was in der
  Reihenfolge **vor** dem laufenden steht (bei `Next` zählen alle Übergänge des Ziels). Ein Fade wird
  nicht neu gestartet: nur das Ziel selbst (`Next`) darf wieder auf den angesteuerten State zeigen.
- **Ablauf:** Frame N rechnet die alte Überblendung zu Ende, ab N+1 ist die Ausgangsseite die
  eingefrorene Pose (`frozenPose`), das Ziel beginnt bei 0. `currentStateName` ist die Quelle des
  genommenen Übergangs (`Current`: A, `Next`: B). Exit Time gegen einen eingefrorenen Playhead ist zu.
- **Notifies:** abgeschnittene Playheads feuern nichts mehr, der neue wird frisch geprimed. Die
  Dominanzregel ist unverändert (Frame-0-Notify nur, wenn schon der erste Fade-Frame α ≥ 0,5 hat).
- **Root Motion:** das Tempo des letzten Frames läuft als Ausgangsseite weiter (auf der Uhr des Fades,
  `dt * playbackSpeed`) und blendet mit aus.
- **JSON:** vier neue Schlüssel (`fromAnyState`, `hasExitTime`, `exitTime`, `interruption` 0/1/2);
  fehlen sie, verhält sich der Übergang wie vorher.

## Handoff

- **Topic / step:** #375, Schritt 3 (Exit Time, Any State, Priorität, Unterbrechung)
- **Branch / commit:** `claude/animation-state-machine-berg-nge-vollwertig`, siehe `git log -1`
- **Done:** Laufzeit und Format für alle vier Punkte. Im Editor noch nicht einstellbar (nur JSON/Collab).
- **Files touched:** `AnimationStateMachineSystem.cpp` (`exitReached` :184, `pickTransition` :203,
  `beginTransition` :226, Unterbrechung am Ende des `inTransition`-Blocks `if (cut)` :534);
  `AnimatorStateMachineGraph.h:95-122` + `.cpp`; `AnimatorStateMachineComponent.h` (Laufzeitzustand,
  nicht gespeichert); `McpToolsAnimator.cpp` (Tot-Meldungen kennen die neuen Felder).
- **Verified (Windows, MSVC):** Release **und** Debug: `test_animationsystem` 65/65 (16 neue Fälle),
  dazu `animator_state_machine_graph`, `animation_notify`, `root_motion`, `mcp_tools_animator`,
  `collab_docsync`, `scene_serializer`, `animator_host`, `blend_space` grün.
- **Not verified:** macOS/Linux und CI; Kosten nicht gemessen (die Prüfschleife läuft jetzt zweimal über
  die Übergänge: Any, dann State); Root Motion im CharacterController-Modus und Unterbrechung mit
  Blend-Space-States haben keinen eigenen Test; Panel nicht angesehen.
- **Decisions taken:**
  - `fromAnyState` statt leerem `fromState`: „+ Transition" im Panel und ein Umbenennen auf "" erzeugen
    leere Namen, die sonst plötzlich von überall feuern würden.
  - Ausgangspose = Schnappschuss (Plan D7), nicht `clipTime = transitionPlayhead`: das spränge.
  - Nur Höherrangiges unterbricht (Plan hatte „Ordered Interruption" verworfen): sonst tauschen zwei
    dauerhaft wahre Bedingungen ewig die Plätze.
  - Root Motion hält das Tempo (Plan §4.4: neutrales Delta): das wäre ein Sprung auf fast 0.
  - `exitTime == 1` auf einem Loop bleibt ab Ende der ersten Runde offen (Plan §4.2: jede Runde).
  - `canTransitionToSelf` (Plan §3.3) weggelassen; niemand hat danach gefragt.
- **Collab-Schlüssel (unverändert, aber jetzt öfter mehrdeutig):** er hasht nur from/to/param. „A→B
  [a]" mit und ohne Exit Time haben denselben Schlüssel, ebenso ein Any-Übergang mit übrig gebliebenem
  `fromState` und der eigene Übergang dieses States. Lösung: Transition-Ids (Plan D9).
- **Pending:** Editor/MCP/Skript-API (Plan §8.4): die neuen Felder einstellen, Any-Knoten, `fromAnyState`
  in der MCP-Ausgabe; Ids statt Namen (D8/D9); Reste aus Schritt 2 (Typ-Auswahl, `resetTrigger`).
- **Traps:** Die Frame-0-Notify eines eingehenden Clips feuert bei kleinem `dt` nie, ein Test „feuert
  nicht doppelt" ist dann leer: `dt >= duration/2` wählen. Ein Fade, der kürzer als `dt` ist, beginnt
  und endet im selben Tick. Ändert sich nur `HorizonScene.dll` (keine Testdatei), linkt `he_tests` nicht
  neu und `tests/` behält die alte DLL: selbst kopieren, sonst testet der Lauf den alten Code.
- **Next steps:** 1. Panel: je Übergang Exit Time, Interruption, „Any State"; Hilfetexte in
  `EditorHelp.cpp`. 2. MCP: dieselben Felder in `animator_transition_set` und `transitionJson`.
