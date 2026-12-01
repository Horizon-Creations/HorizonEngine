#pragma once
#include <cstdint>
#include "HE_TOOLS_API.h"
#include <string>
#include <vector>
#include <functional>
#include <Application/DocumentTypes.h>   // HE::AppDocumentType (the .heproj list)
#include <Physics/CollisionLayers.h>     // HE::CollisionLayerConfig (the .heproj matrix)
#include <Audio/AudioBusConfig.h>        // HE::AudioBusConfig (the .heproj mixer buses)
#include <Project/ProjectSettings.h>     // HE::ProjectSettings (Config/ProjectSettings.json)

// Persisted as an int in the .heproj manifest ("preset") — only ever append.
enum class ProjectPreset
{
	Empty,       // only folder skeleton, no extra content
	Game,        // Assets, Scenes, Scripts sub-folders + sample scene
	Simulation,  // Assets, Scenes, Data sub-folders
	Tool,        // Assets, Source sub-folders
	Tutorial,    // Game skeleton + a furnished sandbox scene for the guided tour
	// A project that can be played the moment it opens: ground, light, sky, and a
	// PlayerController + PlayerCharacter already wired to WASD, the mouse and
	// Space. Every other preset is a folder skeleton, and that is what made the
	// first hour of this engine a scavenger hunt — the pieces a player is made of
	// are five assets in four places, and nothing said so.
	//
	// HorizonCode only: PlayerHost discovers controllers by scanning HorizonCode
	// class assets, so the two graphs this writes ARE the mechanism. See
	// createNewProject, which forces the language rather than letting the Hub
	// hand out a template that cannot work.
	ThirdPerson,
	// An APPLICATION rather than a game (docs/he-apps-plan.md E1): UI, textures
	// and fonts, and deliberately NO startup scene — there is no world to put one
	// in. Choosing it is what sets ProjectData::appProject, so the two can never
	// disagree.
	//
	// AFTER ThirdPerson, not before it: both branches appended a row at the same
	// number, and this file says "only ever append" because the value is written
	// into the .heproj as a plain int. Main is the trunk and had already handed
	// that number to ThirdPerson, so the one that had not shipped is the one that
	// moves. Nobody's project changes template underneath them.
	Application,
	// ── The five shaped applications (docs/he-apps-plan.md D3) ───────────────
	// All of them ARE applications: they take the same manifest, the same three
	// folders and the same GameInstance as Application above, and differ in one
	// thing only — the root widget they lay down. "Application" is the empty
	// window; these five are the layouts people actually start from, and each
	// one draws something the moment it is opened rather than after an hour of
	// building the frame everybody builds.
	//
	// Appended, like everything else in this enum: the value goes into the
	// .heproj as a plain int, so inserting one would change what an existing
	// project says it was made from.
	AppSidebar,     // navigation left, content right
	AppWizard,      // one step at a time, Back/Next, progress
	AppDashboard,   // a grid of cards with numbers in them
	AppForm,        // a labelled form with a save bar
	AppTool,        // toolbar on top, list beside canvas, status bar below
	// Not a template: the number of them. The editor's picker is an array of
	// names indexed by this enum, and the two drifting apart is how choosing
	// "Application" silently created an Empty project.
	COUNT,
};

// Does this template make an APPLICATION? Asked in four places (folder layout,
// the manifest's appProject flag, the starter content, the Advanced checkbox in
// both create forms), and every one of them used to compare against
// ProjectPreset::Application by hand — which is exactly the shape of thing that
// forgets the sixth template the day a sixth exists.
inline bool isAppPreset(ProjectPreset p)
{
	return p == ProjectPreset::Application ||
	       p == ProjectPreset::AppSidebar  ||
	       p == ProjectPreset::AppWizard   ||
	       p == ProjectPreset::AppDashboard||
	       p == ProjectPreset::AppForm     ||
	       p == ProjectPreset::AppTool;
}

// The gameplay scripting language a project is authored in, chosen at creation
// and persisted in the .heproj manifest ("scriptLanguage"). Lua and Python map
// onto the IScriptBackend script routing, HorizonCode onto the visual graphs,
// Cpp onto a native GameLogic library. This is a HARD restriction: the editor
// only offers the matching logic-authoring assets (the Content Browser hides the
// other languages' creators), and a Cpp project is scaffolded with a compilable
// Source/ tree instead of engine assets.
enum class ProjectScriptLanguage
{
	HorizonCode, // default: visual scripting graphs
	Lua,
	Python,
	Cpp,
};

// `toString` and `cppIdentifier` are namespaced and the surrounding types are
// not, on purpose: an exported function called `toString` sitting in the global
// namespace is a hazard out of all proportion to its size — it is a candidate
// for every unqualified `toString(x)` in every translation unit that reaches
// this header. `ProjectManager`/`ProjectData`/`ExportProfile` are specific
// enough to stay put for now. See docs/coding-conventions.md §1.
namespace HE::tools
{
	// Manifest spelling of the language ("HorizonCode"/"Lua"/"Python"/"Cpp") and
	// its tolerant inverse (unknown/missing → HorizonCode). The returned strings
	// are the persisted .heproj "scriptLanguage" values — do not restyle them.
	HE_TOOLS_API const char*           toString(ProjectScriptLanguage lang);
	HE_TOOLS_API ProjectScriptLanguage projectScriptLanguageFromString(const std::string& s);
}

// ─── Native C++ gameplay scaffolding ─────────────────────────────────────────
// A Cpp project authors gameplay as a native GameLogic shared library instead of
// engine assets. These generators emit self-contained C++ source (under the
// project's Source/ folder) that compiles against only <IGameLogic.h> — every
// generated method is an empty stub, so the tree builds before the user writes a
// line. The CMakeLists globs Source/*.cpp into a GameLogic library, and per-level
// scripts self-register by scene name, so adding a class or a level needs no
// hand-editing of the existing files. projectRoot is the project folder (the
// parent of the .heproj), not the Content folder.

namespace HE::tools
{
	// Turn an arbitrary asset/scene name into a valid C++ identifier (leading
	// digit prefixed with '_', non-alnum → '_'); empty → "Unnamed".
	HE_TOOLS_API std::string cppIdentifier(const std::string& name);
}

// Create the whole Source/ tree for a freshly created Cpp project: the runtime
// header/impl, a GameInstance class, a LevelScript for the startup scene, the
// IGameLogic entry point, a CMakeLists and a README. Existing files are left
// untouched. Returns false only on a filesystem failure.
HE_TOOLS_API bool scaffoldCppProject(const std::string& projectRoot,
                                     const std::string& projectName,
                                     const std::string& startupSceneName);

// ─── Tutorial sandbox ────────────────────────────────────────────────────────
// Lay down the extra files a ProjectPreset::Tutorial project gets on top of the
// normal skeleton: a TUTORIAL.md that explains what the sandbox is for and how to
// reopen the guided tour. The furnished starter scene itself is part of the
// startup-scene JSON (see startupSceneJson in the .cpp), because every preset
// writes that same file. Existing files are left untouched, so re-running this on
// an existing project is safe. Returns false only on a write failure.
HE_TOOLS_API bool scaffoldTutorialProject(const std::string& projectRoot,
                                          const std::string& projectName);

// ─── Third-person starter ────────────────────────────────────────────────────
// The five assets a ProjectPreset::ThirdPerson project needs in order to be
// playable on first open, written straight as .hasset containers:
//
//   Content/Gameplay/PlayerController.hasset  Begin Play → Create Object → Possess
//   Content/Gameplay/PlayerCharacter.hasset   Move on the Move axis, Jump on Jump
//   Content/Input/Move.hasset                 Axis2D
//   Content/Input/Look.hasset                 Axis2D
//   Content/Input/Jump.hasset                 Button
//   Content/Input/DefaultMappings.hasset      WASD + mouse + Space + gamepad
//
// Neither class ships a component list. It does not need one: a class with no
// components of its own inherits its engine base's (EntityHost::
// inheritedComponents), which is where a PlayerCharacter's character controller,
// collider, movement component and camera child come from. Writing a blob here
// would freeze today's component set into every project ever made from this
// template.
//
// Existing files are left untouched, so re-running this on an existing project
// is safe. Returns false only on a write failure.
HE_TOOLS_API bool scaffoldThirdPersonProject(const std::string& projectRoot);

// Emit Source/<Scene>LevelScript.{h,cpp} with the level event stubs
// (OnLevelLoaded / OnLevelUnloaded / OnUpdate) and a REGISTER_LEVEL_SCRIPT for
// the scene. Called when a scene is created in a Cpp project. No-op (returns
// true) if the files already exist. Returns false only on a write failure.
HE_TOOLS_API bool writeCppLevelScript(const std::string& projectRoot,
                                      const std::string& sceneName);

// Emit Source/<Class>.{h,cpp} — a plain gameplay-class stub. Auto-uniquifies the
// file name if it exists. On success, outCreatedPath (when non-null) receives the
// absolute path of the generated header. Returns false only on a write failure.
HE_TOOLS_API bool writeCppClass(const std::string& projectRoot,
                                const std::string& className,
                                std::string* outCreatedHeaderPath = nullptr);
// A NATIVE class (Thema 360): Source/<Class>.{h,cpp} deriving from the engine class
// `baseClass` ("Object", "Entity", "PlayerCharacter", "GameInstance") AND its class
// asset Content/<Class>.hasset (CHUNK_HCNC names the C++ class), from which the
// engine writes the registration before each build. Auto-uniquifies the name.
HE_TOOLS_API bool writeNativeClass(const std::string& projectRoot,
                                   const std::string& className,
                                   const std::string& baseClass,
                                   std::string* outCreatedHeaderPath = nullptr);

// A named, persisted packaging preset (Build > Export Project). Stored in the
// .heproj manifest so export settings survive editor restarts. The editor maps
// the selected profile onto ExportSettings (HE_Core) when exporting.
struct ExportProfile
{
	std::string name;
	bool        compress         = true;
	bool        encrypt          = false;
	bool        enableModSupport = false;
	// The shipped game answers V (VSync) and F10 (stats card with per-pass GPU
	// times). For a build you test with, not for players: Development has it,
	// Shipping does not. A profile saved before this existed gets it when it is
	// named "Development" (profileFromJson).
	bool        devTools         = false;
	// Project-relative path of the .hescene to ship as startup scene.
	// Empty = the scene currently open in the editor.
	std::string startupScene;
	// Export output directory. Empty = <ProjectRoot>/Export/<profile name>.
	std::string outputDir;
	// Glob patterns (Content-relative, forward slashes) excluded from the pak,
	// e.g. "Debug/*", "*_test.hasset".
	std::vector<std::string> excludePatterns;
	// Incremental packing: reuse unchanged assets from the previous export
	// (manifest-gated; falls back to a full pack automatically).
	bool incremental = true;
	// macOS: emit a .app bundle instead of a flat folder (only applied when the
	// target produces macOS binaries; ignored otherwise).
	bool appBundle = false;
	// Export target: "Host" (this machine, runtime from ../Game) or
	// "Windows"/"macOS"/"Linux" (prebuilt bundle from ../GameRuntimes/<name>,
	// output lands in a per-platform sub-folder).
	std::string targetPlatform = "Host";
	// Precompile node-graph material shaders into the pak for these graphics backends
	// (bitmask of 1u << HE::RendererBackend). Default = Metal | OpenGL (the runtime-
	// consumed backends). 0 → shaders cross-compile at runtime as before.
	uint32_t shaderBackends = (1u << 4) | (1u << 0); // Metal | OpenGL
	// true (default): the backends above are ignored and the pak carries the variants of the
	// ONE backend the shipped game runs (the project's Render Defaults backend, else the
	// platform default; GameBackendRules.h shaderBackendMaskFor). A profile saved before this
	// field existed keeps its explicit set unless that set is the old Metal | OpenGL default.
	bool autoShaderBackends = true;
	// Compile HorizonCode graphs to native C++ in the packaged build (needs
	// cmake + a C++ toolchain on the exporting machine).
	bool compileHorizonCode = false;
	// What a graph that cannot be compiled means. false (default) = ship it
	// interpreted, so compiling is an optimization and never a gate. true = fail
	// the export instead, for a build in which every class really is native —
	// which is also what makes the direct cross-class call paths always hit.
	bool hcStopOnFailure = false;
	// Texture compression. "Auto" picks the block format from the target's GPU
	// family (the only behaviour there was); "None" ships RGBA8 with baked mips
	// — the largest pak and the exact pixels, for a pixel-art game or a diff
	// against a compressed build. Anything else reads as Auto.
	std::string textureFormat = "Auto";
	// 0 Fast (what every export did), 1 Balanced, 2 High — how hard the encoder
	// works, whichever format Auto chose. See Hpak::PackSettings::textureQuality.
	int textureQuality = 0;
	// Block-compress texture ARRAYS (the Auto landscape albedo/normal/mask arrays, ~110 MB
	// each as RGBA8) like every other texture. On by default; off ships them as RGBA8.
	// See Hpak::PackSettings::cookTextureArrays.
	bool compressTextureArrays = true;
	// Bake textures onto static meshes whose materials are plain PBR texture sets (the
	// per-mesh switches in the Mesh Viewer decide how). On by default; needs onlyReferenced.
	// See Hpak::PackSettings::bakeMeshTextures.
	bool bakeMeshTextures = true;
	// Bake the look of every Auto Landscape for its far LOD levels (HorizonScene/LandscapeHlod.h): the export
	// photographs each chunk in three small textures, so far terrain draws a plain texture lookup instead of the
	// landscape's material graph. On by default; farLandscapeBudgetMB caps what the textures may cost cooked
	// (the pictures get coarser, down to 16 px a chunk, until they fit). Needs the Metal renderer for now.
	bool bakeFarLandscape = true;
	int  farLandscapeBudgetMB = 512;
	// A tile landscape's pack ships beside the pak; with this on, the static meshes of the scene's streaming cells are baked into
	// distant proxies and appended to the shipped copy (HorizonScene/LandscapeExport.h). The project's own pack is never changed.
	bool bakeCellHlod = true;
	// Bake the base of every landscape whose material has an RVT Write / Read pair (HorizonScene/RvtBaseBake.h): the pages the
	// game would paint from the material's layers at run time come out of the pak as three textures instead. A game that edits
	// the ground (sculpt, paint) leaves them for the material's own graphs. rvtBaseBudgetMB caps what they cost cooked.
	bool bakeRvtBase = true;
	int  rvtBaseBudgetMB = 256;
	// Pack only the assets the game reaches (the startup scene, the scenes something loads,
	// scripts, the manifest, the engine's own needs) and leave out the rest. On by default.
	// `alwaysIncludePatterns` are globs on the addressed path (like excludePatterns) that
	// count as reached: for what a script builds a path for at run time.
	bool onlyReferenced = true;
	std::vector<std::string> alwaysIncludePatterns;
};

// The two seeded defaults for projects that have no profiles yet (also used by
// tests): "Development" (uncompressed, mods on) and "Shipping" (zstd + AES).
HE_TOOLS_API std::vector<ExportProfile> defaultExportProfiles();

struct ProjectData
{
	std::string name;
	std::string path;
	// Stable project identity, persisted as the manifest's "id" and minted the
	// first time a project is created or loaded without one.
	//
	// The name cannot serve this purpose: two people routinely have differently
	// named copies of the same project, and identically named copies of
	// different ones. Collaboration compares this — joining a session whose host
	// has a DIFFERENT project open used to transfer the scene happily and leave
	// the joiner with a content browser full of unresolvable asset references,
	// because every uuid in that scene names something in someone else's project.
	std::string id;
	std::string startupScene; // absolute path to the startup .hescene file (empty = none)

	std::vector<ExportProfile> exportProfiles;      // never empty after load/create
	std::string                activeExportProfile; // name of the last-used profile

	// Primary gameplay scripting language (chosen in the new-project wizard).
	ProjectScriptLanguage scriptLanguage = ProjectScriptLanguage::HorizonCode;

	// Content-relative path of the SaveGameTemplate asset save.create() uses
	// (".heproj \"defaultSaveTemplate\""). Empty = the project's single template
	// if exactly one exists, else create() fails loud.
	std::string defaultSaveTemplate;

	// ── The theme this project's interface uses (docs/he-apps-plan.md D1) ────
	// Content-relative path of a Theme asset (empty = the engine's built-in
	// default) and the mode that was ASKED for ("System"/"Light"/"Dark"; empty
	// reads as System). Both travel into project.hcfg on export, so a shipped
	// application boots looking the way it was authored.
	std::string theme;
	std::string themeMode;

	// ── Application projects (docs/he-apps-plan.md A0/A1/E1b) ────────────────
	// appProject: this is an APPLICATION, not a game. No scene, no world, no
	// physics; the packaged build gets ProjectConfig::appMode and draws only when
	// something changed. Persisted as ".heproj \"appProject\"".
	bool appProject = false;
	// advancedShaderEffects: does this project ship a GPU renderer? Off is the
	// same kind of HARD restriction as scriptLanguage above: the packaged runtime
	// is the software renderer, built without a shader compiler, and materials
	// (the node graphs that give a widget a custom look, "Schicht 1" in the plan)
	// are limited to the nodes it runs itself — HE::matCpuSupports, which is
	// exactly what the material editor's add menu then offers. Default TRUE, because every project that predates the flag has
	// them and a game always does.
	bool advancedShaderEffects = true;

	// ── What a script in this project may reach outside it (plan, Block C) ───
	// Three doors, all shut unless this project opens them, persisted as
	// ".heproj \"allowFiles\"/\"allowProcesses\"/\"allowNetwork\"" and carried
	// into the packaged build's project.hcfg.
	//
	// The plan calls the permission model a one-way street and says to settle it
	// before unlocking anything, so it is settled here: the permission is about
	// what a SCRIPT may name on its own, never about what a PERSON may choose.
	// A path picked in a file dialog is granted for that session whatever
	// allowFiles says — the choosing IS the permission. allowFiles is the
	// blanket that lets a script name an absolute path with nobody having picked
	// it.
	//
	// The EDITOR is gated by the same three as the shipped app, deliberately.
	// A preview that may delete a stranger's directory while the export may not
	// is the worse of the two failures: it happens on the author's machine,
	// before anything could have shipped.
	bool allowFiles     = false;
	bool allowProcesses = false;
	bool allowNetwork   = false;   // reserved for `http` (Welle 3)

	// ── Which scripts this project's text is written in ──────────────────────
	// A HE::UIFontScripts mask, ".heproj \"fontScripts\"", carried into the
	// packaged build. Zero is the base set every project gets: Latin as it is
	// actually written, umlauts and accents included. The bits above it (Greek,
	// Cyrillic) cost atlas area, which is why they are asked for rather than
	// assumed — and why they are a PROJECT setting: the shipped app has to bake
	// what its own text needs, on a machine that never saw the editor.
	std::uint32_t fontScripts = 0;

	// The weight the UI text is drawn in, ".heproj \"fontWeightBold\"". True is
	// what the engine has always drawn, so an ABSENT key means true and no
	// existing project changes its look. A new APPLICATION is written with
	// false: ordinary body text is regular, and `<b>` then has something to be
	// bolder than. A new GAME keeps the bold, because a game author compares a
	// new project against the ones already on disk. Same asymmetry as
	// `themeStyled` on an element, for the same reason.
	bool fontWeightBold = true;

	// ── Which of the sixteen collision channels may touch which ──────────────
	// ".heproj \"collisionLayers\"", carried into the packaged build's
	// project.hcfg and handed to PhysicsWorld both here and there, so the
	// preview collides the way the shipped game does.
	//
	// A PROJECT setting and not a scene one: a channel index stored in a scene
	// means nothing without the names and the matrix that say what it is, and
	// two scenes of the same game disagreeing about what "Player" collides with
	// is not a thing anybody wants to debug. Default-constructed is "everything
	// collides", which is what every project written before this behaved like.
	HE::CollisionLayerConfig collisionLayers;

	// ── The mixer's buses ────────────────────────────────────────────────────
	// ".heproj \"audioBuses\"", carried into the packaged build's project.hcfg
	// and handed to AudioEngine both here and there, so a source whose Bus
	// field says "Music" finds that bus in the shipped game exactly as in the
	// editor. Same road as collisionLayers, for the same reason: a bus name
	// stored in a scene means nothing unless the project says the bus exists.
	// Default-constructed is "no buses, master at 1" — what every project
	// written before the mixer behaved like.
	HE::AudioBusConfig audioBuses;

	// ── What the application IS, to the system around it (plan A7) ───────────
	// The icon is GENERATED from one of the engine's built-in icons on a plate
	// of `appIconColor`, so a project has an icon on the day it is created and
	// nobody has to produce a .icns, an .ico and a .png of the same picture.
	// Empty name = no icon written, and the runtime's default stands — which is
	// also what a project that predates the field loads as, so its next export
	// does not acquire a picture nobody chose.
	std::string appIconName;
	std::string appIconColor = "#1e70c8";   // "#RRGGBB", as everywhere else
	// A picture of the project's own instead: PROJECT-relative path of a PNG
	// ("Content/Icon.png", forward slashes). When set and readable the export
	// builds every container from it and the two fields above are not used;
	// a file that went missing falls back to them. Empty = generated icon.
	std::string appIconFile;
	// Empty = derived from the project name, which is what every export did
	// before this field existed. Set it and the export says exactly this.
	std::string bundleId;
	std::string appVersion = "1.0";
	// The file types this application owns (".heproj \"documentTypes\"", an array
	// of {extension, name, icon}). Empty is the normal case — an application that
	// owns no file type is not a lesser one.
	std::vector<HE::AppDocumentType> documentTypes;

	// ── The project's settings file (Config/ProjectSettings.json) ────────────
	// Shadows, physics rate and gravity, the render defaults of the packaged
	// build, the game's title — see HE::ProjectSettings for why they are a
	// file of their own and not more keys in the manifest. Loaded beside the
	// .heproj; written ONLY by ProjectManager::saveProjectSettings (the Project
	// Settings tab), never by saveProject, so the manifest's many writers
	// cannot touch it. Default-constructed = no file = how every project made
	// before this behaved.
	HE::ProjectSettings settings;
};

class HE_TOOLS_API ProjectManager
{
public:
	ProjectManager() = default;
	~ProjectManager() = default;

	// Creates the folder structure, writes a minimal .heproj file.
	// projectDir  – absolute path to the new project root folder
	// projectName – display name (also used as .heproj filename)
	// preset      – which folder template to apply
	// scriptLanguage – the project's primary gameplay scripting language
	// appProject / advancedShaderEffects – see ProjectData. Defaulted so every
	// existing call site keeps creating exactly the game it created before.
	bool createNewProject(const std::string& projectDir,
						  const std::string& projectName,
						  ProjectPreset preset = ProjectPreset::Empty,
						  ProjectScriptLanguage scriptLanguage = ProjectScriptLanguage::HorizonCode,
						  bool appProject = false,
						  bool advancedShaderEffects = true);

	bool loadProject(const std::string& projectPath);
	bool saveProject(const std::string& projectPath);
	void closeProject();

	// Writes currentProject().settings to <root>/Config/ProjectSettings.json —
	// the ONE writer of that file (see ProjectData::settings). False when no
	// project is open or the file could not be written; a default-constructed
	// settings block with no file yet writes nothing and answers true.
	bool saveProjectSettings();

	// The folder the .heproj sits in; empty when no project is open.
	std::string projectRoot() const;

	ProjectData& currentProject() { return m_currentProject; }

	// Called after a project is successfully loaded or created.
	// Receives the absolute path to the startup scene (empty string if none).
	// Use this to initialise world / scene state without coupling HE_Tools to HorizonScene.
	void setOnProjectLoaded(std::function<void(const std::string&)> callback) { m_onProjectLoaded = std::move(callback); }
private:
	ProjectData m_currentProject;
	std::function<void(const std::string&)> m_onProjectLoaded;
};
