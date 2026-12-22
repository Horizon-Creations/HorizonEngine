# Animation-Übergänge: typisierte Parameter, Trigger, Bedingungslisten

Hive-Thema #375, Schritt 2. Design: `animation-transitions-plan-2026-12-21.md` (D1, D2; §3.1, §3.2).

## Handoff

- **Topic / step:** #375, Schritt 2 (typisierte Parameter, Trigger, Bedingungslisten)
- **Branch:** `claude/animation-state-machine-berg-nge-vollwertig`
- **Done:**
  - `ParamType` Float/Int/Bool/Trigger in `graph.paramTypes`; Werte bleiben in der float-Karte.
  - `AnimationTransition::conditions` (UND), Operatoren neu `NotEqual`, `IsSet`; leere Liste feuert nie.
  - Trigger = `IsSet`-Bedingung; wird nur beim **genommenen** Übergang auf 0 gesetzt.
  - Alte Form (`paramName/op/threshold`) lädt als Liste mit einem Eintrag; `SceneSerializer`-Legacypfad
    nutzt jetzt denselben Leser. Geschrieben wird nur die neue Form (`version` 2).
  - Script-API `Animation.Animator.setBool/setInt/setTrigger` (Registry, C++, HcNodeDocs).
- **Where:** `AnimatorStateMachineGraph.h/.cpp`; `AnimationStateMachineSystem.cpp` (`evalCondition`,
  Prüfschleife, Scope `AnimTransitions`); `McpToolsAnimator.cpp` (`firstParam`: Tripel = erste Bedingung);
  `CollabDocSync.cpp` (`keyOf`, gleiche Regel); Panel: je Bedingung Op/Param/Thresh.
- **Verified (Release, macOS):** `test_animator_state_machine_graph` 16/16; Vollbau aller Targets
  (inkl. `HorizonEditor`) und voller `ctest` 418/418; `editor_help_audit --check`.
- **Not verified:** Debug-Build; Windows/Linux (keine CI gestartet); Panel nicht angesehen (kein
  Screenshot, kein UI-Test); Laufzeitkosten nicht gemessen.
- **Decisions taken:** Endpunkte bleiben **Namen** (Schritt-Grenze, abweichend von §8 im Plan, das Ids
  mit dem Format zusammen wollte). `paramTypes` ist reine Metadaten, die Laufzeit liest sie nicht.
- **Pending:**
  - Panel hat keine Typ-Auswahl und keine Knöpfe „Bedingung dazu/weg"; MCP kann weder `paramTypes`
    setzen noch eine zweite UND-Bedingung anlegen (nur JSON/Collab).
  - `resetTrigger` (Plan §3.1) und die Lade-Warnung „Operator passt nicht zum Typ" (§3.2) fehlen.
  - `scripts/script_api_docs/registry.json` (Website-Referenz) nicht neu erzeugt.
  - Alles aus Plan §3.3 ff.: Ids, Exit Time, Any State, Priorität, Unterbrechung.
- **Traps:**
  - `AnimatorHost` synct nur **Float**-Variablen, jeden Frame: eine Graph-Variable mit dem Namen eines
    Triggers überschreibt ihn. Bool/Int-Variablen werden (wie bisher) nicht übernommen.
  - Ein Parameter wird aus `defaultParams` **und** `paramTypes` gelöscht, sonst bringt das Laden ihn zurück.
  - Der Collab-Adapter führt nur States und Transitionen als Items; `defaultParams`/`paramTypes` nicht.
- **Next steps:** 1. Plan §8 Schritt 2 (Exit Time, Any State, Priorität). 2. Ids statt Namen (D8/D9).
  3. Editor: Typ-Auswahl und Bedingungsliste.
