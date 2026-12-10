# Steamworks-Integration (Hive #359): Entscheidungsvorlage

Stand 10.12.2026, Recherche ohne Produktivcode. Hive-Thema 359, Release 0.9.0, Branch `claude/steamworks-integration`.
Markierung: **[gesichert]** = aus Valve-Doku oder dem Code belegt, **[unsicher]** = Sekundärquelle oder Schluss von mir.

## Empfehlung in drei Sätzen

1. Das Steamworks-SDK kommt **nicht** ins Repo (das Repo ist öffentlich, die Lizenz erlaubt nur die Weitergabe von
   `redistributable_bin`); gebaut wird gegen ein lokal entpacktes SDK (`HE_STEAMWORKS_SDK_ROOT`), `steam_api` wird
   wie Steam Audio zur **Laufzeit geladen**, und ohne SDK/Bibliothek baut und läuft ein Null-Backend mit sicheren Defaults.
2. Lobbys tragen im kleinsten Start nur die Verbindungsdaten der **bestehenden** HorizonNet-Session (Adresse/Port/Relay +
   Join-Code); ein `SteamTransport` (ISteamNetworkingSockets P2P über Valves Relay) folgt als zweiter Schritt, weil er
   NAT/CGNAT löst und keine IP preisgibt, aber für "zwei Clients finden sich" nicht nötig ist.
3. **Host-Migration aus dem Thema nehmen**: HorizonNet hat keine (im Code nicht vorhanden); Owner-Wechsel der Lobby
   beendet im ersten Wurf die Session sauber ("Host hat verlassen"), echte Migration wird ein eigenes Thema.

Aufwand: **~11 Arbeitstage** für das Thema in dieser Form (ohne SteamTransport und ohne Host-Migration),
**+3 Tage** SteamTransport, Host-Migration als eigenes Thema **≥ 5 Tage** [Schätzung].

## 1. Darf das SDK ins Repo?

* SDK-Lizenz (Steamworks SDK Access Agreement) [gesichert]: 1.1(a) erlaubt, das SDK "in source code form" nur lokal zur
  Entwicklung zu vervielfältigen; 1.1(b) erlaubt die Weitergabe **nur** des Ordners `redistributable_bin` mit dem Spiel;
  1.3 "Valve reserves all rights not explicitly granted". Header in einem öffentlichen GitHub-Repo sind damit nicht gedeckt.
  Quelle: https://partner.steamgames.com/documentation/sdk_access_agreement
* `Horizon-Creations/HorizonEngine` ist **public** (per GitHub-API geprüft). Also: keine Header, keine Libs im Repo.
* Download nur mit Steamworks-Partnerkonto (partner.steamgames.com/downloads) [gesichert]; ein Configure-Download wie bei
  Steam Audio/Streamline (`file(DOWNLOAD)` mit SHA-256) geht daher **nicht**.
* Öffentliche Spiegel (z. B. github.com/rlabrecque/SteamworksSDK) existieren, die Rechtslage ist unklar [unsicher] –
  nicht verwenden.
* Engine-Code, der das SDK benutzt, darf offen bleiben: Valve nennt MIT/BSD/Apache-2.0 ausdrücklich verträglich, nur
  Copyleft (GPL) ist problematisch. Quelle: https://partner.steamgames.com/doc/sdk/uploading/distributing_opensource
* `steam_api64.dll` / `libsteam_api.so` / `libsteam_api.dylib` (universal x64+arm64) dürfen mit dem exportierten Spiel
  ausgeliefert werden (redistributable_bin). Quelle: https://partner.steamgames.com/doc/sdk/api

**Folge für den Build:** `HE_STEAMWORKS_SDK_ROOT` (Pfad zum entpackten `sdk/`), Option `HE_ENABLE_STEAMWORKS`
(ON, wirkt nur wenn der Pfad gültig ist; sonst Status-Meldung, kein Fehler). CI baut ohne SDK (Null-Backend, alle Tests
grün). Wer Steam-Builds macht (Connor lokal, später ein CI-Job mit SDK aus einem privaten Secret/Cache), setzt den Pfad.

## 2. Vorbild im Code (Hive-Schritt 1)

* **Steam Audio** ist das passende Muster: `CMakeLists.txt:755-830` (Option, `HE_..._ROOT`, `HE_HAVE_...`, Lib neben die
  Binaries kopieren), Laden zur Laufzeit in `src/HE_Scene/src/SteamAudio.cpp` (dlopen/LoadLibrary, fehlende Lib =
  Feature aus), Export-Filter `src/HE_Core/src/Hpak/ProjectExporter.cpp:959-966` (Lib nur mitpacken, wenn das Projekt sie nutzt).
* Streamline/XeSS (`cmake/HeStreamline.cmake`, `cmake/HeXess.cmake`) zeigen dasselbe mit Datei-für-Datei-Hashes; der
  Download-Teil entfällt bei Steamworks (Partner-Login), der Rest (`_RUNTIME_FILES`, Lizenztexte neben die DLL) passt.
* Laufzeitladen über die **Flat-API** (`steam_api_flat.h`, C-Linkage, `SteamAPI_InitFlat` seit SDK 1.59) vermeidet
  Link-Abhängigkeit und Compiler-Mangling. Header werden trotzdem zum Kompilieren gebraucht (Signaturen, Callback-Structs).
  Quellen: https://blog.apicici.com/posts/2026/04/dynamically-loading-steamworks/ , https://partner.steamgames.com/doc/sdk/api
* Callbacks per `SteamAPI_ManualDispatch_*` statt `STEAM_CALLBACK`-Makros: passt zum poll-basierten Modell der Engine
  (wie `ITransport::poll`). Einhängepunkt im Spiel: `GameApplication.cpp:3594` (`m_netSession.update(gameDt)`), dort
  einmal pro Frame `RunFrame`/Dispatch. Valve empfiehlt einmal pro Frame, mindestens 1× pro Sekunde [gesichert].
* Aktuelles SDK: 1.65 (23.07.2026, u. a. `IsRunningOnSteamDeck()` entfernt) [unsicher, Sekundärquelle gamedev.net/Steam-News].

## 3. HorizonNet-Session-API (Hive-Schritt 10)

* Script/HorizonCode: `Net.Session.host/joinDirect/joinLan/leave/status/lastError/sessionId/joinCode`
  (`src/HE_Scene/src/EngineApi.cpp:8473-8495`, Doku `src/HE_Editor/HcNodeDocs.cpp:2269-2305`).
* C++: `NetGameSession` (`src/HE_Scene/include/HorizonScene/Net/NetGameSession.h:215-226`): `host`, `joinDirect`, und
  **`hostOn/joinOn(std::unique_ptr<ITransport>)`** – genau die Naht für einen Steam-Transport. `viaRelay()` (Z. 243) zeigt,
  dass der eigene Relay schon angebunden ist.
* `ITransport` (`src/HE_Net/include/Net/ITransport.h`): `update/send/poll/disconnect/connectionCount`, poll-basiert,
  SendModes. Ein `SteamTransport` über `ISteamNetworkingSockets` (`CreateListenSocketP2P`/`ConnectP2P` per SteamID)
  ist eine überschaubare Klasse; Join-Code-Prüfung bleibt in `NetGameSession` (Hello/Welcome).
* **Keine Host-Migration** in HorizonNet (grep `migrat` in `src/`: nichts). Schritt 16 setzt also etwas voraus, das fehlt.

## 4. Steam Networking gegenüber HorizonNet

| | HorizonNet heute | Steam Networking Sockets |
|---|---|---|
| NAT | UPnP/NAT-PMP, manuell, eigener Relay; CGNAT nur per Relay (`docs/networking-layer-design.md`, "Connectivity") | P2P mit automatischem Relay über Valves Backbone (SDR), IP bleibt verborgen [gesichert] |
| Plattformen | alle | nur mit laufendem Steam-Client |
| Replikation/RPC | vorhanden | keine – nur Transport |

Valve: `ISteamNetworking` (alt) ist deprecated; neu sind `ISteamNetworkingSockets` (verbindungsbasiert) und
`ISteamNetworkingMessages` (UDP-artig). Quelle: https://partner.steamgames.com/doc/features/multiplayer/networking
Ob SDR für P2P kostenlos für jede App gilt, steht dort nicht explizit [unsicher; nach allgemeinem Kenntnisstand ja].
Die Open-Source-Variante GameNetworkingSockets bietet kein Valve-Relay [unsicher] – kein Ersatz für HorizonNet.

**Entscheidung:** HorizonNet bleibt die Replikationsschicht, Steam wird höchstens ein weiterer `ITransport`.

## 5. Lobbys (ISteamMatchmaking) – was das Thema braucht

Quelle: https://partner.steamgames.com/doc/api/ISteamMatchmaking [gesichert]
* max. 250 Mitglieder; `SetLobbyData` nur Owner, Key ≤ 255 Zeichen; Schreibvorgänge werden gebündelt.
* `SetLobbyGameServer` (IP/Port und/oder SteamID) → `LobbyGameCreated_t` an alle – Alternative zu eigenen Metadaten.
* Owner verlässt → anderes Mitglied wird **automatisch** Owner (`LobbyDataUpdate_t`).
* `RequestLobbyList`: Filter vor jedem Aufruf, eine Suche gleichzeitig, 300 ms–5 s, Timeout 20 s; Default-Distanz = eigene
  und nahe Regionen (für Tests `Worldwide` setzen).
* Einladung: laufendes Spiel bekommt `GameLobbyJoinRequested_t`, sonst Start mit `+connect_lobby <id>` → Spielstart muss
  das Argument auswerten (fehlt im Schrittplan, als Teil von Schritt 14 ergänzt).

**Kleinster Start Lobby→Session:** Host ruft `Net.Session.host`, schreibt `he.addr`, `he.port`, `he.code`, `he.relay`
in die Lobby. Lobby-Daten sind auch für Suchende lesbar (sie dienen ja als Filter), deshalb den Join-Code nicht dort,
sondern in den **Member-Data des Owners** ablegen, die nur Mitglieder sehen [unsicher, im Test prüfen]. Der Beitretende
liest beides bei `LobbyEnter_t` und ruft `joinDirect`. Mit SteamTransport entfällt Adresse/Port: Host-SteamID = `GetLobbyOwner`.

## 6. Achievements, Stats, Rich Presence, Overlay, Cloud, Workshop

* Achievements/Stats: `ISteamUserStats::SetAchievement`/`SetStat`/`StoreStats`. Laut Facepunch-Wiki ist
  `RequestCurrentStats` seit neueren SDKs unnötig (Client lädt vor Spielstart) [unsicher].
  https://partner.steamgames.com/doc/features/achievements/stats_guide
* Rich Presence: `ISteamFriends::SetRichPresence`, Anzeige-Tokens werden im Partner-Backend gepflegt.
* Overlay: zeichnet sich in D3D/GL/Vulkan selbst ein. **macOS/Metal**: seit Jahren Berichte, dass es nicht erscheint
  (Unreal-Forum 2016–19, Unity-Forum 2024) [unsicher, kein Valve-Fix gefunden] → auf dem Mac Abnahme ohne Overlay
  akzeptieren oder ersatzweise Vulkan/MoltenVK testen.
  https://forums.unrealengine.com/t/steam-overlay-broken-on-macos-metal-opengl/367799 ,
  https://discussions.unity.com/t/steam-overlay-not-working-on-macos-ive-tried-everything-found-in-prior-threads/948105
* Cloud Saves: **Auto-Cloud braucht keinen Code** (Pfade im Partner-Backend) [gesichert] → nur Doku, kein Engine-Thema.
  https://partner.steamgames.com/doc/features/cloud
* Workshop (`ISteamUGC`): bleibt außerhalb (wie im Thema festgelegt), eigenes Thema nach 1.0.

## 7. Build und Auslieferung

* Entwicklung: `steam_appid.txt` neben die exe (aktuelles Arbeitsverzeichnis!), **nie** ausliefern; ProjectExporter muss
  sie auslassen. Testen ohne eigene AppID mit **480 (Spacewar)** [gesichert für Entwicklung, Lobbys/Achievements dort vorhanden].
* `SteamAPI_RestartAppIfNecessary(appId)` vor Init, wenn das Projekt eine AppID gesetzt hat (Projekt-Einstellung, neu).
* Export: `steam_api64.dll`/`libsteam_api.*` nur mitpacken, wenn das Projekt Steam aktiviert (Filter analog `skippedPhonon`).
* Web/Mobile/Konsole: kein `HE_HAVE_STEAMWORKS` → Null-Backend; Steam-Client fehlt → Init schlägt fehl → Null-Backend.

## 8. Aufwand (Arbeitstage, Schätzung)

| Schritte | Inhalt | Tage |
|---|---|---|
| 2 | CMake-Option + SDK_ROOT + Laufzeit-Loader + Null-Backend, Export-Filter, steam_appid.txt | 1,5 |
| 3–5 | Lifecycle (Init/Dispatch/Shutdown), Identität: API + Knoten + Hilfetexte | 1 |
| 6–9 | Achievements, Stats, Rich Presence, Overlay | 2 |
| 11–14 | Lobby erstellen/verlassen, Liste/Beitritt, Metadaten/Chat, Einladung + `+connect_lobby` | 3 |
| 15 | Lobby → `joinDirect` mit Metadaten | 1 |
| 16 (reduziert) | Owner-Wechsel → Session sauber beenden, Meldung an Script | 0,5 |
| 17–19 | Plattform-Guard, Tests Null-Backend, manuelle Prüfung zwei Clients | 2 |
| **Summe** | | **~11** |
| optional | `SteamTransport` (ISteamNetworkingSockets P2P) über `hostOn/joinOn` | +3 |
| eigenes Thema | echte Host-Migration in HorizonNet | ≥ 5 |

## 9. Risiken

1. **SDK-Lizenz/öffentliches Repo** – gelöst durch "nie einchecken"; CI-Abdeckung des Steam-Pfads fehlt ohne privates SDK.
2. **Kein automatischer Test des echten Steam-Pfads** (braucht zwei Steam-Konten/Rechner) – Schritt 19 bleibt manuell.
3. **Overlay auf Metal** evtl. nicht nutzbar [unsicher].
4. **Join-Code in öffentlichen Lobby-Daten** wäre lesbar → nur an Mitglieder geben (Member-Data/Chat) [prüfen].
5. **Host-Migration** fehlt in HorizonNet; ohne Scope-Kürzung ist das Thema nicht in 0.9.0 zu schaffen.
6. SDK-Updates ändern versionierte Flat-Namen (`SteamUserStats_v013`) – beim SDK-Wechsel Loader-Tabelle prüfen.
7. Eigene AppID kostet die Steam-Direct-Gebühr (100 USD) [unsicher, allgemein bekannt] – für Entwicklung reicht 480.

## Handoff

- **Topic / step:** Hive #359, Schritte 1 und 10 (Sichtung) erledigt; reine Recherche, kein Code.
- **Verifiziert:** Repo public (GitHub-API); Steam-Audio-Muster `CMakeLists.txt:755-830`, `ProjectExporter.cpp:959-966`;
  `NetGameSession::hostOn/joinOn` `NetGameSession.h:221-222`; `ITransport.h`; Script-Zeilen `EngineApi.cpp:8473-8495`;
  Game-Loop `GameApplication.cpp:3594`; keine Host-Migration (grep). Lizenzklauseln 1.1(a)/(b)/1.3 aus Valves Text.
- **Nicht verifiziert:** Overlay auf Metal heute; SDR-Kosten; Join-Code-Sichtbarkeit in Lobby-Daten; SDK 1.65 nur sekundär.
- **Entschieden:** nichts – Vorschlag wartet auf Connor (SDK lokal, Laufzeitladen, Host-Migration auslagern).
- **Nächste Schritte:** (1) Connor entscheidet die drei Punkte oben. (2) Schritt 2 nach Steam-Audio-Muster, mit
  Null-Backend zuerst, damit CI grün bleibt. (3) Schritte 3–9. (4) Lobbys 11–15 mit `joinDirect`. (5) optional SteamTransport.
