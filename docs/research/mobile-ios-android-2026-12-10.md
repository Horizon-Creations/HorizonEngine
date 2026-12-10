# Mobile: iOS und Android als Zielplattform – Entscheidungsvorlage (Hive #364)

Stand: 2026-12-10, Code release/0.9.0 @ 6b994cbe (= main nach 0.8.0). Nur Doku, kein Produktivcode.
Baut auf der Sichtung vom 4.12. auf (Hive-Post an #364: Syntax-Probe gegen das iPhoneOS-SDK,
23 mechanische Compile-Fehler). Markierung **[unsicher]** = nicht aus einer Primärquelle bestätigt.

## Empfehlung in drei Sätzen

1. **iOS jetzt angehen, Android erst nach einer iOS-Messung entscheiden.** iOS teilt sich Metal,
   SDL3 und den Apple-Toolchain-Pfad mit macOS; Android braucht Gradle/APK, einen Vulkan-Pfad für
   Mobil-GPUs und eine Geräte-Testmatrix, also ungefähr den doppelten Aufwand.
2. **Kleinster Start (5–7 Arbeitstage):** iOS-Schritte 1–3 als Spike: CMake-Weiche mit statischen
   Bibliotheken, die Metal-Compile-Fehler beheben, eine Testszene im Simulator und auf einem iPhone,
   Frametime messen. Danach erst entscheiden, wie groß das Mobile-Qualitätsprofil wird.
3. **Größtes Risiko ist nicht das Portieren, sondern die Leistung**: Der Renderer ist Desktop-Klasse
   (Deferred, RVT, DDGI, volumetrische Wolken, Tessellation). Ohne Messung auf einem Gerät ist jede
   Zahl für Schritt 4 geraten.

## Aufwand (Arbeitstage, eine Person mit Claude)

| Schritt (Hive #364) | Tage | Bemerkung |
|---|---|---|
| 1 iOS CMake-Weiche, HorizonGame für iOS konfiguriert | 1–2 | `CMAKE_SYSTEM_NAME=iOS`, Xcode-Generator; HorizonCore/Scene sind `SHARED` → auf iOS `STATIC` |
| 2 Kompiliert/linkt arm64 + Simulator | 2–3 | `MTLStorageModeManaged` (11 Stellen) gibt es auf iOS nicht; AppKit-Menü, `posix_spawn`, Editor-Teile ausklammern |
| 3 Spike: Szene läuft, Frametime gemessen | 2 | Simulator + echtes iPhone |
| 4 Mobile-Qualitätsprofil | 3–6 | hängt allein an den Messwerten aus 3 |
| 5 Lebenszyklus (Hintergrund, Speicherwarnung, Tastatur) | 2 | SDL3 liefert die Events, Engine wertet sie heute nicht aus |
| 6 Touch im Spiel und UI | 3–4 | heute null `SDL_EVENT_FINGER_*` im Code |
| 7 Gameplay-Code im Bundle | 2–3 | GameLogic + `HorizonCodeGen` statisch statt dlopen; Lua gebündelt; Python auf Mobil aus |
| 8 Export-Ziel (Bundle, Info.plist, Signierung, ASTC) | 4–6 | `ExportPlatform` kennt nur Host/Windows/MacOS/Linux |
| **iOS gesamt** | **19–28** | |
| 9 Android: NDK-Probe + Entscheidungsvorlage | 3–5 | nur Probe |
| Android vollständig (falls beschlossen) | **25–40** | Gradle/AAB, Pak aus APK, ETC2/ASTC, Geräte-Matrix, Surface-Verlust |

Schätzungen sind Erfahrungswerte, nicht gemessen **[unsicher, ±30 %]**.

## Code-Sichtung: was ist schon portabel

| Bereich | Stand | Fundstelle |
|---|---|---|
| Fenster/Event-Loop | **SDL3 release-3.2.14**, unterstützt iOS und Android offiziell; `main.cpp` bindet schon `SDL_main.h` ein | `CMakeLists.txt:85-96`, `src/HE_Game/src/main.cpp:7` |
| Metal-Surface | über `SDL_Metal_CreateView`, funktioniert auf iOS gleich | `MetalRenderer.mm:12481` |
| Metal Apple-GPU-Pfade | Tile-Deferred, Memoryless, ASTC hinter `supportsFamily:MTLGPUFamilyApple*`: Apple-Silicon-Pfad = iPhone-Pfad | `MetalRenderer.mm:7266, 10468-10470, 16185` |
| Metal nicht portabel | `MTLStorageModeManaged` + `didModifyRange` (11×) → auf iOS `Shared` | `MetalRenderer.mm:11118…13421`, `MetalLandscape.mm:75` |
| Vulkan | Instanz 1.0/1.2 je nach Loader, Tessellation optional abgefragt → passt grundsätzlich zur Android-Baseline; Surface über `SDL_Vulkan_CreateSurface` | `VulkanRenderer.cpp:2069-2134, 2475-2492, 2184` |
| Vulkan fehlt für Android | kein ASTC/ETC2-Upload-Pfad (Metal hat ihn), kein Umgang mit Surface-Verlust bei Pause | Sichtung 4.12. |
| Touch/Sensoren | nicht vorhanden, Input nur Maus/Tastatur/Gamepad | `src/HE_Core/src/Application/Application.cpp:375ff` |
| Lebenszyklus | nur Display-/Fenster-Events, keine `DID_ENTER_BACKGROUND`/`LOW_MEMORY` | dito |
| Pak-Zugriff | `HpakReader` öffnet per `std::ifstream` → iOS ok (Bundle = echte Dateien), Android **nicht** (APK-Assets sind keine Dateien) | `src/HE_Core/src/Hpak/HpakReader.cpp:29, 63` |
| Gameplay-Code | `GameLogicLoader`/`DynLib` per dlopen; `HorizonCodeGen` als Dylib | `DynLib.cpp:46`, `HcCompiledLoader.cpp:120-128` |
| Skripte | Lua (PUC-Lua, kein JIT), HorizonCode = Interpreter + AOT-C++-Codegen, **kein JIT** gefunden; Python optional (`find_package(Python3 … Embed)`) | `CMakeLists.txt:555` |
| Export | `ExportPlatform { Host, Windows, MacOS, Linux }` | `ProjectExporter.h:22` |
| Shader | Metal-Quellen werden zur Laufzeit kompiliert; glslang/shaderc für Vulkan optional (`HE_ENABLE_SHADERC`) | `CMakeLists.txt:726-745` |

## Externe Recherche

**iOS-Signierung/Provisioning.** Kostenloses Apple-Konto (Personal Team): Profile laufen nach
7 Tagen ab, max. 3 Geräte/3 Apps, keine Weitergabe. Bezahlt (99 $/Jahr): Profile 1 Jahr,
TestFlight, App Store. TestFlight-Builds sind 90 Tage testbar.
→ Für Schritt 3 reicht das freie Konto; ab Schritt 8 (Export/Weitergabe) braucht es das bezahlte.
iOS-Builds gehen nur auf einem Mac mit Xcode (Connors Mac ist da).
Quellen: [Apple Forum (DTS, 7 Tage)](https://developer.apple.com/forums/thread/92538),
[Expo: free vs paid](https://expo.dev/blog/apple-developer-program-explained-free-vs-paid.md),
[TestFlight 90 Tage](https://developer.apple.com/help/app-store-connect/test-a-beta-version/overview-of-testflight/).

**App-Store-Regeln für Skripte.** Guideline 2.5.2: Apps dürfen keinen Code herunterladen/ausführen,
der Funktionen einführt oder ändert. Gebündelte Skripte mit gebündeltem Interpreter (Lua,
HorizonCode-Bytecode) sind seit Jahren üblich und werden akzeptiert. JIT ist für Drittanbieter-Apps
technisch gesperrt (kein schreib- und ausführbarer Speicher ohne Apple-Entitlement) **[unsicher:
nicht im Guideline-Text, sondern Plattform-Codesigning]**. Folge für uns: HorizonCode-Interpreter und
AOT sind erlaubt; Hot-Reload und nachgeladene Skripte nur in Dev-Builds, nie im Store-Build.
Quellen: [App Review Guidelines 2.5.2/4.7](https://developer.apple.com/app-store/review/guidelines/),
[Apple Forum Lua-Download](https://developer.apple.com/forums/thread/38566).

**Python auf Mobil.** CPython unterstützt iOS (PEP 730) und Android (PEP 738) ab 3.13 offiziell
**[unsicher, aus Vorwissen, nicht geprüft]**; Einbettung kostet aber Größe und Aufwand.
Empfehlung: Python auf Mobil im ersten Wurf aus.

**Android NDK/Play.** Native `.so` brauchen 16-KB-Seitenausrichtung (Pflicht für Apps mit
targetSdk ≥ 35 seit 1.11.2025); NDK r28+ richtet standardmäßig aus, AGP ≥ 8.5.1.
Ziel-API für neue Apps 2026 laut Sekundärquelle API 36 **[unsicher]**.
SDL3 bringt eine `android-project`-Vorlage bzw. eine AAR mit Prefab mit.
Quellen: [SDL README-android](https://wiki.libsdl.org/README-android),
[SDL 16-KB-Support](https://discourse.libsdl.org/t/sdl-support-google-play-16-kb-page-size-requirement-13470/61600),
[android-ndk Gruppe 16 KB](https://groups.google.com/g/android-ndk/c/2TfuH2HVvgY).

**Vulkan-Treiberlage Android.** Vulkan ist laut Google die primäre Grafik-API; alle 64-Bit-Geräte
ab Android 10 haben Vulkan 1.1, ~85 % der aktiven Geräte Vulkan überhaupt; OpenGL ES wird
langfristig nur noch über ANGLE (auf Vulkan) geliefert. Unity/Unreal nehmen Vulkan als Standard,
sperren aber ältere GPUs/Treiber per Geräteprofil (z. B. UE: Mali unter G72 nicht, Adreno 6xx erst
ab Treiber 525). Treiberfehler sind GPU-/Treiber-spezifisch, nicht Android-Version-spezifisch.
→ Für HorizonEngine: Vulkan-only auf Android, Minimum Android 10 + Baseline-Profil, eigene
Sperrliste nach Tests. Kein OpenGL-ES-Backend nötig.
Quellen: [Android Vulkan Overview](https://developer.android.com/games/develop/vulkan/overview),
[Android Baseline Profile](https://developer.android.com/ndk/guides/graphics/android-baseline-profile),
[UE-Forum Mali/Adreno](https://forums.unrealengine.com/t/artifacts-and-crashes-on-some-android-gpus-and-versions-when-vulkan-is-enabled/2536208),
[PPSSPP Vulkan-Treiberfehler](https://ppsspp.org/docs/articles/vulkan-driver-bugs).

**Texturen.** ASTC auf >80 %, ETC2 auf >95 % der Play-Geräte; App Bundles können je Format
Asset-Packs liefern. iOS (A8+) kann ASTC, Metal-Pfad existiert schon.
→ ASTC als Standard für beide, ETC2-Fallback nur für Android.
Quelle: [Play Texture Compression Targeting](https://developer.android.com/guide/playcore/asset-delivery/texture-compression).

**Touch/Sensoren.** SDL3 liefert `SDL_EVENT_FINGER_*`, Pen und Sensoren (Gyro/Beschleunigung)
auf beiden Plattformen; dieselbe Input-Schicht dient iOS und Android. Maus-Emulation aus Touch per
SDL-Hint abschaltbar.

**Build-Pipeline.** iOS: CMake (≥ 3.14) mit `-G Xcode -DCMAKE_SYSTEM_NAME=iOS`, Signierung über
`CMAKE_XCODE_ATTRIBUTE_DEVELOPMENT_TEAM`; CI braucht einen macOS-Runner. Android: Gradle-Projekt
(SDL-Vorlage) ruft CMake per `externalNativeBuild`, Ausgabe AAB; `.hpak` als unkomprimiertes Asset
(`noCompress`) oder per Play Asset Delivery. Einfachster Pak-Zugriff: `HpakReader` auf
`SDL_IOFromFile` umstellen (liest auf Android aus den APK-Assets) **[unsicher: wahlfreier Zugriff
auf große Assets prüfen]**.
Quelle: [SDL README-cmake](https://skia.googlesource.com/external/github.com/libsdl-org/SDL/+show/233da680f08f186728fa4ea07b61f02cb3af93eb/docs/README-cmake.md).

## Risiken

| Risiko | Wahrsch. | Wirkung | Gegenmittel |
|---|---|---|---|
| Desktop-Renderer zu schwer für Handys (Frametime, Wärme, Akku) | hoch | hoch | Schritt 3 früh messen, Schritt 4 Profil (kein DDGI/RVT/Volumetrik, Forward/Tile-Deferred, halbe Auflösung + FSR1) |
| Speicher: iOS beendet Apps über Limit (jetsam) | mittel | hoch | Speicherwarnung auswerten (Schritt 5), Streaming-Budgets fürs Profil |
| Android-Treiberfehler (Mali/Adreno) | hoch | mittel | Geräte-Matrix ab Probe, Sperrliste wie Unity/Unreal |
| Store-Regeln: Nachladen von Skripten | niedrig | hoch | Hot-Reload/Mod-Download in Store-Builds hart aus |
| Signierung/Konten blockieren Weitergabe | niedrig | mittel | bezahltes Apple-Konto vor Schritt 8, Play-Konto erst bei Android-Go |
| Shared Libs/dlopen auf iOS | sicher | niedrig | statisch linken (Schritt 1/7) |
| CI-Kosten: macOS-Runner für iOS | mittel | niedrig | iOS-Build nur nightly/manuell |

## Entscheidung, die Connor treffen muss

- **A (empfohlen):** iOS-Spike (Schritte 1–3, 5–7 Tage) jetzt, Rest von iOS nach Messung; Android-Probe (Schritt 9) danach.
- **B:** iOS komplett in 0.9.0 (19–28 Tage), Android nach 1.0.
- **C:** Beide parallel (45–70 Tage) – nicht empfohlen, verdoppelt das Leistungsrisiko ohne Messung.

## Handoff

- **Topic / step:** Hive #364, Recherche (deckt die Vorlage für Schritt 9 inhaltlich ab, Android-NDK-Probe selbst steht aus)
- **Branch / commit:** release/0.9.0, nur diese Datei
- **Done:** Entscheidungsvorlage mit Aufwand, Risiken, Quellen.
- **Verified:** Code-Fundstellen per grep auf 6b994cbe (Zeilen oben). Web-Quellen 2026-12-10 abgerufen.
- **Not verified:** nichts gebaut; Play-Ziel-API 2026, Python-auf-Mobil, JIT-Sperre, SDL_IOFromFile-Seek auf APK-Assets (markiert).
- **Decisions taken:** keine; Empfehlung A ist ein Vorschlag.
- **Next steps:** 1. Schritt 1: iOS-Weiche in `CMakeLists.txt` + `src/HE_Game/CMakeLists.txt:41`, `HorizonCore`/`HorizonScene` auf iOS `STATIC`. 2. Schritt 2: `MTLStorageModeManaged` → `#if TARGET_OS_IOS` Shared, AppKit (`AppMacMenu.mm`) und `posix_spawn` (`Process.cpp:479`) ausklammern. 3. Schritt 3: Testszene im Simulator, dann iPhone (freies Konto genügt), Frametime per vorhandenem Profiler notieren.
