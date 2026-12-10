# Animation 0.9/1.0: Recherche zu Inertialization, Retargeting, Kompression/Sync, Morph Targets, Ragdoll

Stand 2026-12-10, Basis `release/0.9.0 @ 6b994cbe` (nur gelesen, kein Produktivcode).
Grundlage: `plans/animation-state-machine-luecken.md` und `plans/animation-0.9-1.0.json` (Projektordner),
Hive-Topics #376, #379, #380, #381, #382. Leitlinie des Projekts: der einfachste Weg zum Ziel,
mit visueller und Performance-Prüfung.

Kennzeichnung: **[geprüft]** = im Code oder in der Quelle nachgesehen, **[unsicher]** = nicht verifiziert
oder Schätzung. Aufwand in Arbeitstagen (AT) für eine Person, inklusive Tests, ohne Editor-Feinschliff,
wo nicht anders gesagt.

## Übersicht

| Thema | Empfehlung | Aufwand | Größtes Risiko |
|---|---|---|---|
| #376 Inertialization | Offset-Inertialization (Bollo) mit Feder-Zerfall statt Quintik; Dead Blending nicht | 3-4 AT | Geschwindigkeit aus Vorframe bei Teleport/Frame-Sprung |
| #379 Retargeting | Eigene Humanoid-Definition + Mapping-Asset, Retarget per Referenzpose-Delta, **als Bake** beim Import/auf Knopfdruck | 9-11 AT | A-/T-Pose-Unterschiede, Twist-Knochen, Testdaten |
| #380 Kompression | ACL (MIT, Header-only) nur im Cook/hpak, lose Assets bleiben roh | 4-5 AT | Genauigkeit bei Root Motion, Build-Abhängigkeit |
| #380 Sync | Sync-Marker als eigene Clip-Spur, Leader = höchstes Gewicht (wie Unreal) | 3-4 AT | Clips mit ungleichen Markerfolgen |
| #381 Morph Targets | Import glTF + Assimp, Anwendung **auf der CPU** (sparse, nur bei Gewichtsänderung) in einen Vertexpuffer pro Instanz; GPU-Pfad erst nach Messung | 6-8 AT | Upload-Kosten bei vielen Gesichtern, 5 Backends |
| #382 Ragdoll | `JPH::Ragdoll` + `SkeletonMapper` direkt nutzen, Physics-Asset auto-generiert aus Skelett, Blend über Motoren + Inertialization beim Aufstehen | 8-10 AT | Gelenk-Limits/Stabilität, Editor für Körper |

Summe rund 33-42 AT. Reihenfolge: #376 zuerst (0.9, Grundlage für Ragdoll-Aufstehen und Motion Matching),
dann #380 Sync, #379, #382, #381, #380 Kompression zuletzt (nur nach Messung).

## #376 Inertialization

**Codestand [geprüft].** Übergänge sind Crossfades zweier laufender Posen mit zwei Playheads
(`src/HE_Scene/src/AnimationStateMachineSystem.cpp:226-428`, `blendTRS`). Während des Übergangs werden
beide Clips gesampelt. Kein Pose-Verlauf aus dem Vorframe gespeichert (grep `prevPose` leer).

**Alternativen.**
1. *Bollo, GDC 2018 (Gears of War 4)*: beim Übergang Offset = Quellpose − Zielpose (Pos/Rot pro Knochen)
   plus Offset-Geschwindigkeit; Offset per Quintik-Polynom über eine feste Dauer auf 0 abbauen.
   Nur die Zielanimation wird gesampelt. Unreal nutzt dieses Verfahren (Inertialization-Node).
   Bekannte Eigenheiten: Überschwingen, daher Geschwindigkeit klemmen und Dauer kürzen, wenn v0 vom Ziel weg zeigt.
2. *Offset-Inertialization mit kritisch gedämpfter Feder* (Holden, „Spring-It-On“): gleiches Prinzip,
   Zerfall per Feder statt Polynom. Pro Knochen nur Offset + Geschwindigkeit, keine Übergangszeit,
   Unterbrechung eines laufenden Übergangs ist automatisch stetig.
3. *Dead Blending* (Holden 2023): Quellpose mit ihrer Geschwindigkeit extrapolieren und in die Zielpose
   crossfaden. Braucht die Zielpose am Übergangsframe nicht, wirkt aber „matschig“, Extrapolation
   kippt bei langen Blends, Rotationen brauchen ein richtungsverfolgendes Slerp.

**Entscheidung: Variante 2.** Wir sampeln die Zielpose ohnehin, also bringt Dead Blending keinen Vorteil.
Die Feder ist weniger Code als die Quintik mit ihren Klemmregeln und unterbrechungsfest. Das bestehende
Feld „Crossfade-Dauer“ bleibt und wird auf die Halbwertszeit abgebildet (`halflife = dauer / 4`, dann ist
der Offset am Ende der Dauer auf rund 3 % abgebaut [gerechnet, visuell zu prüfen]).
Neues Feld pro Übergang: `blendMode = Crossfade | Inertialize` (Default Crossfade, altes Asset lädt unverändert).

**Umsetzungsskizze.** In `PoseFinalize` nach Layern, vor IK: Ausgangspose des Vorframes je Entity merken
(TRS lokal), daraus Geschwindigkeit per Differenz. Beim Übergang Offset bilden, pro Frame Feder-Zerfall
und auf die Zielpose addieren (Rotation als Achsenwinkel-Offset). Speicher: ca. 13 floats/Knochen.
Auch für Montage-Blend-In/-Out (#3 im Plan) und Ragdoll-Aufstehen (#382) nutzbar.

**Aufwand 3-4 AT** (Laufzeit 1,5, Asset-Feld + Editor-Combo + Hilfe 0,5, Tests Stetigkeit + Unterbrechung 1, Bench 0,5).
**Risiken.** Teleport/Root-Motion-Sprung erzeugt Riesen-Geschwindigkeit → bei Sprung Offset verwerfen;
erster Frame ohne Vorpose → wie Crossfade-Start behandeln. Curves (Schritt 2 von #376) sind unabhängig.

Quellen: [Bollo, GDC 2018, Inertialization](https://www.gdcvault.com/play/1025165/Inertialization),
[Holden, Spring-It-On](https://theorangeduck.com/page/spring-roll-call),
[Holden, Dead Blending](https://theorangeduck.com/page/dead-blending).

## #379 Humanoid-Retargeting

**Codestand [geprüft].** Clip-Kanäle hängen am Knochenindex (`Assets.h:798 AnimationChannel::jointIndex`).
`SkeletonJoint` hat nur Name, Parent und Inverse-Bind-Matrix (`Assets.h:217`), keine lokale Ruhepose; die
Bindpose lässt sich aus den Inverse-Bind-Matrizen herleiten.

**Alternativen.**
1. *Unity Humanoid/Avatar*: festes Humanoid-Skelett (~55 Knochen), Mapping pro Modell, Clips werden im
   „Muscle Space“ gespeichert. Sehr bequem, aber eigenes Zwischenformat, nur Humanoide, Fußgleiten bekannt.
2. *Unreal IK Retargeter*: Ketten (Wirbelsäule, Arme, Beine, Kopf) + Retarget-Root auf beiden Skeletten,
   FK-Rotationen als Delta zur Referenzpose übertragen, optional IK für Hände/Füße. Auch für Nicht-Humanoide.
3. *Bake vs. Laufzeit*: Bake erzeugt einen neuen Clip fürs Zielskelett (keine Laufzeitkosten, Evaluierung
   bleibt unverändert, mehr Speicher). Laufzeit spart Speicher, braucht aber einen neuen Evaluierungspfad.

**Entscheidung.** Unreal-artiges Ketten-Mapping mit einer festen Humanoid-Vorlage als Vorbelegung
(das bequeme Unity-Gefühl ohne Muscle Space). Algorithmus: pro gemapptem Knochen Rotation relativ zur
Referenzpose im Komponentenraum übertragen, Hüft-Translation mit dem Verhältnis der Hüfthöhen skalieren,
Root Motion ebenso. **Bake** als neuer Clip mit Quellverweis; Laufzeit-Retarget erst wenn Speicher drückt.
Vorhandene Fuß-IK (`AnimationIk.cpp`) korrigiert Bodenkontakt. Auto-Mapping per Namensheuristik für
Mixamo (`mixamorig:`), Unreal Mannequin (`pelvis`, `spine_01`, `upperarm_l`) und Rigify (`DEF-`).
Referenzpose: Bindpose, im Mapping-Editor auf T-/A-Pose korrigierbar.

**Aufwand 9-11 AT**: Humanoid-Vorlage + Mapping-Asset + Heuristik 3, Retarget-Bake + Root Motion 3,
Mapping-Editor mit Vorschau 2-3, Tests (drei Namensschemata, Knochenrotationen) + visuelle Prüfung an zwei Figuren 1-2.
**Risiken.** A-Pose gegen T-Pose (ohne Posenabgleich verdrehte Arme), Twist-/Roll-Knochen, Einheiten
(Mixamo cm vs. m), Finger. Testfiguren mit passender Lizenz nötig [unsicher, welche wir einchecken dürfen].

Quellen: [Unreal IK Rig Retargeting](https://dev.epicgames.com/documentation/unreal-engine/ik-rig-animation-retargeting-in-unreal-engine),
[Unreal Biped-Retargeting](https://dev.epicgames.com/documentation/unreal-engine/retargeting-bipeds-with-ik-rig-in-unreal-engine),
[Unity Avatar-Setup](https://docs.unity3d.com/2023.1/Documentation/Manual/AvatarCreationandSetup.html).

## #380 Kompression und Sync

**Codestand [geprüft].** Kanäle sind rohe float-Keyframes mit eigener Zeitliste, Sampling per
`lower_bound` (`AnimationEval.cpp:39`). Phasen-Sync nur innerhalb eines Blend Space.

**Kompression – Alternativen.** (a) Eigenes Verfahren: Key-Reduktion + 16-bit-Quaternionen; wenig Code,
aber Fehlermetrik und Tuning selbst. (b) [ACL](https://github.com/nfrechette/acl): MIT, 100 % Header,
bringt RTM mit, Windows/Linux/macOS/iOS/Android, in Unreal als Plugin im Einsatz. Aktuell v2.2.0
(Release-Seite, Jahr dort nicht angezeigt [unsicher]). Komprimiert Transform- und Skalarspuren, uniformes Sampling.

**Entscheidung: ACL, aber nur im Cook** (`asset_compiler`/hpak als neuer Tail-Chunk nach `HAsset.h`-Regeln).
Editor und lose Assets bleiben bei rohen Keys (verlustfrei serialisiert, editierbar). Laufzeit: ACL-
`decompression_context` schreibt pro Frame direkt in unsere lokale TRS-Pose; Notifies/Curves bleiben eigene Chunks.
Vorher messen, ob Speicher überhaupt das Problem ist: der Bench (`tests/test_animation_bench.cpp`) zuerst um
Speicher je Clip und Samplingzeit erweitern. **Aufwand 4-5 AT.** **Risiken:** Präzision bei Root Motion und
großen Translationen (ACL-Fehlerschwelle pro Knochen einstellen), zusätzliche Third-Party-Abhängigkeit in 5 Plattform-Builds.

**Sync – Entscheidung.** Wie Unreal: Sync-Gruppen mit Leader (höchstes Blendgewicht) und Followern;
Sync-Marker (`FootL`, `FootR`) als eigene Spur im Clip, im Notify-Editor setzbar. Sind genug gemeinsame
Marker da, wird markerbasiert synchronisiert, sonst über normierte Länge (bestehendes Blend-Space-Verhalten).
Gilt für Crossfade-Übergänge und Layer. **Aufwand 3-4 AT.** **Risiko:** Clips mit unterschiedlicher
Markerreihenfolge (Start/Stop-Animationen) → nur gemeinsame Marker zählen.

Quellen: [ACL-Repo](https://github.com/nfrechette/acl), [ACL-Releases](https://github.com/nfrechette/acl/releases),
[ACL 2.1 Blog](https://nfrechette.github.io), [Unreal Sync Groups](https://dev.epicgames.com/documentation/unreal-engine/animation-sync-groups-in-unreal-engine),
[UE 4.27 Sync Markers](https://docs.unrealengine.com/4.27/AnimatingObjects/SkeletalMeshAnimation/SyncGroups).

## #381 Morph Targets

**Codestand [geprüft].** Keine Morph Targets: der Importer liest nur `POSITION/NORMAL/.../JOINTS_0/WEIGHTS_0`
(`ImporterCommon.cpp:422`), Clip-Import verwirft den glTF-Pfad `weights`
(`AnimationClipImporter.cpp:145 // weights etc. not supported`), kein Assimp-`aiAnimMesh`-Code.
Skinning läuft im Vertex-Shader (`shaders/skinned.vert`, 128 Knochen im UBO) in jedem Backend in mehreren
Varianten (Szene, TAA-Velocity, Vorschau, Schatten). OpenGL läuft als `#version 410 core`
(`OpenGLRenderer.cpp:102`) – **ohne Compute-Shader** (die brauchen GL 4.3). Software-Backend hat keinen Skinning-Pfad.

**Alternativen für die Anwendung.**
1. *Vertex-Shader*: Deltas aus Puffer lesen und vor dem Skinning addieren. Muss in jede skinned Shader-
   Variante aller Backends (GLSL, HLSL, MSL-Spiegel), GL 4.1 nur über Texture-Buffer.
2. *Compute-Vorpass* (Unreal/Unity-Stil): gemorphte Positionen/Normalen in einen Puffer, Skinning liest den.
   Schnell bei vielen Instanzen, aber kein Compute auf GL 4.1 → zweiter Pfad nötig.
3. *CPU, sparse*: nur Vertices mit Delta ≠ 0 und nur Targets mit Gewicht ≠ 0 aufaddieren, nur wenn sich
   Gewichte ändern, in einen Vertexpuffer pro Instanz hochladen. Die Shader bleiben unverändert.

**Entscheidung: CPU-Pfad (3) zuerst.** Ein Codepfad für alle 5 Backends, keine neue Shader-Variante,
Reihenfolge Morph vor Skinning ist automatisch richtig. Typisches Gesicht: wenige tausend betroffene
Vertices × aktive Targets – im Bench messen (Ziel z. B. < 0,1 ms für 10 Figuren [unsicher, Messung offen]).
GPU-Compute nur, wenn der Bench es verlangt, dann für Vulkan/D3D12/Metal mit CPU-Fallback für GL/D3D11.
Normalen-Deltas mit importieren, Tangenten nicht neu berechnen (Unreal macht das auch nur optional).

**Import:** glTF `targets` (POSITION/NORMAL/TANGENT, auch sparse Accessoren), `mesh.weights` als Default,
`extras.targetNames` für Namen, Animationspfad `weights` als Kurvenspur. FBX/DAE/BLEND über Assimp
`aiMesh::mAnimMeshes` + `aiMeshMorphAnim` (nur mit `HE_ENABLE_ASSIMP`). Neuer Tail-Chunk im Skeletal Mesh,
Gewichte in einer Komponente, Script-API `setMorphWeight(name, w)`, Gewichte auch aus Animation Curves (#376 Schritt 2).

**Aufwand 6-8 AT**: Import + Asset 2, CPU-Anwendung + Puffer pro Instanz in 5 Backends 2-3 (vorhandene
dynamische Vertexpuffer prüfen [unsicher, ob ein gemeinsamer Weg existiert]), Clip-Spur + API + Editor-Slider 1-2, Tests + Bench + Bild 1.
**Risiken:** Upload-Bandbreite bei vielen Charakteren, Schatten/Velocity-Pass müssen denselben Puffer nehmen,
Software-Backend zeigt weiter Bindpose.

Quellen: [glTF 2.0 Spec, Morph Targets](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#morph-targets),
[Vulkan-Tutorial Morph Targets](https://docs.vulkan.org/tutorial/latest/Advanced_glTF/Morph_Targets_Facial_Animation/01_introduction.html),
[GPU Gems Kap. 4 (Dawn)](https://developer.nvidia.com/gpugems/gpugems/part-i-natural-effects/chapter-4-animation-dawn-demo),
[UE-38360 (Morph + Tangenten)](https://issues.unrealengine.com/issue/UE-38360).

## #382 Ragdoll und Physik-Blend

**Codestand [geprüft].** Jolt `v5.5.0` per FetchContent (`CMakeLists.txt:137`). `JointType` hat bewusst
kein SwingTwist/SixDOF, Kommentar verweist auf ein eigenes Ragdoll-Thema (`Enums.h:296-300`).
Kollisionsfilter für Gelenkpaare existiert (`PhysicsWorld.cpp:217`), ebenso Kollisionsebenen mit Ragdoll-Beispiel.

**Jolt-API [geprüft in der Jolt-Doku].** `RagdollSettings` (Skelett + Part pro Knochen mit Shape und
`SwingTwistConstraintSettings`, `Stabilize()`, `DisableParentChildCollisions()`, `CreateRagdoll()`),
`Ragdoll` mit `SetPose`, `GetPose`, `DriveToPoseUsingKinematics`, `DriveToPoseUsingMotors` (auch mit
Vor-Pose → Zielgeschwindigkeit), `AddImpulse`, `ResetWarmStart`. `SkeletonMapper` bildet Pose zwischen
grobem Ragdoll-Skelett und feinem Animationsskelett ab (`Map`, `MapReverse`, `LockTranslations`).

**Entscheidung.** Kein eigener Ragdoll-Code, Jolt direkt verwenden:
- *Physics-Asset* pro Skeletal Mesh: Kapsel pro Hauptknochen (~15 Körper bei Humanoiden), automatisch aus
  Knochenlänge erzeugt, Limits aus Humanoid-Vorlage (#379) vorbelegt, im Mesh-Editor korrigierbar.
- *Modi* in einer `RagdollComponent`: `Off` (Animation), `Simulated` (Tod: `SetPose` + Geschwindigkeit
  aus Vorframe, dann `GetPose` → `SkeletonMapper::Map` → Pose vor dem Skinning), `Powered`
  (`DriveToPoseUsingMotors` mit Gewicht pro Körper für Treffer-Reaktionen).
- *Zurück zur Animation* (Aufstehen): Inertialization aus #376 vom Ragdoll-Pose auf die Aufsteh-Animation.

**Aufwand 8-10 AT**: Physics-Asset + Auto-Generierung + Serialisierung 2-3, Laufzeit Simulated/Powered + Pose-Pfad 3,
Blend zurück + Script-API (`enableRagdoll`, `applyImpulseToBone`) 1-2, Editor-Ansicht der Körper 1-2, Tests + visuelle Prüfung 1.
**Risiken:** Instabile Gelenke bei schlechten Limits (Jolt-`Stabilize()` hilft), Kosten bei vielen Ragdolls
(Körper schlafen lassen), Netzwerk-Determinismus nicht Ziel. Jolt-Update auf ≥ 5.7 (MSVC-Workaround in
`CMakeLists.txt:150-159`) ist unabhängig, aber vor großem Physikumbau sinnvoll [unsicher, Aufwand nicht geprüft].

Quellen: [Jolt Ragdoll](https://jrouwe.github.io/JoltPhysics/class_ragdoll.html),
[Jolt RagdollSettings](https://jrouwe.github.io/JoltPhysics/class_ragdoll_settings.html),
[Jolt SkeletonMapper](https://jrouwe.github.io/JoltPhysics/class_skeleton_mapper.html).

## Handoff

- **Verifiziert:** Codestellen oben per grep/Lesen auf `6b994cbe`; Jolt-API und ACL-Lizenz/Plattformen in der
  jeweiligen Doku; Unreal-Sync-Verhalten in der Epic-Doku.
- **Nicht verifiziert:** ACL-Releasejahr, CPU-Morph-Kosten (nur Schätzung), gemeinsamer Weg für dynamische
  Vertexpuffer pro Instanz in allen Backends, Lizenz möglicher Test-Figuren für Retargeting.
- **Entschieden (Vorschlag, wartet auf Connor):** Feder-Inertialization; Retarget als Bake mit Ketten-Mapping;
  ACL nur im Cook nach Messung; Sync-Marker à la Unreal; Morph Targets zuerst CPU; Ragdoll direkt mit Jolt.
- **Nächste Schritte:** 1. #376 Schritt 1 umsetzen. 2. Bench um Speicher/Samplingzeit erweitern (Entscheidungsgrundlage
  #380 Kompression und #381 CPU-vs-GPU). 3. #379 Design-Doc aus diesem Abschnitt + Mapping-Asset. 4. #382 nach #376.
