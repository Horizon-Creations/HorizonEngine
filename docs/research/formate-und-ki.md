# Recherche: Formate (#373) und Spiel-KI (#365, #367, #371)

Stand 2026-12-10, gelesen auf `release/0.9.0` @ 6b994cbe. Nur Doku, kein Produktivcode.
Plan-Kontext: Hive-Release 1.0.0, `plans/ki-lokalisierung-1.0.md` im Projektordner.
Markierung **[unsicher]** = nicht an Primärquelle oder im Code bestätigt.

## Kurzfassung

| Thema | Entscheidung | Aufwand (Arbeitstage) |
|---|---|---|
| #373 Formate (Zahl, Datum, Währung, Plural) | Eigene kleine Tabellen, per Generator aus CLDR-JSON erzeugt. Kein ICU4C, kein ICU4X. | 8 bis 9 (nur Step "Formate") |
| #365 Behavior Trees + Blackboard | Eigene Runtime nach Unreal-Vorbild (event-getrieben, Decorators mit Abort-Modi, Services). BehaviorTree.CPP nur als Ideengeber. | 14 bis 16 (alle 5 Steps) |
| #367 Perception | Eigenes zentrales `PerceptionSystem` nach Unreal AIPerception, Wahrnehmungsgrad aus Splinter Cell Blacklist. | 9 bis 11 (alle 4 Steps) |
| #371 Umgebungsabfragen (EQS) | Eigenes System nach Unreal EQS / CryEngine TPS: Generator, Filter vor Score, gewichtete Summe, zeitgeteilt. | 15 bis 18 (alle 4 Steps), Step 1 allein 5 bis 6 |

Alle vier: einfachster Weg ist eigener, schmaler Code auf vorhandenen Bausteinen (entt, `.hasset`,
`GraphCommon`, `Engine/Physics/Query.h`, `EventBus`, `DebugDraw`). Keine neue Laufzeit-Abhängigkeit.

---

## 1. #373 Zahlen-, Datums-, Währungs- und Pluralformate

### Code heute
* Nichts zu Lokalisierung. Prozess-Locale wird bewusst gemieden: `src/HE_Scene/src/EngineApi.cpp:6103`
  (`toUpperCp`, eigene Tabelle statt `std::toupper`, Kommentar "Upgrade to a generated table from
  UnicodeData.txt"). Genau dieses Muster (generierte Tabelle) passt auch für Formate.
* Externe Abhängigkeiten kommen per `FetchContent` (`CMakeLists.txt:87ff`), keine davon ist ICU.

### Alternativen
| | ICU4C | ICU4X (Rust, C++-Header) | Eigene Tabellen aus CLDR |
|---|---|---|---|
| Umfang | alles (Kalender, Zeitzonen, MessageFormat, Kollation) | fast alles, modernes API | nur was Spiele brauchen |
| Größe | Daten ~29 MB voll, gefiltert z. B. 8,6 MB (Swift-Foundation-Beispiel) | laut Unicode 50 bis 90 % kleiner als ICU4C | wenige KB pro Sprache |
| Build | C/C++, aber eigenes Build-System + Data-Build-Tool, 5 Plattformen + Web | **Rust-Toolchain** im Build nötig (statische `icu_capi`-Lib) | ein Generator in `HE_Tools` |
| Determinismus | ja, Daten mitgeliefert | ja | ja |
| Lizenz | Unicode-3.0 | Unicode-3.0 | CLDR-Daten Unicode-3.0 (Hinweis in Third-Party-Lizenzen) |

Vorbilder: Unreal nutzt ICU für FText-Formatierung (Zahlen, Prozent, Währung, Datum, Zeitzonen), hat aber
zusätzlich `LegacyText.cpp` als Weg ohne ICU. Unity nutzt .NET `CultureInfo`; die Localization-Package-
"Smart Strings" haben einen Plural-Formatter mit CLDR-Kategorien (zero/one/two/few/many/other).

### Entscheidung
Eigene Tabellen, generiert aus `cldr-json` (Paket `cldr-core` plurals/ordinals, `cldr-numbers-full`,
`cldr-dates-full`), nur für die im Projekt gewählten Sprachen:
1. **Plural**: CLDR-Regeln (cardinal + ordinal) zu C++-Funktionen kompiliert (Generator `cldr_gen`), Eingabe
   die CLDR-Operanden n, i, v, f. Wird auch von #368 (String-Tabellen) gebraucht, daher dort zuerst.
2. **Zahlen**: Dezimal-/Gruppentrenner, Gruppierungsmuster (inkl. indisch `#,##,##0`), Minus, Prozent.
3. **Währung**: Symbol, Position, Nachkommastellen je ISO-4217-Code. Kein Wechselkurs.
4. **Datum/Zeit**: nur gregorianisch; Muster short/medium/long, Monats-/Wochentagsnamen, 12/24 h.
   Lokale Zeit kommt vom OS (`std::chrono`), keine eigene Zeitzonen-Datenbank.
5. Daten pro Kultur als kleines `.hasset`, so kommt das Packaging (#373 Step 4) ohne Sonderfall aus.

Nachrichtensyntax (gehört ins Design von #368, hier nur Empfehlung): Teilmenge von ICU MessageFormat
(`{count, plural, one {# Münze} other {# Münzen}}`, `{name}`, `{n, number}`, `{d, date, short}`),
weil Übersetzungsdienste (Crowdin, Lokalise, XLIFF-Tools) sie kennen.

Ausbaupfad, falls ein Spiel mehr braucht (Nicht-Gregorianische Kalender, Zeitzonen, Kollation): ICU4X hinter
einer CMake-Option, ohne API-Bruch.

### Aufwand (Step 2071 "Zahlen-, Datums- und Währungsformate")
Generator + Plural-Runtime 2 · Zahlen/Währung 2 · Datum/Zeit 2 · Script-API (4 Sprachen) 1 · Tests 1 bis 1,5
→ **8 bis 9 Tage**. Plural-Teil (2 Tage) sinnvoll schon in #368 Step 2.

### Risiken
* Native Ziffern (Arabisch, Persisch, Devanagari): CLDR `defaultNumberingSystem` je Locale beachten;
  welche Locales standardmäßig nicht-lateinische Ziffern nutzen, **[unsicher]**, beim Generieren prüfen.
* Kompakte Zahlen ("1,2 Mio."), relative Zeiten ("vor 3 Minuten"): bewusst nicht im ersten Schritt.
* CLDR-Updates: Generator neu laufen lassen, Ergebnis in Tests einfrieren (Golden-Strings je Sprache).
* RTL-Darstellung der formatierten Zahl hängt an #369 (Shaping/Bidi), nicht an diesem Topic.

---

## 2. #365 Behavior Trees + Blackboard

### Code heute
Kein BT, kein Blackboard (grep in `src`/`tests`: nur Erwähnung in `EditorGuides.cpp`). Vorhanden:
`NavigationSystem::moveTo/remainingDistance` (`src/HE_Scene/include/HorizonScene/NavigationSystem.h:56,63`),
`GraphCommon/GraphModel.h` + `HE_Editor/GraphEditor.*` (für den Editor in #370), `EventBus`, Animator-SM.

### Vorbilder
* **Unreal BT**: Blackboard-Asset, Decorators als Bedingungen mit *Observer Aborts* Self / Lower Priority /
  Both, Services mit Intervall, event-getrieben (Bedingungen registrieren sich auf Blackboard-Änderung statt
  den Baum jeden Tick abzulaufen). Bekannte Stolperstelle: Abort-Semantik verwirrt Nutzer (viele Forenfragen).
* **Unity Behavior** (`com.unity.behavior` 1.0, ab Unity 6): Behavior Graph + Blackboard pro Graph, geteilte
  Blackboard-Assets, Variablen "exposed" im Inspector, ebenfalls Observer-Abort-Knoten.
* **BehaviorTree.CPP** v4 (MIT, C++17): XML-Bäume, typisierte Ports auf Blackboard-Schlüssel,
  ReactiveSequence/ReactiveFallback statt Aborts, tick-getrieben. Editor Groot2 ist nicht frei
  **[unsicher: genaue Lizenz Groot2]**.
* **LimboAI** (Godot 4, MIT): BT + State Machine kombiniert, Editor und visueller Debugger, Tasks in Script.

### Entscheidung
Eigene Runtime nach Unreal-Modell, nicht BehaviorTree.CPP einbinden. Gründe: BT.CPP bringt eigenes
XML-Format, eigenen Blackboard-Typ und eigene Tick-Logik mit; für `.hasset`, entt, HorizonCode-Pin-Typen und
GraphEditor müsste man es komplett umhüllen. Der Kern ist klein (geschätzt 1,5 bis 2 k Zeilen).
Designpunkte für das Design-Doc (Step 2036):
* Baum-Asset unveränderlich und geteilt; pro Entity nur ein flaches Array Knotenzustand ("node memory").
* Blackboard-Schlüssel typisiert mit den HorizonCode-Pin-Typen; Observer auf Wertänderung treiben Aborts.
* Composites Selector, Sequence, **Simple Parallel** (Haupttask + Hintergrundzweig, wie Unreal) statt
  vollem Parallel: einfacher, deckt Patrouille-plus-Umschauen ab.
* Decorators mit Abort-Modi self/lower/both; Services mit Intervall und Zufallsabweichung.
* Task-Schnittstelle `onStart/onTick/onAbort → Running/Success/Failure`, für C++, Lua, Python, HorizonCode
  gleich (latente Tasks geben `Running` zurück, kein Coroutinen-Zwang).
* `BehaviorTreeSystem` im `HorizonWorld`-Update, nur Play-Mode, Agenten über Frames verteilt bei Bedarf.

### Aufwand
Design-Doc 1 · Blackboard 2 bis 3 · Runtime-Kern 4 bis 5 · eingebaute Tasks 2 bis 3 · Script-API 4 Sprachen
3 bis 4 → **14 bis 16 Tage** (Editor #370 nicht enthalten).

### Risiken
* Abort-Semantik korrekt und verständlich (Tests je Modus, Editor-Hilfe).
* Latente Script-Tasks in vier Sprachen einheitlich, besonders HorizonCode-VM.
* Speichern/Laden eines laufenden Baums (Savegames) ist nicht geplant; Entscheidung im Design-Doc festhalten.

---

## 3. #367 Perception (Sicht, Gehör, Schaden)

### Code heute
`Engine/Physics/Query.h`: `raycast`, `raycastAll`, `overlapSphere/Box/Capsule`, `sphereCast` mit Layer-Maske
(Zeilen 38 bis 62). `EventBus` für Geräusch-Events. `DebugDraw` für Kegel. **Kein Schadenssystem** im Code
(kein `DamageEvent`, keine `HealthComponent`): Schadens-Stimulus braucht eine kleine Script-API
`reportDamage` statt einer Anbindung.

### Vorbilder
* **Unreal AIPerception**: Komponente mit Sense-Configs (Sight, Hearing, Damage, Team, Touch),
  Stimulus-Source-Komponente, Team-Zugehörigkeit (freundlich/neutral/feindlich), Max Age (Vergessen),
  Dominant Sense für die Position.
* **Splinter Cell Blacklist** (Martin Walsh, Game AI Pro 2 Kap. 28, GDC 2014): Wahrnehmung visuell, akustisch,
  Umgebung, sozial; Kriterien Fairness, Konsistenz, Feedback; mehrere Prüfpunkte am Körper, graduelle
  Entdeckung statt Sofort-Sicht.
* **Thief: The Dark Project** (Tom Leonard, "Building an AI Sensory System", GDC/Gamasutra 2003):
  Wahrnehmungsstufen, Licht und Geräusch als Eingänge.
* Unity hat keine eingebaute Perception (nur Assets/eigene Lösungen) **[unsicher, nicht vollständig geprüft]**.

### Entscheidung
* `AIPerceptionComponent` (Sinne, Reichweiten, Winkel, Team) und `StimulusSourceComponent`, ausgewertet von
  **einem** zentralen `PerceptionSystem` (nicht pro Komponente), damit ein Frame-Budget greift.
* Sicht: Vorauswahl über Distanz zu registrierten Stimulus-Quellen (bei vielen Quellen ein einfaches Raster),
  dann Kegel- und Peripherie-Test, dann LOS per `raycast` auf 1 bis 3 Punkte (Kopf, Torso). Raycasts über
  Frames verteilt, feste Höchstzahl pro Frame.
* Wahrnehmungsgrad 0..1 pro Ziel, steigt nach Distanz/Winkel, fällt mit der Zeit; ab Schwelle "gesehen".
  Licht als Faktor erst später (Lichtabfrage am Ort fehlt).
* Gehör: `ReportNoise(pos, lautstärke, reichweite, quelle)` über `EventBus`, ohne Verdeckung im ersten Schritt.
* Gedächtnis: letzte bekannte Position, Alter, Vergessen nach Max Age. Ergebnisse in Blackboard-Schlüssel.
* Zuerst auf dem Hauptthread mit Budget; JobSystem erst, wenn Messung es verlangt (Thread-Sicherheit der
  Query-Wrapper **[unsicher]**, Jolt-Queries selbst sind lesend parallel nutzbar).

### Aufwand
Komponenten + Teams + Serialisierung 2 · Sicht 3 · Gehör/Schaden/Berührung + API 2 bis 3 ·
Blackboard/BT + Debug-Draw 2 bis 3 → **9 bis 11 Tage**.

### Risiken
* Kosten bei vielen NPCs (Raycasts): Budget und Messung im Performance-Test (Projektregel).
* Abhängigkeit von #365 für Step 4 (Blackboard-Decorator).
* Fehlendes Schadens-/Lichtsystem begrenzt "Schaden" und "Licht" auf Script-Meldungen.

---

## 4. #371 Umgebungsabfragen (EQS) und Beispiel-NPC

### Code heute
`NavigationSystem` bietet nur `bake/update/moveTo/remainingDistance` (`NavigationSystem.h:23-63`). Es fehlen
für Abfragen: Punkt aufs NavMesh projizieren, Pfadlänge zu einem Punkt, zufällige erreichbare Punkte.
**Abhängigkeit zu #366 (Navigation ausbauen)**, sonst hier 1 bis 2 Tage zusätzlich.

### Vorbilder
* **Unreal EQS**: Generator erzeugt Items (Punkte/Akteure) relativ zu Contexts; Tests filtern oder bewerten,
  Filtertests laufen vor Bewertungstests unabhängig von der Reihenfolge; Ergebnis bestes Item, aus BT
  aufgerufen. Eigene Tests nur in C++.
* **CryEngine Tactical Point System** / Matthew Jack, "Tactical Position Selection: An Architecture and
  Query Language" (Game AI Pro, auch in Game AI Pro 360 Tactics and Strategy, Kap. 1): Abfrage als kleine
  Sprache, billige Bedingungen zuerst, teure (Raycast, Pfad) zuletzt mit Abbruch.
* Utility-AI-Scoring (Dave Mark, Infinite Axis) als Bewertungsmodell möglich, hier nicht nötig.

### Entscheidung
* Abfrage-Asset = Liste: ein Generator (Raster, Ring, NavMesh-Punkte, Akteure einer Gruppe) + geordnete Tests
  (Distanz, Sicht/LOS, Pfadlänge, Blickrichtung, Punktprodukt), je Test Filter und/oder Score mit Gewicht und
  Kurve. Score normalisiert, gewichtete Summe; Modus bester / Top-N zufällig.
* Ausführung zeitgeteilt auf dem Hauptthread mit Budget pro Frame; Filter zuerst, teure Tests zuletzt nur für
  die verbleibenden Kandidaten. JobSystem später, wie bei Perception.
* Editor (Step 2055) als **Eigenschaftsliste**, nicht als Graph: die Struktur ist linear, das ist der
  einfachste Weg. Viewport färbt Punkte nach Score (DebugDraw).
* BT-Task "Besten Ort finden" schreibt Position ins Blackboard.

### Aufwand
Generatoren/Tests/Bewertung 5 bis 6 (+1 bis 2 ohne #366-Queries) · Editor + Visualisierung 3 bis 4 ·
KI-Debugger-Overlay 3 · Beispiel-NPC + Doku + Tutorial 4 bis 5 → **15 bis 18 Tage**.

### Risiken
* Reihenfolge: braucht #365, #367 und NavMesh-Queries aus #366 (Welle W3 ist richtig).
* Pfadlängen-Test ist teuer; nur auf Top-Kandidaten anwenden.

---

## Quellen
* ICU Data Build Tool: https://unicode-org.github.io/icu/userguide/icu_data/buildtool
* Swift-Foundation, gefilterte ICU-Daten 29,3 → 8,6 MB: https://forums.swift.org/t/proposal-use-filtered-icu-data-as-the-default-in-swift-foundation-icu/81581
* ICU4X 2.0 Release: https://blog.unicode.org/2025/05/icu4x-20-released.html · C++-Doku: https://icu4x.unicode.org/2_0/cppdoc/
* CLDR 45 Downloads/Lizenz (Unicode-3.0): https://sites.google.com/unicode.org/cldr/index/downloads/cldr-45
* Unreal Lokalisierung (ICU): https://dev.epicgames.com/documentation/en-us/unreal-engine/localization-overview-for-unreal-engine
* Unreal FTextChronoFormatter (Legacy/ICU): https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Core/FTextChronoFormatter
* Unity Plural Formatter: https://docs.unity3d.com/Packages/com.unity.localization@1.5/manual/Smart/Plural-Formatter.html
* Unity Behavior Blackboard: https://docs.unity3d.com/Packages/com.unity.behavior@1.0/manual/blackboard-variables.html · Observer Abort: https://docs.unity3d.com/Packages/com.unity.behavior@1.0/manual/observer-abort.html
* Unreal BT Observer Aborts (Forum, nicht offiziell): https://forums.unrealengine.com/t/behavior-tree-tutorial/105/13
* BehaviorTree.CPP (MIT, 4.11): https://index.ros.org/p/behaviortree_cpp · https://www.behaviortree.dev
* LimboAI (MIT): https://github.com/limbonaut/limboai
* Unreal AI Perception: https://dev.epicgames.com/documentation/en-us/unreal-engine/ai-perception-in-unreal-engine
* Splinter Cell Blacklist Perception, Game AI Pro 2 Kap. 28: https://www.oreilly.com/library/view/game-ai-pro/9781482254792/K23980_C028.xhtml · GDC: https://www.gdcvault.com/play/1020436/Modeling-AI-Perception-and-Awareness
* Thief Sensory System: https://intelligent-artifice.com/2003/03/making_sense
* Unreal EQS: https://dev.epicgames.com/documentation/en-us/unreal-engine/environment-query-system-overview-in-unreal-engine
* Tactical Position Selection (Game AI Pro 360): https://www.routledge.com/Game-AI-Pro-360-Guide-to-Tactics-and-Strategy/Rabin/p/book/9780367150884

## Handoff
* **Erledigt**: Recherche + Entscheidungen für #373, #365, #367, #371 (dieses Dokument). Kein Code geändert.
  Entscheidungen als `decision`-Post in den vier Hive-Topics.
* **Verifiziert**: Codestellen per grep auf `release/0.9.0` @ 6b994cbe (Zeilenangaben oben). Lizenzen MIT
  (BT.CPP, LimboAI) und Unicode-3.0 (CLDR) aus Paketindex/Release-Notes, nicht aus der LICENSE-Datei.
* **Nicht verifiziert**: alle Aufwände (Schätzung), Groot2-Lizenz, Thread-Sicherheit der Physik-Query-Wrapper,
  Standard-Ziffernsysteme je CLDR-Locale.
* **Entschieden**: eigene Implementierungen, keine neue Laufzeit-Abhängigkeit; CLDR-Generator statt ICU.
  **Nur empfohlen**: ICU-MessageFormat-Teilmenge als Textsyntax (Entscheidung in #368), Simple Parallel statt
  vollem Parallel, EQS-Editor als Liste.
* **Nächste Schritte**: (1) #368 Design-Doc übernimmt Plural + Nachrichtensyntax; (2) #365 Step 2036
  Design-Doc startet von Abschnitt 2; (3) #366 nimmt NavMesh-Queries (Projektion, Pfadlänge, Zufallspunkt)
  in seinen Plan auf; (4) #367 Step 2045 startet von Abschnitt 3.
