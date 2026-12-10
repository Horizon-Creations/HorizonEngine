# Recherche: 2D-Physik (#390), Vegetation (#363), Navigation (#366)

Stand 10.12.2026, Basis `release/0.9.0` @ 6b994cbe. Nur Recherche, kein Produktivcode.
Kennzeichnung: **[verifiziert]** = im Code oder in der Quelle nachgelesen, **[unsicher]** = Annahme, vor dem Bau prüfen.

| Thema | Entscheidung | Aufwand | Größtes Risiko |
|---|---|---|---|
| #390 2D-Physik | Jolt behalten, `EAllowedDOFs::Plane2D`; Box2D nicht einbauen. Vorher Jolt v5.5.0 → v5.7.0 | **5-7 Tage** (+0,5 Tag Jolt-Update) | `CharacterVirtual` kennt keine DOF-Sperre, Z-Drift und Kanten an Tile-Fugen |
| #363 Vegetation | Parametrische rekursive Verzweigung (Weber/Penn-Art) in `MeshGen`; Space Colonization nur später als Kronen-Modus; keine L-Systeme. Impostor: vorhandene 2-Ansichten-Karte um Normal-Atlas erweitern, Oktaeder-Impostor erst nach Messung | **12-16 Tage** (10 Steps) | Überdraw der Blattkarten, Alpha-Test auf 5 Backends |
| #366 Navigation | Recast auf festen Commit pinnen (heute `main`!), `DT_POLYREF64`, kleinere Detour-Kacheln (64 m) unter der 512-m-Landschaftskachel, dann `dtTileCache` + `dtCrowd` | **14-18 Tage** (5 Steps) | 64-bit-Polyref ändert ABI, TileCache-Grenzen (8-bit-Region-IDs) |

---

## 1. #390 2D-Physik: wie weit trägt Jolt Plane2D?

### Ist-Zustand im Code [verifiziert]
* Jolt per FetchContent **v5.5.0** (`CMakeLists.txt:133-160`), mit MSVC-Workaround `CROSS_PLATFORM_DETERMINISTIC`, der laut Kommentar ab v5.7.0 entfallen kann.
* `RigidBodyComponent::is2D` existiert (`Components/RigidBodyComponent.h:13`), wird serialisiert (`SceneSerializer.cpp:582/1655`) und im Editor gelesen (`EditorApplication.cpp:4091`), aber `PhysicsWorld` wertet es nicht aus. Body-Erzeugung: `PhysicsWorld.cpp:1716` (`BodyCreationSettings`), dort fehlt nur `bcs.mAllowedDOFs`.
* Collider: Box, Sphere, Capsule, Mesh, ConvexHull (`ColliderComponent.h:14-18`). Charakter: `JPH::CharacterVirtual` (`PhysicsWorld.cpp:1826-1840`, Update ab 3346). Raycast/ShapeCast/Overlap sind da (`PhysicsWorld.cpp:3753`, `HEOverlapCollector` 4129).

### Was Jolt bietet
* `EAllowedDOFs::Plane2D = TranslationX | TranslationY | RotationZ`, gesetzt über `BodyCreationSettings::mAllowedDOFs`, ausdrücklich "useful for 2D simulations"; `None` ist ungültig und stürzt ab ([Jolt-Doku](https://jrouwe.github.io/JoltPhysics/), [AllowedDOFs.h](https://jrouwe.github.io/JoltPhysics/_allowed_d_o_fs_8h.html)). [verifiziert]
* **v5.7.0 (14.11.2026)** behebt genau unseren Fall: Bei per `EAllowedDOFs` gesperrter Rotation konnte die effektive Masse der Winkelreibung auf INF laufen und eine FP-Exception auslösen ([Releases](https://github.com/jrouwe/JoltPhysics/releases)). Dieselbe Version enthält den MSVC-`-0.0f`-Fix (#2222). Also: **Update auf v5.7.0 als Schritt 0.** [verifiziert]
* Keine echten 2D-Shapes. Abbildung: Box2D-Box → dünne Box (feste Tiefe, z. B. 1 m), Kreis → `CylinderShape` mit Achse Z, Kapsel → Kapsel in XY gedreht, Polygon → `ConvexHullShape` aus dem extrudierten Polygon. Alle 2D-Collider gleiche Tiefe und Z = 0, sonst greifen sie an 3D-Körpern vorbei.

### Alternative Box2D v3
Box2D 3.1 (April 2025) hat einen eigenen (experimentellen) Character-Mover und schnellere CCD ([Box2D 3.1](https://box2d.org/posts/2025/04/box2d-3.1), [Mover-Doku 3.2](https://box2d.org/documentation/md_character.html)). Dagegen spricht: zweite Physikwelt neben Jolt, eigene Layer/Trigger/Events/Serialisierung/Debug-Draw/MCP-Tools, Sync mit `PhysicsWorld`. Schätzung **+8-12 Tage** gegenüber Jolt, ohne Nutzen für einen Plattformer mit einigen hundert Körpern. **Entscheidung: Jolt.** Box2D nur, wenn eine Messung (Plattformer-Beispiel #391) Jolt als zu langsam oder zu weich zeigt.

### Risiken
1. **`CharacterVirtual` ist kein Body und kennt `mAllowedDOFs` nicht** [unsicher, aus der API abgeleitet]: Der 2D-Controller muss Geschwindigkeit und Position je Schritt auf Z = 0 projizieren. Einfachster Weg: Wrapper um den vorhandenen Controller, Z-Komponente nullen nach `ExtendedUpdate`.
2. **Geister-Kanten** an Fugen von Tile-Collidern (#389): Tiles zu Streifen/Rechtecken zusammenfassen (greedy), statt je Kachel eine Box. Ob `mEnhancedInternalEdgeRemoval` bei dünnen Boxen hilft [unsicher], im Test prüfen.
3. **One-Way-Plattformen** gibt es in Jolt nicht fertig: über `ContactListener::OnContactValidate` (von unten kommend ablehnen). Ca. 0,5 Tag, gehört in Step 4.
4. Leistung: 3D-Narrowphase auf dünnen Konvexen ist teurer als Box2D; für Plattformer-Größen unkritisch [unsicher, nicht gemessen].

### Aufwand (Steps 2224-2228)
| Step | Inhalt | Tage |
|---|---|---|
| 0 (neu) | Jolt v5.7.0, MSVC-Workaround raus, `test_physics*` grün | 0,5 |
| 1 | `is2D` → `mAllowedDOFs = Plane2D`, Z/Rotation beim Anlegen auf Ebene setzen | 0,5-1 |
| 2 | 2D-Collider (Box2D/Circle/Capsule2D/Polygon) mit fester Tiefe, Debug-Draw, Serialisierung + Alt-Lade-Test | 1,5 |
| 3 | `raycast2D`/`overlap2D` in EngineApi/HorizonCode (Z=0, Richtung in XY) | 1 |
| 4 | 2D-Charakter (Wrapper um CharacterVirtual, Coyote-Time, One-Way) | 1,5-2 |
| 5 | MCP-Tools + Abnahme | 1 |

---

## 2. #363 Vegetation: Generator, Algorithmus, Impostor

### Ist-Zustand im Code [verifiziert]
* `MeshGen` (`src/HE_Tools/src/MeshGen/main.cpp`, ~1000 Zeilen) baut schon Grasbüschel (Streifen je Halm, Z. 523), Farn/Blumen-Streifen (Z. 564-603) und Baumstümpfe (Z. 644). Kein Baum mit Ästen.
* `FoliageLayer`/`FoliageLod` (`Components/FoliageComponent.h:21-38`): je Stufe Mesh, Material, Distanz, Dichte; bis `kMaxLods` Stufen.
* **Impostor existiert** (Thema 331): `src/HE_Tools/src/MeshSimplify/Impostor.{h,cpp}`, CPU-Bake in 2 Ansichten (−Z, +X) zu einem 2N×N-Atlas (Albedo + Alpha, 256/512/1024), gestutzte Kreuzkarte, Editor-Knopf "Bake Impostor" (`AutoLodDialog`). Doku: `docs/auto-lod-impostor-2026-11-08.md`, Überdraw-Fix `docs/auto-lod-impostor-overdraw-2026-11-08.md`. **Keine Normalen im Atlas**, Karte beleuchtet über geneigte Vertex-Normalen.
* **Die Jahreszeiten-API ist inzwischen da**, anders als die Topic-Beschreibung sagt: `MaterialGraph/SeasonMaterialFunctions.h` (`MF_Season`), `MF_WeatherSnow`, und das Beispielmaterial `SeasonLeaves` in `MatGen/main.cpp:1465` ("The plant materials of the vegetation generator start from this wiring"). Step 7 (1979) schrumpft damit auf Verdrahten + Test.

### Algorithmen
| Verfahren | Für uns | Bewertung |
|---|---|---|
| **Parametrisch rekursiv** (Weber/Penn 1995: Stufen, Winkel, Längen, Krümmung je Ebene) | wenige Regler, deterministisch aus Seed, Dreiecksbudget direkt steuerbar (Segmente je Ebene), LOD = Ebenen weglassen | **gewählt** |
| **Space Colonization** (Runions, Lane, Prusinkiewicz 2007) | Kronenform über Attraktionspunkte in einem Volumen, natürliche Konkurrenz um Raum; roh zu viele Äste und Verdrehungen, braucht Nachbearbeitung ([Paper](https://www.algorithmicbotany.org/papers/colonization.egwnp2007.pdf), [Zusammenfassung](https://tcyla.github.io/internship-report-2023/Report/1/tg_spacecolonization.html)) | später, als optionaler "Krone füllen"-Modus auf dem parametrischen Stamm |
| **L-Systeme** | Grammatik schwer per Slider zu bedienen, Dreieckszahl schlecht vorhersagbar | nein |

Begründung: Projektvorgabe "einfachster Weg" und Effizienz als Hauptziel. Parametrisch passt zu den vorhandenen Streifen/Karten in `MeshGen` und braucht keine Datenstruktur außer einem Ast-Baum.

### Impostor
* Oktaeder-Impostor (viele Ansichten, Frame-Blending, Tiefe/Normal im Atlas) sind Stand der Technik, kosten aber einen eigenen Shader mit 3-Frame-Blending auf **5 Backends** und zeigen nah an der Kamera Artefakte ([Brucks-Ansatz, Implementierung](https://unpkg.com/@woosh/meep-engine@2.124.2/src/engine/graphics/impostors/octahedral/README.md), [Bake-Notizen](https://arycama.github.io/2024/10/05/Imposters.html), [UE-Forum](https://forums.unrealengine.com/t/ue5-foliage-and-octahedral-imposters/247858/6)).
* **Entscheidung:** vorhandene Kreuzkarte behalten, im CPU-Bake einen **Normal-Atlas** mitschreiben (gleicher Rasterer, Normalen statt Farbe) und optional 4 statt 2 Ansichten. Kein neuer Shader-Pfad. Oktaeder erst, wenn Step 10 sichtbares Ploppen in der Ferne zeigt. [Aufwand-Schätzung unsicher: 1-1,5 Tage]

### Aufwand (Steps 1973-1982)
Step 1 (Survey) ist mit diesem Abschnitt erledigt. 2: 1 Tag · 3: 3 Tage · 4: 1,5 · 5: 1,5 (+1 Normal-Atlas) · 6: 1 · 7: 0,5-1 (API vorhanden) · 8: 1 · 9: 2 · 10: 1,5 → **12-16 Tage**.
Risiken: Überdraw durch Blattkarten (bekannt aus Thema 331), Wind-Vertexdaten-Format muss auf allen Backends ankommen [unsicher, im Shader-Pfad nicht geprüft], Seed-Determinismus über Compiler (nur Integer-RNG nutzen).

---

## 3. #366 Navigation: Recast-Version, TileCache, Tile-Welt

### Ist-Zustand im Code [verifiziert]
* **Recast per FetchContent auf `GIT_TAG main`** (`CMakeLists.txt:162-172`): nicht reproduzierbar, jeder frische Build kann eine andere Version ziehen. Letztes Release ist **v1.6.0 vom 21.05.2023** (bringt AABB/OBB-Hindernisse und zeitgeschnittene Updates in `dtTileCache`), `main` hat danach u. a. am 27.02.2026 einen Fix für Asserts bei großen Navmeshes (`9f4ce64`, #796) ([Releases](https://github.com/recastnavigation/recastnavigation/releases), [Commits](https://github.com/recastnavigation/recastnavigation/commits/main)).
* Einzelnes Navmesh: `NavigationSystem::bake` (`NavigationSystem.cpp:166-389`), ein Tile, Pfadpuffer 256 Polygone (Z. 457-472).
* **Kachelung gibt es schon** für die Landschaft (Thema 326): `LandscapeNavigation.{h,cpp}`, eine Detour-Kachel je Landschaftskachel (512 m, `LandscapeTile.h:29`), Bau auf dem Job-Pool, Ein-/Ausladen um Anker, 32-bit-Polyref → `kMaxTiles = 256`, `kMaxPolysPerTile = 16384` (`LandscapeNavigation.h:88-89`). Offen laut `docs/landscape-world-scale-navigation-2026-10-31.md` §4: keine Entity-Geometrie, keine Off-Mesh-Links, keine Areas, kein Neubau bei Änderung, nichts gemessen.
* `DetourCrowd` und `DetourTileCache` werden mitgebaut (`CMakeLists.txt:203`), aber nirgends benutzt.

### Entscheidungen
1. **Recast pinnen** auf Commit `9f4ce64` (oder neuer, aber fest), nicht auf v1.6.0 (fast 3 Jahre alt, ohne den Großwelt-Fix). 0,5 Tag inkl. CI.
2. **512-m-Kacheln sind zu groß für TileCache.** Eine Kachel hat bei 0,5 m ~1030×1030 Zellen; TileCache arbeitet mit Höhen-Layern je Kachel und hat 8-bit-Region-IDs, die bei komplexen großen Kacheln überlaufen ([Diskussion #704](https://www.github.com/recastnavigation/recastnavigation/discussions/704)). Faustregeln: >100×100 Zellen je Kachel für Leistung, nicht kleiner als 16× Agentenradius ([UE-Forum](https://forums.unrealengine.com/t/small-tile-sizes/338056), [Google Group](https://groups.google.com/g/recastnavigation/c/wq1yFEJ9f1Q)). **Gewählt: Detour-Kachel 64 m (128 Zellen), 8×8 je Landschaftskachel**, gebaut aus demselben Höhenfenster.
3. **`DT_POLYREF64`** einschalten: mit 64-m-Kacheln reichen 256 Plätze nicht (ein Anker mit 600 m Radius braucht ~350 Kacheln). Muss als PUBLIC-Define für Detour *und* Engine gesetzt sein, sonst ABI-Bruch. [unsicher: ob das Define im CMake von Recast als Option existiert, sonst `target_compile_definitions` auf `Detour`/`DetourTileCache`/`DetourCrowd`]
4. **Dynamische Hindernisse über `dtTileCache`** (Zylinder/AABB/OBB) statt eigenem Teil-Neubau; zeitgeschnitten im Update.
5. **`dtCrowd`** für Agenten statt eigener Bewegung in `NavigationSystem::update`; Pfadsuche dann im Crowd-Korridor (löst auch das 256-Polygon-Limit für Teilpfade nur teilweise, Nachplanen bleibt nötig).
6. **Off-Mesh-Links und Areas** über `dtNavMeshCreateParams::offMeshCon*` und Area-IDs/`dtQueryFilter`-Kosten; Links pro Entity-Komponente, beim Kachelbau einsammeln.

### Aufwand (Steps 2049-2053)
| Step | Tage |
|---|---|
| 0 (neu) Recast pinnen, `DT_POLYREF64` | 1 |
| 1 Kleinere Detour-Kacheln + Rebake einzelner Kacheln | 3 |
| 2 TileCache-Hindernisse | 3-4 |
| 3 dtCrowd | 3 |
| 4 Off-Mesh-Links + Areas | 2-3 |
| 5 Abfrage-API + Streaming, Messung | 2-3 |

Risiken: Speicher der komprimierten TileCache-Layer bei großen Radien [nicht gemessen]; Kachelbauzeiten auf NN-WS03 nie gemessen (Erbe von Thema 326); `dtCrowd` hat eine feste Agentenzahl je Instanz und ist für eine Region gedacht, große verteilte Welten brauchen evtl. mehrere Instanzen [unsicher, keine Quelle gefunden].

---

## Handoff

- **Topic / step:** #390, #363 (Step 1 erledigt), #366; nur Recherche.
- **Branch / commit:** `release/0.9.0`, nur diese Datei.
- **Done:** Entscheidung, Aufwand, Risiken je Thema; in den Hive eingetragen.
- **Verified:** Code-Stellen oben per grep/Lesen; Jolt-/Recast-Versionen aus den GitHub-Release-Seiten.
- **Not verified:** nichts gebaut, nichts gemessen; alle Stellen mit [unsicher].
- **Decisions suggested, not taken:** Jolt-Update v5.7.0 und Recast-Pin als eigene neue Schritte 0 (im Hive als Hinweis gepostet, nicht als Step angelegt).
- **Next steps:** 1. #390: Jolt auf v5.7.0 heben, `test_physics*` laufen lassen. 2. #366: Recast-Commit pinnen. 3. #363: Step 2 `VegetationSpecies` mit Weber/Penn-Parametern.
