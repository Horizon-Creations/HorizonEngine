# Audio buses over the MCP bridge

A project's mixer (`AudioBusConfig`, the `audioBuses` block of the `.heproj`) could be reached from the
Audio Mixer window and, for its volumes, from scripts (`Engine.Settings.Audio`, `Engine.Audio.Mixer`), but
not from an MCP client. Three tools in `McpToolsSettings.cpp` close that:

| Tool | What it does |
|---|---|
| `audio_bus_list` | `{master, buses: [{name, volume, eq}]}`, in the mixer's order. Reads only. |
| `audio_bus_set` | `name` + any of `volume` (0..2), `eq`, `rename`. Creates a bus that does not exist. `Master` is the fader in front of all buses: `volume` only. |
| `audio_bus_remove` | `name`. Stops the voices on the bus, then drops it. Refuses `Master` and unknown names. |

`eq` has the `.heproj` form, `{"enabled": true, "bands": [{"type", "freq", "gainDb", "q", "enabled"}]}`, and
replaces the bus's whole EQ. `bands` is therefore required: `{"enabled": false}` alone would throw the bands
away. An entry of `audio_bus_list` can be sent to `audio_bus_set` as it is.

Rules, the same as `settings_set`'s: no Play gate, every write saves the project, the answer carries `persisted`
and `appliedToRunningEngine` (false without an audio device), a set also `created` and `changed`. Everything is checked before anything
is written, so a refusal changes nothing. Codes: `invalid_argument`, `not_found`, `already_exists`, `no_project`,
`write_failed`.

**A rename does not follow references.** Sources, clips and scripts name a bus by text. After a rename they fall
back (source's bus, else the clip's, else master), and the sounds playing on the old bus stop. The tool says so in
its description and in its answer.

## Fixed on the way

- **A removed last bus came back.** `ProjectManager::saveProject` reads the manifest, changes it and writes it
  back, but wrote `audioBuses` and `collisionLayers` only when they were not the default and never erased the old
  key. Both are erased first now.
- **"Master" was accepted as a bus name.** Scripts mean the fader by it, so such a bus could not be reached.
  `AudioBusConfig::add` refuses it, and the mixer window says why. A file that already has one **keeps** it, volume
  and EQ included, with a warning in the log. `audio_bus_list` notes it, and
  `audio_bus_set {name: "Master", rename: …}` gives it another name (that is the one case where `rename` on
  "Master" is allowed).
- **Solo outlived its bus.** Solo a bus in the mixer window, remove it over MCP, and every other bus stayed muted.
  The window now applies its mute/solo state every frame. Limit: only while it is drawn, so with the window closed
  the others stay muted until it is opened. And it remembers M and S by name, so a bus made again under the name of
  one that was removed over MCP starts with that one's M and S. Both end with the editor session.

## Handoff

- **Topic / step:** audio buses over MCP, single step
- **Branch / commit:** `claude/audio-bus-mcp`, the commit that adds this file, on release/0.9.0 @ 3837780c3 (pushed: no)
- **Done:** an MCP client lists, creates, changes, renames and removes the project's audio buses, in and out of Play.
- **Files touched:** `src/HE_Editor/McpToolsSettings.cpp` (from "audio_bus_list / audio_bus_set / audio_bus_remove"
  on), `src/HE_Editor/McpToolHooks.h` (`McpSettingsHooks::applyAudioBuses`), `src/HE_Editor/EditorApplication.cpp`
  (wiring, beside `applyCollisionLayers`), `src/HE_Core/src/Audio/AudioBusConfig.cpp` (`add`, `fromJson`),
  `src/HE_Tools/src/FileOps/ProjectManager.cpp` (`saveProject`), `src/HE_Editor/AudioMixerPanel.cpp`
- **Verified:** Windows, Release.
  - The whole `he_tests` binary before (7011 passed, 0 failed, 22 skipped) and after (7018, 0, 22). Each fix's test
    was seen failing without it, and the "Master" one also against a fix that only refuses the name in `add`.
  - A hidden editor on a copy of a small project, over the bridge: create, change, EQ, master, rename, refusals,
    remove, with the `.heproj` read after every step and again after a restart; the key is gone once the config is
    back to its default. An old "Master" bus survives an unrelated save and can be renamed.
  - During Play, with a looping source on the bus: a volume and EQ change tears nothing down, the rename stops
    exactly that one voice (engine log), Play goes on.
- **Not verified:** macOS and Linux builds; the change by ear (the engine's log and voice counts stood in for it).
- **Decisions taken:**
  - `applyAudioBuses` gets the name of the bus that went away. `AudioEngine::applyBusConfig` leaves buses alone that
    the config does not list (documented contract), so it cannot take the old one down by itself.
  - The mixer is changed before the file is written, as in the mixer window: if the save fails, what is heard and
    what the editor holds still agree.
  - An existing "Master" bus is kept, not renamed on load: a rename would drop its sources onto the fader and change
    the mix of a project that worked.
  - EQ values are refused instead of repaired. `AudioEq::fromJson` clamps numbers and reads an unknown type as a peak.
- **Decisions suggested, not taken:**
  - `saveProject` has the same fault for `theme`, `themeMode`, `bundleId` and `documentTypes`: cleared once, they
    come back from the old file.
  - `createNewProject` does not reset `audioBuses` and `collisionLayers`; a project made after another one was open
    in the same manager takes them along with its first save. Read in the code, not reproduced.
  - The manual's tool table ("What a client may do", source in the Website checkout) does not list the three tools.
- **Traps:**
  - After a change in HE_Core only, `he_tests` does not relink and keeps the old `tests/HorizonCore.dll`. Copy the new
    one there, or the tests run the old code.
  - Keys posted to a hidden editor window never reach ImGui (no SDL keyboard focus). To get into Play unattended:
    bind `play.toggle` to F8 in the `Keybindings` custom config entry and start with `HE_PERF_KEY_HOLD=F8`. F9 is the
    profiler's.
- **Next steps:** 1. The `saveProject` keys above, with the same test (`tests/test_project_settings.cpp`, "a mixer or
  collision matrix put back to its default leaves the .heproj"). 2. The manual's table.
