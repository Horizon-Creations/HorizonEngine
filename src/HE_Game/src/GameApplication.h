#pragma once
#include <Application/Application.h>
#include <Platform/BuildProfile.h>     // HE_FEATURE_DEV_HOTKEYS: V/F10 exist only in dev
#if HE_FEATURE_DEV_HOTKEYS
#include <Diagnostics/DevStatsTile.h>
#endif
#include <Hpak/ProjectConfig.h>
#include <Hpak/GameBuildConfig.h>      // HE::ProjectConfigSource
#include <Project/ProjectSettings.h>   // Config/ProjectSettings.json, shipped beside project.hcfg
#include <Scripting/ScriptEngine.h>
#include <memory>
#include <unordered_map>
#include <cstdint>
#include <vector>
#include <JobSystem/JobSystem.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/UIInputSystem.h>
#include <HorizonScene/GameInstanceHost.h>
#include <HorizonScene/PlayerHost.h>
#include <HorizonScene/EntityHost.h>
#include <HorizonScene/AnimatorHost.h>
#include <HorizonScene/AnimationNotify.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/CellRuntime.h>
#include <HorizonScene/LandscapeRuntime.h>
#include <HorizonScene/LandscapeHlodProxies.h>
#include <HorizonScene/LandscapeWorldProxies.h>
#include <HorizonScene/LandscapeStamps.h>
#include <HorizonScene/CellScripts.h>
#include <HorizonScene/FixedStep.h>
#include <HorizonScene/FixedTick.h>
#include <HorizonScene/AudioEngine.h>
#include <future>
#include <HorizonScene/WeatherAudio.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/AntiCheat/AntiCheatHost.h>   // OnCheatDetected + frame-end responses
#include <HorizonScene/Net/NetGameSession.h>        // the multiplayer session (plan §5.7)
#include <UIWidget/UIWindowFrame.h>   // the borderless window's own frame (F3)

class ScriptContext;

// Game-specific Application: handles the packaged-shipping bootstrap
// (project.hcfg, encrypted hpak, key derivation, GameLogic.dll loading).
namespace HE::landscape { class RvtLandscape; }
class GameApplication : public HE::Application, private HE::ICellHost
{
public:
    // Both defined in the .cpp, where HorizonWorld + ScriptContext are complete
    // (the unique_ptr members need the full types for construction/destruction).
    explicit GameApplication(std::string startupPath);
    ~GameApplication() override;

protected:
    HE::ApplicationConfig GetConfig() const override;
    void            OnInit()               override;
    bool            OnEvent(const SDL_Event& event) override;
    void            OnRender(float dt)     override;
    // Event-driven mode (application builds): "did anything change what is on
    // screen since the last frame we showed?" A game never gets here — it is not
    // event-driven — so this answers for the app case only, and it answers with
    // the widget layer, which is where an app's picture lives.
    bool            WantsPresent()         override;
    bool            StillComing()          override;
    void            OnShutdown()           override;
    void            OnSuspend(bool suspended) override;
    // A second window is going (A5, docs/he-apps-plan.md §13.3): its widgets go
    // with it and the graph is told, while the window still exists.
    void            OnWindowClosing(HE::WindowHandle handle) override;

    std::unique_ptr<IRenderer> CreateRenderer()      override;

private:
    // Read the graphics + window settings the export shipped next to the game
    // data and lay them over whatever GlobalState resolved, then settle the
    // startup window and backend from them. Called from the constructor: Run()
    // asks for GetConfig() before OnInit, so this is the last moment at which
    // the window and the RHI can still be chosen.
    void applyShippedConfig();

    // Grab/release the mouse for FPS-style look: relative mode + hidden cursor.
    // The packaged game starts captured; Esc toggles it so the cursor is
    // reachable (e.g. to quit) without trapping the player.
    void setMouseCaptured(bool captured);

    // Whatever camera the scene asks for, while the mouse is captured: a
    // CameraRigComponent camera (first/third person, following a target) when
    // there is one, otherwise the built-in free flight — mouse look + WASD/QE
    // (Shift = sprint) — so a shipped game is navigable out of the box. A no-op
    // if the scene has no camera; game logic can ignore it by not marking a
    // camera isMain / releasing the mouse.
    void updateCameraController(float dt);

    // The scene entity of the character a Player actually possesses,
    // so a rig with no explicit target follows the player. entt::null when there
    // is none (no controller, nothing possessed, or a pawn without an entity).
    Entity possessedCharacterEntity() const;

    // Build the physics world for the CURRENT scene. Called BEFORE startScripts,
    // which hands the world to the script context; run again after every scene
    // switch, since the bodies belong to the world that is going away.
    void startPhysics();

    // Start every enabled ScriptComponent in the startup scene (Lua/Python), and
    // tick their onUpdate each frame — the packaged game's ECS gameplay-script
    // driver, mirroring the editor's play mode. Native C++ GameLogic (above) is
    // independent; a game may use either or both.
    void startScripts();
    void updateScripts(float dt);

    // In-game UI pointer input: hit-test the (uncaptured) mouse against UI
    // elements, drive button states and dispatch onClick/onHover* to scripts.
    void updateUIInput();

    // What SDL's hit test asks, for a window without a system title bar
    // (docs/he-apps-plan.md F3). The point arrives in WINDOW POINTS; everything
    // the widget tree knows is in drawable pixels, and converting between the
    // two is this function's only job besides asking. Returns Normal — "this is
    // ordinary content" — whenever there is no window or no custom frame.
    HE::UIWindowHit frameHitAt(int pointX, int pointY);

    // ── A menu bar's shortcut, out of one key press (plan B10) ───────────────
    // Turns an SDL key event into the name + modifiers the widget layer matches
    // chords against, and fires the entry that owns it. True = the key belonged
    // to a menu and nothing else may see it.
    //
    // Called from TWO places in OnEvent — once inside the text-editing block and
    // once outside it — so it is a function rather than a paragraph copied
    // twice: the two call sites differ only in whether a bare key may fire, and
    // that difference belongs at the call site where it is decided.
    bool menuShortcutFromKey(const SDL_KeyboardEvent& key);

    // Ensure a camera the free-fly controller can drive. A scene authored without
    // one otherwise renders through the extractor's fixed fallback camera, which
    // can't move — so the game would look frozen. Only added when the scene has no
    // camera at all; an authored camera is never overridden. Returns true if one
    // was added (the startup path logs that, a scene switch does not).
    static bool ensureDefaultCamera(HorizonWorld& world);

    // Reference-graph streaming seed: kick off async loads for the assets this scene
    // actually references. Their baked transitive dependencies (materials → textures)
    // follow automatically via the frontier in pollAsyncResults, so the loader pulls
    // only the closure the scene needs — unused pak assets are never loaded. The
    // async UUID loader resolves from mounted paks first and falls back to the disk
    // registry, so this also works for a WIP build running on loose content.
    // Returns the number of seeded asset roots (for the log lines).
    //
    // `token` is who the loads belong to (a scene, a preloaded level, a zone):
    // cancelling it drops every load of theirs that has not started yet and that
    // nobody else asked for. `onlyEntities` limits the seed to those entities —
    // a zone streams what IT brought in, not the whole merged world again.
    size_t streamSceneAssets(HorizonWorld& world, const HE::CancelToken& token,
                             const std::vector<uint32_t>* onlyEntities = nullptr);
    // Takes over what the workers have read until nothing is left, at most this many seconds.
    // Behind the splash only: nothing else happens meanwhile.
    void awaitStreaming(double patience);
    bool m_firstUpdateDone = false;   // the scripts' first update of this run, see OnRender

    ProjectConfig                 m_config;
    // Where m_config came from: compiled in (HEGameBuildConfig.h) or project.hcfg.
    // The pak key's precedence depends on it (HE::selectPakKey).
    HE::ProjectConfigSource       m_configSource = HE::ProjectConfigSource::None;
    // The project's settings file, read from <exeDir>/Config/ProjectSettings.json
    // — the exporter copies it there VERBATIM (ProjectSettings.h explains why
    // it is not folded into project.hcfg). Missing = default-constructed =
    // the behaviour every build had before the file existed. Read ONCE, in the
    // constructor next to the hcfg peek (applyShippedConfig): the window title
    // comes out of it, and GetConfig() is asked for that before OnInit runs.
    // The renderer is pushed its `shadows` every frame like the other settings;
    // `physics` is applied when the simulation is built (startPhysics).
    HE::ProjectSettings           m_projectSettings;
    // App-wide HorizonCode host: owns the runtime the world runs on and the
    // GameInstance (OnInit fires before the scene loads; OnShutdown at exit).
    GameInstanceHost m_gameInstance;
    // Player controller/character HorizonCode instances + their input pump.
    // Runs on m_gameInstance's runtime; begun after the startup scene loads,
    // ended in OnShutdown before the GameInstance fires OnShutdown.
    PlayerHost m_playerHost;
    // HorizonCode classes attached to scene entities (ScriptComponent pointing
    // at a class asset). Same runtime and same lifetime as m_playerHost.
    EntityHost m_entityHost;
    // The state machines' sync graphs. Not ticked from here — it is handed to
    // the animation phase, which fires each graph right before the transitions
    // it feeds (see AnimationStateMachineSystem::update).
    AnimatorHost m_animatorHost;
    // This frame's animation notifies. A member and not a local so its storage
    // survives the frame it was emptied in — one allocation for the session
    // instead of one per frame for something that is refilled every frame.
    HE::NotifyQueue m_animNotifies;
    // Physics. The shipping runtime used to have none at all, which made every
    // physics.* call a silent no-op and left the collision/overlap events dead
    // in an exported game while they worked in PIE. Rebuilt on every scene
    // switch, because the bodies belong to the world that is going away.
    std::unique_ptr<PhysicsWorld> m_physicsWorld;
    // The Runtime Virtual Texture driver of the landscape (Thema 333 step 4). Made while the project setting (or HE_RVT=1) asks for it.
    std::shared_ptr<HE::landscape::RvtLandscape> m_rvtLandscape;
    float m_physicsAccum = 0.0f;
    float m_fixedTickAccum = 0.0f;   // HE::runFixedTicks, reset with m_physicsAccum
    // App-level UI: the GameInstance's widgets live here (not in any world), so a
    // HUD created in OnInit exists before the first scene and survives scene
    // switches. Each world borrows it via setWidgetManager. Declared after
    // m_gameInstance so it is destroyed BEFORE the runtime it references.
    WidgetManager m_widgets;

#if HE_FEATURE_DEV_HOTKEYS
    // F10: the stats card with the extended GPU numbers (Diagnostics/DevStatsTile.h).
    // Only answers while m_devHotkeys is set - a development build, or an export
    // profile that asked for it - and it sits after m_widgets so it is destroyed
    // before it. Costs nothing while hidden. A release build has neither.
    HE::DevStatsTile m_devStats;
    bool             m_devStatsEnvChecked = false;   // HE_GAME_STATS read once, on the first frame
    bool             m_devHotkeys = false;   // V and F10; set in OnInit
#endif

    // The anti-cheat's event/response side (docs/anti-cheat-plan.md §5): the
    // `anticheat` rows of every frontend go through it, its pump() fires
    // OnCheatDetected at the frame's start and its flush() executes the
    // responses at the frame's END — the kick window (§5.3). It outlives every
    // scene switch; a session attaches its service and replication to it
    // (attach) and detaches at its end. Until a session does, it is anti-cheat
    // OFF: readers neutral, check passes, nothing else happens. The packaged
    // game has no gameplay session of its own yet (plan §6.2.1) — this is the
    // door it goes through once one exists.
    HE::AntiCheat::AntiCheatHost m_antiCheat;
    // The multiplayer session (docs/gameplay-replication-plan.md §5.7). Built
    // here and INERT until net.host / net.join opens one, which is why it is a
    // member and not a pointer: Ctx::net has to be the same object for the whole
    // life of the process, or a menu script would hold a handle to nothing.
    //
    // "Inert" is load-bearing for the net rows: a non-null Ctx::net does NOT
    // mean "in a session", so every row asks isActive() and a single-player game
    // gets the neutral answers (EngineApi.h, namespace net).
    NetGameSession m_netSession;
    std::unique_ptr<HorizonWorld> m_world; // startup scene, ticked + rendered each frame
    bool m_mouseCaptured = false;          // set true in OnInit once the window exists
    // Last frame's UI-navigation buttons (bits: up/down/left/right/activate).
    // The input layer reports held state, and a held Down must step one entry
    // rather than run through the whole menu — so the edges are kept here.
    uint8_t m_uiNavPrev = 0;
    // Gamepad East ("Back"): its own edge, because it means "close the top
    // layer" and a held button must not close a whole stack of dialogs.
    bool m_uiBackPrev = false;
    // Tab: its own edge for the same reason, and outside the block above
    // because Tab has to work WHILE typing — leaving a field is what it is for.
    bool m_uiTabPrev = false;
    // True while the pointer sits on an interactive UI element (the return value
    // of WidgetManager::processPointer, kept from the last updateUIInput). The
    // mouse BUTTONS are masked out of everything gameplay reads while it holds,
    // so a click on a menu button is not also a shot — the mirror image of the
    // keyboard swallow in OnEvent while a text field has focus.
    bool m_uiWantsPointer = false;
    // The game runs under its loading picture (Application::loadingScreenUp), and
    // what is pressed there is meant for nobody. Stays on after the picture is gone
    // until the mouse buttons are up, so a click at the picture does not end as the
    // game's first shot.
    bool m_inputCovered = false;
    // SDL's click count from the last left press this frame (2 = double,
    // 3 = triple). Latched in OnEvent, consumed by updateUIInput, which is where
    // the pointer arithmetic lives. Zero means "no multi-click this frame".
    int  m_uiClickCount = 0;
    // Files being dragged in from the desktop. SDL hands them over one at a time
    // while the drag is still in the air and only then says it is over, so they
    // are collected here and delivered at the end: dropping three files onto a
    // window is one gesture. Cleared at the start of every drag, so a drag that
    // leaves the window again cannot leave its files behind for the next one.
    std::vector<std::string> m_dropPaths;
    // Where the drag was last seen, in drawable pixels — the position comes with
    // the movement, not with the drop that ends it.
    float m_dropX = 0.0f, m_dropY = 0.0f;
    // "Open with" (plan A7): the documents this process was STARTED with, held
    // until the first frame. They arrive before the GameInstance exists, and a
    // file handed to nobody is a file lost — so they wait one frame and then go
    // through the same door a drop does.
    bool m_launchFilesPending = true;

    // ── The tray (plan A7) ───────────────────────────────────────────────────
    // SDL owns the icon and the menu; what is kept here is what SDL cannot hold
    // for us. The ids are stored because a tray entry's callback gets a `void*`
    // and a std::string in a vector that reallocates would hand it a dangling
    // one — so they live in a deque-like list that never moves its elements.
    // The tray itself lives in GameApplication.cpp beside g_host, for the reason
    // that struct exists: there is one application per process, and SDL's tray
    // callback gets a bare void* that has to point at something whose address
    // never moves.
    // Startup window + backend, settled once by applyShippedConfig. The values
    // here are the ones a game shipped with before the config could carry them,
    // so an export without those keys behaves exactly as it always did.
    uint32_t            m_windowWidth  = 1280;
    uint32_t            m_windowHeight = 720;
    HE::WindowMode      m_windowMode   = HE::WindowMode::Fullscreen;
    // What the window really opens in: the player's saved mode and resolution over
    // the configured one, so nothing has to change at the end of OnInit, when the
    // loading picture is up and the renderer's targets are built.
    HE::WindowMode      m_startWindowMode = HE::WindowMode::Fullscreen;
    std::optional<HE::impl::settings::DisplayMode> m_startResolution;
    HE::RendererBackend m_backend      = HE::RendererBackend::OpenGL;
    bool m_vsyncOn       = true;           // mirrors GetConfig().windowprops.vsync; V toggles it
    // The window mode and exclusive resolution the player's settings last put the
    // window in (Engine::Settings::Display). Starts as m_startWindowMode;
    // m_windowMode stays the CONFIGURED one (what reset() goes back to).
    HE::WindowMode m_playerWindowMode = HE::WindowMode::Fullscreen;
    std::optional<HE::impl::settings::DisplayMode> m_playerResolution;
    void installPlayerSettings();
    std::string defaultLanguage() const;   // what a player who never chose starts in; "" = their system's
    // Mirror of ProjectConfig::appMode, latched by applyShippedConfig before the
    // window exists (docs/he-apps-plan.md A1). True = this build is an
    // application: no scene, no physics, no gameplay hosts, no camera control,
    // no ECS systems tick. The world object itself still exists — it is what
    // routes the widget API — it is simply empty.
    bool m_appMode       = false;

    // ── The frame of a borderless window (docs/he-apps-plan.md F3) ───────────
    // True once the hit test is installed: this build is an application, it
    // asked for a window without a system title bar, and the widget tree is now
    // what answers "where can this window be picked up, where are its edges".
    bool m_customFrame   = false;
    // The manual edge resize, for the one platform that needs it. SDL's Cocoa
    // backend reads only SDL_HITTEST_DRAGGABLE and ignores every RESIZE_*
    // result; Windows, X11 and Wayland resize the window themselves AND swallow
    // the press while doing it, which is why this needs no platform switch —
    // there, the button-down that would start it never arrives.
    HE::UIWindowResizer m_frameResize;

    // config.json "PauseOnFocusLoss". Only the packaged game reads it — the
    // editor window loses focus constantly, and a PIE session that froze every
    // time you clicked the Details panel would be unusable.
    bool m_pauseOnFocusLoss = true;
    bool m_focusLost        = false;   // since the last SDL focus event

    std::unique_ptr<ScriptContext> m_scriptContext; // ECS Lua/Python scripts (null until OnInit)
    std::unordered_map<uint32_t, ScriptEngine::InstanceId> m_scriptInstances; // entity → instance
    UIInputSystem::InputState m_uiInput;   // frame-to-frame UI pointer tracking
    AudioEngine m_audioEngine;             // game-runtime audio (playOnStart + audio.* API)
    // Opening the output device (ma_engine_init) takes 50-90 ms warm and over a second cold, and
    // nothing needs it until OnInit hands out the first sounds. It starts in the constructor, in
    // parallel with SDL, the window and the renderer, and OnInit collects the result. Declared
    // AFTER the engine: members die in reverse, so the thread is done before the engine goes.
    std::future<bool> m_audioInit;
    WeatherAudio::State m_weatherAudio;    // rain/wind/snow/storm beds + thunder, driven by the weather

    // ── Scene transitions (HE::impl::scene requests, executed at frame start) ──
    void executeSceneRequests();
    bool performSceneSwitch(const std::string& scenePath);

    // ── The multiplayer session's two hooks into this application ────────────
    // What a client does when the host says an object exists: make one, and —
    // only if it is OURS — let the PlayerHost hear its input. A character that
    // belongs to another player must not be registered, or one key press would
    // drive two characters (plan §5.4 point 4). entt::null = refused.
    Entity spawnReplicatedObject(const std::string& classPath, const glm::vec3& position,
                                 const glm::vec3& rotationEuler,
                                 HE::Net::Game::PlayerId owner);
    // What a client does when the host says an entity is ours: give it to the
    // local player controller, so camera, input forwarding and player.character()
    // say what the host says (plan §5.4 point 3).
    void possessLocally(Entity character);
    // Drain NetGameSession's event queue into every script frontend. At the
    // frame's END and never from a message handler — see NetEvents.h.
    void dispatchNetEvents();
    // --host[=port] / --join=<host:port> --code=<joinCode>, read once after the
    // project settings are up (plan §5.7). They call the same rows a menu does.
    void applyNetLaunchArguments();
    // Swap the running world for an already-loaded one (shared by switch + activate).
    // `streamToken` becomes the scene's streaming token; the old one is cancelled.
    void swapToWorld(std::unique_ptr<HorizonWorld> newWorld, const std::string& label,
                     HE::CancelToken streamToken);
    // Resolve a project-relative .hescene: packed pak entry (path-derived UUID)
    // → loose JSON in the project → loose JSON next to the executable.
    bool loadSceneInto(HorizonWorld& world, const std::string& scenePath,
                       bool additive, std::vector<entt::entity>* outCreated);
    int  startScriptsFor(const std::vector<entt::entity>& entities); // additive zones
    // Level preload (scene.load with hidden=true): built here, swapped in on
    // scene.activate(). Zone bookkeeping lives centrally in HE::impl::scene.
    std::unique_ptr<HorizonWorld> m_pendingWorld;
    std::string                   m_pendingScenePath;

    // HE_GAME_CAMSWEEP witness pan: the camera it sweeps and that camera's base yaw. Cleared wherever m_world is
    // replaced, so a new world never inherits the old base (a reused address or entity id cannot hide the switch).
    struct CamSweep { entt::entity cam = entt::null; float baseYaw = 0.0f; double t = 0.0; } m_camSweep;

    // Streaming ownership (Thema 153, step 2). Each owner cancels its token when
    // it goes away, so loads queued for something that no longer exists are
    // dropped instead of keeping workers busy: the running scene's on a scene
    // switch, a preloaded level's when another replaces it, a zone's on unload.
    // A preloaded level's token moves to the scene on activate — it is the same
    // world, still wanting the same assets.
    HE::CancelToken                     m_sceneStreamToken;
    HE::CancelToken                     m_pendingStreamToken;
    std::unordered_map<int, HE::CancelToken> m_zoneStreamTokens;
    void cancelZoneStreaming();

    // ── Cell streaming (Thema 153, 164) ──────────────────────────────────────
    // A scene split into cells loads them around the camera. HE::CellRuntime does
    // the streaming, shared with the editor's Play; the game is its ICellHost: where
    // a cell's file comes from (a mounted pak, else the loose file), its physics
    // world, its asset loads. Reset when the world is swapped out.
    void updateCellStreaming(float dt);
    std::function<bool(std::vector<uint8_t>&)> openCellFile(const std::string& path) override;
    PhysicsWorld* cellPhysics() override { return m_physicsWorld.get(); }
    void streamCellAssets(HorizonWorld& world, const HE::CancelToken& token,
                          const std::vector<uint32_t>& entities) override;
    // The game's own Ctx (apiCtx), so a cell's Save Game variables go through the
    // script runtime the entities run in (CellState).
    void cellApiCtx(HE::impl::Ctx& ctx) override;
    // A cell's scripts start when it is built and stop before it goes, through the
    // helper the editor's Play calls too (HE::startCellScripts / stopCellScripts).
    void cellLoaded(HorizonWorld& world, entt::entity root, const std::vector<entt::entity>& created) override;
    void cellUnloading(HorizonWorld& world, entt::entity root) override;
    // Hosting a session, every player's character is an anchor, not only the one
    // the camera follows (HE::sessionPlayers; a client gets none).
    void cellPlayers(HorizonWorld& world, std::vector<HE::CellPlayer>& out) override
    {
        HE::sessionPlayers(&m_netSession, world, out);
    }
    HE::CellScriptHosts cellScriptHosts();
    HE::CellRuntime m_cellRuntime{ *this };

    // ── World-scale landscape (Thema 326) ───────────────────────────────────
    // The scene's LandscapeWorldComponent streams tiles around the camera (HE::LandscapeRuntime); the renderer draws what it hands over
    // (IRenderer::SetLandscapeProvider, bound once, at the first update after the renderer exists).
    void updateLandscape(float dt);
    HE::LandscapeRuntime m_landscape;
    PhysicsWorld* m_landscapePhysics = nullptr;   // the physics world the landscape gives its ground to (detached BEFORE that world is destroyed)
    std::string m_landscapeContentRoot;   // ContentManager::contentRoot() last given to m_landscape.setProjectRoot(), to skip repeating it
    bool m_landscapeNavigation = false;
    HE::LandscapeHlodProxies m_hlodProxies;         // the baked stand-ins of entity cells that are not built (the pack's HLOD table)
    HE::LandscapeStampSync    m_landscapeStamps;    // LandscapeStampComponent entities -> the runtime's overlay
    HE::LandscapeWorldProxies m_landscapeProxies;   // its foliage and water as entities the renderers draw already
    bool m_landscapeBound = false;
};

