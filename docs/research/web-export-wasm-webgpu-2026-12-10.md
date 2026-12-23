# Web-Export (Wasm + WebGPU): Machbarkeit und Entscheidung

Hive-Thema #358, Schritt 1 („Machbarkeitsstudie"). Stand 2026-12-10, Branch `release/0.9.0`.
Nur Recherche und Codesichtung, kein Produktivcode. Unsicheres ist mit **(unsicher)** markiert.

## Kurzfassung

* **Empfehlung: machen, aber in zwei Stufen.** Stufe A bringt HorizonGame als
  `app-basic`-Laufzeit (nur Software-Rasterizer, den es schon gibt) unter Emscripten in den
  Browser. Das beweist Toolchain, Plattformschicht, Hauptschleife, Content-Laden und Audio,
  ohne eine Zeile GPU-Code. Stufe B setzt das neue **WebGPU-Backend** (über Dawns
  `emdawnwebgpu`) auf genau diese Basis, mit einem schlanken Forward-Pfad.
* **Zielbackend: WebGPU, kein WebGL2.** Der OpenGL-Backend ist GL 4.1 core mit ~60 Shadern
  und Compute (`#version 430`) in 16,5k Zeilen; ein GLES-3.0/WebGL2-Port wäre praktisch ein
  neues Backend mit schlechterem Funktionsumfang. Den Aufwand dann lieber in WebGPU stecken.
* **Ohne Threads starten.** Kein `-pthread`, kein SharedArrayBuffer, also keine
  COOP/COEP-Header nötig: das Paket läuft auf jedem statischen Hoster (GitHub Pages, itch.io).
* **Aufwand MVP: ca. 25 Arbeitstage** (Stufe A ~10, Stufe B ~11, Export/CI/Abnahme ~4),
  realistisch mit Puffer **30–35 Tage**. Aufschlüsselung unten.
* **Größtes Risiko:** Browser-Abdeckung von WebGPU unter Linux (Firefox nur Nightly, Chrome
  nur Intel Gen12+ und NVIDIA/Wayland). Das Abnahmekriterium „Chrome und Firefox" sollte
  „Chrome/Edge (Win/Mac) und Firefox (Win/Mac)" heißen.

## 1. Stand der Plattform (Recherche)

| Thema | Stand | Folgerung für uns |
|---|---|---|
| Emscripten | 4.0.x ist aktuell (ChangeLog: 4.0.21 vom 02.12.2025; neuere nicht gesichtet **(unsicher)**). `PROXY_TO_WORKER` entfernt. | Version im CMake-Preset pinnen, nicht „latest". |
| webgpu.h | Emscriptens eingebautes `-sUSE_WEBGPU` ist veraltet und unmaintained; der Weg ist der Port `--use-port=emdawnwebgpu` (ab Emscripten 4.0.10). Kern von `webgpu.h` gilt als stabil, Dawn-/Emscripten-Erweiterungen und `webgpu_cpp.h` nicht. | Backend nur gegen C-API `webgpu.h` schreiben, kein `webgpu_cpp.h`. Damit ist derselbe Code später auch nativ mit Dawn/wgpu-native lauffähig. |
| WebGPU Chrome/Edge | Win/Mac/ChromeOS seit 113; Android 12+ (ARM/Qualcomm/Intel) seit 121; Linux: Intel Gen12+ seit 144, NVIDIA/Wayland seit 147, sonst Flag. | Haupt-Zielbrowser. |
| WebGPU Firefox | Windows seit 141; macOS Apple Silicon 145 (macOS 26) bzw. 147 (alle); Intel-Mac und Linux nur Nightly; Android hinter Flag. | Linux-Firefox fällt raus, Abnahme auf Win/Mac. |
| WebGPU Safari | Safari 26 (macOS, iOS/iPadOS, visionOS) standardmäßig an. Eine Quelle meldet „teilweise" Unterstützung auf Desktop **(unsicher)**. | Mitnehmen, aber nicht Teil der MVP-Abnahme. |
| Threads | Wasm-Threads brauchen SharedArrayBuffer, also `crossOriginIsolated` (COOP `same-origin` + COEP `require-corp`/`credentialless`). GitHub Pages kann die Header nicht setzen; itch.io setzt sie (mit `credentialless`, in Firefox historisch per Origin-Trial **(unsicher)**). | MVP single-threaded. Threads als eigenes Folgethema mit Hosting-Doku. |
| Speicher | wasm32: max. 4 GiB, praktisch ~2 GiB; Memory64 in Chrome 133 / Firefox 134, aber 10–100 % langsamer, Safari ohne Memory64 **(unsicher)**. | wasm32 bleiben. hpak-Größe für Web begrenzen (Richtwert ≤ 500 MB, Exporter warnt). |
| Audio | Web Audio. Unser miniaudio (0.11, `src/HE_Scene/vendor/miniaudio.h`) hat ein Emscripten-Backend; AudioWorklets nur mit `MA_ENABLE_AUDIO_WORKLETS` + `-sAUDIO_WORKLET -sWASM_WORKERS -sASYNCIFY` (Zeile 532–539), und Wasm Workers brauchen Shared Memory. Browser starten Audio erst nach einer Nutzergeste. | MVP: miniaudio-Standardpfad (ScriptProcessorNode) ohne Worklets; HTML-Shell mit „Klick zum Starten". |
| Dateisystem | Emscripten MEMFS (alles im Speicher), IDBFS für Persistenz (`FS.syncfs`), `--preload-file` oder `emscripten_fetch` zum Laden. | hpak per Fetch in den Speicher (Schritt 6), Spielstände in IDBFS. |
| Fenster/Eingabe | SDL3 hat einen offiziellen Emscripten-Port (Canvas, Tastatur, Maus, Gamepad); mit SDL-Main-Callbacks läuft die Schleife über `requestAnimationFrame`. Repo nutzt SDL 3.2.14. | Kein eigener Plattform-Code nötig außer der Hauptschleife. |
| Shader | WGSL ist Pflicht. Tint (`tint shader.spv --format wgsl`) oder Naga übersetzen SPIR-V nach WGSL; Lücken: kombinierte Sampler müssen gesplittet werden, Depth-Compare-Sampler und `isnan/isinf` machen Probleme. | MVP: Grundshader direkt in WGSL schreiben. Material-Graph-Shader per glslang→SPIR-V→Tint erst danach. |
| Texturkompression | `texture-compression-bc` / `-astc` sind optionale WebGPU-Features; die Verfügbarkeit je Browser/GPU konnte ich nicht belegen **(unsicher)**. | Beim Start Feature abfragen; Fallback RGBA8 aus dem hpak muss vorhanden sein (Exporter: Web-Ziel cookt BC + unkomprimierte Mip-Kette). |

## 2. Codesichtung: was läuft unter Wasm

Grundlage: Root-`CMakeLists.txt` (FetchContent-Liste), `src/HE_*/CMakeLists.txt`, grep in `src/`.

| Teil | Unter Wasm | Bemerkung |
|---|---|---|
| SDL3, glm, nlohmann_json, entt, stb_* | ja | SDL3-Port offiziell; Rest header-only. |
| Lua 5.4.7 (`lua_static`) | ja | reines C. |
| Jolt 5.5.0 | ja, single-threaded | `CROSS_PLATFORM_DETERMINISTIC` ist schon an (CMakeLists.txt:158). JoltPhysics.js beweist den Wasm-Build. SIMD128-Option prüfen **(unsicher)**. Physik-Jobs laufen dann inline. |
| Recast/Detour, meshoptimizer, lz4, zstd, sqlite | ja | reines C/C++. |
| Krypto (`he_crypto`) | ja mit `HE_PREFER_MBEDTLS=ON` | OpenSSL nicht. |
| miniaudio | ja | siehe Audio oben. Steam Audio (dlopen von libphonon, `SteamAudio.cpp`) nein. |
| JobSystem (`JobSystem.cpp:690,901`) | anpassen | `std::thread` ohne `-pthread` schlägt fehl; Pool mit 0 Workern, Jobs inline. |
| Application-Hauptschleife (`Application.cpp:534`) | anpassen | blockierendes `while`; muss pro Frame zurückkehren (`emscripten_set_main_loop` oder SDL-Main-Callbacks). Der Input-Latenz-Thread (`Application.cpp:96`) nur hinter `#ifndef __EMSCRIPTEN__`. |
| `HorizonCore`/`HorizonScene` als `SHARED` | anpassen | unter Emscripten statisch linken (CMake mit Emscripten-Toolchain kennt keine Shared Libs **(unsicher, im Schritt 2 prüfen)**). `HorizonEngineBundle.cmake` ebenso. |
| `DynLib.cpp`, `GameLogicLoader.cpp` (C++-Spiellogik als DLL) | nein | dlopen. Web-Export lehnt C++-Spiellogik-DLLs ab (Schritt 10). |
| HE_Python (CPython-Plugin per dlopen) | nein | Pyodide ist außerhalb des Themas. Python-Skripte → Export-Fehler. |
| HorizonCode (visuelles Skripting), Lua | ja | interpretiert, keine Plattformabhängigkeit gefunden. |
| CrashHandler, HardwareInfo, Process | Guards | Plattformcode, unter Web ausblenden. |
| HE_Net (Sockets), Collaboration, HE_SourceControl, HE_ContentSync (libssh2), SelfUpdate | nein | Browser hat nur WebSocket/WebRTC; gehört nicht in die Spiel-Laufzeit. |
| Tracy | nein | aus. |
| Renderer Metal, D3D11/12, Vulkan | nein | |
| Streamline, XeSS, Anti-Lag 2, FSR1 | nein | hängen an VK/D3D/GL. |
| OpenGL-Backend | nein (ohne Port) | GL 4.1 core + Compute 4.3, WebGL2 ist GLES 3.0. |
| Software-Renderer (`SoftwareRenderer.cpp`, 461 Zeilen) | ja | präsentiert über `SDL_GetWindowSurface` (Z. 303); SDL3 bildet das auf den Canvas ab. Basis für Stufe A. |
| glslang + SPIRV-Cross zur Laufzeit | aus | wie die App-Laufzeiten (`HE_RUNTIME_FLAVOR`, CMakeLists.txt:736): Shader kommen vorkompiliert. |
| astc-encoder, bc7enc | nicht in der Laufzeit | nur beim Export (Editor). |

## 3. Empfehlung und kleinster Start

**Stufe A — „läuft im Browser" ohne GPU (Hive-Schritte 2–6 und 9, mit Software-Renderer).**
Build-Baum `HE_PLATFORM_WEB=ON` erzwingt `HE_RUNTIME_FLAVOR=app-basic`, statische Libs,
`HE_PREFER_MBEDTLS=ON`, alles aus der Tabelle oben mit „nein" aus. HorizonGame wird zu
`game.html/.js/.wasm`, das hpak wird per Fetch geladen. Ergebnis: die Beispielszene läuft
(langsam, aber sichtbar) mit Eingabe und Ton. Damit sind alle Plattformfragen beantwortet,
bevor GPU-Arbeit anfängt, und ein Fehler ist eindeutig Plattform oder Renderer.

**Stufe B — WebGPU-Backend (Schritte 7, 8).** Neues `src/HE_Rendering/src/Backends/WebGPU`
gegen `webgpu.h` (emdawnwebgpu). `IRenderer` hat 13 rein virtuelle Methoden
(`src/HE_Core/include/Renderer/IRenderer.h`, 1362 Zeilen inkl. Defaults); Vorbild für den
Umfang ist der Software-Renderer, nicht die 12–22k-Zeilen-Backends. Inhalt: Device/Surface,
ein Forward-Pass, statische und geskinnte Meshes, Texturen, ein PBR-Lit-Shader mit
Richtungslicht + wenigen Punktlichtern, Sky als Clear-Farbe oder einfacher Gradient.
WGSL von Hand; Material-Graph-Varianten fallen auf den Standard-PBR zurück.

**Danach (Schritte 10–13):** Exportprüfung (Python/C++-DLL ablehnen), Export-Dialog
`ExportPlatform::Web` (heute `{Host, Windows, MacOS, Linux}`, `ProjectExporter.h:22`),
CI-Job, Abnahme.

## 4. Aufwand (Arbeitstage, eine Person)

| Hive-Schritt | Tage |
|---|---|
| 2 CMake: Toolchain, `HE_PLATFORM_WEB`, statische Libs, Deps aus | 2 |
| 3 HE_Core kompilierbar (Guards, JobSystem inline, mbedTLS) | 3 |
| 4 HE_Scene kompilierbar (Steam Audio/Python/dlopen aus) | 1,5 |
| 5 Plattformschicht: Hauptschleife pro Frame, Canvas-Größe, Audio-Freischaltung | 2 |
| 6 hpak per Fetch, IDBFS für Spielstände | 1,5 |
| 7 WebGPU-Gerüst (Device, Surface, Clear, Resize) | 2 |
| 8 Meshes, Texturen, WGSL-Grundshader, Skinning | 8 |
| 9 HTML-Shell, Ladebalken, Startklick | 1 |
| 10 Web-Kompatibilitätsprüfung beim Export | 1 |
| 11 Export-Dialog „Web" + Paket | 1,5 |
| 12 CI: emsdk, Build, Headless-Chrome-Smoke | 1,5 |
| 13 Manuelle Abnahme Chrome/Firefox Win/Mac | 0,5 |
| **Summe** | **≈ 25** (mit Puffer 30–35) |

Die Tage sind eine Schätzung aus der Codesichtung, nicht aus einem Probe-Build.

## 5. Risiken

1. **Browser-Abdeckung Linux** (s. o.). Gegenmaßnahme: Abnahme auf Win/Mac; Software-Renderer
   als Fallback, wenn `navigator.gpu` fehlt (kostet fast nichts, ist ja da).
2. **Headless-CI mit WebGPU.** Headless Chrome braucht SwiftShader/Vulkan-Flags; kann zickig
   sein **(unsicher)**. Fallback: CI prüft nur Build + Start mit Software-Renderer, WebGPU manuell.
3. **Hauptschleifen-Umbau.** `Application::Run` blockiert und schläft ereignisgesteuert; der
   Umbau auf „ein Frame pro Aufruf" berührt Desktop-Code. Klein halten: nur einen
   `RunOneFrame()` herausziehen, Desktop ruft ihn weiter in der Schleife.
4. **Download-Größe.** Nicht gemessen. Schätzung für Engine + Jolt + Lua + sqlite:
   10–15 MB Wasm, 3–5 MB mit Brotli **(unsicher)**. Mit `-Oz`, `--closure 1`, LTO und ohne
   RTTI-lastige Teile messen; Schwelle im CI-Job festlegen.
5. **Texturformate.** BC nicht überall garantiert; ohne Fallback schwarze Texturen.
6. **emdawnwebgpu-API-Drift.** Nur stabilen Kern von `webgpu.h` nutzen, Emscripten-Version pinnen.
7. **Speicher.** hpak liegt komplett im Wasm-Heap; große Projekte sprengen 2 GiB. Exporter warnt.

## 6. Bewusst nicht im MVP

Threads/SharedArrayBuffer (Jolt-MT, Audio-Worklets), deferred Renderer, Cluster-Licht, GI,
SSR, volumetrische Wolken, Python, C++-Spiellogik-DLLs, Netzwerk, Mobile-Browser, Memory64,
WebGL2-Fallback.

## Quellen

* Emscripten WebGPU: https://emscripten.org/docs/porting/multimedia_and_graphics/WebGPU-support.html
* emdawnwebgpu README: https://dawn.googlesource.com/dawn/+/refs/heads/main/src/emdawnwebgpu/pkg/README.md
* Deprecation `-sUSE_WEBGPU`: https://github.com/emscripten-core/emscripten/pull/24220
* Emscripten ChangeLog: https://chromium.googlesource.com/external/github.com/emscripten-core/emscripten/+/refs/heads/main/ChangeLog.md
* WebGPU-Implementierungsstand (Wiki, Stand 02.10.2026): https://github.com/gpuweb/gpuweb/wiki/implementation-status
* WebGPU in Browsern 2026: https://threejsresources.com/webgpu/browser-support , https://web.dev/blog/webgpu-supported-major-browsers
* COOP/COEP auf GitHub Pages: https://github.com/orgs/community/discussions/13309
* itch.io SharedArrayBuffer: https://itch.io/t/2025776/sharedarraybuffer-enabled
* JoltPhysics.js Threads: https://github.com/jrouwe/JoltPhysics.js/discussions/110
* Wasm Audio Worklets: https://emscripten.org/docs/api_reference/wasm_audio_worklets.html
* Memory64: https://spidermonkey.dev/blog/2025/01/15/is-memory64-actually-worth-using.html
* SDL3 Emscripten: https://sources.debian.org/src/libsdl3/3.4.2%2Bds-1/docs/README-emscripten.md
* Tint SPIR-V→WGSL: https://manpages.debian.org/unstable/tint-tools/tint.1.en.html
* SPIR-V→WGSL-Lücken: https://docs.rs/crate/spirv-webgpu-transform/0.1.6/source/README.md
* WebGPU-Features (BC/ASTC): https://developer.mozilla.org/en-US/docs/Web/API/GPUSupportedFeatures

## Handoff

- **Topic / step:** #358 Web-Export, Schritt 1 von 13 (Machbarkeitsstudie)
- **Branch / commit:** release/0.9.0, nur dieses Dokument
- **Done:** Entscheidung WebGPU (emdawnwebgpu) statt WebGL2, MVP single-threaded, zweistufig (Software-Renderer zuerst).
- **Verified:** Codestellen per grep (Zeilen oben), miniaudio-Worklet-Bedingungen im Vendor-Header, Browser-Stand aus dem gpuweb-Wiki.
- **Not verified:** kein Emscripten-Probe-Build, keine Größenmessung, CMake-Verhalten von `SHARED` unter Emscripten, Jolt-SIMD128, BC/ASTC-Verfügbarkeit je Browser.
- **Decisions suggested, not taken:** Abnahmekriterium auf Chrome/Firefox Win/Mac ändern; Stufe A (Software-Renderer im Browser) als eigenen Meilenstein vor Schritt 7.
- **Traps:** `HE_RUNTIME_FLAVOR` ist ein Baum-Schalter, Web braucht einen eigenen Build-Baum; `OpenGLRenderer.cpp`, `Application.cpp` nicht ganz lesen.
- **Next steps:** 1. Schritt 2: `cmake/` Emscripten-Preset, `HE_PLATFORM_WEB` erzwingt app-basic + statisch + mbedTLS, emsdk-Version pinnen. 2. Schritt 3: `JobSystem.cpp` 0 Worker unter `__EMSCRIPTEN__`, `Application.cpp:534` `RunOneFrame()` herausziehen. 3. Probe-Build messen und Größe hier nachtragen.

## Handoff Schritt 2 (CMake, 2026-12-22)

- **Topic / step:** #358 Web-Export, Schritt 2 von 13
- **Branch:** `claude/web-export-wasm-webgpu`
- **Done:** `HE_PLATFORM_WEB` (Root-`CMakeLists.txt`, Block „Web"), von der Emscripten-Toolchain gesetzt. Web und iOS teilen
  sich `HE_RUNTIME_ONLY`: statische Libs, mbedTLS, kein Editor, Tools, Tests, Python, SourceControl, ContentSync,
  SelfUpdate, OpenGL. Web erzwingt dazu `HE_RUNTIME_FLAVOR=app-basic` (nur Software-Renderer) und lässt Vulkan weg.
- **Befehle:** `git clone --depth 1 -b 7.0.5 https://github.com/emscripten-core/emsdk.git build-emsdk`,
  `build-emsdk/emsdk install 7.0.5 && build-emsdk/emsdk activate 7.0.5`, `source build-emsdk/emsdk_env.sh`,
  `emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release` (eigener Baum, `build-*/` ist ignoriert).
- **Verified:** `emcmake cmake` ohne Fehler, auch mit einem (nachgestellten) `VULKAN_SDK`, das ohne die
  Sperre das Vulkan-Backend in den Web-Baum brächte, und mit `-DHE_PLATFORM_WEB=OFF`; ohne emcmake
  bricht `-DHE_PLATFORM_WEB=ON` mit Meldung ab. lz4, zstd, mbedTLS kommen aus dem Quelltext, keine Homebrew-Lib im Baum.
  Desktop (macOS, 89 Targets) und iOS-Simulator (54 Targets) vor/nach der Änderung über die CMake-File-API identisch.
  `lz4_static` kompiliert zu wasm.
- **Not verified:** HorizonGame und die Engine-Libs kompilieren unter Emscripten (Schritte 3 und 4); Konfiguration auf
  Windows und Linux.
- **Pending:** `src/HE_Game/CMakeLists.txt` hat noch keinen Web-Zweig: `HorizonEngine` ist unter Web ein Archiv und muss wie
  bei iOS mit `WHOLE_ARCHIVE` gelinkt werden (sonst fehlen die sich selbst registrierenden Komponenten), und der
  Desktop-POST_BUILD (Deploy, `bundle_native_deps.sh`) muss weg: er schriebe sonst in `out/deploy/AppBasic`, den Ordner der
  Desktop-App-Laufzeit. HorizonNet bleibt im Bundle (Teil von
  `HE_ENGINE_BUNDLE_PARTS`), HTTPS dort ohne curl.
- **Traps:** Im Web-Baum gibt es noch `lua_shared` (`SHARED`, aus dem Lua-Projekt) und `glad`, nichts linkt sie: einzelne Targets bauen,
  nicht `all`. Mit dem WebGPU-Backend (Schritt 7) muss der `app-basic`-Zwang im Web-Block fallen oder die Backend-Liste in
  `src/HE_Rendering/CMakeLists.txt` einen Web-Zweig bekommen.
- **Next steps:** 1. Schritt 3: `cmake --build build-web --target HorizonCore`, Fehler der Reihe nach. 2. `JobSystem.cpp`
  mit 0 Workern unter `__EMSCRIPTEN__`.

## Handoff Schritt 3 (HE_Core, 2026-12-22)

- **Topic / step:** #358 Web-Export, Schritt 3 von 13
- **Branch:** `claude/web-export-wasm-webgpu`
- **Done:** `HorizonCore`, `Jolt` und `lua_static` bauen mit emcmake zu statischen wasm-Libs. entt ist header-only (`HE_Scene/vendor`).
  - `ThreadPool(0)` ist ein synchroner Pool: `submit`/`post`/`schedule` führen die Arbeit auf dem Aufrufer aus, bevor sie
    zurückkehren (`JobSystem.cpp`, `pushReady` und `enqueue`). `globalPool()` nimmt ihn unter `__EMSCRIPTEN__`, `parallel_for`
    ist dort eine einfache Schleife. Die Worker-Schleife des Desktops ist unverändert.
  - `-fwasm-exceptions` im Web-Block der Root-`CMakeLists.txt`, für C und C++. Ohne das Flag baut alles auch, aber der erste
    `throw` beendet die Seite (`catch` ist wegkompiliert; in node nachgestellt).
  - `CrashHandler` ist im Web leer: `execinfo.h` fehlt, und ein wasm-Trap ist kein Signal.
  - `ContentManager::awaitBacklogRoom` wartet auf einem synchronen Pool nicht (es wartete 10 s auf sich selbst);
    `IntegrityProbe::start` reicht seinen Job ohne gehaltenen Mutex ein.
- **Kein Guard nötig (gemessen):** `posix_spawnp` liefert `ENOSYS`, `dlopen` „dynamic linking not enabled"; `Process.cpp` und
  `DynLib.cpp` melden das über ihre vorhandenen Fehlerwege. `hardware_concurrency()` ist 1, `HpakWriter` startet also keine
  Threads. Sockets gibt es in HE_Core nicht (HE_Net).
- **Verified:** Das ganze Archiv (`--whole-archive`, plus Jolt und Lua) linkt ohne offene Symbole und läuft in node: von 609
  Fällen aus 51 HE_Core-Testdateien sind 596 grün, die 13 anderen brauchen einen echten Thread, eine ladbare
  Bibliothek oder einen noch wartenden Job (die übrigen Fälle aus `test_jobsystem` mit eigenen Workern liefen dort nicht mit).
  Dazu fünf Web-Fälle (Pool, Process/DynLib, IntegrityProbe, Log-Banner, Jolt-Kugel auf Boden + entt); das Testprojekt
  liegt nicht im Repo. Desktop (Windows, Release): `ctest` 419 von 420 grün, `sdk_example_project` danach in der
  MSVC-Umgebung auch (ohne `vcvars64` findet sein Compiler-Test `rc`/`mt` nicht); drei neue Fälle für `ThreadPool(0)`.
- **Not verified:** im Browser (nur node), `Application`/`Window` zur Laufzeit, Größe der fertigen wasm, Debug-Build, Linux und
  macOS (CI).
- **Traps:**
  - Unter Windows ruft `emsdk_env.sh` `python3` auf und scheitert am Store-Platzhalter: `EMSDK_PYTHON`, `EM_CONFIG` und
    `PATH` von Hand setzen. `emcmake cmake -G Ninja` konfiguriert dort sonst ohne Änderung.
  - `std::mutex` sperrt im Web nie: ein doppeltes Lock fällt dort nicht auf, auf dem Desktop mit `ThreadPool(0)` schon.
  - `std::thread` und `std::async(launch::async)` werfen im Web `system_error`; ein `cv.wait` auf einen anderen Thread kehrt nie zurück.
  - Ein Job, der sich selbst immer wieder nachplant, verschachtelt im synchronen Pool den Stack. Die
    Job-Körper in HE_Core und HE_Scene tun das nicht (gelesen; was sie aufrufen, nicht verfolgt).
- **Pending für Schritt 4 und 5 (werfen im Web):** `GameApplication.cpp:472` (Audio-Init), `SkyNoise3D.cpp:43`,
  `AntiCheatTelemetry.cpp:184`, `EngineApi.cpp:3680`, `LandscapePackBuild.cpp:82/618`; `PhysicsWorld.cpp:519` nimmt
  `JPH::JobSystemThreadPool`. Die Pool-Aufrufer in HE_Scene passen zum synchronen Pool: keiner hält beim Einreihen in seiner
  Funktion eine Sperre, Ergebnisse holen sie erst im nächsten `update()` ab (gelesen, unter wasm noch nicht gelaufen).
  `platformName()` in `HardwareInfo.cpp` meldet im Web „unknown", die Profiler-Aufnahme (`Application.cpp:1320`) „Linux".
- **Link-Flags für HorizonGame:** `-sALLOW_MEMORY_GROWTH` und ein größerer `-sSTACK_SIZE` (Vorgabe 64 KB; der Test lief mit
  8 MB, wie der Desktop). `-fwasm-exceptions` kommt schon aus der Root-`CMakeLists.txt`.
- **Next steps:** 1. Schritt 4: `cmake --build <web> --target HorizonScene -- -k 0`, dann die Liste oben. 2. Schritt 5: Hauptschleife.

## Handoff Schritt 4 (HE_Scene, 2026-12-23)

- **Topic / step:** #358 Web-Export, Schritt 4 von 13
- **Branch:** `claude/web-export-wasm-webgpu`
- **Done:** `cmake --build build-web --target HorizonScene` baut zu `libHorizonScene.a` (24 MB). HE_Scene kompilierte schon ohne
  Änderung fehlerfrei; der Schritt schaltet ab, was im Browser nichts zu suchen hat:
  - Python: `ScriptContext::loadPythonPlugin` sucht im Web nichts und lädt nichts, es loggt einmal „No Python in the web build".
    Ein Python-Skript wird wie auf jedem Build ohne Plugin mit Fehlermeldung abgelehnt, Lua läuft.
  - Nur Editor (`src/HE_Scene/CMakeLists.txt`, Block `HE_PLATFORM_WEB`): `AnimationPreview`, `HcCodegen`, `HiddenShell`,
    `LandscapePackBuild` fehlen im Web-Archiv. Kein anderes Objekt der Lib braucht ein Symbol daraus (`llvm-nm`).
- **Kein Guard nötig (Liste aus Schritt 3 geprüft):** `EngineApi.cpp` (HTTP) und `AntiCheatTelemetry.cpp` starten ihren Thread nur, wenn
  `httpsAvailable()` wahr ist, im Web ist es falsch (`setPost` umgeht das, es rufen nur Tests auf). Jolt legt unter wasm keine Threads an
  (`JobSystemThreadPool::StartThreads`), `setThreadCount(4)` ist also ungefährlich; Log und Statistik nennen dann trotzdem 4.
- **Verified:** Das ganze Archiv (`--whole-archive`) linkt ohne offene Symbole und läuft in node: von 1109 Fällen aus 75 HE_Scene-Testdateien
  (plus vier Web-Fällen: Python aus, Physik mit 4 Threads, HTTP, Audio ohne Gerät) sind 1083 grün. Rot: 4 Telemetrie-Fälle, die ihre
  eigene `post`-Funktion einsetzen und damit den Thread starten, und 1 Fall `hardware_info` (CPU-Name und RAM fehlen im Web); die
  21 Fälle aus `test_net_game_session` liefen nicht. Das Testprojekt liegt nicht im Repo. Desktop (macOS, Release): `he_tests` baut,
  `ctest -j6` 417 von 418 grün, Python-Tests eingeschlossen; `test_landscape_world_ui` lief dabei in das von Hand gesetzte
  Limit von 300 s und ist ohne Limit grün (16 von 16).
- **Not verified:** im Browser (nur node), Ton über Web Audio (nur `init(true)` ohne Gerät), Debug-Build, Windows und Linux (CI).
  36 weitere HE_Scene-Testdateien bauten im Testprojekt nicht: Header aus Editor oder Tools fehlen dort,
  oder ein Define (`HE_EDITOR_DEPS_DIR`), eine scheitert an einem doppelten doctest-Makro. Kein Fehler lag in einem Engine-Header.
- **Traps:**
  - Prozedurale Landschaft (`ProceduralLandscapeSource`) rechnet im Web auf dem einen Thread im Frame: ein Testfall brauchte 11 s,
    82 % davon Rauschen (`fbm`). Gebackene Packs nehmen; sonst ruckelt das Spiel beim Kachelladen.
  - Bekommt das Web ein HTTPS-Backend (fetch), werfen `EngineApi.cpp:3680` und `AntiCheatTelemetry.cpp:184` beim ersten
    Request: beide starten dann ihren Thread. Den Weg ohne Thread mit dem Backend zusammen bauen.
  - `HE_Net` nutzt unter Emscripten POSIX-Sockets über WebSockets; in node fehlt dafür das Modul `ws`.
- **Pending für Schritt 5:** `GameApplication.cpp:472` (Audio-Init, `std::async`), `SkyNoise3D.cpp:43` (HE_Rendering).
- **Next steps:** 1. Schritt 5: Hauptschleife und Fenster. 2. `src/HE_Game/CMakeLists.txt`: Web-Zweig mit `WHOLE_ARCHIVE` (Handoff Schritt 2).
