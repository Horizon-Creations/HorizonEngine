# GPU-driven Rendering für die Horizon Engine: Analyse (2026-12-08)

Alle Pfade sind relativ zum Repo-Root `.claude/worktrees/foliage-lod-fade`. Alle Zeilenangaben stammen aus statischem Lesen. Nichts wurde gebaut oder gemessen. Wo ein Prüfer eine Aussage korrigiert hat, steht hier die Korrektur.

## 1. Kurzfassung

- Die Engine ist heute ein klassischer CPU-getriebener Renderer. Sie hat fünf GPU-Backends (Metal, D3D12, D3D11, Vulkan, OpenGL) und einen Software-Renderer, der nur UI zeichnet (`src/HE_Rendering/src/Backends/Software/SoftwareRenderer.cpp:322`).
- Es gibt in keinem Backend Indirect Draw, Multi-Draw, GPU-Culling, Mesh Shader, 64-Bit-Atomics oder Bindless. Die Suche (`ExecuteIndirect|DrawIndexedIndirect|MultiDrawElementsIndirect|executeCommandsInBuffer|DispatchMesh|DispatchIndirect`) über `src` ergab 0 Treffer. Einzige Ausnahme ist ein D3D12-Breadcrumb-Name (`D3D12Renderer.cpp:1379`).
- Compute gibt es dagegen in allen fünf Backends (GI, Nebel). Es fehlt also nur macOS-OpenGL 4.1 (`src/HE_Core/src/Window/Window.cpp:30-35`). Das ist wichtig: GPU-Culling ist technisch überall außer dort möglich.
- Engpass 1, Daten: Es gibt kein Cluster-Format. Meshes sind ein flacher Block (32 B pro Vertex, uint32-Indizes), LODs sind unabhängige Neu-Vereinfachungen von LOD0 (`src/HE_Tools/src/MeshSimplify/AutoLod.cpp:308`). Meshlets existieren nur als Tool-Prototyp (`MeshletCull.h:7-10`).
- Engpass 2, Instanzdaten: Pro Pass schreibt die CPU 128 B pro Instanz neu (`{mvp, model}`), für jeden Schatten-Cascade, SSAO, GI und Szene. Eine persistente GPU-Szene fehlt. Gemessen: etwa 1,1 Mio. Slots bei 500k Pflanzen (`InstanceArena.h:44-48`, RTX 4070).
- Engpass 3, Laden: Mesh-Parse und GPU-Upload laufen auf dem Hauptthread, ohne Upload-Budget, ohne Eviction, ohne VRAM-Buchhaltung. Die kleinste Ladeeinheit ist ein ganzes Asset (`ContentManager.cpp:183`, `HpakReader.h`).
- D3D12 legt Meshes nur in UPLOAD-Heaps ab, nie in DEFAULT (`D3D12Renderer.cpp:11634-11636`). Das blockiert jede GPU-residente Geometrie dort.
- Die Extraktion baut jedes Frame alles neu (312 B pro RenderObject, `RenderExtractor.cpp:2520-2525`). Es gibt keine stabile Objekt-ID und keine Delta-Ausgabe.
- Reihenfolge, die die Analyse verlangt: zuerst Messlatte (2), dann Feature-Abfrage und GPU-Szene (3), dann Culling mit Indirect Draw (4). Erst danach lohnt sich das Cluster-Format (5, 6). Visibility Buffer (7) und Virtual Shadow Maps (8) brauchen 3 bis 6. Streaming (9) braucht das Format aus 5.
- Plattformgrenze: Ein Software-Raster mit 64-Bit-Atomics geht nur auf D3D12 (SM6.6 mit optionalen Caps), Vulkan (mit `VK_EXT_shader_image_atomic_int64`) und Metal ab Apple9 (Min/Max schon ab Apple8, nur macOS). Alle anderen bekommen einen Hardware-Raster-Visibility-Buffer mit 32 Bit.

## 2. Der Weg eines Meshes von der Platte auf den Bildschirm

### 2.1 Nummerierte Kette

1. **Import-Routing.** Eingabe: `.gltf/.glb/.fbx/.obj/.dae/.blend`. Ausgabe: Aufruf von `MeshImporter` oder `SkeletalMeshImporter`. Thread: Hauptthread von `asset_compiler` oder Editor. Der Compiler ruft `MeshImporter::import` mit Standardwerten auf, also ohne LODs (`src/HE_Tools/src/AssetCompiler/main.cpp:157`). Er läuft einthreadig, eine Datei nach der anderen (`main.cpp:119-180`). Einmalige Kosten.
2. **glTF-Bake (cgltf).** `src/HE_Tools/src/AssetImporter/MeshImporter.cpp:306-357`, `ImporterCommon.cpp:398-480`. Alle Knoten werden mit Weltmatrix in einen flachen SoA-Block gebacken: float3 Position, float3 Normale, float2 UV (V gespiegelt), uint32-Index. Nichts wird verschweißt, ein N-fach instanziertes Mesh wird N-fach dupliziert. Vektoren wachsen ohne `reserve`. Keine Tangenten, keine Farben, kein UV1. Komprimierte glTF (`EXT_meshopt_compression`, Draco) werden nicht dekodiert: Suche `meshopt_decode|draco` in `src` trifft nur `vendor/cgltf.h`. Ob solche Dateien einen Fehler oder Müll erzeugen, ist ungetestet.
3. **Assimp-Pfad.** `AssimpMeshImport.cpp:202-270`. Flags `Triangulate | JoinIdenticalVertices | SortByPType` (`AssimpMeshImport.cpp:220-222`). Dieser Pfad verschweißt, der glTF-Pfad nicht. Assimp ist optional (`CMakeLists.txt:660-708`).
4. **Material-Sections.** `ImporterCommon.cpp:533-640` schreibt den Indexpuffer nach Material neu. Danach ist ein Abschnitt nur ein Indexbereich über gemeinsamen Vertices (`Assets.h:127-133`). Die räumliche Lokalität innerhalb eines Materials ist zerstört.
5. **Optionales Vereinfachen von LOD0.** `MeshImporter.cpp:109-174`, `MeshSimplifier.cpp:97-156`. Standard aus.
6. **Schreiben der losen `.hasset`.** `ContentManager.cpp:2263-2312`. Chunks `META, MREF, MSEC, INDX, VERT, NORM, TEXC, [MLDI], [MLOD]`. Jeder Chunk hat 12 B Kopf, jedes Array 8 B Zählerpräfix, FileHeader 32 B (`HAsset.h:41-60`). Version 2, neue optionale Chunks brauchen keinen Versionssprung (`HAsset.h:38`). Die Datei wird komplett im RAM gebaut (2 bis 3 Kopien).
7. **Auto-LOD-Kette.** `AutoLod.cpp:172-397`. Standardverhältnisse 0.5, 0.25, 0.1, jedes Level ist eine unabhängige Vereinfachung von LOD0. Jedes Level ist eine vollständige `.hasset` im Chunk MLOD. MLDI hat 24 B pro Level (`HAsset.h:115-131`). Bereits gekochte Meshes lassen sich nicht mehr vereinfachen (`AutoLod.cpp:176,289`).
8. **Impostor.** Drei getrennte Assets, CPU-Raster, 2 gekreuzte Quads (`src/HE_Tools/src/MeshSimplify/Impostor.h`).
9. **Meshlet-Prototyp.** `MeshletCull.cpp:35-83`. 64 Vertices und 124 Dreiecke, 56 B pro Meshlet. Wird nirgends geschrieben und nirgends vom Renderer aufgerufen.
10. **Laden einer losen Datei.** `ContentManager.cpp:1230-1295`. Alle Chunks landen in eigenen Vektoren, dann Kopie in `StaticMeshAsset` (`readVec`, `HAsset.h:582-600`). Bei losen Meshes kommt ein Bounds-Scan über alle Vertices dazu (`ContentManager.cpp:200-216`). Eingebettete LOD-Blobs werden ein drittes Mal decodiert (`registerMeshLods`, `ContentManager.cpp:3202-3240`).
11. **Export und Pack.** `HpakWriter.cpp:1205-1545`. Pass 1 liest alles in den RAM. `splitMeshLods` macht aus MLOD-Leveln eigene Pak-Einträge (`:816-866`). Ref-Umschreiben von Pfaden auf UUIDs (`:1481-1545`). Der Editor-Export kocht immer (`ProjectExporter.cpp:616`), `hpak_packer` nur mit `--cook` (`src/HE_Tools/src/Packer/main.cpp:7-9`).
12. **Cook (MVBO).** `HpakWriter.cpp:1092-1166`. Interleaved 8 Floats pro Vertex (32 B), AABB eingebacken, Indizes bleiben uint32. Kopf 36 B. Skinned Meshes werden nicht gekocht (`HpakWriter.cpp:1108`).
13. **Komprimieren und Speichern.** `HpakWriter.cpp:690-810`, `HpakFormat.h:85-116`. Zstd Level 19 oder LZ4HC 9, optional AES-GCM, ein Frame pro Eintrag. EntryDesc 56 B, FileHeader 64 B. Größenfelder sind `uint32`. **Korrektur:** Das ist nicht nur ein Limit, sondern ein stilles Abschneiden. `HpakWriter.cpp:695` castet `hassetData.size()` ohne Prüfung. Ein Asset über 4 GiB erzeugt ein kaputtes TOC statt eines Fehlers. Zstd läuft einthreadig (`:733`), nur der Textur-Cook hat einen Thread-Pool (`:999`).
14. **Laden aus dem Pak.** `HpakReader.cpp:268-430`. Ein IO-Job liest den ganzen Eintrag in 4-MiB-Blöcken, ein Cpu-Job entschlüsselt und dekomprimiert (`ContentManager.cpp:1881`). Kein mmap (Suche `mmap|MapViewOfFile` in `HpakReader.cpp`: 0 Treffer), keine Teilreads.
15. **Async-Pipeline.** Worker lesen und splitten, der Hauptthread parst (`pollAsyncResults`, `ContentManager.cpp:1565`). Backlog-Deckel 256 MiB (`:1412`). Job-Pool: Low-Jobs höchstens Threads minus 2, Io-Lane `clamp(threads/2, 2, 4)` (`JobSystem.cpp:556-561`), zur Laufzeit änderbar (`JobSystem.cpp:783`). **Korrektur:** 16 pro Frame ist kein Standard. Der Parameter hat den Default `SIZE_MAX` (`ContentManager.h:591`). Das Spiel ruft mit 16 und 4 ms auf (`GameApplication.cpp:3466-3480`), der Editor an einer Stelle ebenso (`EditorApplication.cpp:12413`).
16. **Szene zu RenderWorld.** `RenderExtractor::extract` läuft im Backend-`Render()` auf demselben Thread, nach `OnRender` (`Application.cpp:940-966`; Metal `MetalRenderer.mm:15109`, D3D11 `D3D11Renderer.cpp:8282`, D3D12 `D3D12Renderer.cpp:14061`, Vulkan `VulkanRenderer.cpp:5666`, GL `OpenGLRenderer.cpp:13440`). Es gibt keinen Render-Thread. Transform-Propagation ist inkrementell (`TransformHierarchy.cpp:491-570`). LOD wird vorher pro Entity per Distanz gewählt (`LODSystem.cpp:96-130`). **Korrektur:** `worldError` ist nicht ungenutzt. `AutoLodApply` leitet daraus beim Anwenden die `maxDistance`-Werte ab (`LODSystem.cpp:149`, `AutoLodDialog.cpp:322`). Zur Laufzeit wird aber nur die Distanz verglichen.
17. **Objekte bauen.** Phase 1 und 2 laufen parallel in Blöcken zu 2048 (`RenderExtractor.cpp:683-905`), Phase 3 seriell. Pro Entity ein `RenderObject`. Optional `CookedStatic` (nur mit `HE_COOK_STATIC=1` oder gepacktem Szenen-Flag, `RenderExtractor.cpp:2379-2386`). Gemessen laut Doc bei 50 568 Entities auf Metal: Extract::meshes 13,6 ms, mit Cooking 7,5 ms, Transforms::scan 3,5 bis 4,2 ms (`docs/entity-cooking-cooked-static-2026-11-16.md:54-58`). Ein älteres Doc nennt 1 bis 1,5 ms (`docs/perf-audit/extract-incremental-plan-2026-10-26.md`). Die Zahlen widersprechen sich, beide unter Last gemessen. Eine saubere Messung fehlt (Schritt 2).
18. **Foliage-Extraktion.** `FoliageExtract.cpp:612-1139`. `planBuckets` läuft seriell über alle Buckets jedes Layers (`:627-656`). Randbuckets werden pro Pflanze parallel getestet. Pro Cluster ein `RenderObject` (312 B) plus `InstanceBlock` (96 B). `emit()` kopiert per `push_back(obj)` (`:798-815`). Replay greift nur bei bitidentischer Kamera (`:975-1100`).
19. **Bounds, Culling, Sortierung.** `FrameCull::refine` ersetzt Bounds durch Mesh-Bounds (24 B pro Objekt kompakt, `FrameCull.h:47-84`). `FrustumCuller` testet flach alle Objekte (`FrustumCuller.cpp:68-80`), einmal für die Kamera und einmal pro Schattenansicht (bis 3 Cascades plus 16 Local-Layer, `RenderWorld.h:138,155`). **Korrektur:** Die 2,9 ms aus dem Metal-Audit sind die Gesamtzeit für fünf Culls bei 50k Objekten, nicht pro Cull, und sie stammen aus der Zeit vor den Hebeln 5 und 7 (`docs/perf-audit/frame-parallelism-audit-2026-10-26.md:208`). Das CPU-Occlusion-Culling gibt es nur in GL und Metal und ist standardmäßig aus (`IRenderer.h:663-668`, `OcclusionCuller.h:54`). Sortierschlüssel: Mesh-UUID, dann Distanz, ohne Material (`RenderSorter.cpp:14-42`).
20. **Draw-Listen.** `GeometryPass` bildet Läufe nur aus benachbarten Einträgen mit gleichem Mesh und Material (`RenderPass.cpp:41-122`). Die Aufteilung bei 65 536 Instanzen passiert in diesem gemeinsamen Code (`RenderConstants.h:24-31`, `RenderPass.cpp:163-168`). Depth-Pässe nutzen `batchDepthRuns` (`RenderSorter.cpp:168`). Skinned Objekte umgehen Culling und Sortierung und werfen **auf keinem geprüften Backend Schatten** (`MetalRenderer.mm:9454`, `batchDepthRuns` läuft nur über `world.objects`).
21. **Mesh zur GPU.** Beim ersten Zeichnen, synchron im Draw-Loop (`resolveMesh`). Vulkan `VulkanRenderer.cpp:12306`, D3D12 `:11663`, D3D11 `:6928`, GL `:10134`, Metal `:10318`. Pro Mesh zwei Puffer. Vulkan sub-allokiert aus 64-MiB-Blöcken mit Staging-Ring von 32 MiB (`VulkanRenderer.h:1009-1010`, `VulkanUploadAlloc.h:95`). D3D12: zwei committed UPLOAD-Ressourcen. D3D11: IMMUTABLE. GL: `glBufferData` plus VAO. Metal: `newBufferWithBytes` im Shared-Modus.
22. **Pro-Pass-Instanzdaten.** 128 B `{mvp, model}` pro Instanz auf Metal, D3D11, D3D12, Vulkan (`MetalRenderer.mm:233-234`, `D3D12Renderer.cpp:136-137`, `D3D11Renderer.cpp:1383`, `VulkanRenderer.h:445-480`), 64 B auf GL (`OpenGLRenderer.cpp:4474-4498`, STREAM-Orphaning). Budget 512 MiB pro Frame-Slot, entspricht 4 194 304 Slots (`InstanceArena.h:48`). Das reicht wegen der Pässe nur für etwa 1,5 bis 2 Mio. sichtbare Pflanzen.
23. **Zeichnen.** Pro Lauf ein `drawIndexed` mit Instanzzahl, sonst pro Objekt einzeln. Ein Frame zeichnet dieselbe Geometrie bis zu 5- bis 6-mal: Schatten, GI-Prepass, SSAO, Szene/G-Buffer, Velocity (`D3D12Renderer.cpp:14631-16161`).

### 2.2 Tabelle der Datenstrukturen

| Struktur | Layout und Größe | Beleg |
|---|---|---|
| `StaticMeshAsset` (lose) | SoA: float3, float3, float2 pro Vertex = 32 B, uint32-Index 4 B, 12 B pro Dreieck. Dazu `sections`, `lods`, `lodBlobs` | `src/HE_Core/include/ContentManager/Assets.h:165-213` |
| `StaticMeshAsset` (gekocht) | `interleaved` 8 Floats pro Vertex (32 B), AABB, `cooked=true` | `Assets.h:189-197`, `HpakWriter.cpp:1126-1165` |
| `.hasset` | Header 32 B, Chunk-Kopf 12 B, Array = u64 Zähler plus Rohdaten, keine Ausrichtung | `HAsset.h:41-60` |
| MVBO | 36 B Kopf plus 32 B pro Vertex | `HpakWriter.cpp:1161-1165` |
| MSEC | u32 Anzahl, je Section u32, u32, String, UUID | `ContentManager.cpp:2954-2985` |
| MLDI / MLOD | 24 B pro Level / komplette `.hasset` pro Level | `HAsset.h:115-131` |
| `.hpak` v3 | Header 64 B, EntryDesc 56 B (u32-Größen), nach UUID sortiert | `HpakFormat.h:85-116` |
| `Meshlet` (Prototyp) | 56 B, nur im Speicher | `MeshletCull.h:23-43` |
| `RenderObject` | 312 B nach Mini-Compile des Prüfers, ohne `static_assert` im Repo, daher als nicht abgesichert behandeln | `RenderObject.h:30` |
| `InstanceBlock` | 96 B (`shared_ptr` plus 64-B-Parent) | `RenderWorld.h:292` |
| `FoliageStore` | `mat4` 64 B pro Instanz, Bucket 32 B, Grid höchstens 4 000 000 Zellen | `FoliageStore.h:20-45`, `FoliageSystem.cpp:81` |
| Instanzsatz pro Pass | 128 B (64 B auf GL) | siehe Schritt 22 |
| Per-Draw-CB (D3D12) | 160 B in 256-B-Slot, 16384 Slots **pro Ring** | `D3D12Renderer.cpp:134-135,1263` |
| `GpuMesh` | zwei Puffer pro Mesh, UUID-Hash-Map | Metal `MetalRenderer.h:213-224`, Vulkan `VulkanRenderer.h:1072` |
| G-Buffer (Vulkan, Metal) | RGBA8, RGBA16F, RGBA16F, R32F = 24 B/px plus Tiefe | `VulkanRenderer.cpp:5878-5881` |

## 3. Was jedes Backend nutzt und was es könnte

Legende: **genutzt**, **möglich ab X** (Hardware oder API erlaubt es, der Code nutzt es nicht), **nicht möglich**. Alle Min-Versionen aus der Recherche. Was die Engine nicht abfragt, ist als "ungeprüft" markiert, weil die Zielgeräte unbekannt sind.

| Feature | Metal | D3D12 | D3D11 | Vulkan | OpenGL Win/Linux | OpenGL macOS 4.1 | Software |
|---|---|---|---|---|---|---|---|
| Compute | genutzt (GI, Nebel, Partikel, `MetalRenderer.mm:20512-20532`) | genutzt, cs_5_0 (`D3D12Renderer.cpp:10883`) | genutzt, cs_5_0 (`D3D11Renderer.cpp:4300`) | genutzt (`VulkanRenderer.cpp:17545`) | genutzt ab GL 4.3, nur GI (`OpenGLRenderer.cpp:3601,7507`) | nicht möglich | nicht möglich |
| Indirect Draw | möglich ab Metal 1 (`drawIndexedPrimitives:indirectBuffer:`), 0 Treffer im Code | möglich, D3D12 Kern (`ExecuteIndirect`), 0 Treffer | möglich ab FL 11_0 (`DrawIndexedInstancedIndirect`), 0 Treffer | möglich ab 1.0, Feature `multiDrawIndirect` nicht aktiviert (`VulkanRenderer.cpp:2477-2491`) | möglich ab 4.3 (`glMultiDrawElementsIndirect`, in glad geladen, `glad.h:3185`), 0 Aufrufe | nicht möglich | nicht möglich |
| Indirect Count | möglich: ICB (Apple3) oder Indirect-Args mit GPU-Zähler (kein Count-Buffer) | möglich, `ExecuteIndirect` mit Count-Buffer | nicht möglich (kein Count-Buffer) | möglich ab 1.2 (`drawIndirectCount`), nicht aktiviert | möglich ab 4.6 (`glMultiDrawElementsIndirectCount`, `glad.h:3683`), 0 Aufrufe | nicht möglich | nicht möglich |
| GPU-Culling | möglich (Compute plus ICB/Indirect), nicht genutzt | möglich, nicht genutzt | möglich (Compute plus Indirect pro Bucket), nicht genutzt | möglich, nicht genutzt | möglich ab 4.3, nicht genutzt | nicht möglich | nicht möglich |
| Mesh Shader | möglich ab Metal 3, Apple7 (M1) | möglich ab SM6.5, `OPTIONS7` MeshShaderTier1, nie abgefragt | nicht möglich | möglich mit `VK_EXT_mesh_shader`, nie abgefragt | nur NV-Extension (`GL_NV_mesh_shader`), in glad nicht geladen | nicht möglich | nicht möglich |
| 64-Bit-Atomics | möglich: Min/Max ab Apple8 (nur macOS), voller Satz ab Apple9; M1 (Apple7) nein | möglich ab SM6.6, getypte Ressourcen brauchen `AtomicInt64OnTypedResourceSupported` (Format R32G32_UINT), Descriptor-Heap `OPTIONS11`; nie abgefragt | nicht möglich (nur Herstellerintrinsics, nicht geprüft) | Puffer: Kern 1.2 (`shaderBufferInt64Atomics`); Bilder: `VK_EXT_shader_image_atomic_int64`; nie abgefragt | nur Puffer über `GL_NV_shader_atomic_int64`, kein Bild-Pfad belegt; nicht geladen | nicht möglich | nicht möglich |
| Bindless / Argument Buffers | möglich: Argument Buffers Tier 2 ab Apple6; nur ad-hoc `gpuAddress` für GI (`MetalRenderer.mm:9650-9668`) | möglich ab SM6.6 (`ResourceDescriptorHeap`, Binding Tier 3), 0 Treffer; heute 25-Descriptor-Block pro Draw (`D3D12MaterialRootSignature.h:70`) | nicht möglich (feste Slots) | möglich ab 1.2 (Descriptor Indexing), 0 Treffer | nur `ARB_bindless_texture`, in glad nicht geladen | nicht möglich | nicht möglich |
| Async-IO / Streaming | möglich ab macOS 13 (`MTLIOCommandQueue`), 0 Treffer | möglich (DirectStorage), 0 Treffer; heute eine DIRECT-Queue, keine Copy-Queue (`D3D12Renderer.cpp:13611-13623`) | nicht möglich (nur CPU-Thread plus Upload) | möglich: Staging-Ring vorhanden (`VulkanRenderer.cpp:11261-11330`), aber nur Graphics-Queue | CPU-Thread plus `glBufferSubData`; Persistent Mapping ab 4.4 ungenutzt | nur CPU-Thread | nicht möglich |
| Raytracing | genutzt für GI (`supportsRaytracing`, `MetalRenderer.mm:9100`) | genutzt, DXR 1.1 Inline RayQuery, cs_6_5 offline (`D3D12Renderer.cpp:11398`) | nicht möglich | genutzt, ray_query plus AS (`VulkanRenderer.cpp:2382-2470`) | nicht möglich | nicht möglich | nicht möglich |

Weitere belegte Fakten zu den Backends:

- Metal: Eine Command-Queue und ein Command-Buffer pro Frame (`MetalRenderer.mm:20351`). Ob die zweite Fundstelle von `newCommandQueue` eine zweite Queue ist, wurde nicht geklärt. Kein MTLHeap, kein Parallel-Encoder, kein Fence/Event. Vertex-Pulling per Gerätezeiger ist schon im Einsatz (`MetalRenderer.mm:396-410`). Deferred-Tile-Modus mit speicherlosem G-Buffer (`:7294`, `:13742`). Shader werden zur Laufzeit aus MSL-Strings kompiliert (`:8014`).
- D3D12: FL 11_0 (`:13555`), SM5.0 per FXC, Root-Signature v1.0, nie `D3D12_FEATURE_SHADER_MODEL` abgefragt. **Korrektur:** 3 Frames in flight (`D3D12Renderer.h:18`), anders als im Metal-Doc. Draw-Ring: `k_maxDraws = 16384` gilt **pro Ring** (Szene `:7576`, SSAO `:6483`, GI `:9983`), nicht gesamt. Graph-Material-Draws belegen je bis zu 2 Slots (`:6878,7065`), die echte Kapazität liegt bei etwa 512.
- D3D11: eine Immediate-Context, keine Deferred Contexts, `Map(WRITE_DISCARD)` pro Draw (`D3D11Renderer.cpp:8790`), Instanzpuffer 8 MiB mit Deckel 65 536 pro Batch (`:5151,2834`). Device ohne Feature-Level-Array (`:8029`).
- Vulkan: Instanz-API 1.2 oder 1.0 (`VulkanRenderer.cpp:2067-2072`). Nur `tessellationShader`, `shaderInt16`, zwei Storage-Image-Features aktiviert. BDA nur für HW-RT (`:2461-2470`). Mesh-Puffer ohne `STORAGE_BUFFER` und ohne `SHADER_DEVICE_ADDRESS` (`:11142-11163`). Alle Passes sind `VkRenderPass`, keine Sekundär-Buffer, kein Dynamic Rendering. Transparente Graph-Materialien werden nicht instanziert (`:13641-13650`).
- OpenGL: Kontext 4.6 absteigend bis 4.1 (`Window.cpp:30-35`). glad ist Core 4.6 ohne Extensions (`glad.h:1-12`). Code prüft nur 4.3 und 4.0. Kein `glBufferStorage`, kein `glClipControl`.
- Software: nur UI (`SoftwareRenderer.cpp:236-268`), kein Dreiecks-Raster, keine Tiefe.

## 4. Engpässe, nach Wirkung sortiert

1. **Kein Cluster- und kein Hierarchieformat.** Meshlets nur als Tool (`MeshletCull.h:7-10`), LOD-Ebenen unabhängig (`AutoLod.cpp:308`), Culling-Einheit ist ein ganzes Objekt oder ein 32-m-Foliage-Bucket (`FoliageExtract.cpp:612-625`).
2. **Instanzdaten pro Pass neu von der CPU geschrieben**, 128 B pro Instanz und Pass, kein persistenter GPU-Puffer (`InstanceArena.h:7-12,44-52`, `MetalRenderer.mm:7849-7882`). Messbasis: 1,1 Mio. Slots bei 500k Pflanzen.
3. **Kein GPU-Culling, kein Indirect Draw, keine HZB.** CPU-Culling O(Objekte) pro Ansicht, bis zu 20 Ansichten (`FrustumCuller.cpp:68-80`, `RenderWorld.h:138,155`).
4. **Laden und Eviction.** Mesh-Parse und GPU-Upload auf dem Hauptthread (`ContentManager.cpp:183-231`, `resolveMesh` in jedem Backend), keine Upload-Budgets, keine Eviction: `unloadAsset` wird nur von Proxies, Terrain, Wasser, Seilen und dem Editor gerufen (`LandscapeHlodProxies.cpp:62-64`, `LandscapeWorldProxies.cpp:76`, `TerrainSystem.cpp:1036`), nie vom Zellen-Streaming (`CellRuntime.cpp:100-120`). `vramUsedMB/vramBudgetMB` werden nirgends gesetzt (`IRenderer.h:446`).
5. **Granularität des Ladens ist das ganze Asset** (`HpakReader.h`, kein mmap, kein Range-Read). Plus u32-Größen mit stillem Abschneiden (`HpakWriter.cpp:695`).
6. **D3D12-Meshes nur in UPLOAD-Heaps** (`D3D12Renderer.cpp:6733-6755,11627-11636`). Keine Copy-Queue, keine Placed Resources (Suchmuster `CreatePlacedResource|CreateReservedResource|D3D12_COMMAND_LIST_TYPE_COPY`: 0 Treffer).
7. **Materialmodell nicht bindless.** Vulkan: bis 35 Descriptor-Writes pro Graph-Draw, 1024 Slots (`VulkanRenderer.cpp:13186-13215`). D3D12: 25-Descriptor-Block pro Draw samt Root-Signature-Wechsel (`D3D12Renderer.cpp:15236-15399`). Eine Material-Auflösung aus einem Visibility Buffer ist so nicht ausdrückbar.
8. **Extraktion baut alles jedes Frame neu**, ohne stabile ID und ohne Delta (`RenderExtractor.cpp:2397-2525`, `meshHandle/materialHandle` nie gesetzt, Suche `\.meshHandle\s*=`: 0 Treffer). 312 B pro Objekt.
9. **Foliage-Planung ist flach O(alle Buckets) und seriell** (`FoliageExtract.cpp:627-656`), `mat4` mit 64 B pro Pflanze plus zweite 64-B-Kopie in `cachedInstances` (`FoliageSystem.cpp:290-305`). Bei 1e9 Instanzen wären das 64 GB.
10. **Importer und Packer einthreadig.** Kein Job-System, Einfügen pro Vertex, Zstd-19 seriell (`ImporterCommon.cpp:398-480`, `HpakWriter.cpp:733`). Kein `meshopt_optimize*` irgendwo (Suche: 0 Treffer). Meshopt ist nur in `HorizonImporters` gelinkt.
11. **Vertexformat fett.** 32 B fp32, uint32-Indizes, keine Quantisierung. Ziel Nanite: etwa 14,4 B pro Eingabedreieck auf der Platte (Epic-Doc). Die Engine liegt bei 28 bis 108 B.
12. **Feature-Abfrage fehlt.** Weder D3D12 (`SHADER_MODEL`, `OPTIONS7/9/11`) noch Vulkan (Feature-Chain für Int64, Indirect, Descriptor Indexing) noch Metal (nur `Apple1/2` in `MetalRenderer.mm:7294,10511`) noch GL (nur Versionsprüfung) fragen die Fähigkeiten ab, die ein GPU-Pfad braucht. Die Vulkan-Feature-Chain ist von Hand um Streamline und XeSS gebaut und fragil (`VulkanRenderer.cpp:2565-2567,2762-2772`).
13. **Schatten.** Nur CSM (1 bis 3 Cascades, `RenderExtractor.h:349`), 2048² (`RenderConstants.h:14`), 8 Lichter (`LightPacking.h:27`), höchstens 16 Local-Layer, ohne Cache. Skinned Meshes werfen keinen Schatten. Alpha-getestete Caster fehlen (Metal `MetalRenderer.mm:8715`, keine Fragment-Stufe).
14. **Single-Thread-Aufbau.** Ein Thread extrahiert und zeichnet. `RenderWorld` ist einfach gepuffert und wird in place geändert.
15. **Präzision.** Alle Matrizen sind float relativ zum Floating Origin (`FloatingOrigin.h:11-45`), Tiefe standardmäßig nicht reversed, `LESS_EQUAL` (`D3D12Renderer.cpp:2939`).

## 5. Unreal und andere Engines

Quellen sind jeweils angegeben. Werte, die der Prüfer nicht bestätigen konnte, sind markiert. Das Karis-SIGGRAPH-2021-PDF (https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf) wurde nicht direkt gelesen. Alle Karis-Zahlen stammen aus Zweitquellen und sind vor der Umsetzung zu prüfen.

| Thema | Was Unreal und andere tun | Quelle | Wir übernehmen |
|---|---|---|---|
| Cluster | Höchstens 128 Dreiecke pro Cluster; Gruppen aus 8 bis 32 Clustern (Zweitquelle) | https://www.thecandidstartup.org/2023/04/03/nanite-graphics-pipeline.html | 128 Dreiecke als Obergrenze, Gruppen vorerst 4 bis 8 wie bei Bevy |
| Bevy | 64 Vertices, 64 Dreiecke, METIS-Gruppen zu etwa 4, 1-Pixel-Fehler, R32Uint-Visibility-Buffer (26 Bit Cluster, 6 Bit Dreieck), kein SW-Raster, kein Streaming | https://jms55.github.io/posts/2024-06-09-virtual-geometry-bevy-0-14/ | Referenz für die portable 32-Bit-Stufe |
| LOD-Wahl | Cluster wird gezeichnet, wenn sein Fehler unter etwa 1 Pixel liegt und der des Elterncluster darüber; Gruppenränder gesperrt, Fehler monoton | thecandidstartup (siehe oben), Bevy-Post | Ja, auf der GPU. Fehler ab `StaticMeshAsset::Lod::worldError` ist ein Anfang |
| Offline-Build | meshoptimizer `clusterlod`/`partitionClusters`: 1,64 Mrd. Dreiecke (18,9 Mrd. instanziert), 36 GB Eingabe, 2m35s bis 3m31s auf 16 Kernen (7950X). **Korrektur:** Spitzen-RAM nach den Optimierungen etwa 45 GB, die 55 GB sind der Ausgangswert | https://zeux.io/2025/09/30/billions-of-triangles-in-minutes/ | meshoptimizer als Bibliothek in `HE_Core` oder einem neuen Cook-Modul, parallel bauen |
| Plattenformat | Durchschnitt 14,4 B pro Eingabedreieck; 128-KB-Seiten (Zweitquelle); Kandidatencluster 12 B, sichtbarer Cluster 16 B | https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-technical-details | Ziel 10 bis 20 B pro Dreieck, 64- oder 128-KB-Seiten |
| Instanzlimit | Hart 16 Mio. Nanite-Instanzen | https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-virtualized-geometry-in-unreal-engine | Eigenes Limit nach Messung; mehr Instanzen heißt hierarchische Instanzen |
| Culling | Persistenter Thread-Traverser, Zwei-Pass-Occlusion mit HZB (Pass 1 mit HZB des Vorframes, HZB neu bauen, Pass 2 für Verworfene). `r.Nanite.Culling.AdaptiveFanoutThreadBudget` Standard 6144. Feste Queue-Größen (`MaxCandidateClusters`, `MaxVisibleClusters`), Überlauf zeigt sich als fehlende Geometrie | Epic-Doc technical-details; https://trickybitsblog.github.io/2024/04/20/nanite.html | Zwei-Pass-HZB ja. Persistente Threads nicht auf allen APIs sicher (Forward-Progress), daher mehrstufiger Dispatch als Standard |
| Raster-Split | Kleine Dreiecke per Compute-Software-Raster, große per Hardware. Arm-Messung: 32 Pixel pro Kante als Schwelle am besten. **Korrektur:** Der Gewinn von HW zu HW+SW lag in der Arm-Messung bei etwa 2,5x (0,10 auf 0,04 ms, 88,6 auf 35,1 Zyklen), nicht 3 bis 4x. Der Messumfang der ms-Zahlen ist unklar | https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/mali-and-unreal-engine-s-nanite-enabling-the-future-of-mobile-graphics | SW-Raster als zweite Stufe erst nach Stufe A (nur Hardware) |
| Visibility Buffer | 64-Bit-Atomic Min/Max; Aufteilung 30 Bit Tiefe, 27 Bit Cluster, 7 Bit Dreieck (Zweitquelle, unbestätigt). **Korrektur:** "64-Bit-Atomics zwingend" stammt vom Arm-Blog, nicht aus Epics Doc | thecandidstartup, Arm | Zwei Stufen: A) 32-Bit-ID plus getrennte Tiefe (überall), B) 64-Bit (D3D12, Vulkan, Metal Apple8+/9) |
| Material | Material-ID pro Pixel in einem Tiefenpuffer; je Material ein Vollbild- oder Kachel-Quad mit Equal-Test (~20 µs pro Material im Epic-Beispiel); Attribute und Ableitungen werden im Pixel-Shader rekonstruiert | trickybitsblog; Epic-Doc | Kachelbasierte Klassifizierung. Voraussetzung: Bindless (Schritt 7) |
| Masked/Foliage | Nur Opaque und Masked, kein Translucent. WPO möglich, Cluster getrennt mit Grenzen. Epic rät von Alpha-Karten ab. UE 5.7 experimentell: Assemblies, Skinning, Voxel | https://dev.epicgames.com/documentation/en-us/unreal-engine/nanite-foliage | Bäume als Cluster-Geometrie, Wind per Skinning/Vertexanimation statt WPO, keine Alpha-Karten im Nahbereich; Impostor-Karten bleiben für Fernsicht |
| Virtual Shadow Maps | 16k virtuell, 128×128-Seiten, Clipmap-Level 6 bis 22 (etwa 64 cm bis 40 km), SMRT mit 8 Strahlen, Cache pro Seite mit Invalidierung durch Bewegung, WPO, Skinning. Mindestplattform D3D12/Vulkan, Apple M2+ | https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine | Manuelle Seitentabelle (wie das vorhandene RVT, `VulkanRenderer.cpp:9187-9330`) statt Sparse als erste Stufe |
| Streaming | Seiten bei Bedarf, GPU-Feedback, Root-Seiten immer resident, Pool per CVar. Metal `MTLIOCommandQueue` (https://developer.apple.com/videos/play/wwdc2022/10104/), D3D12 DirectStorage (https://github.com/microsoft/DirectStorage), sonst CPU-Thread plus Staging | siehe Links | Gleiche Seitengröße auf allen Backends, Transport pro Backend |
| Große Welten | World Partition: Zellgröße 12 800 cm, Ladereichweite 25 600 cm, HLOD je Ebene. LWC: Kamera-relative Weltkoordinaten, `DoubleFloat`-Emulation | https://dev.epicgames.com/documentation/en-us/unreal-engine/world-partition-in-unreal-engine, https://dev.epicgames.com/documentation/en-us/unreal-engine/large-world-coordinates-rendering-in-unreal-engine-5 | Instanzen pro Kachel mit `double`-Anker, auf der GPU kamera-relativ in float |
| Frühere GPU-getriebene Pipelines | AC Unity: 64-Dreieck-Cluster, Instanz-Culling, Cluster-Chunk-Expansion, Cluster-Culling per Kegel, Tiefenhierarchie | https://advances.realtimerendering.com/s2015/aaltonenhaar_siggraph2015_combined_final_footer_220dpi.pdf | Zeigt, dass Indirect plus Compute ohne Mesh Shader trägt |
| Mesh Shader | NVIDIA: 64 Vertices, 84 bis 124 Primitive pro Meshlet; D3D12-Grenzen 256 Vertices/Primitive, 16 KB Payload (SM6.5-Anforderung nicht aus dieser Seite belegt) | https://developer.nvidia.com/blog/using-mesh-shaders-for-professional-graphics/, https://microsoft.github.io/DirectX-Specs/d3d/MeshShader.html | Optionaler Pfad, nicht Voraussetzung. Nanite selbst braucht keinen Mesh Shader |

Nicht übernommen oder unbelegt (bitte nicht zitieren):

- "8 B/12 B Feedback pro sichtbarer Instanz" steht auf keiner der zitierten Epic-Seiten.
- Die 3- bis 4-fache SW-Raster-Beschleunigung ist im Arm-Post nicht belegt.
- Die Fortnite-VSM-Seite (https://www.unrealengine.com/en-US/tech-blog/virtual-shadow-maps-in-fortnite-battle-royale-chapter-4) ließ sich nicht laden (403). Aussagen zu Seiten-Übersetzung und Caching dort stammen nur aus Suchauszügen.
- ExecuteIndirect-Spezifikation (404), D3D11-Indirect und GL-4.3-Mindestversionen: nicht aus Quellen gelesen. Diese stehen in Abschnitt 3 als Hersteller- und API-Wissen, nicht als geprüfte Zitate.
- Metal-Feature-Tabellen: https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf (Mesh Shading Apple7, ICB Apple3, ICB mit Mesh-Draws Apple9, Argument Buffers Tier 2 Apple6, Fußnote zu 64-Bit-Atomics Apple8 nur macOS / voller Satz Apple9). Die Spaltenzuordnung der Mesh-Grid-Limits wurde nicht geprüft.

## 6. Was das für die Schritte 2 bis 12 heißt

Die Reihenfolge 2 bis 12 bleibt. Die Analyse zeigt aber zwei Abhängigkeiten, die Schritt 3 erweitern: Feature-Abfrage und Geometrie-Pool gehören dorthin, damit Schritt 4 (Culling) überhaupt Daten findet. Die Prüfbefehle gehen davon aus, dass die Tests wie bestehende Dateien `tests/test_*.cpp` über `ctest -R <Filter>` laufen. Das konkrete Build-Target ist offen (Abschnitt 7).

### Schritt 2: Messlatte

- **Dateien:** `src/HE_Core/include/Diagnostics/EngineProfiler.h:113-141` (`meshStreamCounters`), `src/HE_Core/include/Renderer/IRenderer.h:446` (`vramUsedMB` nie gesetzt), `docs/perf-audit/`, neues Szenenverzeichnis unter `tests/` oder `Assets/`.
- **Vorgehen:** Drei Stress-Szenen: (a) 1 Mio. Instanzen eines 10k-Dreiecks-Baums, (b) ein Scan-Mesh mit 20 bis 50 Mio. Dreiecken, (c) Kachel-Landschaft mit Foliage. Pro Frame messen: CPU (`Extract::meshes`, `Extract::foliage`, `Transforms::scan`, Cull, Sort, Encode), GPU pro Pass (Vulkan `VulkanRenderer.cpp:21891-21960`, Metal Counter-Sample `:21363`, D3D12 Timestamps), VRAM, Upload-Bytes. Für alle fünf Backends dieselbe Szene und dieselben Kamerapfade. Der Software-Renderer entfällt, weil er keine 3D-Szene zeichnet.
- **Je Backend:** Metal, D3D12, D3D11, Vulkan, GL jeweils die vorhandene Zeitmessung anschließen. `vramUsedMB` mit `VK_EXT_memory_budget`, DXGI `QueryVideoMemoryInfo` (D3D11 `D3D11Renderer.cpp:10669`), Metal `recommendedMaxWorkingSetSize` (`MetalRenderer.mm:136`), `GL_NVX_gpu_memory_info` füllen.
- **Risiken:** Die vorhandenen Zahlen (13,6 gegen 1 bis 1,5 ms) widersprechen sich. GPU-Zeitmarken im Profiler-Modus erzwingen Pipeline-Drains (`D3D12Renderer.cpp:16662-16666`). Messung unter Last verfälscht.
- **Abnahme:** Ein Befehl erzeugt pro Backend und Szene eine CSV mit CPU-ms je Phase, GPU-ms je Pass, VRAM, Drawcalls, Instanzen. Zweimal laufen ergibt Abweichung unter 5 Prozent. Die Basiswerte werden als Datei ins Repo gelegt (`docs/perf-audit/`).

### Schritt 3: GPU-Szenendaten, Geometrie-Pool, Feature-Abfrage

- **Dateien:** `src/HE_Core/include/Renderer/IRenderer.h:267-381` (Capabilities), `VulkanRenderer.cpp:2067-2112,2382-2780,11081-11163,11615-11640`, `D3D12Renderer.cpp:6733,11627,13555,13611`, `D3D11Renderer.cpp:5354-5372`, `MetalRenderer.mm:7181-7340,10318-10399`, `OpenGLRenderer.cpp:3595-3640,10134-10260`, `src/HE_Rendering/include/HorizonRendering/InstanceArena.h`, `RenderObject.h`, `RenderWorld.h`, `RenderExtractor.cpp`, `TransformHierarchy.cpp:531-560`, `CookedStatic.h`.
- **Vorgehen:**
  1. Eine Capability-Struktur (Indirect, Indirect Count, Int64-Atomics Puffer/Bild, Bindless, Mesh Shader, Speicherbudget) in `IRenderer::Capabilities`. Jedes Backend füllt sie aus echten Abfragen.
  2. Persistenter Instanzpuffer auf der GPU (Modellmatrix, vorherige Matrix, Bounds, Mesh-ID, Material-ID, Flags; etwa 96 bis 128 B), nur Dirty-Bereiche per Upload-Ring. Quelle der Deltas: `propagateTransforms`-Flagged-Liste, `structureEpoch`, `contentEpoch`. Prüfmodus (`HE_EXTRACT_VERIFY`, vorgesehen in `docs/perf-audit/extract-incremental-plan-2026-10-26.md`) vergleicht gegen den vollen Walk, weil direkte Komponenten-Writes kein Signal auslösen.
  3. Globaler Mesh-Pool: große Vertex/Index-Puffer, Mesh-IDs statt UUID-Hash (`meshHandle/materialHandle` sind tot und können dafür dienen). Metal: MTLHeap mit Private-Puffern plus Blit. D3D12: DEFAULT-Heap, Placed Resources, Upload-Ring plus `CopyBufferRegion`, Copy-Queue. Vulkan: Pool mit `STORAGE_BUFFER | SHADER_DEVICE_ADDRESS | VERTEX | INDEX | INDIRECT`, Memory-Allocate-Flags. D3D11: Default-Puffer plus SRV. GL: SSBO ab 4.3 plus `glBufferStorage` ab 4.4.
  4. Zellen-Unload gibt Meshes frei (Referenzzählung pro Zelle über `collectAssetRefs`, `SceneSystems.cpp:272`).
- **Je Backend:** Alle fünf bekommen den Pool. macOS-GL 4.1 und D3D11 ohne Bindless halten den alten Pfad als Fallback und verwenden nur den Dirty-Upload.
- **Risiken:** `getStaticMesh` liefert unpinned Rohzeiger (`ContentManager.cpp`), Unload kann Zeiger ungültig machen. `RenderObject` wird von allen Backends gelesen, jede Änderung zieht fünf Dateien. `tests/test_foliage_cluster.cpp` liest Backend-Quellen, um handgeschriebene Bounds-Berechnung zu verbieten. Floating Origin verschiebt jede Matrix (`FloatingOrigin.h`).
- **Abnahme:** Ein Frame ohne Szenenänderung lädt 0 Byte Instanzdaten hoch. `meshUploadBytes` pro Frame nach Teleport unter Budget. Im Prüfmodus sind Delta-Tabelle und Voll-Extrakt bitgleich über 1000 Frames. `ctest -R "cooked_static|foliage_cluster|foliage_lod|vulkan_upload_alloc"` grün. Pixel-A/B gegen das Referenzbild (`scripts/perf/frame_pixel_ab.sh`, Windows: `frame_pixel_ab_win.ps1`; geprüft: beide existieren).

### Schritt 4: GPU-Culling und Indirect Draw in allen Pässen

- **Dateien:** `FrameCull.cpp/.h`, `FrustumCuller.cpp`, `RenderSorter.cpp`, `RenderPass.cpp:41-296`, `CommandBuffer.h`, `OcclusionCuller.cpp`, `MetalRenderer.mm:8819-9075,19780-20224`, `D3D12Renderer.cpp:14631-15568`, `VulkanRenderer.cpp:10930-11060,13517-13645`, `OpenGLRenderer.cpp:13520-13705`, `D3D11Renderer.cpp:8396-8430,9672-9730`.
- **Vorgehen:** Compute-Kernel pro Ansicht: Frustum, dann Hi-Z (Zwei-Pass mit Tiefe des Vorframes), schreibt kompaktierte Instanzliste und Indirect-Argumente. Alle Pässe (Kamera, jede Cascade, Local-Layer, SSAO, GI-Prepass, Velocity) verwenden dieselbe Maschinerie. Vulkan: `multiDrawIndirect`, `drawIndirectFirstInstance`, `drawIndirectCount` aktivieren, `vkCmdDrawIndexedIndirectCount`. D3D12: Command-Signature plus `ExecuteIndirect` mit Count-Buffer. Metal: Indirect-Args oder ICB. D3D11: ein `DrawIndexedInstancedIndirect` pro Mesh-Bucket mit GPU-Args (kein Count-Buffer). GL ab 4.3: `glMultiDrawElementsIndirect` (4.6 mit Count). Skinned Objekte erhalten einen eigenen Schattenpfad.
- **Je Backend:** Metal, D3D12, Vulkan, D3D11, GL-4.3+ bekommen den GPU-Pfad. macOS-GL 4.1 und Software bleiben auf `RenderSorter`/`GeometryPass`. Dieser CPU-Pfad bleibt als Referenz und A/B-Orakel (Schalter wie `HE_INSTANCE_SPANS`).
- **Risiken:** Hand-Barrieren in Vulkan (Compute zu Indirect) und D3D12 (`ResourceBarrier`-Legacy). Pipeline-Cache für viele neue Compute-PSOs auf Metal (`MTLBinaryArchive`-Serialisierung stürzt laut Code auf macOS 26+ ab, `MetalRenderer.mm:15334`, nicht verifiziert). Masked-Materialien im Schatten (Metal hat keine Fragmentstufe). Der Draw-Ring von D3D12 mit 16384 Slots pro Ring entfällt für den GPU-Pfad.
- **Abnahme:** Sichtbare Pixel gleich dem CPU-Pfad bis auf Rundung (Bildvergleich). CPU-Zeit für Cull plus Sort plus Draw-Listen in Szene (a) sinkt um mindestens Faktor 5 gegenüber der Basis aus Schritt 2. Auf allen GPU-Backends null `noteDrawRingFull`-Warnungen in der Stress-Szene. `ctest -R "culling|foliage_cluster"` grün.

### Schritt 5: Cluster-Build offline und Format

- **Dateien:** `src/HE_Tools/src/MeshSimplify/MeshletCull.cpp/.h`, `MeshSimplifier.cpp:50-156`, `AutoLod.cpp`, `HAsset.h` (neue Chunks), `Assets.h:165-213`, `ContentManager.cpp:183-231,2263-2312`, `HpakWriter.cpp:816-866,1092-1166,690-810`, `HpakFormat.h`, `src/HE_Tools/CMakeLists.txt:47`, `CMakeLists.txt:174-188`, `tests/test_meshlet_cull.cpp`.
- **Vorgehen:** Neuer Cook-Schritt aus der losen SoA-Quelle (nicht aus MVBO, das ist schon unumkehrbar): Welding, `meshopt_optimizeVertexCache/Fetch`, Cluster mit höchstens 128 Dreiecken, Gruppen, Gruppen-Vereinfachung mit gesperrten Rändern (die UV-Naht-Sperren aus `MeshSimplifier.cpp:50-73` weiterverwenden), Fehler- und Elternkugel pro Cluster, gemeinsamer Quantisierungsexponent, DAG bis zur Wurzel. Neue optionale Tail-Chunks (kein Versionssprung). Vertex quantisiert (Position 16 Bit relativ zur Cluster-Box, oktaedrische Normale, UV 16 Bit), lokale Indizes 8 Bit, Material pro Cluster (Cluster werden pro Section gebaut). Seiten fester Größe (64 oder 128 KB) mit 16-B-Ausrichtung. Importer parallelisieren (Job-System, `reserve`), `u32`-Größen im Pak weiten oder mit Fehler absichern (`HpakWriter.cpp:695`). meshoptimizer muss in `HE_Core` verlinkt werden oder die Dekodierung entsteht von Hand. Foliage und Kleinstmeshes behalten Auto-LOD und Impostor.
- **Je Backend:** Das Format ist backend-neutral. Die GPU-Dekodierung wird in MSL, HLSL und GLSL/Vulkan je einmal geschrieben. macOS-GL 4.1 und Software lesen weiter MVBO (das bleibt als Fallback-Chunk erhalten).
- **Risiken:** Der Prüfer fand `EXT_meshopt_compression` ungedeckt. Determinismus des Builds. RAM-Spitze bei Scans (Referenz zeux 45 GB für 1,64 Mrd. Dreiecke). Das Cook-Ergebnis ist nicht rückwärts nutzbar für AutoLod. Rückwärtskompatibilität: alte Paks bleiben lesbar, weil neue Chunks optional sind.
- **Abnahme:** Round-Trip-Test: Cluster-Datei dekodiert zu Geometrie, die alle Quelldreiecke von LOD0 enthält. Monotoner Fehler im ganzen DAG (Test). Größe höchstens 20 B pro Eingabedreieck vor Zstd auf einem 1-Mio.-Dreiecke-Testmesh. Build-Zeit eines 10-Mio.-Dreiecke-Meshes unter 60 s auf 16 Kernen (Zielwert, aus zeux abgeleitet, nicht garantiert). `ctest -R "meshlet|cluster"` grün.

### Schritt 6: Cluster-LOD zur Laufzeit

- **Dateien:** `LODSystem.cpp:22-130`, `LODComponent.h:19`, `FoliageExtract.cpp`, neue Compute-Shader unter `src/HE_Rendering/shaders/` plus MSL/HLSL, Backend-Dateien wie Schritt 4.
- **Vorgehen:** GPU-Traversal der Cluster-Hierarchie, Auswahl nach projiziertem Fehler unter 1 Pixel (Epic/Bevy-Regel), Ausgabe: Liste sichtbarer Cluster. Zeichnen per Indirect, die Geometrie kommt aus dem Pool (Schritt 3). Erste Stufe: mehrstufiger Dispatch (Instanz-Cull, Knoten-Traversal, Cluster-Cull), nicht persistente Threads. Warteschlangen fest dimensioniert und mit Überlaufzähler. Mesh Shader als optionaler Pfad (Metal Apple7+, D3D12 SM6.5, Vulkan EXT).
- **Je Backend:** Metal, D3D12, Vulkan: volle Auswahl. D3D11 und GL 4.3+: Compute plus Indirect, kein Mesh Shader. macOS-GL und Software: weiter das diskrete LOD aus `LODSystem`.
- **Risiken:** Risse zwischen Gruppen bei falscher Sperrung. Queue-Überlauf zeigt sich als verschwindende Geometrie. Alpha-getestetes Laub braucht eine eigene Regel. Fade zwischen LODs, die bisherige CPU-Matrixskalierung (`FoliageExtract.cpp:337-340`), muss in den Shader.
- **Abnahme:** Nicht mehr als 1 Pixel Fehlerabweichung zur Quelle bei festem Kamerapfad (Bildmetrik gegen LOD0). Kein Überlauf der Queues in der Stress-Szene (Zähler 0). Dreieckszahl im Raster proportional zur Pixelzahl, nicht zur Szenengröße (Messung aus Schritt 2).

### Schritt 7: Visibility Buffer und Software-Raster

- **Dateien:** `MetalRenderer.mm:13723,18675,19780`, `D3D12Renderer.cpp:15625`, `VulkanRenderer.cpp:5878-6460,13743`, `OpenGLRenderer.cpp`, `src/HE_Rendering/src/material/MaterialShaderLibrary.cpp`, Material-Shader-Pipeline (`HAVE_SHADERC`).
- **Vorgehen:** Stufe A (alle GPU-Backends mit Indirect): Hardware-Raster schreibt `R32Uint` (Cluster plus Dreieck), Tiefe getrennt. Stufe B (D3D12 SM6.6 mit Caps, Vulkan mit Int64-Bild-Atomics, Metal Apple8 macOS Min/Max oder Apple9): Compute-SW-Raster für kleine Dreiecke mit 64-Bit-Atomic-Min. Material-Auflösung einmal pro Pixel: Material-ID-Tiefe plus kachelweise Klassifizierung. Dafür braucht es Bindless (Vulkan Descriptor Indexing, D3D12 `ResourceDescriptorHeap`, Metal Argument Buffers Tier 2) und eine Material-Tabelle auf der GPU. Der Material-Graph-Compiler muss einen Einstieg "aus Visibility rekonstruieren" erzeugen. Velocity, SSAO, SSR, Decals und TAA lesen heute G-Buffer oder Tiefe und brauchen eine Auflösung dorthin.
- **Je Backend:** D3D12: Stufe B über R32G32_UINT-Typed-UAV oder Root-Descriptor-Puffer. Vulkan: Bild-Atomics falls vorhanden, sonst Stufe A. Metal: Stufe B auf M2/M3 und neuer, M1 bleibt bei A. D3D11 und GL: Stufe A mit Puffer (GL nur auf NVIDIA mit Puffer-Atomics, nicht für Bilder belegt), sonst klassischer G-Buffer-Pfad. Software-Backend bleibt außen vor.
- **Risiken:** Der Epic-Text nennt 64-Bit-Atomics nicht als zwingend (Arm-Aussage). Material-Passkosten wachsen mit Materialzahl mal Bildfläche. Graph-Materialien mit Alpha oder WPO brauchen Sonderwege.
- **Abnahme:** Stufe A und klassischer Pfad liefern in der Testszene nach Material-Auflösung dasselbe Bild bis auf Rundung. Auf Zielhardware bringt Stufe B messbar weniger GPU-ms in Szene (b) als Stufe A. Capability-Flags entscheiden zur Laufzeit, kein Absturz bei fehlendem Feature.

### Schritt 8: Virtual Shadow Maps

- **Dateien:** `RenderExtractor.cpp:1932-2163`, `RenderWorld.h:101-170`, `RenderConstants.h:14`, `MetalRenderer.mm:8678-9075`, `VulkanRenderer.cpp:5081-5316,10827-11080,9187-9330` (RVT-Vorbild), `D3D12Renderer.cpp:1688,14649`.
- **Vorgehen:** Physischer Seitenpool plus Seitentabelle (manuell zuerst; Sparse später), 128×128-Seiten, Markierung aus dem Tiefenpuffer, Rendern der Seiten mit derselben Cluster-Pipeline, Cache pro Seite mit Invalidierung (Lichtbewegung, bewegte Caster, Skinning). Der Extraktor liefert Sonnenrichtung, Kamera und eine Dirty-Kachelliste. Filter zunächst PCF, SMRT später.
- **Je Backend:** Metal, D3D12, Vulkan. D3D11 und GL behalten CSM. Metal-Mindestplattform nach Epic M2+.
- **Risiken:** Ohne Nanite-artige Geometrie schlecht (Epic selbst). WPO und Skinning invalidieren jeden Frame. Skinned Meshes werfen heute keinen Schatten, das muss vorher gelöst sein.
- **Abnahme:** Gleiche Schattenqualität wie CSM 2048² bei gleicher oder kleinerer GPU-Zeit in Szene (a). Bei ruhender Szene werden 0 Seiten neu gerendert (Zähler). Sonnenwinkelwechsel invalidiert nur die betroffenen Seiten.

### Schritt 9: Cluster-Streaming

- **Dateien:** `ContentManager.cpp:1230-1700,3324`, `HpakReader.cpp:268-430`, `HpakWriter.cpp`, `HpakFormat.h:58-83` (`kFlagBlockFramed` reserviert), `JobSystem.cpp:556-561,783`, `LandscapeStore.h:44-57`, `LandscapeAtlas.h`, `GPUMemoryAllocator.cpp`, `StreamingDebugView.cpp`, `CellRuntime.cpp:100-120`.
- **Vorgehen:** Seiten als eigene Pak-Einträge (UUID abgeleitet wie `MeshBakePass::derivedId`, `MeshBakePass.cpp:30-36`) oder Teilreads mit Block-Framing. Pro Seite ein Hash. Seitenpool in einem großen GPU-Puffer mit Freiliste, LRU-Eviction und Byte-Budget, Vorbild `LandscapeStore`/`LandscapeAtlas` (Budget 350 MiB, 32 in flight, 8 Uploads pro Frame). GPU-Feedback: ein Anfrage-Puffer aus der Culling-Phase, Muster `BeginRvtFeedbackFrame` (`MetalRenderer.mm:13105-13147`). Transport pro Backend: Metal `MTLIOCommandQueue`, D3D12 DirectStorage plus Copy-Queue, Vulkan Staging-Ring (ggf. Transfer-Queue), D3D11/GL CPU-Thread. Mesh-Parse von Hauptthread auf Worker (`readStaticMeshChunks` ist schon `const Reader&`; nur SlotMap-Insert und `expandFrontier` bleiben auf Main). Eigene Io-Lane für das Streaming, Limit anheben. Pak-Größenfelder auf u64 oder Seiten klein halten, Guard bei `HpakWriter.cpp:695`.
- **Je Backend:** Alle GPU-Backends. Metal und D3D12 mit nativem IO, die anderen mit Worker-Thread.
- **Risiken:** Seitenanfragen sind viele kleine Reads, der Job-Overhead pro Asset (`std::function`, `shared_ptr`) wäre zu hoch. `getStaticMesh` ohne Pin. Wurzelseiten müssen immer resident sein. Vulkan-Frei-Liste für laufende Frames muss verallgemeinert werden (`VulkanRenderer.cpp:12157-12215`).
- **Abnahme:** Reise durch die Welt: GPU-Speicher bleibt unter dem Budget, `evictions > 0`, keine Löcher im Bild nach Einschwingzeit (Zähler fehlender Cluster 0). Hauptthread-Zeit für Streaming im 4-ms-Budget. Test mit künstlicher Seitenverzögerung zeigt gröbere Cluster statt Löchern.

### Schritt 10: Foliage und Landscape im neuen Pfad

- **Dateien:** `FoliageExtract.cpp:392-1139`, `FoliageSystem.cpp:88-373`, `FoliageStore.h`, `LandscapeWorldProxies.cpp:100-160`, `LandscapeHlodProxies.cpp`, `MetalLandscape.mm`, `VulkanLandscape.cpp:779-806`, `OpenGLLandscape.cpp:403-425`, `D3D12Landscape.cpp:815-911`, `LandscapeD3D.h`.
- **Vorgehen:** `FoliageStore` einmal auf die GPU (unveränderlich, per `shared_ptr`-Identität). Pro Pflanze 16 B statt 64 B (Position, Gier, Skalierung), Matrix im Shader. `cachedInstances` nur im Editor. Culling, Pflanzen-LOD und Hysterese auf der GPU (Hysterese ohne Pro-Pflanze-Byte, zustandslos nach Distanz). Fade im Shader. Der CPU-Extraktor liefert nur einen Eintrag pro Kachel und Layer. Terrain-Patches per Indirect (aktuell 1 bis 4 Draws pro Patch). Mehr Bäume als Cluster-Geometrie, Fernsicht über Impostor. Hierarchie (Quadtree) über Buckets als CPU-Fallback, damit `planBuckets` nicht O(alle Buckets) bleibt.
- **Je Backend:** GPU-Pfad auf Metal, D3D12, Vulkan, D3D11 (Compute plus Indirect), GL 4.3+. CPU-Quadtree-Fallback für macOS-GL.
- **Risiken:** Bit-Exaktheit von `world(i)` ist heute eine dokumentierte Invariante (`RenderWorld.h`), Pixel-A/B nötig. Foliage-Cluster sind heute aus dem GI-Aufbau ausgeschlossen (`MetalRenderer.mm:9480`), das Schattenbild verlässt sich auf Cascades.
- **Abnahme:** Ein Frame mit 1 Mio. Pflanzen braucht 0 CPU-Matrixschreibvorgänge pro Pass. Speicher pro Pflanze höchstens 16 B im GPU-Store. `ctest -R "foliage_lod|foliage_cluster"` grün, Pixel-A/B im Rahmen der Rundung.

### Schritt 11: Große Welten

- **Dateien:** `FloatingOrigin.h:11-45`, `TransformHierarchy.h:70-77`, `RenderWorld.h:555` (`worldOrigin`), `RenderExtractor.cpp:219-260`, `D3D12Renderer.cpp:2939`, Tiefen-Setup aller Backends, `LandscapeStore.h`.
- **Vorgehen:** Instanz-Anker pro Kachel in `double`, GPU-Instanzen kamera-relativ in float (Muster Epic LWC "Translated World Space"). Origin-Verschiebung ändert nur den Kamera-Offset in einem Uniform, nicht jede Instanz. Reversed-Z mit Float-Tiefe in allen Backends (D3D12 `LESS_EQUAL` nur in einigen PSOs, kein GREATER vorhanden). GL braucht dafür `glClipControl` (4.5, ungenutzt). Cluster-Fehlerkugeln in Kamera-Nähe in float, Bounds pro Instanz mit Anker.
- **Je Backend:** Alle. macOS-GL 4.1 hat kein `glClipControl`, bleibt bei Standard-Z mit größeren Near-Werten.
- **Risiken:** Jede Stelle mit Tiefenannahme (SSAO, Fog, TAA, Decals, Landscape). Visibility-Buffer-Tiefe muss mit Reversed-Z zusammenpassen.
- **Abnahme:** Test in 100 km und 1000 km Abstand vom Ursprung: kein sichtbares Zittern bei 1 cm Kamerabewegung (Bildvergleich über Frames). Origin-Verschiebung kostet unter 1 ms (Messung).

### Schritt 12: Tools, Debug, Qualität, Doku, Abschlussmessung

- **Dateien:** `src/HE_Editor/StreamingDebugView.cpp`, `ProfilerPanel`, `EngineProfiler.h`, `IRenderer.h` (Capability-Flag), `docs/`.
- **Vorgehen:** Debug-Ansichten: Cluster-Farben, LOD-Stufe, Overdraw, Seitenbelegung, HZB, VSM-Seiten, Queue-Füllstände. Qualitätsstufen (Fehlerschwelle, Pool-Größe, SW-Raster ein/aus). Editor-Import mit Cluster-Build und Fortschritt. Doku und Wiederholung der Schritt-2-Messung auf allen Backends. Dokumentation der CPU-Fallbacks (macOS-GL 4.1, Software).
- **Je Backend:** Alle. Software-Backend: Hinweis in der Doku, dass es keine 3D-Szene zeichnet.
- **Risiken:** Tooling vergrößert den Scope. Vorher festlegen, welche Ansichten Pflicht sind.
- **Abnahme:** Abschlussbericht mit Tabelle Vorher/Nachher je Backend und Szene (CPU-ms, GPU-ms, VRAM, Drawcalls). Jedes Backend läuft die Stress-Szenen ohne Fehlerlog durch. Die Feature-Matrix aus Abschnitt 3 wird mit echten Abfrageergebnissen ersetzt.

## 7. Offene Fragen

1. Welche Zielhardware zählt? Die Engine fragt keine Feature-Stufen ab, daher sind Int64-Atomics, Indirect Count, Mesh Shader, Descriptor Indexing auf den Zielgeräten unbekannt. Ein Einmal-Log pro Backend ist der billigste nächste Schritt.
2. Mindest-Vulkan-Version: 1.2 oder 1.3 verlangen? (Descriptor Indexing, `drawIndirectCount`, BDA, Timeline-Semaphore sind Kern 1.2.) XeSS fordert schon 1.3 (`VulkanRenderer.cpp:2104-2111`). Ist Vulkan auf macOS (MoltenVK) Ziel, oder ist Metal der einzige Apple-Pfad?
3. Soll OpenGL auf Windows/Linux eine GPU-getriebene Stufe (4.3+) bekommen oder eingefroren werden? Das entscheidet auch, ob glad mit Extensions neu erzeugt wird.
4. D3D11: GPU-Culling mit Indirect pro Bucket ist möglich, aber ohne Count-Buffer und ohne SM6. Lohnt der Aufwand, oder bleibt D3D11 beim CPU-Pfad?
5. Ist das UPLOAD-Heap-Mesh in D3D12 Absicht (integrierte GPU) oder unfertig? Die Architektur (UMA, ReBAR) wird nie abgefragt.
6. Wie teuer ist der Hauptthread beim Parse wirklich (kein Messwert, `docs/world-streaming-baseline-2026-10-06.md` und `docs/entity-cooking-streaming-2026-11-17.md` wurden nicht gelesen)? Wie groß sind Mesh-Bytes pro Zelle in den Zielwelten?
7. Zählt der Importer-Eingang auch skinned Meshes für den Cluster-Pfad? `cookForPack` lässt sie unverändert (`HpakWriter.cpp:1108`), Schatten fehlen heute.
8. Material-Graph-Compiler: kann er indizierte Texturen und einen "aus Visibility-Buffer"-Einstieg erzeugen? Nicht geprüft.
9. Der Standard-Render-Pfad ist Forward (`IRenderer.h:1325`), Deferred ist optional. Ein Visibility-Buffer-Pfad ersetzt beide. Soll Forward für Transparenz bleiben (ja, bei Nanite gilt: nur Opaque und Masked)?
10. Wie sehen Draco/`EXT_meshopt_compression`-Importe aus: Fehler oder Müll? Ungetestet.
11. ~~Welche Test- und Build-Befehle gelten?~~ Geprüft: `tests/CMakeLists.txt:1737` legt pro Testdatei einen ctest-Eintrag an (`he_tests --source-file=*<name>`), `ctest -R <Dateistamm>` gilt also. `scripts/perf/frame_pixel_ab.sh` und `frame_pixel_ab_win.ps1` existieren.
12. Gibt es einen Render-Thread in einer ausgelieferten Konfiguration? Die Backend-Kommentare sagen nein, `Application.cpp:66,96` wurde nicht gelesen.
13. Die Metal-Spalten der Mesh-Grid-Limits, die ExecuteIndirect-Spezifikation und GL-Mindestversionen für Indirect Count wurden nicht aus Primärquellen gelesen.
14. Vorsicht bei Metal-Binärarchiven: der Code behauptet einen Absturz von `serializeToURL` auf macOS 26+ (`MetalRenderer.mm:15334`). Nicht verifiziert, aber relevant für viele neue Compute-Pipelines.

## 8. Nachtrag: Lücken laut Prüfer und neue Reihenfolge

Ein eigener Prüf-Agent hat Abschnitt 1 bis 7 gegen den Code gelesen. Die wichtigste Folgerung: Der Plan oben behandelt "ein Mesh = ein RenderObject auf der GPU". Dieselbe Geometrie lesen aber mindestens sieben weitere Verbraucher, und zwei Schritte stehen in der falschen Reihenfolge. Drei Aussagen habe ich selbst nachgeprüft (Stand 2026-12-08): `particleBatches` kommt nur in GL und Metal vor (je 4 Treffer, 0 in Vulkan, D3D12, D3D11). Kein Backend nutzt einen GREATER-Tiefenvergleich (0 Treffer). `InvalidateMesh(` hat außerhalb der Backends rund 20 Fundstellen (der Prüfer zählte 17 echte Aufrufe). Kein Backend nutzt Indirect Draw, Mesh Shader, HZB oder Bindless (Suche über `src` ohne Vendor-Code); einziger Treffer ist `descriptorIndexing` in der DLSS-Anforderungsprüfung (`VulkanRenderer.cpp:2600`), nicht im Renderpfad. `FrameUploadRing`/`GPUMemoryAllocator` nutzt nur Metal.

### 8.1 Verbraucher und Pfade, die der Plan übersehen hat

| # | Lücke | Belege | Folge für den Plan |
|---|---|---|---|
| A1 | GI-Raytracing braucht Float-Dreiecke in voller Auflösung. Vulkan, D3D12, D3D11 und GL bauen die BLAS auf der CPU aus `StaticMeshAsset`. Metal baut sie aus den GPU-Puffern und baut die TLAS jedes Frame neu. | `GiBlasStore.h`, `VulkanRenderer.cpp:15701-15720`, `D3D12Renderer.cpp:9356,11492-11616`, `MetalRenderer.mm:9470-9500,9575-9625` | Der Pool (Schritt 5 neu) darf die Metal-BLAS-Quelle nicht brechen. Cluster-Format und Streaming brauchen eine GI-Quelle: LOD0 resident oder ein GI-Proxy-Mesh. `GiBlasStore::erase` gehört in den Zellen-Unload. |
| A2 | Picking, Drag-and-Drop und Vertex-Snap lesen CPU-Dreiecke. | `ScenePick.cpp:35,119`, `ViewportPanel.cpp:286-300,1538,1637` | Die CPU-Geometrie bleibt Pflicht im Editor. |
| A3 | Physik (Collider aus LOD0), Navigation, CPU-Occlusion und HLOD-Baker lesen `getStaticMesh`. | `PhysicsWorld.cpp:1095-1113`, `NavigationSystem.cpp:140-150`, `OcclusionCuller.cpp:179,288`, `LandscapeHlodBaker.cpp:60,120` | Eviction nur über Pins. `acquireStaticMesh`/`isPinned` (`ContentManager.h:679-694`) existieren, `unloadAsset` verweigert gepinnte Assets (`ContentManager.cpp:3324`). Die Aussage "unpinned Rohzeiger" in Abschnitt 4 ist zu pauschal: `getStaticMesh` ist ungepinnt, `acquireStaticMesh` nicht. |
| A4 | Laufzeit-Meshes mit häufigem `InvalidateMesh`: Terrain-Chunks, Wasser, Seile, HLOD-Proxies. | `IRenderer.h:1227`, `TerrainSystem.cpp` (9 Stellen), `WaterSurface.cpp:117,304`, `RopeTrailSystem.cpp:350`; D3D12-Warnung `D3D12Renderer.cpp:6071` | Der Pool braucht Ersetzen, Freigeben und Kompaktieren. |
| A5 | Die Landscape ist ein eigener Geometriepfad (Heightmap-Atlas) mit fünf Pass-Bits pro Backend, dazu RVT als Szenen-Renderer. | `LandscapeRenderFrame.h`, `IRenderer.h:30-35,64,318-330` | Visibility Buffer, VSM und Culling müssen die Landscape in jedem Pass mitnehmen. RVT muss gegen den neuen Pfad weiterlaufen. |
| A6 | Skinned Meshes haben eigene Assets, Puffer, Drawlisten und Bone-Uniforms, sind außerhalb von Culling, Instanzierung, LOD und GI und werfen keinen Schatten. | `Assets.h:224-241`, `CommandBuffer.h:125-129`, `D3D12Renderer.cpp:18475`, `OpenGLRenderer.cpp:4723-4752` | Eigener Schritt vor VSM. |
| A7 | Translucent wird CPU-sortiert vorwärts gezeichnet. Partikel haben den GPU-Instanzpfad nur in GL und Metal, Vulkan/D3D12/D3D11 erzeugen ein RenderObject pro Partikel. Ribbons haben CPU-Vertices pro Frame. Decals haben in Vulkan einen eigenen Tiefen-Vorpass. | `RenderSorter.cpp:145-154`, `RenderWorld.h:172-260`, `OpenGLRenderer.cpp:4529,15716`, `MetalRenderer.mm:7234`, `VulkanRenderer.cpp:5660-5765` | GPU-Pfad nur für opak und masked. Translucent bleibt CPU. Partikel-Gleichstand als eigener Schritt. |
| A8 | Materialien: WPO und Tessellation lassen sich nicht in Cluster ausdrücken. Gepackte Materialien haben keinen Graphen mehr, die G-Buffer-Variante steht im MTRL-Tail. Metal-Schatten hat keine Fragmentstufe für Masked. | `Assets.h:366-385`, `MaterialShaderBake.cpp:53`, `VulkanRenderer.cpp:2473-2483`, `MetalRenderer.mm:8715` | WPO/Tessellation bleiben im klassischen Pfad (Bounds-Padding). Der Visibility-Resolve-Einstieg muss beim Cook in den MTRL-Tail. Masked-Cluster brauchen einen Fragmentpfad im Schatten. |
| A9 | Pro-Objekt-Zustand über 96–128 B: Sections, `paramOverride` (bis 256 B), Tint, Weightmap, `shadowMeshAssetId`. | `RenderObject.h` | Instanzpuffer plus Parameter- und Section-Tabelle, sonst bricht der Material-Override pro Entity. |

### 8.2 Falsche oder unvollständige Aussagen

- **Fünf Registry-Walks pro Frame** (Cascades, Decal-Vorpass, GI, SSAO, Szene), aufgefangen durch `RenderExtractor::FrameScope` (`VulkanRenderer.cpp:520-532`). Dazu eine dritte 64-B-Matrixkopie pro Pflanze (`instanceWorldMatrices`, `RenderWorld.h:355-365`).
- **Mehrere Views:** bis zu vier Editor-Viewports (`kWorldPreviewSlots = 4`) mit eigener Welt, Material-, Partikel- und UI-Previews, `CaptureViewport`, Still-Rendering. HZB, VSM-Cache und persistente Puffer brauchen Zustand pro View-Slot. Die Abnahme "0 Byte pro Frame" gilt pro Welt und ohne GI (die Metal-TLAS wird jedes Frame gebaut).
- **Software-Renderer nur UI:** nicht belegt, `SoftwareRaster.cpp` (762 Zeilen, `MatCpuEval`) wurde nicht gelesen.
- **RenderObject 312 B:** ohne `static_assert`. Als Test nachziehen.

### 8.3 Reihenfolge-Fehler und neue Schrittfolge

1. **Reversed-Z muss vor HZB, Visibility-Tiefe und VSM kommen.** Heute erzeugt der Extraktor GL-Clip (-1..1) und jedes Backend rechnet um (`ClipSpace.h:1-45`). Das Gizmo-Overlay hängt auch an GL-Clip.
2. **Bindless und Material-Tabelle müssen vor GPU-Culling kommen.** `ExecuteIndirect` und `vkCmdDrawIndexedIndirect*` wechseln keine Descriptor-Sätze pro Draw. D3D12 bindet heute 25 Descriptoren pro Draw, Vulkan bis 35 Writes.
3. **Foliage-GPU-Store direkt nach GPU-Culling.** Die Million Instanzen der Stress-Szene sind Foliage. Ohne sie ist der Faktor 5 nicht messbar.
4. **Pool als Seiten-Suballokator von Anfang an.** Cluster-Format und Streaming wiederverwenden ihn, Muster `VulkanUploadAlloc.h:95` und `LandscapeAtlas`.
5. **Skinned-Schatten vor VSM.**

| Neu | Schritt | War |
|---|---|---|
| 1 | Analyse | 1 |
| 2 | Messlatte und Capability-Abfrage aller Backends | 2 + Teil von 3 |
| 3 | Reversed-Z und einheitliche Tiefenkonvention | Teil von 11 |
| 4 | GPU-Szenendaten: Instanzpuffer (Layout mit Kachel-Anker), Parameter-/Section-Tabellen, inkrementelle Extraktion, View-Slots | 3 |
| 5 | Geometrie-Pool (Seiten-Suballokator), Mesh-Lebenszyklus, Parse/Upload weg vom Hauptthread, LOD0-Residenz über Pins | 3 + Teil von 9 |
| 6 | Bindless und GPU-Materialtabelle, Materialklassen | Teil von 7 |
| 7 | GPU-Culling und Indirect Draw (opak/masked) in allen Pässen | 4 |
| 8 | Foliage und Landscape im GPU-Pfad | 10 |
| 9 | Skinned Meshes: Schatten, GPU-Skinning, GPU-Pfad | neu |
| 10 | Partikel-Instanzpfad auf Vulkan, D3D12, D3D11 | neu |
| 11 | Cluster-Build offline und Format | 5 |
| 12 | Cluster-LOD zur Laufzeit | 6 |
| 13 | Visibility Buffer, SW-Raster, Material-Resolve | 7 |
| 14 | Skinned Meshes im Cluster-Pfad | neu (Entscheidung 2026-12-08) |
| 15 | Virtual Shadow Maps | 8 |
| 16 | Cluster-Streaming | 9 |
| 17 | Große Welten (kamera-relative Instanzen, Anker) | 11 |
| 18 | Tools, Debug, Qualität, Doku, Abschlussmessung | 12 |

Schritt 2 legt zusätzlich eine Entity-Szene (d) an (100k statische Mesh-Entities); die Schritte 4 und 7 messen gegen (d), weil Szene (a) erst mit dem Foliage-Store in Schritt 8 auf der GPU landet. Die genaue Spezifikation jedes neuen Schritts (Dateien, Abnahme, Prüfbefehl, Abgrenzung) steht im Hive-Thema 384. Die Texte in Abschnitt 6 gelten weiter für das Vorgehen, die Reihenfolge und die Zuordnung oben ersetzen sie.

### 8.4 Entscheidungen vom 2026-12-08

- **Zielgeräte:** Mac M5 (Metal). Windows-PC mit Ryzen 9 9950X und RTX 4070 (D3D12, Vulkan, D3D11, GL 4.6). Linux (Vulkan, GL). Die Radeon-iGPU des 9950X dient als AMD-Prüfgerät, sofern sie sich auswählen lässt.
- **OpenGL 4.3+ und D3D11** bekommen jeden Schritt, den ihre API zulässt. Dazu gehören GPU-Culling, Cluster-LOD über Vertex-Pulling, Visibility Buffer Stufe A und VSM über Clip-Distances. Wo eine Messung keinen Gewinn zeigt, bleibt das Feature vorhanden, ist aber auf diesem Backend nicht Standard. D3D11 hat keine 64-Bit-Atomics und deshalb kein Software-Raster. GL bekommt das Software-Raster über `GL_NV_shader_atomic_int64`, also nur auf NVIDIA.
- **Skinned Meshes im Cluster-Pfad:** eigener Schritt 14, nach dem Visibility Buffer und vor VSM. Charaktere mit Morph Targets (Thema 381) bleiben im klassischen Pfad.
- **Vulkan 1.3 ist Pflicht.** Schritt 2 hebt Instanz und Gerät von 1.2 auf 1.3. Ohne 1.3 startet das Vulkan-Backend nicht. 1.4, Mesh Shader, Int64-Atomics und `VK_EXT_descriptor_heap` bleiben Laufzeit-Abfragen.
- **OpenGL:** Software-Raster und Bindless-Texturen gibt es nur auf NVIDIA, weil beides NVIDIA-Erweiterungen braucht. Der übrige GPU-Pfad läuft auf GL 4.3+ aller Hersteller.
- **Reihenfolge der Branches:** Release 0.8 wird fertiggestellt und nach `main` gemerged. Danach wird `main` in `release/0.9.0` gemerged. Erst dann beginnt der Umbau auf `claude/gpu-driven-rendering`. Bis dahin ist Thema 384 blockiert.
