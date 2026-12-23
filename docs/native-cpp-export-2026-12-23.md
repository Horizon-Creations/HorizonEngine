# Native C++ classes in an exported game

A C++ project's classes (Engine/Class.h, `Source/`) did not run in an export at all, and the export
said "OK". Seen while building the game Sturmwerft, which was written in Lua because of it.

## What was wrong

| # | Cause | Where it is fixed |
|---|---|---|
| 1 | The export neither built nor copied the project's library | `ExportDialogPanel.cpp` `compileGameLogicFromSdk`, `ProjectExporter.cpp` `copyCompiledLibs` |
| 2 | The editor's own `GameLogic` links `HorizonScene`/`HorizonCore`, which no export has | `ExportSdkBuild.cpp` `makeGameLogicSpec`: built again against the SDK the game is built from |
| 3 | The game loaded the library after the GameInstance, the hosts and the scene had looked their classes up | `GameApplication::OnInit`, now right after the compiled HorizonCode |
| 4 | The startup scene had a random pak UUID, so its level script's key matched nothing (compiled HorizonCode level scripts too: they silently ran interpreted) | `ExportSettings::startupScenePath`, `startupSceneUuid` |
| 5 | A native level script was registered under `Scenes/X.hescene`, every host asks for `Content/Scenes/X.hescene` | `HcCodegen.cpp` `nativeClassesSource` |
| 6 | The editor's first Play had the order of 3; a library built outside Play was not loaded by the next one; a closed project's library stayed for the next project | `EditorApplication::startGameLogic`, `endProjectRuntime`, `GameLogicLoader::isCurrent` |
| 7 | A level script never got `onTick`, which the scaffold writes into every new one | `HorizonWorld::tickLevelScript` |
| 8 | After a scene switch the game kept the old level script's instance, which went on getting Fixed Tick | `GameApplication::swapToWorld` |
| 9 | "Pack only referenced assets" (on by default) did not read `Source/`, so what only C++ names was left out | `ReachFilter.cpp` `collectProjectTextRoots` |
| 10 | The editor's Create Object ran a native class of base Object as its empty graph | `EditorApplication`, `g_host.createObject` |

A library swap first takes every object of that library, also those only marked as removed
(`Runtime::releaseCompiled`): their deleter would otherwise run after the unload.

A C++ compile error now fails the export: there is no interpreter to fall back on. The shipped game
loads the file itself, without the editor's numbered hot copy (the folder may be read-only or
signed, and the integrity probe hashes every library in it).

## Handoff

- **Branch / commit:** `claude/native-cpp-export`, from release/0.9.0 @ 416f280d6
- **Files touched:** see the table; tests in `test_gamelogic_loader`, `test_gamelogic_build`,
  `test_project_exporter`, `test_export_sdk_build`, `test_cpp_scaffold`, `test_hc_inheritance`,
  `test_engine_native_classes`, `test_reach_filter`
- **Verified (Windows, MSVC Release, OpenGL):**
  - A witness project laid out as the scaffold does it (game instance, two level scripts, an entity
    class): before 0 of its 7 checks passed in the export, now all, plus no Fixed Tick for the
    unloaded level. Development export. In a Shipping export the same classes ran, by its log;
    its `onShutdown` was not seen (a release build has no exit hook, the run was killed).
  - Editor Play, driven by a temporary hook that is not in the commit: first Play, second Play with a
    fresh game instance, and Play after a rebuild outside Play run the current code.
  - A C++ error ends the export with a message; the earlier pak stays.
  - A Lua game exports and passes its own play tests as before.
  - ctest 423 of 423, `editor_help_audit.py --check`.
- **Only read, not run:** row 10; compiled HorizonCode in row 4; closing a project (row 6, the
  loader half is tested).
- **Not verified:** macOS and Linux (rpath `@loader_path` / `$ORIGIN`, codesign of the .app with the
  library in `Contents/MacOS/HorizonEngine`), an app-flavour runtime with C++, MSVC Debug trees.
- **Decisions taken:** the project's own CMakeLists builds the library (its flags and libraries
  count), not `HE_GAME_SOURCES` in the executable. Only `GameLogic` itself ships; other libraries
  have to be linked statically (said in the scaffold's README).
- **Open, seen on the way:**
  - iOS collects `Source/**/*.cpp` (`ExportDialogPanel.cpp`, `iosGame`), which takes in
    `Source/build` with CMake's compiler-check source, and does not write the registration anew.
  - Renaming or moving a scene (or a widget) does not update the target its C++ class asset names
    (CHUNK_HCNC, `AssetRefRetarget.cpp` and `ContentManager::retargetAssetReferencesInMemory`), so
    the script of a renamed level no longer runs, without a word.
  - `Engine::Scripting::GameInstance::onTick` is declared but nobody calls it (`onFixedTick` works).
- **Traps:** an export takes about a minute; a game closed within the first second can hang in
  `IntegrityProbe` after its shutdown (known, separate).
