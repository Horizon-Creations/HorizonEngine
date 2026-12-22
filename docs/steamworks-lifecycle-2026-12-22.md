# Steamworks: Lifecycle in der Game-Loop (Hive #359, Schritt 3)

`HE::SteamService` (`src/HE_Scene`) lädt `steam_api` zur Laufzeit aus dem Ordner der Engine-Bibliothek und
ruft Init, RunCallbacks und Shutdown. Ohne SDK, ohne Bibliothek oder ohne Steam-Client: eine Log-Zeile
`Steam: unavailable (...)`, alles Weitere tut nichts.

## Handoff

- **Topic / step:** Hive #359, Schritt 3.
- **Gebaut:**
  - `src/HE_Scene/include/HorizonScene/SteamService.h`, `src/HE_Scene/src/SteamService.cpp`.
  - `src/HE_Scene/src/SharedLibrary.h`: Laden/Symbole/Modulordner, aus `SteamAudio.cpp` herausgezogen.
  - `GameApplication.cpp:670` `init` (in `CreateRenderer`), `:3291` `runCallbacks` (Scope `SteamCallbacks`),
    `:4226` `shutdown` (Ende von `OnShutdown`).
  - `tests/test_steam_service.cpp`.
- **Symbolnamen:** Gesucht wird `SteamAPI_InitFlat` (seit SDK 1.59), nicht `SteamAPI_Init`. Dass Letzteres im
  Header inline (also nicht per Namen ladbar) ist, ist **ungeprüft**: Es stützt sich auf zwei fremde Bindings
  (steamworks-rs ruft `InitFlat`, Steamworks.NET `SteamInternal_SteamAPI_Init`), nicht auf das SDK. Dazu
  `SteamAPI_RunCallbacks`, `SteamAPI_Shutdown`. Kein Linken.
- **Verifiziert** (macOS, M5):
  - Release: `HorizonGame`, `HorizonEditor`, `he_tests` bauen; `test_steam_service` 3/3, `test_audio` 70/70,
    `test_audio_formats` 22/22; voller Build und `ctest` 419/419 (ohne SDK). Danach nur noch `HE_API` an der
    Klasse entfernt: neu gebaut, `test_steam_service`, `test_audio_formats` und der Spiellauf wiederholt.
  - Dev-Zweig mit `HE_GAME_DEV_HOTKEYS` in `GameApplication.cpp`: per `-fsyntax-only` geprüft, nicht gelinkt.
  - Unoptimiert: nur `test_steam_service.cpp` + `SteamService.cpp` mit `-O0 -g` einzeln gebaut, 3/3. **Kein**
    voller Debug-Build.
  - Mit **Attrappen-SDK** (selbst geschriebene Header + Mini-dylib): `HE_HAVE_STEAMWORKS` steht in `build.ninja`
    nur an `HorizonScene` (136 Zeilen), `steam_api` in keiner Regel; `SteamService.cpp` mit diesen Flags
    kompiliert und in einem Treiber gefahren: Bibliothek fehlt / zu alt / Init schlägt fehl / Init gelingt.
  - Spiel headless mit exportiertem Testprojekt, 60 Frames: eine Zeile
    `Steam: unavailable (built without ...)`, sauberes Shutdown, Exit 0.
- **Nicht verifiziert:** Kein echtes SDK, kein Steam-Client. Signaturen und Header-Namen sind nur gegen die
  Attrappe geprüft. Windows und Linux lokal nicht gebaut (CI). Frame-Kosten nicht gemessen.
- **Entschieden:**
  - `init` in `CreateRenderer`, nicht `OnInit`: Das Overlay hängt sich beim Erzeugen des Grafikgeräts ein.
  - `steam_appid.txt` (AppID **480**, Spacewar) nur, wenn das Spiel mit `HE_GAME_DEV_HOTKEYS` gebaut ist
    (Debug/RelWithDebInfo oder Option) und die Datei fehlt. Ein normaler Release-Build schreibt nichts.
  - Nur das Spiel. Der Editor (`EditorApplication`, auch Play-in-Editor) startet Steam noch nicht.
- **Fallen für die nächsten Schritte:**
  - **Export:** `ProjectExporter.cpp` (um `:1074`) kopiert jede Datei aus dem Runtime-Ordner. Eine dort von
    einem Dev-Lauf geschriebene `steam_appid.txt` käme in den Export → beim Export-Filter auslassen.
  - Das SDK liest `steam_appid.txt` aus dem **Arbeitsverzeichnis**, nicht zwingend aus dem exe-Ordner.
  - In einer `.app` ist `SDL_GetBasePath()` `Contents/Resources`, nicht der exe-Ordner.
  - `HE_API` ist das Makro von HorizonCore: An Klassen in `HorizonScene` hieße es unter Windows `dllimport`.
    Scene exportiert über die `.def`-Datei, also ohne Makro.
  - Mac mit iOS-SDK: Nach einer Header-Änderung bricht ein bestehender Build-Ordner bei `HorizonSDKiOS` ab
    (`release MISMATCH`, `verify()` in `scripts/build_engine_sdk.py`; nicht von diesem Thema). Abhilfe:
    das Skript einmal mit `--ios --profile release` von Hand laufen lassen.
  - Ohne Linken gehen `STEAM_CALLBACK`/`CCallResult` nicht ohne Weiteres: Callbacks per
    `SteamAPI_ManualDispatch_*` über dieselbe Symbolauflösung holen (dann ersetzt `RunFrame` `RunCallbacks`).
  - `HorizonGame` ohne `project.hcfg` stürzt im ersten Frame ab (`propagateTransforms`, Exit 139), auch ohne
    die Änderungen an `GameApplication`. Headless-Läufe brauchen ein exportiertes Projekt.
- **Nächste Schritte:** (1) `steam_api` neben die Engine-Bibliothek kopieren (bis dahin mit SDK von Hand).
  (2) Export-Filter für `steam_api` und `steam_appid.txt`. (3) Einmal mit echtem SDK bauen.
  (4) Callbacks (ManualDispatch), dann Achievements.
