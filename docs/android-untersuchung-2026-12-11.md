# Android: Untersuchung mit NDK-Probe und Entscheidungsvorlage (Hive #364, Schritt 9)

Stand: 2026-12-11, Code `release/0.9.0` @ 7f1f2950a. **Nur Untersuchung, keine Änderung an Engine oder Build.**
Baut auf `docs/research/mobile-ios-android-2026-12-10.md` auf und ergänzt dessen Android-Teil mit Messungen.
Die iOS-Doku (`docs/ios-port-2026-12-11.md`, PR #260, Branch `claude/project-thread-rajy8y`) wurde gelesen, nicht gebaut.

Jede Aussage trägt eine Marke:
**[gemessen]** = auf diesem Rechner ausgeführt, Ergebnis steht dabei. **[Code]** = im Quelltext gesehen (Datei:Zeile).
**[angenommen]** = Wissen oder Web-Quelle, hier nicht geprüft.

## Empfehlung

1. **Android ist machbar, der Port selbst ist kein Hindernis:** 267 Dateien von HorizonCore/Scene/Rendering/Game
   gehen durch den NDK-Compiler mit **einem** Fehlerpaar (`backtrace`, 1 Datei), und alle gemeinsamen Abhängigkeiten
   bauen mit dem NDK ohne Fehler **[gemessen]**.
2. **Die Arbeit liegt im Vulkan-Renderer, nicht im Portieren:** er ist auf Desktop-GPUs geschrieben (Kaltpool des RVT in
   BC7 ohne Format-Abfrage, kein ASTC im Uploader, kein Umgang mit Surface-Verlust, Shader werden zur Laufzeit
   mit glslang übersetzt) **[Code]**. Das ist der größte Block (6–9 AT) und nur auf echten Geräten prüfbar.
3. **Aufwand gesamt 31–50 AT** (Vorlage: 25–40), ±30 % **[angenommen]**. Die Obergrenze liegt höher, weil Vulkan-Härtung
   und Shader-Vorbacken hier einzeln gezählt sind.
4. **Empfehlung: ja, Android als eigenes Folgethema, und zwar mit der Probe (3–5 AT) als erstem und einzigem
   festen Schritt.** Das Gate aus der Vorlage („erst nach iOS-Messung") ist erfüllt: der iPhone-16-Lauf liegt vor
   (voller Auflösung 52 FPS bei 20–31 ms GPU, mit Render-Scale 0,5 stabil 60 FPS; Post `ios-spike`, Schritt 1986, Doku
   `ios-port-2026-12-11.md`). Er sagt „der Desktop-Renderer ist auf einem Handy mit Skalierung machbar", gilt aber für eine
   Apple-GPU mit Tile-Deferred-Pfad. Ob Adreno/Mali ohne diesen Pfad reichen, weiß erst die Probe **[angenommen]**.
5. **Die Probe entscheidet über die restlichen 27–45 AT** (Treiber, Frametime, Startzeit der Shader).

**Frage an den Menschen: Android als Folgethema, ja oder nein?** Wenn ja, brauche ich für die Probe **ein echtes
Android-Gerät mit Adreno und eines mit Mali** (oder die Angabe, welche vorhanden sind), sonst bleibt jede Renderer-Aussage unbelegt.

## 1. NDK-Syntax-Probe

**Aufbau [gemessen]:** NDK r30 (30.0.16248370, clang 21) per `brew install --cask android-ndk`.
Zielsystem `aarch64-linux-android29`, `-fsyntax-only -std=gnu++20`. Include-Pfade und Defines je Datei aus der
Mac-`compile_commands.json` des Release-Baums (Stand 7.12.), Pfade auf diesen Worktree umgebogen; MoltenVK-Header
durch die des NDK ersetzt (Vulkan 1.4.335 im Sysroot). Dateimenge: alle `.cpp` der vier Ziele, die auf dem Mac
gebaut werden (264 verschiedene Dateien, 290 Einträge in der Datenbank, weil manche Dateien in mehreren Zielen stehen) plus die 3 Dateien, die nicht in der Datenbank stehen und nicht Windows/D3D/Metal/GL sind
(`SeasonMaterialFunctions.cpp`, `EngineDllDir.cpp`, `LandscapeRelief.cpp`). Das Skript lag in `/tmp`, nicht im Repo.

| Ziel | Dateien | Fehler |
|---|---|---|
| HorizonCore | 87 | 2 (eine Datei) |
| HorizonScene | 135 | 0 |
| HorizonRendering (Vulkan 4, Software 2, Xess/AntiLag/Streamline 4, OpenGL 3, Rest 27) | 40 | 0 |
| HorizonGame | 5 | 0 |
| **gesamt** | **267** | **2 Fehler in 1 Datei** |

**Fehler nach Art [gemessen]:** beide `use of undeclared identifier` für `backtrace` / `backtrace_symbols`
(`src/HE_Core/src/Diagnostics/CrashHandler.cpp:92-93`). Bionic hat `<execinfo.h>` erst ab API 33. Mit
`aarch64-linux-android33` gleiche Datei: 0 Fehler. Behebung bei minSdk 29: `#if __ANDROID_API__ >= 33`
oder `_Unwind_Backtrace` (S, ½ AT). Andere Fehlerarten (fehlende Header, Typen, Plattform-Syscalls): **keine**.

**Bilanz der Datenbank (303 Einträge in den vier Zielen) [gemessen]:** 290 `.cpp` (in der Probe), 5 `.mm` (Metal/Apple,
laufen nicht auf Android), 1 Vendor (`bc7enc.cpp`, echt kompiliert, siehe 2), 1 `.c` (`glad.c`, der Desktop-GL-Lader, nicht für Android),
6 Dateien seit dem 7.12. entfernt oder umbenannt (`TerrainSystem`, `LandscapeHlodBaker`, `LandscapeHlod`, `RvtProducer`,
`RvtBaseBake`, `WaterSurface`; keine neuen Namen in der Differenz zu `git ls-files`, also gelöscht oder zusammengelegt).

**Grenzen der Probe (wichtig):**
- Nicht geprüft: Metal-, D3D- und Windows-Dateien (laufen auf Android nicht; Metal ist `.mm`, D3D und die 7
  Windows-Dateien stehen nicht in der Mac-Datenbank). Die 3 OpenGL-Dateien wurden mitgeprüft (fehlerfrei), obwohl
  Android sie nicht bauen würde.
- `-fsyntax-only` findet **kein** Linkproblem und keine falsche Laufzeit-Annahme. Dateien, die bei `__linux__` den
  Desktop-Zweig nehmen (z. B. `/proc`, `posix_spawn`, `dlopen` aus Pfaden), kompilieren, laufen aber auf Android
  eventuell anders. Beispiel: `GameApplication` bricht ab, wenn `SDL_GetBasePath` leer ist (siehe 5).
- Die Defines stammen vom Mac-Build (z. B. `HE_HAVE_SHADERC=1`), nicht von einer echten Android-Konfiguration.
- Was fehlt: ein Link der gesamten Engine zu `libmain.so`. Der wäre der nächste Beleg (Teil der Probe, 3–5 AT).

## 2. Abhängigkeiten mit dem NDK

**Aufbau [gemessen]:** ein Wegwerf-CMake-Projekt (`/tmp/ndkdeps`, nicht im Repo) mit dem NDK-Toolchain-File
(`arm64-v8a`, `android-29`, Release) und denselben Quellen und Optionen wie das Wurzel-`CMakeLists.txt`.
**639 von 639 Bauschritten, 0 Fehler.** libSDL3.so ist mit 16-KB-Seitenausrichtung gelinkt (LOAD-Align 0x4000)
**[gemessen]**, das Play-Pflichtkriterium für targetSdk ≥ 35 ist damit für NDK r30 ohne Zutun erfüllt.

| Abhängigkeit | Ergebnis | Beleg |
|---|---|---|
| SDL3 (release-3.2.14) | baut als `libSDL3.so` (9,4 MB), bringt `android-project` mit | [gemessen]; `sdl3-src/android-project` vorhanden |
| Jolt v5.5.0 | baut (`libJolt.a` 43 MB Archiv) | [gemessen]; `JPH_PLATFORM_ANDROID` in `Core.h:83` |
| Lua 5.4.7 | baut | [gemessen] |
| lz4 1.9.4, zstd 1.5.6 | bauen (der Wurzel-CMake fällt ohne System-Bibliothek auf Quellen zurück) | [gemessen] |
| mbedTLS 3.6.7 (`HE_PREFER_MBEDTLS`) | baut | [gemessen]; auf Android ist OpenSSL nicht vorhanden, mbedTLS also Pflicht |
| glslang 15.4.0 + SPIRV-Cross | bauen (`libglslang.a` 57 MB Archiv, SPIRV-Cross-Archive zusammen 66 MB; das ist Archivgröße, nicht der Beitrag zur `.so`) | [gemessen] |
| miniaudio | Android-Backends AAudio/OpenSL im Header (`MA_HAS_AAUDIO`, `MA_HAS_OPENSL`, `src/HE_Scene/vendor/miniaudio.h:6685,6688`). Die Übersetzungseinheit mit `MA_IMPLEMENTATION` ist `src/HE_Scene/src/AudioEngine.cpp:11`; sie wurde **echt kompiliert** (`clang++ --target=aarch64-linux-android29 -c -O1`): 0 Fehler, 16 s. Gelinkt nicht | [gemessen] |
| bc7enc (`src/HE_Core/vendor/bc7enc/bc7enc.cpp`, einzige Vendor-Datei der vier Ziele) | echt kompiliert (`-c`), 0 Fehler, Symbole `bc7enc_compress_block` im Objekt | [gemessen] |
| meshoptimizer, recast, sqlite3, astcenc | **nicht gebaut**; reines C/C++, SIMD-Pfad bei astcenc auf arm64 NEON | [angenommen] |
| Steam Audio (libphonon), Python-Einbettung, SFTP/libssh2, Assimp, Streamline/XeSS/FSR-Blobs | gehören nicht auf Mobil, schalten sich per Option bzw. dlopen-Fehlschlag ab; wie bei iOS aus | [angenommen]; iOS-Branch hat sie schon so aus |

Nicht gebaut sind außerdem Tracy und alle Editor-Ziele (gehören nicht zu HorizonGame).
`find_package(Vulkan)` findet unter dem NDK-Toolchain `libvulkan.so` und die Header im Sysroot (`HE_VULKAN_ENABLED`
würde damit wahr) **[gemessen]**.

## 3. Vulkan auf Android

### 3a. ASTC im Uploader und BC7-Kaltpool

- **Uploader [Code]:** `VulkanRenderer.cpp:11835` (`uploadTextureImage`). Der Kommentar bei `:11848` sagt es: ASTC ist
  „Metal-only and never packed for Vulkan". Die `switch` kennt RGBA8, BC7, BC3, BC1, BC4, BC5, alles andere gibt
  `false` zurück (kein ASTC). Fehlt dem Gerät ein BC-Format, expandiert die CPU BC1/3/4/5 zu RGBA8
  (`textureFormatCpuDecodable`, `:11877-11889`); **BC7 hat keine CPU-Expansion** (die Funktion deckt BC1/3/4/5 ab), das
  Material bliebe auf Mali-ähnlichen Geräten untexturiert. (Die Zeilen 9663/6739/7164 der Aufgabe sind seit den
  letzten Commits verschoben; heute: Uploader 11835, Kaltpool 8869-8910 und 9315-9331, Encode-Probe 9547-9552.)
- **ASTC-Einbau [Code]:** `TextureFormat::ASTC_4x4` gibt es (`Assets.h:695`), ebenso den Encoder
  (`BlockFormat::Astc4x4`, `BlockEncode.h:15`) und den Export-Weg (iOS: „Auto = ASTC 4x4", `ProjectExporter.h:213`).
  ASTC 4x4 hat dieselbe Blockgröße wie BC7 (16 B je 4x4), die Pegelrechnung (`textureLevelBytes`) bleibt gleich.
  Einbau: ein `case` auf `VK_FORMAT_ASTC_4X4_{SRGB,UNORM}_BLOCK` (**S**, 1 AT mit Test auf lavapipe).
- **Features nicht aktiviert [Code]:** der Renderer aktiviert kein `textureCompression*`-Feature beim Anlegen des Geräts
  (`grep textureCompression` in `VulkanRenderer.cpp`: 0 Treffer; `coreEnable` setzt nur Tessellation, Int16 und
  Storage-Image-ohne-Format, `:2479-2495`). **Ob das auf Android ein Fehler ist, ist offen:** die Spezifikation sagt allgemein,
  ein unterstütztes Feature müsse zum Nutzen aktiviert werden, und bei den drei Kompressions-Features, „if the feature is not
  enabled" könne man `vkGetPhysicalDeviceFormatProperties` „as normal" nutzen; ob ein so gemeldetes Format ohne Feature benutzbar ist,
  steht dort **nicht ausdrücklich** ([Vulkan-Spec, Features](https://docs.vulkan.org/spec/latest/chapters/features.html),
  gelesen durch einen Unter-Agenten, Formats-Kapitel nur zur Hälfte). Der Uploader fragt `vkGetPhysicalDeviceFormatProperties`
  (`:11879-11889`) und liegt damit auf der sicheren Seite. **Der echte Fehler ist der Kaltpool:** `rvtMakeImage` legt BC7-Bilder an
  ohne Format-Abfrage (`:8786-8801`), vgl. unten. Das Feature beim Gerätebau mitzuschalten, wenn die GPU es hat, ist trotzdem
  billig (S, 3 Zeilen) und vermeidet die Frage **[Entscheidung, Empfehlung]**.
- **BC7-Kaltpool des RVT [Code]:** `rvtMakeImage(VK_FORMAT_BC7_*)` in `:9321-9322` (Anlage mit 1 Slice) und `:8887-8889`
  (Wachstum). Er hängt an `m_matRvtCold` (`:4241`), also an Descriptor-Limits, **nicht** an der BC-Fähigkeit des Geräts.
  Schlägt `vkCreateImage` fehl, fällt der Code leise zurück: Kaltseiten gehen nie an, die Bindings 44-46 zeigen auf
  das weiße Array (`:9330`, `:13423`). Das ist ein brauchbarer Rückfall, aber nur wenn der Treiber den Fehler
  meldet statt abzustürzen **[angenommen]**.
  - **Abschaltbar heute:** `HE_RVT_COLD=0` (Umgebungsvariable, `:9547`) verhindert nur das Einschalten und die Encodes,
    nicht die Anlage der 1-Slice-BC7-Bilder. Android hat keine Umgebungsvariablen im Spiel.
  - **Empfohlen:** Kaltpool auf ASTC 4x4 umstellen (Encoder `encodeBlocks(Astc4x4)` gibt es, Metal nutzt ihn) und das
    Format aus den Geräteeigenschaften wählen. Aufwand **M** (2–3 AT): Format-Wahl an drei Stellen, die Encode-Probe
    in `:9551` auf das gewählte Format, Test. Die CPU-Kosten des Encoders auf einem Handy-Kern sind **nicht gemessen**.
  - Billigere Variante: RVT-Kaltpool auf Android aus (`m_matRvtCold=false` bei fehlendem BC), Speicher dafür höher
    **[Entscheidung offen]**.

### 3b. Vulkan-Version und Features gängiger GPUs

- **Was der Renderer verlangt [Code]:** Instanz 1.0 oder 1.2 je nach Loader (`:2066-2074`). Optional und mit Fallback:
  Tessellation (`:2484`), Hardware-Raytracing (`:2442`, sonst Software-GI), Timeline-Semaphore, `shaderInt16`. Mindestgrenzen:
  Compute 8x8x4 / 256 Invocations und 14 Sampler je Stufe für den Fog-Inject (`:22143-22147`); die Material-Layouts
  rechnen gegen `maxPerStageDescriptorSamplers` und sagen RVT/Cold/Landscape ab, wenn es nicht passt (`:4213-4245`).
  Die meisten mobilen GPUs liegen bei 1.1 mit 16+ Samplern **[angenommen]**; die Layout-Logik fängt das ab,
  ob der Rest dann noch gut aussieht, ist ungetestet.
- **Android-Vorgaben [Web, angenommen]:** Geräte, die mit Android 10 starten, sollen Vulkan 1.1 liefern, ab Android 13 1.3,
  Android 16 1.4 ([source.android.com: Implement Vulkan](https://source.android.com/docs/core/graphics/implement-vulkan)).
  Das Android Baseline Profile schreibt ASTC/ETC2-Texturkompression vor
  ([Android Vulkan Profiles](https://developer.android.com/ndk/guides/graphics/android-vulkan-profile)). Passt zu
  „Vulkan-only auf Android" aus der Vorlage.
- **Je GPU-Familie [Web, gpuinfo.org, abgerufen 12.12.2026]:** Geräte mit Bericht im letzten Jahr
  ([Geräteliste Android, Recent 1y](https://vulkan.gpuinfo.org/listdevices.php?platform=android&age=recent), Filter
  „Versions" und GPU-Spalte; BC aus [Abdeckung textureCompressionBC](https://vulkan.gpuinfo.org/listdevicescoverage.php?feature=textureCompressionBC&platform=android)
  je Vendor, alle Jahre; Sampler aus [Werteverteilung](https://vulkan.gpuinfo.org/displaydevicelimit.php?name=maxPerStageDescriptorSamplers&platform=android), letztes Jahr):

  | Familie (Vendor) | Geräte | ≥ 1.1 | ≥ 1.3 | ≥ 1.4 | BC ja / nein (Geräte) | Sampler je Stufe |
  |---|---|---|---|---|---|---|
  | Adreno (Qualcomm) | 645 | 642 (99,5 %) | 383 (59 %) | 105 (16 %) | 849 / 1068 (44 %) | 16 nur Adreno 5xx, sonst ≥ 128 |
  | Mali (ARM) | 648 | 637 (98 %) | 405 (63 %) | 35 (5 %) | 11 / 1422 (< 1 %) | ≥ 128 |
  | PowerVR (ImgTec) | 90 | 90 (100 %) | 33 (37 %) | 7 (8 %) | 0 / 332 | 32 (Rogue GE83xx/GM9446, BXM) |
  | Xclipse (Samsung) | 28 | 28 | 28 (alle) | 3 (11 %) | 1 / 39 | ≥ 128 |

  Gerätezahlen sind Modelle mit Bericht, keine Marktanteile. ASTC/ETC2 liegen über alle Geräte bei 99,93 % (oben), also in jeder
  Familie. **Folgen:** (1) **Vulkan 1.1 als Mindestversion** trifft praktisch alle Geräte; 1.3 schlösse rund 40 % der Adreno/Mali-
  und knapp zwei Drittel der PowerVR-Geräte aus. Der Renderer verlangt 1.0/1.2 (oben) und passt. (2) **BC nirgends voraussetzen**:
  nur Adreno meldet es nennenswert, Mali und PowerVR praktisch nie; ASTC als Standard bleibt richtig. (3) **Sampler**: alle Familien
  haben ≥ 16, der Fog-Inject (14) läuft überall; auf Adreno 5xx (16) und PowerVR Rogue (32) kann die Absage von RVT/Cold/Landscape
  in den Material-Layouts (`:4213-4245`) greifen; ob und wie es dort aussieht, ist ungetestet. (4) Tessellation melden 93,9 % aller Android-Geräte
  (Core-1.0-Features); der Fallback bleibt nötig.
- **Swapchain-Rotation [Code]:** `sci.preTransform = caps.currentTransform` (`:2959`). Auf Android meldet ein quer
  gehaltenes Handy oft `ROTATE_90`; die Engine rendert aber ohne Gegendrehung der Projektion, das Bild stünde schief
  oder die Auflösung vertauscht **[angenommen]**. Lösung: auf `IDENTITY` setzen (Compositor dreht, kostet Strom) oder
  Pre-Rotation in der Kamera. **S–M**, am Gerät zu prüfen.

## 4. Shader: Übersetzung beim Laden

Stand aus `docs/asset-export-audit-2026-11-01.md` Abschnitt 11/12 und am Code gegengeprüft:

- **Nur Vulkan bekommt im PSHD echtes SPIR-V** (Abschnitt 11), und der Vulkan-Renderer liest gebackene **Forward**-Varianten
  (`:4789-4793`, `precompiledFor(…, Vulkan)` `:12299`). **G-Buffer, instanzierter Vertex und Partikel bäckt das Pak für Vulkan
  nicht** (Abschnitt 12: „Vulkan und D3D11/12: bäckt weiter keine Zwillinge, ihre Renderer lesen sie nicht"). Bei Vulkan
  übersetzt das Spiel diese also weiter beim Laden.
- **Eingebaute Shader der Engine sind Quelltext im Binär und werden beim Start mit glslang übersetzt [Code]:**
  direkte `he::shaderc::compile`-Aufrufe in `VulkanRenderer.cpp` (Himmel `:14569`, `:14727`, RVT-Pack `:9079`) und
  `VulkanLandscape.cpp`, dazu die ganze `MaterialShaderLibrary` (Fullscreen, Fog, Deferred-Resolve, Landscape…).
- **Ohne glslang (`HE_HAVE_SHADERC` aus) fallen Funktionen weg [Code]:** an acht Stellen in `VulkanRenderer.cpp`
  (`:5323` Decals, `:5416`, `:9074` RVT-Page-Pack, `:19515` SSR u. a., `:22122` Fog-Volume): sie geben `false` zurück.
  Ein glslang-freies Android wäre also nicht „kleiner", sondern funktionsärmer.
- **Was vorgebacken werden müsste:** (1) die gesamte `MaterialShaderLibrary` und die Himmel/RVT-Shader als SPIR-V zur
  Build-Zeit (Header/Blob), (2) die G-Buffer- und Instanz-Varianten ins PSHD für Vulkan (`HpakWriter`-Bake, im Audit
  Abschnitt 12 für GL/Metal erledigt, für Vulkan nicht), (3) Partikel-Vorlagen. Das ist **M–L (4–7 AT)** und ein
  Eingriff in den Export für alle Vulkan-Spiele, nicht nur Android.
- **Billiger Einstieg [Empfehlung]:** glslang **in** die App packen (es baut mit dem NDK, siehe 2) und die Startzeit auf
  dem Gerät messen. Erst wenn Start/Ruckler auf Adreno/Mali zu lang sind, vorbacken. Beitrag von glslang zur `.so`
  und Startdauer: **nicht gemessen**. Ein Vulkan-`VkPipelineCache` gibt es schon (`:11559`); ob er auf Platte liegt,
  ist **nicht geprüft**. Auf Android gehört er nach `SDL_GetPrefPath` (internal storage).
- Das NDK bringt shaderc mit (`$NDK/sources/third_party/shaderc` vorhanden **[gemessen]**), die Engine nutzt aber
  glslang direkt; ein Wechsel lohnt nicht **[Entscheidung]**.

## 5. Pak aus dem APK

**Ist-Zustand [Code]:**
- `HpakReader` hält ein `std::ifstream` (`HpakReader.h:110`) und öffnet es an zwei Stellen (`HpakReader.cpp:29, 63`),
  liest an drei (`:39/:71/:97` Kopf und Tabelle, `:218` Daten) und springt mit `seekg` (`:196`). Alle Daten-I/O laufen
  also durch **eine** Klasse; ContentManager öffnet für Streaming-Jobs pro Job einen eigenen Reader mit dem Pfad
  (`ContentManager.cpp:1890-1897`), wegen „single ifstream, not thread-safe".
- Es gibt **kein mmap** im Pak-Pfad (`grep` fand keinen `mmap`-Treffer in `src/HE_Core/src`).
- **Ein APK-Asset ist keine Datei**, `std::ifstream` kann es nicht öffnen.
- **Das Spiel findet seine Daten über `SDL_GetBasePath`** (`GameLayout.h:33`). **SDL 3.2.14 gibt dort auf Android `NULL`
  zurück** (`SDL_sysfilesystem.c`: „The current working directory is / on Android", `SDL_Unsupported()`) **[Code, SDL-Quelle]**.
  `GameApplication.cpp:700-707` bricht dann ab („SDL_GetBasePath returned null"), und `:476-492` meldet,
  `config.json` sei nicht auffindbar. **Ein unveränderter HorizonGame zeigt auf Android nur ein leeres Fenster.**
  `SDL_GetPrefPath` liefert auf Android den internen Speicher (`SDL_GetAndroidInternalStoragePath`) und ist beschreibbar.
- SDL öffnet unter Android mit `SDL_IOFromFile` zuerst Dateisystem-Pfade (beginnend mit `/`), sonst APK-Assets über
  `AAssetManager_open`, mit `read`, `size` und `seek` (`AAsset_seek64`) (`SDL_iostream.c:802ff`, `SDL_android.c:1801-1849`)
  **[Code, SDL-Quelle]**.

**Zwei Wege (Empfehlung: C, dann A bei Bedarf):**

| Weg | Inhalt | Aufwand | Haken |
|---|---|---|---|
| A: beim ersten Start entpacken | `data/` aus dem APK nach `SDL_GetPrefPath` kopieren, `dataDir()` darauf zeigen lassen; **HpakReader bleibt unverändert** | S–M (2 AT) | doppelter Speicher (APK + Kopie), erster Start dauert; SDL 3.2.14 hat auf Android **kein** Auflisten der Assets (kein `Enumerate` in `src/core/android/SDL_android.c`, `src/filesystem/android/` hat nur `SDL_sysfilesystem.c`; `SDL_EnumerateDirectory` ist nur die POSIX-Variante für echte Verzeichnisse, `SDL_sysfsops.c:38`) **[Code, SDL-Quelle]**; der Export müsste eine Dateiliste mitgeben |
| B: `AAsset_openFileDescriptor64` + `pread` | Pak unkomprimiert im APK, Datei-Handle plus Versatz, volle wahlfreie Lesbarkeit | M (3 AT) | geht nur bei **unkomprimiertem** Asset (`noCompress` in Gradle); Rückgabe sonst <0 [Web, Vorlage] |
| C: `HpakReader` auf `SDL_IOStream` | zweite Quelle neben `ifstream`: Pfad beginnt mit Marke, `SDL_ReadIO`/`SDL_SeekIO` | M (3–4 AT) | `AAsset` ist nicht thread-sicher, passt aber: jeder Streaming-Job öffnet seinen eigenen Reader. `seek` auf **komprimierten** Assets muss lesen, also langsam: `noCompress` für `.hpak` ist Pflicht |

- Kleine lose Dateien (`config.json`, `project.hcfg`, `AppIcon.png`, `GameInstance.hcode`) liest die Engine mit
  `std::ifstream` von `dataDir()` (`GameApplication.cpp:724, 806, 990`). Das sind viele Stellen; deshalb bleibt **A für die
  kleinen Dateien** nötig, **C für das große Pak**. Das reicht, solange das Pak ins Basismodul passt (AAB-Limit pro Modul nach meinem Wissen 200 MB, [angenommen]).
- **Play Asset Delivery [angenommen, nicht geprüft]:** Install-time-Packs liegen im AssetManager (gleicher Weg wie C).
  Fast-follow/On-demand-Packs landen als echte Dateien im internen Speicher und lassen sich per Pfad öffnen (der heutige
  `ifstream` würde dort laufen). Beide brauchen die Play-Core-Asset-Pack-API (Java/NDK), also zusätzlichen Code und ein
  Play-Konto zum Prüfen. **Erst nötig, wenn das Pak nicht mehr ins Basismodul passt (~200 MB, [angenommen]).** Catania ist 96 MB mit Metal-Shadern, 213 MB als
  Kachel-Pak (`ios-port-2026-12-11.md`): das Kachel-Pak liegt schon über der Grenze, Catania ohne Kacheln darunter.
- Mod-Ordner (`data/Mods`) und Saves: Saves laufen schon über `SDL_GetPrefPath` (`GameApplication.cpp:525, 1017`).
  Mods auf Android = nicht im ersten Wurf.

## 6. Paketierung

- **HorizonGame ist eine ausführbare Datei** (`src/HE_Game/CMakeLists.txt:6`, `add_executable(HorizonGame WIN32 …)`) mit
  `main` in `main.cpp:13` und `SDL_main.h` schon eingebunden **[Code]**. Android lädt die App als Shared Library
  (`libmain.so`); SDLs `SDL_main.h` macht aus `main` den Einstieg `SDL_main`, den die Java-Hülle aufruft **[angenommen, aus SDL-Doku/Vorlage, nicht gebaut]**,
  das Ziel müsste `SHARED` statt `add_executable` sein. **S**
  (CMake-Weiche, wie `if(IOS)` auf dem iOS-Branch, `cmake/sdk/HorizonEngineGame.cmake`).
- **Java-Hülle:** SDL liefert `android-project` (Gradle, `SDLActivity`) mit **[Code]** (`sdl3-src/android-project`, plus
  `build-scripts/create-android-project.py`). Eine eigene Activity brauchen wir nicht. Die AAR/Prefab-Variante ist
  eine Alternative **[angenommen]**.
- **Build [angenommen, SDL-Vorlage und Vorlage-Doku]:** Gradle ruft CMake per `externalNativeBuild`, ABI `arm64-v8a` (x86_64 nur für den Emulator). minSdk 29, Pflicht
  `targetSdk` und AGP ≥ 8.5.1 für 16 KB (Vorlage; libSDL3 ist schon 16-KB-aligned, **[gemessen]**).
- **Signierung:** Debug-Keystore für Tests, Upload-Key für Play. AAB für Play, APK für Seitenladen **[angenommen]**.
  Android braucht dafür ein JDK, das Android SDK (`sdkmanager`, Build-Tools, `apksigner`, `bundletool`) und Gradle:
  **auf diesem Mac vorhanden ist `java` (`/usr/bin/java`), sonst nichts davon [gemessen]**.
- **Gameplay-Code:** wie bei iOS: GameLogic und HorizonCode-AOT **statisch in die App** kompilieren statt `dlopen`
  (`DynLib.cpp:46`). Android dürfte `dlopen` aus `nativeLibraryDir` zwar zulassen, aber der iOS-Weg
  (`HE_IOS_GAME_SOURCES`, Loader suchen die Exporte per `dlsym` im Programm) ist erprobt und wiederverwendbar.
- **Was der Export-Schritt bräuchte (analog `exportIosApp`, PR #260):**
  1. `ExportPlatform::Android` (`ProjectExporter.h:22`) und Zielname in `GameBackendRules.h`.
  2. **Backend-Vorgabe Vulkan:** `defaultBackendNameFor` liefert heute „Metal" nur auf macOS, sonst „OpenGL"
     (`GameBackendRules.h:90`), und `RendererFactory::Default()` wählt Metal/GL/D3D11/Vulkan nach Kompilat
     (`RendererFactory.cpp:89-105`). Android muss Vulkan fest wählen und die PSHD-Varianten für Vulkan backen.
  3. Texturen: ASTC 4x4 (Export-Auto-Wahl um Android erweitern, `ProjectExporter.h:213`).
  4. Das Gradle-Projekt aus einer Vorlage füllen (Paketname, Version, Icon, `data/`-Dateiliste), `gradlew assembleRelease`
     oder `bundleRelease` aufrufen, signieren, Datei nach `Export/` legen.
  5. Auf Windows/Linux/macOS gleich: Android SDK + NDK + JDK als **Voraussetzung des Editors**, nicht gebündelt
     (zu groß), mit klarer Fehlermeldung wie bei fehlendem Xcode. Die Engine-Bibliotheken je ABI als vorgebautes SDK
     (wie `EngineSDK-iphoneos`) liefern.
  **L (5–8 AT)**, davon der größte Teil Gradle/SDK-Erkennung auf drei Hostsystemen.

## 7. Lebenszyklus und Wiederverwendung aus iOS

**Lebenszyklus heute [Code]:** auf `release/0.9.0` wertet die Engine keine `SDL_EVENT_WILL_ENTER_BACKGROUND`/
`DID_ENTER_FOREGROUND`/`LOW_MEMORY` aus. Im Vulkan-Renderer gibt es **keinen** Umgang mit `VK_ERROR_SURFACE_LOST_KHR`
(`grep` 0 Treffer); `VK_ERROR_OUT_OF_DATE_KHR` löst `recreateSwapchain()` aus (`:790, :1105`), mehr nicht.

**Android-Eigenheit [angenommen, Android/SDL-Wissen]:** beim Wechsel in den Hintergrund zerstört das System das native Fenster;
die `VkSurfaceKHR` ist danach ungültig (`SURFACE_LOST`), beim Zurückkehren gibt es ein **neues** Fenster. Es genügt
nicht, die Swapchain neu zu bauen: `vkDestroySurfaceKHR` + `SDL_Vulkan_CreateSurface` + neue Swapchain, Framebuffer-
Abhängigkeiten (`m_swapExtent`, Framebuffers/Views) mit. Der Renderer hat den Surface-Zugriff an zwei Stellen
(`:2184`, Hauptfenster; `:3213`, Zweitfenster) und das Aufräumen in `:508, :2869`. **M (2–3 AT)**; der schwierigste Teil ist,
dass es ohne echtes Gerät nicht sicher zu prüfen ist.

**Aus iOS wiederverwendbar (PR #260, Post `ios-spike` Schritt 5/6) [Code auf dem iOS-Branch, hier nicht gebaut]:**
- **Event-Watch in `Application.cpp:526-542`** (`SDL_AddEventWatch`, `m_suspended`, `OnSuspend(bool)`, Neuzeichnen nach
  `DID_ENTER_FOREGROUND`): SDL3 sendet dieselben Ereignisse auf Android. Die Schleife parkt dort wie auf iOS.
  **Wiederverwendbar ohne Änderung.** Android braucht zusätzlich: bei `WILL_ENTER_BACKGROUND` die GPU-Arbeit beenden
  und die Surface freigeben, bei `DID_ENTER_FOREGROUND` neu anlegen (Renderer-seitig, siehe oben; ein `OnSuspend`-Haken
  im Renderer wäre die Stelle).
- **Touch (`Engine::Input::Touch`: count, position 0..1, id; Tippen als Linksklick fürs UI)**: SDL liefert
  `SDL_EVENT_FINGER_*` auf beiden Systemen. **Wiederverwendbar.** Android-Zusatz: Zurück-Taste (`SDLK_AC_BACK`),
  Bildschirmtastatur-Resize, Geräte mit Maus/Gamepad zugleich.
- **Safe-Area/Kameraausschnitt** (offen im iOS-Handoff, Schritt 2 der Next steps) trifft Android genauso (Cutout).
- **Statisch gelinkter Gameplay-Code** (`HE_IOS_GAME_SOURCES`): Muster übernehmbar, Name und CMake sind iOS-spezifisch.
- **Nicht übertragbar:** Metal-Pfade, Tile-Deferred (Memoryless), MetalFX, Xcode/Signierung, `MTLStorageModeShared`.
  Das Mobil-Qualitätsprofil (`RenderScale ≤ 0.5`, MetalFX) ist iOS-Messung; für Android braucht es **eigene Messwerte**
  und einen eigenen Upscaler (FSR1 ist schon da: `Fsr1.cpp`) **[Code]**.

## 8. Wie verifiziert wird

| Prüfung | Wo | Stand |
|---|---|---|
| Syntax aller Dateien mit dem NDK | auf dem Mac, `clang -fsyntax-only` | **[gemessen]**, Skript in `/tmp`, wäre als `scripts/` für die CI leicht zu übernehmen |
| Abhängigkeiten cross-bauen | Mac oder Linux-Runner | **[gemessen]** (639/639) |
| Link zu `libmain.so` (Gesamtengine) | NDK-Cross-Build | **offen**, gehört in die Probe |
| Vulkan-Renderer-Logik (ASTC-Upload, Kaltpool, Feature-Wahl) | `vulkan-lavapipe`-Job (`ci.yml:852`, Ubuntu 24.04, Mesa) | **vorhanden [Code]**. lavapipe kennt ASTC und ETC2 nach meinem Wissen [angenommen]; prüfbar mit einem Test, der `textureCompressionASTC_LDR` abfragt |
| Surface-Verlust, Rotation, Treiber (Adreno/Mali) | echtes Gerät | **nicht ersetzbar** |
| Android-Emulator in der CI | GitHub-Linux-Runner mit KVM (`reactivecircus/android-emulator-runner`) | [angenommen]; Emulator-Vulkan ist gfxstream oder SwiftShader, kein Treiber-Test; eignet sich für „startet, Fenster, Pause/Resume" |
| Vulkan auf diesem Mac | MoltenVK | **nicht prüfbar** für Android-Fragen (wie bei D3D, Memory `no-d3d-vulkan-work-on-mac`) |

Konsequenz: jeder Android-Schritt endet mit „auf dem Gerät gesehen" oder „nicht verifiziert". Mindestens **ein
echtes Gerät mit Adreno und eines mit Mali** sollten bereitstehen, bevor der Renderer-Block beginnt.
Android-Studio-AVD auf dem Apple-Silicon-Mac läuft arm64 nativ mit eigener Vulkan-Anbindung; ein Smoke-Test dort ist
möglich, **aber nicht installiert und nicht geprüft**.

## Aufwand je Block

| Block | Größe | AT | Ersparnis aus iOS |
|---|---|---|---|
| A Build-Weiche: CMake Android, `libmain.so`, SDL-Gradle-Hülle, `CrashHandler`-Fix, Link der Gesamtengine | M | 4–6 | iOS-Weiche als Muster |
| B Vulkan-Härtung: Feature-Aktivierung, ASTC-Upload, Kaltpool ASTC, Rotation, Surface-Verlust | **L** | 6–9 | keine (iOS ist Metal) |
| C Shader: glslang in der App, später Vorbacken inkl. G-Buffer/Instanz/Partikel für Vulkan | M–L | 4–7 | keine |
| D Pak und Daten: `SDL_IOStream`-Quelle, Entpacken der kleinen Dateien, optional PAD | M | 3–5 | keine |
| E Lebenszyklus + Touch + Android-Tasten | S–M | 2–3 | Event-Watch, Touch-API direkt |
| F Export-Ziel: `ExportPlatform::Android`, Gradle/SDK-Erkennung, Signierung, ASTC-Wahl | **L** | 5–8 | Muster `exportIosApp` |
| G Qualitätsprofil + Messung + Geräte-Matrix (Adreno/Mali), Sperrliste | **L** | 5–8 | Vorgehen, nicht die Zahlen |
| H CI: NDK-Cross-Build-Job, Syntax-Probe, optional Emulator | M | 2–4 | – |
| **Summe** | | **31–50** | |

Alles ±30 % **[angenommen]**, nicht gemessen. Block B, C, G hängen an Geräten.

## Risiken

| Risiko | Wahrsch. | Wirkung | Gegenmittel |
|---|---|---|---|
| Treiberfehler Adreno/Mali im Vulkan-Pfad (der ist auf Desktop-GPUs und lavapipe erprobt) | hoch | hoch | Geräte-Matrix ab der Probe, Sperrliste, Feature-Abfrage statt Annahmen |
| Frametime auf Mali/Adreno ohne Tile-Pfade deutlich schlechter als auf dem iPhone | mittel | hoch | iOS-Messung abwarten; Profil G früh messen |
| Beim Start glslang-Übersetzung zu langsam (Handy-CPU) | mittel | mittel | Startzeit messen, dann Vorbacken (C) |
| Leerer Bildschirm wegen `SDL_GetBasePath == NULL` (`GameApplication.cpp:707`) | sicher | hoch | in Block D zuerst lösen; steht in jeder Probe an erster Stelle |
| Speicher-Limits (LMK) bei großen Szenen | mittel | hoch | `LOW_MEMORY` auswerten (auch iOS-Lücke), Streaming-Budgets je Profil |
| SDL-Version: iOS-Branch hebt SDL auf 3.4.22, Desktop bleibt 3.2.14 | niedrig | niedrig | Android-Probe gegen beide prüfen; hier gebaut ist nur 3.2.14 |
| Abhängigkeit vom Android SDK/JDK auf allen Hosts des Editors | mittel | mittel | wie Xcode bei iOS: Voraussetzung, klare Meldung |
| Play-Regeln (targetSdk, 16 KB, AAB-Größe, PAD) ändern sich jährlich | mittel | niedrig | in Block F einmal prüfen, nicht jetzt festlegen |
| Pak > 200 MB (Basismodul-Limit) | mittel | mittel | PAD (D), erst bei Bedarf |

## Vorgeschlagene Schritte für ein eigenes Folgethema (Reihenfolge)

1. **Probe (3–5 AT):** CMake-Weiche `ANDROID`, Gesamtengine zu `libmain.so` linken (Fehler zählen), SDL-Gradle-Hülle,
   `CrashHandler`-Fix, `SDL_GetBasePath`-Ersatz (entpacken, Variante A), Vulkan-Feature-Aktivierung + ASTC-Upload,
   Testszene (Tutorial) **auf einem echten Gerät**, Frametime und Startzeit messen. Gate: Messwert → Entscheidung.
2. Surface-Verlust und Rotation (Block B Rest) + Event-Watch aus iOS übernehmen.
3. Pak aus dem APK (`SDL_IOStream`, Block D) mit Test gegen eine Fake-Quelle in `he_tests`.
4. Kaltpool ASTC + Texturwahl im Export; Tests auf lavapipe (`textureCompressionASTC_LDR`).
5. Shader-Vorbacken für Vulkan, **nur wenn** Schritt 1 eine zu lange Startzeit zeigt.
6. Export-Ziel Android (Block F) + Qualitätsprofil nach Messung (Block G).
7. CI-Job (NDK-Cross-Build + Syntax-Probe) so früh wie möglich, schon nach Schritt 1.

## Handoff

- **Topic / Step:** Hive #364, Schritt 9 (Android, nur Untersuchung). Keine Code-Änderung, nur diese Datei.
- **Fertig:** alle acht Punkte beantwortet, mit Marken. NDK r30 installiert (`/opt/homebrew/share/android-ndk`,
  außerhalb des Repos). Syntax-Probe 267 Dateien: 2 Fehler in `CrashHandler.cpp`. Abhängigkeiten SDL3, Jolt, Lua, lz4, zstd,
  mbedTLS, glslang, SPIRV-Cross: 639/639 Bauschritte grün.
- **Nachgetragen (Schritt 10, 12.12.):** Vulkan-Version, BC und Sampler-Grenze je GPU-Familie aus gpuinfo.org, Tabelle in Abschnitt 3b.
  Ergebnis: Mindestversion 1.1, ASTC statt BC, Sampler reichen überall für den Fog-Inject.
- **Nicht verifiziert:** Link der Gesamtengine; alles auf einem Gerät oder im Emulator; Startdauer glslang auf Handy; ob die Surface-Zerstörung bei Pause wirklich so abläuft;
  die Download-Größe der `.so`; meshoptimizer/recast/sqlite/astcenc mit dem NDK gebaut (Annahme); miniaudio ist kompiliert, nicht gelinkt.
- **Entscheidungen:** keine getroffen. Vorschläge: ASTC statt BC als Standard; glslang zuerst in die App; Pak per
  `SDL_IOStream`, kleine Dateien entpacken; Android als Folgethema mit der Probe als erstem Schritt (iOS-Messung liegt vor).
- **Abweichung von der Aufgabe:** die Zeilenangaben `VulkanRenderer.cpp:9663/6739/7164` stimmen nicht mehr (Code seit der
  Vorlage verändert); die richtigen stehen in Abschnitt 3.
- **Fallen:** (1) `SDL_GetBasePath` gibt auf Android `NULL`, ohne Gegenmittel ist die App leer. (2) Der Kaltpool des RVT legt BC7-Bilder
  ohne Format-Abfrage an (`rvtMakeImage`); `textureCompression*` wird nirgends aktiviert (ob nötig: Spec nicht eindeutig). (3) zsh: `$R:src` ist ein Modifier, `${R}:src` schreiben. (4) `ninja` liegt
  nicht im `PATH`, nur in CLion. (5) Die Mac-`compile_commands.json` im Hauptbaum ist vom 7.12.; Pfade auf den Worktree umbiegen.
- **Nächste Schritte:** Entscheidung des Menschen (Folgethema ja/nein), dann Schritt 1 der Liste oben.
