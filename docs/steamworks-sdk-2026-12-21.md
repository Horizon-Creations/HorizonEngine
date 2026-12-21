# Steamworks-SDK: lokal einbinden (Hive #359, Schritt 2)

Das SDK liegt **nicht** in diesem Repo und wird nicht heruntergeladen.

## Einrichten

1. SDK mit einem Steamworks-Partnerkonto laden (partner.steamgames.com/downloads) und **außerhalb des Repos** entpacken.
2. Konfigurieren mit `-DHE_STEAMWORKS_SDK_ROOT=<Pfad>/sdk` (der Ordner mit `public/` und `redistributable_bin/`).
3. Die Statuszeile `HorizonEngine: Steamworks enabled (...)` bestätigt es. Ohne Pfad baut alles wie ohne Steam;
   `-DHE_ENABLE_STEAMWORKS=OFF` schaltet auch mit Pfad ab.

Stand heute setzt der Schalter nur `HE_HAVE_STEAMWORKS` und den Include-Pfad auf `HorizonScene`
(`cmake/HeSteamworks.cmake`, `src/HE_Scene/CMakeLists.txt`). `steam_api` wird weder gelinkt noch kopiert.

## Lizenz und Weitergabe

Für das SDK gilt Valves Steamworks SDK Access Agreement:
https://partner.steamgames.com/documentation/sdk_access_agreement

* Mit einem Spiel weitergegeben werden darf nur der Inhalt von `redistributable_bin/` (`steam_api64.dll`,
  `libsteam_api.so`, `libsteam_api.dylib`).
* Header, Import-Libs und der Rest des SDK gehören nicht in dieses öffentliche Repo.

## Handoff

**Konflikt zuerst:** Der Schritt verlangt, `steam_api.h` und die Runtime-Libs im Repo abzulegen. Die Lizenz erlaubt
das in einem öffentlichen Repo nicht (`docs/research/steamworks-entscheidung-2026-12-10.md`, Abschnitt 1). Es ist
nichts von Valve eingecheckt. Soll der Schritt wörtlich gelten, muss Connor das entscheiden.

- **Topic / step:** Hive #359, Schritt 2: Build-Schalter.
- **Gebaut:** `cmake/HeSteamworks.cmake` (Option `HE_ENABLE_STEAMWORKS`, `HE_STEAMWORKS_SDK_ROOT`,
  `HE_HAVE_STEAMWORKS`, `HE_STEAMWORKS_INCLUDE_DIR`, `HE_STEAMWORKS_LIB`); eine `include()`-Zeile in `CMakeLists.txt`;
  Define + Include auf `HorizonScene`.
- **Verifiziert** (NN-WS03, Windows x64, Release): Konfigurieren mit Default, OFF, Attrappen-SDK, unvollständigem
  Pfad; das Define steht nur mit Attrappe in `build.ninja` (135 Zeilen, alle `HorizonScene`), `steam_api` in keiner
  Regel; `HorizonEditor` und `he_tests` bauen (Default); `test_audio_formats` grün; voller `ctest`-Lauf 418/420:
  `sdk_example_project` lief ohne vcvars gestartet ins Leere (`rc.exe` fehlte) und ist einzeln in vcvars grün,
  `test_input_gamepad` bleibt rot (meldet nach Abziehen des virtuellen Pads noch ein verbundenes Pad). Plattform- und
  Flavour-Weiche (`app-*` = aus) per `cmake -D… -P cmake/HeSteamworks.cmake` geprüft.
- **Nicht verifiziert:** Es lag **kein echtes SDK** vor; Ordnerlayout und Dateinamen sind aus dem Gedächtnis bzw. der
  Recherche, keine Version getestet. macOS/Linux/iOS nicht echt konfiguriert. Mit Define nicht kompiliert (noch
  benutzt es kein Code).
- **Entschieden:** eigenes `cmake/He*.cmake` statt Block in der mit #364/#358 geteilten `CMakeLists.txt`;
  Plattformwahl über `CMAKE_SYSTEM_NAME` (`APPLE`/`UNIX` träfen auch iOS/Android/Emscripten).
- **Offen:** Export-Filter in `ProjectExporter.cpp` (neben `skippedPhonon`), sobald `steam_api` kopiert wird;
  `steam_appid.txt`.
- **Nächste Schritte:** (1) Laufzeit-Loader + Null-Backend in `HorizonScene` nach dem Muster `SteamAudio.cpp`.
  (2) Lib aus `HE_STEAMWORKS_LIB` neben die Binaries kopieren (Editor-Deploy, Spiel). (3) Einmal mit echtem SDK bauen.
