#pragma once
#include <Application/Application.h>
#include <Renderer/RendererFactory.h>
#include <Diagnostics/GlobalState.h>
#include "Types/Enums.h"
#include "ProjectManager.h"
#include "EditorUndo.h"
#include "EditorWindowPlacement.h"
#include "EditorSelection.h"
#include "EditorCamera.h"
#include "CollabController.h"
#include "TaskBoardTeamLink.h"
#include "TeamController.h"
#include "CollabDocSync.h"   // DocMirror for the two documents the editor owns
#include "CollabUndo.h"
#include "StructuralSync.h"  // StructPassGate: when the per-frame structure diff runs
#include "TerrainSync.h"     // landscape grids and settings over the session
#include "SceneAutosave.h"   // the solo recovery snapshot, independent of a session
#include "AssetAutosave.h"   // the same for dirty asset tabs
#include "NotificationStore.h"
#include <HorizonScene/HorizonScene.h>
#include <Scripting/ScriptEngine.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/RvtLandscape.h>   // RvtLandscape::DebugInfo (the Virtual Texture page's status)
#include <HorizonScene/FixedStep.h>
#include <HorizonScene/AudioEngine.h>
#include <HorizonScene/AudioSystem.h>
#include <HorizonScene/WeatherAudio.h>
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/CollisionSystem.h>
#include <HorizonScene/AnimationNotify.h>
#include <HorizonScene/UIInputSystem.h>
#include <HorizonScene/GameInstanceHost.h>
#include <HorizonScene/PlayerHost.h>
#include <HorizonScene/EntityHost.h>
#include <HorizonScene/AnimatorHost.h>
#include <HorizonScene/HcCodegen.h>
#include <HorizonScene/EngineApi.h>   // GameServicesBinding + the fill* functions
#include <HorizonScene/AntiCheat/AntiCheatHost.h>   // OnCheatDetected in the preview (no kick)
#include <HorizonScene/Net/NetGameSession.h>        // the multiplayer session (plan Â§5.6)
#include <HorizonGameServices.h>      // the C-ABI tables a GameLogic module receives
#include <SourceControl/GitInstall.h>
#include <SourceControl/GitProbe.h>
#ifdef HE_HAVE_LIBSSH2
#include <ContentSync/SftpProbe.h>
#endif
#include <Net/RouterProbe.h>
#include "GitController.h"
#include "TeamSyncController.h"
#include "McpClaudeProbe.h"      // Tool Status: can Claude actually reach this editor
#include "McpLockBook.h"         // external locks, per MCP client
#include "DeferredHandleRetireList.h" // Vulkan viewport descriptor sets, freed behind the GPU
#include "EditorCommands.h"
#include "PlayCellStreaming.h"   // a split scene's cells streamed while playing
#include <HorizonScene/LandscapeRuntime.h>   // the world-scale tile landscape (Thema 326)
#include <HorizonScene/LandscapeWorldProxies.h>
#include <HorizonScene/LandscapeStamps.h>
#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <future>
#include <memory>
#include <thread>
#include <chrono>
#include <unordered_map>
#include <unordered_set>

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#include <cstdint>
#endif

// The MCP listener is held by pointer, so the 78 files that include this one
// do not parse McpBridge.h and the tool registry behind it (EDT-1209). Who
// calls into the bridge includes McpBridge.h itself.
namespace HE::Ed { class McpBridge; }
namespace HE::landscape { class RvtLandscape; }

// Stable userdata struct for SDL async dialog callbacks.
// Lives as a member of EditorApplication — never on the stack.
struct SDLDialogBridge
{
	std::string* pendingDirResult  = nullptr;
	bool*        pendingDirReady   = nullptr;
	std::string* pendingFileResult = nullptr;
	bool*        pendingFileReady  = nullptr;
};

// The editor's own settings (EditorConfig) and its mode enum. Moved into a
// header of their own so the settings table the MCP tools drive can be
// compiled — and tested — without this file's ImGui/SDL/renderer stack.
#include "EditorConfig.h"

// One captured warning/error from a play session (post-PIE report).
struct PlayLogEntry
{
	HE::LogLevel level;      // Warning or Error/Critical
	std::string  message;
	float        time = 0.0f; // play-clock seconds it was FIRST logged
	int          count = 1;   // consecutive identical repeats collapsed into this entry
};

// All data the UI layer needs — assembled by EditorApplication each frame.
// No raw application pointer; UI code only sees this context.
struct AppContext
{
	// ImGui readiness flag (read-only for UI)
	bool           imguiReady = false;

	// Quit callback — called when the user requests exit from the UI
	std::function<void()> quit;

	// Saves the viewport as the open project's Project Hub picture
	// (ProjectThumbnail.h). EditorUI::endProjectSession calls it, so closing
	// and switching projects both leave one; quitting takes it in OnShutdown.
	std::function<void()> captureProjectThumbnail;

	// Toggle a profiler benchmark capture (same path as the F9 hotkey: disables
	// vsync on start so frame times reflect true cost, dumps + restores on stop).
	std::function<void()> toggleProfilerCapture;

	// Apply a vsync change THROUGH Application::setVSync so the app's vsync state
	// (used by the profiler capture to save/restore) stays in sync with the editor's
	// preference — otherwise a capture restores a stale vsync after F9.
	std::function<void(bool)> setVSync;
	// Apply a VSync-off frame cap through Application::setMaxFps (0 = unlimited).
	std::function<void(float)> setMaxFps;

	// Config (mutable — UI writes changes directly)
	EditorConfig&  editorConfig;
	bool&          vsync;
	std::string&   backendName;

	// Renderer backend identity (read-only for UI)
	HE::RendererBackend backend;

	// Global state + project manager (UI calls addKnownProject, writeConfig, etc.)
	GlobalState*       globalState  = nullptr;
	ProjectManager*    projectManager = nullptr;
	IRenderer*         renderer     = nullptr;
	// The app's device-input state. Settings uses it for the gamepad section:
	// connected-pad readout, live axis values, and the deadzone knobs (which
	// live on Input so the filter and its setting cannot drift apart).
	Input*             appInput     = nullptr;
	HE::Window*        window       = nullptr;
	HorizonWorld*      world        = nullptr;
	ContentManager*    contentManager = nullptr;

	// The editor's own audio device — alive for the whole session, not just play
	// mode, so a panel can audition a clip without entering PIE. Panels must stop
	// the handles they start (a tab that closes while looping has no UI left to
	// kill it); everything an editor preview needs beyond play/stop lives on the
	// transport block of AudioEngine.
	AudioEngine*       audioEngine  = nullptr;
	// A second engine for the editor's own UI tones (EditorRewards.h,
	// "Routing"): not the project's mixer, so the project's master and mute do
	// not reach it and stopAll() after Play does not cut it. Created closed;
	// EditorRewards opens its device only while a tone is possible.
	AudioEngine*       uiAudioEngine = nullptr;

	// The project's app-wide GameInstance graph (edited in the Game Instance
	// window). commitGameInstance re-registers it with the app runtime + saves it.
	HorizonCode::Graph*   gameInstanceGraph = nullptr;
	std::function<void()> commitGameInstance;

	// Push the project's collision matrix into the RUNNING simulation. Bound by
	// EditorApplication, which is the only thing that holds the PhysicsWorld;
	// the settings page calls it after saving an edit.
	//
	// A callback rather than a PhysicsWorld pointer on this struct: the world is
	// created at play start and destroyed at play stop, so a pointer here would
	// be right for as long as nobody looked at it. Doing nothing outside play
	// mode is correct — the next play start reads the matrix from the project.
	std::function<void()> applyCollisionLayers;
	// Same contract for the project's physics settings (gravity; the fixed rate
	// is read per step, so it needs no push): the Simulation page calls it after
	// saving, and a crate resting in the preview falls the new way at once.
	std::function<void()> applyPhysicsSettings;
	// The Runtime Virtual Texture driver's state for the Project Settings ▸ Virtual Texture page (Thema 333): a SNAPSHOT
	// made when the page asks, empty (running == false) while the driver is off. A callback rather than a pointer to the
	// driver, which the editor resets whenever the setting is switched off.
	std::function<HE::landscape::RvtLandscape::DebugInfo()> rvtDebugInfo;
	// A stamp's heightmap file was rewritten (the Stamp Heightmap window): the stamps' pictures are read again and their tiles with them.
	std::function<void()> reloadLandscapeStamps;
	ScriptEngine*      propScriptEngine = nullptr; // read-only, for inspector property reading

	// Editor scene-view camera (orbit/fly/focus). Owned by EditorApplication;
	// the UI drives it from viewport input and pushes it to the renderer.
	EditorCamera*      editorCamera = nullptr;

	// Entities selected in the outliner/viewport — drives the Details panel.
	// A SET (see EditorSelection.h): `selection.primary()` is the one entity a
	// single-entity consumer (gizmo, focus, collab lock) works with, and
	// `selection.entities()` is what a whole-selection gesture (delete, the
	// viewport markers) walks. Pruned every frame before the UI reads it, so
	// every member is a valid handle.
	EditorSelection& selection;

	// Play-in-editor: snapshot on play, restore on stop
	bool isPlaying = false;
	// The cells Play streams in a split scene (PlayCellStreaming), for the
	// Streaming tab; null before the first Play.
	const HE::CellRuntime* playCells = nullptr;
	// An APPLICATION project has no play mode: its UI runs permanently and the
	// viewport panel is the app itself (docs/he-apps-plan.md E2). Panels that ask
	// "are we playing?" to decide whether the in-game UI owns the pointer must
	// ask this as well, or the preview would be a picture you cannot click.
	bool appLivePreview = false;
	// Rebuild that preview from the saved assets. Bound only in an application
	// project; the viewport toolbar's transport calls it instead of play/stop.
	std::function<void()> restartAppPreview;
	// Transport pause. Meaningful only while playing, and always false outside it.
	bool isPaused  = false;
	// Post-PIE report: the warnings/errors captured during the last play session
	// (guarded by playLogMutex — workers may still append while the UI reads),
	// and the open-flag for the report window (set when play stops with entries).
	std::vector<PlayLogEntry>* playLog = nullptr;
	std::mutex*                playLogMutex = nullptr;
	bool*                      playReportOpen = nullptr;
	std::function<void(bool)> setPlayMode;
	// Play mode WITH a multiplayer session (docs/gameplay-replication-plan.md
	// §5.6 variant 1: two processes, like collaboration). Both restart play mode
	// if it is already running, because a session belongs to the session it was
	// opened in. `port` 0 = the project's Default port (Project Settings ▸ Game
	// ▸ Multiplayer), which may itself be 0 and then means "let the OS pick";
	// `address` is host:port.
	std::function<void(int port)> playAsHost;
	std::function<void(const std::string& address, const std::string& code)> playAsJoin;
	// What the menu shows about the session it opened: 0 Idle, 1 Hosting,
	// 2 Connecting, 3 Joined, 4 Failed; the code a joiner needs (empty on a
	// client, always); and the port that was actually opened.
	std::function<int()>         netSessionStatus;
	std::function<std::string()> netJoinCode;
	std::function<int()>         netBoundPort;
	// The four lines the stats overlay shows while a session runs (plan §8.5):
	// whether this process is the host, how many players are in, the round trip
	// and the share of reliable traffic that had to be resent. Ping and loss are
	// 0 without a real socket underneath, which is the truth rather than a guess.
	std::function<int()>         netPlayerCount;
	std::function<float()>       netPingMs;
	std::function<float()>       netLossPercent;
	// And what the replicated VARIABLES cost (plan §6.2, §8.5). The overlay is
	// the one place "this variable changes thirty times a second and belongs in
	// the snapshot instead" becomes visible rather than folklore, so it names
	// the three most expensive by bytes since the session started. A pair of
	// plain strings, because the panel has no business knowing what a
	// PropertyReplicator is.
	std::function<int()>                      netPropertyCount;
	std::function<std::vector<std::string>()> netCostliestProperties;
	// Freeze / thaw the world tick, and let exactly one frame through. stepFrame
	// pauses first when the scene is still running, so "step" is one gesture from
	// any transport state.
	std::function<void(bool)> setPaused;
	std::function<void()>     stepFrame;
	// A HorizonCode run is stopped at a breakpoint (HcExecTrace::isPaused). The
	// transport's Pause cell then reads as Continue — a resume lets the stopped
	// run go on before the world ticks again — and Step Node lights up: run the
	// stopped node, stop at the next. A step whose run simply ends unpauses
	// the world; the next breakpoint stops it again. True outside play mode
	// too, in an application project, whose UI runs without a play session.
	bool                      hcSuspended = false;
	std::function<void()>     stepNode;
	// PIE UI pointer feed: viewport-relative mouse in render-target pixels +
	// viewport size + LMB state + this frame's wheel; valid=false while
	// outside/captured. The wheel rides along because a scroll box under the
	// cursor has to get it before the editor camera's dolly does.
	std::function<void(float mx, float my, float vpW, float vpH,
	                   bool down, bool valid, float wheel,
	                   bool rightDown, bool doubleClick)> reportPlayUIPointer;
	// …and WHERE that image sits, so an OS file drop can be turned into the same
	// coordinates. A drag from the desktop is not a mouse: it arrives as its own
	// SDL event with a position in the window that received it, and nobody but
	// the panel knows where in that window the preview is. `x`/`y` are the
	// image's top-left corner in window points, `scale` turns points into
	// render-target pixels, and `windowId` is the SDL window the panel is in —
	// a torn-off viewport is a different window, and a drop on it is not a drop
	// on the main one.
	std::function<void(float x, float y, float scaleX, float scaleY,
	                   unsigned windowId)> reportPlayUIRect;

	// ── Scene file management ──────────────────────────────────────────────
	// currentScenePath is empty for an unsaved/new scene. sceneDirty reflects
	// unsaved changes since the last save/load (tracked via the undo revision).
	std::string& currentScenePath;
	bool         sceneDirty = false;
	// Raised by EditorApplication when an OS close request was vetoed — either the
	// scene or an asset panel has unsaved edits (including a panel whose tab was
	// already closed); the UI turns it into a guarded Quit and clears it.
	bool&        exitRequested;
	std::function<bool(const std::string&)> saveSceneToPath; // write world → .hescene (JSON); false = not written
	std::function<void(const std::string&)> openScene;          // load .hescene, replacing the world
	std::function<void(const std::string&)> openSceneAdditive; // merge .hescene into the existing world
	std::function<void()>                    newScene;        // clear to an empty scene
	std::function<void()>                    endProjectRuntime; // EditorApplication::endProjectRuntime

	// ── Crash recovery ─────────────────────────────────────────────────────
	// A recovery snapshot an earlier session of this project left behind
	// (SceneAutosave: the scene it came from, when, at which revision). Null
	// when there is none or it has been answered; the recovery dialog raises
	// itself on it. Restore loads it into the world as one undoable step and
	// leaves the scene dirty; delete removes the file; defer keeps it on disk
	// for the next start and stops asking this session.
	const HE::Ed::RecoveryInfo* recoveryOffer = nullptr;
	std::function<bool()> restoreRecovery;
	std::function<void()> discardRecovery;
	std::function<void()> deferRecovery;
	// The same for asset tabs (AssetAutosave): every recovery copy of an
	// unsaved script/material/widget/... file an earlier session left behind.
	// Null when there are none or the dialog has been answered; the asset
	// recovery dialog raises itself on it, after the scene's. Restore writes the
	// copy over the file (keeping the replaced version under
	// Saved/Autosave/Assets/Replaced) and reloads whatever shows it; delete
	// removes the copy; defer keeps them all for the next start.
	const std::vector<HE::Ed::AssetRecoveryEntry>* assetRecoveryOffers = nullptr;
	std::string assetRecoveryReplacedDir;
	std::function<bool(const std::string& key, std::string* error)> restoreAssetRecovery;
	std::function<void(const std::string& key)> discardAssetRecovery;
	std::function<void()> deferAssetRecovery;

	// Undo/redo. UI calls undoSys capture/stash/commit around mutations;
	// undo()/redo() also reset the selection (entity handles are remapped).
	EditorUndo* undoSys = nullptr;
	std::function<void()> undo;
	std::function<void()> redo;

	// ── Entity editing gestures ──────────────────────────────────────────────
	// Duplicate / cut / copy / paste / delete of the SELECTION, one
	// implementation behind the Edit menu, the Outliner's context menu and the
	// keyboard. Each one snapshots for undo itself, so callers just call.
	// Delete takes the whole set; duplicate, copy and cut act on the PRIMARY
	// entity only — the clipboard is one prefab blob, and a multi-entity
	// clipboard is a later step.
	//
	// The clipboard behind them is a prefab BLOB, not an entity handle: the
	// entity it came from is gone after a cut, and the whole world is replaced
	// by an undo, so a handle would name something else by the time it is
	// pasted. It is also why the components are not copied by hand — the
	// serializer already knows all of them, and the next component added to the
	// engine would otherwise be the one nobody remembers to copy.
	std::function<void()> duplicateEntity;
	std::function<void()> copyEntity;
	std::function<void()> cutEntity;
	std::function<void()> pasteEntity;
	std::function<void()> deleteEntity;
	// A rename typed into the Outliner or the Details name field, for an entity
	// somebody else in the session is editing. True = it went to the host as a
	// request and the caller must NOT rename locally (the name would hold here
	// and nowhere else until the holder's next edit overwrote it). False = no
	// conflict (or no session): rename as always. Unbound in tests = false.
	std::function<bool(Entity, const std::string& newName)> askHostToRename;
	// Is there anything to paste? Drives the Paste item's enabled state.
	bool entityClipboardFull = false;

	// ── Placed prefabs ───────────────────────────────────────────────────────
	// The Details panel's two verbs on a prefab instance: take one authored
	// change back to what the asset says, and write the placement back into
	// its asset. Bound by EditorApplication because both reach past the world
	// — the content manager's resident copy, the file, the other placements'
	// sync, the undo stack. `root` is the entity carrying the
	// PrefabInstanceComponent. Both return whether it happened.
	std::function<bool(Entity root, const PrefabInstanceComponent::Override&)> revertPrefabOverride;
	// The two structural changes, taken back the same way: a child deleted
	// here is re-created from the asset (by its template record), a child
	// added here is deleted (by entity).
	std::function<bool(Entity root, const HE::UUID& templateEntity)> revertPrefabRemoval;
	std::function<bool(Entity root, Entity entity)>                  revertPrefabAddition;
	std::function<bool(Entity root)> pushToPrefab;
	// "I just edited this entity's components, and it may not be selected."
	// The override recording (recordPrefabEdits) works off the SELECTION,
	// because a human edits what is selected — except for the Outliner's eye,
	// which flips `visible` on a whole subtree without selecting any of it. A
	// placed prefab's child hidden that way would be put back by the save-time
	// sync, silently. Naming the entity here makes the next recording pass
	// look at it as if it had been selected.
	std::function<void(Entity)> noteEntityEdited;

	// Editor/hub flags (mutable)
	bool& projectLoaded;
	bool& contentRefreshPending;
	bool& contentRefreshDone;

	// Startup toolchain probe (cmake + C++ compiler), run once on a background
	// thread so a slow/missing toolchain never blocks editor init. Null until
	// the probe finishes. The tool setup dialog (ToolSetupDialog) opens when
	// it's non-null and something's missing, unless suppressed in preferences.
	const HE::hccg::ToolchainProbe* toolchainProbe = nullptr;
	std::function<void()> recheckToolchain; // re-runs the probe (after the user installs something)

	// Auto-install of the missing toolchain (see HcCodegen::installToolchain). The
	// tool setup dialog calls startToolchainInstall(needCmake, needCompiler);
	// the install runs on a background thread and streams output, which the dialog
	// shows live by polling toolchainInstallLog() each frame.
	std::function<void(bool needCmake, bool needCompiler)> startToolchainInstall;
	std::function<std::string()> toolchainInstallLog; // thread-safe snapshot of the streamed output
	bool toolchainInstalling  = false; // an install is currently running
	bool toolchainInstallDone = false; // the last install finished (success or failure)
	bool toolchainInstallOk   = false; // finished, launched an installer, and it exited 0
	// What the running install's process tree is doing, and the way to end it. Null /
	// empty where the editor has no install to watch.
	const HE::hccg::ToolchainInstallControl* toolchainInstallControl = nullptr;
	std::function<void()> cancelToolchainInstall; // ends winget and the installers below it

	// Build ▸ Build and Reload Game Logic: hot-swap the module that was just
	// compiled into the RUNNING play session (onStop the old image, load the new
	// one, re-inject the service tables, onStart). Returns false when there is
	// no session to swap into — the fresh module is then simply what the next
	// Play loads, which is why the caller reports it rather than treating it as
	// a failure. Must be called on the UI thread: it touches the world.
	std::function<bool()> reloadGameLogic;

	// Startup source-control probe (git, git-lfs, identity, credential helper),
	// same shape as the toolchain one above: run once on a background thread,
	// null until it finishes. That null is load-bearing — without it the "Source
	// Control Not Ready" dialog would flash on every startup before the answer
	// is known.
	const HE::Sc::GitProbe* gitProbe = nullptr;
	std::function<void()> recheckGit;
	// Sets user.name / user.email globally and re-probes. Offered in the dialog
	// because an unset identity is the most common reason a first commit fails
	// and the fix is one git config call, not an install.
	std::function<void(std::string name, std::string email)> setGitIdentity;
	bool gitIdentityApplying = false;

	// Installing git when the probe found none (HE::Sc::runGitInstall), started
	// only by the user pressing "Install Git". Same shape as the toolchain install
	// above: a worker streams the installer's output, the dialog polls the log
	// each frame, and the probe re-runs when it ends — and if git now runs, the
	// project's repository is looked up again, so the panel picks up where it was.
	std::function<void()> startGitInstall;
	// The same for Git LFS (HE::Sc::GitInstallTarget::GitLfs): same worker, log and
	// flags — only one install runs at a time — so gitInstallIsLfs says which of
	// the two the log and the done/ok flags belong to.
	std::function<void()> startGitLfsInstall;
	// Stops waiting for Apple's installer (the only wait that can be stopped:
	// a package manager that is already running cannot be interrupted).
	std::function<void()> cancelGitInstall;
	std::function<std::string()> gitInstallLog; // thread-safe snapshot of the streamed output
	bool gitInstalling   = false; // an install is currently running
	bool gitInstallDone  = false; // the last install finished (success or failure)
	bool gitInstallOk    = false; // finished, and `git --version` (LFS: `git lfs version`) ran afterwards
	bool gitInstallIsLfs = false; // the install that is running / last ran is Git LFS, not git

	// Startup collaboration-reachability probe (router / port forwarding / IPv6),
	// same null-means-still-running convention as the two above. Read-only: it
	// discovers the router but never creates a mapping. Shown in
	// Preferences ▸ Editor ▸ Tool Status and in the Collaboration window.
	const HE::Net::RouterProbe* routerProbe = nullptr;
	std::function<void()> recheckRouter;

	// Whether a Claude session can actually drive this editor. Unlike the three
	// above this one does NOT run at startup, and the two states have to be told
	// apart: null with claudeProbing false means nobody has asked yet, null with
	// it true means the answer is on its way. Folding those together would be a
	// "Recheck" button locked from the first frame of the session.
	//
	// It is left until asked for because asking is not free and not invisible:
	// it starts the `claude` CLI, which starts the shim, which connects to this
	// very editor. Doing that unbidden at every launch would spend seconds and
	// make the footer blink about a client the user never invited.
	const HE::Ed::McpClaudeProbe::Probe* claudeProbe = nullptr;
	bool claudeProbing = false;
	std::function<void()> recheckClaude;

	// Source-control state for the panel and the Content Browser badges. Null in
	// builds without the module.
	GitController* git = nullptr;
	// Saving through the team server (sourceControl.mode = "teamServer"): the
	// panel's team-sync view. Null in tests that build no editor.
	TeamSyncController* teamSync = nullptr;

	// Performance counters (mutable, updated each frame by UI)
	float* frametimeHistory = nullptr;
	int    fpsHistorySize   = 0;
	int&   fpsHistoryOffset;
	float& fpsAccum;
	int&   fpsAccumCount;
	float& smoothFps;

#ifdef HE_IMGUI_ENABLED
	// ── Editor tabs ──────────────────────────────────────────────────────
	struct EditorTab
	{
		std::string label;
		std::string assetPath; // empty for built-in tabs like Viewport
		bool        closable = true;
		bool        open     = true;
	};
	std::vector<EditorTab>& tabs;
	int&                    activeTab;

	// Fonts
	ImFont* fontBody       = nullptr;
	ImFont* fontSubheading = nullptr;
	ImFont* fontHeading    = nullptr;
	ImFont* codeFont       = nullptr;  // monospace, for the script code editor

	// Logo
	ImTextureID logoTexture = 0;
	int         logoW       = 0;
	int         logoH       = 0;

	// Content browser icon textures (white images, tinted at render time).
	// There is one per HE::AssetType the browser can show: the grid used to pick
	// icons by file EXTENSION, which meant every engine asset — all of them
	// ".hasset" — matched nothing and rendered as an empty button. The extension
	// map now only serves loose source files (.png/.obj/.lua/…).
	struct CbIcons
	{
		ImTextureID folder   = 0;
		ImTextureID material = 0;
		ImTextureID model2d  = 0;
		ImTextureID model3d  = 0;
		ImTextureID script   = 0;
		ImTextureID sound    = 0;
		ImTextureID texture  = 0;
		ImTextureID scene    = 0;
		ImTextureID materialFunction    = 0;
		ImTextureID shader              = 0;
		ImTextureID prefab              = 0;
		ImTextureID animationClip       = 0;
		ImTextureID propertyAnimClip    = 0;
		ImTextureID widget              = 0;
		ImTextureID horizonCodeClass    = 0;
		ImTextureID inputAction         = 0;
		ImTextureID inputMappingContext = 0;
		ImTextureID particleSystem      = 0;
		ImTextureID animatorStateMachine= 0;
		ImTextureID font                = 0;
	} cbIcons;

	// Toolbar icon textures
	struct ToolbarIcons
	{
		ImTextureID play = 0;
		ImTextureID stop = 0;
		ImTextureID undo = 0;
		ImTextureID redo = 0;
	} toolbarIcons;

	// Content browser splitter
	float& cbTreeWidth;

	// Project hub transient state
	int&   hubSelectedPreset;
	int&   hubSelectedLang;   // scripting-language pick (ProjectScriptLanguage order)
	// "Advanced Shader Effects" in the create form. Decides whether the new
	// project may author MATERIALS at all, and therefore which renderer its
	// packaged build links (docs/he-apps-plan.md A0/E1b). On by default: that is
	// what every project before the switch existed had.
	bool&  hubAdvancedShaderFx;
	char*  hubProjectName = nullptr;  // points into EditorApplication's char array
	int    hubProjectNameSize = 0;
	char*  hubProjectDir  = nullptr;
	int    hubProjectDirSize  = 0;
	std::string& hubCreateError;
	std::string& hubOpenError;
	int&   hubRemoveIndex;
	bool&  hubRemoveRequested;
	std::string& pendingDirResult;
	bool&  pendingDirReady;
	std::string& pendingFileResult;
	bool&  pendingFileReady;
	SDLDialogBridge* dialogBridge = nullptr;
#endif

	// Live collaboration session (see CollabController). Null until the editor
	// has constructed it; the panel treats that as "not available".
	CollabController* collab = nullptr;
	// The team server connection (see TeamController): login, presence, and
	// the team sessions it sets up on `collab`. Null in tests.
	TeamController* team = nullptr;

	// The MCP bridge, for the two places that have to show what it is actually
	// doing: the Remote Control page in Preferences and the footer chip. READ
	// ONLY from the UI — the on/off decision travels one way, from
	// EditorConfig::McpServerEnabled through the frame loop's setEnabled, so the
	// panel writes the config and nothing else. What the UI needs the pointer
	// for is the half of the state the config cannot answer: whether the
	// listener actually came up, on which port, and how many clients are on it.
	// Null in a headless/test context.
	HE::Ed::McpBridge* mcp = nullptr;
	// The MCP clients' screenshot cameras, for the viewport's tags over the
	// frame (McpCameraGizmos::drawViewportLabels). READ ONLY: the tool writes
	// it, the bridge erases from it, both on the frame thread. Null in a
	// headless/test context.
	const HE::Ed::McpClientCameras* mcpCameras = nullptr;

	// Things that happened without the user asking — a peer that could not apply
	// a delete, a scan that could not read a file, an asset nobody answered
	// about. Posted from ANY thread (see NotificationStore), drawn by the footer
	// bell and its flyout. Null in a headless/test context, so every caller has
	// to check — which is also why posting goes through the helper below rather
	// than being written out at forty call sites.
	HE::Ed::NotificationStore* notifications = nullptr;

	// Hand an ON-DISK reference rewrite to the editor's single retarget queue
	// (EditorApplication::enqueueRetargetOnDisk). Panels must not run one
	// themselves: the walk rewrites every referencing file, and two of them over
	// the same file — a local move and an approved remote rename, say — lose one
	// rewrite entirely. It is also far too slow for a frame on a real project.
	// The IN-MEMORY half stays with the caller and stays on the main thread.
	// Null in tests/headless: callers fall back to doing it inline.
	std::function<void(const std::string& oldRel, const std::string& newRel, bool folder)>
		enqueueRetarget;

	// Per-user undo/redo used INSTEAD of the snapshot stack while a session is
	// running — see CollabUndo.h for why snapshots cannot work there.
	CollabUndo* collabUndo = nullptr;

	// An absolute path → the key a session addresses it by, or empty when it is
	// nothing a session carries. EditorApplication::collabSyncKey behind a
	// function, because panels need the same answer and cannot reach it: a
	// content-relative path cannot name a C++ class (Source is a SIBLING of
	// Content, so the content root does not contain it), and using the
	// content-relative form there silently made every create and delete of a
	// C++ class a local-only one — in a session that says the file travels.
	std::function<std::string(const std::string&, bool /*isFolder*/)> collabKeyForPath;
};

class EditorApplication : public HE::Application
{
public:
	// Both defined in .cpp, where ScriptEngine and McpBridge are complete.
	explicit EditorApplication(std::string startupPath);
	~EditorApplication() override;

public:
	// Logger sink target: appends a play-session warning/error (any thread).
	void appendPlayLog(HE::LogLevel level, const char* message);

protected:
	HE::ApplicationConfig GetConfig()          const override;
	void OnInit()                                    override;
	void OnRender(float dt)                          override;
	void OnShutdown()                                override;
	bool OnEvent(const SDL_Event& event)             override;
	// Zero outside play mode: a C++ game-logic module has no business ticking
	// while somebody is building the level. Inside it, the game clock — which
	// the editor's own pause already holds at zero.
	float GameLogicDeltaTime(float rawDt)            override;

	std::unique_ptr<IRenderer> CreateRenderer()      override;

private:
	bool m_imguiReady        = false;
	bool m_projectLoaded     = false;
	bool m_contentRefreshPending = false;
	bool m_contentRefreshDone    = false;
	// Set once, by CreateRenderer: the backend the renderer was created with.
	HE::RendererBackend m_backend = HE::RendererBackend::OpenGL;
	std::string m_backend_name;
	ProjectManager m_projectManager;
	EditorConfig m_editorConfig;
	// The user's own graphics values, set aside while the open project's are the
	// ones in m_editorConfig (syncGraphicsSource). What the config file gets, and
	// what comes back when the project closes or the preview is switched to
	// "my own values".
	EditorConfig m_userGraphics;
	bool         m_graphicsFromProject = false;
	// The graphics a script's quality rows chose while the preview plays
	// (HE::api::settings). Kept apart from the open project's settings so that a
	// script never edits, or dirties, the project: the settings host writes here,
	// syncGraphicsSource and projectShadowSettings read it while active, and
	// stopping play drops it.
	HE::ProjectGraphics       m_playGraphics;
	HE::ProjectShadowSettings m_playShadows;
	bool                      m_playQualityActive = false;

	// App-wide HorizonCode host: owns the runtime the editor world runs on and
	// the GameInstance script. m_gameInstanceGraph is the authored source (edited
	// in the Game Instance window, saved to the project); the host holds the live
	// running copy. Loaded per project; OnInit/OnShutdown fire around play mode.
	GameInstanceHost   m_gameInstance;
	// Player controller/character instances + input pump — PIE only (begun on
	// entering play mode, ended on leaving). Shares m_gameInstance's runtime.
	PlayerHost         m_playerHost;
	// HorizonCode classes attached to scene entities (ScriptComponent pointing at
	// a class asset) — PIE only, same lifetime as m_playerHost, same runtime.
	EntityHost         m_entityHost;
	// The state machines' sync graphs — PIE only, same lifetime and runtime.
	// Handed to the animation phase rather than ticked here, so each graph fires
	// right before the transitions it feeds.
	AnimatorHost       m_animatorHost;
	// This frame's animation notifies — PIE only, and a member so its storage
	// outlives the frame that emptied it.
	HE::NotifyQueue    m_animNotifies;
	HorizonCode::Graph m_gameInstanceGraph;
	void loadGameInstanceGraph();  // read the project's GameInstance.hcode → host
	void saveGameInstanceGraph();  // write m_gameInstanceGraph → project file
	std::string gameInstancePath(); // <projectDir>/GameInstance.hcode
	// The open project's Shadows page as the renderer takes it (no project =
	// defaults = the historical constants). HE_DUMP_SHADOW overrides it for a
	// headless capture: "distance,cascades,resolution,lambda,slopeBias,minBias",
	// any trailing field may be left off.
	IRenderer::ShadowSettings projectShadowSettings();
	// Which graphics values m_editorConfig holds this frame: the open project's
	// (graphics.enabled, preview mode "same as the project") or the user's own.
	// Every frame, before the renderer is handed them.
	void syncGraphicsSource();
	// The gamepad deadzones the game in the editor runs with: the project's when
	// it sets them (input.enabled), the editor's own otherwise.
	float playStickDeadzone();
	float playTriggerDeadzone();

	// Per-project open-tab persistence (stored in the global config keyed by
	// project path). restoreOpenTabs runs on project load; saveOpenTabs runs when
	// the tab set changes (via the signature check each frame) + on shutdown.
	// Write an asset file verbatim and reload it. Shared by remote asset updates
	// and by collaborative undo — writing bytes rather than deserializing by type
	// is what makes both uniform across every asset kind.
	void        applyAssetBytes(const std::string& relativePath,
	                            const std::vector<std::uint8_t>& bytes);
	// The team server wrote (or removed) `projectRelPath`: what is loaded or
	// open re-reads it. The open scene is SceneDiskWatch's (it asks).
	void        applyTeamSyncFile(const std::string& projectRelPath);
	// A Planner or Task Board file was written: the team-server sync hears of it, and a
	// running collaboration session gets the file at once (CollabController::kConfigKeyPrefix).
	void        plannerFileSaved(const std::filesystem::path& file);
	void        saveOpenTabs();
	void        restoreOpenTabs();
	std::string m_lastTabSig; // change detection for the auto-save

	// Scene world — created once, alive for the entire editor session
	std::unique_ptr<HorizonWorld> m_editorWorld;

	// Lightweight ScriptEngine used only for reading M.properties in the inspector.
	// Never creates instances; only loadScript + getScriptProperties.
	std::unique_ptr<ScriptEngine> m_propScriptEngine;

	// ── Native C++ game logic (PIE only) ─────────────────────────────────────
	// The module a C++ project builds from its Source/ folder. Loaded when play
	// mode starts and unloaded when it ends, so outside a session
	// logicLoader().logic() is null: the base loop ticks whatever is loaded as
	// soon as a world exists (Application.cpp), and a module started against the
	// EDIT world would have had its onStart fired on the scene somebody is
	// building.
	//
	// The tables and their binding must outlive the loaded library, so they live
	// here — same argument, same layout as GameApplication's block. World and
	// physics resolve per call (both are replaced on a scene switch and on every
	// play session), the ContentManager is bound once because it outlives both.
	HE::api::GameServicesBinding m_gameServicesBinding;
	HeSaveServices               m_saveServices{};
	HePhysicsServices            m_physicsServices{};
	HeInputServices              m_inputServices{};
	HeContentServices            m_contentServices{};
	HeAntiCheatServices          m_antiCheatServices{};
	HeNetServices                m_netServices{};
	HeHcServices                 m_hcServices{};
	HeEngineServices             m_engineServices{};
	// The anti-cheat's event/response side for the preview (docs/anti-cheat-
	// plan.md §6.2.6): in PREVIEW mode from construction, so a report fires
	// OnCheatDetected and goes to the log, but nobody is kicked from a session
	// that is the author's own window and nothing leaves the machine. The
	// `anticheat` rows of every frontend go through it; without a session
	// attached (the preview has none yet) the readers answer their defaults.
	HE::AntiCheat::AntiCheatHost m_antiCheat;
	// The multiplayer session for play mode (docs/gameplay-replication-plan.md
	// §5.6 variant 1: two processes, like collaboration). Built here and INERT
	// until Play as Host or Join opens one; a member rather than a pointer so
	// Ctx::net is the same object for the editor's whole life.
	//
	// Every session it opens is a PREVIEW: reports and events, but nobody is
	// kicked from a session that is the author's own window, and nothing leaves
	// the machine (anti-cheat plan §6.2.6).
	NetGameSession m_netSession;
	// What Play as Host / Join… were told to do, acted on when play mode starts.
	// Parked rather than run at the click for the reason every other editor
	// action is: opening a session needs the play session's world, and at the
	// click there is not one yet.
	enum class PlayNetIntent : uint8_t { None, Host, Join };
	PlayNetIntent m_playNetIntent = PlayNetIntent::None;
	std::string   m_playNetAddress;    // Join: host:port, as typed
	std::string   m_playNetCode;       // Join: the host's join code
	int           m_playNetPort = 0;   // Host: 0 = the project's Default port
	// Drain the session's queue into every script frontend, at the frame's end.
	void dispatchNetEvents();
	// Open whatever the toolbar asked for, once the play world exists.
	void startPlayNetSession();
	// Fill the block above from the editor's own world/physics/content. Called
	// before every injection — never once at startup: the binding's resolvers
	// are what make a scene switch transparent, and the umbrella has to point at
	// tables that were filled for THIS session.
	void  bindGameServices();
	// Where the current project's built GameLogic module is, or empty when the
	// project is not a C++ one or nothing has been built yet.
	std::filesystem::path builtGameLogicPath();
	// Load it into the running play session (load → inject → onStart). No-op
	// outside play mode and for a project without a built module.
	void  startGameLogic();
	// Hot-swap a freshly built module into the RUNNING session: onStop the old
	// image, load the new one, hand it the tables again, onStart. False when
	// there is no session to swap into — the module is then picked up by the
	// next Play, which is a state and not a failure.
	bool  reloadGameLogic();

	// Physics simulation — active only while in play mode.
	std::unique_ptr<PhysicsWorld> m_physicsWorld;
	// The Runtime Virtual Texture driver of the open landscape (Thema 333 step 4). Made while the project setting (or HE_RVT=1)
	// asks for it, reset when it does not; shared_ptr so the type may stay incomplete here.
	std::shared_ptr<HE::landscape::RvtLandscape> m_rvtLandscape;
	float m_physicsAccum = 0.0f;
	// A split scene's cells, streamed around the play camera — the game's
	// CellRuntime with the editor as its host (PlayCellStreaming.h). Made at the
	// first Play, ended at every Stop before the edited scene is restored.
	std::unique_ptr<PlayCellStreaming> m_playCells;
	// The scene's tile landscape (LandscapeWorldComponent): streamed around the play camera, or around the editor's own while editing, and
	// drawn by the renderer through IRenderer::SetLandscapeProvider (bound at the first update).
	HE::LandscapeRuntime m_landscape;
	PhysicsWorld* m_landscapePhysics = nullptr;   // the physics world the landscape gives its ground to (detached BEFORE that world is destroyed)
	bool m_landscapeNavigation = false;
	std::string m_landscapeContentRoot;   // ContentManager::contentRoot() last given to m_landscape.setProjectRoot(), to skip repeating it
	bool        m_landscapeToolsBound = false;   // LandscapeWorldTools::setRuntime(&m_landscape) was called
	HE::LandscapeStampSync    m_landscapeStamps;    // LandscapeStampComponent entities -> the runtime's overlay
	HE::LandscapeWorldProxies m_landscapeProxies;   // its foliage and water as entities the renderers draw already
	bool m_landscapeBound = false;
	// The headless dump's rings (HE_DUMP_WATERRIPPLE): no physics runs there, so the witness
	// builds the block itself and pushEnvironment hands it to the renderer instead of the
	// physics world's. Off outside the dump.
	WaterRippleBlock m_dumpRipples;
	bool             m_dumpRipplesOn = false;
	// The step is the PROJECT's (ProjectPhysicsSettings::fixedDt, read from
	// currentProject().settings where the accumulator steps): the packaged game
	// reads the same file, so it simulates at the rate the editor previewed at.

	// Audio engine — initialised at startup, active always (spatial update only in play mode).
	AudioEngine m_audioEngine;
	// The voices of the scene's weather (rain/wind/snow/storm beds, thunder) and the
	// ramps they are on — fed each frame after the weather tick, edit mode included.
	WeatherAudio::State m_weatherAudio;
	// The editor's UI tones (AppContext::uiAudioEngine) — never init()ed here;
	// EditorRewards opens and closes it.
	AudioEngine m_uiAudio;

	// Script execution context (play mode only; null outside play mode).
	std::unique_ptr<ScriptContext> m_scriptContext;
	// Maps raw entity handle → Lua instance id (parallel lifecycle to m_scriptContext).
	std::unordered_map<uint32_t, ScriptEngine::InstanceId> m_scriptInstances;

	// Outliner/inspector selection — a set; see EditorSelection.h. Cleared
	// wherever the world is replaced (undo, scene open, play stop), pruned once
	// per frame in makeContext() so a peer's delete never leaves a dead handle.
	EditorSelection m_selection;

	// ── Duplicate / cut / copy / paste / delete ──────────────────────────────
	// Exposed through AppContext (see the block there for what the clipboard
	// holds and why). A copy taken from a scene that was since closed stays
	// valid — it is self-contained data, not a reference into a world.
	//
	// All of them act on the WHOLE selection, one subtree blob per selection
	// root (a child whose parent is selected too travels inside the parent's
	// blob and is not copied a second time), and each takes ONE undo snapshot
	// before its loop, so a single Ctrl+Z reverts the whole gesture.
	std::vector<std::vector<std::uint8_t>> m_entityClipboard;
	void duplicateSelectedEntity();
	void copySelectedEntity(bool cut);
	void pasteEntityClipboard();
	void deleteSelectedEntity();
	// In a session: the targets whose subtree no other participant holds a lock
	// in. The rest are left alone and the user is told, once, by name — a delete
	// the session refuses must not happen here either, or the entity is gone on
	// this machine and alive on every other one.
	// `askHost`: a refused DELETE becomes a request in the host's in-tray
	// (CollabEntityOps.h) instead of a dead end — the same decision an asset
	// delete gets. Off for removals nobody typed (an undo replaying a create).
	std::vector<Entity> withoutPeerHeld(const std::vector<Entity>& targets, const char* verb,
	                                    bool askHost = false);
	// The selection roots that may be copied or removed: valid, not built-in
	// (root, sun, moon), and not under another selected entity.
	std::vector<Entity> editableSelectionRoots() const;
	// Where a copy of `source` belongs: beside it, under the same parent. Shared
	// by duplicate and paste so the two land in the same place.
	Entity siblingParentFor(Entity source) const;

	// Editor scene-view camera
	EditorCamera m_editorCamera;

	// Live collaboration. Poll-driven: pumped once per frame from OnRender.
	CollabController m_collab;
	// The team server: sign-in, presence, invitations. Sets team sessions up on
	// m_collab, so it is declared after it. Pumped right after it.
	TeamController   m_team{ m_collab };
	// Editor-wide "something happened" channel — see NotificationStore.h. Owned
	// here and handed to the UI through AppContext, the same shape m_collab and
	// m_git use, except that this one is written from worker threads too and
	// therefore carries its own mutex.
	HE::Ed::NotificationStore m_notifications;
	GitController    m_git;
	// Saves through the team server when the project says so (topic 199).
	// Over the three above, so declared after them; pumped after m_team.
	TeamSyncController m_teamSync{ m_team, m_git, m_collab };
	// The Planner's Tasks on the team: assignees picked from the roster, "Mine".
	// TaskBoardPanel holds a pointer to the bridge from start-up to shutdown.
	TeamControllerTaskLink m_taskTeamLink{ m_team };
	HE::TaskBoardTeam      m_taskTeam;
	// The local MCP listener. Pumped once per frame from OnRender, next to the
	// collaboration pump and for the same reason: both apply things that came
	// off a socket, and both have to do it on the main thread between the world
	// settling and the UI reading it.
	// One screenshot camera per connected MCP client, keyed on the connection.
	// Owned here rather than inside the tool because the viewport draws them
	// (McpCameraGizmos: a frustum with the client's number in the debug-line
	// block of OnRender, a tag over the frame in ViewportPanel); the tool
	// writes it, the bridge's client-gone hook erases from it. Written only on
	// the frame thread (the bridge pump), read there — no lock.
	// Declared BEFORE the bridge, so it is destroyed AFTER it: ~McpBridge runs
	// stop(), which reports every still-connected client to that hook, and
	// the hook erases from this table.
	HE::Ed::McpClientCameras m_mcpCameras;
	// This frame's debug lines as handed to the renderer, and where in them the
	// MCP camera gizmos sit: a screenshot (RenderSceneImage runs the ordinary
	// frame, debug lines included) hands the renderer the list without that
	// range and puts the full one back afterwards. Both set by the debug-line
	// block in OnRender, every frame; the gizmo range is empty when the block
	// did not run.
	std::vector<DebugLine> m_lastDebugLines;
	// The buffer that block builds into, kept across frames and cleared at its
	// top rather than made fresh: a fresh one regrew to the ground grid's ~2 000
	// lines every frame (a dozen reallocations, 144 KiB, docs/perf-audit/
	// step3-cpu-memory-deep-dive-2026-09-27.md 4.2). m_lastDebugLines is
	// refilled in place for the same reason.
	DebugDrawBuffer m_debugDraw;
	std::size_t m_mcpGizmoLineBegin = 0;
	std::size_t m_mcpGizmoLineEnd   = 0;
	// Made in the constructor and never reset, so it is never null. A pointer
	// only to keep McpBridge.h out of this header; it stays in this slot for
	// the destruction order above.
	std::unique_ptr<HE::Ed::McpBridge> m_mcp;
	// The context the Planner tools hand to PlannerPanel::workspace(): the Tasks database keeps
	// a pointer to it (to reach the Task Board), so it has to outlive the tool call.
	std::unique_ptr<AppContext> m_mcpPlannerCtx;
	// The primary window's size/position/maximized, watched every frame and
	// written to config.json by writeEditorConfig (EditorWindowPlacement.h).
	HE::Ed::WindowPlacementTracker m_windowPlacement;
	bool m_windowPlacementSeeded = false;
	// HE_MCP=1 / HE_MCP_PORT, read once at startup. Separate from EditorConfig
	// because the config is persisted and these must not be: a headless run must
	// not leave the bridge switched on for the next interactive one.
	bool m_mcpEnvEnabled = false;
	int  m_mcpEnvPort    = 0;
	// One-time wiring of the tool handlers, done on the first pump rather than
	// in the constructor: the hooks close over editor state (world, project,
	// play mode) that does not exist yet when the members are built.
	bool m_mcpToolsRegistered = false;
	void setupMcpTools();

	// Write m_editorConfig into config.json. The ONE place that knows the config
	// key for each field — it used to be a block at the end of OnShutdown, which
	// meant a setting changed through `settings_set` only reached disk if the
	// editor was closed cleanly afterwards. OnShutdown still calls it; so does
	// the settings tool, which then reports `persisted: true` truthfully.
	void writeEditorConfig();

	// ── The command gateway ──────────────────────────────────────────────────
	// One door into the scene (EditorCommands.h). Only the MCP tools go through
	// it so far: the editor's own structural commands and the five remote
	// handlers still run on their own wiring, and moving them is the unfinished
	// half of the step that built this class — doing it here would be a
	// behaviour change hidden inside a feature.
	HE::Ed::EditorCommands m_commands;
	// Held by pointer because both sinks need a reference to a member declared
	// further down this class, and because setUndoSinks takes addresses that must
	// not move.
	std::unique_ptr<HE::Ed::SnapshotUndoSink> m_commandSnapshotSink;
	std::unique_ptr<HE::Ed::CollabUndoSink>   m_commandSessionSink;
	void setupEditorCommands();

	// ── Locks an external client holds ───────────────────────────────────────
	// A session lock taken on behalf of an MCP client, kept out of the one
	// followSelection manages. Two things make this its own set rather than a
	// reuse of that one:
	//
	//   • followSelection holds exactly ONE subject and releases the previous
	//     one on every selection change, so a human clicking around would hand
	//     back what a client is in the middle of editing;
	//   • an external lock has to outlive the command that took it, or the undo
	//     entry it produced is dropped by CollabUndo::dropUnowned the moment the
	//     lock goes — an MCP edit would lose its undo seconds after it happened.
	//     The plan's risk section decides it this way (§4, "Lock-Timeout gegen
	//     dropUnowned"): external locks live until the client disconnects.
	//
	// "The client" is the one that took the lock, not any client of this editor:
	// the book records who asked, and a client going hands back exactly its own
	// share (McpLockBook.h, plan §20.3).
	HE::Ed::McpLockBook m_mcpLocks;
	void rememberMcpLock(std::uint64_t subject);
	void releaseMcpLocksOf(HE::Ed::McpClientId client);
	void updateMcpLocks(std::uint64_t nowMs);
	bool mcpLockedByOther(std::uint64_t subject);
	CollabUndo       m_collabUndo;
	// Landscape edits: diffed each frame like the entity set below, so every
	// tool that shapes, paints or plants a landscape replicates (TerrainSync.h).
	HE::Ed::TerrainSync m_terrainSync;
	bool                m_terrainSyncLive = false;   // in a session last frame
	// Entities the session already knows about. Diffed (whenever the structure
	// epoch moved, and once a second regardless) so every creation and deletion
	// path is covered without hooking any of them.
	std::unordered_set<Entity> m_structureKnown;
	// New subtrees whose create the session refused, and for how many frames.
	// Separate from m_structureKnown because "we tried and it did not go" is not
	// "the peers have it" — recording the two as one is what let an oversize or
	// mid-hiccup subtree exist on this machine alone, with nothing retrying and
	// nothing said. Entries leave on the first success or when the retries run
	// out; see syncStructuralChanges for why there is a limit at all.
	std::unordered_map<Entity, int> m_structureUnsendable;
	// The parent each known entity had when the diff last looked (StructuralSync.h
	// reparentedSince), so a move in the hierarchy is published like a create.
	std::unordered_map<Entity, Entity> m_structureParent;
	// Known entities that are gone but whose destroy the session refused, and for
	// how many frames: the same retry rule as m_structureUnsendable.
	std::unordered_map<Entity, int> m_structureUndeletable;
	// A peer's destroy: drop the whole subtree from both records (echo protection).
	void forgetStructureOf(Entity root);
	// Runs the diff only when the world's structure epoch moved, something is
	// still waiting to be retried, or a second passed (StructPassGate).
	void syncStructuralChanges(std::uint64_t nowMs);
	HE::Ed::StructPassGate     m_structureGate;
	// A re-parent the last pass could not send (parent not announced yet, or no
	// connection): the next frame has to look again, like the two retry maps.
	bool                       m_structureReparentPending = false;
	// "Everything that exists" for one pass. A member so the buckets survive
	// between passes; only filled on the frames the gate lets through.
	std::unordered_set<Entity> m_structureCurrent;
	// Asset-level collaboration. Two layers, doing different jobs: item-level
	// DOCUMENT DELTAS make an open graph / UI editor live (the peer patches the
	// document it is already showing), and the debounced whole-file autosave
	// underneath is the baseline that persists edits into each peer's project,
	// serves a peer who opens the tab later, and covers the asset types with no
	// item structure. Locks stay lazy — but "may I edit this" is answered by the
	// HOST when the tab opens, not guessed from the replicated table.
	void updateAssetCollabSync(std::uint64_t nowMs);
	void publishDocDeltas(const std::string& absPath, const std::string& key);
	void applyRemoteDocDeltas(const std::string& key,
	                          const std::vector<HE::Net::CollabSession::DocDelta>& batch);

	// ── Sync keys ────────────────────────────────────────────────────────────
	// The string a syncable thing is addressed by across peers. Three shapes,
	// because not everything a session shares is a file under Content:
	//
	//   "Materials/Rock.hasset"   a content asset, relative to the Content root
	//   "::Source::Player.h"      a C++ source file, relative to <project>/Source
	//   "::LevelScript::"         the scene's HorizonCode graph — no file at all
	//   "::GameInstance::"        the project's GameInstance graph (<project>/…)
	//
	// The reserved prefixes are the existing virtual TAB paths, so a tab is its
	// own key and nothing has to be mapped. A bare content-relative path stays the
	// wire format it already was.
	// `isFolder` is passed, not sniffed with is_directory: the path exists at
	// every call site today, but a caller naming a destination that does not
	// exist yet would be misclassified in silence — and every other folder/file
	// distinction in this code travels as an explicit flag for the same reason.
	std::string collabSyncKey(const std::string& tabPath, bool isFolder = false);
	// Where a key lives locally; empty for a document that has no file of its own.
	std::string collabLocalPath(const std::string& key);
	// A collaboration frame names an asset by its subject (derived from the UUID in
	// its file). This machine's current key for it — wherever the file lives now —
	// or empty when we do not have that asset. The index behind it is rebuilt when
	// the content changes, never per frame.
	std::string keyForCollabSubject(std::uint64_t subject);
	// What this project contains, for the join's content check.
	HE::Net::ProjectFingerprint collabProjectFingerprint();
	// The project directory (currentProject().path may name the .heproj itself).
	std::string projectRoot();
	// Bindings for a tab, including the two documents the editor owns rather than
	// a panel (the level script lives in the world, the GameInstance graph here).
	CollabDocSync::DocBindings collabDocsForTab(const std::string& tabPath);
	// Reserved key prefix for the C++ tree.
	static constexpr const char* kSourceKeyPrefix = "::Source::";
	// Mirrors for the two editor-owned documents (panels keep their own).
	CollabDocSync::DocMirror m_levelScriptMirror;
	CollabDocSync::DocMirror m_gameInstanceMirror;
	// When those two are diffed (CollabDocSync::DiffGate). The signal is
	// m_undo.revision() (every Level Script edit snapshots the scene) plus this
	// count of Game Instance commits and MCP endEdits.
	CollabDocSync::DiffGate m_levelScriptDiffGate;
	CollabDocSync::DiffGate m_gameInstanceDiffGate;
	std::uint64_t           m_editorDocEdits = 0;
	// For the per-frame callers only: true when `key` (one of the two) is due
	// for a diff, and the gate is then counted as run.
	bool editorDocDiffDue(const std::string& key, std::uint64_t nowMs);
	// Those two, edited while their tab is closed (an MCP client's hc_ tools):
	// the tab loop never sees them, so updateAssetCollabSync sends them from here.
	std::unordered_set<std::string> m_collabUntabbedEdits;
	std::unordered_map<std::string, std::uint64_t> m_assetLastAutosaveMs;
	// The recovery snapshot of the open scene, written on a timer whether or
	// not a collaboration session is running (the whole-file autosave above
	// only exists inside one). Configured per project in the project-loaded
	// callback; cleared by a real save, a scene switch and a clean exit.
	HE::Ed::SceneAutosave m_autosave;
	void updateAutosave(std::uint64_t nowMs);
	// What an earlier session left behind, found at project load and offered
	// by the recovery dialog until it is answered (SceneRecoveryDialog). Empty
	// once the user restored, deleted or deferred it — the file itself only
	// goes on the first two.
	std::optional<HE::Ed::RecoveryInfo> m_recoveryOffer;
	// Loads the pending snapshot into the world as ONE undoable step on top of
	// the scene it came from, so Undo is the way back to the file on disk and
	// the scene is dirty until the user saves it. Returns false if there was
	// nothing to restore or the snapshot would not load.
	bool restoreRecoveredScene();
	// The asset tabs' recovery copies (AssetAutosave.h): same timer settings as
	// the scene's, configured in the same project-loaded callback, ticked after
	// the UI with the panels' dirty files. Its prune is what removes the copy of
	// a file that was saved, so there is no call in any panel's save path.
	HE::Ed::AssetAutosave m_assetAutosave;
	void updateAssetAutosave(std::uint64_t nowMs, AppContext& ctx);
	// Offered by AssetRecoveryDialog; entries leave as they are answered.
	std::vector<HE::Ed::AssetRecoveryEntry> m_assetRecoveryOffers;
	// Files a restore just rewrote. The ContentManager only re-reads a loaded
	// asset on its hot-reload poll (loadAsset is a no-op for a loaded path), so
	// the tabs are told to reload AFTER that poll, which the restore forces to
	// run on the next frame — otherwise a tab would re-read the stale copy.
	std::vector<std::string> m_reloadTabsAfterPoll;
	// Assets a collaboration peer's file just replaced. applyAssetBytes re-reads
	// them on the spot, so the tab reload right after it sees the new bytes; the
	// per-type follow-up a hot reload gets (renderer caches, material instances,
	// prefab placements) runs on the next poll, which the arrival forces.
	std::vector<HE::UUID> m_reloadedByPeer;
	// Set by the quit the UI hands us (AppContext::quit), which only fires once
	// the unsaved-changes prompt is through. OnShutdown reads it: the base loop
	// also reaches OnShutdown after an exception in OnRender, and THAT exit must
	// leave the snapshot where a crash would.
	bool m_quitConfirmed = false;
	// Syncable asset tabs that were open last pass, so the ones that closed can
	// drop what the host told them about their lock.
	std::unordered_set<std::string> m_docMirrorPaths;
	// collaboration subject → the asset's UUID, for keyForCollabSubject. The PATH is
	// not stored: it is asked of the ContentManager each time, so a rename needs no
	// invalidation here.
	std::unordered_map<std::uint64_t, HE::UUID> m_collabSubjectIndex;
	std::uint64_t                               m_collabSubjectEpoch = ~0ull;
	std::chrono::steady_clock::time_point       m_collabSubjectRebuilt{};
	// Last transform we recorded for the held subject, so an undo entry spans a
	// whole edit rather than one entry per frame of a drag.
	std::uint64_t    m_undoBaselineSubject = 0;
	float            m_undoBaseline[9] {};

	// In-game UI pointer input during PIE. The viewport panel reports the
	// mouse in render-target pixels each frame (reportPlayUIPointer); the
	// update loop hit-tests + dispatches onClick/onHover* to scripts.
	UIInputSystem::InputState m_uiInputState;
	float m_uiPointerX = 0.0f, m_uiPointerY = 0.0f;
	float m_uiViewportW = 0.0f, m_uiViewportH = 0.0f;
	bool  m_uiPointerDown = false, m_uiPointerValid = false;
	// The right button opens context menus, and a double-click opens a list row.
	// Both are fed from the viewport panel like the left button is; without them
	// the live preview is a preview of an application you cannot fully use.
	bool  m_uiPointerRight = false, m_uiPointerDouble = false;
	float m_uiWheel = 0.0f;   // this frame's notches, consumed by the widget pass
	// Where the preview image sits inside its own window, and how its points map
	// to render-target pixels. Only a file drop needs this: the mouse arrives
	// already converted (reportPlayUIPointer), a drag from the desktop does not.
	float m_uiPanelX = 0.0f, m_uiPanelY = 0.0f;
	float m_uiPanelScaleX = 1.0f, m_uiPanelScaleY = 1.0f;
	unsigned m_uiPanelWindow = 0;   // SDL window id of the panel's viewport
	// The files of the drag in flight, collected between DROP_BEGIN and
	// DROP_COMPLETE, and where it was last seen in preview pixels.
	std::vector<std::string> m_dropPaths;
	float m_dropX = 0.0f, m_dropY = 0.0f;
	bool  m_dropInPreview = false;   // …and whether it is over the preview at all
	// Last frame's UI-navigation buttons (bits: up/down/left/right/activate) —
	// the input layer reports held state, and holding Down must step one entry.
	std::uint8_t m_uiNavPrev = 0;
	// Gamepad East ("Back"): its own edge, because it means "close the top
	// layer" and a held button must not close a whole stack of dialogs.
	bool m_uiBackPrev = false;
	// Tab: its own edge, and read outside the text-field gate because Tab has to
	// work while typing — leaving the field is what it is for.
	bool m_uiTabPrev = false;
	bool  m_widgetTextInputActive = false; // SDL text input toggled for a focused widget field

	// Play-in-editor
	bool m_isPlaying = false;
	// Which project's application UI has already been started (its .heproj path),
	// so the GameInstance's OnInit fires ONCE per project instead of every frame.
	// A path rather than a bool: opening another project has to start that one's
	// UI, and comparing paths says so without a second "project changed" signal
	// to keep in sync. Empty = nothing started.
	std::string m_appUiStartedFor;
	// An application's live preview has to pick up edits. Until the state-preserving
	// hot reload exists (docs/he-apps-plan.md E2 Stufe 3), "picking up an edit" means
	// tearing the preview down and building it again — correct by construction, at
	// the cost of the state it was holding.
	//
	// Set from the asset-saved hook and from the GameInstance commit, CONSUMED at
	// the frame boundary: both of those fire from inside a save, and destroying the
	// widget tree while the thing that triggered the save is still walking it is a
	// crash waiting for a big enough project.
	bool m_appPreviewRestartPending = false;
	// …and whether that pending restart should carry the preview's state across.
	// A SAVE should (the point of E4 Stufe 3: a one-word label fix must not empty
	// a half-filled form); the toolbar's "Restart Live Preview" must not, since
	// getting OUT of a state is the only reason to press it.
	bool m_appPreviewKeepState = true;
	// Tear the application preview down and start it again: OnShutdown, drop every
	// widget, re-register the current GameInstance graph, OnInit. No-op outside an
	// application project. keepState carries what the widgets were holding across
	// the rebuild (docs/he-apps-plan.md E4, Stufe 3).
	void restartAppPreview(bool keepState);
	// The down half of the above: OnShutdown, widgets, timers, and the sounds the
	// preview started. Shared with endProjectRuntime.
	void stopAppPreview();
	// Everything the closed project left running beyond its world: the app preview,
	// its sounds and timers, the source-control worker on its repository. Reached
	// through AppContext::endProjectRuntime from EditorUI::endProjectSession, the
	// one funnel for Close Project and every project switch, and again (a no-op
	// then) at the top of onProjectLoaded for a project created over an open one.
	void endProjectRuntime();
	// The editor camera per project (<project>/Saved/EditorView.json). It was one
	// global view: a new project opened where the last one was left, 8 km from
	// its origin, and its first landscape was nowhere to be seen.
	void saveProjectCameraView();
	void loadProjectCameraView(const std::string& projectPath);
	std::string m_cameraViewProject;    // the project whose view the camera holds
	// Transport pause + single step. The pause GATES THE WORLD TICK; it must never
	// write time::setTimeScale, because that knob belongs to the game — a title
	// with its own pause menu sets it itself, and two owners of one variable fight
	// each other. m_stepFrame lets exactly one tick through and is consumed by the
	// frame that used it, so the pause re-arms on its own.
	bool m_isPaused  = false;
	bool m_stepFrame = false;
	// Play-session log capture (see PlayLogEntry / the post-PIE report window).
	std::vector<PlayLogEntry> m_playLog;
	std::mutex                m_playLogMutex;
	bool                      m_playReportOpen = false;
	void setPlayMode(bool play);
	// Platform.App.quit() from a script asks to leave PLAY mode, not to close the editor —
	// a game testing its own main menu must not take the editor down with it. The
	// request is parked rather than acted on where it arrives: it comes out of a
	// running graph, and setPlayMode tears the runtime that graph is executing in
	// down. Consumed at the top of OnRender.
	bool m_playStopRequested = false;
	// Continue / Step Node for a HorizonCode run stopped at a breakpoint —
	// parked for the same reason: the buttons are pressed during the UI pass,
	// and resuming the run executes arbitrary graph code (Destroy Object,
	// Create Widget, a level load) which belongs in the tick, not in the middle
	// of a frame whose panels are still holding handles. Consumed at the top
	// of the frame, before the world-tick gate is decided.
	enum class HcResume { None, Continue, Step };
	HcResume m_hcResume = HcResume::None;

	// Mouse-captured free-fly camera while playing in the editor — mirrors the
	// packaged game so PIE is navigable. Captured on play-enter, released on exit,
	// toggled with Esc. Drives the scene's main camera from the mouse + WASD.
	bool m_playMouseCaptured = false;
	void setPlayMouseCaptured(bool captured);
	void updatePlayCameraController(float dt);

	// Scene file management. m_currentScenePath is the .hescene the editor
	// world was last saved to / loaded from (empty = new/unsaved). m_savedRevision
	// is the undo revision at that point; the scene is dirty when it differs.
	std::string m_currentScenePath;
	uint64_t    m_savedRevision = 0;
	bool        sceneHasUnsavedChanges() const;   // the undo history moved, or a tile landscape has unsaved edits
	// Both answer whether the file was actually written / read. The UI callers
	// ignore it (the editor log and the title bar already say so); the MCP scene
	// tools are the caller that HAS to know, because the client on the other end
	// cannot see either.
	bool saveSceneToPath(const std::string& path);
	// Host, in a session: the scene settled (somebody saved it, or nobody has
	// touched it for a while), so the host writes it to its own scene file.
	// False when it cannot now (Play, no file yet, a disk conflict pending);
	// the key then stays pending (CollabSettle.h).
	bool persistSessionScene();
	bool m_settleWritingScene  = false;   // persistSessionScene's write is not a new save
	bool m_collabAutosaveWrite = false;   // the session's 1 s autosave is not a save either
	// Hand the current viewport image to the thumbnail cache as this scene's
	// tile. A scene has nothing to render a preview FROM, so its picture is
	// taken at save time instead of generated on demand.
	void captureSceneThumbnail(const std::string& scenePath);
	void captureProjectThumbnail();
	bool openScene(const std::string& path);
	void openSceneAdditive(const std::string& path);
	void newScene();
	// The class key the current scene's level script runs under in play mode:
	// "level:<uuid>" from the scene's PROJECT-relative path, spelled exactly as
	// the packaged game spells it (GameApplication::loadSceneInto →
	// levelScriptKeyForUuid(sceneUuidForPath)), so the Watch window and the
	// trace name the level the way the export does. Empty for an unsaved
	// scene or one outside the project — the world then falls back to
	// HorizonWorld::kUnkeyedLevelScript.
	std::string levelScriptKeyForCurrentScene();
	// Bring every placed prefab in the editor world up to date with its asset
	// (SceneSerializer::syncPrefabInstances). Run after a scene is read and
	// before one is written, so the file on disk never lags the prefab it was
	// placed from. Skipped in a collaboration session: the pass edits the
	// world directly rather than through EditorCommands, and nothing it changed
	// would reach the other participants. True when the pass changed the world.
	bool syncPrefabInstances(const char* when);
	// The same pass when a prefab file changed on disk (git pull, source
	// control sync, another program) and the hot-reload poll re-read it: the
	// open scene follows at once instead of at the next open or save. Undoable,
	// but only when something moved — the poll also re-reads a prefab this
	// editor just pushed, and that pass changes nothing. During play the world
	// is the running session's, so the pass waits for play to end
	// (m_prefabReloadSyncPending, picked up by the next poll).
	void syncPrefabInstancesAfterReload();
	bool m_prefabReloadSyncPending = false;
	// The other direction: what a human just changed on a placed prefab is
	// marked as authored here (SceneSerializer::recordPrefabOverrides), or the
	// save-time sync above would put the asset's value back over it. Runs once
	// per frame in which the undo revision moved, over the SELECTION — a human
	// edits what is selected (Details rows, the gizmo, a rename, a multi-edit),
	// and undo/redo clear the selection, so a restore is never mistaken for an
	// edit. Also called right before the save-time sync, for an edit committed
	// in the very frame the save was asked for. Skipped in a collaboration
	// session for the same reason the sync is.
	//
	// Last frame's selection rides along: an edit committed by clicking
	// ANOTHER entity deactivates the field and moves the selection in the
	// same frame, so by the time the bump is seen the edited entity has left
	// the set. Kept as uuids, not handles — undo re-mints handles, and a stale
	// one can name a new entity.
	void recordPrefabEdits();
	uint64_t              m_prefabEditRevision = 0;
	std::vector<HE::UUID> m_prefabEditLastSelection;
	// Take one authored change back to what the asset says (the entry leaves
	// the list, the placement is synced), or write a placement back into its
	// asset (file + resident copy, then every other placement synced). Both
	// snapshot for undo. False when the asset is not resident or the write
	// failed — the log says which.
	bool revertPrefabOverride(Entity root, const PrefabInstanceComponent::Override& entry);
	// The structural pair: a deleted child back from the asset, an added child
	// out. Same snapshot, same recorder guard.
	bool revertPrefabRemoval(Entity root, const HE::UUID& templateEntity);
	bool revertPrefabAddition(Entity root, Entity entity);
	bool pushToPrefab(Entity root);
	// Build the node-graph material pipelines referenced by the current world ahead
	// of the first draw (no first-frame cross-compile hitch). Materials are resident
	// by call time (preloadAssetRefs ran); a no-op for backends that build eagerly.
	// waitForBuilds: block (repainting the splash) until the background shader builds are
	// done. Only the startup scene does; openScene returns at once and the viewport shows
	// "Compiling shaders" until the last build lands.
	void warmupWorldMaterials(bool waitForBuilds = false);
	// Auto-advances (dt > 0) and pushes the World root's EnvironmentComponent to
	// the renderer via SetEnvironmentSettings. The environment is scene data now,
	// not an editor preference.
	void pushEnvironment(float dt);

	// Set by OnEvent when an OS-level close (X / Cmd+Q) is vetoed because the
	// scene has unsaved changes; the UI reads it to raise the save-prompt with a
	// quit intent, then clears it.
	bool m_exitRequested = false;

	// Undo/redo
	EditorUndo m_undo;

	bool  m_vsync     = true;

	// Asynchroner Content-Refresh-Timer
	float m_contentRefreshTimer = 0.0f;
	std::future<void> m_contentRefreshFuture;

	// Startup toolchain probe (cmake + real C++ compiler check, see HcCodegen).
	// Runs once on a detached-but-joined-at-shutdown worker; the UI polls
	// m_toolchainChecked and reads m_toolchainProbe once it flips true.
	std::thread              m_toolchainThread;
	std::atomic<bool>        m_toolchainChecked{false};
	HE::hccg::ToolchainProbe m_toolchainProbe;
	void startToolchainProbe(); // (re)launches m_toolchainThread

	// Source-control capability probe. Same lifecycle as the toolchain probe:
	// worker thread, atomic flag, joined at shutdown.
	std::thread        m_gitThread;
	std::atomic<bool>  m_gitChecked{false};
	HE::Sc::GitProbe   m_gitProbe;
	void startGitProbe();
	// Applying an identity runs git config off the frame thread — brief, but a
	// misbehaving credential helper or a locked config file must not freeze the
	// editor mid-frame.
	std::thread       m_gitIdentityThread;
	std::atomic<bool> m_gitIdentityApplying{false};
	void applyGitIdentity(std::string name, std::string email);
	// Installing git (see startGitInstall). Its own log and flags, not the
	// toolchain install's: both can run at once and must not share a log.
	std::thread       m_gitInstallThread;
	std::atomic<bool> m_gitInstallRunning{false};
	std::atomic<bool> m_gitInstallFinished{false};
	std::atomic<bool> m_gitInstallOk{false};
	std::atomic<bool> m_gitInstallIsLfs{false};   // what the run above is installing
	std::atomic<bool> m_gitInstallCancel{false};
	// Raised by any probe that found a runnable git (after Install Git, or a
	// Recheck after installing by hand) and consumed on the frame thread, the
	// only one that may re-open the project in m_git — which it does when the
	// last open had no git to ask (GitController::gitMissing).
	std::atomic<bool> m_gitReopenRepo{false};
	std::mutex        m_gitInstallLogMutex;
	std::string       m_gitInstallLog;
	void startGitInstall(bool lfs = false);

#ifdef HE_HAVE_LIBSSH2
	// EngineContent SFTP reachability probe. Same lifecycle as the other
	// startup probes above. Absent entirely when libssh2 could not be
	// resolved at configure time (see the libssh2 block in the root
	// CMakeLists) — every call site is guarded the same way.
	std::thread          m_sftpThread;
	std::atomic<bool>    m_sftpChecked{false};
	HE::Cs::SftpProbeResult m_sftpProbe;
	void startSftpProbe();
	// Re-fetch manifest.json + re-merge the Engine tree, without re-probing.
	// Reuses m_sftpThread (joined first), so only one of the two can be in
	// flight — which is what we want: both write the same manifest state.
	void refreshEngineContentManifest();
	// Set by startSftpProbe()'s worker once a fresh manifest is available;
	// consumed (exchanged back to false) once, on the main thread in OnRender,
	// which is the only thread allowed to mutate ContentManager — see
	// registerRemoteAsset()'s contract.
	std::atomic<bool> m_sftpManifestReady{false};
#endif

	// Collaboration reachability probe (router / port forwarding / IPv6). Same
	// lifecycle again, with one addition: it is the only probe that waits on the
	// NETWORK, so it carries a cancel flag the shutdown join raises first —
	// otherwise quitting during a router timeout would stall for seconds.
	std::thread        m_routerThread;
	std::atomic<bool>  m_routerChecked{false};
	std::atomic<bool>  m_routerCancel{false};
	HE::Net::RouterProbe m_routerProbe;
	void startRouterProbe();

	// "Can Claude reach this editor" — the one probe that is NOT started at
	// startup (see AppContext::claudeProbe for why) and the one that needs two
	// threads to agree on an answer.
	//
	// The worker runs `claude mcp get`, which is a real connection attempt; the
	// half that says the connection landed in THIS editor is McpBridge's
	// handshake counter, and that may only be read from the frame thread. So the
	// baseline is taken here before the worker starts, and the comparison is
	// made in the frame loop when the worker's flag flips — which is also the
	// moment m_claudeResult becomes safe to read.
	std::thread                          m_claudeThread;
	std::atomic<bool>                    m_claudeWorkerDone{false};
	HE::Ed::McpClaudeProbe::Probe        m_claudeResult;
	// Frame thread only: 0 never asked, 1 running, 2 answered.
	int                                  m_claudeState        = 0;
	std::uint64_t                        m_claudeAuthBaseline = 0;
	// Pumps counted after the worker returned, before the answer is read off.
	// See pollClaudeProbe: the handshake is over on the wire long before this
	// process has looked at the socket.
	int                                  m_claudeSettleFrames = 0;
	void startClaudeProbe();
	// Called every frame: picks the worker's answer up and finishes it with the
	// bridge-side cross-check. Cheap and does nothing while m_claudeState != 1.
	void pollClaudeProbe();

	// Auto-install worker (see startToolchainInstall / HcCodegen::installToolchain).
	// Streams installer output into m_installLog under m_installLogMutex; the UI polls.
	std::thread       m_installThread;
	std::atomic<bool> m_installRunning{false};
	std::atomic<bool> m_installFinished{false};
	std::atomic<int>  m_installExit{0};
	std::atomic<bool> m_installAttempted{false};
	std::mutex        m_installLogMutex;
	std::string       m_installLog;
	HE::hccg::ToolchainInstallControl m_installCtl;
	void startToolchainInstall(bool needCmake, bool needCompiler);

	// Hot-reload: disk-asset change detection
	float m_hotReloadTimer = 0.0f;

	static constexpr int k_fpsHistorySize = 128;
	float m_frametimeHistory[k_fpsHistorySize] = {};
	int   m_fpsHistoryOffset = 0;
	float m_fpsAccum         = 0.0f;
	int   m_fpsAccumCount    = 0;
	float m_smoothFps        = 0.0f;

	bool  m_isDraggingWindow = false;
	int   m_dragOffsetX      = 0;
	int   m_dragOffsetY      = 0;

	// ── Headless frame dump (HE_DUMP_PATH / HE_DUMP_QUIT) ──────────────────
	// Debug/validation hook: when HE_DUMP_PATH is set, render the scene to an
	// offscreen target and write it as a .bmp during OnInit, then (unless
	// HE_DUMP_QUIT=0) quit. Lets the renderer be validated without OS
	// screen-recording permission. No effect when the env var is unset.
	std::string   m_dumpPath;
	bool          m_dumpQuit = true;
	bool          m_dumpDone = false;
	void dumpFrameHeadless();
	// The HE_DUMP_* witness scenes dumpFrameHeadless builds before its capture.
	void buildDumpWitnessScenes(IRenderer* r, HE::UUID& matTestId, HE::UUID& layerMatId);
	// Live-frame witness (HE_DUMP_LIVE=<file.bmp> + HE_DUMP_LIVE_TRIGGER=<file>):
	// the running editor's viewport, captured whenever the trigger file appears,
	// so an outside driver can look at what the viewport draws AFTER its MCP
	// clients connected — the client cameras' gizmos through the real bridge.
	// Called once per frame at the bridge pump; no effect when either is unset.
	void captureLiveFrameIfAsked();

#ifdef HE_IMGUI_ENABLED
	ImFont* m_fontBody       = nullptr;
	ImFont* m_fontSubheading = nullptr;
	ImFont* m_fontHeading    = nullptr;
	ImFont* m_fontMono       = nullptr;  // monospace (ProggyClean) for the code editor

	void*    m_d3d12SrvHeap      = nullptr;
	void*    m_d3d12SrvAllocator = nullptr;
	// Viewport offscreen RT SRV slot in the ImGui heap (D3D12 only).
	uint64_t m_d3d12ViewportSrvCpuPtr   = 0;
	uint64_t m_d3d12ViewportSrvGpuPtr   = 0;
	bool     m_d3d12ViewportSrvAllocated = false;
	// Viewport ImGui descriptor set (Vulkan only); void* to avoid Vulkan headers here.
	void*    m_vkViewportDescSet         = nullptr;
	// Old viewport descriptor sets, freed only once the frames that drew them
	// have finished on the GPU (Thema 124, see DeferredHandleRetireList.h).
	DeferredHandleRetireList<void*> m_vkRetiredViewportSets;

	ImTextureID m_logoTexture = 0;
	int         m_logoW       = 0;
	int         m_logoH       = 0;

	// Content browser icons
	ImTextureID m_iconFolder   = 0;
	ImTextureID m_iconMaterial = 0;
	ImTextureID m_iconModel2d  = 0;
	ImTextureID m_iconModel3d  = 0;
	ImTextureID m_iconScript   = 0;
	ImTextureID m_iconSound    = 0;
	ImTextureID m_iconTexture  = 0;
	ImTextureID m_iconScene    = 0;
	// One per remaining HE::AssetType, so no engine asset falls back to a blank
	// tile (see AppContext::CbIcons).
	ImTextureID m_iconMaterialFunction    = 0;
	ImTextureID m_iconShader              = 0;
	ImTextureID m_iconPrefab              = 0;
	ImTextureID m_iconAnimationClip       = 0;
	ImTextureID m_iconPropertyAnimClip    = 0;
	ImTextureID m_iconWidget              = 0;
	ImTextureID m_iconHorizonCodeClass    = 0;
	ImTextureID m_iconInputAction         = 0;
	ImTextureID m_iconInputMappingContext = 0;
	ImTextureID m_iconParticleSystem      = 0;
	ImTextureID m_iconAnimatorStateMachine= 0;
	ImTextureID m_iconFont                = 0;

	// Toolbar icons
	ImTextureID m_iconPlay     = 0;
	ImTextureID m_iconStop     = 0;
	ImTextureID m_iconUndo     = 0;
	ImTextureID m_iconRedo     = 0;

	// Project Hub transient state
	int         m_hubSelectedPreset  = 0;
	int         m_hubSelectedLang    = 0;  // index into the wizard's ProjectScriptLanguage order
	bool        m_hubAdvancedShaderFx = true; // see EditorContext::hubAdvancedShaderFx
	char        m_hubProjectName[256]= {};
	char        m_hubProjectDir[512] = {};
	std::string m_hubCreateError;
	std::string m_hubOpenError;
	int         m_hubRemoveIndex     = -1;
	bool        m_hubRemoveRequested = false;
	std::string m_pendingDirResult;
	bool        m_pendingDirReady    = false;
	std::string m_pendingFileResult;
	bool        m_pendingFileReady   = false;

	SDLDialogBridge m_sdlDialogBridge;

	std::vector<AppContext::EditorTab> m_tabs;
	int                                m_activeTab = 0;
#endif

	// Reference retargeting for a rename that arrived from the session, kept off
	// the frame. Futures rather than raw threads on purpose: a std::async future
	// BLOCKS in its destructor until the work finishes, so quitting cannot leave
	// a half-rewritten content tree behind, and nothing has to remember to join
	// them. Pruned each frame so the vector does not grow with the session.
	std::vector<std::future<void>> m_retargetJobs;
	// Serialised, not parallel: the walk is a read-modify-write over every
	// referencing file, so two of them racing lose one rename's rewrites and
	// leave those references broken. One worker drains this queue.
	struct RetargetJob { std::string oldRel, newRel; bool folder = false; };
	std::vector<RetargetJob> m_retargetQueue;
	std::mutex               m_retargetMutex;
	bool                     m_retargetRunning = false;
	// THE one place an on-disk retarget may be started from. It began as the
	// collaboration path's private queue, and stayed private while the Content
	// Browser did its own retarget inline on the frame thread — which is a data
	// race, not just a stall: the walk reads each referencing file whole and
	// writes it back, so a local drag-move and an approved remote rename
	// rewriting the same file at the same time lose one of the two rewrites
	// entirely. One queue is what makes "one at a time" true for everybody.
	//
	// The in-memory half is NOT here: it mutates ContentManager's unguarded maps
	// and stays on the main thread, before the call.
	void enqueueRetargetOnDisk(const std::string& oldRel, const std::string& newRel,
	                           bool folder);

	AppContext makeContext();
};

