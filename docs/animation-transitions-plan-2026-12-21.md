# Animation: State-Machine-Übergänge vollwertig

Design für Hive-Thema #375, Schritt 1. Nur dieses Dokument; kein Code. Die Folgeschritte
(Format, Laufzeit, Editor) bauen auf den Entscheidungen hier auf, ebenso #377
(Sub-State-Machines, Live-Debug) und #378 (Montagen/Slots, Bone-Sockets).

Branch: `claude/animation-state-machine-berg-nge-vollwertig`. Gegen diesen Stand geschrieben:
`3eea4d6da` (main nach PR #260). Aufbau auf `docs/skeletal-animation-root-motion-plan.md`
(§1.2 Playheads, §2/3 Root Motion und Notifies) und
`docs/skeletal-animation-layers-blendtrees-ik-plan.md` (§3: Laufzeitzustand bleibt in der
eigenen Komponente, nicht in Layern des Graphen — **diese Entscheidung bleibt**).

---

## 1. Was heute steht

| Was | Wo (geprüft am 21.12.) |
|---|---|
| `TransitionOp {Greater, Less, Equal}` und der Guard `transitionOpFromInt` | `src/HE_Core/include/AnimatorStateMachine/AnimatorStateMachineGraph.h:25-47` |
| `AnimationState::id` (stabil, 0 = unvergeben) | `…Graph.h:49-61` |
| `AnimationTransition`: `fromState`/`toState` als **Namen**, **eine** Bedingung `paramName/op/threshold`, `duration` | `…Graph.h:63-78` (die „KNOWN WART"-Notiz steht in 63-69) |
| Graph: `states`, `transitions`, `defaultParams` (Name→float), `startState` (ebenfalls ein **Name**) | `…Graph.h:80-88` |
| JSON-Leser/Schreiber; `"version": 1` wird geschrieben, aber nirgends gelesen | `src/HE_Core/src/AnimatorStateMachine/AnimatorStateMachineGraph.cpp:40-57` (Item), `:58-106` (Dokument) |
| `evalTransition`: ein `params.find`, fehlender Parameter = false | `src/HE_Scene/src/AnimationStateMachineSystem.cpp:144-155` |
| Prüfschleife: nur bei `!inTransition`, erster Treffer gewinnt, setzt `transitionTarget/Elapsed/Duration/NotifiesPrimed/Playhead` | `…System.cpp:249-275` |
| Crossfade-Fortschritt und Abschluss (`clipTime = transitionPlayhead`, Priming wandert mit) | `…System.cpp:277-431` |
| Laufzeitzustand: `params` (`unordered_map<string,float>`), `currentStateName`, `clipTime`, `transition*` | `src/HE_Scene/include/HorizonScene/Components/AnimatorStateMachineComponent.h:43-84` |
| Altes Inline-Format (vor dem Asset) wird in `LegacyConfig` gestaged | `…Component.h:100-107`, gelesen in `src/HE_Scene/src/SceneSerializer.cpp:2488-2545` |
| Collab-Schlüssel einer Transition: FNV-Hash aus `from + to + param` | `src/HE_Editor/CollabDocSync.cpp:84-91`, benutzt in `:758`, `:780`, `:803` |
| Umbenennen eines States schreibt alle Transitionen um | `src/HE_Editor/AnimatorStateMachineEditorPanel.cpp:547-552`; MCP: `McpToolsAnimator.cpp:584-587` |
| `PoseSource::period()`: Clip-Dauer in Sekunden, Blend Space = 1.0 (Phase) | `src/HE_Scene/src/PoseSource.h:60` |

Drei Beobachtungen, die den Zuschnitt bestimmen:

1. **Der Parameter-Schreibweg kennt nur float.** Skript-API `Animation.Animator.setParam(name, float)`
   (`EngineApi.cpp:7743`), der Sync-Graph (`AnimatorHost.cpp:127`, liest `.f`), die Szene
   (`SceneSerializer.cpp:1191`) und der Blend-Space-Pfad (`PoseFinalize.cpp:484`) lesen und
   schreiben alle dieselbe `unordered_map<string,float>`. Typen dürfen diese Karte nicht aufbrechen.
2. **Zwei Transitionen mit gleichem from/to/param haben denselben Collab-Schlüssel.** Der
   Hash-Schlüssel ist heute schon nicht eindeutig (zwei Übergänge mit verschiedenen Schwellen).
   Mit mehreren Bedingungen und Exit Time wird das unhaltbar.
3. **Kein Test und kein Reader prüft `version`.** Der Dateiformat-Wechsel muss also je Schlüssel
   erkannt werden, nicht je Versionsnummer.

---

## 2. Die Entscheidungen im Überblick

| # | Thema | Entscheidung |
|---|---|---|
| D1 | Parameter | Vier Typen `Float/Int/Bool/Trigger`; der **Typ** steht als Metadatum im Graphen (`paramTypes`), die **Werte** bleiben in der float-Karte. Die Bedingung trägt ihren Operator; der Auswerter braucht den Typ nicht. |
| D2 | Bedingungen | `conditions[]` je Transition, **UND**. Leere Liste ohne Exit Time = feuert nie (wie heute ein leerer `paramName`). |
| D3 | Mehrere Transitionen | Aus einem State **ODER**, in Array-Reihenfolge; der erste volle Treffer gewinnt. |
| D4 | Exit Time | Normalisierte Zeit des Quell-States, als **Tor** vor den Bedingungen. `<= 1`: jede Runde; `> 1`: einmal. |
| D5 | Any State | `from = -1` (`kAnyStateId`). Wird **vor** den State-eigenen Transitionen geprüft. |
| D6 | Priorität | Array-Reihenfolge, sonst nichts. Any zuerst, dann State-eigene. Kein Prioritätsfeld. |
| D7 | Unterbrechung | `None` (Standard) / `Current` / `Next`, pro Transition. Ausgangspose = **eingefrorener Schnappschuss** der letzten Crossfade-Pose. |
| D8 | Endpunkte | `from`/`to` und `startState` werden **IDs**. Namen verschwinden aus dem Speicher; nur der Leser kennt sie noch. |
| D9 | Transition-Id | Jede Transition bekommt eine eigene stabile `id`. Der Collab-Schlüssel **ist** diese Id. |
| D10 | Migration | Lesen beider Formen je Schlüssel, Schreiben nur der neuen. `version` wird 2, aber nicht ausgewertet. |
| D11 | Laufzeit-Zustand | `currentStateName` / `transitionTarget` **bleiben Namen** (Szene, Skript-API, ~25 Teststellen). |

---

## 3. Format

### 3.1 Parameter-Typen (D1)

```cpp
enum class ParamType : uint8_t { Float = 0, Int = 1, Bool = 2, Trigger = 3 };
constexpr ParamType paramTypeFromInt(int v);   // unbekannt -> Float
```

* **Ablage der Werte:** unverändert `sm.params` (`float`). Int liegt als ganze Zahl im float
  (exakt bis 2^24), Bool als 0/1, Trigger als 0/1 („gesetzt").
* **Ablage des Typs:** `AnimatorStateMachineGraph::paramTypes` (`unordered_map<string,ParamType>`),
  im JSON als `"paramTypes": {"speed": 0, "jump": 3}`. **Fehlt der Eintrag oder der ganze Schlüssel,
  ist der Parameter `Float`** — jedes alte Asset liest sich unverändert, und ein alter Editor
  ignoriert den Schlüssel. `defaultParams` bleibt die Quelle der Startwerte *und* der Namensliste;
  ein `paramTypes`-Eintrag ohne `defaultParams`-Eintrag legt beim Laden einen Default 0 an
  (eine Quelle der Wahrheit für „welche Parameter gibt es").
* **Warum der Typ nicht in die Karte wandert:** `sm.params` wird von vier Stellen mit Namen
  geschrieben (Skript, Sync-Graph, Szene, MCP). Eine Karte `name → {type, value}` hätte alle vier
  umgebaut und nichts gewonnen. Der Typ wird nur dort gebraucht, wo jemand **schreibt oder
  bearbeitet**, nicht dort, wo ausgewertet wird.
* **Typisierte Schreiber** (Folgeschritt): `setBool` (normalisiert auf 0/1), `setInt` (rundet),
  `setTrigger` (= 1), `resetTrigger` (= 0). `setParam(name, float)` bleibt unverändert und ist der
  rohe Zugriff; ein Trigger gilt bei jedem Wert ≠ 0 als gesetzt.
* **Parameter bleiben Name-adressiert** (keine Param-Ids). Skript-API, Sync-Graph und MCP
  adressieren per Name; eine Id würde dort nur eine Übersetzungstabelle erzeugen. Wer einen
  Parameter umbenennt, schreibt Bedingungen um — die Regel, die MCP heute schon hat
  (`animator_param_remove` verweigert, solange eine Transition ihn nennt).

### 3.2 Bedingung (D1, D2)

```cpp
enum class TransitionOp : uint8_t { Greater = 0, Less = 1, Equal = 2, NotEqual = 3, IsSet = 4 };

struct AnimationCondition
{
    std::string  paramName;
    TransitionOp op        = TransitionOp::Greater;
    float        threshold = 0.5f;
};
```

Der **Operator codiert die Semantik des Typs**, damit der Auswerter nie nachschlagen muss:

| Typ | erlaubte Operatoren | Bedeutung |
|---|---|---|
| Float | `Greater`, `Less` (`Equal` bleibt lesbar, Editor bietet es nicht mehr an) | Vergleich mit `threshold` |
| Int | `Greater`, `Less`, `Equal`, `NotEqual` | Vergleich mit `threshold` (der Schreiber hat gerundet) |
| Bool | `Equal` mit `threshold` 1 („true") oder 0 („false") | Vergleich; Wert ist 0/1 |
| Trigger | `IsSet` | wahr, solange der Wert ≠ 0; `threshold` ignoriert |

* **Fehlender Parameter in der Live-Karte = false**, für jeden Operator (auch `NotEqual`).
  Das ist das heutige Verhalten (`System.cpp:146-147`) und bleibt.
* Eine Bedingung, deren Operator nicht zum deklarierten Typ passt (z. B. `IsSet` auf einem Float),
  wertet trotzdem nach Operator aus. Der **Editor** und das Laden (Warnung, nicht Fehler) melden es;
  die Laufzeit entscheidet nicht anders als vorher.
* **Enum-Guard:** `transitionOpFromInt` (`…Graph.h:38`) wird um `NotEqual`/`IsSet` erweitert; die
  Vorlage bleibt „unbekannt → `Greater`". **Jeder neue aus JSON gelesene Enum bekommt dieselbe
  `constexpr`-Funktion neben dem Enum**, damit beide Leser (Asset-JSON und
  `SceneSerializer`-Legacypfad) sie sehen: `paramTypeFromInt` (unbekannt → `Float`),
  `interruptionFromInt` (unbekannt → `None`).
* Die bisher einzelne Bedingung (`paramName/op/threshold` direkt in der Transition) **entfällt aus
  dem Struct** — `conditions` ist die einzige Quelle.

**Trigger-Verbrauch (die Falle aus der Recherche).** Ein Trigger wird **nur dann** gelöscht, wenn
eine Transition **tatsächlich genommen** wird: dann setzt das System für jede `IsSet`-Bedingung
dieser Transition `params[name] = 0`. Nicht beim Auswerten (sonst verliert ihn eine andere
Transition, die in derselben Runde gewinnt), und nicht, wenn das Exit-Time-Tor noch zu ist (der
Trigger bleibt stehen, bis das Tor aufgeht — wie bei Unity). Ein Trigger, den keine Transition
verbraucht, bleibt gesetzt; es gibt kein Ablaufen. Die Szene speichert ihn mit den übrigen `params`.

### 3.3 Transition

```cpp
constexpr int kAnyStateId = -1;
enum class TransitionInterruption : uint8_t { None = 0, Current = 1, Next = 2 };

struct AnimationTransition
{
    int      id = 0;              // stabil, >0; 0 = unvergeben (Leser/Editor vergibt)
    int      fromId = 0;          // AnimationState::id oder kAnyStateId
    int      toId   = 0;          // AnimationState::id
    std::vector<AnimationCondition> conditions;   // UND; die Reihenfolge im Array ist die Priorität
    bool     hasExitTime = false;
    float    exitTime    = 0.9f;  // normalisiert, siehe 4.2
    float    duration    = 0.2f;  // Sekunden (keine "Fixed Duration"-Umschaltung, siehe 4.2)
    TransitionInterruption interruption = TransitionInterruption::None;
    bool     canTransitionToSelf = false;   // nur für from == Any
};
```

Zusätzlich im Graph: `int startStateId` statt `std::string startState`, und `float anyStateX/Y`
(Position des Any-State-Pseudoknotens im Canvas, wie `x/y` der States).

JSON (Transition, Item **und** Array-Eintrag identisch — `animationTransitionToJson` bleibt der eine
Serializer, `…Graph.h:107-110`):

```json
{ "id": 7, "from": 3, "to": 5,
  "conditions": [ {"param": "speed", "op": 0, "threshold": 0.1} ],
  "hasExitTime": false, "exitTime": 0.9, "duration": 0.2,
  "interruption": 0, "canTransitionToSelf": false }
```

Dokument: `"version": 2`, `"startStateId"`, `"states"`, `"transitions"` (Reihenfolge = Priorität),
`"defaultParams"`, `"paramTypes"`, `"anyState": {"x":…, "y":…}`.

**Warum diese Form und keine Alternative:**

* *Eigene Datei-/Chunk-Version mit hartem Schnitt* — verworfen. Das Format ist JSON mit
  Defaults pro Schlüssel; ein harter Schnitt würde Hand-Edits und Mischformen (siehe 6) brechen,
  ohne etwas zu gewinnen.
* *Namen zusätzlich zu den Ids mitschreiben* — verworfen: zwei Quellen derselben Information; genau
  die Umbenennungs-Falle, die D8 beseitigt.
* *Bedingung als Ausdruck (HorizonCode/Skript)* — verworfen, wie in der Recherche: zu schwer, nicht
  serialisierbar ohne Interpreter im Hot Path, und der Sync-Graph (`AnimatorHost`) deckt „komplexe
  Logik → Parameter" bereits ab. Der Zustandsautomat liest Zahlen, er rechnet nicht.

---

## 4. Laufzeit

### 4.1 Bedingungsliste, ODER, Priorität (D2, D3, D6)

```
candidates(state S) = [ alle Transitionen mit from == Any (Array-Reihenfolge) ]
                    + [ alle Transitionen mit from == S.id (Array-Reihenfolge) ]
genommen wird: die erste, bei der exitGate(t) && alle conditions wahr
```

* UND innerhalb einer Transition, ODER zwischen Transitionen — das ergibt sich ohne Zusatzlogik
  aus „erster Treffer gewinnt" (heutige Schleife, `System.cpp:252-274`).
* Eine Transition ohne Bedingungen **und** ohne Exit Time feuert **nie**. (Unity-Verhalten hier
  nicht geprüft; wir behalten die heutige Semantik „leerer Parameter = nichts". Der Editor zeigt
  eine Warnung.) Ohne Bedingungen **mit** Exit Time feuert sie, sobald das Tor offen ist.
* Eine Transition, deren `fromId`/`toId` auf keinen State zeigt, feuert nie.
* **Priorität ist ausschließlich die Array-Position** (D6). Umsortieren im Editor = Array
  umsortieren; es gibt kein Zahlenfeld, das mit der Position kollidieren könnte. Collab behält die
  Reihenfolge (`CollabDocSync.cpp:97-101`: „Order is preserved deliberately").
* **Kosten:** heute durchläuft jeder Entity-Tick alle Transitionen mit einem String-Vergleich je
  Eintrag. Mit Ids ist das ein int-Vergleich. Je Bedingung bleibt ein `params.find` (Name-Hash).
  Für die ersten Schritte reicht das; **der Umsetzungsschritt misst** (Profiler-Scope um die
  Prüfschleife, Szene mit vielen Entities) und führt erst dann einen Index „Transitionen je State"
  im Resolve-Schritt ein (`resolveConfigIfNeeded`), falls die Schleife sichtbar wird. Keine
  Vektor-Allokation je Frame: die Kandidatenliste wird **nicht** gebaut, die Schleife läuft zweimal
  über `transitions` (erst `from == Any`, dann `from == S.id`).

### 4.2 Exit Time (D4)

Bei Unity (Handbuch „Animation transitions", am 21.12. gelesen) gilt: ein Exit Time von 0,75
bedeutet „im ersten Frame, in dem 75 % der Animation gespielt sind, ist die Bedingung wahr";
„für Loops werden Exit Times kleiner 1 in jeder Runde ausgewertet", größer 1 „nur einmal"
(Beispiel 3,5 = nach dreieinhalb Runden); mit Exit Time **und** Bedingungen „prüft Unity die
Bedingungen erst nach der Exit Time". Das deckt sich mit der Recherche-Notiz. **Nicht** auf dieser
Seite (also nicht als Unity-Fakt übernommen): Prioritätsreihenfolge, Trigger-Reset, Parametertypen,
„Can Transition To Self". Diese Punkte sind hier eigene Entscheidungen.

**Normalisierte Zeit** des Quell-States: `clipTime / period()` — für einen Clip in Runden des Clips,
für einen Blend Space in Phase (`period() == 1`). Weil `clipTime` auf `[0, period)` gewrappt wird,
braucht das Tor eine **mitlaufende, nicht gewrappte Größe**:

* Neu in der Komponente, **nur Laufzeit, nicht gespeichert**: `double stateNorm` (kumulierte
  normalisierte Zeit seit Eintritt) und `double stateNormPrev` (Wert vor dem Frame). Beim
  Zustandswechsel auf 0 (der eingehende Playhead startet bei 0, `System.cpp:272`). Nach dem Laden
  einer Szene beginnt sie bei 0 — `clipTime` wird ebenfalls nicht gespeichert.
* Fortschritt je Frame: `stateNorm += step / period` (dieselbe `step`, die `clipTime` bekommt,
  `System.cpp:232`), auch für `playbackSpeed` und negative Werte.

**Tor-Regel** (Pegel *oder* Kreuzung — die Kreuzung allein verlöre das Fenster, wenn die
Bedingung erst nach dem Frame der Kreuzung wahr wird; der Pegel allein verpasst es bei großem `dt`):

```
e <= 1  (Loop):   offen, wenn  frac(stateNorm) >= e
                  oder       floor(stateNorm - e) > floor(stateNormPrev - e)   // Kreuzung in diesem Frame
e >  1:           offen, wenn  stateNorm >= e                                  // einmal, bleibt offen
Nicht-Loop:       stateNorm wird auf 1 geklemmt; offen, wenn stateNorm >= e (nur e <= 1 sinnvoll)
```

Für `e == 1` wirkt nur die Kreuzung (Rundenende). Der Editor klemmt `exitTime` auf `<= 1`, wenn der
Quell-State nicht loopt, und warnt bei `> 1` an einem Blend-Space-State (Phase hat dort wenig Sinn).

**Verworfen:** Unitys „Fixed Duration" (Dauer als Bruchteil der Quellzeit statt Sekunden). Die
Dauer ist heute Sekunden (`duration`, `System.cpp:263`), `transitionElapsed` zählt Sekunden und eine
Umschaltung bräuchte die Quell-Periode je Frame — zusätzliche Verzweigung für ein Feature, das
niemand verlangt hat. Ebenfalls nicht in diesem Thema: Unitys „Transition Offset" (Eintritt mitten im
Ziel-State).

### 4.3 Any State (D5)

* Eine Transition mit `fromId == kAnyStateId` gilt von **jedem** State aus. Im Canvas ein
  Pseudoknoten (Position `anyStateX/Y`), kein Eintrag in `states` — es gibt also nichts, was
  `findState` oder das Umbenennen berühren müsste.
* **Reihenfolge:** Any wird vor den State-eigenen Transitionen geprüft, unabhängig von der
  Array-Position; untereinander gilt die Array-Reihenfolge (Unity stellt Any ebenfalls zuerst in
  die Warteschlange).
* **Selbst-Ziel:** `toId == currentState` ist bei Any **nicht** erlaubt, außer
  `canTransitionToSelf` ist gesetzt (sonst würde eine Bedingung, die über mehrere Frames wahr
  bleibt, den Ziel-State jeden Frame neu starten). Das Feld gibt es nur für Any; eine ausdrückliche
  State→gleicher-State-Transition ist weiterhin erlaubt und startet den State neu (heutiges
  Verhalten).

### 4.4 Unterbrechung (D7)

Die Einstellung steht auf der **laufenden** Transition (wie Unitys „Interruption Source" auf der
Transition, die gerade überblendet). Neu in der Komponente (Laufzeit): `int activeTransition`
(Index, −1 = keiner).

| Wert | Während des Crossfades A → B werden zusätzlich geprüft |
|---|---|
| `None` (Standard) | nichts — **das ist das heutige Verhalten** (`!sm.inTransition`) |
| `Current` | Any, dann die Transitionen aus A |
| `Next` | Any, dann die Transitionen aus B |

Verworfen: Unitys `CurrentThenNext`/`NextThenCurrent` und „Ordered Interruption" — mehr Zustände
für wenig Nutzen; jede dieser Varianten lässt sich später als weitere Enum-Werte ergänzen (der
Guard `interruptionFromInt` fängt Dateien aus der Zukunft). Eine laufende Transition unterbricht
sich **nicht selbst**, außer sie ist eine Any-Transition mit `canTransitionToSelf`.

**Ausgangspose (die Falle aus der Recherche).** Die Pose mitten im Crossfade ist ein Mix aus zwei
Playheads. Drei Wege wurden gewogen:

| Weg | Urteil |
|---|---|
| Den dominanten Playhead zum neuen „Ausgang" machen (`clipTime = transitionPlayhead` bei α ≥ 0,5) | **verworfen:** Pose springt (der Mix wird durch einen der beiden Clips ersetzt) |
| Beide Playheads weiterlaufen lassen, neuer Fade aus dem *ganzen* alten Crossfade (drei Clips, α gefroren) | **verworfen:** drei Auswertungen je Frame, und eine zweite Unterbrechung braucht vier — unbeschränkt |
| **Schnappschuss der zuletzt berechneten Pose, als eingefrorener Ausgang** | **gewählt** |

Ablauf: Die Prüfschleife entscheidet in Frame N „unterbrechen mit Transition T". Frame N wird wie
gewohnt zu Ende berechnet (alte Überblendung). **Danach** wird das Ergebnis (`blended`, vor Layern
und FK) in einen Puffer der Komponente kopiert (`std::vector<JointTRS> frozenPose`, behält seine
Kapazität, wird nur bei der ersten Unterbrechung des Entities angelegt). Ab Frame N+1 läuft T mit
`outgoingFrozen = true`: ausgehende Seite = `frozenPose`, eingehende Seite = T.toId wie gehabt
(`transitionPlayhead = 0`, `transitionNotifiesPrimed = false`, `transitionElapsed = 0`). Das
Ergebnis ist **nahtlos** (Frame N+1 beginnt bei α ≈ dt/duration vom letzten gezeigten Pose-Wert
weg) und eine weitere Unterbrechung ist wieder nur ein Schnappschuss — konstante Kosten, keine
Tiefe. Eine Frame Verzögerung zwischen Entscheidung und Beginn des neuen Fades ist akzeptiert.

* **`currentStateName` nach der Unterbrechung** = der Quell-State der genommenen Transition
  (`Current`: A, `Next`: B); der Abschluss setzt wie bisher `currentStateName = transitionTarget`.
* **Exit Time während/nach einer Unterbrechung:** Der ausgehende Playhead fehlt (eingefroren).
  Kandidaten mit `hasExitTime` bleiben bis zum Abschluss des Fades **gesperrt**; reine
  Bedingungs-Transitionen feuern normal. Für Kandidaten aus dem Ziel B (`Next`, ohne vorherige
  Unterbrechung) gilt die normalisierte Zeit des **eingehenden** Playheads
  (`transitionNorm = transitionPlayhead / inPeriod`, mitlaufend wie `stateNorm`, Laufzeit).
* **Notifies:** Der alte Playhead A feuert nach der Unterbrechung nichts mehr (so, als hätte man
  den State mitten im Clip verlassen). Ein Playhead B, der vor Erreichen der Notify-Dominanz
  (`kNotifyDominanceAlpha`, `AnimationNotify.h:86`) unterbrochen wird, hat seine Notifies nur
  lautlos durchlaufen und feuert sie **nie** — dieselbe Regel wie heute für „kurz angespielt, nie
  dominant". Der neue Ziel-Playhead wird frisch geprimed (Frame-0-Notify feuert).
* **Root Motion:** Der Frame N hat sein gemischtes Delta schon angewandt. Ab N+1 ist die
  ausgehende Seite der Schnappschuss, also **kein** Clip: ihr Delta ist das neutrale
  (`RootMotionDelta{}`) und geht mit dem Fade-Alpha durch `blendRootMotion`
  (`RootMotion.h:115`). Die Figur wird also über die Dauer des Fades von „Geschwindigkeit der
  alten Pose" auf null und dann auf die des Ziels gemischt; es gibt keinen Sprung. Ob
  `blendRootMotion` mit einem leeren Delta auf einer Seite die Identität liefert, **ist beim
  Umsetzen zu prüfen** (Test, `tests/test_root_motion.cpp`).
* **Pose-Schlüssel** (`poseMayBeKept`, SCN-102): gilt nur außerhalb eines Crossfades
  (`System.cpp:310`) und ändert sich nicht.

---

## 5. Endpunkte per Id, Umbenennen, Collab (D8, D9, D11)

* `fromId`/`toId`/`startStateId` sind `AnimationState::id`. Beim **Laden** vergibt der Leser
  fehlende State-Ids deterministisch (`id == 0` → fortlaufend ab `max(id)+1`, in Array-Reihenfolge),
  damit das Auflösen alter Namen möglich ist; die Szene-Migration tut dasselbe schon heute
  (`SceneSerializer.cpp:2509-2521`, dort mit Grid-Layout).
* **Das Umbenennen eines States ändert keine Transition mehr.** Der Fix-up im Panel
  (`AnimatorStateMachineEditorPanel.cpp:547-552`) und im MCP-Tool (`McpToolsAnimator.cpp:584-587`)
  entfällt, und die „KNOWN WART"-Notiz im Header (`…Graph.h:63-69`) wird mit dem Umsetzungsschritt
  gelöscht. Löschen eines States entfernt weiter alle Transitionen mit seiner Id
  (`Panel:508`, `McpToolsAnimator.cpp:644-647`).
* **Transition-Id** (D9): `id > 0`, eindeutig im Graph, vergeben vom Editor (`max+1`) bzw. vom
  Leser, wenn `0` oder doppelt (Array-Reihenfolge → deterministisch, also bekommen zwei
  Collab-Teilnehmer, die dieselbe alte Datei öffnen, **dieselben** Ids).
* **Collab-Schlüssel:** `transitionKey(from, to, param)` (`CollabDocSync.cpp:84-91`, Deklaration
  `CollabDocSync.h:77`) entfällt; `enumerate`/`upsert`/`remove` (`:758`, `:780`, `:803`) benutzen
  `t.id` wie bei den States `s.id` (`:754`). Folge: zwei Transitionen mit gleichem from/to/param
  kollidieren nicht mehr, ein Umbenennen oder Umhängen eines Endpunkts ist ein `upsert` auf
  derselben Id statt „löschen + neu anlegen". Das Item-JSON enthält `id`, `from`, `to` — ein Peer
  braucht keine State-Liste, um es zu lesen. `tests/test_collab_docsync.cpp` (2 Treffer) und
  `tests/test_mcp_tools_animator.cpp` (1 Treffer) ziehen mit.
* **MCP:** `animator_transition_set/remove` adressieren heute ein **Tripel** (`McpToolsAnimator.cpp:21-30`,
  `:292-296`), weil die Transition keine Id hatte. Neu: die Transition-Id; das Tripel-Argument fällt
  weg (altes Verhalten darf brechen, der MCP-Rework gilt als „sauber vor kompatibel"). MCP/Editor
  zeigen weiter **Namen** an, lösen sie aber beim Setzen gegen die State-Liste auf. Der Text zu
  `evalTransition` in `McpToolsAnimator.cpp:32-35` und `McpToolHooks.h:922-944` wird mit angepasst.
* **Laufzeit-Zustand bleibt Name (D11).** `currentStateName` und `transitionTarget` werden von der
  Szene gespeichert (`SceneSerializer.cpp:1194`, `:2484`), von der Skript-API gelesen
  (`EngineApi.cpp:1054`) und in ~25 Teststellen geprüft. Ids hätten hier keinen semantischen
  Gewinn: das System findet den State einmal je Frame (`findState`, `System.cpp:189`) und liest
  `curState->id` für den Vergleich. Der Preis: wird der State im laufenden Entity-Zustand umbenannt,
  steht der Entity in einem unbekannten State (das System loggt das schon:
  `System.cpp:192-198`) — heutiges Verhalten, nur noch seltener, weil der Editor beim Umbenennen
  nicht mehr die Transitionen anfasst. **Vorschlag, nicht entschieden:** #377 (Pfade
  `Layer/Sub/State`) braucht ohnehin einen State-Bezeichner im Laufzeitzustand — dort Ids oder
  Pfade einführen, nicht hier.

---

## 6. Migration (D10)

**Regel:** *Lesen beide Formen, Schreiben nur die neue.* Erkannt wird **je Transition**, nicht je
Datei und nicht über `version`, weil Hand-Edits und Mischzustände möglich sind
(und kein Leser `version` kennt).

| Alter Eintrag | wird beim Lesen zu |
|---|---|
| `fromState`/`toState` (Namen), kein `from`/`to` | `fromId`/`toId` per Namenssuche in `states` (erster Treffer, wie `findState`) |
| `paramName` nicht leer, kein `conditions` | `conditions = [ {paramName, op, threshold} ]` |
| `paramName` leer oder fehlt, kein `conditions` | `conditions = []` (feuert nie — wie vorher) |
| kein `id` / doppelte `id` | fortlaufend vergeben, Array-Reihenfolge |
| kein `hasExitTime`/`interruption`/`canTransitionToSelf` | `false` / `None` / `false` |
| `startState` (Name), kein `startStateId` | Id des States mit diesem Namen; leer/unbekannt → erster State |
| kein `paramTypes` | alle Parameter `Float` |

* **Nicht auflösbare Namen** (Transition nennt einen State, den es nicht gibt) — im Panel heute als
  „dangling" übersprungen (`Panel:484-486`) und zur Laufzeit tot. **Entscheidung:** die Transition
  wird beim Lesen **verworfen**, mit einer Warnung (`HE_LOG`) samt Asset-Namen und den beiden
  Namen. Sie in `fromId = 0` zu retten würde Müll in der neuen Datei festschreiben, und es gibt
  nichts, was sie wieder herstellen könnte. Das ist der einzige Informationsverlust der Migration
  und betrifft ausschließlich Transitionen, die nie feuern konnten. Doppelte State-Namen:
  erster Treffer (wie `findState`), ebenfalls mit Warnung.
* **Eine Funktion für alle Altleser.** Der Name→Id-Weg lebt **einmal** im Header, neben dem Enum:
  `animationTransitionFromJson(json, std::span<const AnimationState> states, out)` — liest beide
  Formen, löst Namen gegen `states` auf. Aufrufer: `animatorStateMachineFromJson` (erst alle States
  lesen und mit Ids versehen, dann die Transitionen), der Legacy-Inline-Pfad in `SceneSerializer`
  (`:2524-2539`, dort bisher ein eigener Parser — der Ort, an dem schon einmal der Enum-Guard fehlte,
  siehe Kommentar `…Graph.h:27-37`) und Collab (`upsert` übergibt `m_g.states`). Der Legacy-Pfad
  stagt weiterhin `AnimationTransition`-Vektoren in `LegacyConfig`; nur dass sie jetzt Ids tragen.
* **Schreiben:** nur die neue Form, `"version": 2`. Ein alter Editor, der ein neues Asset öffnet,
  liest leere Namen und zeigt eine tote Maschine. Eine Rückwärts-Kompatibilität wird **nicht**
  versprochen (Aufträge „sauber vor kompatibel"); ein Projekt, das beide Editorstände mischt, muss
  vor dem Speichern aktualisieren.
* **Collab während der Migration:** Jeder Teilnehmer migriert beim Laden **lokal und
  deterministisch** (gleiche Ids aus gleicher Datei). `seed()` nimmt den migrierten Stand als
  Basis, es entsteht kein künstliches Diff. Teilnehmer mit altem Stand und neuem Stand in einer
  Sitzung sind nicht vorgesehen (das Item-JSON ist nicht abwärts lesbar, `animationTransitionFromJson`
  im neuen Stand liest aber das alte Item, wenn der Absender die States mitschickt — die Collab-Ebene
  kennt die Graph-Namen).
* **Tests, die mit umziehen** (alle erwarten heute Namen): `test_animator_state_machine_graph.cpp`
  (Round-Trip `:28-65`, alte Form `:149-178`, Op-Guard `:183-210` — alle drei bleiben **als
  Migrationstests** erhalten und prüfen jetzt die Id-Auflösung), `test_collab_docsync.cpp`,
  `test_mcp_tools_animator.cpp`, `test_scene_serializer.cpp` (`:310-410` Legacy, `:2136`),
  `test_animation_notify.cpp:457` und `test_root_motion.cpp:624` (bauen Transitionen per
  `fromState = "Idle"`, bekommen einen kleinen Helfer), `test_animationsystem.cpp`,
  `test_animator_host.cpp`, `test_blend_space.cpp`.

---

## 7. Betroffene Stellen (Liste für die Umsetzung)

| Datei | Änderung |
|---|---|
| `AnimatorStateMachineGraph.h/.cpp` | Structs/Enums aus 3, Guards, Leser/Schreiber, Migration, `startStateId`, `paramTypes` |
| `AnimationStateMachineSystem.cpp:137-155, 249-275, 285-431` | Bedingungsliste, Exit-Tor, Any, Unterbrechung, Trigger-Verbrauch; `resolveConfigIfNeeded` (`:129-134`) löst `startStateId` → Name |
| `AnimatorStateMachineComponent.h` | `stateNorm`, `stateNormPrev`, `transitionNorm`, `activeTransition`, `outgoingFrozen`, `frozenPose` (alles Laufzeit, nicht in der Szene) |
| `SceneSerializer.cpp:2488-2545` | Legacy-Pfad ruft die gemeinsame Funktion; `params` bleibt unverändert |
| `AnimatorStateMachineEditorPanel.cpp` | Ids statt Namen, Bedingungsliste, Exit-Time-Zeile, Any-Knoten, Reihenfolge, Warnungen; Rename-Fix-up entfällt; `EditorHelp.cpp`-Einträge und `editor_help_audit.py --check` |
| `CollabDocSync.cpp/.h` | `transitionKey` entfällt, Schlüssel = `t.id` |
| `McpToolsAnimator.cpp`, `McpToolHooks.h` | Adressierung per Transition-Id, Beschreibungstexte zu `evalTransition` |
| `EngineApi.cpp:7743` | typisierte Schreiber (`setBool/setInt/setTrigger/resetTrigger`), je Zeile die drei (vier) Stellen laut `engine-api-row-three-places` |
| `EditorApplication.cpp:3172` | liest `currentStateName` → unverändert |

Nicht betroffen: `PoseFinalize.cpp:484` (liest `params`), `AnimatorHost.cpp:127` (schreibt `params`).

---

## 8. Schnitt der Folgeschritte

1. **Format + Migration** (`Graph.h/.cpp`, Tests): Structs, Guards, Leser/Schreiber, Altformtests.
   Die Laufzeit kompiliert mit einem Übergangs-Adapter nicht — der Schritt zieht die Systemstellen
   mit, die nur Feldnamen betreffen (Ids statt Namen, `conditions[0]`).
2. **Laufzeit:** Bedingungsliste, Trigger-Verbrauch, Exit-Tor, Any, Priorität (4.1-4.3), mit Profiler-
   Scope und Messung. Tests: ODER/UND, Trigger bei zwei Treffern, Exit Time mit Wrap und großem `dt`.
3. **Unterbrechung** (4.4): Schnappschuss, Notifies, Root Motion; Tests gegen `test_root_motion.cpp`
   und `test_animation_notify.cpp`.
4. **Editor + Collab + MCP + Skript-API:** Panel, `CollabDocSync`, `McpToolsAnimator`, typisierte
   Schreiber, Hilfe-Texte.

Schritt 1 und 2 sind für #377/#378 die Abhängigkeit; Schritt 3 lässt sich getrennt landen.

## 9. Risiken und offene Punkte

* **Exit-Time-Pegel:** Das Tor ist „offen ab `e` bis Rundenende". Ob Unity das genauso hält, steht
  nicht auf der gelesenen Seite; die Entscheidung ist hier eigenständig begründet (verpasst weder
  ein spät wahr werdendes Bedingungsfenster noch ein Fenster bei großem `dt`).
* **Eine Frame Verzögerung** der Unterbrechung (4.4) ist ein bewusster Preis; ein Test sollte sie
  festschreiben.
* **`blendRootMotion` mit leerer Seite** — zu prüfen (4.4).
* **Wirkung auf #377:** Sub-State-Machines brauchen Transitionen *zwischen* Ebenen; `fromId/toId`
  müssten dann Pfade tragen. Das Format bleibt für den Fall offen, weil `from`/`to` ein JSON-Integer
  sind und eine Erweiterung (`"fromPath"`) additiv wäre. Nicht hier entschieden.
* **IF-2 (Skinning-Übergabe)** gehört #375 Schritt 1 *der Hive-Vereinbarung* und wird **nicht** in
  diesem Dokument festgelegt.

---

## Handoff

- **Topic / step:** #375 Animation: State-Machine-Übergänge vollwertig, Schritt 1 (Design-Doc)
- **Branch / commit:** `claude/animation-state-machine-berg-nge-vollwertig` @ siehe `git log -1` (pushed: siehe Hive-Ergebnis)
- **Done:** Design für typisierte Parameter, Bedingungslisten, Exit Time, Any State, Priorität,
  Unterbrechung und die Migration Name→Id mit Collab-Schlüssel. Nur dieses Dokument.
- **Files touched:** `docs/animation-transitions-plan-2026-12-21.md` (neu). Kein Code.
- **Verified:** Referenzen in §1/§5/§7 gegen den Stand `3eea4d6da` gelesen (Zeilen wie angegeben);
  Unity-Handbuchseite „Animation transitions" gelesen (Exit Time `<1`/`>1`, Bedingungen erst nach
  Exit Time, Unterbrechungsquellen, Any zuerst in der Warteschlange). Kein Build, kein Test (reiner Doc-Schritt).
- **Not verified:** Unity-Parametertypen und Trigger-Reset (Seite „Animation Parameters" nicht
  gelesen); „Can Transition To Self" und Prioritätsreihenfolge (nicht auf der Seite); ob
  `blendRootMotion` mit leerem Delta die Identität liefert; Laufzeitkosten der Prüfschleife
  (nicht gemessen); `GraphEditor`-Verhalten bei einem Any-Pseudoknoten.
- **Decisions taken:** D1-D11 oben (Typ als Metadatum, Operator codiert Semantik; ids für
  Endpunkte und Transitionen; Collab-Schlüssel = Transition-Id; Schreiben nur neu, Lesen beides je
  Schlüssel; Unterbrechung per eingefrorenem Schnappschuss; Laufzeit-Namen bleiben).
- **Decisions suggested, not taken:** Ids/Pfade im Laufzeitzustand erst mit #377; Unitys
  `CurrentThenNext`/Ordered Interruption und Transition Offset nicht umsetzen, bis jemand sie braucht.
- **Pending:** Schritte 1-4 aus §8.
- **Traps:** `version` wird nirgends gelesen; Transition-Ids müssen deterministisch vergeben werden
  (sonst divergieren Collab-Peers); `SceneSerializer` hat einen **eigenen** Legacy-Parser — nicht
  vergessen; MCP-Tripeladressierung (`McpToolsAnimator.cpp:292`) entfällt; `EditorHelp.cpp`
  nicht ganz lesen (siehe CLAUDE.md).
- **Next steps:** 1. `AnimatorStateMachineGraph.h/.cpp` nach §3 umbauen + `animationTransitionFromJson(json, states, out)`.
  2. Altformtests in `test_animator_state_machine_graph.cpp` auf Id-Auflösung umstellen.
  3. `SceneSerializer`-Legacypfad auf die gemeinsame Funktion.
