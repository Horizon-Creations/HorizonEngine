#pragma once
#include <Types/Defines.h>
#include <Types/UUID.h>
#include <Application/DocumentTypes.h>   // AppDocumentType (what the export declares)
#include <Physics/CollisionLayers.h>     // the collision matrix the shipped build simulates with
#include <Audio/AudioBusConfig.h>        // the mixer buses the shipped build plays through
#include <Hpak/ProjectConfig.h>          // ExportPlan: the hcfg an export will write
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <cstdint>

// ─── Export target platforms ──────────────────────────────────────────────────
// The pak + project.hcfg are platform-neutral; the target only decides which
// game-runtime binaries ship and (in the editor) the output sub-folder. Host =
// the platform the editor is running on, served from <base>/../Game as always;
// cross-targets are served from <base>/../GameRuntimes/<Name>/ — a prebuilt
// runtime bundle the user drops there (built on that platform / CI).
// Declared up here because ExportSettings names one.
// iOS (Hive #364) exports from a Mac only: ExportSettings::iosRuntimeApp.
enum class ExportPlatform : uint8_t { Host = 0, Windows, MacOS, Linux, iOS };

// Which of the three runtimes an export ships (docs/he-apps-plan.md A3b). They
// differ in the two things that cost megabytes: how many renderers are linked,
// and whether a shader cross-compiler is present. A project picks its flavour
// from what it IS, not from a setting of its own — a game gets Game, an app gets
// one of the two App runtimes depending on Advanced Shader Effects.
//   Game        every backend of the platform, cross-compiler included
//   AppAdvanced one forward renderer, shaders from precompiled variants
//   AppBasic    the software rasterizer alone, no GPU stack at all
// The directory names are the enum's name(), and they are also what
// scripts/build_runtimes.py writes and HE_RUNTIME_DIR_NAME in the root
// CMakeLists.txt spells — one word, three places, deliberately identical.
enum class RuntimeFlavor : uint8_t { Game = 0, AppAdvanced, AppBasic };

struct HE_API ExportSettings {
    bool    compress = true;
    bool    encrypt  = false;
    // When set, the shipped game scans a Mods/ folder in its data folder (data/Mods) and
    // mounts every .hpak there as an overlay on the base pak (same UUID replaces,
    // new UUID adds — including the packed startup scene).
    bool    enableModSupport = false;
    // Ship the development hotkeys (V, F10 stats card) in the game: the Development
    // export profile sets it, Shipping does not. See ProjectConfig::devTools.
    bool    devTools = false;
    uint8_t key[32]  = {};
    // When non-empty, all files in this directory (the game runtime binaries:
    // executable + dylibs/DLLs) are copied into outputDir so the export is
    // self-contained and runnable on the target machine.
    std::filesystem::path gameRuntimeDir;
    // Ship EVERYTHING Python from the runtime dir: the interpreter
    // (python3XY.dll / libpython3.X.so / .dylib), the stdlib (pythonXY.zip +
    // <Exe>._pth + lib-dynload) and the HorizonPython backend plugin. The editor
    // sets it only for Python-language projects; every other language ships none
    // of it and saves 15-30 MB depending on platform.
    //
    // It was called bundlePythonStdlib and covered only the stdlib, because the
    // interpreter could not be left out: HorizonScene linked it, so a game
    // without libpython did not start at all. Since the backend became a
    // runtime-loaded plugin that link is gone, and the flag means what its name
    // now says.
    bool bundlePython = false;
    // The engine-wide default-content root (EditorDeps/EngineContent — what
    // ContentManager::engineContentRoot() returns). Its assets are packed into the
    // same .hpak addressed as "Engine/<rest>", exactly the paths the editor stores
    // in references. WITHOUT it a shipped game cannot resolve a single built-in
    // asset: the engine content lives beside the EDITOR, never inside the project,
    // so every scene reference to a default primitive dangled and the renderers'
    // missing-mesh fallback drew the default cube in its place. Empty → engine
    // defaults are not packed (the pre-existing behaviour; tools that pack a bare
    // directory keep it).
    std::filesystem::path engineContentDir;
    // The per-machine EngineContent download cache (GlobalState::engineContentCacheDir())
    // — the resolver's THIRD "Engine/" tier, after the project override and
    // engineContentDir. Content that lives only on the EngineContent server (the
    // landscape texture arrays since Thema 177) reaches the editor through it and
    // nowhere else, so a pak built without it baked M_AutoLandscape's texture refs
    // to null UUIDs and the game drew the landscape white. Packed as a fallback
    // root: it only fills "Engine/" paths engineContentDir does not have. Ignored
    // when engineContentDir is empty, the same gate the resolver applies.
    std::filesystem::path engineContentCacheDir;
    // Content-relative path of the project's default SaveGameTemplate asset
    // (.heproj "defaultSaveTemplate") — written into project.hcfg so
    // save.create() in the shipped game resolves the same schema.
    std::string defaultSaveTemplate;
    // Application project (.heproj "appProject" / "advancedShaderEffects") —
    // written straight into project.hcfg, where the runtime reads them to decide
    // whether it builds a world at all and whether it draws on a clock or on
    // events. See docs/he-apps-plan.md A0/A1/A2.
    bool appProject = false;
    bool advancedShaderEffects = true;
    // What the shipped application may reach outside itself (.heproj
    // "allowFiles"/"allowProcesses"/"allowNetwork"). All three default shut, so
    // an export that forgets to copy them across ships an app that can do LESS
    // than intended rather than more — the only direction a defaulted permission
    // may fail in.
    bool allowFiles     = false;
    bool allowProcesses = false;
    bool allowNetwork   = false;
    // Which scripts the shipped application's font atlas carries beyond the base
    // set (.heproj "fontScripts", a HE::UIFontScripts mask). Zero is Latin, and
    // an export that forgets it ships an app whose Greek labels are blank — so
    // it is copied across with the permissions above, from the same place.
    std::uint32_t fontScripts = 0;
    // The weight the shipped application draws text in (.heproj
    // "fontWeightBold"). True is what the engine always drew; the exported app
    // has to be told, or a project that chose regular body text ships bold.
    bool fontWeightBold = true;
    // The project's collision matrix (.heproj "collisionLayers"). Copied across
    // for the same reason as everything above it: default-constructed means
    // "everything collides", so an export that forgets it ships a game whose
    // bullets hit the things the author had switched off — a difference that
    // shows up as gameplay, not as an error.
    HE::CollisionLayerConfig collisionLayers;
    // The project's mixer buses (.heproj "audioBuses"). Without them a source
    // whose Bus field names "Music" plays on master in the shipped game with
    // a warning in a log nobody reads — the bus volume the author set in the
    // mixer simply would not apply.
    HE::AudioBusConfig audioBuses;
    // ── What the shipped application IS to the system (plan A7) ─────────────
    // The icon is generated from a built-in icon name on a coloured plate, so
    // the export writes the .icns / .ico / .png itself. Empty name = no icon
    // files, which is what every export did before this existed.
    std::string appIconName;
    std::string appIconColor = "#1e70c8";
    // A picture of the project's own instead of the generated glyph: absolute
    // path of a PNG. When set and readable it is what every icon container is
    // built from (resampled to each size, see heAppIconSetFromImage) and the
    // two fields above are not consulted; unreadable falls back to them, so a
    // moved file costs the custom icon and not the icon. Empty = generated.
    std::filesystem::path appIconFile;
    // The splash picture (Project Settings ▸ Game ▸ Splash), absolute path of
    // a PNG. Copied beside project.hcfg as Splash.png, where the packaged game
    // reads it from when ProjectSettings.json says the splash is on. Empty =
    // none copied, and a Splash.png left by an earlier export is REMOVED, for
    // the same reason the settings file is: a leftover would overrule "off".
    std::filesystem::path splashImageFile;
    // Empty = derived from the project name (com.horizonengine.<name>), the
    // behaviour every earlier export had.
    std::string bundleId;
    std::string appVersion = "1.0";
    // The file types the shipped application owns. They become the plist's
    // document types on macOS, a .desktop plus a MIME file on Linux and a .reg
    // on Windows — three words for one declaration.
    std::vector<HE::AppDocumentType> documentTypes;
    // Which system the output is FOR. The runtime binaries are chosen by the
    // caller (gameRuntimeDir), but the icon has one container per platform and
    // writing all three would leave two of them lying beside every build.
    ExportPlatform iconPlatform = ExportPlatform::Host;
    // The Theme asset the shipped application boots with (content-relative;
    // empty = the engine's built-in default) and the mode it was asked for
    // ("System"/"Light"/"Dark"). Both ride in project.hcfg, not config.json —
    // config.json is settings a player may edit, this is what the project IS.
    std::string theme;
    std::string themeMode;
    // What the game calls itself to a PLAYER (Project Settings ▸ Game ▸ Title):
    // the bundle's display name in Info.plist, the Name= of the .desktop entry,
    // the label in the Windows registration. Empty = projectName, which is what
    // every export wrote before this existed. Deliberately NOT a replacement
    // for projectName: the .app folder, the .hpak, the derived bundle
    // identifier and the game's save directory all key off the project name
    // and must not move because somebody retitled their game.
    std::string displayName;
    // The project's Config/ProjectSettings.json (HE::projectSettingsPath). When
    // non-empty and the file exists it is copied VERBATIM to
    // <data>/Config/ProjectSettings.json, next to project.hcfg, where the game
    // reads its shadows, physics rate and title from (ProjectSettings.h says why
    // it ships as the file itself and not as more hcfg fields). A project that
    // never touched its settings has no file, and then none ships — and a
    // stale copy left by an earlier export of this output is REMOVED, because
    // "no file" is the project's answer ("default") and a leftover would
    // quietly overrule it. Empty = nothing copied and nothing removed (a tool
    // packing a bare directory).
    std::filesystem::path projectSettingsFile;
    // Loose files that ship beside the pak in the data folder: a world-scale landscape's tile pack is read by seeking and can be gigabytes,
    // so it is not an asset of the pak. `dest` is relative to the data folder (forward slashes, no "..", no leading slash). `afterCopy`
    // runs on the COPY, in the export's thread, and may change it (the landscape appends its HLOD table); a false return fails the export.
    // Not part of a profile: the editor fills it per export from the scenes it serializes.
    struct DataFile {
        std::filesystem::path source;
        std::string           dest;
        std::function<bool(const std::filesystem::path& copied, std::string& error)> afterCopy;
    };
    std::vector<DataFile> dataFiles;
    // Glob patterns (relative to contentDir, forward slashes) for assets to skip
    // when packing — e.g. "Debug/*", "*_test.hasset". Engine defaults are matched
    // with their "Engine/" prefix. See Hpak::PackSettings.
    std::vector<std::string> excludePatterns;
    // Pack only the assets the game reaches (Hpak/ReachFilter.h): from the startup scene, the
    // scenes something loads, the manifest, GameInstance and scripts, and the engine's implicit
    // needs. An asset nothing reachable names is left out, and so is one only another unreached
    // asset names. `alwaysIncludePatterns` (globs on the addressed path, like excludePatterns)
    // are roots too, for the assets a script builds a path for at run time.
    // Off here (a caller that hands over loose assets and no scene wants them all); the editor
    // passes the export profile's setting, which is on by default.
    bool onlyReferenced = false;
    std::vector<std::string> alwaysIncludePatterns;
    // One line for what the filter left out. Same thread rule as `progress`.
    std::function<void(const std::string&)> onNotice;
    // Incremental packing: reuse the stored (compressed + encrypted) bytes of
    // unchanged assets from the previous export at the same outputDir, keyed by
    // the hash of each asset's rewritten blob (persisted in a
    // <name>.hpak.manifest sidecar). Falls back to a full pack whenever the
    // previous pak/manifest is missing, mismatched, or the pack settings
    // (codec/level/encrypt/key) changed. With encrypt, the previous export's
    // key is reused (read from its project.hcfg) so entries stay verbatim.
    bool incremental = true;
    // Block-compress RGBA8 textures at pack time to this HE::TextureFormat value
    // (0 RGBA8/none, 1 ASTC_4x4, 2 BC7, 3 BC3). All encoding happens here at export
    // time so the shipped game only ever uploads pre-compressed blocks (+ pre-baked
    // mips) — no runtime transcode or mip generation. The editor picks the value from
    // the export target's GPU family (Apple-Metal→ASTC, Apple-GL→BC3, desktop→BC7);
    // a format the target can't encode or sample degrades to RGBA8 (see cookTexture).
    uint8_t textureCompression = 0;
    // How hard the encoder works: 0 Fast, 1 Balanced, 2 High (see
    // Hpak::PackSettings::textureQuality). Fast is what every export did before
    // the knob existed.
    uint8_t textureQuality = 0;
    // Also block-compress texture ARRAYS (Hpak::PackSettings::cookTextureArrays). The GI
    // landscape colours of such an array come from means baked at pack time (CHUNK_TXSM),
    // so BC7 / ASTC arrays are safe to ship; off keeps them RGBA8.
    bool cookTextureArrays = true;
    // Bake textures onto static meshes whose materials are plain PBR texture sets
    // (Hpak::PackSettings::bakeMeshTextures). Which meshes, and in which form, is each mesh's
    // own choice (the Export bake switches in the Mesh Viewer). Needs the reachability filter.
    bool bakeMeshTextures = true;
    // Meshes the bake must leave alone because an entity overrides their materials (the editor
    // collects them from the scenes it exports). See Hpak::PackSettings::bakeSkipMeshes.
    std::vector<HE::UUID> bakeSkipMeshes;
    // macOS only: emit a <projectName>.app bundle instead of a flat folder —
    // executable + engine dylibs in Contents/MacOS, pak/hcfg/GameLogic in
    // Contents/Resources (where SDL_GetBasePath resolves inside a bundle), a
    // generated Info.plist, and an ad-hoc codesign of the whole bundle. Only
    // honoured when the runtime binaries are macOS binaries; ignored otherwise.
    bool appBundle = false;
    // iOS (Hive #364): the runtime's HorizonGame.app. Set = an iOS export: the app
    // is copied to <outputDir>/<name>.app, the data goes into its data/ folder, the
    // bundle id (bundleId, else derived from the name) and display name are set,
    // and the app is signed. A simulator runtime is signed ad hoc; a device runtime
    // with iosSigningIdentity / iosProvisioningProfile, each looked up when empty
    // (the first "Apple Development" identity, a profile whose app id matches).
    // The runtime carries no game code: a project with C++ or compiled HorizonCode
    // needs the app built with HE_IOS_GAME_SOURCES (docs/ios-port-2026-12-11.md).
    std::filesystem::path iosRuntimeApp;
    std::string           iosSigningIdentity;
    std::filesystem::path iosProvisioningProfile;
    // Optional progress callback: (assetsDone, assetsTotal, currentFile). Invoked
    // from whatever thread runs exportProject — the caller must make it
    // thread-safe when exporting on a worker thread.
    std::function<void(int, int, const std::string&)> progress;
    // Optional stage callback, called as each phase of the export begins with a
    // stable identifier: "layout", "cook" (assets are cooked: references rewritten,
    // textures and meshes converted), "pack" (the cooked assets are compressed and
    // stored), "binaries", "hclib", "config",
    // "bundle". The counters above only describe packing; this is what lets a
    // caller tell "packaging" from "finishing up" — copying a runtime and
    // codesigning an .app are neither instant nor part of the pak. Same thread
    // and the same thread-safety rule as `progress`.
    std::function<void(const char*)> onStage;
    // Optional, one call per asset that went into the pak — (addressed path, reused
    // from the previous pak). See Hpak::PackSettings::onAsset; same thread rule as
    // `progress`. This is what lets a build window list WHAT was packed, not only
    // how many.
    std::function<void(const std::string&, bool)> onAsset;
    // Optional, one call per asset the cook pass handled (see Hpak::PackSettings::onCook): the
    // line a build window shows under "Cook". Same thread rule as `progress`.
    std::function<void(const std::string&)> onCook;
    // Optional, one call per problem the pack found and worked around by leaving
    // something out (see Hpak::PackSettings::onWarning). Same thread rule as `progress`.
    std::function<void(const std::string&)> onWarning;
    // Precompile node-graph material shaders into the pak for these graphics backends
    // (bitmask of 1u << HE::RendererBackend). 0 → no precompile (runtime cross-compile).
    // `compileShaderVariants` is supplied by the editor (it links the shader compiler):
    // (fragment GLSL, backend bitmask) → PSHD-encoded bytes.
    uint32_t shaderBackends = 0;
    std::function<std::vector<uint8_t>(const std::string&, const std::string&, const std::string&, uint32_t)> compileShaderVariants;
    // Precompile particle color/alpha-over-life shaders (CHUNK_PPSD), reusing
    // shaderBackends above. (nodeGraphJson, backend bitmask) → PPSD-encoded bytes —
    // see Hpak::PackSettings::compileParticleShaderVariants.
    std::function<std::vector<uint8_t>(const std::string&, uint32_t)> compileParticleShaderVariants;
    // The graphics + window settings the shipped game boots with, already
    // serialized in config.json's own shape (the object GlobalState reads:
    // "CustomConfig": [{"Key":…,"Value":…}, …]). Written next to the game data,
    // i.e. where SDL_GetBasePath resolves — inside a macOS .app that is
    // Contents/Resources, and the game reads it from there before its window
    // opens. WITHOUT it a shipped game has no source for those settings at all
    // and starts on the engine defaults, whatever the project was authored with.
    // Empty → no config.json is written (the previous behaviour).
    std::string gameConfigJson;
    // Path of the freshly built HorizonCodeGen shared library (the compiled
    // HorizonCode classes). When non-empty it is copied beside the data under
    // the canonical loader name and project.hcfg records horizonCodeCompiled.
    // Empty = interpreted export (the default and the fallback).
    std::filesystem::path horizonCodeGenLib;
    // Path of the freshly built library of a C++ project's own classes
    // (GameLogic.dll/.dylib/.so). Copied under its name beside the engine library
    // it links, where the game loads it. Empty = the project has no C++.
    std::filesystem::path gameLogicLib;
    // The startup scene's PROJECT-relative path, spelled as in extraScenes. The
    // scene is then packed under sceneUuidForPath of it, like every other scene:
    // the game derives the level script's key from that UUID, and a compiled or
    // native level script is registered under the path's. Empty = a generated UUID
    // (the startup level's script is not found by its key then).
    std::string startupScenePath;
    // Incremental + encrypt: the HEGameBuildConfig.h of the previous game build
    // from the engine SDK for this project and profile (Thema 211). That game
    // carries its key compiled in, neither in project.hcfg nor in a patched
    // block, so without this the previous key is unreadable, a fresh one is
    // drawn and every entry is packed again. Tried after both of those; a key
    // that does not match the previous pak only costs the reuse (the manifest's
    // settings fingerprint includes the key). Empty = not asked.
    std::filesystem::path previousBuildConfigHeader;
    // Set by ProjectExporter::planExport, never by hand: the pak key and the
    // startup scene's pak UUID the export was planned with. The game compiled
    // from the engine SDK carries both compiled in and is built BEFORE the pack
    // (topic 222 step 6), so the pack must use exactly these instead of drawing
    // its own — a different key or UUID would be a game that cannot open its
    // pak or does not find its first scene.
    bool          planned = false;
    std::uint8_t  plannedPakKey[32] = {};
    HE::UUID      plannedSceneUuid{};
};

// What project.hcfg of an export will say, known before anything is packed
// (ProjectExporter::planExport). The pak key is in config.encKey whenever the
// export encrypts, also where the written hcfg will leave it zero because the
// key went into the runtime's executable instead: this is the configuration a
// game compiled from the engine SDK takes in, and that game needs its key.
struct HE_API ExportPlan {
    bool          success = false;
    std::string   errorMessage;
    ProjectConfig config;
};

struct HE_API ExportResult {
    bool        success          = false;
    std::string errorMessage;
    int         assetsPacked     = 0;
    int         binaryFilesCopied = 0; // game exe + dylibs, 0 when gameRuntimeDir empty
    int         assetsReused     = 0;  // carried verbatim from the previous pak (incremental)
    // Encryption key was patched into the copied game executable (no key in
    // project.hcfg). False with encrypt when the runtime binary carries no key
    // block (legacy runtime) — then the key ships in the hcfg as before.
    bool        keyEmbedded      = false;
    // The game executable this export produced, for a caller that wants to run
    // it. Inside the .app it is the binary itself (Contents/MacOS/<name>),
    // not the bundle directory — a bundle cannot be exec'd. Empty when no
    // runtime was shipped, and, for a cross-platform target, a binary this
    // machine cannot run: the caller decides whether launching makes sense.
    std::filesystem::path executablePath;
};

// ─── Export target platforms (the enum is declared at the top of this file) ───
HE_API const char*    exportPlatformName(ExportPlatform p);   // "Host"/"Windows"/"macOS"/"Linux"
HE_API ExportPlatform exportPlatformFromName(const std::string& name); // unknown → Host
HE_API std::filesystem::path resolveRuntimeDir(const std::filesystem::path& editorBaseDir,
                                               ExportPlatform p,
                                               RuntimeFlavor f = RuntimeFlavor::Game);

// "Game" / "AppAdvanced" / "AppBasic" — the directory name, and the word the
// export log uses.
HE_API const char*  runtimeFlavorName(RuntimeFlavor f);
// Which runtime a project of this shape ships with: an app takes an app runtime,
// and Advanced Shader Effects decides which of the two. One function so the
// export dialog, the exporter and any test agree.
HE_API RuntimeFlavor runtimeFlavorFor(bool appMode, bool advancedShaderEffects);

// Locate a COMPLETE runtime bundle (a directory that actually contains
// HorizonGame / HorizonGame.exe) for the target platform. resolveRuntimeDir
// only names the canonical location, which breaks when the editor runs from a
// build tree instead of the deploy layout — this walks upward from
// editorBaseDir (a few levels) checking <dir>/Game (Host) resp.
// <dir>/GameRuntimes/<Name>, plus <dir>/out/deploy/... at each level.
// Returns an empty path when no bundle with a game executable is found.
//
// The flavour is a WISH, not a requirement: an editor built before the app
// runtimes existed, or a checkout where nobody ran scripts/build_runtimes.py,
// has only Game — and an app that exports a working, merely fatter, runtime
// beats an app that cannot be exported at all. outFlavor therefore reports what
// was actually found, so the caller can say so in the log instead of quietly
// shipping something else than it promised.
HE_API std::filesystem::path findRuntimeBundle(const std::filesystem::path& editorBaseDir,
                                               ExportPlatform p,
                                               RuntimeFlavor  f = RuntimeFlavor::Game,
                                               RuntimeFlavor* outFlavor = nullptr);

// ─── Export layout (Platform/GameLayout.h) ────────────────────────────────────
// A runtime bundle with the engine in HorizonEngine/ (the HorizonEngine library,
// Thema 211 step 10) exports as <ProjectName>(.exe) + data/ + HorizonEngine/.
// A runtime without that folder (built before it, e.g. a GameRuntimes/<platform>
// bundle from another machine) keeps the flat layout and the name HorizonGame:
// its executable looks for the pak beside itself.
HE_API bool runtimeHasEngineDir(const std::filesystem::path& runtimeDir);
// The executable's file name in that layout: the project name without the
// characters no file system takes (/ \ : * ? " < > | and control characters,
// trailing dots and spaces), "Game" when nothing is left, plus ".exe" for a
// Windows runtime.
HE_API std::string exportedExecutableName(const std::string& projectName, bool windowsExe);

// ─── Embedded pak key ─────────────────────────────────────────────────────────
// The game executable carries a 64-byte patchable key block (see
// HE_Game/src/EmbeddedPakKey.h): magic[24] | hasKey | pad[7] | key[32].
// patchEmbeddedPakKey writes hasKey=1 + key into every occurrence of the magic
// in `binary` (re-signing Mach-O files on macOS afterwards) and returns the
// number of blocks patched (0 = no block, -1 = I/O error).
// readEmbeddedPakKey extracts a previously patched key (for incremental
// exports, where project.hcfg intentionally no longer contains it).
HE_API int  patchEmbeddedPakKey(const std::filesystem::path& binary, const uint8_t key[32]);
HE_API bool readEmbeddedPakKey(const std::filesystem::path& binary, uint8_t outKey[32]);

// Deterministic pak-entry UUID for a scene, derived from its PROJECT-RELATIVE
// path (forward slashes). The exporter keys every packed scene with it and the
// game runtime derives the same UUID from scene.load("<path>") — no lookup
// table ships. FNV-1a 64 over the path (hi) and over the reversed path (lo).
HE_API HE::UUID sceneUuidForPath(const std::string& projectRelPath);

// Well-known name (→ sceneUuidForPath UUID) of the pak's asset path index: a
// JSON object mapping each packed asset's content-relative path → "hi:lo" UUID.
// The game loads it at mount so loadAsset("<path>") resolves assets that live
// only in the pak (e.g. a widget a HorizonCode script creates by path, which
// the scene's UUID reference closure never reaches). "__asset_index__".
inline constexpr const char* kAssetPathIndexEntry = "__asset_index__";

// Well-known name (→ sceneUuidForPath UUID) of the pak's asset TYPE index: a JSON
// object mapping "hi:lo" → HE::AssetType as a number, for EVERY packed asset.
// Without it a shipped game only learns an asset's type once the asset is loaded
// (ContentManager fills its type index on load, and mounting a pak contributes
// residency + paths but no types) — and discoverAssets, which finds a game's
// startup Player classes, asks BEFORE anything is loaded. It then found
// nothing, no controller was instantiated, no BeginPlay ran, and the packaged game
// booted into an empty world. "__asset_types__".
//
// NOT to be confused with kTypeIndexEntry below: that one lists the paths of
// user-DEFINED type assets (Struct/Enum/SaveGameTemplate) to preload; this one
// carries the HE::AssetType of every asset in the pak.
inline constexpr const char* kAssetTypeIndexEntry = "__asset_types__";

// Well-known name (→ sceneUuidForPath UUID) of the pak's SCENE index: a JSON
// array of every packed scene's project-relative path, so scene.available() can
// enumerate scenes in a shipped build (pak entries are UUID-keyed — the paths
// aren't recoverable from them). Mirrored by HE::impl::scene::kSceneIndexEntry in
// HE_Scene (which cannot depend on this header); the two literals MUST match or
// the game looks up a UUID the exporter never wrote. "__scene_index__".
inline constexpr const char* kSceneIndexEntry = "__scene_index__";

// Well-known name (→ sceneUuidForPath UUID) of the pak's USER-TYPE index: a JSON
// array of the project-relative paths of every packed type DEFINITION asset —
// Struct, Enum and SaveGameTemplate. The game loads these eagerly at startup —
// BEFORE the script backends bootstrap — so Engine.Scripting.HorizonCode.enums/Engine.Scripting.HorizonCode.structs and
// every graph's type pins resolve without waiting for on-demand streaming to
// happen to touch them. "__type_index__".
//
// NOT to be confused with kAssetTypeIndexEntry above, which maps every packed
// asset to its HE::AssetType. This one names a handful of assets to preload.
inline constexpr const char* kTypeIndexEntry = "__type_index__";

// Well-known name (→ sceneUuidForPath UUID) of the packed app-wide GameInstance
// graph (the project's GameInstance.hcode). It drives OnInit → app lifecycle and
// commonly creates the game's UI, so it MUST ship — packed into the .hpak it
// rides the same codec + encryption + bundle layout as everything else, instead
// of a loose file the exporter used to drop nowhere. "__game_instance__".
inline constexpr const char* kGameInstanceEntry = "__game_instance__";

// Canonical compiled-class key of a scene's LEVEL SCRIPT, derived from the
// scene's pak-entry UUID rather than its path: the exporter knows the path, but
// the booting game only has the startup scene's UUID (project.hcfg) — deriving
// the key from the UUID lets both ends agree without shipping a lookup. The
// scene.load path derives it via sceneUuidForPath(path) → this.
HE_API std::string levelScriptKeyForUuid(const HE::UUID& sceneUuid);

// Packs a project's content directory into a distributable output folder:
//   • All .hasset files → projectName.hpak (with optional LZ4 + encryption)
//   • The startup .hescene file → copied next to the pak
//   • project.hcfg written describing the pak + startup scene
class HE_API ProjectExporter {
public:
    static ExportResult exportProject(
        const std::filesystem::path& contentDir,
        const std::string&           projectName,
        const std::string&           startupSceneName, // fallback loose scene filename (e.g. "Main.hescene")
        const std::filesystem::path& outputDir,
        const ExportSettings&        settings = {},
        // Startup scene pre-serialized to binary (CBOR via SceneSerializer::saveToMemory)
        // by the caller (which has HorizonScene). When non-empty it is packed INTO the
        // .hpak under a generated UUID and referenced from project.hcfg, and the loose
        // scene copy is skipped. Empty → fall back to copying the loose startupSceneName.
        const std::vector<uint8_t>&  startupSceneBinary = {},
        // Every OTHER project scene, pre-serialized to CBOR, keyed by its project-
        // relative path. Packed under sceneUuidForPath(path) so the game runtime can
        // scene.load("<path>") them for level transitions.
        const std::vector<std::pair<std::string, std::vector<uint8_t>>>& extraScenes = {},
        // The app-wide GameInstance graph JSON (project GameInstance.hcode). Packed
        // under sceneUuidForPath(kGameInstanceEntry) so the game runs OnInit + app
        // lifecycle (and whatever UI it creates). Empty → no GameInstance shipped.
        const std::string&           gameInstanceJson = {}
    );

    // The part of an export that decides what project.hcfg will say, run on its
    // own and before it: the output layout (created), the pak key (an
    // incremental export's previous key, else a fresh one) and the startup
    // scene's pak UUID. Pins key and UUID into `settings` (planned*), so an
    // exportProject with the same arguments and these settings writes exactly
    // the returned configuration. This is what lets the editor compile the
    // game, which carries that configuration compiled in, before it packs.
    // `packedScene` = a startup scene binary will be passed to exportProject;
    // `horizonCodeCompiled` = the export intends to ship a HorizonCode library
    // (the flag only makes the game warn when the library is missing).
    static ExportPlan planExport(
        const std::string&           projectName,
        const std::string&           startupSceneName,
        const std::filesystem::path& outputDir,
        ExportSettings&              settings,
        bool                         packedScene,
        bool                         horizonCodeCompiled);
};
