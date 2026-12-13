#pragma once

// ─── The editor's own settings, on their own ─────────────────────────────────
// EditorConfig and the mode enum it carries used to live in EditorApplication.h,
// between the SDL dialog bridge and the AppContext. They are moved out here for
// one reason: EditorApplication.h pulls in ImGui, SDL, the renderer factory, the
// physics world and two dozen other headers, and that put the editor's settings
// out of reach of anything that is not the editor — including the test binary,
// which is where "does settings_set actually land in the field it names" is a
// question that can be asked at all (EditorSettingsCatalog.h).
//
// Nothing else changed: EditorApplication.h includes this file at the spot the
// struct used to occupy, so every translation unit that saw these two names
// before still sees them.

#include <string>

enum class EditorMode
{
	View,
	Landscape,
	Spline,    // draw and edit lines and outlines (SplineComponent) in the Scene viewport
};

struct EditorConfig
{
	bool KeepCPUAssets = false;
	bool KeepCPUAssetsInfoAcknowledged = false;
	int  ContentBrowserRefreshRate = 60;

	// Importing a static mesh also writes its Auto-LOD chain (inside the mesh's file;
	// Importer::setAutoLodOnImport, AutoLod.h). Off: it makes every import slower.
	bool AutoLodOnImport = false;

	// The baked far landscape (the pictures a landscape's distant chunks draw with,
	// LandscapeFarBake.h) in the editor: 0 Off (only the export bakes), 1 Manual (the
	// Bake button in Landscape ▸ Setup), 2 Automatic (after a landscape was left
	// alone for a few seconds).
	int LandscapeFarBake = 1;

	// Content browser tree-panel width (-1 = auto on first frame)
	float CbTreeWidth = -1.0f;

	// Collaboration: announce a hosted session on the local network, and listen
	// for other people's. On by default — it is the only route that works when
	// the router will not forward a port, and it carries no secret (the join
	// code is never announced). Off is for networks you would rather not be
	// visible on at all.
	bool CollabLanDiscovery = true;

	// Collaboration: also send the BIG assets — meshes, textures, audio, fonts —
	// over the session instead of leaving them to source control. Off by default,
	// and deliberately so: those are the files that are measured in hundreds of
	// megabytes, and somebody on a metered or slow connection has to be able to
	// say no.
	//
	// It is the HOST's decision for the session, because it is the host that
	// decides what the session carries; a guest whose own setting disagrees is
	// refused at the join and asked first (see JoinRejectReason). It cannot be
	// changed while a session is running — half a session with one rule and half
	// with another is a set of peers that quietly hold different files.
	bool CollabSyncLargeAssets = false;

	// The biggest single asset this editor will send or accept over a session,
	// in megabytes. It was a hard 64 shared with the session snapshot, which is
	// the wrong number to be fixed: with large-asset sync on, a 90 MB cooked
	// mesh is an ordinary file and simply never arrived — refused, not
	// truncated, and only a log line said so.
	//
	// Raising it is not free, which is why the setting explains itself rather
	// than just offering a number: a transfer is held WHOLE in memory on both
	// ends and queued a second time on the sender, and while it is going out it
	// is ahead of everything else the session wants to say. The cap is also the
	// only thing bounding what one peer can make another allocate.
	int CollabMaxAssetMB = 64;

	// A relay server for collaboration sessions, "host:port" (port optional,
	// default 7777). Empty — the default — means peer-to-peer, exactly as it
	// was before the relay existed. With an address, hosting and joining make
	// only OUTGOING connections to that server, which pairs host and guests by
	// session id and forwards their (still end-to-end encrypted) bytes. For
	// when the host cannot open a port. docs/relay-server-protocol.md.
	//
	// Since topic 197 this is the TEAM server's address too (Preferences ▸
	// Team): the team server is the relay, so one field. Kept under its old
	// name and config key so an address entered as a relay carries over.
	std::string CollabRelayAddress;
	// The team and member last signed in with (Preferences ▸ Team). Never the
	// password: that stays in memory (TeamController). What survives a restart
	// is a session token from the team server, in team-session.txt beside
	// config.json and not in here (TeamController::setTokenFile, topic 201).
	std::string TeamName;
	std::string TeamMember;

	// The MCP bridge: let an external client (a Claude instance, through the
	// stdio shim) drive this editor — read what is open, and from a later step
	// on place and move objects in the scene.
	//
	// OFF by default, and this default is the security model's first line. When
	// it is on, a listener on 127.0.0.1 accepts anything that can read the
	// endpoint file's token, and that file is readable by this user's processes.
	// That is a decision a human makes for a session, not one they inherit from
	// an installer. HE_MCP=1 turns it on for a headless run without touching the
	// stored config; HE_MCP_PORT pins the port.
	bool McpServerEnabled = false;
	// 0 = let the OS pick. The port is published in the endpoint file, so nobody
	// has to know it in advance; pinning one is for a client that cannot read
	// the file.
	int  McpPort = 0;

	// Solo autosave: a periodic snapshot of the open scene into the project's
	// Saved/Autosave folder (SceneAutosave.h). NOT a save of the scene file —
	// the user's file is only ever written when they say so — but the copy a
	// crash leaves behind for the next start. On by default, because the case
	// it exists for is the one nobody plans for. The interval has a floor of
	// 10 s in the autosave itself: below that the serialisation IS the hitch.
	bool AutosaveEnabled     = true;
	int  AutosaveIntervalSec = 60;

	// Reward feedback (topic 75, Preferences ▸ Feedback) — see EditorRewards.h
	// for what they switch and why the counters are NOT fields here.
	// The master gates the rest; the rest never gate each other (topic 95).
	bool  RewardsEnabled       = true;   // master: off = nothing shown, played or counted
	bool  RewardsVisual        = true;   // the footer's "Saved"/"Build succeeded" line
	bool  RewardsCheckMark     = true;   // V1: its drawn check (under Visual)
	bool  RewardsLightEdge     = true;   // V2b: its pulse along the footer's top (under Visual)
	bool  RewardsMomentCompile  = true;  // moment 4 "Compiles clean" — the moment only;
	bool  RewardsMomentCommit   = true;  // moment 5 "Committed"        counting goes on
	bool  RewardsMomentTutorial = true;  // moment 6 "Tutorial complete" (topic 140)
	bool  RewardsTabCheck      = true;   // V4: a saved tab's " *" becomes a check
	bool  RewardsImportHighlight = true; // V5: just-imported tiles get a fading frame
	int   RewardsReducedMotion = 0;      // 0 = follow the system, 1 = off (full motion)
	bool  RewardsSound         = false;  // the tones at all
	float RewardsVolume        = 0.5f;   // 0..1, applied squared
	bool  RewardsSoundSave        = true;   // each tone's own switch, under
	bool  RewardsSoundBuild       = true;   // RewardsSound (the one that starts
	bool  RewardsSoundBuildFailed = true;   // off); the two build tones only
	bool  RewardsSoundImport      = true;   // play with the editor unfocused
	bool  RewardsSoundCompile       = true; // topic 140: compiled clean,
	bool  RewardsSoundCompileFailed = true; // compile failed, committed (only
	bool  RewardsSoundCommit        = true; // unfocused), tour finished, a new
	bool  RewardsSoundTutorial      = true; // problem (only unfocused) — all
	bool  RewardsSoundProblem       = true; // under RewardsSound
	bool  RewardsSoundDragDrop      = true; // HC graph drag and drop cues (EditorDragCues.h)
	bool  RewardsProblemPulse  = true;   // V8/V9: the bell rings out, a failed node pulses
	// Toasts (bottom-right) and critical dialogs for notifications. Off: everything
	// goes to the notification centre (the footer bell) only. See NotificationStore.h.
	bool  NotificationPopups   = true;
	bool  RewardsShowProgress  = true;   // "3 builds today · 5 days in a row" beside "Ready"
	bool  RewardsCounterTick   = true;   // V3: a number that rose lights up (under Progress)
	bool  RewardsStreakTooltip = true;   // hovering the counters: the last 7 days (under Progress)
	// The editor's own UI-sound engine, NOT under the master: mutes whatever
	// it plays (today: the feedback tones) and leaves every switch above as it
	// was. Clip auditions go through the project's engine and are not muted.
	bool  EditorSoundsMuted    = false;

	// Preferences (Edit > Preferences)
	float UiFontScale       = 1.0f;   // global editor font scale (style.FontScaleMain)
	float EditorCameraSpeed = 6.0f;   // editor fly-camera speed, world units/second
	float MaxFps            = 0.0f;   // VSync-off frame cap (0 = unlimited); paces mouse-look
	// Pointer-device grammar for the preview panes (see EditorInput.h):
	// 0 = Auto (detect trackpad), 1 = Mouse, 2 = Trackpad.
	int   PointerInput      = 0;
	// Gamepad deadzones, mirrored into Input each frame (Input owns the live
	// values; these are just what survives a restart). Sticks radial, trigger
	// scalar — see Input.h for why the shapes differ.
	float GamepadStickDeadzone   = 0.15f;
	float GamepadTriggerDeadzone = 0.05f;

	// Post-process: bloom (pushed to the renderer each frame via SetBloomSettings)
	bool  BloomEnabled   = true;
	float BloomThreshold = 1.0f;
	float BloomIntensity = 0.6f;

	// Post-process: SSAO (pushed to the renderer each frame via SetSSAOSettings)
	bool  SSAOEnabled   = true;
	float SSAORadius    = 0.5f;   // hemisphere sampling radius, view-space units
	float SSAOIntensity = 1.0f;   // 0 = off … 1 = full ambient occlusion
	int   SSAOMethod    = 0;      // AO method: 0 = SSAO, 1 = HBAO, 2 = GTAO (planned)

	// Post-process: depth of field (pushed each frame via SetDepthOfFieldSettings).
	// OpenGL + Metal. Off by default — a lens blur over the editor viewport is
	// something to opt into, not to discover.
	bool  DoFEnabled       = false;
	float DoFFocusDistance = 10.0f;  // metres to the plane in focus
	float DoFFocusRange    = 4.0f;   // metres of fully sharp band around it
	float DoFAperture      = 2.8f;   // f-number: smaller = stronger blur

	// Post-process: motion blur (pushed each frame via SetMotionBlurSettings).
	// OpenGL + Metal, camera motion only. Off by default for the same reason.
	bool  MotionBlurEnabled   = false;
	float MotionBlurIntensity = 0.5f;   // shutter as a fraction of the frame (0.5 = 180°)
	float MotionBlurMax       = 24.0f;  // longest smear in pixels at 720p

	// Anti-aliasing (pushed each frame via SetAntiAliasingSettings, see
	// docs/anti-aliasing-plan.md). `AntiAliasing` holds an HE AAMethod int —
	// 0 Off, 1 FXAA, 2 SMAA, 3 TAA, 4 MetalFX — and defaults to FXAA because
	// that is what the engine did before the setting existed. Modes the backend
	// cannot do are greyed out in Preferences and fall back at push time.
	int   AntiAliasing        = 1;
	float AASharpness         = 0.35f; // temporal modes only
	float RenderScale         = 1.0f;  // < 1 upscales, > 1 supersamples
	// The packaged game's frame generation until the player chooses (Rendering.<Tech>.FrameGen.setMode): frames shown per
	// rendered one, 1 = off. Needs FSR or DLSS as the AA; the editor viewport never generates frames.
	int   FrameGeneration     = 1;
	// NVIDIA dynamic multi frame generation (DLSS): the multiplier follows the display's rate, FrameGeneration the most.
	bool  FrameGenerationDynamic = false;
	bool  SpecularAA          = true;  // roughness regularization (shading aliasing)
	float SpecularAAStrength  = 1.0f;

	// GPU weather particles: simulate rain/snow on the GPU (transform feedback / compute)
	// instead of the CPU pool. Default on; the backend's supportsGpuParticles gates it
	// (GL + Metal = yes, so it's the path used unless the user turns it off).
	bool  GpuParticles  = true;
	// The VFX quality (Settings::Graphics, area VFX): the share of every emitter's and
	// the weather's particles that is drawn. 1 = all of them (High, Ultra).
	float ParticleDensity = 1.0f;

	// Weather sounds (rain, wind, thunder …) in the edit-mode viewport, not just in
	// Play. On by default — the weather is part of the scene you are editing, and
	// hearing it is how you tune it. Off for the days a rain loop is in the way.
	// Play mode always has them (the component's own switch is the one to use there).
	bool  WeatherSoundInEditor = true;

	// Runtime only, never saved: the graphics fields of this struct currently
	// hold the PROJECT's values and not the user's (EditorApplication::
	// syncGraphicsSource sets it every frame). The settings rows read it to lock
	// themselves — an edit would be overwritten the next frame — and the config
	// writer reads it to put the user's own values back before saving.
	bool  GraphicsFromProject = false;

	// Render path (pushed to the renderer each frame via SetRenderPath): 0 =
	// Forward, 1 = Deferred (default; G-buffer + fullscreen lighting resolve,
	// Metal + OpenGL). The backend's supportsDeferredRendering gates it: a backend
	// without one stays forward whatever this says.
	int   RenderPath = 1;

	// CPU occlusion culling (pushed each frame via SetOcclusionCullingSettings):
	// objects hidden behind nearer opaque geometry are not drawn. OpenGL + Metal;
	// the image is identical either way, only the draw count drops. Off by
	// default until it has run on real scenes for a while (a culler bug makes
	// things vanish, and that is the worse failure).
	bool  OcclusionCulling = false;

	// Runtime Virtual Textures (RVT 2.0, Thema 335): the ONE global switch. On: an RVT Write node paints its inputs into
	// pages and the RVT Read node reads them. Off (or a backend that cannot hold a virtual texture): the Write node is
	// skipped and the Read node is replaced by the expressions that feed the Write node, the graph computes directly. The
	// export follows it. HE_RVT=1/0 in the environment overrides it (RvtLandscape::wanted).
	bool  RuntimeVirtualTextures = false;

	// Screen-space reflections (pushed each frame via SetSSRSettings). v1 only
	// effective on Metal in the deferred render path; supportsScreenSpaceReflections
	// gates the toggle. Off by default (like GI).
	bool  SSREnabled      = false;
	float SSRIntensity    = 1.0f;
	float SSRMaxRoughness = 0.6f;
	int   SSRQuality      = 1;   // 0 Low (16 steps, raw) / 1 Med (32+blur) / 2 High (64+glossy)

	// Global Illumination: ray-traced DDGI (pushed to the renderer each frame via
	// SetGISettings). Metal-only; the backend's supportsGlobalIllumination gates
	// it (needs a ray-tracing-capable GPU + macOS 12+). Off by default — strictly
	// opt-in. When on and supported, COMPLETELY REPLACES CSM shadows and AO/ambient.
	bool  GlobalIlluminationEnabled = false;
	float GIIndirectIntensity       = 1.0f;
	float GILightRadius             = 0.5f;   // degrees — sun angular radius (shadow penumbra softness)
	int   GIShadowQuality           = 1;      // 0 Low (1 sun ray/pixel) / 1 Medium (2) / 2 High (4) — Thema 134

	// Ray-traced GI reflections (pushed each frame via SetGIReflectionSettings).
	// Real scene rays against the GI acceleration structure instead of the sky
	// cubemap; supportsGIReflections gates the toggle (Metal tile deferred +
	// HW RT, or an OpenGL 4.3 context on Windows/Linux).
	bool  GIReflectionsEnabled = false;
	float GIReflIntensity      = 1.0f;
	float GIReflMaxRoughness   = 0.6f;
	int   GIReflQuality        = 1;   // 0 raw / 1 blur / 2 glossy+temporal (SSR-style tiers)
	int   GIReflBounces        = 1;   // 1-4 mirror bounces (Metal only — the GL kernel traces one segment)
	// Post-trace blur. TEST DEFAULT OFF: the blur is meant to shrink as the tier
	// rises, and the fastest way to tell whether it is what a soft reflection is
	// actually made of is to look with it gone. Flip the checkbox in Preferences
	// (or this default) to bring it back.
	bool  GIReflBlur           = false;

	// Asset detail, 0 Low / 1 Medium / 2 High (High = full detail = the engine's
	// behaviour before these existed). Part of the quality presets
	// (HE::QualityPreset, ProjectSettings.h); a backend or system that does not
	// act on a level yet ignores it, see docs/engine-quality-settings-*.md.
	int   TextureQuality       = 2;
	int   MaterialQuality      = 2;
	// GPU-driven rendering (Metal, Vulkan) and its geometry detail in pixels (HE_PROJECT_GRAPHICS_FIELDS).
	bool  GpuDriven            = false;
	float GeometryDetailPx     = 1.0f;

	// NOTE: environment / sky settings (day-night, sun, moon, clouds, fog, night
	// sky, wind) are scene data now — they live on the World root entity as an
	// EnvironmentComponent, are edited in its Details panel and persist with the
	// scene. They are no longer editor preferences.

	// Quick Settings = the engine settings the user pinned in Preferences. Stored
	// as a comma-separated list of stable setting keys (see DrawEngineSettings).
	std::string QuickSettingsFavorites = "backend,vsync,grid,bloom,ssao";

	EditorMode mode = EditorMode::View;

	// New-landscape creation-form parameters. Transient (not serialised) — shared
	// here so the renderer can draw a 3D grid preview of the terrain-to-be while
	// the Landscape creation form is open. Mirrors TerrainComponent's noise fields.
	struct NewTerrainParams
	{
		float sizeX       = 100.0f;
		float sizeZ       = 100.0f;
		int   resolution  = 128;
		float heightScale = 20.0f;
		int   seed        = 0;     // 0 = flat
		int   octaves     = 4;
		float frequency   = 1.0f;
		float lacunarity  = 2.0f;
		float gain        = 0.5f;
	};
	NewTerrainParams newTerrain;

	std::string modeString() const
	{
		switch (mode)
		{
		case EditorMode::View:      return "View";
		case EditorMode::Landscape: return "Landscape";
		case EditorMode::Spline:    return "Spline";
		default:                   return "Unknown";
		}
	}
};
